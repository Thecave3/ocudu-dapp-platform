// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/support/async/async_task.h"
#include "ocudu/support/timers.h"

namespace ocudu {

class e2_association_set;

/// \brief E2 Connection Update procedure, as per O-RAN.WG3.TS.E2AP, Section 8.3.6.
///
/// The node sets up the associations to add, changes the usage of those to modify and removes those to remove. A
/// request that would remove the first association, over which the node ran E2 Setup, is refused. An association
/// that cannot be set up, or a usage that would leave the RIC services or the support functions without an
/// association, is listed as failed. Without an association set the node keeps one association: an addition and a
/// usage other than both are listed as failed.
class e2ap_connection_update_procedure
{
public:
  e2ap_connection_update_procedure(const asn1::e2ap::e2conn_upd_s& request_,
                                   e2_message_notifier&            ric_notif_,
                                   timer_factory                   timers_,
                                   ocudulog::basic_logger&         logger_,
                                   e2_association_set*             associations_ = nullptr);

  void operator()(coro_context<async_task<void>>& ctx);

  static const char* name() { return "E2AP Connection Update Procedure"; }

private:
  // results senders
  void send_e2_connection_update_ack();
  void send_e2_connection_update_failure();

  const asn1::e2ap::e2conn_upd_s request;
  ocudulog::basic_logger&        logger;
  e2_message_notifier&           ric_notif;
  timer_factory                  timers;
  e2_association_set*            associations;
};

} // namespace ocudu
