// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_setup_procedure.h"
#include "../common/e2ap_asn1_utils.h"
#include "../common/e2ap_pdu_length_check.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/support/async/async_event_source.h"
#include <algorithm>

using namespace ocudu;
using namespace asn1::e2ap;

e2ap_setup_procedure::e2ap_setup_procedure(const e2_setup_request_message& request_,
                                           e2_message_notifier&            notif_,
                                           e2_event_manager&               ev_mng_,
                                           ocudulog::basic_logger&         logger_,
                                           async_event_source<bool>&       cancel_event_,
                                           uint32_t                        max_pdu_length_) :
  request(request_),
  notifier(notif_),
  ev_mng(ev_mng_),
  logger(logger_),
  cancel_event(cancel_event_),
  max_pdu_length(max_pdu_length_)
{
}

void e2ap_setup_procedure::operator()(coro_context<async_task<e2_setup_response_message>>& ctx)
{
  CORO_BEGIN(ctx);

  // A request that the connection refuses would leave the procedure waiting for an answer that never comes. A retry
  // changes only the transaction ID, so the request is checked once.
  if (not check_e2ap_request_length(make_e2_setup_request().pdu, max_pdu_length, "E2 SETUP REQUEST", logger)) {
    logger.error("E2 Setup procedure failed: the E2 SETUP REQUEST is not sent.");
    CORO_EARLY_RETURN(e2_setup_response_message{});
  }

  while (true) {
    transaction_sink.subscribe_to(ev_mng.e2_setup_outcome, response_timeout);

    // Send request to RIC interface.
    send_e2_setup_request();
    ++nof_attempts;

    // Await RIC response. A late answer to an earlier request of the procedure is not the answer to this one: the
    // procedure waits again for the answer to the request it sent last.
    CORO_AWAIT(transaction_sink);
    while (is_late_answer()) {
      logger.info("\"{}\": ignoring a late answer to an earlier E2 SETUP REQUEST.", name());
      transaction_sink.subscribe_to(ev_mng.e2_setup_outcome, response_timeout);
      CORO_AWAIT(transaction_sink);
    }

    if (not retry_required()) {
      // No more attempts. Exit loop.
      break;
    }

    // Wait time_to_wait before retrying. Fires early with false if cancel_event is set externally.
    wait_observer.subscribe_to(cancel_event,
                               std::chrono::duration_cast<std::chrono::milliseconds>(time_to_wait),
                               true /* value set when timer fires */);
    CORO_AWAIT_VALUE(timer_expired, wait_observer);
    if (not timer_expired) {
      wait_cancelled = true;
      break;
    }
  }

  // Forward procedure result to DU manager.
  CORO_RETURN(create_e2_setup_result());
}

e2_message e2ap_setup_procedure::make_e2_setup_request() const
{
  e2_message msg = {};
  msg.pdu.set_init_msg();
  msg.pdu.init_msg().load_info_obj(ASN1_E2AP_ID_E2SETUP);
  msg.pdu.init_msg().value.e2setup_request() = request.request;
  auto& setup_req                            = msg.pdu.init_msg().value.e2setup_request();
  setup_req->transaction_id                  = transaction_id;
  return msg;
}

void e2ap_setup_procedure::send_e2_setup_request()
{
  notifier.on_new_message(make_e2_setup_request());
}

bool e2ap_setup_procedure::is_late_answer() const
{
  if (nof_attempts < 2 or not(transaction_sink.successful() or transaction_sink.failed()) or
      transaction_id_matches(transaction_sink, transaction_id)) {
    return false;
  }
  const uint8_t answered = transaction_sink.successful() ? transaction_sink.response()->transaction_id
                                                         : transaction_sink.failure()->transaction_id;
  // The requests of the procedure took the transaction IDs before the current one.
  return static_cast<uint8_t>(transaction_id - answered) < nof_attempts;
}

std::chrono::seconds e2ap_setup_procedure::no_answer_backoff(unsigned retries_made)
{
  static constexpr unsigned max_shift = 4;
  return std::chrono::seconds{1U << std::min(retries_made, max_shift)};
}

bool e2ap_setup_procedure::retry_required()
{
  if (transaction_sink.timeout_expired()) {
    // A RIC that is not ready yet, or that cannot read the request, leaves it unanswered. The new attempt takes a new
    // transaction ID, so that a late answer to the previous one is not taken for the answer to the new one.
    if (e2_setup_retry_no >= request.max_setup_retries) {
      logger.warning("\"{}\" failed: no answer from the Near-RT RIC within {} s to any of {} E2 SETUP REQUESTs.",
                     name(),
                     response_timeout.count(),
                     nof_attempts);
      fmt::print("\"{}\" failed: no answer from the Near-RT RIC within {} s to any of {} E2 SETUP REQUESTs.\n",
                 name(),
                 response_timeout.count(),
                 nof_attempts);
      return false;
    }
    time_to_wait = no_answer_backoff(e2_setup_retry_no++);
    logger.warning("\"{}\": no answer from the Near-RT RIC within {} s. Reinitiating in {}s ({}/{}).",
                   name(),
                   response_timeout.count(),
                   time_to_wait.count(),
                   e2_setup_retry_no,
                   request.max_setup_retries);
    fmt::print("\"{}\": no answer from the Near-RT RIC within {} s. Reinitiating in {}s ({}/{}).\n",
               name(),
               response_timeout.count(),
               time_to_wait.count(),
               e2_setup_retry_no,
               request.max_setup_retries);
    transaction_id++;
    return true;
  }
  if (not transaction_sink.failed()) {
    return false;
  }
  if (not transaction_id_matches(transaction_sink, transaction_id)) {
    logger.warning("\"{}\" received a failure with unexpected transaction id. Discarding.", name());
    return false;
  }

  const auto& fail = transaction_sink.failure();
  if (not fail->time_to_wait_present) {
    logger.warning("\"{}\" failed. RIC E2AP cause: \"{}\". RIC did not set a retry waiting time.",
                   name(),
                   get_cause_str(fail->cause));
    fmt::print("\"{}\" failed. RIC E2AP cause: \"{}\"\n", name(), get_cause_str(fail->cause));
    return false;
  }
  if (e2_setup_retry_no++ >= request.max_setup_retries) {
    logger.warning("\"{}\" failed. RIC E2AP cause: \"{}\". Reached maximum number of retries ({}).",
                   name(),
                   get_cause_str(fail->cause),
                   request.max_setup_retries);
    fmt::print("\"{}\" failed. RIC E2AP cause: \"{}\"\n", name(), get_cause_str(fail->cause));
    return false;
  }
  time_to_wait = std::chrono::seconds{fail->time_to_wait.to_number()};
  logger.info("\"{}\" failed. RIC E2AP cause: \"{}\". Reinitiating in {}s ({}/{}).",
              name(),
              get_cause_str(fail->cause),
              time_to_wait.count(),
              e2_setup_retry_no,
              request.max_setup_retries);
  fmt::print("\"{}\" failed. RIC E2AP cause: \"{}\". Reinitiating in {}s ({}/{}).\n",
             name(),
             get_cause_str(fail->cause),
             time_to_wait.count(),
             e2_setup_retry_no,
             request.max_setup_retries);
  // Use a fresh transaction id for the retry attempt.
  transaction_id++;
  return true;
}

e2_setup_response_message e2ap_setup_procedure::create_e2_setup_result()
{
  e2_setup_response_message res{};
  res.nof_attempts = nof_attempts;

  if (wait_cancelled or transaction_sink.cancelled()) {
    res.cancelled = true;
    logger.info("E2 Setup procedure cancelled before an answer of the Near-RT RIC.");
  } else if (transaction_sink.successful() and transaction_id_matches(transaction_sink, transaction_id)) {
    res.success  = true;
    res.response = transaction_sink.response();
    logger.info("E2 Setup procedure successful.");
  } else {
    res.success = false;
    if (transaction_sink.successful()) {
      logger.error("E2 Setup procedure failed: received response with unexpected transaction id.");
    } else if (transaction_sink.failed() and transaction_id_matches(transaction_sink, transaction_id)) {
      res.failure_present = true;
      res.failure         = transaction_sink.failure();
      logger.error("E2 Setup procedure failed: E2 SETUP FAILURE with cause \"{}\".", get_cause_str(res.failure->cause));
    } else if (transaction_sink.timeout_expired()) {
      res.no_answer = true;
      logger.error("E2 Setup procedure failed: no answer from the Near-RT RIC within {} s.", response_timeout.count());
    } else {
      logger.error("E2 Setup procedure failed.");
    }
  }
  return res;
}
