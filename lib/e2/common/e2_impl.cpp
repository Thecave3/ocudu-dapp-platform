// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_impl.h"
#include "procedures/e2ap_connection_update_procedure.h"
#include "procedures/e2ap_e2_node_configuration_update_procedure.h"
#include "procedures/e2ap_removal_procedure.h"
#include "procedures/e2ap_reset_procedure.h"
#include "procedures/e2ap_ric_service_update_procedure.h"
#include "procedures/e2ap_setup_procedure.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/gateways/e2_connection_client.h"
#include <memory>

using namespace ocudu;
using namespace asn1::e2ap;
using namespace asn1;

e2_impl::e2_impl(const e2_impl_dependencies& dependencies) :
  logger(dependencies.logger),
  timers(dependencies.timers),
  ctrl_exec(dependencies.task_exec),
  cancel_event(dependencies.timers),
  subscription_proc(dependencies.subscription_mngr),
  authority(dependencies.authority != nullptr ? *dependencies.authority : e2_ric_authority::unrestricted()),
  e2sm_mngr(dependencies.e2sm_mngr),
  agent_notifier(dependencies.agent_notifier),
  events(std::make_unique<e2_event_manager>(timers)),
  async_tasks(10),
  node_subscription_tasks(16),
  connection_handler(dependencies.e2_client, *this, dependencies.agent_notifier, dependencies.task_exec),
  max_pdu_length(dependencies.e2_client.max_pdu_length())
{
  subscription_proc.set_end_notifier(this);
}

e2_impl::~e2_impl()
{
  subscription_proc.set_end_notifier(nullptr);
}

void e2_impl::on_action_ended(const ric_request_id_s& ric_request_id, uint16_t ric_action_id, const cause_c& cause)
{
  // The report service that ends the action may run inside the subscription manager: the manager handles the end
  // once the current task of the E2 executor returns.
  if (not ctrl_exec.defer([this, ric_request_id, ric_action_id, cause]() {
        send_subscription_required(subscription_proc.handle_action_ended(ric_request_id, ric_action_id, cause));
      })) {
    logger.error("Failed to dispatch the end of action {} of subscription (Requestor: {}, Instance: {})",
                 ric_action_id,
                 ric_request_id.ric_requestor_id,
                 ric_request_id.ric_instance_id);
  }
}

void e2_impl::send_subscription_required(const e2_subscription_required_message& required)
{
  if (tx_pdu_notifier == nullptr) {
    return;
  }
  switch (required.type) {
    case e2_subscription_required_message::kind::deletion:
      send_subscription_delete_required(*tx_pdu_notifier, required, logger);
      break;
    case e2_subscription_required_message::kind::modification:
      if (not node_subscription_tasks.schedule<e2ap_subscription_modification_required_procedure>(
              required.modification, *tx_pdu_notifier, *events, subscription_proc, timers, logger)) {
        logger.error("Failed to schedule a RIC Subscription Modification Required");
      }
      break;
    default:
      break;
  }
}

template <typename Answer>
bool e2_impl::set_modification_required_outcome(const Answer& answer)
{
  auto it = events->sub_mod_required_outcomes.find(
      {answer->ric_request_id.ric_requestor_id, answer->ric_request_id.ric_instance_id});
  return it != events->sub_mod_required_outcomes.end() and it->second != nullptr and it->second->set(answer);
}

bool e2_impl::handle_e2_tnl_connection_request()
{
  // Reset the old channel first so its destructor does not clobber the new connection's
  // internal notifier inside e2_connection_handler.
  tx_pdu_notifier.reset();
  tx_pdu_notifier = connection_handler.connect_to_ric();
  if (tx_pdu_notifier != nullptr) {
    authority.audit(ran_functions::audit_event::association_up, 0, 0, true, "TNL association up");
  }
  return tx_pdu_notifier != nullptr;
}

async_task<void> e2_impl::handle_e2_node_initiated_removal_request()
{
  if (tx_pdu_notifier == nullptr) {
    return launch_async([](coro_context<async_task<void>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN();
    });
  }
  return launch_async<e2ap_removal_procedure>(*tx_pdu_notifier, *events, logger);
}

async_task<void> e2_impl::handle_e2_disconnection_request()
{
  return connection_handler.handle_tnl_association_removal();
}

async_task<e2_setup_response_message> e2_impl::handle_e2_setup_request(const e2_setup_request_message& request)
{
  if (tx_pdu_notifier == nullptr) {
    logger.warning("E2 TNL not established; aborting E2 Setup");
    return launch_async([](coro_context<async_task<e2_setup_response_message>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN(e2_setup_response_message{});
    });
  }
  return launch_async<e2ap_setup_procedure>(request, *tx_pdu_notifier, *events, logger, cancel_event, max_pdu_length);
}

async_task<bool> e2_impl::handle_ric_service_update_request(const e2_ric_service_update_message& request)
{
  if (tx_pdu_notifier == nullptr) {
    return launch_async([](coro_context<async_task<bool>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN(false);
    });
  }
  return launch_async<e2ap_ric_service_update_procedure>(
      request, next_transaction_id++, *tx_pdu_notifier, *events, e2sm_mngr, logger, max_pdu_length);
}

async_task<bool> e2_impl::handle_e2_node_initiated_reset(const cause_c& cause)
{
  if (tx_pdu_notifier == nullptr) {
    return launch_async([](coro_context<async_task<bool>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN(false);
    });
  }
  // The node removes its state before it asks the RIC to remove the state of the RIC, as per O-RAN.WG3.TS.E2AP,
  // Section 8.3.2.
  subscription_proc.remove_all_subscriptions(*events);
  return launch_async<e2ap_reset_procedure>(cause, next_transaction_id++, *tx_pdu_notifier, *events, logger);
}

async_task<bool> e2_impl::handle_e2_node_configuration_update(const e2_node_configuration_update_message& request)
{
  if (tx_pdu_notifier == nullptr) {
    return launch_async([](coro_context<async_task<bool>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN(false);
    });
  }
  uint8_t transaction_id = next_transaction_id;
  // A retry of the procedure takes the next transaction identifier.
  next_transaction_id += 1 + e2ap_e2_node_configuration_update_procedure::max_retries;
  return launch_async<e2ap_e2_node_configuration_update_procedure>(
      request, transaction_id, *tx_pdu_notifier, *events, timers, logger);
}

void e2_impl::handle_reset_request(const reset_request_s& msg)
{
  logger.warning("Received RESET REQUEST: cause={}", get_cause_str(msg->cause));
  // A RIC Control that already runs ends with its own answer: its effect on the node cannot be undone.
  events->cancel_node_initiated_procedures();
  subscription_proc.remove_all_subscriptions(*events);

  e2_message answer;
  answer.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RESET);
  answer.pdu.successful_outcome().value.reset_resp()->transaction_id = msg->transaction_id;
  logger.info("Sending RESET RESPONSE, transaction id={}", msg->transaction_id);
  tx_pdu_notifier->on_new_message(answer);
}

void e2_impl::handle_ric_control_request(const asn1::e2ap::ric_ctrl_request_s msg)
{
  logger.info("Received RIC Control Request");
  e2_ric_control_request request;
  request.request = msg;
  e2sm_interface* e2sm_iface = e2sm_mngr.get_e2sm_interface(msg->ran_function_id);
  if (e2sm_iface != nullptr and e2sm_iface->has_ordered_controls()) {
    // The control waits for the scheduler and a later control of the function overrides it: it runs beside the queue
    // of the agent, in the one lane of its RAN function, after the controls of the function that arrived before it.
    auto& lane = ordered_control_tasks[msg->ran_function_id];
    if (lane == nullptr) {
      lane = std::make_unique<fifo_async_task_scheduler>(ordered_control_lane_size);
    }
    if (not lane->schedule<e2ap_ric_control_procedure>(request, *tx_pdu_notifier, e2sm_mngr, logger, &authority)) {
      logger.warning("RIC Control Request discarded: too many controls of RAN function {} wait for the scheduler",
                     msg->ran_function_id);
    }
    return;
  }
  if (e2sm_iface != nullptr and e2sm_iface->has_concurrent_controls()) {
    // The control waits for the scheduler: it runs beside the queue of the agent, in one of a fixed number of lanes
    // taken in turn. A lane runs its controls one after the other.
    if (concurrent_control_tasks.empty()) {
      for (unsigned i = 0; i != nof_concurrent_control_lanes; ++i) {
        concurrent_control_tasks.push_back(std::make_unique<fifo_async_task_scheduler>(concurrent_control_lane_size));
      }
    }
    fifo_async_task_scheduler& lane = *concurrent_control_tasks[next_control_lane++ % nof_concurrent_control_lanes];
    if (not lane.schedule<e2ap_ric_control_procedure>(request, *tx_pdu_notifier, e2sm_mngr, logger, &authority)) {
      logger.warning("RIC Control Request discarded: too many controls wait for the scheduler");
    }
    return;
  }
  async_tasks.schedule<e2ap_ric_control_procedure>(request, *tx_pdu_notifier, e2sm_mngr, logger, &authority);
}

void e2_impl::handle_ric_subscription_request(const asn1::e2ap::ric_sub_request_s& msg)
{
  logger.info("Received RIC Subscription Request");
  if (not authority.grant.may_use(static_cast<uint16_t>(msg->ran_function_id))) {
    // The role of the RIC does not grant the RAN function. O-RAN.WG3.TS.E2AP has no cause for authority: the
    // configuration of the node, which O&M sets, refuses it.
    logger.warning("RIC Subscription Request refused: the role of the Near-RT RIC does not grant RAN function {}",
                   msg->ran_function_id);
    authority.refuse(ran_functions::audit_event::subscription_refused,
                     ran_functions::audit_refusal::function_not_granted,
                     static_cast<uint16_t>(msg->ran_function_id),
                     0,
                     "the role of the RIC does not grant this RAN function");
    if (tx_pdu_notifier != nullptr) {
      e2_message answer;
      answer.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
      auto& fail             = answer.pdu.unsuccessful_outcome().value.ric_sub_fail();
      fail->ric_request_id   = msg->ric_request_id;
      fail->ran_function_id  = msg->ran_function_id;
      fail->cause.set_misc() = cause_misc_e::om_intervention;
      tx_pdu_notifier->on_new_message(answer);
    }
    return;
  }
  async_tasks.schedule(launch_async<e2ap_subscription_setup_procedure>(
      msg, *events, *tx_pdu_notifier, subscription_proc, timers, logger));
}

void e2_impl::handle_ric_subscription_delete_request(const asn1::e2ap::ric_sub_delete_request_s& msg)
{
  logger.info("Received RIC Subscription Delete Request");
  async_tasks.schedule(launch_async<e2ap_subscription_delete_procedure>(
      msg, *events, *tx_pdu_notifier, subscription_proc, timers, logger));
}

void e2_impl::handle_ric_subscription_modification_request(const ric_sub_mod_request_s& msg)
{
  logger.info("Received RIC Subscription Modification Request");
  async_tasks.schedule([this, msg](coro_context<async_task<void>>& ctx) {
    CORO_BEGIN(ctx);
    if (tx_pdu_notifier == nullptr) {
      CORO_EARLY_RETURN();
    }
    {
      e2_subscription_modification_outcome outcome =
          subscription_proc.handle_subscription_modification(msg, *events, *tx_pdu_notifier);
      e2_message answer;
      if (outcome.success) {
        answer.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD);
        answer.pdu.successful_outcome().value.ric_sub_mod_resp() = outcome.response;
        logger.info("Sending RIC Subscription Modification Response");
      } else {
        answer.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD);
        answer.pdu.unsuccessful_outcome().value.ric_sub_mod_fail() = outcome.failure;
        logger.info("Sending RIC Subscription Modification Failure: cause={}", get_cause_str(outcome.failure->cause));
      }
      tx_pdu_notifier->on_new_message(answer);
    }
    CORO_RETURN();
  });
}

void e2_impl::handle_e2_connection_update(const asn1::e2ap::e2conn_upd_s& msg)
{
  logger.info("Received E2 Connection Update");
  async_tasks.schedule(launch_async<e2ap_connection_update_procedure>(msg, *tx_pdu_notifier, timers, logger));
}

void e2_impl::handle_message(const e2_message& msg)
{
  if (not ctrl_exec.execute([this, msg]() {
        expected<uint8_t> transaction_id = get_transaction_id(msg.pdu);
        if (transaction_id.has_value()) {
          logger.info("E2AP msg, \"{}.{}\", transaction id={}",
                      msg.pdu.type().to_string(),
                      get_message_type_str(msg.pdu),
                      transaction_id.value());
        } else {
          logger.info("E2AP SDU, \"{}.{}\"", msg.pdu.type().to_string(), get_message_type_str(msg.pdu));
        }

        switch (msg.pdu.type().value) {
          case asn1::e2ap::e2ap_pdu_c::types_opts::init_msg:
            handle_initiating_message(msg.pdu);
            break;
          case asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome:
            handle_successful_outcome(msg.pdu);
            break;
          case asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome:
            handle_unsuccessful_outcome(msg.pdu);
            break;
          default:
            logger.error("Invalid E2 PDU type");
            break;
        }
      })) {
    logger.error("Failed to dispatch E2 PDU to E2AP executor. Dropping PDU of type {}", msg.pdu.type().to_string());
  }
}

void e2_impl::handle_undecodable_message()
{
  if (not ctrl_exec.execute([this]() {
        // A PDU that does not decode is answered with an ERROR INDICATION that carries only the cause, as per
        // O-RAN.WG3.TS.E2AP, Section 10.
        e2ap_error_indication_info info;
        info.cause = make_e2ap_protocol_cause(cause_protocol_e::transfer_syntax_error);
        send_error_indication(info);
      })) {
    logger.error("Failed to dispatch the answer to an undecodable E2AP PDU");
  }
}

void e2_impl::send_error_indication(const e2ap_error_indication_info& info)
{
  if (tx_pdu_notifier == nullptr) {
    logger.info("No ERROR INDICATION sent: the E2 TNL association is down");
    return;
  }
  logger.info("Sending ERROR INDICATION: cause={}", info.cause.has_value() ? get_cause_str(*info.cause) : "none");
  tx_pdu_notifier->on_new_message(make_e2ap_error_indication(info));
}

void e2_impl::handle_unserved_message(const e2ap_pdu_c& pdu, cause_protocol_e::options cause)
{
  e2ap_error_indication_info info;
  info.cause                       = make_e2ap_protocol_cause(cause);
  info.crit_diagnostics            = make_e2ap_crit_diagnostics(pdu);
  expected<uint8_t> transaction_id = get_transaction_id(pdu);
  if (transaction_id.has_value()) {
    info.transaction_id = transaction_id.value();
  }
  send_error_indication(info);
}

void e2_impl::handle_error_indication(const error_ind_s& msg)
{
  logger.warning("Received ERROR INDICATION: cause={}{}{}",
                 msg->cause_present ? get_cause_str(msg->cause) : "none",
                 msg->ric_request_id_present ? fmt::format(", RIC request id=({}, {})",
                                                           msg->ric_request_id.ric_requestor_id,
                                                           msg->ric_request_id.ric_instance_id)
                                             : std::string{},
                 msg->ran_function_id_present ? fmt::format(", RAN function id={}", msg->ran_function_id)
                                              : std::string{});
}

void e2_impl::handle_e2_removal_request(const e2_removal_request_s& msg)
{
  logger.warning("Received E2 REMOVAL REQUEST, transaction id={}", msg->transaction_id);
  e2_message answer;
  answer.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2REMOVAL);
  answer.pdu.successful_outcome().value.e2_removal_resp()->transaction_id = msg->transaction_id;
  tx_pdu_notifier->on_new_message(answer);

  events->cancel_node_initiated_procedures();
  subscription_proc.remove_all_subscriptions(*events);
  agent_notifier.on_e2_removal_by_ric();
  // The node removes the TNL association once the procedures before it in the queue are done.
  async_tasks.schedule(connection_handler.handle_tnl_association_removal());
}

void e2_impl::handle_ric_service_query(const ric_service_query_s& msg)
{
  std::vector<e2_ran_function_id_revision> accepted;
  if (msg->ran_functions_accepted_present) {
    for (const auto& item : msg->ran_functions_accepted) {
      accepted.push_back({item.value().ran_function_id_item().ran_function_id,
                          item.value().ran_function_id_item().ran_function_revision});
    }
  }
  logger.info("Received RIC SERVICE QUERY with {} accepted RAN function(s)", accepted.size());
  agent_notifier.on_ric_service_query(accepted);
}

void e2_impl::handle_ric_query_request(const ric_query_request_s& msg)
{
  e2_message answer;
  answer.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_QUERY);
  ric_query_fail_s& fail = answer.pdu.unsuccessful_outcome().value.ric_query_fail();
  fail->ric_request_id   = msg->ric_request_id;
  fail->ran_function_id  = msg->ran_function_id;
  if (e2sm_mngr.get_e2sm_interface(msg->ran_function_id) == nullptr) {
    fail->cause.set_ric_request() = cause_ric_request_e::ran_function_id_invalid;
  } else {
    // The service models of the node define no query.
    fail->cause.set_ric_service() = cause_ric_service_e::ran_function_not_supported;
  }
  logger.info("Sending RIC QUERY FAILURE: cause={}", get_cause_str(fail->cause));
  tx_pdu_notifier->on_new_message(answer);
}

void e2_impl::handle_initiating_message(const e2ap_pdu_c& pdu)
{
  const init_msg_s& msg = pdu.init_msg();
  switch (msg.value.type().value) {
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::ric_sub_request:
      handle_ric_subscription_request(msg.value.ric_sub_request());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::ric_sub_delete_request:
      handle_ric_subscription_delete_request(msg.value.ric_sub_delete_request());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::ric_ctrl_request:
      handle_ric_control_request(msg.value.ric_ctrl_request());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::e2conn_upd:
      handle_e2_connection_update(msg.value.e2conn_upd());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::error_ind:
      handle_error_indication(msg.value.error_ind());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::ric_sub_mod_request:
      handle_ric_subscription_modification_request(msg.value.ric_sub_mod_request());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::reset_request:
      handle_reset_request(msg.value.reset_request());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::e2_removal_request:
      handle_e2_removal_request(msg.value.e2_removal_request());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::ric_service_query:
      handle_ric_service_query(msg.value.ric_service_query());
      break;
    case e2ap_elem_procs_o::init_msg_c::types_opts::options::ric_query_request:
      handle_ric_query_request(msg.value.ric_query_request());
      break;
    default:
      // The procedure is known to the ASN.1 of the node and not served by it, as per O-RAN.WG3.TS.E2AP, Section 10.
      logger.warning("Unserved E2AP initiating message \"{}\"", msg.value.type().to_string());
      handle_unserved_message(pdu, cause_protocol_e::abstract_syntax_error_reject);
      break;
  }
}

void e2_impl::handle_successful_outcome(const e2ap_pdu_c& pdu)
{
  const successful_outcome_s& outcome = pdu.successful_outcome();
  bool                        awaited = false;
  switch (outcome.value.type().value) {
    case e2ap_elem_procs_o::successful_outcome_c::types_opts::options::e2setup_resp:
      awaited = events->e2_setup_outcome.set(outcome.value.e2setup_resp());
      break;
    case e2ap_elem_procs_o::successful_outcome_c::types_opts::options::e2_removal_resp:
      awaited = events->e2_removal_outcome.set(outcome.value.e2_removal_resp());
      break;
    case e2ap_elem_procs_o::successful_outcome_c::types_opts::options::ric_service_upd_ack:
      awaited = events->ric_service_update_outcome.set(outcome.value.ric_service_upd_ack());
      break;
    case e2ap_elem_procs_o::successful_outcome_c::types_opts::options::ric_sub_mod_confirm:
      awaited = set_modification_required_outcome(outcome.value.ric_sub_mod_confirm());
      break;
    case e2ap_elem_procs_o::successful_outcome_c::types_opts::options::e2node_cfg_upd_ack:
      awaited = events->e2node_cfg_upd_outcome.set(outcome.value.e2node_cfg_upd_ack());
      break;
    case e2ap_elem_procs_o::successful_outcome_c::types_opts::options::reset_resp:
      awaited = events->reset_outcome.set(outcome.value.reset_resp());
      break;
    default:
      break;
  }
  if (not awaited) {
    // No procedure of the node waits for the message, as per O-RAN.WG3.TS.E2AP, Section 10.
    logger.warning("Unexpected E2AP successful outcome \"{}\"", outcome.value.type().to_string());
    handle_unserved_message(pdu, cause_protocol_e::msg_not_compatible_with_receiver_state);
  }
}

void e2_impl::handle_unsuccessful_outcome(const e2ap_pdu_c& pdu)
{
  const unsuccessful_outcome_s& outcome = pdu.unsuccessful_outcome();
  bool                          awaited = false;
  switch (outcome.value.type().value) {
    case e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::options::e2setup_fail:
      awaited = events->e2_setup_outcome.set(outcome.value.e2setup_fail());
      break;
    case e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::options::e2_removal_fail:
      awaited = events->e2_removal_outcome.set(outcome.value.e2_removal_fail());
      break;
    case e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::options::ric_service_upd_fail:
      awaited = events->ric_service_update_outcome.set(outcome.value.ric_service_upd_fail());
      break;
    case e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::options::e2node_cfg_upd_fail:
      awaited = events->e2node_cfg_upd_outcome.set(outcome.value.e2node_cfg_upd_fail());
      break;
    case e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::options::ric_sub_mod_refuse:
      awaited = set_modification_required_outcome(outcome.value.ric_sub_mod_refuse());
      break;
    default:
      break;
  }
  if (not awaited) {
    // No procedure of the node waits for the message, as per O-RAN.WG3.TS.E2AP, Section 10.
    logger.warning("Unexpected E2AP unsuccessful outcome \"{}\"", outcome.value.type().to_string());
    handle_unserved_message(pdu, cause_protocol_e::msg_not_compatible_with_receiver_state);
  }
}
