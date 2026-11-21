// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../common/e2_ric_authority.h"
#include "../common/e2ap_asn1_utils.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/e2/e2_messages.h"
#include "ocudu/e2/e2sm/e2sm_manager.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

class e2ap_ric_control_procedure
{
public:
  e2ap_ric_control_procedure(const e2_ric_control_request& request_,
                             e2_message_notifier&          notif_,
                             e2sm_manager&                 e2sm_mng_,
                             ocudulog::basic_logger&       logger,
                             const e2_ric_authority*       authority_ = nullptr);

  void operator()(coro_context<async_task<void>>& ctx);

  static const char* name() { return "E2AP RIC Control Procedure"; }

  void send_e2_ric_control_acknowledge(const e2_ric_control_request&  ctrl_request,
                                       const e2_ric_control_response& ctrl_response);
  void send_e2_ric_control_failure(const e2_ric_control_request&, const e2_ric_control_response& ctrl_response);

private:
  /// Counts the control in the counters of the RAN functions of the node.
  void count_control(bool executed, std::optional<slot_time> applied_slot) const noexcept;
  /// Returns true if the role of the RIC grants every style whose actions the control service runs for the request.
  bool indicated_styles_granted() const;
  /// Records a refusal of the control in the audit log.
  void audit_refusal(const char*                  detail,
                     ran_functions::audit_refusal kind = ran_functions::audit_refusal::other) const noexcept;

  ocudulog::basic_logger&      logger;
  const e2_ric_authority&      authority;
  e2_message_notifier&         ric_notif;
  e2sm_manager&                e2sm_mng;
  const e2_ric_control_request e2_request;
  e2sm_ric_control_response    e2sm_response;
  e2_ric_control_response      e2_response;
  e2sm_interface*              e2sm_iface = nullptr;
  e2sm_ric_control_request     ric_ctrl_req;
  e2sm_control_service*        control_service = nullptr;
};
} // namespace ocudu
