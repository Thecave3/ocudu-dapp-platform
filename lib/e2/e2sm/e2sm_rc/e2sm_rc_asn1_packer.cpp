// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_asn1_packer.h"
#include "e2sm_rc_control_service_impl.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/ocudulog/ocudulog.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

// The IEs are generated from the E2SM v05.00 (2024) release, whose E2SM-RC ASN.1 module header reads
// "{... oran(53148) e2(1) version1(1) e2sm(2) e2sm-RC-IEs(3)}". E2SM-RC has only ever had this one version arc.
const std::string e2sm_rc_asn1_packer::short_name       = "ORAN-E2SM-RC";
const std::string e2sm_rc_asn1_packer::oid              = "1.3.6.1.4.1.53148.1.1.2.3";
const std::string e2sm_rc_asn1_packer::func_description = "RAN Control";
const uint32_t    e2sm_rc_asn1_packer::ran_func_id      = 3;
const uint32_t    e2sm_rc_asn1_packer::revision         = 0;

e2sm_rc_asn1_packer::e2sm_rc_asn1_packer() : logger(ocudulog::fetch_basic_logger("E2SM-RC")) {}

bool e2sm_rc_asn1_packer::add_e2sm_control_service(e2sm_control_service* control_service)
{
  control_services.emplace(control_service->get_style_type(), control_service);
  return true;
}

e2sm_action_definition
e2sm_rc_asn1_packer::handle_packed_e2sm_action_definition(const ocudu::byte_buffer& action_definition)
{
  e2sm_action_definition action_def;
  action_def.service_model = e2sm_service_model_t::RC;
  // The variant holds the definition of E2SM-KPM until the one of E2SM-RC is put in it.
  auto&          definition = action_def.action_definition.emplace<asn1::e2sm::e2sm_rc_action_definition_s>();
  asn1::cbit_ref bref(action_definition);
  if (asn1::unpack(definition, bref) != asn1::OCUDUASN_SUCCESS) {
    ocudulog::fetch_basic_logger("E2SM-RC").info("Failed to unpack E2SM-RC Action Definition");
    // A partly decoded definition is of no service model, as E2SM-KPM marks its own.
    action_def.service_model = e2sm_service_model_t::UNKNOWN_SM;
  }
  return action_def;
}

e2sm_ric_control_request
e2sm_rc_asn1_packer::handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req)
{
  e2sm_ric_control_request ric_control_request     = {};
  ric_control_request.service_model                = e2sm_service_model_t::RC;
  ric_control_request.ric_call_process_id_present  = req->ric_call_process_id_present;
  ric_control_request.ric_ctrl_ack_request_present = req->ric_ctrl_ack_request_present;

  if (ric_control_request.ric_call_process_id_present) {
    ric_control_request.ric_call_process_id = req->ric_call_process_id.to_number();
  }

  // A partly decoded header or message must not reach the control services, so return an empty request, which the
  // procedure rejects.
  asn1::cbit_ref bref_hdr(req->ric_ctrl_hdr);
  asn1::cbit_ref bref_msg(req->ric_ctrl_msg);
  // A header or a message that does not decode leaves the request undecoded: the RIC Control procedure refuses it
  // (control-message-invalid), so that no field of a partly decoded structure is acted upon.
  if (asn1::unpack(std::get<asn1::e2sm::e2sm_rc_ctrl_hdr_s>(ric_control_request.request_ctrl_hdr), bref_hdr) !=
      asn1::OCUDUASN_SUCCESS) {
    logger.info("Failed to unpack E2SM-RC Control Header");
    ric_control_request.decoded = false;
    return ric_control_request;
  }

  if (asn1::unpack(std::get<asn1::e2sm::e2sm_rc_ctrl_msg_s>(ric_control_request.request_ctrl_msg), bref_msg) !=
      asn1::OCUDUASN_SUCCESS) {
    logger.info("Failed to unpack E2SM-RC Control Message");
    ric_control_request.decoded = false;
    return ric_control_request;
  }

  if (ric_control_request.ric_ctrl_ack_request_present) {
    ric_control_request.ric_ctrl_ack_request =
        req->ric_ctrl_ack_request.value == asn1::e2ap::ric_ctrl_ack_request_e::ack;
  }
  return ric_control_request;
}

e2_ric_control_response e2sm_rc_asn1_packer::pack_ric_control_response(const e2sm_ric_control_response& e2sm_response)
{
  e2_ric_control_response e2_control_response = {};

  e2_control_response.success = e2sm_response.success;

  // The outcome is sent only when it holds an outcome of E2SM-RC and packs whole: a cut outcome says less to the RIC
  // than none, and a failure to pack it does not turn an executed control into a failed one.
  ocudu::byte_buffer buf;
  bool               outcome_packed = false;
  if (e2sm_response.ric_ctrl_outcome_present) {
    const auto*   ctrl_outcome = std::get_if<e2sm_rc_ctrl_outcome_s>(&e2sm_response.ric_ctrl_outcome);
    asn1::bit_ref bref(buf);
    if (ctrl_outcome == nullptr) {
      ocudulog::fetch_basic_logger("E2SM-RC").error("The E2SM-RC control response holds no outcome of E2SM-RC");
    } else if (asn1::pack(bref, *ctrl_outcome) != asn1::OCUDUASN_SUCCESS) {
      ocudulog::fetch_basic_logger("E2SM-RC").error("Failed to pack E2SM-RC RIC Control Outcome");
    } else {
      outcome_packed = true;
    }
  }
  auto& outcome_present = e2_control_response.success ? e2_control_response.ack->ric_ctrl_outcome_present
                                                      : e2_control_response.failure->ric_ctrl_outcome_present;
  auto& outcome         = e2_control_response.success ? e2_control_response.ack->ric_ctrl_outcome
                                                      : e2_control_response.failure->ric_ctrl_outcome;
  if (outcome_packed) {
    if (outcome.resize(buf.length())) {
      std::copy(buf.begin(), buf.end(), outcome.begin());
      outcome_present = true;
    } else {
      ocudulog::fetch_basic_logger("E2SM-RC").error("Failed to resize E2SM-RC RIC Control Outcome");
    }
  }
  if (not e2_control_response.success) {
    e2_control_response.failure->cause = e2sm_response.cause;
  }

  return e2_control_response;
}

void e2sm_rc_asn1_packer::add_report_style(
    const ran_function_definition_report_item_s&              report_style,
    const ran_function_definition_event_trigger_style_item_s& event_trigger_style)
{
  report_styles.push_back(report_style);
  const bool listed =
      std::any_of(event_trigger_styles.begin(), event_trigger_styles.end(), [&event_trigger_style](const auto& item) {
        return item.ric_event_trigger_style_type == event_trigger_style.ric_event_trigger_style_type;
      });
  if (not listed) {
    event_trigger_styles.push_back(event_trigger_style);
  }
}

void e2sm_rc_asn1_packer::add_query_style(const ran_function_definition_query_item_s& query_style)
{
  query_styles.push_back(query_style);
}

void e2sm_rc_asn1_packer::set_report_core(std::shared_ptr<ran_functions::ran_function_core> core)
{
  report_core = std::move(core);
  if (report_core == nullptr) {
    return;
  }
  // The REPORT styles of the core join the definition with the event trigger style that each supports.
  const auto& octets = report_core->definition().encoded;
  auto        buffer = byte_buffer::create(span<const uint8_t>(octets));
  if (not buffer.has_value()) {
    return;
  }
  e2sm_rc_ran_function_definition_s reports;
  asn1::cbit_ref                    bref(buffer.value());
  if (asn1::unpack(reports, bref) != asn1::OCUDUASN_SUCCESS) {
    return;
  }
  const auto& triggers = reports.ran_function_definition_event_trigger;
  for (const auto& style : reports.ran_function_definition_report.ric_report_style_list) {
    for (const auto& trigger : triggers.ric_event_trigger_style_list) {
      if (trigger.ric_event_trigger_style_type == style.ric_supported_event_trigger_style_type) {
        add_report_style(style, trigger);
      }
    }
  }
  for (const auto& process : triggers.ran_call_process_types_list) {
    call_process_types.push_back(process);
  }
  if (reports.ran_function_definition_query.is_present()) {
    for (const auto& style : reports.ran_function_definition_query->ric_query_style_list) {
      add_query_style(style);
    }
  }
}

e2sm_event_trigger_definition
e2sm_rc_asn1_packer::handle_packed_event_trigger_definition(const ocudu::byte_buffer& event_trigger_definition)
{
  e2sm_event_trigger_definition definition{e2sm_event_trigger_definition::UNKNOWN, 0};
  e2sm_rc_event_trigger_s       trigger;
  asn1::cbit_ref                bref(event_trigger_definition);
  if (asn1::unpack(trigger, bref) != asn1::OCUDUASN_SUCCESS) {
    return definition;
  }
  // An event trigger is served when a REPORT style that the node advertises supports its format.
  const auto format = static_cast<int64_t>(trigger.ric_event_trigger_formats.type().to_number());
  for (const auto& style : event_trigger_styles) {
    if (style.ric_event_trigger_format_type == format) {
      definition.ric_service_type = e2sm_event_trigger_definition::REPORT;
      definition.event_driven     = true;
    }
  }
  return definition;
}

asn1::unbounded_octstring<true> e2sm_rc_asn1_packer::pack_ran_function_description()
{
  e2sm_rc_ran_function_definition_s ran_function_desc;
  ran_function_desc.ran_function_definition_report_present        = false;
  ran_function_desc.ran_function_definition_policy_present        = false;
  ran_function_desc.ran_function_definition_insert_present        = false;
  ran_function_desc.ran_function_definition_event_trigger_present = false;
  ran_function_desc.ran_function_definition_ctrl_present          = false;

  ran_function_desc.ran_function_name.ran_function_short_name.resize(short_name.size());
  ran_function_desc.ran_function_name.ran_function_e2sm_o_id.resize(oid.size());
  ran_function_desc.ran_function_name.ran_function_description.resize(func_description.size());

  ran_function_desc.ran_function_name.ran_function_short_name.from_string(short_name.c_str());
  ran_function_desc.ran_function_name.ran_function_e2sm_o_id.from_string(oid.c_str());
  ran_function_desc.ran_function_name.ran_function_description.from_string(func_description.c_str());
  for (const auto& style : event_trigger_styles) {
    ran_function_desc.ran_function_definition_event_trigger_present = true;
    ran_function_desc.ran_function_definition_event_trigger.ric_event_trigger_style_list.push_back(style);
  }
  for (const auto& process : call_process_types) {
    ran_function_desc.ran_function_definition_event_trigger.ran_call_process_types_list.push_back(process);
  }
  for (const auto& style : report_styles) {
    ran_function_desc.ran_function_definition_report_present = true;
    ran_function_desc.ran_function_definition_report.ric_report_style_list.push_back(style);
  }
  for (auto const& x : control_services) {
    ran_function_desc.ran_function_definition_ctrl_present = true;
    e2sm_control_service*               control_service    = x.second;
    ran_function_definition_ctrl_item_s ran_function_definition_ctrl_item =
        control_service->get_control_style_definition();
    ran_function_desc.ran_function_definition_ctrl.ric_ctrl_style_list.push_back(ran_function_definition_ctrl_item);
  }
  if (not query_styles.empty()) {
    auto* query = new ran_function_definition_query_s;
    for (const auto& style : query_styles) {
      query->ric_query_style_list.push_back(style);
    }
    ran_function_desc.ran_function_definition_query.reset(query);
  }
  asn1::unbounded_octstring<true> ran_function_description;

  ocudu::byte_buffer buf;
  asn1::bit_ref      bref(buf);
  if (asn1::pack(bref, ran_function_desc) != asn1::OCUDUASN_SUCCESS) {
    fmt::println("Failed to pack E2SM RC RAN Function Description");
    return ran_function_description;
  }

  if (!ran_function_description.resize(buf.length())) {
    fmt::println("Failed to resize E2SM RC RAN Function Description");
    return ran_function_description;
  }
  std::copy(buf.begin(), buf.end(), ran_function_description.begin());
  return ran_function_description;
}
