// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../ue_context/f1ap_du_ue.h"
#include "ocudu/f1ap/du/f1ap_du.h"
#include "ocudu/support/async/async_task.h"
#include <chrono>

namespace ocudu {
namespace odu {

/// \brief gNB-DU initiated UE Context Modification, TS 38.473 Section 8.3.5.
///
/// The gNB-DU sends a UE CONTEXT MODIFICATION REQUIRED with the CellGroupConfig that it changed, and waits for the
/// UE CONTEXT MODIFICATION CONFIRM or REFUSE of the gNB-CU. TS 38.473 defines no timer for the procedure: the gNB-DU
/// stops waiting after \c timeout. If the CONFIRM carries an RRC-Container IE, its RRC message is sent to the UE on
/// SRB1.
class f1ap_du_ue_context_modification_required_procedure
{
public:
  f1ap_du_ue_context_modification_required_procedure(const f1ap_ue_context_modification_required& request_,
                                                     f1ap_du_ue&                                  ue_,
                                                     std::chrono::milliseconds                    timeout_);

  void operator()(coro_context<async_task<f1ap_ue_context_modification_confirm>>& ctx);

  static const char* name() { return "UE Context Modification Required"; }

private:
  void                                 send_ue_context_modification_required();
  f1ap_ue_context_modification_confirm handle_outcome();

  const f1ap_ue_context_modification_required request;
  f1ap_du_ue&                                 ue;
  const std::chrono::milliseconds             timeout;
  const du_ue_index_t                         ue_index;
  ocudulog::basic_logger&                     logger;

  /// Time that the UE has to acknowledge the RRC container of a confirm.
  static constexpr std::chrono::milliseconds rrc_container_delivery_timeout{1000};

  protocol_transaction_outcome_observer<asn1::f1ap::ue_context_mod_confirm_s, asn1::f1ap::ue_context_mod_refuse_s>
      transaction_sink;

  f1ap_ue_context_modification_confirm result;
  /// SRB1 of the UE and the RRC container of the confirm that goes to the UE on it, if any.
  f1c_bearer* srb1_for_rrc_container = nullptr;
  byte_buffer rrc_container;
  bool        rrc_container_delivered = false;
};

} // namespace odu
} // namespace ocudu
