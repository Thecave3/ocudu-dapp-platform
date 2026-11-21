// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/e2/e2sm/e2sm_manager.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

/// \brief RIC Service Update procedure, as per O-RAN.WG3.TS.E2AP, Section 8.3.4.
///
/// Sends a RIC SERVICE UPDATE that lists the added, modified and deleted RAN functions and awaits the answer of the
/// Near-RT RIC. The added RAN functions that the RIC accepts serve subscriptions from then on; the deleted ones serve
/// none. It does not repeat an update that failed.
class e2ap_ric_service_update_procedure
{
public:
  e2ap_ric_service_update_procedure(const e2_ric_service_update_message& request_,
                                    uint8_t                              transaction_id_,
                                    e2_message_notifier&                 notif_,
                                    e2_event_manager&                    ev_mng_,
                                    e2sm_manager&                        e2sm_mngr_,
                                    ocudulog::basic_logger&              logger_);

  void operator()(coro_context<async_task<bool>>& ctx);

  static const char* name() { return "E2AP RIC Service Update Procedure"; }

private:
  void send_ric_service_update();
  void apply_accepted_functions();

  const e2_ric_service_update_message request;
  const uint8_t                       transaction_id;
  e2_message_notifier&                notifier;
  e2_event_manager&                   ev_mng;
  e2sm_manager&                       e2sm_mngr;
  ocudulog::basic_logger&             logger;

  protocol_transaction_outcome_observer<asn1::e2ap::ric_service_upd_ack_s, asn1::e2ap::ric_service_upd_fail_s>
      transaction_sink;
};

} // namespace ocudu
