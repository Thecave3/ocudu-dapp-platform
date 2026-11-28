// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/e2/e2sm/e2sm_manager.h"
#include "ocudu/gateways/sctp_network_gateway.h"
#include "ocudu/support/async/async_task.h"
#include "ocudu/support/timers.h"

namespace ocudu {

/// \brief RIC Service Update procedure, as per O-RAN.WG3.TS.E2AP, Section 8.3.4.
///
/// Sends a RIC SERVICE UPDATE that lists the added, modified and deleted RAN functions and awaits the answer of the
/// Near-RT RIC. The added RAN functions that the RIC accepts serve subscriptions from then on; the deleted ones serve
/// none. After a failure with a time to wait, it sends the update again, at most max_retries times, as a new
/// transaction; it does not repeat an update that failed otherwise or that got no answer.
class e2ap_ric_service_update_procedure
{
public:
  e2ap_ric_service_update_procedure(const e2_ric_service_update_message& request_,
                                    uint8_t                              transaction_id_,
                                    e2_message_notifier&                 notif_,
                                    e2_event_manager&                    ev_mng_,
                                    e2sm_manager&                        e2sm_mngr_,
                                    ocudulog::basic_logger&              logger_,
                                    uint32_t                             max_pdu_length_ = SCTP_MAX_PDU_LENGTH);

  void operator()(coro_context<async_task<bool>>& ctx);

  static const char* name() { return "E2AP RIC Service Update Procedure"; }

  /// [Implementation-defined] Number of times the update is sent again after a failure with a time to wait.
  static constexpr unsigned max_retries = 2;

private:
  /// Returns true if the update is to be sent again, after the time to wait of the failure.
  bool retry_required();
  /// Returns the RIC SERVICE UPDATE of the request.
  e2_message make_ric_service_update() const;
  void       apply_accepted_functions();

  const e2_ric_service_update_message request;
  uint8_t                             transaction_id;
  e2_message_notifier&                notifier;
  e2_event_manager&                   ev_mng;
  e2sm_manager&                       e2sm_mngr;
  ocudulog::basic_logger&             logger;
  /// Largest PDU that the connection to the RIC sends.
  const uint32_t            max_pdu_length;
  unsigned                  nof_retries = 0;
  std::chrono::milliseconds time_to_wait{0};
  bool                      retry_now = false;

  async_single_event_observer<bool> retry_observer;

  protocol_transaction_outcome_observer<asn1::e2ap::ric_service_upd_ack_s, asn1::e2ap::ric_service_upd_fail_s>
      transaction_sink;
};

} // namespace ocudu
