// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_subscription_modification_required_procedure.h"
#include "../common/e2ap_asn1_utils.h"

using namespace ocudu;
using namespace asn1::e2ap;

/// [Implementation-defined] Longest wait for the answer of the Near-RT RIC to a RIC SUBSCRIPTION MODIFICATION
/// REQUIRED.
static constexpr std::chrono::milliseconds modification_required_timeout{5000};

void ocudu::send_subscription_delete_required(e2_message_notifier&                    notifier,
                                              const e2_subscription_required_message& required,
                                              ocudulog::basic_logger&                 logger)
{
  if (required.type != e2_subscription_required_message::kind::deletion) {
    return;
  }
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE_REQUIRED);
  // The procedure is of class 2: its criticality is ignore.
  msg.pdu.init_msg().crit                            = asn1::crit_opts::ignore;
  msg.pdu.init_msg().value.ric_sub_delete_required() = required.deletion;
  logger.info("Sending RIC Subscription Delete Required for {} subscription(s)",
              required.deletion->ric_sub_to_be_remd.size());
  notifier.on_new_message(msg);
}

e2ap_subscription_modification_required_procedure::e2ap_subscription_modification_required_procedure(
    const ric_sub_mod_required_s& request_,
    e2_message_notifier&          notif_,
    e2_event_manager&             ev_mng_,
    e2_subscription_proc&         subscription_mngr_,
    timer_factory                 timers_,
    ocudulog::basic_logger&       logger_) :
  request(request_),
  notifier(notif_),
  ev_mng(ev_mng_),
  subscription_mngr(subscription_mngr_),
  timers(timers_),
  logger(logger_)
{
}

void e2ap_subscription_modification_required_procedure::operator()(coro_context<async_task<void>>& ctx)
{
  CORO_BEGIN(ctx);

  {
    auto& source = ev_mng.sub_mod_required_outcomes[{
        request->ric_request_id.ric_requestor_id, request->ric_request_id.ric_instance_id, request->ran_function_id}];
    source       = std::make_unique<
              protocol_transaction_event_source<asn1::e2ap::ric_sub_mod_confirm_s, asn1::e2ap::ric_sub_mod_refuse_s>>(timers);
    transaction_sink.subscribe_to(*source, modification_required_timeout);
  }

  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED);
    msg.pdu.init_msg().value.ric_sub_mod_required() = request;
    logger.info("Sending RIC Subscription Modification Required (Requestor: {}, Instance: {})",
                request->ric_request_id.ric_requestor_id,
                request->ric_request_id.ric_instance_id);
    notifier.on_new_message(msg);
  }

  CORO_AWAIT(transaction_sink);

  handle_outcome();
  CORO_RETURN();
}

void e2ap_subscription_modification_required_procedure::handle_outcome()
{
  if (transaction_sink.timeout_expired()) {
    logger.warning("\"{}\" timed out waiting for the RIC", name());
  } else if (transaction_sink.protocol_transaction_failed()) {
    logger.info("\"{}\" was cancelled", name());
    // The source belongs to a later procedure of the same subscription, or to none after a reset.
    return;
  } else if (transaction_sink.successful()) {
    const ric_sub_mod_confirm_s& confirm = transaction_sink.response();
    logger.info("\"{}\": the RIC confirmed the removal of {} action(s)",
                name(),
                confirm->ric_actions_confirmed_for_removal_list_present
                    ? confirm->ric_actions_confirmed_for_removal_list.size()
                    : 0);
    if (confirm->ric_actions_refused_to_be_remd_list_present and
        confirm->ric_actions_refused_to_be_remd_list.size() != 0) {
      // The node cannot serve the actions that the RIC keeps: the RIC deletes the subscription instead.
      cause_c cause = confirm->ric_actions_refused_to_be_remd_list[0]->ric_action_refused_to_be_remd_item().cause;
      e2_subscription_required_message required =
          subscription_mngr.withdraw_subscriptions(request->ran_function_id, request->ric_request_id, cause);
      send_subscription_delete_required(notifier, required, logger);
    }
  } else {
    logger.warning("\"{}\": the RIC refused: cause={}", name(), get_cause_str(transaction_sink.failure()->cause));
    e2_subscription_required_message required = subscription_mngr.withdraw_subscriptions(
        request->ran_function_id, request->ric_request_id, transaction_sink.failure()->cause);
    send_subscription_delete_required(notifier, required, logger);
  }
  ev_mng.sub_mod_required_outcomes.erase(
      {request->ric_request_id.ric_requestor_id, request->ric_request_id.ric_instance_id, request->ran_function_id});
}
