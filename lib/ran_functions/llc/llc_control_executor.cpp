// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "llc_control_executor.h"
#include "llc_octets.h"
#include <algorithm>

using namespace ocudu;
using namespace ocudu::llc;
using namespace asn1::e2sm_llc;

namespace {

/// [Implementation-defined] Interval at which the control thread looks at the scheduler while a control waits.
constexpr std::chrono::microseconds busy_poll_interval{100};
/// [Implementation-defined] Interval at which the control thread looks at the scheduler while only delegations exist.
constexpr std::chrono::milliseconds idle_poll_interval{10};
/// RIC Style Type and Control Action ID of the Logical Channels Handling Control, as per O-RAN.WG3.TS.E2SM-LLC,
/// Section 7.6.2.
constexpr int64_t  style_lc_handling  = 1;
constexpr uint32_t action_lc_handling = 1;
/// RIC Style Type and Control Action ID of the Scheduling Parameters Control, as per O-RAN.WG3.TS.E2SM-LLC, Section
/// 7.6.3.
constexpr int64_t  style_scheduling  = 2;
constexpr uint32_t action_scheduling = 1;

/// Causes for which a logical channel of a DL grant did not get the bytes asked for, as per O-RAN.WG3.TS.E2SM-LLC,
/// Section 8.3.27.
constexpr int64_t cause_other           = 0;
constexpr int64_t cause_too_late        = 1;
constexpr int64_t cause_overwritten     = 2;
constexpr int64_t cause_max_dcis        = 3;
constexpr int64_t cause_ue_unavailable  = 4;
constexpr int64_t cause_retransmissions = 5;
constexpr int64_t cause_rlc_queue       = 6;

/// Cause of clause 8.3.27 and name of what the scheduler did with a grant.
std::pair<int64_t, const char*> describe(slot_dl_grant_status status) noexcept
{
  switch (status) {
    case slot_dl_grant_status::executed:
      return {cause_other, "executed"};
    case slot_dl_grant_status::ue_unavailable:
      return {cause_ue_unavailable, "the UE cannot receive a PDSCH in the slot"};
    case slot_dl_grant_status::not_delegated:
      return {cause_other, "no logical channel of the grant is delegated"};
    case slot_dl_grant_status::invalid_allocation:
      return {cause_other, "a field of the grant does not fit the configuration of the UE"};
    case slot_dl_grant_status::resources_occupied:
      return {cause_overwritten, "the RBs are taken by another transmission of the slot"};
    case slot_dl_grant_status::signalling_first:
      return {cause_overwritten, "signalling of the UE goes first"};
    case slot_dl_grant_status::no_harq_process:
      return {cause_retransmissions, "the UE has no free HARQ process"};
    case slot_dl_grant_status::no_retransmission:
      return {cause_other, "no transport block of the controller waits for this retransmission"};
    case slot_dl_grant_status::code_rate:
      return {cause_other, "the MCS and the RBs exceed the code rate limit"};
    case slot_dl_grant_status::no_pdcch:
      return {cause_max_dcis, "the slot has no PDCCH candidate or PDSCH left"};
    case slot_dl_grant_status::no_pucch:
      return {cause_other, "the slot has no PUCCH resource for the HARQ-ACK"};
    case slot_dl_grant_status::no_data:
      return {cause_rlc_queue, "no logical channel of the grant has bytes waiting"};
    case slot_dl_grant_status::too_many_grants:
      return {cause_max_dcis, "the cell executes no more grants in the slot"};
    case slot_dl_grant_status::too_late:
      return {cause_too_late, "the grant reached the scheduler after the decision of its slot"};
  }
  return {cause_other, "unknown"};
}

/// Returns true if two rectangles of VRBs and symbols share a resource element.
/// \brief Names a controller in the text of an outcome: the RIC of an E2 agent or the association of a dApp.
///
/// The E2 agent gives the RIC of index i the controller 1 + i, the E3 agent the association a the controller 2^32 + a.
std::string describe_controller(uint64_t controller)
{
  constexpr uint64_t first_e3_controller = uint64_t{1} << 32U;
  if (controller >= first_e3_controller) {
    return "the dApp of E3 association " + std::to_string(controller - first_e3_controller);
  }
  if (controller >= 1) {
    return "Near-RT RIC " + std::to_string(controller - 1) + " of E2";
  }
  return "controller 0";
}

bool overlap(const pdsch_smg_item_s& a, const pdsch_smg_item_s& b) noexcept
{
  return a.nof_rbs > 0 and b.nof_rbs > 0 and a.nof_symbols > 0 and b.nof_symbols > 0 and
         a.start_rb < b.start_rb + b.nof_rbs and b.start_rb < a.start_rb + a.nof_rbs and
         a.start_symbol < b.start_symbol + b.nof_symbols and b.start_symbol < a.start_symbol + a.nof_symbols;
}

/// Reads up to 32 bits of a BIT STRING as a number, first bit in the most significant position.
uint32_t to_number(const bit_string_s& bits) noexcept
{
  uint32_t value = 0;
  for (uint32_t i = 0; i != bits.nof_bits and i != 32; ++i) {
    value = (value << 1U) | ((bits.octets[i / 8] >> (7U - i % 8)) & 1U);
  }
  return value;
}

int64_t monotonic_now_ns() noexcept
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
/// Data radio bearers: the logical channels that a control can delegate.
constexpr unsigned first_drb_lcid = 4;
constexpr unsigned last_lcid      = 32;

/// Number of slots of a frame of the given numerology.
uint32_t slots_per_frame(uint8_t numerology) noexcept
{
  return 10U << numerology;
}

/// Delegation of one group of logical channels: those of one cell that start at one slot.
struct delegation_group {
  struct ue_entry {
    uint16_t ue_index = 0;
    uint64_t add      = 0;
    uint64_t release  = 0;
  };

  unsigned cell = 0;
  /// Slot of the control message at which the group starts. Unused with a target of the envelope.
  slot_info_s           slot;
  std::vector<ue_entry> ues;

  ue_entry& ue(uint16_t ue_index)
  {
    for (ue_entry& entry : ues) {
      if (entry.ue_index == ue_index) {
        return entry;
      }
    }
    ues.push_back({ue_index, 0, 0});
    return ues.back();
  }
};

/// Returns the number of slots from \c now to the next occurrence of a slot of the control message, negative when
/// the slot lies behind: more than half a hyper frame ahead reads as behind, as the slot mailbox reads it.
int64_t lead_of(const slot_info_s& slot, const slot_time& now) noexcept
{
  const int64_t cycle  = 1024 * static_cast<int64_t>(slots_per_frame(now.numerology));
  const int64_t target = static_cast<int64_t>(slot.sfn) * slots_per_frame(now.numerology) + slot.slot_index;
  const int64_t here   = static_cast<int64_t>(now.sfn) * slots_per_frame(now.numerology) + now.slot;
  int64_t       lead   = (target - here) % cycle;
  if (lead < 0) {
    lead += cycle;
  }
  return lead >= cycle / 2 ? lead - cycle : lead;
}

} // namespace

control_executor::control_executor(const service_config& config_) :
  config(config_.control), plane(config_.slot_control), host_clock_utc_offset(config_.host_clock_utc_offset)
{
  for (const cell_config& cfg : config_.cells) {
    cell_state cell;
    cell.cfg = cfg;
    cells.push_back(cell);
  }
  if (config.enabled and plane != nullptr and not cells.empty()) {
    worker = std::thread([this]() { worker_loop(); });
  }
}

control_executor::~control_executor()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
  }
  wake.notify_all();
  if (worker.joinable()) {
    worker.join();
  }
}

bool control_executor::offers(control_style style) const noexcept
{
  if (not config.enabled or plane == nullptr or cells.empty()) {
    return false;
  }
  return style == control_style::logical_channel_handling or style == control_style::scheduling_parameters;
}

void control_executor::set_ue_id_resolver(ue_id_resolver* resolver_) noexcept
{
  std::lock_guard<std::mutex> lock(mutex);
  resolver = resolver_;
}

control_stats control_executor::stats() const noexcept
{
  std::lock_guard<std::mutex> lock(mutex);
  control_stats               out = counters;
  out.nof_delegated_channels      = static_cast<uint32_t>(owners.size());
  out.nof_pending                 = static_cast<uint32_t>(pending.size());
  return out;
}

control_executor::cell_state* control_executor::find_cell(du_cell_index_t cell_index) noexcept
{
  for (cell_state& cell : cells) {
    if (cell.cfg.cell_index == cell_index) {
      return &cell;
    }
  }
  return nullptr;
}

control_executor::cell_state* control_executor::find_cell(const asn1::e2sm::cgi_c& cgi) noexcept
{
  if (cgi.type().value != asn1::e2sm::cgi_c::types::nr_cgi) {
    return nullptr;
  }
  const uint32_t plmn = static_cast<uint32_t>(cgi.nr_cgi().plmn_id.to_number());
  const uint64_t nci  = cgi.nr_cgi().nr_cell_id.to_number();
  for (cell_state& cell : cells) {
    const uint32_t cell_plmn = (static_cast<uint32_t>(cell.cfg.plmn[0]) << 16U) |
                               (static_cast<uint32_t>(cell.cfg.plmn[1]) << 8U) | cell.cfg.plmn[2];
    if (cell_plmn == plmn and cell.cfg.nci == nci) {
      return &cell;
    }
  }
  return nullptr;
}

bool control_executor::open_cell(cell_state& cell) noexcept
{
  if (cell.control == nullptr) {
    cell.control = plane->cell(cell.cfg.cell_index);
    if (cell.control == nullptr) {
      return false;
    }
    // The lead covers the transport and the decoding of a control, as for the other submitters of the mailbox.
    cell.control->set_minimum_lead_slots(std::max(cell.control->minimum_lead_slots(), config.minimum_lead_slots));
    static_cast<void>(cell.control->open_lc_control_records());
  }
  if (cell.client == no_slot_mailbox_client) {
    cell.client = cell.control->open_mailbox_client();
  }
  return cell.client != no_slot_mailbox_client;
}

std::array<uint8_t, 8> control_executor::received_timestamp() const noexcept
{
  const int64_t realtime_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const int64_t utc_ns =
      realtime_ns - std::chrono::duration_cast<std::chrono::nanoseconds>(host_clock_utc_offset).count();
  return to_ntp_timestamp(static_cast<uint64_t>(std::max<int64_t>(utc_ns, 0)));
}

std::vector<uint8_t> control_executor::make_lc_handling_outcome(const std::array<uint8_t, 8>& received) const
{
  e2sm_llc_ctrl_outcome_s outcome;
  outcome.ctrl_type          = e2sm_llc_ctrl_outcome_s::ctrl_type_e::lc_handling;
  outcome.received_timestamp = received;
  std::vector<uint8_t> octets;
  if (not pack_octets(octets, outcome)) {
    octets.clear();
  }
  return octets;
}

void control_executor::execute(const control_request& request, control_completion on_complete)
{
  pending_control control;
  control.controller = request.controller;
  bool waits         = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    ++counters.nof_controls;
    control.received = received_timestamp();

    const auto refuse = [&control](control_cause cause, std::string detail) {
      control.result.success = false;
      control.result.cause   = cause;
      control.result.detail  = std::move(detail);
    };

    e2sm_llc_ctrl_hdr_s header;
    e2sm_llc_ctrl_msg_s message;
    control.received_monotonic_ns = monotonic_now_ns();
    if (not config.enabled or plane == nullptr or cells.empty()) {
      refuse(control_cause::not_enabled, "the node executes no control of the Lower Layers Control RAN function");
    } else if (not unpack_octets(header, request.header)) {
      refuse(control_cause::header_invalid, "the control header is not an E2SM-LLC-ControlHeader");
    } else if (not((header.ric_style_type == style_lc_handling and header.ric_ctrl_action_id == action_lc_handling) or
                   (header.ric_style_type == style_scheduling and header.ric_ctrl_action_id == action_scheduling))) {
      refuse(control_cause::not_supported,
             "the node serves CONTROL style 1 (Logical Channels Handling Control), action 1, and CONTROL style 2 "
             "(Scheduling Parameters Control), action 1");
    } else if (not unpack_octets(message, request.message)) {
      refuse(control_cause::message_invalid, "the control message is not an E2SM-LLC-ControlMessage");
    } else if ((header.ric_style_type == style_lc_handling) !=
               (message.ctrl_type == e2sm_llc_ctrl_msg_s::ctrl_type_e::lc_handling_ctrl)) {
      refuse(control_cause::message_invalid,
             "the control message of style 1 holds a logicalChannelHandlingControl and that of style 2 a "
             "dlSchedulingControl");
    } else if (pending.size() >= max_pending) {
      refuse(control_cause::overloaded, "too many controls wait for the scheduler");
    } else if (header.ric_style_type == style_lc_handling) {
      // The received timestamp accompanies the answer to every control that the executor could read.
      control.result.outcome = make_lc_handling_outcome(control.received);
      const uint64_t id      = next_id++;
      waits                  = execute_lc_handling(request, message.lc_handling_ctrl, control, id);
      if (waits) {
        control.on_complete = std::move(on_complete);
        pending.emplace(id, std::move(control));
      }
    } else {
      const uint64_t id  = next_id++;
      control.scheduling = true;
      waits              = execute_dl_scheduling(request, message.dl_sched_ctrl, control, id);
      if (waits) {
        control.on_complete = std::move(on_complete);
        pending.emplace(id, std::move(control));
      }
    }
    if (not waits) {
      ++(control.result.success ? counters.nof_executed : counters.nof_refused);
    }
  }
  if (waits) {
    wake.notify_all();
    return;
  }
  on_complete(std::move(control.result));
}

bool control_executor::execute_lc_handling(const control_request&    request,
                                           const lc_handling_ctrl_s& message,
                                           pending_control&          control,
                                           uint64_t                  id)
{
  const auto refuse = [&control](control_cause cause, std::string detail) {
    control.result.success = false;
    control.result.cause   = cause;
    control.result.detail  = std::move(detail);
    return false;
  };

  if (request.target.has_value() and request.target->kind == slot_target::kind_t::relative and
      request.target->relative_slots < config.minimum_lead_slots) {
    return refuse(control_cause::target_missed, "the target is closer than the minimum lead of the cell");
  }

  // Sort the logical channels of the control into groups that start in one cell at one slot.
  std::vector<delegation_group> groups;
  const auto group_of = [&groups, &request](unsigned cell, const slot_info_s& slot) -> delegation_group& {
    for (delegation_group& group : groups) {
      if (group.cell == cell and (request.target.has_value() or group.slot == slot)) {
        return group;
      }
    }
    groups.push_back({cell, slot, {}});
    return groups.back();
  };

  for (const lc_ue_id_item_s& item : message.lc_ue_id_list) {
    if (item.ue_id.type().value != asn1::e2sm::ue_id_c::types::gnb_du_ue_id) {
      return refuse(control_cause::ue_unknown, "a UE of a DU is identified by gNB-DU-UEID");
    }
    const asn1::e2sm::ue_id_gnb_du_s&  ue_id = item.ue_id.gnb_du_ue_id();
    const std::optional<du_ue_index_t> ue_index =
        resolver != nullptr ? resolver->ue_index(ue_id.gnb_cu_ue_f1ap_id) : std::nullopt;
    if (not ue_index.has_value()) {
      return refuse(control_cause::ue_unknown,
                    "the DU has no UE with gNB-CU UE F1AP ID " + std::to_string(ue_id.gnb_cu_ue_f1ap_id));
    }
    // The cell of the UE: the one that its identifier or the envelope states, or the one cell of the DU.
    cell_state* cell = nullptr;
    if (ue_id.cell_rnti.get() != nullptr) {
      cell = find_cell(ue_id.cell_rnti->cell_global_id);
    } else if (request.cell.has_value()) {
      cell = find_cell(*request.cell);
    } else if (cells.size() == 1) {
      cell = &cells.front();
    } else {
      return refuse(control_cause::ue_unknown,
                    "the DU serves several cells: the UE identifier states the cell of the UE in cell-RNTI");
    }
    if (cell == nullptr) {
      return refuse(control_cause::ue_unknown, "the control names a cell that the DU does not serve");
    }
    if (request.cell.has_value() and cell->cfg.cell_index != *request.cell) {
      return refuse(control_cause::message_invalid, "the UE identifier and the target name different cells");
    }
    const unsigned cell_pos   = static_cast<unsigned>(cell - cells.data());
    const uint8_t  numerology = static_cast<uint8_t>(to_numerology_value(cell->cfg.scs));

    const auto check_slot = [numerology](const slot_info_s& slot) {
      return static_cast<uint8_t>(slot.scs) == numerology and slot.slot_index < slots_per_frame(numerology);
    };
    for (const lc_cont_by_near_rt_ric_item_s& lc : item.lc_cont_by_near_rt_ric_to_add_list) {
      if (lc.lc_id < first_drb_lcid or lc.lc_id > last_lcid) {
        return refuse(control_cause::message_invalid,
                      "logical channel " + std::to_string(lc.lc_id) +
                          " cannot be delegated: only data radio bearers (logical channels 4 to 32) are");
      }
      if (not request.target.has_value() and not check_slot(lc.start_slot_num)) {
        return refuse(control_cause::message_invalid, "a starting slot does not lie on the slot grid of the cell");
      }
      const auto owner = owners.find(channel_key(cell_pos, *ue_index, lc.lc_id));
      if (owner != owners.end() and owner->second != request.controller) {
        return refuse(control_cause::not_owner,
                      "logical channel " + std::to_string(lc.lc_id) + " of the UE is held by another controller, " +
                          describe_controller(owner->second));
      }
      group_of(cell_pos, lc.start_slot_num).ue(static_cast<uint16_t>(*ue_index)).add |= uint64_t{1} << lc.lc_id;
    }
    for (const lc_cont_by_near_rt_ric_item_s& lc : item.lc_cont_by_near_rt_ric_to_rel_list) {
      if (lc.lc_id > last_lcid or lc.lc_id == 0) {
        return refuse(control_cause::message_invalid, "a logical channel to release is outside 1 to 32");
      }
      if (not request.target.has_value() and not check_slot(lc.start_slot_num)) {
        return refuse(control_cause::message_invalid, "a starting slot does not lie on the slot grid of the cell");
      }
      const auto owner = owners.find(channel_key(cell_pos, *ue_index, lc.lc_id));
      if (owner != owners.end() and owner->second != request.controller) {
        return refuse(control_cause::not_owner,
                      "logical channel " + std::to_string(lc.lc_id) + " of the UE is held by another controller, " +
                          describe_controller(owner->second));
      }
      if (lc.lc_id < first_drb_lcid) {
        // A signalling bearer is never delegated: its release changes nothing. The grammar asks every UE of a control
        // for a channel to release, also when the control only adds.
        continue;
      }
      group_of(cell_pos, lc.start_slot_num).ue(static_cast<uint16_t>(*ue_index)).release |= uint64_t{1} << lc.lc_id;
    }
  }

  // One actuation per group, or several for a group of more UEs than an actuation names.
  struct planned_part {
    part    actuation;
    int64_t lead = 0;
  };
  std::vector<planned_part> planned;
  slot_clock_reading        now;
  bool                      has_clock = false;
  for (const delegation_group& group : groups) {
    cell_state& cell = cells[group.cell];
    if (not open_cell(cell)) {
      return refuse(control_cause::overloaded, "the slot mailbox of the cell has no client left");
    }
    slot_clock_reading cell_now;
    if (not cell.control->read_clock(cell_now) or not cell_now.slot.valid()) {
      return refuse(control_cause::not_ready, "the scheduler of the cell has not run a slot yet");
    }
    if (not has_clock) {
      now       = cell_now;
      has_clock = true;
      // The slot that the scheduler is in, for the answer to a control that changes nothing or comes too late.
      control.result.cell = cell.cfg.cell_index;
      control.result.slot = cell_now.slot;
    }
    int64_t lead = 0;
    if (not request.target.has_value()) {
      lead = lead_of(group.slot, cell_now.slot);
      if (lead < static_cast<int64_t>(cell.control->minimum_lead_slots())) {
        return refuse(control_cause::target_missed,
                      "starting slot " + std::to_string(group.slot.sfn) + "." + std::to_string(group.slot.slot_index) +
                          " is closer than the minimum lead of the cell (" +
                          std::to_string(cell.control->minimum_lead_slots()) + " slots) or has passed");
      }
    }
    planned_part* current = nullptr;
    for (delegation_group::ue_entry ue : group.ues) {
      // The grammar asks every UE of a control for a channel to add and one to release. A channel that is named in
      // both lists from one slot is released: this is how a control releases without adding.
      ue.add &= ~ue.release;
      if ((ue.add | ue.release) == 0) {
        continue;
      }
      if (current == nullptr or current->actuation.actuation.lc_delegation.nof_ues == MAX_LC_DELEGATION_UES) {
        planned.emplace_back();
        current                 = &planned.back();
        current->lead           = lead;
        current->actuation.cell = group.cell;
        slot_actuation& act     = current->actuation.actuation;
        act.kind                = slot_actuation_kind::lc_delegation;
        act.lc_delegation       = {};
        act.validity_slots      = request.validity_slots;
        act.target =
            request.target.has_value() ? *request.target : slot_target::at(group.slot.sfn, group.slot.slot_index);
        act.lc_delegation.watchdog_slots = config.delegation_watchdog_slots;
      }
      lc_delegation_actuation& delegation = current->actuation.actuation.lc_delegation;
      lc_delegation_entry&     entry      = delegation.ues[delegation.nof_ues++];
      entry.ue_index                      = ue.ue_index;
      entry.dl_lcids_to_add               = ue.add;
      entry.dl_lcids_to_release           = ue.release;
    }
  }
  if (planned.empty()) {
    // Releases of channels that are never delegated: there is nothing for the scheduler to do.
    control.result.success = true;
    return false;
  }
  if (planned.size() > max_parts) {
    return refuse(control_cause::overloaded, "the control names more starting slots and UEs than a control can");
  }
  std::stable_sort(
      planned.begin(), planned.end(), [](const planned_part& a, const planned_part& b) { return a.lead < b.lead; });

  // Hand the actuations to the scheduler, earliest first.
  int64_t longest_lead = 0;
  for (unsigned i = 0; i != planned.size(); ++i) {
    part& next                      = planned[i].actuation;
    next.actuation.request_id       = (id << 8U) | i;
    cell_state&              cell   = cells[next.cell];
    const slot_submit_result result = cell.control->submit(cell.client, next.actuation);
    if (result.status == slot_submit_status::queued) {
      longest_lead = std::max(longest_lead,
                              result.target_slot_count > result.slot_seen_count
                                  ? static_cast<int64_t>(result.target_slot_count - result.slot_seen_count)
                                  : 0);
      control.parts.push_back(next);
      ++control.nof_waiting;
      continue;
    }
    control_cause cause  = control_cause::message_invalid;
    std::string   detail = "the slot mailbox refused the delegation as malformed";
    switch (result.status) {
      case slot_submit_status::target_slot_missed:
        cause  = control_cause::target_missed;
        detail = "a starting slot is closer than the minimum lead of the cell (" +
                 std::to_string(cell.control->minimum_lead_slots()) + " slots) or has passed";
        if (result.slot_seen.valid()) {
          control.result.cell = cell.cfg.cell_index;
          control.result.slot = result.slot_seen;
        }
        break;
      case slot_submit_status::mailbox_full:
        cause  = control_cause::overloaded;
        detail = "the slot mailbox of the cell is full";
        break;
      case slot_submit_status::no_slot_clock:
        cause  = control_cause::not_ready;
        detail = "the scheduler of the cell has not run a slot yet";
        break;
      default:
        break;
    }
    if (control.parts.empty()) {
      // Nothing reached the scheduler.
      return refuse(cause, std::move(detail));
    }
    // Earlier parts are with the scheduler: the control fails, and what they delegate is taken back as they apply.
    fail(control, cause, std::move(detail));
    break;
  }

  const uint64_t slot_ns = 1'000'000ULL >> now.slot.numerology;
  control.deadline       = std::chrono::steady_clock::now() + config.outcome_grace +
                     std::chrono::nanoseconds(static_cast<uint64_t>(longest_lead) * slot_ns);
  // The slot of the answer is that of the first application from here on.
  control.result.slot = {};
  return true;
}

void control_executor::fail(pending_control& control, control_cause cause, std::string detail)
{
  if (control.failed) {
    return;
  }
  control.failed         = true;
  control.result.success = false;
  control.result.cause   = cause;
  control.result.detail  = std::move(detail);
}

void control_executor::apply_ownership(const pending_control& control, part& applied) noexcept
{
  const lc_delegation_actuation& delegation = applied.actuation.lc_delegation;
  for (unsigned i = 0; i != delegation.nof_ues; ++i) {
    const lc_delegation_entry& entry = delegation.ues[i];
    for (unsigned lcid = first_drb_lcid; lcid <= last_lcid; ++lcid) {
      const uint32_t key = channel_key(applied.cell, entry.ue_index, lcid);
      try {
        if (((entry.dl_lcids_to_add >> lcid) & 1U) != 0) {
          if (owners.find(key) == owners.end()) {
            applied.fresh[i] |= uint64_t{1} << lcid;
          }
          owners[key] = control.controller;
        } else if (((entry.dl_lcids_to_release >> lcid) & 1U) != 0) {
          owners.erase(key);
        }
      } catch (...) {
        // The channel is delegated without an owner on record: any controller may release it.
      }
    }
  }
}

void control_executor::roll_back(const part& applied) noexcept
{
  slot_actuation rollback;
  rollback.request_id                 = rollback_request_bit | applied.actuation.request_id;
  rollback.kind                       = slot_actuation_kind::lc_delegation;
  rollback.target                     = slot_target::next();
  rollback.lc_delegation              = {};
  const lc_delegation_actuation& done = applied.actuation.lc_delegation;
  for (unsigned i = 0; i != done.nof_ues; ++i) {
    if (applied.fresh[i] == 0) {
      continue;
    }
    lc_delegation_entry& entry = rollback.lc_delegation.ues[rollback.lc_delegation.nof_ues++];
    entry.ue_index             = done.ues[i].ue_index;
    entry.dl_lcids_to_release  = applied.fresh[i];
    for (unsigned lcid = first_drb_lcid; lcid <= last_lcid; ++lcid) {
      if (((applied.fresh[i] >> lcid) & 1U) != 0) {
        owners.erase(channel_key(applied.cell, done.ues[i].ue_index, lcid));
      }
    }
  }
  if (rollback.lc_delegation.nof_ues == 0) {
    return;
  }
  cell_state& cell = cells[applied.cell];
  ++counters.nof_rollbacks;
  // A full mailbox leaves the channels to the watchdog of the scheduler.
  static_cast<void>(cell.control->submit(cell.client, rollback));
}

void control_executor::handle_outcome(unsigned                        cell,
                                      const slot_actuation_outcome&   outcome,
                                      std::vector<completed_control>& done) noexcept
{
  if ((outcome.request_id & rollback_request_bit) != 0 or
      (outcome.kind != slot_actuation_kind::lc_delegation and outcome.kind != slot_actuation_kind::dl_grant_set)) {
    return;
  }
  const auto it = pending.find(outcome.request_id >> 8U);
  if (it == pending.end()) {
    return;
  }
  pending_control& control = it->second;
  const unsigned   index   = static_cast<unsigned>(outcome.request_id & 0xffU);
  if (index >= control.parts.size() or control.parts[index].state != part::state_t::waiting) {
    return;
  }
  part& current = control.parts[index];
  if (outcome.kind == slot_actuation_kind::dl_grant_set) {
    // The record of the slot tells what the scheduler did with the grants that reached it. The mailbox tells of the
    // sets that did not: their slot had passed, or the cell took no more grants for it.
    if (outcome.result != slot_actuation_result::target_slot_missed and
        outcome.result != slot_actuation_result::discarded) {
      return;
    }
    const bool missed = outcome.result == slot_actuation_result::target_slot_missed;
    for (const unsigned grant_index : current.grant_indices) {
      grant_state& grant = control.slots[current.slot_index].grants[grant_index];
      grant.done         = true;
      grant.cause        = missed ? cause_too_late : cause_max_dcis;
      grant.reason       = missed ? "the slot had passed when the scheduler saw the grant"
                                  : "the cell executes no more grants in the slot";
    }
    if (not control.result.slot.valid()) {
      control.result.cell              = cells[cell].cfg.cell_index;
      control.result.slot              = outcome.slot;
      control.result.slot_monotonic_ns = outcome.monotonic_ns;
    }
    current.state = part::state_t::failed;
    if (--control.nof_waiting == 0) {
      finish(it, done);
    }
    return;
  }
  switch (outcome.result) {
    case slot_actuation_result::applied:
    case slot_actuation_result::applied_partially:
      current.state = part::state_t::applied;
      apply_ownership(control, current);
      if (control.failed) {
        // The control failed elsewhere: what this part of it delegated is taken back at once.
        roll_back(current);
        break;
      }
      if (not control.result.slot.valid()) {
        control.result.cell              = cells[cell].cfg.cell_index;
        control.result.slot              = outcome.slot;
        control.result.slot_monotonic_ns = outcome.monotonic_ns;
      }
      break;
    case slot_actuation_result::target_slot_missed:
    case slot_actuation_result::discarded: {
      current.state         = part::state_t::failed;
      const bool was_failed = control.failed;
      if (outcome.result == slot_actuation_result::target_slot_missed) {
        fail(control, control_cause::target_missed, "a starting slot had passed when the scheduler saw the control");
      } else {
        fail(control,
             control_cause::refused,
             "the scheduler refused the delegation: it names a logical channel that is not a data radio bearer of "
             "its UE, a UE that left, or more UEs than a cell holds delegated channels for");
      }
      if (not was_failed) {
        // The slot of a failure is the one at which the scheduler found it.
        control.result.cell              = cells[cell].cfg.cell_index;
        control.result.slot              = outcome.slot;
        control.result.slot_monotonic_ns = outcome.monotonic_ns;
        // What the earlier parts delegated is taken back.
        for (part& earlier : control.parts) {
          if (earlier.state == part::state_t::applied) {
            roll_back(earlier);
          }
        }
      }
      break;
    }
    case slot_actuation_result::reverted:
    case slot_actuation_result::superseded:
      return;
  }
  if (--control.nof_waiting == 0) {
    finish(it, done);
  }
}

void control_executor::handle_record(unsigned                        cell,
                                     const slot_lc_control_record&   record,
                                     std::vector<completed_control>& done) noexcept
{
  if (record.kind == slot_lc_control_record_kind::dl_grant_outcome) {
    handle_grant_record(cell, record, done);
    return;
  }
  if (record.kind != slot_lc_control_record_kind::delegation_end) {
    return;
  }
  ++counters.nof_delegation_ends;
  if (record.delegation_end.reason == slot_delegation_end_reason::watchdog) {
    ++counters.nof_watchdog_ends;
  }
  for (unsigned lcid = first_drb_lcid; lcid <= last_lcid; ++lcid) {
    if (((record.delegation_end.dl_lcids >> lcid) & 1U) != 0) {
      owners.erase(channel_key(cell, record.delegation_end.ue_index, lcid));
    }
  }
}

void control_executor::finish(std::map<uint64_t, pending_control>::iterator it,
                              std::vector<completed_control>&               done) noexcept
{
  pending_control& control = it->second;
  if (not control.answered) {
    if (control.scheduling) {
      conclude_dl_scheduling(control);
    }
    control.result.success = not control.failed;
    ++(control.failed ? counters.nof_failed : counters.nof_executed);
    try {
      done.push_back({std::move(control.on_complete), std::move(control.result)});
    } catch (...) {
      // Without memory the answer is lost. The adapters bound their wait.
    }
  }
  pending.erase(it);
}

void control_executor::check_deadlines(std::vector<completed_control>& done) noexcept
{
  const auto now = std::chrono::steady_clock::now();
  for (auto it = pending.begin(); it != pending.end();) {
    pending_control& control = it->second;
    if (now < control.deadline) {
      ++it;
      continue;
    }
    if (control.answered) {
      // The scheduler never reported on the rest of the control.
      it = pending.erase(it);
      continue;
    }
    if (control.scheduling) {
      // The grants whose slot the scheduler did not report on are answered as not executed.
      conclude_dl_scheduling(control);
      if (not control.any_executed) {
        fail(control, control_cause::timeout, "the scheduler reported on no slot of the control");
      }
      ++(control.failed ? counters.nof_failed : counters.nof_executed);
      control.result.success = not control.failed;
      try {
        done.push_back({std::move(control.on_complete), std::move(control.result)});
      } catch (...) {
      }
      it = pending.erase(it);
      continue;
    }
    fail(control, control_cause::timeout, "the scheduler reported no outcome");
    for (part& earlier : control.parts) {
      if (earlier.state == part::state_t::applied) {
        roll_back(earlier);
      }
    }
    control.result.success = false;
    ++counters.nof_failed;
    try {
      done.push_back({std::move(control.on_complete), control.result});
    } catch (...) {
    }
    // The control stays for a while: what its outstanding actuations still delegate is taken back.
    control.answered = true;
    control.deadline = now + config.outcome_grace;
    ++it;
  }
}

void control_executor::poll_cells(std::vector<completed_control>& done) noexcept
{
  slot_actuation_outcome outcomes[16];
  slot_lc_control_record records[4];
  for (unsigned index = 0; index != cells.size(); ++index) {
    cell_state& cell = cells[index];
    if (cell.control == nullptr) {
      continue;
    }
    while (cell.client != no_slot_mailbox_client) {
      const size_t count = cell.control->poll_outcomes(cell.client, outcomes);
      for (size_t i = 0; i != count; ++i) {
        handle_outcome(index, outcomes[i], done);
      }
      if (count < std::size(outcomes)) {
        break;
      }
    }
    while (true) {
      const size_t count = cell.control->poll_lc_control_records(records);
      for (size_t i = 0; i != count; ++i) {
        handle_record(index, records[i], done);
      }
      if (count < std::size(records)) {
        break;
      }
    }
  }
}

void control_executor::worker_loop() noexcept
{
  std::vector<completed_control> done;
  std::unique_lock<std::mutex>   lock(mutex);
  while (not stopping) {
    if (pending.empty() and owners.empty()) {
      wake.wait(lock, [this]() { return stopping or not pending.empty() or not owners.empty(); });
    } else if (pending.empty()) {
      wake.wait_for(lock, idle_poll_interval);
    } else {
      wake.wait_for(lock, busy_poll_interval);
    }
    if (stopping) {
      break;
    }
    poll_cells(done);
    if (not pending.empty()) {
      check_deadlines(done);
    }
    if (not done.empty()) {
      // The receivers run without the lock: they may hand a new control over.
      lock.unlock();
      for (completed_control& completed : done) {
        if (completed.on_complete) {
          completed.on_complete(std::move(completed.result));
        }
      }
      done.clear();
      lock.lock();
    }
  }
}

void control_executor::release_controller(uint64_t controller)
{
  std::lock_guard<std::mutex> lock(mutex);
  // One release per cell and 16 UEs, at the next slot.
  for (unsigned index = 0; index != cells.size(); ++index) {
    cell_state&    cell = cells[index];
    slot_actuation release;
    release.kind          = slot_actuation_kind::lc_delegation;
    release.target        = slot_target::next();
    release.request_id    = rollback_request_bit;
    release.lc_delegation = {};
    const auto flush      = [&]() {
      if (release.lc_delegation.nof_ues != 0 and cell.control != nullptr) {
        static_cast<void>(cell.control->submit(cell.client, release));
      }
      release.lc_delegation = {};
    };
    for (auto it = owners.begin(); it != owners.end();) {
      if (it->second != controller or (it->first >> 24U) != index) {
        ++it;
        continue;
      }
      const uint16_t           ue_index   = static_cast<uint16_t>((it->first >> 8U) & 0xffffU);
      const unsigned           lcid       = it->first & 0xffU;
      lc_delegation_actuation& delegation = release.lc_delegation;
      lc_delegation_entry*     entry      = nullptr;
      for (unsigned i = 0; i != delegation.nof_ues; ++i) {
        if (delegation.ues[i].ue_index == ue_index) {
          entry = &delegation.ues[i];
        }
      }
      if (entry == nullptr) {
        if (delegation.nof_ues == MAX_LC_DELEGATION_UES) {
          flush();
        }
        entry           = &delegation.ues[delegation.nof_ues++];
        entry->ue_index = ue_index;
      }
      entry->dl_lcids_to_release |= uint64_t{1} << lcid;
      it = owners.erase(it);
    }
    flush();
  }
}

bool control_executor::execute_dl_scheduling(const control_request& request,
                                             const dl_sched_ctrl_s& message,
                                             pending_control&       control,
                                             uint64_t               id)
{
  const auto refuse = [&control](control_cause cause, std::string detail) {
    control.result.success = false;
    control.result.cause   = cause;
    control.result.detail  = std::move(detail);
    return false;
  };
  if (request.target.has_value() or request.validity_slots != 0) {
    return refuse(control_cause::message_invalid,
                  "a DL Scheduling Control names its slots: it takes neither a target nor a validity");
  }

  // What the node does not serve, and what the grammar asks for all the same: every slot carries a spatial
  // multiplexing group and a precoder. The node reads a precoder of one coefficient (0, 0) without compression as
  // "the precoding of the DU", and groups that do not overlap as a single-user slot.
  for (const dl_slot_to_be_sched_item_s& slot : message.dl_slot_to_be_sched_list) {
    for (const precoder_item_s& precoder : slot.precoder_list) {
      if (precoder.compression_info.has_value() or precoder.precoder_coeff_list.size() != 1 or
          precoder.precoder_coeff_list[0].precoder_coeff_i != 0 or
          precoder.precoder_coeff_list[0].precoder_coeff_q != 0) {
        return refuse(control_cause::not_supported,
                      "explicit precoders are not served: the node takes the precoder of one coefficient "
                      "(0, 0), which leaves the precoding to the DU");
      }
    }
    for (size_t a = 0; a != slot.pdsch_smg_list.size(); ++a) {
      if (slot.pdsch_smg_list[a].precoder_id >= slot.precoder_list.size()) {
        return refuse(control_cause::message_invalid,
                      "a spatial multiplexing group names a precoder that is not listed");
      }
      for (size_t b = a + 1; b != slot.pdsch_smg_list.size(); ++b) {
        if (overlap(slot.pdsch_smg_list[a], slot.pdsch_smg_list[b])) {
          return refuse(control_cause::not_supported,
                        "spatial multiplexing groups that share resources are not served: the node "
                        "schedules one UE on a resource");
        }
      }
    }
  }

  // The grants of a slot and of a cell travel in one set.
  struct planned_set {
    unsigned              cell       = 0;
    unsigned              slot_index = 0;
    slot_actuation        actuation;
    std::vector<unsigned> grant_indices;
  };
  std::vector<planned_set> planned;
  slot_clock_reading       now{};
  bool                     has_clock   = false;
  int64_t                  first_lead  = std::numeric_limits<int64_t>::max();
  bool                     any_in_time = false;

  control.slots.reserve(message.dl_slot_to_be_sched_list.size());
  for (unsigned slot_index = 0; slot_index != message.dl_slot_to_be_sched_list.size(); ++slot_index) {
    const dl_slot_to_be_sched_item_s& item = message.dl_slot_to_be_sched_list[slot_index];
    control.slots.emplace_back();
    sched_slot& slot      = control.slots.back();
    slot.slot             = item.slot_info;
    slot.nof_csi_rs_bands = static_cast<unsigned>(item.csi_rs_precoding_band_list.size());
    slot.grants.resize(item.dl_grant_list.size());
    bool lead_known = false;

    for (unsigned grant_index = 0; grant_index != item.dl_grant_list.size(); ++grant_index) {
      const dl_grant_item_s& in    = item.dl_grant_list[grant_index];
      grant_state&           grant = slot.grants[grant_index];
      grant.grant_id               = in.grant_id;
      for (const lc_item_s& lc : in.lc_list) {
        grant.lcids.push_back(lc.lc_id);
        grant.requested.push_back(lc.nof_bytes_tb1);
        grant.scheduled.push_back(0);
      }
      const auto skip = [&grant](int64_t cause, const char* reason) {
        grant.done   = true;
        grant.cause  = cause;
        grant.reason = reason;
      };

      // The UE and its cell.
      if (in.ue_id.type().value != asn1::e2sm::ue_id_c::types::gnb_du_ue_id) {
        skip(cause_ue_unavailable, "a UE of a DU is identified by gNB-DU-UEID");
        continue;
      }
      const asn1::e2sm::ue_id_gnb_du_s&  ue_id = in.ue_id.gnb_du_ue_id();
      const std::optional<du_ue_index_t> ue_index =
          resolver != nullptr ? resolver->ue_index(ue_id.gnb_cu_ue_f1ap_id) : std::nullopt;
      cell_state* cell = nullptr;
      if (ue_id.cell_rnti.get() != nullptr) {
        cell = find_cell(ue_id.cell_rnti->cell_global_id);
      } else if (cells.size() == 1) {
        cell = &cells.front();
      }
      if (not ue_index.has_value() or cell == nullptr) {
        skip(cause_ue_unavailable, "the DU has no such UE, or its cell cannot be told");
        continue;
      }
      const unsigned cell_pos   = static_cast<unsigned>(cell - cells.data());
      const uint8_t  numerology = static_cast<uint8_t>(to_numerology_value(cell->cfg.scs));
      if (static_cast<uint8_t>(item.slot_info.scs) != numerology or
          item.slot_info.slot_index >= slots_per_frame(numerology)) {
        return refuse(control_cause::message_invalid,
                      "a slot of the control does not lie on the slot grid of the cell");
      }
      if (not open_cell(*cell)) {
        return refuse(control_cause::overloaded, "the slot mailbox of the cell has no client left");
      }
      slot_clock_reading cell_now;
      if (not cell->control->read_clock(cell_now) or not cell_now.slot.valid()) {
        return refuse(control_cause::not_ready, "the scheduler of the cell has not run a slot yet");
      }
      if (not has_clock) {
        now                 = cell_now;
        has_clock           = true;
        control.result.cell = cell->cfg.cell_index;
        control.result.slot = cell_now.slot;
      }
      const int64_t lead = lead_of(item.slot_info, cell_now.slot);
      if (not lead_known) {
        lead_known = true;
        slot.lead  = lead;
        if (lead < first_lead) {
          first_lead = lead;
          // The latest arrival that the slot allowed: the start of the decision of the slot that lies the minimum lead
          // before it, less one slot, since the lead counts from the slot that the scheduler has started.
          const int64_t slot_ns     = 1'000'000LL >> numerology;
          control.first_deadline_ns = static_cast<int64_t>(cell_now.monotonic_ns) +
                                      (lead - static_cast<int64_t>(cell->control->minimum_lead_slots()) + 1) * slot_ns;
        }
      }
      if (lead >= static_cast<int64_t>(SLOT_DL_GRANT_HORIZON)) {
        return refuse(control_cause::message_invalid,
                      "a slot of the control lies more than 63 slots ahead: the cell keeps the grants of the next 63 "
                      "slots");
      }
      if (lead < static_cast<int64_t>(cell->control->minimum_lead_slots())) {
        skip(cause_too_late, "the slot is closer than the minimum lead of the cell, or has passed");
        continue;
      }
      any_in_time = true;

      // What the node does not serve of a grant.
      slot_dl_grant out{};
      out.grant_id = in.grant_id;
      out.ue_index = static_cast<uint16_t>(*ue_index);
      if (in.bwp_id.value_or(0) != 0) {
        skip(cause_other, "the UE has one DL BWP: the grant names another");
        continue;
      }
      if (std::holds_alternative<semi_persistence_s>(in.dl_ctrl_info_type)) {
        skip(cause_other, "semi-persistent scheduling is not served");
        continue;
      }
      if (const auto* dci = std::get_if<dci_10_s>(&in.dl_ctrl_info_type)) {
        if (dci->use_csi_rnti.has_value()) {
          skip(cause_other, "activation of semi-persistent scheduling with the CS-RNTI is not served");
          continue;
        }
        if (dci->freq_domain_res < 0 or dci->freq_domain_res > std::numeric_limits<uint32_t>::max()) {
          skip(cause_other, "the frequency domain resource is no resource indication value");
          continue;
        }
        out.dci_format    = slot_dl_grant::format_1_0;
        out.freq_resource = static_cast<uint32_t>(dci->freq_domain_res);
        out.time_resource = dci->time_domain_res;
        out.interleaved   = dci->vrb_to_prb_map_interleaved ? 1 : 0;
        out.mcs           = dci->mcs;
        out.rv            = dci->redundancy_version;
      } else {
        const dci_11_s& dci11 = std::get<dci_11_s>(in.dl_ctrl_info_type);
        if (dci11.use_csi_rnti.has_value()) {
          skip(cause_other, "activation of semi-persistent scheduling with the CS-RNTI is not served");
          continue;
        }
        if (dci11.mcs_tb2.has_value() or dci11.redundancy_version_tb2.has_value()) {
          skip(cause_other, "a second transport block is not served: the node transmits one codeword");
          continue;
        }
        if (dci11.carrier_ind.has_value()) {
          skip(cause_other, "cross-carrier scheduling is not served");
          continue;
        }
        if (dci11.tx_cfg_ind.has_value()) {
          skip(cause_other, "the UE has no TCI field in its DCI");
          continue;
        }
        if (dci11.srs_request.has_value() and to_number(*dci11.srs_request) != 0) {
          skip(cause_other, "the DU triggers aperiodic SRS itself");
          continue;
        }
        if (dci11.prb_bundling_size_ind != 0 or dci11.dmrs_seq_init != 0) {
          skip(cause_other, "the UE has static PRB bundling and one DM-RS sequence initialization");
          continue;
        }
        if (dci11.freq_domain_res.nof_bits == 0 or dci11.freq_domain_res.nof_bits > 32) {
          skip(cause_other, "the frequency domain resource has more bits than a DCI of the node");
          continue;
        }
        out.dci_format             = slot_dl_grant::format_1_1;
        out.freq_resource          = to_number(dci11.freq_domain_res);
        out.nof_freq_resource_bits = static_cast<uint8_t>(dci11.freq_domain_res.nof_bits);
        out.time_resource          = dci11.time_domain_res;
        out.interleaved            = dci11.vrb_to_prb_map_interleaved ? 1 : 0;
        out.mcs                    = dci11.mcs_tb1;
        out.rv                     = dci11.redundancy_version_tb1;
        out.antenna_ports          = static_cast<uint8_t>(to_number(dci11.ant_ports));
      }
      if (out.time_resource > 15 or out.mcs > 31 or out.rv > 3) {
        skip(cause_other, "a field of the DCI is outside its range");
        continue;
      }
      // The logical channels: data radio bearers that this controller holds.
      if (in.lc_list.empty() or in.lc_list.size() > MAX_SLOT_DL_GRANT_LCS) {
        skip(cause_other, "a grant serves 1 to 4 logical channels");
        continue;
      }
      bool                    valid = true;
      std::optional<uint64_t> holder;
      for (const lc_item_s& lc : in.lc_list) {
        const auto owner = owners.find(channel_key(cell_pos, *ue_index, lc.lc_id));
        if (owner != owners.end() and owner->second != request.controller) {
          holder = owner->second;
        }
        if (lc.lc_id < first_drb_lcid or lc.lc_id > last_lcid or lc.nof_bytes_tb1 < 0 or lc.nof_bytes_tb2.has_value() or
            owner == owners.end() or owner->second != request.controller) {
          valid = false;
          break;
        }
        slot_dl_grant_lc& out_lc = out.lcs[out.nof_lcs++];
        out_lc.lcid              = lc.lc_id;
        out_lc.nof_bytes =
            static_cast<uint32_t>(std::min<int64_t>(lc.nof_bytes_tb1, std::numeric_limits<uint32_t>::max()));
      }
      if (not valid and holder.has_value()) {
        // Another controller holds the channel: the grant of this one does not reach the scheduler.
        grant.done   = true;
        grant.cause  = cause_other;
        grant.reason = nullptr;
        grant.holder = holder;
        continue;
      }
      if (not valid) {
        skip(cause_other,
             "a logical channel of the grant is not delegated to this controller, or carries bytes of a second "
             "transport block");
        continue;
      }

      // The set of the slot and of the cell with room for the grant.
      planned_set* set = nullptr;
      for (planned_set& candidate : planned) {
        if (candidate.cell == cell_pos and candidate.slot_index == slot_index) {
          set = &candidate;
        }
      }
      if (set != nullptr and set->actuation.dl_grant_set.nof_grants == MAX_SLOT_DL_GRANTS) {
        skip(cause_max_dcis, "the cell executes 16 grants of a controller in a slot");
        continue;
      }
      if (set == nullptr) {
        planned.emplace_back();
        set                                          = &planned.back();
        set->cell                                    = cell_pos;
        set->slot_index                              = slot_index;
        set->actuation.kind                          = slot_actuation_kind::dl_grant_set;
        set->actuation.dl_grant_set                  = {};
        set->actuation.dl_grant_set.retx_grace_slots = config.retx_grace_slots;
        // The slot with its hyper frame: the grants of a slot are kept by its count.
        const slot_point_extended target = to_slot_point_extended(cell_now.slot) + static_cast<uint32_t>(lead);
        set->actuation.target            = slot_target::at(static_cast<uint16_t>(target.hyper_sfn()),
                                                static_cast<uint16_t>(target.sfn()),
                                                static_cast<uint16_t>(target.slot_index()));
      }
      set->actuation.dl_grant_set.grants[set->actuation.dl_grant_set.nof_grants++] = out;
      set->grant_indices.push_back(grant_index);
    }
  }
  if (planned.size() > max_parts) {
    return refuse(control_cause::overloaded, "the control names more slots and cells than a control can");
  }

  // Hand the sets to the scheduler, earliest slot first.
  std::stable_sort(planned.begin(), planned.end(), [&control](const planned_set& a, const planned_set& b) {
    return control.slots[a.slot_index].lead < control.slots[b.slot_index].lead;
  });
  int64_t longest_lead = 0;
  for (planned_set& set : planned) {
    const unsigned part_index       = static_cast<unsigned>(control.parts.size());
    set.actuation.request_id        = (id << 8U) | part_index;
    cell_state&              cell   = cells[set.cell];
    const slot_submit_result result = cell.control->submit(cell.client, set.actuation);
    if (result.status != slot_submit_status::queued) {
      const bool missed = result.status == slot_submit_status::target_slot_missed;
      for (const unsigned grant_index : set.grant_indices) {
        grant_state& grant = control.slots[set.slot_index].grants[grant_index];
        grant.done         = true;
        grant.cause        = missed ? cause_too_late : cause_other;
        grant.reason       = missed ? "the slot is closer than the minimum lead of the cell, or has passed"
                                    : "the slot mailbox of the cell did not take the grants";
      }
      continue;
    }
    counters.nof_grants += set.grant_indices.size();
    longest_lead = std::max(longest_lead, control.slots[set.slot_index].lead);
    part next;
    next.cell          = set.cell;
    next.actuation     = set.actuation;
    next.slot_index    = set.slot_index;
    next.grant_indices = std::move(set.grant_indices);
    control.parts.push_back(std::move(next));
    ++control.nof_waiting;
  }

  if (control.parts.empty()) {
    // Nothing reached the scheduler: the outcome says why, grant by grant.
    conclude_dl_scheduling(control);
    if (has_clock and not any_in_time) {
      control.result.cause  = control_cause::target_missed;
      control.result.detail = "every slot of the control is closer than the minimum lead of the cell, or has passed";
    }
    control.result.success = false;
    return false;
  }
  const uint64_t slot_ns = 1'000'000ULL >> now.slot.numerology;
  control.deadline       = std::chrono::steady_clock::now() + config.outcome_grace +
                     std::chrono::nanoseconds(static_cast<uint64_t>(longest_lead) * slot_ns);
  // The slot of the answer is the first one that the scheduler decides with grants of the control.
  control.result.slot = {};
  return true;
}

void control_executor::handle_grant_record(unsigned                        cell,
                                           const slot_lc_control_record&   record,
                                           std::vector<completed_control>& done) noexcept
{
  const slot_dl_grant_outcome& outcome = record.dl_grants;
  const auto                   it      = pending.find(outcome.request_id >> 8U);
  if (it == pending.end()) {
    return;
  }
  pending_control& control = it->second;
  const unsigned   index   = static_cast<unsigned>(outcome.request_id & 0xffU);
  if (not control.scheduling or index >= control.parts.size() or control.parts[index].state != part::state_t::waiting) {
    return;
  }
  part&       current = control.parts[index];
  sched_slot& slot    = control.slots[current.slot_index];
  try {
    for (unsigned i = 0; i != outcome.nof_grants and i != current.grant_indices.size(); ++i) {
      const slot_dl_grant_result& result = outcome.grants[i];
      grant_state&                grant  = slot.grants[current.grant_indices[i]];
      const auto                  what   = describe(result.status);
      grant.done                         = true;
      grant.executed                     = result.status == slot_dl_grant_status::executed;
      grant.cause                        = what.first;
      grant.reason                       = grant.executed ? nullptr : what.second;
      if (grant.executed) {
        ++counters.nof_grants_executed;
        control.any_executed = true;
        uint64_t carried     = 0;
        for (unsigned lc = 0; lc != result.nof_lcs and lc != grant.scheduled.size(); ++lc) {
          grant.scheduled[lc] = result.lcs[lc].nof_bytes;
          carried += result.lcs[lc].nof_bytes + 3;
        }
        // A transport block that its channels fill has no room for the bytes that are missing.
        grant.block_full = carried + 3 >= result.tbs_bytes;
      }
    }
    if (not slot.has_additional) {
      slot.has_additional = true;
      for (unsigned i = 0; i != outcome.nof_additional; ++i) {
        const slot_dl_additional_alloc& in = outcome.additional[i];
        add_dl_alloc_item_s             out;
        out.nof_bytes_sched = in.nof_bytes;
        if (in.ue_index != slot_dl_additional_alloc::no_ue and resolver != nullptr) {
          if (const auto id = resolver->gnb_cu_ue_f1ap_id(to_du_ue_index(in.ue_index))) {
            asn1::e2sm::ue_id_c ue_id;
            ue_id.set(asn1::e2sm::ue_id_c::types::gnb_du_ue_id);
            ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id = *id;
            out.ue_id                              = std::move(ue_id);
          }
        }
        if (in.lcid != 0) {
          out.lc_id = in.lcid;
        } else {
          // An allocation that is not that of a logical channel states its resources.
          out.start_symbol = in.start_symbol;
          out.nof_symbols  = in.nof_symbols;
          out.start_rb     = in.rb_start;
          out.nof_rbs      = in.nof_rbs;
        }
        slot.additional.push_back(std::move(out));
      }
    }
  } catch (...) {
    // Without memory the outcome lists less.
  }
  if (not control.result.slot.valid()) {
    control.result.cell              = cells[cell].cfg.cell_index;
    control.result.slot              = record.slot;
    control.result.slot_monotonic_ns = record.monotonic_ns;
  }
  if (control.first_deadline_ns.has_value() and
      slot.lead ==
          std::min_element(control.slots.begin(), control.slots.end(), [](const sched_slot& a, const sched_slot& b) {
            return a.lead < b.lead;
          })->lead) {
    // The first slot of the control was decided: the latest arrival that it allowed is known exactly.
    const int64_t slot_ns     = 1'000'000LL >> record.slot.numerology;
    const int64_t min_lead    = cells[cell].control->minimum_lead_slots();
    control.first_deadline_ns = static_cast<int64_t>(record.monotonic_ns) - (min_lead - 1) * slot_ns;
  }
  current.state = part::state_t::applied;
  if (--control.nof_waiting == 0) {
    finish(it, done);
  }
}

void control_executor::conclude_dl_scheduling(pending_control& control)
{
  e2sm_llc_ctrl_outcome_s outcome;
  outcome.ctrl_type                          = e2sm_llc_ctrl_outcome_s::ctrl_type_e::dl_sched_params;
  outcome.dl_sched_params.received_timestamp = control.received;
  // Time between the reception of the control and the latest arrival that its first slot allowed, in units of
  // 2^-15 s. Negative for a control that came too late for its first slot.
  if (control.first_deadline_ns.has_value()) {
    const int64_t margin_ns                        = *control.first_deadline_ns - control.received_monotonic_ns;
    const int64_t units                            = margin_ns >= 0 ? (margin_ns * 32768) / 1'000'000'000LL
                                                                    : -((-margin_ns * 32768 + 999'999'999LL) / 1'000'000'000LL);
    outcome.dl_sched_params.processing_time_margin = static_cast<int16_t>(std::clamp<int64_t>(units, -32767, 32767));
  }

  std::string not_executed;
  for (const sched_slot& slot : control.slots) {
    dl_sched_slot_outcome_item_s item;
    item.slot_info = slot.slot;
    for (const grant_state& grant : slot.grants) {
      dl_grant_outcome_item_s out;
      out.grant_id = grant.grant_id;
      bool fully   = grant.executed;
      for (size_t lc = 0; fully and lc != grant.lcids.size(); ++lc) {
        fully = grant.scheduled[lc] >= grant.requested[lc];
      }
      if (fully) {
        out.execution_level = fully_executed_s{};
      } else {
        not_fully_executed_s partial;
        for (size_t lc = 0; lc != grant.lcids.size(); ++lc) {
          sched_lc_outcome_item_s lc_out;
          lc_out.lc_id           = grant.lcids[lc];
          lc_out.nof_bytes_sched = grant.scheduled[lc];
          // An executed grant misses bytes for want of data, or of room in its transport block. The grammar has no
          // cause for a channel that got its bytes while another of the grant did not: it is stated as "other".
          lc_out.cause = not grant.executed ? (grant.done ? grant.cause : cause_other)
                         : grant.scheduled[lc] >= grant.requested[lc] or grant.block_full ? cause_other
                                                                                          : cause_rlc_queue;
          partial.sched_lc_outcome_list.push_back(lc_out);
        }
        out.execution_level = std::move(partial);
        if (not grant.executed and not_executed.size() < 400) {
          not_executed +=
              (not_executed.empty() ? "grant " : "; grant ") + std::to_string(grant.grant_id) + " of slot " +
              std::to_string(slot.slot.sfn) + "." + std::to_string(slot.slot.slot_index) + ": " +
              (grant.holder.has_value()
                   ? "a logical channel of the grant is held by another controller, " +
                         describe_controller(*grant.holder)
                   : std::string(grant.reason != nullptr ? grant.reason : "the scheduler did not report on its slot"));
        }
      }
      item.dl_grant_outcome_list.push_back(std::move(out));
    }
    item.add_dl_alloc_list = slot.additional;
    // CSI-RS precoding bands are not served: each is listed as not executed, cause "other".
    for (unsigned band = 0; band != slot.nof_csi_rs_bands; ++band) {
      item.csi_rs_precoding_bands_not_executed_list.push_back({static_cast<uint8_t>(band), cause_other});
    }
    outcome.dl_sched_params.sched_slot_outcome_list.push_back(std::move(item));
  }
  if (not pack_octets(control.result.outcome, outcome)) {
    control.result.outcome.clear();
  }
  if (not control.any_executed) {
    // No grant of the control was executed: the control fails, with the outcome that says why.
    if (not control.failed) {
      control.failed       = true;
      control.result.cause = control_cause::refused;
    }
  }
  if (not not_executed.empty()) {
    control.result.detail = std::move(not_executed);
  }
}
