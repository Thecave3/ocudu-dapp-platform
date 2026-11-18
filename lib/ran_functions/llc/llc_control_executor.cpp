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
  return style == control_style::logical_channel_handling;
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
    if (not config.enabled or plane == nullptr or cells.empty()) {
      refuse(control_cause::not_enabled, "the node executes no control of the Lower Layers Control RAN function");
    } else if (not unpack_octets(header, request.header)) {
      refuse(control_cause::header_invalid, "the control header is not an E2SM-LLC-ControlHeader");
    } else if (header.ric_style_type != style_lc_handling or header.ric_ctrl_action_id != action_lc_handling) {
      refuse(control_cause::not_supported,
             "the node serves CONTROL style 1 (Logical Channels Handling Control), action 1, and no other");
    } else if (not unpack_octets(message, request.message)) {
      refuse(control_cause::message_invalid, "the control message is not an E2SM-LLC-ControlMessage");
    } else if (message.ctrl_type != e2sm_llc_ctrl_msg_s::ctrl_type_e::lc_handling_ctrl) {
      refuse(control_cause::message_invalid,
             "the control message of style 1, action 1 holds a logicalChannelHandlingControl");
    } else if (pending.size() >= max_pending) {
      refuse(control_cause::overloaded, "too many controls wait for the scheduler");
    } else {
      // The received timestamp accompanies the answer to every control that the executor could read.
      control.result.outcome = make_lc_handling_outcome(control.received);
      const uint64_t id      = next_id++;
      waits                  = execute_lc_handling(request, message.lc_handling_ctrl, control, id);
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
                      "logical channel " + std::to_string(lc.lc_id) + " of the UE is held by another controller");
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
                      "logical channel " + std::to_string(lc.lc_id) + " of the UE is held by another controller");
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
    for (const delegation_group::ue_entry& ue : group.ues) {
      if ((ue.add & ue.release) != 0) {
        return refuse(control_cause::message_invalid,
                      "a logical channel is both added and released from the same slot");
      }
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
  if ((outcome.request_id & rollback_request_bit) != 0 or outcome.kind != slot_actuation_kind::lc_delegation) {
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

void control_executor::handle_record(unsigned cell, const slot_lc_control_record& record) noexcept
{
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
  slot_lc_control_record records[8];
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
        handle_record(index, records[i]);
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
