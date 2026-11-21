// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_ric_control_procedure.h"
#include "ocudu/ran_functions/function_counters.h"

using namespace ocudu;
using namespace asn1::e2ap;
using namespace asn1::e2sm;

/// Builds a RIC Control Failure response with the given RIC Request cause.
static e2_ric_control_response make_ric_request_failure(cause_ric_request_e::options cause)
{
  e2_ric_control_response response          = {};
  response.success                          = false;
  response.failure->cause.set_ric_request() = cause;
  return response;
}

e2ap_ric_control_procedure::e2ap_ric_control_procedure(const e2_ric_control_request& request_,
                                                       e2_message_notifier&          notif_,
                                                       e2sm_manager&                 e2sm_mng_,
                                                       ocudulog::basic_logger&       logger_,
                                                       const e2_ric_authority*       authority_) :
  logger(logger_),
  authority(authority_ != nullptr ? *authority_ : e2_ric_authority::unrestricted()),
  ric_notif(notif_),
  e2sm_mng(e2sm_mng_),
  e2_request(request_)
{
}

void e2ap_ric_control_procedure::operator()(coro_context<async_task<void>>& ctx)
{
  CORO_BEGIN(ctx);
  e2sm_iface = e2sm_mng.get_e2sm_interface(e2_request.request->ran_function_id);

  if (!e2sm_iface) {
    logger.error("RAN function ID not supported");
    send_e2_ric_control_failure(e2_request,
                                make_ric_request_failure(cause_ric_request_e::options::ran_function_id_invalid));
    count_control(false, std::nullopt);
    audit_refusal("RAN function ID not supported");
    CORO_EARLY_RETURN();
  }

  // A RIC Call Process ID names a call process that an INSERT of the function started. A function that serves controls
  // and no call process refuses it here, before its service model decodes or dispatches anything; the failure echoes
  // the identifier. A function that serves no control answers as for any control below.
  if (e2_request.request->ric_call_process_id_present and e2sm_iface->serves_controls() and
      not e2sm_iface->serves_call_processes()) {
    logger.info("RIC Control Request carries a RIC Call Process ID and RAN function {} serves no call process",
                e2_request.request->ran_function_id);
    send_e2_ric_control_failure(e2_request,
                                make_ric_request_failure(cause_ric_request_e::options::ric_call_process_id_invalid));
    count_control(false, std::nullopt);
    audit_refusal("RIC call process ID invalid");
    CORO_EARLY_RETURN();
  }

  ric_ctrl_req = e2sm_iface->get_e2sm_packer().handle_packed_ric_control_request(e2_request.request);
  // The cores tell the controls of several RICs apart by the index of the RIC.
  ric_ctrl_req.ric_index = authority.ric_index;

  if (not ric_ctrl_req.decoded) {
    logger.info("RIC Control Request refused: its header or message does not decode in RAN function {}",
                e2_request.request->ran_function_id);
    send_e2_ric_control_failure(e2_request, make_ric_request_failure(cause_ric_request_e::options::ctrl_msg_invalid));
    count_control(false, std::nullopt);
    audit_refusal("control header or message does not decode");
    CORO_EARLY_RETURN();
  }

  control_service = e2sm_iface->get_e2sm_control_service(ric_ctrl_req);

  if (!control_service) {
    logger.error("RIC Control Service not supported");
    send_e2_ric_control_failure(e2_request,
                                make_ric_request_failure(cause_ric_request_e::options::action_not_supported));
    count_control(false, std::nullopt);
    audit_refusal("RIC Control Service not supported");
    CORO_EARLY_RETURN();
  }

  // The role of the RIC grants the CONTROL style; a service that serves several styles names none before its model
  // decodes the header, and is granted only with every style of its function.
  // A style whose request runs the actions of other styles, such as the Multiple Actions Control of E2SM-RC, is
  // granted only with each of them.
  if ((control_service->get_style_type() != 0
           ? not authority.grant.may_control(static_cast<uint16_t>(e2_request.request->ran_function_id),
                                             static_cast<uint16_t>(control_service->get_style_type()))
           : not authority.grant.may_control_all(static_cast<uint16_t>(e2_request.request->ran_function_id))) or
      not indicated_styles_granted()) {
    logger.warning(
        "RIC Control Request refused: the role of the Near-RT RIC does not grant style {} of RAN function {}",
        control_service->get_style_type(),
        e2_request.request->ran_function_id);
    // O-RAN.WG3.TS.E2AP has no cause for authority: the configuration of the node, which O&M sets, refuses it.
    {
      e2_ric_control_response refusal         = {};
      refusal.success                         = false;
      refusal.failure->cause.set_misc().value = cause_misc_e::om_intervention;
      send_e2_ric_control_failure(e2_request, refusal);
    }
    count_control(false, std::nullopt);
    audit_refusal("the role of the RIC does not grant this control", ran_functions::audit_refusal::control_not_granted);
    CORO_EARLY_RETURN();
  }

  if (!control_service->control_action_served(ric_ctrl_req)) {
    logger.info("RIC Control Request names an action that the RAN function does not serve");
    send_e2_ric_control_failure(e2_request,
                                make_ric_request_failure(cause_ric_request_e::options::action_not_supported));
    count_control(false, std::nullopt);
    audit_refusal("action not served");
    CORO_EARLY_RETURN();
  }

  if (!control_service->control_request_supported(ric_ctrl_req)) {
    logger.error("RIC Control Request not supported");
    send_e2_ric_control_failure(e2_request, make_ric_request_failure(cause_ric_request_e::options::ctrl_msg_invalid));
    count_control(false, std::nullopt);
    audit_refusal("control message invalid");
    CORO_EARLY_RETURN();
  }

  CORO_AWAIT_VALUE(e2sm_response, control_service->execute_control_request(ric_ctrl_req));
  count_control(e2sm_response.success, e2sm_response.applied_slot);
  authority.audit(ran_functions::audit_event::control,
                  static_cast<uint16_t>(e2_request.request->ran_function_id),
                  static_cast<uint16_t>(control_service->get_style_type()),
                  e2sm_response.success,
                  e2sm_response.detail.empty()
                      ? std::string(e2sm_response.success ? "applied" : "failed")
                      : std::string(e2sm_response.success ? "applied: " : "failed: ") + e2sm_response.detail,
                  e2sm_response.applied_slot);
  e2_response = e2sm_iface->get_e2sm_packer().pack_ric_control_response(e2sm_response);
  if (!e2_response.success) {
    // The RIC Control Ack Request IE does not affect the failure.
    // See O-RAN.WG3.TS.E2AP-R005-v09.00, Section 8.2.4.3.
    send_e2_ric_control_failure(e2_request, e2_response);
    CORO_EARLY_RETURN();
  }

  // Only "NoAck" suppresses the acknowledge, and an absent IE counts as "Ack".
  // See O-RAN.WG3.TS.E2AP-R005-v09.00, Section 8.2.4.2.
  if (!ric_ctrl_req.ric_ctrl_ack_request_present or ric_ctrl_req.ric_ctrl_ack_request) {
    send_e2_ric_control_acknowledge(e2_request, e2_response);
  }
  CORO_RETURN();
}

void e2ap_ric_control_procedure::send_e2_ric_control_acknowledge(const e2_ric_control_request&  ctrl_request,
                                                                 const e2_ric_control_response& ctrl_response)
{
  e2_message msg;
  msg.pdu.set_successful_outcome();
  logger.info("Sending E2 RIC Control Acknowledge");
  msg.pdu.successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  ric_ctrl_ack_s& ack              = msg.pdu.successful_outcome().value.ric_ctrl_ack();
  ack->ric_request_id              = ctrl_request.request->ric_request_id;
  ack->ran_function_id             = ctrl_request.request->ran_function_id;
  ack->ric_call_process_id_present = false;
  if (ctrl_request.request->ric_call_process_id_present) {
    ack->ric_call_process_id_present = true;
    ack->ric_call_process_id         = ctrl_request.request->ric_call_process_id;
  }
  ack->ric_ctrl_outcome_present = false;
  if (ctrl_response.ack->ric_ctrl_outcome_present) {
    ack->ric_ctrl_outcome_present = true;
    ack->ric_ctrl_outcome         = ctrl_response.ack->ric_ctrl_outcome;
  }
  ric_notif.on_new_message(msg);
}

void e2ap_ric_control_procedure::send_e2_ric_control_failure(const e2_ric_control_request&  ctrl_request,
                                                             const e2_ric_control_response& ctrl_response)
{
  e2_message msg;
  msg.pdu.set_unsuccessful_outcome();
  logger.info("Sending E2 RIC Control Failure");
  msg.pdu.unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  ric_ctrl_fail_s& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  fail->ric_request_id  = ctrl_request.request->ric_request_id;
  fail->ran_function_id = ctrl_request.request->ran_function_id;
  if (ctrl_request.request->ric_call_process_id_present) {
    fail->ric_call_process_id_present = true;
    fail->ric_call_process_id         = ctrl_request.request->ric_call_process_id;
  }
  fail->cause                    = ctrl_response.failure->cause;
  fail->ric_ctrl_outcome_present = false;
  if (ctrl_response.failure->ric_ctrl_outcome_present) {
    fail->ric_ctrl_outcome_present = true;
    fail->ric_ctrl_outcome         = ctrl_response.failure->ric_ctrl_outcome;
  }
  ric_notif.on_new_message(msg);
}

void e2ap_ric_control_procedure::count_control(bool executed, std::optional<slot_time> applied_slot) const noexcept
{
  try {
    ran_functions::function_counter_table::instance().count_control(
        ran_functions::counted_interface::e2,
        static_cast<uint16_t>(e2_request.request->ran_function_id),
        ran_functions::e2_counter_peer(authority.ric_index, e2_request.request->ric_request_id.ric_requestor_id),
        executed,
        applied_slot);
  } catch (...) {
    // The control is answered whether or not it is counted.
  }
}

bool e2ap_ric_control_procedure::indicated_styles_granted() const
{
  const auto ran_function = static_cast<uint16_t>(e2_request.request->ran_function_id);
  for (const uint32_t style : control_service->indicated_styles(ric_ctrl_req)) {
    if (not authority.grant.may_control(ran_function, static_cast<uint16_t>(style))) {
      return false;
    }
  }
  return true;
}

void e2ap_ric_control_procedure::audit_refusal(const char* detail, ran_functions::audit_refusal kind) const noexcept
{
  authority.refuse(ran_functions::audit_event::control_refused,
                   kind,
                   static_cast<uint16_t>(e2_request.request->ran_function_id),
                   control_service != nullptr ? static_cast<uint16_t>(control_service->get_style_type()) : uint16_t{0},
                   detail);
}
