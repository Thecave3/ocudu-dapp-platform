// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

/// \brief E2 node initiated Reset procedure, as per O-RAN.WG3.TS.E2AP, Section 8.3.2.
///
/// Sends a RESET REQUEST and awaits the RESET RESPONSE of the Near-RT RIC. The caller has already removed the
/// subscriptions of the node.
class e2ap_reset_procedure
{
public:
  e2ap_reset_procedure(const asn1::e2ap::cause_c& cause_,
                       uint8_t                    transaction_id_,
                       e2_message_notifier&       notif_,
                       e2_event_manager&          ev_mng_,
                       ocudulog::basic_logger&    logger_);

  void operator()(coro_context<async_task<bool>>& ctx);

  static const char* name() { return "E2AP Reset Procedure"; }

private:
  void send_reset_request();

  const asn1::e2ap::cause_c cause;
  const uint8_t             transaction_id;
  e2_message_notifier&      notifier;
  e2_event_manager&         ev_mng;
  ocudulog::basic_logger&   logger;

  protocol_transaction_outcome_observer<asn1::e2ap::reset_resp_s> transaction_sink;
};

} // namespace ocudu
