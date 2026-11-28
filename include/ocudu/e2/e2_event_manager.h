// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/support/async/protocol_transaction_manager.h"
#include <map>

namespace ocudu {

class e2_event_manager
{
public:
  protocol_transaction_event_source<asn1::e2ap::e2setup_resp_s, asn1::e2ap::e2setup_fail_s>       e2_setup_outcome;
  protocol_transaction_event_source<asn1::e2ap::e2_removal_resp_s, asn1::e2ap::e2_removal_fail_s> e2_removal_outcome;
  protocol_transaction_event_source<asn1::e2ap::ric_service_upd_ack_s, asn1::e2ap::ric_service_upd_fail_s>
                                                              ric_service_update_outcome;
  protocol_transaction_event_source<asn1::e2ap::reset_resp_s> reset_outcome;
  protocol_transaction_event_source<asn1::e2ap::e2node_cfg_upd_ack_s, asn1::e2ap::e2node_cfg_upd_fail_s>
      e2node_cfg_upd_outcome;

  std::map<std::tuple<uint32_t, uint32_t>,
           std::unique_ptr<protocol_transaction_event_source<asn1::e2ap::ric_sub_delete_request_s>>>
      sub_del_reqs;

  /// Answers of the RIC to the RIC SUBSCRIPTION MODIFICATION REQUIRED of each subscription, by RIC Requestor ID, RIC
  /// Instance ID and RAN Function ID: an answer that names another RAN function answers none of them.
  std::map<std::tuple<uint32_t, uint32_t, uint32_t>,
           std::unique_ptr<
               protocol_transaction_event_source<asn1::e2ap::ric_sub_mod_confirm_s, asn1::e2ap::ric_sub_mod_refuse_s>>>
      sub_mod_required_outcomes;

  /// Wait of a RIC Service Update before it is sent again. False ends the wait and the procedure.
  async_event_source<bool> ric_service_update_retry;
  /// Wait of an E2 Node Configuration Update before it is sent again. False ends the wait and the procedure.
  async_event_source<bool> e2node_cfg_upd_retry;

  void add_sub_del_req(const asn1::e2ap::ric_request_id_s& ric_request_id, timer_factory timer)
  {
    sub_del_reqs[{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id}] =
        std::make_unique<protocol_transaction_event_source<asn1::e2ap::ric_sub_delete_request_s>>(timer);
  }
  /// Cancels the procedures of the E2 node that wait for an answer of the Near-RT RIC.
  void cancel_node_initiated_procedures()
  {
    ric_service_update_outcome.set(protocol_transaction_failure::cancel);
    ric_service_update_retry.set(false);
    e2node_cfg_upd_outcome.set(protocol_transaction_failure::cancel);
    e2node_cfg_upd_retry.set(false);
    for (auto& outcome : sub_mod_required_outcomes) {
      if (outcome.second != nullptr) {
        outcome.second->set(protocol_transaction_failure::cancel);
      }
    }
  }

  /// Cancels every procedure of the E2 node that waits for the Near-RT RIC, the E2 Setup, the E2 Removal and the
  /// Reset included.
  void cancel_all_node_initiated_procedures()
  {
    cancel_node_initiated_procedures();
    e2_setup_outcome.set(protocol_transaction_failure::cancel);
    e2_removal_outcome.set(protocol_transaction_failure::cancel);
    reset_outcome.set(protocol_transaction_failure::cancel);
  }

  explicit e2_event_manager(timer_factory timers) :
    e2_setup_outcome(timers),
    e2_removal_outcome(timers),
    ric_service_update_outcome(timers),
    reset_outcome(timers),
    e2node_cfg_upd_outcome(timers),
    ric_service_update_retry(timers),
    e2node_cfg_upd_retry(timers)
  {
  }

  ~e2_event_manager()
  {
    // A procedure that waits to send its request again must not outlive the source of its wait.
    ric_service_update_retry.set(false);
    e2node_cfg_upd_retry.set(false);
  }
};

} // namespace ocudu
