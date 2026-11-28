// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/e2/subscription/e2_subscription.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

/// Sends the RIC SUBSCRIPTION DELETE REQUIRED of a message of kind deletion, as per O-RAN.WG3.TS.E2AP, Section 8.2.
void send_subscription_delete_required(e2_message_notifier&                    notifier,
                                       const e2_subscription_required_message& required,
                                       ocudulog::basic_logger&                 logger);

/// \brief RIC Subscription Modification Required procedure, as per O-RAN.WG3.TS.E2AP, Section 8.2.
///
/// Sends a RIC SUBSCRIPTION MODIFICATION REQUIRED and awaits the confirmation of the Near-RT RIC. If the RIC refuses
/// it, the node can still not serve the actions: it asks the RIC to delete the subscription with a RIC SUBSCRIPTION
/// DELETE REQUIRED.
class e2ap_subscription_modification_required_procedure
{
public:
  e2ap_subscription_modification_required_procedure(const asn1::e2ap::ric_sub_mod_required_s& request_,
                                                    e2_message_notifier&                      notif_,
                                                    e2_event_manager&                         ev_mng_,
                                                    e2_subscription_proc&                     subscription_mngr_,
                                                    timer_factory                             timers_,
                                                    ocudulog::basic_logger&                   logger_);

  void operator()(coro_context<async_task<void>>& ctx);

  static const char* name() { return "E2AP RIC Subscription Modification Required Procedure"; }

private:
  void handle_outcome();

  const asn1::e2ap::ric_sub_mod_required_s request;
  e2_message_notifier&                     notifier;
  e2_event_manager&                        ev_mng;
  e2_subscription_proc&                    subscription_mngr;
  timer_factory                            timers;
  ocudulog::basic_logger&                  logger;

  protocol_transaction_outcome_observer<asn1::e2ap::ric_sub_mod_confirm_s, asn1::e2ap::ric_sub_mod_refuse_s>
      transaction_sink;
};

} // namespace ocudu
