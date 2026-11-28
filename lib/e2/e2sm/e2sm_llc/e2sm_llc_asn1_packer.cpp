// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_llc_asn1_packer.h"

using namespace ocudu;

const std::string e2sm_llc_asn1_packer::short_name       = llc::ran_function_short_name;
const std::string e2sm_llc_asn1_packer::oid              = llc::ran_function_oid;
const std::string e2sm_llc_asn1_packer::func_description = llc::ran_function_description;
/// [Implementation-defined] RAN function identifier of E2SM-LLC in this E2 node.
const uint32_t e2sm_llc_asn1_packer::ran_func_id = 5;
const uint32_t e2sm_llc_asn1_packer::revision    = 0;

e2sm_llc_asn1_packer::e2sm_llc_asn1_packer(std::shared_ptr<llc::llc_service> service_, bool control_enabled_) :
  service(std::move(service_)), control_enabled(control_enabled_), logger(ocudulog::fetch_basic_logger("E2SM-LLC"))
{
}

e2sm_action_definition e2sm_llc_asn1_packer::handle_packed_e2sm_action_definition(const byte_buffer& action_definition)
{
  // The core decodes the action definition together with the event trigger of its subscription.
  e2sm_action_definition action_def;
  action_def.service_model = e2sm_service_model_t::LLC;
  return action_def;
}

e2sm_ric_control_request
e2sm_llc_asn1_packer::handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req)
{
  // The core decodes the header and the message: the same octets reach it from the E3 agent.
  e2sm_ric_control_request request = {};
  request.service_model            = e2sm_service_model_t::LLC;
  // E2SM-LLC serves no call process: the RIC Control procedure refuses a control that carries a RIC Call Process ID
  // before it gets here.
  request.ric_call_process_id_present  = false;
  request.ric_ctrl_ack_request_present = req->ric_ctrl_ack_request_present;
  request.ric_ctrl_ack_request         = true;
  if (request.ric_ctrl_ack_request_present) {
    request.ric_ctrl_ack_request = req->ric_ctrl_ack_request.value == asn1::e2ap::ric_ctrl_ack_request_e::ack;
  }
  request.ctrl_hdr_octets.assign(req->ric_ctrl_hdr.begin(), req->ric_ctrl_hdr.end());
  request.ctrl_msg_octets.assign(req->ric_ctrl_msg.begin(), req->ric_ctrl_msg.end());
  return request;
}

e2_ric_control_response e2sm_llc_asn1_packer::pack_ric_control_response(const e2sm_ric_control_response& e2sm_response)
{
  e2_ric_control_response response = {};
  response.success                 = e2sm_response.success;
  const bool has_outcome           = not e2sm_response.ctrl_outcome_octets.empty();
  if (response.success) {
    if (has_outcome) {
      response.ack->ric_ctrl_outcome_present =
          response.ack->ric_ctrl_outcome.append(span<const uint8_t>(e2sm_response.ctrl_outcome_octets));
    }
  } else {
    if (has_outcome) {
      response.failure->ric_ctrl_outcome_present =
          response.failure->ric_ctrl_outcome.append(span<const uint8_t>(e2sm_response.ctrl_outcome_octets));
    }
    response.failure->cause = e2sm_response.cause;
  }
  return response;
}

e2sm_event_trigger_definition
e2sm_llc_asn1_packer::handle_packed_event_trigger_definition(const byte_buffer& event_trigger_definition)
{
  e2sm_event_trigger_definition definition = {};
  definition.ric_service_type              = e2sm_event_trigger_definition::UNKNOWN;
  definition.report_period                 = 0;

  const std::vector<uint8_t> octets(event_trigger_definition.begin(), event_trigger_definition.end());
  llc::subscription_request  request;
  request.event_trigger = octets;
  std::string detail;
  if (service->check(request, &detail) != llc::refusal::none) {
    logger.info("Event trigger definition not supported: {}", detail);
    return definition;
  }
  definition.ric_service_type = e2sm_event_trigger_definition::REPORT;
  // The core makes the reports at their period, for the subscribers of every interface at once.
  definition.event_driven = true;
  return definition;
}

asn1::unbounded_octstring<true> e2sm_llc_asn1_packer::pack_ran_function_description()
{
  asn1::unbounded_octstring<true> ran_function_description;
  const auto&                     octets = service->ran_function_definition(control_enabled);
  if (octets.empty() or not ran_function_description.append(span<const uint8_t>(octets))) {
    logger.error("Failed to pack the E2SM-LLC RAN function description");
    ran_function_description.clear();
  }
  return ran_function_description;
}
