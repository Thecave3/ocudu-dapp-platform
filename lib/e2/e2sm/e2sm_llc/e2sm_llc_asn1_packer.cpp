// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "e2sm_llc_asn1_packer.h"

using namespace ocudu;

const std::string e2sm_llc_asn1_packer::short_name       = llc::ran_function_short_name;
const std::string e2sm_llc_asn1_packer::oid              = llc::ran_function_oid;
const std::string e2sm_llc_asn1_packer::func_description = llc::ran_function_description;
/// [Implementation-defined] RAN function identifier of E2SM-LLC in this E2 node.
const uint32_t e2sm_llc_asn1_packer::ran_func_id = 5;
const uint32_t e2sm_llc_asn1_packer::revision    = 0;

e2sm_llc_asn1_packer::e2sm_llc_asn1_packer(std::shared_ptr<llc::llc_service> service_) :
  service(std::move(service_)), logger(ocudulog::fetch_basic_logger("E2SM-LLC"))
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
  // No CONTROL service is implemented: the request matches no control service of the function.
  e2sm_ric_control_request ric_control_request = {};
  ric_control_request.service_model            = e2sm_service_model_t::LLC;
  return ric_control_request;
}

e2_ric_control_response e2sm_llc_asn1_packer::pack_ric_control_response(const e2sm_ric_control_response& e2sm_response)
{
  e2_ric_control_response e2_control_response = {};
  e2_control_response.success                 = false;
  e2_control_response.failure->cause          = e2sm_response.cause;
  return e2_control_response;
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
  const auto&                     octets = service->ran_function_definition();
  if (octets.empty() or not ran_function_description.append(span<const uint8_t>(octets))) {
    logger.error("Failed to pack the E2SM-LLC RAN function description");
    ran_function_description.clear();
  }
  return ran_function_description;
}
