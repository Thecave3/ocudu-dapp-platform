// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/gateways/sctp_network_gateway.h"
#include "ocudu/support/async/async_event_source.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

class e2ap_setup_procedure
{
public:
  e2ap_setup_procedure(const e2_setup_request_message& request_,
                       e2_message_notifier&            notif_,
                       e2_event_manager&               ev_mng_,
                       ocudulog::basic_logger&         logger,
                       async_event_source<bool>&       cancel_event_,
                       uint32_t                        max_pdu_length_ = SCTP_MAX_PDU_LENGTH);

  void operator()(coro_context<async_task<e2_setup_response_message>>& ctx);

  static const char* name() { return "E2AP Setup Procedure"; }

  /// [Implementation-defined] Time the procedure waits for the answer of the RIC to one E2 SETUP REQUEST.
  static constexpr std::chrono::seconds response_timeout{5};

  /// [Implementation-defined] Returns the wait before the next E2 SETUP REQUEST once the RIC left the previous one
  /// unanswered, given the number of retries already made: 1 s, doubled at each retry, at most 16 s.
  static std::chrono::seconds no_answer_backoff(unsigned retries_made);

private:
  /// Returns the E2 SETUP REQUEST of the current transaction.
  e2_message make_e2_setup_request() const;

  /// Send E2 SETUP REQUEST.
  void send_e2_setup_request();

  /// Returns whether the outcome is the answer to an earlier request of the procedure, not to the last one.
  bool is_late_answer() const;

  /// Checks whether we should attempt again to connect to E2.
  bool retry_required();

  /// Creates procedure result to send back to procedure caller.
  e2_setup_response_message create_e2_setup_result();

  const e2_setup_request_message request;
  e2_message_notifier&           notifier;
  e2_event_manager&              ev_mng;
  ocudulog::basic_logger&        logger;
  async_event_source<bool>&      cancel_event;
  /// Largest PDU that the connection to the RIC sends.
  const uint32_t max_pdu_length;

  async_single_event_observer<bool>                                                             wait_observer;
  protocol_transaction_outcome_observer<asn1::e2ap::e2setup_resp_s, asn1::e2ap::e2setup_fail_s> transaction_sink;
  unsigned                                                                                      e2_setup_retry_no = 0;
  unsigned                                                                                      nof_attempts      = 0;
  uint8_t                                                                                       transaction_id    = 0;
  std::chrono::seconds                                                                          time_to_wait{0};
  bool                                                                                          timer_expired = false;
  /// Whether the loss of the association or the stop of the E2 interface ended the wait before a retry.
  bool wait_cancelled = false;
};

} // namespace ocudu
