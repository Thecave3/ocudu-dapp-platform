// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "du_initiated_ue_context_modification_routine.h"
#include "pdu_session_routine_helpers.h"

using namespace ocudu;
using namespace ocudu::ocucp;

du_initiated_ue_context_modification_routine::du_initiated_ue_context_modification_routine(
    const f1ap_ue_context_modification_required& request_,
    const cu_cp_ue_context&                      ue_ctxt_,
    f1ap_ue_context_manager&                     f1ap_ue_ctxt_mng_,
    rrc_ue_interface&                            rrc_ue_,
    ocudulog::basic_logger&                      logger_) :
  request{request_.ue_index,
          f1ap_du_to_cu_rrc_info{request_.du_to_cu_rrc_info.cell_group_cfg.copy(),
                                 request_.du_to_cu_rrc_info.meas_gap_cfg.copy(),
                                 request_.du_to_cu_rrc_info.requested_p_max_fr1.copy()},
          request_.cause},
  ue_ctxt(ue_ctxt_),
  f1ap_ue_ctxt_mng(f1ap_ue_ctxt_mng_),
  rrc_ue(rrc_ue_),
  logger(logger_)
{
}

void du_initiated_ue_context_modification_routine::refuse(f1ap_cause_t cause)
{
  f1ap_ue_context_modification_required_outcome outcome;
  outcome.ue_index  = request.ue_index;
  outcome.confirmed = false;
  outcome.cause     = cause;
  f1ap_ue_ctxt_mng.handle_ue_context_modification_required_outcome(outcome);
}

void du_initiated_ue_context_modification_routine::operator()(coro_context<async_task<void>>& ctx)
{
  CORO_BEGIN(ctx);

  logger.debug("ue={}: \"{}\" started...", request.ue_index, name());

  // A handover forbids other reconfigurations of the UE: its RRC Reconfiguration carries the configuration of the
  // target.
  if (ue_ctxt.reconfiguration_disabled) {
    logger.info("ue={}: \"{}\" refused. Cause: The UE cannot be reconfigured", request.ue_index, name());
    refuse(f1ap_cause_radio_network_t::interaction_with_other_proc);
    CORO_EARLY_RETURN();
  }

  // The DU to CU RRC Information of the UE CONTEXT MODIFICATION REQUIRED carries the CellGroupConfig that the gNB-DU
  // changed.
  if (request.du_to_cu_rrc_info.cell_group_cfg.empty() or
      not verify_and_log_cell_group_config(request.du_to_cu_rrc_info.cell_group_cfg, logger)) {
    logger.warning("ue={}: \"{}\" refused. Cause: The gNB-DU sent no valid CellGroupConfig", request.ue_index, name());
    refuse(cause_protocol_t::semantic_error);
    CORO_EARLY_RETURN();
  }

  rrc_reconfig_args.non_crit_ext.emplace().master_cell_group = request.du_to_cu_rrc_info.cell_group_cfg.copy();
  if (not request.du_to_cu_rrc_info.meas_gap_cfg.empty()) {
    rrc_reconfig_args.meas_gap_cfg = request.du_to_cu_rrc_info.meas_gap_cfg.copy();
  }

  CORO_AWAIT_VALUE(rrc_reconfig_result, rrc_ue.handle_rrc_reconfiguration_request(rrc_reconfig_args));

  if (not rrc_reconfig_result) {
    logger.warning("ue={}: \"{}\" failed. Cause: The RRC Reconfiguration failed", request.ue_index, name());
    refuse(f1ap_cause_radio_network_t::unspecified);
    CORO_EARLY_RETURN();
  }

  // The UE completed the reconfiguration: the configuration of the UE is the one of the gNB-DU.
  rrc_ue.update_cell_group_config(request.du_to_cu_rrc_info.cell_group_cfg.copy());
  {
    f1ap_ue_context_modification_required_outcome outcome;
    outcome.ue_index  = request.ue_index;
    outcome.confirmed = true;
    f1ap_ue_ctxt_mng.handle_ue_context_modification_required_outcome(outcome);
  }

  logger.info("ue={}: \"{}\" finished successfully", request.ue_index, name());
  CORO_RETURN();
}
