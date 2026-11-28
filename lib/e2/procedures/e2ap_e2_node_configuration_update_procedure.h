// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/support/async/async_task.h"
#include "ocudu/support/timers.h"

namespace ocudu {

/// \brief E2 Node Configuration Update procedure, as per O-RAN.WG3.TS.E2AP, Section 8.3.5.
///
/// Sends an E2 NODE CONFIGURATION UPDATE with the added, updated and removed node component configurations and awaits
/// the answer of the Near-RT RIC. After a failure with a time to wait, it sends the update again, at most
/// max_retries times.
class e2ap_e2_node_configuration_update_procedure
{
public:
  e2ap_e2_node_configuration_update_procedure(const e2_node_configuration_update_message& request_,
                                              uint8_t                                     transaction_id_,
                                              e2_message_notifier&                        notif_,
                                              e2_event_manager&                           ev_mng_,
                                              ocudulog::basic_logger&                     logger_);

  void operator()(coro_context<async_task<bool>>& ctx);

  static const char* name() { return "E2AP E2 Node Configuration Update Procedure"; }

  /// [Implementation-defined] Number of times the update is sent again after a failure with a time to wait.
  static constexpr unsigned max_retries = 2;

private:
  void send_e2_node_configuration_update();
  /// Returns true if the update is to be sent again, after the time to wait of the failure.
  bool retry_required();
  void log_acknowledge();

  /// Configurations to send, sharing the octets of the configurations of the caller.
  e2_node_configuration_update_message request;
  uint8_t                              transaction_id;
  e2_message_notifier&                 notifier;
  e2_event_manager&                    ev_mng;
  ocudulog::basic_logger&              logger;
  unsigned                             nof_retries = 0;
  std::chrono::milliseconds            time_to_wait{0};
  bool                                 retry_now = false;

  async_single_event_observer<bool> retry_observer;

  protocol_transaction_outcome_observer<asn1::e2ap::e2node_cfg_upd_ack_s, asn1::e2ap::e2node_cfg_upd_fail_s>
      transaction_sink;
};

} // namespace ocudu
