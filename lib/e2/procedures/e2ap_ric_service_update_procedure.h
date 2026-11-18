// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

/// \brief RIC Service Update procedure, as per O-RAN.WG3.TS.E2AP, Section 8.3.2.
///
/// Sends a RIC SERVICE UPDATE that lists the modified RAN functions and awaits the answer of the Near-RT RIC. It
/// neither adds nor deletes RAN functions, and it does not repeat an update that failed.
class e2ap_ric_service_update_procedure
{
public:
  e2ap_ric_service_update_procedure(const e2_ric_service_update_message& request_,
                                    uint8_t                              transaction_id_,
                                    e2_message_notifier&                 notif_,
                                    e2_event_manager&                    ev_mng_,
                                    ocudulog::basic_logger&              logger_);

  void operator()(coro_context<async_task<bool>>& ctx);

  static const char* name() { return "E2AP RIC Service Update Procedure"; }

private:
  void send_ric_service_update();

  const e2_ric_service_update_message request;
  const uint8_t                       transaction_id;
  e2_message_notifier&                notifier;
  e2_event_manager&                   ev_mng;
  ocudulog::basic_logger&             logger;

  protocol_transaction_outcome_observer<asn1::e2ap::ric_service_upd_ack_s, asn1::e2ap::ric_service_upd_fail_s>
      transaction_sink;
};

} // namespace ocudu
