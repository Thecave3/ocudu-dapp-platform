// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_node_info_report.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include <algorithm>
#include <map>

using namespace asn1::e2sm;
using namespace ocudu;

namespace {

/// Reads an NR CGI of E2SM. Returns nothing for another kind of cell or an invalid identity.
std::optional<nr_cell_global_id_t> read_cgi(const cgi_c& cgi)
{
  if (cgi.type().value != cgi_c::types_opts::nr_cgi) {
    return std::nullopt;
  }
  std::array<uint8_t, 3> plmn_bytes;
  std::copy(cgi.nr_cgi().plmn_id.begin(), cgi.nr_cgi().plmn_id.end(), plmn_bytes.begin());
  auto plmn = plmn_identity::from_bytes(plmn_bytes);
  auto nci  = nr_cell_identity::create(cgi.nr_cgi().nr_cell_id.to_number());
  if (not plmn.has_value() or not nci.has_value()) {
    return std::nullopt;
  }
  return nr_cell_global_id_t{plmn.value(), nci.value()};
}

void fill_cgi(cgi_c& cgi, const nr_cell_global_id_t& value)
{
  auto&      nr_cgi = cgi.set_nr_cgi();
  const auto bytes  = value.plmn_id.to_bytes();
  std::copy(bytes.begin(), bytes.end(), nr_cgi.plmn_id.begin());
  nr_cgi.nr_cell_id.from_number(value.nci.value());
}

template <typename T>
std::optional<byte_buffer> pack(const T& message)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (asn1::pack(bref, message) != asn1::OCUDUASN_SUCCESS) {
    return std::nullopt;
  }
  return buffer;
}

bool selects(const e2sm_rc_node_info_trigger& trigger, const nr_cell_global_id_t& cell)
{
  return not trigger.cell.has_value() or *trigger.cell == cell;
}

} // namespace

std::optional<std::vector<e2sm_rc_node_info_trigger>>
ocudu::e2sm_rc_read_node_info_event_trigger(const byte_buffer& octets, std::string& detail)
{
  e2sm_rc_event_trigger_s trigger;
  asn1::cbit_ref          bref(octets);
  if (asn1::unpack(trigger, bref) != asn1::OCUDUASN_SUCCESS) {
    detail = "the event trigger definition does not decode";
    return std::nullopt;
  }
  if (trigger.ric_event_trigger_formats.type().value !=
      e2sm_rc_event_trigger_s::ric_event_trigger_formats_c_::types_opts::event_trigger_format3) {
    detail = "the event trigger is not of format 3, E2 Node Information Change";
    return std::nullopt;
  }
  std::vector<e2sm_rc_node_info_trigger> result;
  for (const auto& item : trigger.ric_event_trigger_formats.event_trigger_format3().e2_node_info_change_list) {
    e2sm_rc_node_info_trigger entry;
    entry.condition_id = item.ric_event_trigger_condition_id;
    if (item.e2_node_info_change_id == static_cast<uint16_t>(e2sm_rc_node_info_change_id::cell_configuration)) {
      entry.change = e2sm_rc_node_info_change_id::cell_configuration;
    } else if (item.e2_node_info_change_id == static_cast<uint16_t>(e2sm_rc_node_info_change_id::cell_deletion)) {
      entry.change = e2sm_rc_node_info_change_id::cell_deletion;
    } else {
      detail = fmt::format("E2 Node Information Change ID {} is not served", item.e2_node_info_change_id);
      return std::nullopt;
    }
    if (item.lc_or_present) {
      detail = "a logical OR between E2 Node Information Changes is not served";
      return std::nullopt;
    }
    if (item.associated_cell_info_present) {
      // Every cell of the list is a trigger of its own, under the same condition.
      for (const auto& cell : item.associated_cell_info.cell_info_list) {
        if (cell.cell_type.type().value !=
                event_trigger_cell_info_item_s::cell_type_c_::types_opts::cell_type_choice_individual or
            cell.lc_or_present) {
          detail = "only individual cells are served in the associated cell information";
          return std::nullopt;
        }
        auto cgi = read_cgi(cell.cell_type.cell_type_choice_individual().cell_global_id);
        if (not cgi.has_value()) {
          detail = "the associated cell is not an NR cell";
          return std::nullopt;
        }
        entry.cell = cgi;
        result.push_back(entry);
      }
      continue;
    }
    result.push_back(entry);
  }
  if (result.empty()) {
    detail = "the event trigger names no change";
    return std::nullopt;
  }
  return result;
}

std::optional<e2sm_rc_node_info_request>
ocudu::e2sm_rc_read_node_info_action_definition(const byte_buffer&                     octets,
                                                std::vector<e2sm_rc_node_info_trigger> triggers,
                                                std::string&                           detail)
{
  e2sm_rc_action_definition_s action;
  asn1::cbit_ref              bref(octets);
  if (asn1::unpack(action, bref) != asn1::OCUDUASN_SUCCESS) {
    detail = "the action definition does not decode";
    return std::nullopt;
  }
  if (action.ric_style_type != e2sm_rc_report_style_node_info or
      action.ric_action_definition_formats.type().value !=
          e2sm_rc_action_definition_s::ric_action_definition_formats_c_::types_opts::action_definition_format1) {
    detail = "the action is not of REPORT style 3 with action definition format 1";
    return std::nullopt;
  }
  e2sm_rc_node_info_request request;
  request.triggers = std::move(triggers);
  for (const auto& item : action.ric_action_definition_formats.action_definition_format1().ran_p_to_be_reported_list) {
    if (item.ran_param_id == static_cast<uint64_t>(e2sm_rc_node_info_param::cell_deleted)) {
      request.report_deleted = true;
    } else if (item.ran_param_id != static_cast<uint64_t>(e2sm_rc_node_info_param::cell_context_info)) {
      detail = fmt::format("RAN parameter {} is not reported", item.ran_param_id);
      return std::nullopt;
    }
  }
  const bool deletion_triggered =
      std::any_of(request.triggers.begin(), request.triggers.end(), [](const e2sm_rc_node_info_trigger& trigger) {
        return trigger.change == e2sm_rc_node_info_change_id::cell_deletion;
      });
  if (deletion_triggered and not request.report_deleted) {
    detail = "a cell deletion is reported with the Cell Deleted parameter, which the action does not list";
    return std::nullopt;
  }
  return request;
}

std::vector<std::pair<byte_buffer, byte_buffer>>
ocudu::e2sm_rc_make_node_info_indications(const e2sm_rc_node_info_request& request,
                                          const e2sm_rc_node_info_change&  change)
{
  // The cells of each condition, in the order of the triggers.
  std::map<uint32_t, e2sm_rc_ind_msg_format3_s> by_condition;
  std::vector<uint32_t>                         order;
  const auto                                    list_of = [&](uint32_t condition) -> e2sm_rc_ind_msg_format3_s& {
    if (by_condition.count(condition) == 0) {
      order.push_back(condition);
    }
    return by_condition[condition];
  };
  for (const auto& trigger : request.triggers) {
    if (trigger.change == e2sm_rc_node_info_change_id::cell_configuration) {
      for (const auto& cell : change.changed) {
        if (not selects(trigger, cell.nr_cgi)) {
          continue;
        }
        e2sm_rc_ind_msg_format3_item_s item;
        fill_cgi(item.cell_global_id, cell.nr_cgi);
        if (not item.cell_context_info.append(cell.served_cell_info) or not item.mib.append(cell.mib)) {
          // No buffer for the octets of the cell: it is left out of this report.
          continue;
        }
        list_of(trigger.condition_id).cell_info_list.push_back(item);
      }
    } else if (request.report_deleted) {
      for (const auto& cell : change.deleted) {
        if (not selects(trigger, cell)) {
          continue;
        }
        e2sm_rc_ind_msg_format3_item_s item;
        fill_cgi(item.cell_global_id, cell);
        item.cell_deleted_present = true;
        item.cell_deleted         = true;
        list_of(trigger.condition_id).cell_info_list.push_back(item);
      }
    }
  }

  std::vector<std::pair<byte_buffer, byte_buffer>> indications;
  for (uint32_t condition : order) {
    e2sm_rc_ind_hdr_s header;
    auto&             format1                      = header.ric_ind_hdr_formats.set_ind_hdr_format1();
    format1.ric_event_trigger_condition_id_present = true;
    format1.ric_event_trigger_condition_id         = condition;
    e2sm_rc_ind_msg_s message;
    message.ric_ind_msg_formats.set_ind_msg_format3() = by_condition[condition];
    auto hdr                                          = pack(header);
    auto msg                                          = pack(message);
    if (hdr.has_value() and msg.has_value()) {
      indications.emplace_back(std::move(*hdr), std::move(*msg));
    }
  }
  return indications;
}

ran_function_definition_report_item_s ocudu::e2sm_rc_node_info_report_style()
{
  ran_function_definition_report_item_s style;
  style.ric_report_style_type = e2sm_rc_report_style_node_info;
  style.ric_report_style_name.from_string("E2 Node Information");
  style.ric_supported_event_trigger_style_type = e2sm_rc_event_trigger_style_node_info;
  style.ric_report_action_format_type          = 1;
  style.ric_ind_hdr_format_type                = 1;
  style.ric_ind_msg_format_type                = 3;
  for (const auto& [id, name] : {std::pair<e2sm_rc_node_info_param, const char*>{
                                     e2sm_rc_node_info_param::cell_context_info, "Cell Context Information"},
                                 {e2sm_rc_node_info_param::cell_deleted, "Cell Deleted"}}) {
    report_ran_param_item_s param;
    param.ran_param_id = static_cast<uint64_t>(id);
    param.ran_param_name.from_string(name);
    style.ran_report_params_list.push_back(param);
  }
  return style;
}

ran_function_definition_event_trigger_style_item_s ocudu::e2sm_rc_node_info_event_trigger_style()
{
  ran_function_definition_event_trigger_style_item_s style;
  style.ric_event_trigger_style_type = e2sm_rc_event_trigger_style_node_info;
  style.ric_event_trigger_style_name.from_string("E2 Node Information Change");
  style.ric_event_trigger_format_type = 3;
  return style;
}

namespace {

/// \brief Report service of one action: the cells known when the subscription starts, then one report per change.
///
/// The source reports a change from the thread that updated it. The service encodes it there and sends it from the
/// E2 executor.
class e2sm_rc_node_info_report_service final : public e2sm_report_service
{
public:
  e2sm_rc_node_info_report_service(std::shared_ptr<e2sm_rc_node_info_source> source_,
                                   task_executor&                            e2_exec_,
                                   e2sm_rc_node_info_request                 request_) :
    source(std::move(source_)),
    e2_exec(e2_exec_),
    request(std::move(request_)),
    shared(std::make_shared<shared_state>())
  {
  }

  ~e2sm_rc_node_info_report_service() override
  {
    if (listener_id != 0) {
      source->remove_listener(listener_id);
    }
    // The indications still queued for the E2 executor find no sender.
    shared->sender = nullptr;
  }

  bool start_event_driven_reports(std::unique_ptr<e2sm_indication_sender> sender_) override
  {
    sender         = std::move(sender_);
    shared->sender = sender.get();
    auto deliver   = [state = shared, req = request, exec = &e2_exec](const e2sm_rc_node_info_change& change) {
      std::vector<std::pair<byte_buffer, byte_buffer>> indications;
      try {
        indications = e2sm_rc_make_node_info_indications(req, change);
      } catch (...) {
        state->count_drop();
        return;
      }
      auto produced = std::chrono::steady_clock::now();
      for (auto& indication : indications) {
        if (not exec->defer([state, hdr = std::move(indication.first), msg = std::move(indication.second), produced]() {
              if (state->sender != nullptr) {
                state->sender->send_report_made_at(hdr, msg, produced);
              }
            })) {
          state->count_drop();
        }
      }
    };
    listener_id = source->add_listener(deliver);
    // The cells known now are reported once, after the RIC Subscription Response that the E2 executor sends first.
    e2sm_rc_node_info_change initial;
    initial.changed = source->cells();
    if (not initial.changed.empty()) {
      deliver(initial);
    }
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
    void                    count_drop() noexcept
    {
      if (sender != nullptr) {
        sender->count_dropped();
      }
    }
  };

  std::shared_ptr<e2sm_rc_node_info_source> source;
  task_executor&                            e2_exec;
  const e2sm_rc_node_info_request           request;
  std::shared_ptr<shared_state>             shared;
  std::unique_ptr<e2sm_indication_sender>   sender;
  uint64_t                                  listener_id = 0;
};

} // namespace

std::unique_ptr<e2sm_report_service>
ocudu::create_e2sm_rc_node_info_report_service(std::shared_ptr<e2sm_rc_node_info_source> source,
                                               task_executor&                            e2_exec,
                                               e2sm_rc_node_info_request                 request)
{
  if (source == nullptr) {
    return nullptr;
  }
  return std::make_unique<e2sm_rc_node_info_report_service>(std::move(source), e2_exec, std::move(request));
}
