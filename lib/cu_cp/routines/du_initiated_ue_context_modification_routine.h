// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../ue_manager/cu_cp_ue_impl.h"
#include "ocudu/f1ap/cu_cp/f1ap_cu.h"
#include "ocudu/rrc/rrc_ue.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu::ocucp {

/// \brief gNB-CU side of the gNB-DU initiated UE Context Modification, TS 38.473 Section 8.3.5.
///
/// The gNB-DU changed the CellGroupConfig of the UE and sent it in the DU to CU RRC Information of a UE CONTEXT
/// MODIFICATION REQUIRED. The CU-CP sends it to the UE as the masterCellGroup of an RRC Reconfiguration (with the
/// MeasGapConfig, if the gNB-DU changed it), and answers with a UE CONTEXT MODIFICATION CONFIRM once the UE completed
/// the reconfiguration, as in TS 38.401, Section 8.3. It answers with a UE CONTEXT MODIFICATION REFUSE when the UE
/// cannot be reconfigured (a mobility procedure forbids it), when the CellGroupConfig cannot be decoded, or when the
/// RRC Reconfiguration fails.
class du_initiated_ue_context_modification_routine
{
public:
  du_initiated_ue_context_modification_routine(const f1ap_ue_context_modification_required& request_,
                                               const cu_cp_ue_context&                      ue_ctxt_,
                                               f1ap_ue_context_manager&                     f1ap_ue_ctxt_mng_,
                                               rrc_ue_interface&                            rrc_ue_,
                                               ocudulog::basic_logger&                      logger_);

  void operator()(coro_context<async_task<void>>& ctx);

  static const char* name() { return "DU-initiated UE Context Modification Routine"; }

private:
  void refuse(f1ap_cause_t cause);

  const f1ap_ue_context_modification_required request;
  const cu_cp_ue_context&                     ue_ctxt;
  f1ap_ue_context_manager&                    f1ap_ue_ctxt_mng;
  rrc_ue_interface&                           rrc_ue;
  ocudulog::basic_logger&                     logger;

  rrc_reconfiguration_procedure_request rrc_reconfig_args;
  bool                                  rrc_reconfig_result = false;
};

} // namespace ocudu::ocucp
