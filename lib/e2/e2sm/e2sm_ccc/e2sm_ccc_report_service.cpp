// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "e2sm_ccc_report_service.h"
#include "../e2sm_slice_policy.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

using namespace ocudu;
using namespace asn1::e2sm_ccc;

const char* ocudu::to_string(e2sm_ccc_ratio_attribute attribute)
{
  switch (attribute) {
    case e2sm_ccc_ratio_attribute::max_ratio:
      return "rRMPolicyMaxRatio";
    case e2sm_ccc_ratio_attribute::min_ratio:
      return "rRMPolicyMinRatio";
    case e2sm_ccc_ratio_attribute::dedicated_ratio:
      return "rRMPolicyDedicatedRatio";
  }
  return "";
}

namespace {

/// Appends a default element to an ASN.1 list and returns it.
template <typename List>
auto& append_item(List& list)
{
  list.resize(list.size() + 1);
  return list.back();
}

constexpr e2sm_ccc_ratio_attribute ratio_attributes[] = {e2sm_ccc_ratio_attribute::max_ratio,
                                                         e2sm_ccc_ratio_attribute::min_ratio,
                                                         e2sm_ccc_ratio_attribute::dedicated_ratio};

/// Name of the attribute that identifies the policy. It never changes at run time, and every report carries it.
constexpr const char* member_list_attribute = "rRMPolicyMemberList";

std::optional<nlohmann::ordered_json> parse_json(const byte_buffer& octets)
{
  std::vector<uint8_t> bytes(octets.begin(), octets.end());
  try {
    return nlohmann::ordered_json::parse(std::string(bytes.begin(), bytes.end()));
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
}

byte_buffer to_octets(const nlohmann::ordered_json& json)
{
  const std::string text = json.dump();
  auto buffer = byte_buffer::create(span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
  return buffer.has_value() ? std::move(buffer.value()) : byte_buffer{};
}

/// Reads the cell of an entry, which must be one of the DU.
bool read_cell(const cell_global_id_c&                              source,
               const std::vector<ran_functions::slice_policy_cell>& cells,
               std::optional<nr_cell_global_id_t>&                  cell,
               std::string&                                         detail)
{
  if (source.type() != cell_global_id_c::types::nr_cgi) {
    detail = "the DU has NR cells only";
    return false;
  }
  const nr_cgi_s& nr_cgi = source.nr_cgi();
  auto            plmn   = plmn_identity::parse(nr_cgi.plmn_id.mcc.to_string() + nr_cgi.plmn_id.mnc.to_string());
  auto            nci    = nr_cell_identity::create(nr_cgi.nr_cell_id.to_number());
  if (not plmn.has_value() or not nci.has_value()) {
    detail = "the cell global identity is not valid";
    return false;
  }
  const nr_cell_global_id_t value(plmn.value(), nci.value());
  if (std::none_of(cells.begin(), cells.end(), [&value](const auto& item) { return item.nr_cgi == value; })) {
    detail = "the cell global identity names no cell of the DU";
    return false;
  }
  cell = value;
  return true;
}

/// Reads the name of an attribute into its bit, or zero with the reason when it is not reported.
uint8_t read_attribute(const std::string& name, bool member_list_allowed, std::string& detail)
{
  for (e2sm_ccc_ratio_attribute attribute : ratio_attributes) {
    if (name == to_string(attribute)) {
      return static_cast<uint8_t>(attribute);
    }
  }
  if (member_list_allowed and name == member_list_attribute) {
    return 0;
  }
  detail = "attribute " + name + " of " + e2sm_ccc_o_rrm_policy_ratio + " is not reported: the DU reports " +
           to_string(e2sm_ccc_ratio_attribute::max_ratio) + ", " + to_string(e2sm_ccc_ratio_attribute::min_ratio) +
           " and " + to_string(e2sm_ccc_ratio_attribute::dedicated_ratio);
  return 0xff;
}

bool matches(const e2sm_ccc_cell_selection& selection, const nr_cell_global_id_t& cell)
{
  return not selection.cell.has_value() or *selection.cell == cell;
}

/// Ratios of limits: those of the request that set them, or those that give the RBs.
ran_functions::slice_policy_ratios ratios_of(const rrm_policy_ratio_rb_limits&                        limits,
                                             const std::optional<ran_functions::slice_policy_ratios>& requested,
                                             uint16_t                                                 nof_prbs)
{
  if (requested.has_value()) {
    return *requested;
  }
  return {static_cast<uint8_t>(e2sm_ccc_ratio_of(limits.dedicated(), nof_prbs)),
          static_cast<uint8_t>(e2sm_ccc_ratio_of(limits.min(), nof_prbs)),
          static_cast<uint8_t>(e2sm_ccc_ratio_of(limits.max(), nof_prbs))};
}

/// Mask of the attributes whose limits differ before and after a change.
uint8_t changed_attributes(const ran_functions::slice_policy_member_change& member)
{
  if (not member.before.has_value()) {
    return e2sm_ccc_all_ratio_attributes;
  }
  uint8_t mask = 0;
  if (member.before->max() != member.after.max()) {
    mask |= static_cast<uint8_t>(e2sm_ccc_ratio_attribute::max_ratio);
  }
  if (member.before->min() != member.after.min()) {
    mask |= static_cast<uint8_t>(e2sm_ccc_ratio_attribute::min_ratio);
  }
  if (member.before->dedicated() != member.after.dedicated()) {
    mask |= static_cast<uint8_t>(e2sm_ccc_ratio_attribute::dedicated_ratio);
  }
  return mask;
}

void fill_plmn(plmn_id_s& destination, const plmn_identity& plmn)
{
  destination.mcc_present = true;
  destination.mcc.from_string(plmn.mcc().to_string());
  destination.mnc_present = true;
  destination.mnc.from_string(plmn.mnc().to_string());
}

void fill_ratio(o_rrm_policy_ratio_s&                     destination,
                const rrm_policy_member&                  member,
                const ran_functions::slice_policy_ratios& ratios,
                uint8_t                                   attributes)
{
  rrm_policy_member_s& item = append_item(destination.rrm_policy_member_list);
  item.plmn_id_present      = true;
  fill_plmn(item.plmn_id, member.plmn_id);
  item.snssai_present     = true;
  item.snssai.sst_present = true;
  item.snssai.sst         = member.s_nssai.sst.value();
  if (member.s_nssai.sd.is_set()) {
    item.snssai.sd_present = true;
    item.snssai.sd.from_number(member.s_nssai.sd.value());
  }
  // The limits apply to the RBs of both directions: the structure states no resource type.
  if ((attributes & static_cast<uint8_t>(e2sm_ccc_ratio_attribute::max_ratio)) != 0) {
    destination.rrm_policy_max_ratio_present = true;
    destination.rrm_policy_max_ratio         = ratios.maximum;
  }
  if ((attributes & static_cast<uint8_t>(e2sm_ccc_ratio_attribute::min_ratio)) != 0) {
    destination.rrm_policy_min_ratio_present = true;
    destination.rrm_policy_min_ratio         = ratios.minimum;
  }
  if ((attributes & static_cast<uint8_t>(e2sm_ccc_ratio_attribute::dedicated_ratio)) != 0) {
    destination.rrm_policy_ded_ratio_present = true;
    destination.rrm_policy_ded_ratio         = ratios.dedicated;
  }
}

} // namespace

unsigned ocudu::e2sm_ccc_ratio_of(unsigned rbs, uint16_t nof_prbs)
{
  // The DU truncates ratio * nof_prbs / 100. The ratio whose RBs are nearest is stated, the smallest on a tie: it gives
  // exactly the RBs when they came from a ratio.
  unsigned best      = 0;
  unsigned best_diff = UINT32_MAX;
  for (unsigned ratio = 0; ratio <= 100; ++ratio) {
    const unsigned value = static_cast<unsigned>(static_cast<int>((1.0 * ratio / 100) * nof_prbs));
    const unsigned diff  = value > rbs ? value - rbs : rbs - value;
    if (diff < best_diff) {
      best      = ratio;
      best_diff = diff;
    }
  }
  return best;
}

std::optional<std::vector<e2sm_ccc_cell_selection>>
ocudu::e2sm_ccc_read_event_trigger(const byte_buffer&                                   octets,
                                   const std::vector<ran_functions::slice_policy_cell>& cells,
                                   std::string&                                         detail)
{
  auto json = parse_json(octets);
  if (not json.has_value()) {
    detail = "the event trigger definition is not JSON";
    return std::nullopt;
  }
  ric_event_trigger_definition_s definition;
  asn1::openapi::read_context    ctx;
  if (not asn1::openapi::from_json(*json, definition, ctx)) {
    detail = "the event trigger definition does not read at '" + ctx.path + "'";
    return std::nullopt;
  }
  if (definition.event_trigger_definition_format.type() !=
      event_trigger_definition_format_c::types::event_trigger_definition_format2) {
    detail = "the DU serves event trigger format 2 (cell-level configuration change) only";
    return std::nullopt;
  }
  std::vector<e2sm_ccc_cell_selection> result;
  for (const auto& entry : definition.event_trigger_definition_format.event_trigger_definition_format2()
                               .list_of_cell_level_cfg_structures_for_event_trigger) {
    e2sm_ccc_cell_selection selection;
    if (entry.cell_global_id_present and not read_cell(entry.cell_global_id, cells, selection.cell, detail)) {
      return std::nullopt;
    }
    selection.attributes = 0;
    for (const auto& structure : entry.list_of_ran_cfg_structures_for_event_trigger) {
      if (structure.ran_cfg_structure_name.to_string() != e2sm_ccc_o_rrm_policy_ratio) {
        detail = "configuration structure " + structure.ran_cfg_structure_name.to_string() +
                 " is not reported: the DU reports " + e2sm_ccc_o_rrm_policy_ratio + " only";
        return std::nullopt;
      }
      if (structure.list_of_attributes.size() == 0) {
        selection.attributes = e2sm_ccc_all_ratio_attributes;
      }
      for (const auto& name : structure.list_of_attributes) {
        const uint8_t bit = read_attribute(name.to_string(), false, detail);
        if (bit == 0xff) {
          return std::nullopt;
        }
        selection.attributes |= bit;
      }
    }
    if (selection.attributes == 0) {
      detail = "an entry of the event trigger names no configuration structure";
      return std::nullopt;
    }
    result.push_back(selection);
  }
  if (result.empty()) {
    detail = "the event trigger names no cell-level configuration";
    return std::nullopt;
  }
  return result;
}

std::optional<std::vector<e2sm_ccc_cell_selection>>
ocudu::e2sm_ccc_read_action_definition(const byte_buffer&                                   octets,
                                       const std::vector<ran_functions::slice_policy_cell>& cells,
                                       std::string&                                         detail)
{
  auto json = parse_json(octets);
  if (not json.has_value()) {
    detail = "the action definition is not JSON";
    return std::nullopt;
  }
  ric_action_definition_s     definition;
  asn1::openapi::read_context ctx;
  if (not asn1::openapi::from_json(*json, definition, ctx)) {
    detail = "the action definition does not read at '" + ctx.path + "'";
    return std::nullopt;
  }
  if (definition.ric_style_type != e2sm_ccc_report_style_cell_level or
      definition.action_definition_format.type() != action_definition_format_c::types::action_definition_format2) {
    detail = "the DU serves REPORT style 2 with action definition format 2 (cell-level configuration) only";
    return std::nullopt;
  }
  std::vector<e2sm_ccc_cell_selection> result;
  for (const auto& entry :
       definition.action_definition_format.action_definition_format2().list_of_cell_cfgs_to_be_reported_for_adf) {
    if (entry.cell_global_id_present) {
      e2sm_ccc_cell_selection probe;
      if (not read_cell(entry.cell_global_id, cells, probe.cell, detail)) {
        return std::nullopt;
      }
    }
    for (const auto& structure : entry.list_of_cell_level_ran_cfg_structures_for_adf) {
      if (structure.ran_cfg_structure_name.to_string() != e2sm_ccc_o_rrm_policy_ratio) {
        detail = "configuration structure " + structure.ran_cfg_structure_name.to_string() +
                 " is not reported: the DU reports " + e2sm_ccc_o_rrm_policy_ratio + " only";
        return std::nullopt;
      }
      e2sm_ccc_cell_selection selection;
      if (entry.cell_global_id_present) {
        read_cell(entry.cell_global_id, cells, selection.cell, detail);
      }
      selection.report_all = structure.report_type.value == ran_cfg_structure_for_adf_s::report_type_opts::all;
      if (structure.list_of_attributes.size() != 0) {
        selection.attributes = 0;
        for (const auto& attribute : structure.list_of_attributes) {
          const uint8_t bit = read_attribute(attribute.attribute_name.to_string(), true, detail);
          if (bit == 0xff) {
            return std::nullopt;
          }
          selection.attributes |= bit;
        }
      }
      result.push_back(selection);
    }
  }
  if (result.empty()) {
    detail = "the action definition names no cell-level configuration";
    return std::nullopt;
  }
  return result;
}

std::optional<std::pair<byte_buffer, byte_buffer>>
ocudu::e2sm_ccc_make_change_indication(const e2sm_ccc_report_request&            request,
                                       const ran_functions::slice_policy_change& change)
{
  // The trigger fires when an attribute that it names changed, for a cell that it names.
  bool fired = false;
  for (const auto& trigger : request.triggers) {
    if (not matches(trigger, change.nr_cgi)) {
      continue;
    }
    for (const auto& member : change.members) {
      fired = fired or (changed_attributes(member) & trigger.attributes) != 0;
    }
  }
  if (not fired) {
    return std::nullopt;
  }

  ric_ind_msg_s   message;
  cell_reported_s cell;
  cell.cell_global_id.set_nr_cgi();
  fill_plmn(cell.cell_global_id.nr_cgi().plmn_id, change.nr_cgi.plmn_id);
  cell.cell_global_id.nr_cgi().nr_cell_id.from_number(change.nr_cgi.nci.value());
  for (const auto& member : change.members) {
    // The attributes of the actions that name the cell: all those selected, or those that changed among them.
    const uint8_t changed  = changed_attributes(member);
    uint8_t       selected = 0;
    for (const auto& action : request.actions) {
      if (matches(action, change.nr_cgi)) {
        selected |= action.report_all ? action.attributes : (action.attributes & changed);
      }
    }
    if (selected == 0 or cell.list_of_cfg_structures_reported.size() == 64) {
      continue;
    }
    cfg_structure_s& structure = append_item(cell.list_of_cfg_structures_reported);
    structure.change_type      = member.before.has_value() ? cfg_structure_s::change_type_opts::mod
                                                           : cfg_structure_s::change_type_opts::addition;
    structure.ran_cfg_structure_name.from_string(e2sm_ccc_o_rrm_policy_ratio);
    fill_ratio(structure.values_of_attributes.ran_cfg_structure.set_o_rrm_policy_ratio(),
               member.member,
               ratios_of(member.after, member.after_ratios, change.nof_prbs),
               selected);
    if (member.before.has_value()) {
      structure.old_values_of_attributes_present = true;
      fill_ratio(structure.old_values_of_attributes.ran_cfg_structure.set_o_rrm_policy_ratio(),
                 member.member,
                 ratios_of(*member.before, member.before_ratios, change.nof_prbs),
                 selected);
    }
  }
  if (cell.list_of_cfg_structures_reported.size() == 0) {
    return std::nullopt;
  }
  message.ind_msg_format.set_ind_msg_format2().list_of_cells_reported.push_back(std::move(cell));

  ric_ind_hdr_s header;
  auto&         format1 = header.ind_hdr_format.ind_hdr_format1();
  format1.ind_reason    = e2sm_ccc_ind_hdr_format1_s::ind_reason_opts::upon_change;
  // The event time is the start of the decision of the slot of the application, or the time of the report.
  const uint64_t utc_ns = change.utc_ns != 0
                              ? change.utc_ns
                              : static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                          std::chrono::system_clock::now().time_since_epoch())
                                                          .count());
  const auto     stamp  = e2sm_ntp_timestamp(utc_ns);
  std::copy(stamp.begin(), stamp.end(), format1.event_time.begin());

  nlohmann::ordered_json header_json;
  nlohmann::ordered_json message_json;
  if (not asn1::openapi::to_json(header_json, header) or not asn1::openapi::to_json(message_json, message)) {
    return std::nullopt;
  }
  return std::make_pair(to_octets(header_json), to_octets(message_json));
}

namespace {

/// \brief Report service of one action: one indication per change of the limits in force that its trigger names.
///
/// The slice policy core reports the change from the thread that collected the outcome of the scheduler. The service
/// encodes it there and sends it from the E2 executor.
class e2sm_ccc_report_service final : public e2sm_report_service
{
public:
  e2sm_ccc_report_service(const e2sm_ccc_report_source& source_,
                          e2sm_ccc_report_request       request_,
                          ocudulog::basic_logger&       logger_) :
    source(source_), request(std::move(request_)), logger(logger_), shared(std::make_shared<shared_state>())
  {
  }

  ~e2sm_ccc_report_service() override
  {
    // The core does not call the listener once it is removed. The indications that are still queued for the E2
    // executor find no sender.
    if (listener_id != 0) {
      source.slice_policy->remove_change_listener(listener_id);
    }
    poll_timer.stop();
    shared->sender = nullptr;
  }

  bool start_event_driven_reports(std::unique_ptr<e2sm_indication_sender> sender_) override
  {
    sender         = std::move(sender_);
    shared->sender = sender.get();
    listener_id    = source.slice_policy->add_change_listener(
        [state = shared, req = request, exec = source.e2_exec](const ran_functions::slice_policy_change& change) {
          std::optional<std::pair<byte_buffer, byte_buffer>> indication;
          try {
            indication = e2sm_ccc_make_change_indication(req, change);
          } catch (...) {
            state->count_drop();
            return;
          }
          if (not indication.has_value()) {
            return;
          }
          if (not exec->defer([state,
                               hdr      = std::move(indication->first),
                               msg      = std::move(indication->second),
                               produced = std::chrono::steady_clock::now()]() {
                if (state->sender != nullptr) {
                  state->sender->send_report_made_at(hdr, msg, produced);
                }
              })) {
            state->count_drop();
          }
        });
    if (listener_id == 0) {
      logger.error("E2SM-CCC: the slice policy core reports no change, the subscribed reports cannot start");
      return true;
    }
    // The expiry of a validity is an outcome of the scheduler that nobody else may collect.
    poll_timer = source.timers.create_timer();
    poll_timer.set(source.poll_period, [this]() {
      source.slice_policy->poll();
      poll_timer.run();
    });
    poll_timer.run();
    return true;
  }

  // The reports follow the changes, not the period of the subscription procedure.
  bool        collect_measurements() override { return false; }
  bool        is_ind_msg_ready() override { return false; }
  byte_buffer get_indication_message() override { return {}; }
  byte_buffer get_indication_header() override { return {}; }

private:
  /// State that the listener and the tasks dispatched to the E2 executor share with the service.
  struct shared_state {
    /// Sender of the action, or null once the service is destroyed. Read and written by the E2 executor.
    e2sm_indication_sender* sender = nullptr;
    /// Counts a report that did not reach the E2 executor. The sender lives as long as the listener is registered.
    void count_drop() noexcept
    {
      if (sender != nullptr) {
        sender->count_dropped();
      }
    }
  };

  e2sm_ccc_report_source                  source;
  const e2sm_ccc_report_request           request;
  ocudulog::basic_logger&                 logger;
  std::shared_ptr<shared_state>           shared;
  std::unique_ptr<e2sm_indication_sender> sender;
  uint64_t                                listener_id = 0;
  unique_timer                            poll_timer;
};

} // namespace

std::unique_ptr<e2sm_report_service> ocudu::create_e2sm_ccc_report_service(const e2sm_ccc_report_source& source,
                                                                           e2sm_ccc_report_request       request,
                                                                           ocudulog::basic_logger&       logger)
{
  if (source.slice_policy == nullptr or source.e2_exec == nullptr) {
    return nullptr;
  }
  return std::make_unique<e2sm_ccc_report_service>(source, std::move(request), logger);
}
