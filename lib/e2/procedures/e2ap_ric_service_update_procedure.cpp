// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_ric_service_update_procedure.h"
#include "../common/e2ap_asn1_utils.h"
#include "../common/e2ap_pdu_length_check.h"

using namespace ocudu;
using namespace asn1::e2ap;

/// [Implementation-defined] Longest wait for the answer of the Near-RT RIC to a RIC SERVICE UPDATE.
static constexpr std::chrono::milliseconds ric_service_update_timeout{5000};

e2ap_ric_service_update_procedure::e2ap_ric_service_update_procedure(const e2_ric_service_update_message& request_,
                                                                     uint8_t                 transaction_id_,
                                                                     e2_message_notifier&    notif_,
                                                                     e2_event_manager&       ev_mng_,
                                                                     e2sm_manager&           e2sm_mngr_,
                                                                     ocudulog::basic_logger& logger_,
                                                                     uint32_t                max_pdu_length_) :
  request(request_),
  transaction_id(transaction_id_),
  notifier(notif_),
  ev_mng(ev_mng_),
  e2sm_mngr(e2sm_mngr_),
  logger(logger_),
  max_pdu_length(max_pdu_length_)
{
}

void e2ap_ric_service_update_procedure::operator()(coro_context<async_task<bool>>& ctx)
{
  CORO_BEGIN(ctx);

  while (true) {
    {
      // A request that the connection refuses would only time out.
      e2_message msg = make_ric_service_update();
      if (not check_e2ap_request_length(msg.pdu, max_pdu_length, "RIC SERVICE UPDATE", logger)) {
        logger.error("\"{}\" failed: the RIC SERVICE UPDATE is not sent", name());
        CORO_EARLY_RETURN(false);
      }
      transaction_sink.subscribe_to(ev_mng.ric_service_update_outcome, ric_service_update_timeout);
      logger.info(
          "Sending RIC Service Update of {} added, {} modified and {} deleted RAN function(s), transaction id={}",
          request.added.size(),
          request.modified.size(),
          request.deleted.size(),
          transaction_id);
      notifier.on_new_message(msg);
    }
    CORO_AWAIT(transaction_sink);

    if (not retry_required()) {
      break;
    }
    // As per O-RAN.WG3.TS.E2AP, Section 8.3.4.3, the update is sent again no sooner than the time to wait.
    // The loss of the association, or a reset, ends the wait and the procedure.
    retry_observer.subscribe_to(ev_mng.ric_service_update_retry, time_to_wait, true);
    CORO_AWAIT_VALUE(retry_now, retry_observer);
    if (not retry_now) {
      logger.info("\"{}\" was cancelled before it was sent again", name());
      CORO_EARLY_RETURN(false);
    }
  }

  if (transaction_sink.timeout_expired()) {
    logger.warning("\"{}\" timed out waiting for the RIC", name());
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.protocol_transaction_failed()) {
    logger.info("\"{}\" was cancelled", name());
    CORO_EARLY_RETURN(false);
  }
  if (not transaction_id_matches(transaction_sink, transaction_id)) {
    logger.warning("\"{}\" received an answer with an unexpected transaction id", name());
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.failed()) {
    logger.warning("\"{}\" failed: cause={}", name(), get_cause_str(transaction_sink.failure()->cause));
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.response()->ran_functions_rejected_present) {
    for (const auto& rejected : transaction_sink.response()->ran_functions_rejected) {
      logger.warning("RIC rejected the update of RAN function {}: cause={}",
                     rejected.value().ran_function_i_ecause_item().ran_function_id,
                     get_cause_str(rejected.value().ran_function_i_ecause_item().cause));
    }
  }
  apply_accepted_functions();
  logger.info("\"{}\" finished successfully", name());
  CORO_RETURN(true);
}

bool e2ap_ric_service_update_procedure::retry_required()
{
  if (not transaction_sink.failed() or not transaction_id_matches(transaction_sink, transaction_id)) {
    return false;
  }
  const ric_service_upd_fail_s& fail = transaction_sink.failure();
  if (not fail->time_to_wait_present or nof_retries >= max_retries) {
    return false;
  }
  ++nof_retries;
  time_to_wait = std::chrono::seconds{fail->time_to_wait.to_number()};
  logger.info("\"{}\" failed: cause={}. Sending it again in {}ms ({}/{})",
              name(),
              get_cause_str(fail->cause),
              time_to_wait.count(),
              nof_retries,
              max_retries);
  // The new attempt is a new transaction.
  ++transaction_id;
  return true;
}

void e2ap_ric_service_update_procedure::apply_accepted_functions()
{
  const ric_service_upd_ack_s& ack = transaction_sink.response();
  if (ack->ran_functions_accepted_present) {
    for (const auto& accepted : ack->ran_functions_accepted) {
      uint16_t id = accepted.value().ran_function_id_item().ran_function_id;
      for (const e2_ran_function_update& added : request.added) {
        if (added.ran_function_id == id) {
          e2sm_mngr.add_supported_ran_function(id, added.oid);
          logger.info("The RIC accepted the added RAN function {} with OID {}", id, added.oid);
        }
      }
    }
  }
  for (const e2_ran_function_id_revision& deleted : request.deleted) {
    e2sm_mngr.remove_supported_ran_function(deleted.ran_function_id);
  }
}

e2_message e2ap_ric_service_update_procedure::make_ric_service_update() const
{
  e2_message msg = {};
  msg.pdu.set_init_msg();
  msg.pdu.init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
  ric_service_upd_s& update = msg.pdu.init_msg().value.ric_service_upd();
  update->transaction_id    = transaction_id;
  auto fill_functions       = [](ran_functions_list_l& list, const std::vector<e2_ran_function_update>& functions) {
    list.resize(functions.size());
    for (unsigned i = 0, e = functions.size(); i != e; ++i) {
      list[i].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ITEM);
      ran_function_item_s& item    = list[i].value().ran_function_item();
      item.ran_function_id         = functions[i].ran_function_id;
      item.ran_function_revision   = functions[i].revision;
      item.ran_function_definition = functions[i].definition.copy();
      item.ran_function_o_id.from_string(functions[i].oid);
    }
  };
  if (not request.added.empty()) {
    update->ran_functions_added_present = true;
    fill_functions(update->ran_functions_added, request.added);
  }
  if (not request.modified.empty()) {
    update->ran_functions_modified_present = true;
    fill_functions(update->ran_functions_modified, request.modified);
  }
  if (not request.deleted.empty()) {
    update->ran_functions_deleted_present = true;
    update->ran_functions_deleted.resize(request.deleted.size());
    for (unsigned i = 0, e = request.deleted.size(); i != e; ++i) {
      update->ran_functions_deleted[i].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
      ran_function_id_item_s& item = update->ran_functions_deleted[i].value().ran_function_id_item();
      item.ran_function_id         = request.deleted[i].ran_function_id;
      item.ran_function_revision   = request.deleted[i].revision;
    }
  }
  return msg;
}
