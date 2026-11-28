// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_reset_procedure.h"
#include "../common/e2ap_asn1_utils.h"

using namespace ocudu;
using namespace asn1::e2ap;

/// [Implementation-defined] Longest wait for the RESET RESPONSE of the Near-RT RIC.
static constexpr std::chrono::milliseconds reset_response_timeout{5000};

e2ap_reset_procedure::e2ap_reset_procedure(const cause_c&          cause_,
                                           uint8_t                 transaction_id_,
                                           e2_message_notifier&    notif_,
                                           e2_event_manager&       ev_mng_,
                                           ocudulog::basic_logger& logger_) :
  cause(cause_), transaction_id(transaction_id_), notifier(notif_), ev_mng(ev_mng_), logger(logger_)
{
}

void e2ap_reset_procedure::operator()(coro_context<async_task<bool>>& ctx)
{
  CORO_BEGIN(ctx);

  transaction_sink.subscribe_to(ev_mng.reset_outcome, reset_response_timeout);
  send_reset_request();
  CORO_AWAIT(transaction_sink);

  if (transaction_sink.timeout_expired()) {
    logger.warning("\"{}\" timed out waiting for the RIC", name());
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.protocol_transaction_failed()) {
    logger.info("\"{}\" was cancelled", name());
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.response()->transaction_id != transaction_id) {
    logger.warning("\"{}\" received a response with an unexpected transaction id", name());
    CORO_EARLY_RETURN(false);
  }
  logger.info("\"{}\" finished successfully", name());
  CORO_RETURN(true);
}

void e2ap_reset_procedure::send_reset_request()
{
  e2_message msg = {};
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RESET);
  reset_request_s& request = msg.pdu.init_msg().value.reset_request();
  request->transaction_id  = transaction_id;
  request->cause           = cause;
  logger.info("Sending RESET REQUEST, transaction id={}, cause={}", transaction_id, get_cause_str(cause));
  notifier.on_new_message(msg);
}
