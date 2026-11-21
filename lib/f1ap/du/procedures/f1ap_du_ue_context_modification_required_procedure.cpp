// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "f1ap_du_ue_context_modification_required_procedure.h"
#include "proc_logger.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents_ue.h"
#include "ocudu/f1ap/f1ap_message.h"

using namespace ocudu;
using namespace odu;
using namespace asn1::f1ap;

f1ap_du_ue_context_modification_required_procedure::f1ap_du_ue_context_modification_required_procedure(
    const f1ap_ue_context_modification_required& request_,
    f1ap_du_ue&                                  ue_,
    std::chrono::milliseconds                    timeout_) :
  request{request_.ue_index, request_.cell_group_cfg.copy(), request_.meas_gap_cfg.copy(), request_.cause},
  ue(ue_),
  timeout(timeout_),
  ue_index(ue_.context.ue_index),
  logger(ocudulog::fetch_basic_logger("DU-F1"))
{
}

void f1ap_du_ue_context_modification_required_procedure::operator()(
    coro_context<async_task<f1ap_ue_context_modification_confirm>>& ctx)
{
  CORO_BEGIN(ctx);

  // The procedure is UE associated: it needs the logical F1 connection of the UE, which the gNB-CU establishes with
  // its first message for the UE.
  if (ue.context.gnb_cu_ue_f1ap_id == gnb_cu_ue_f1ap_id_t::invalid or ue.context.marked_for_release) {
    logger.info("{}: Procedure not started. Cause: The UE has no logical F1 connection",
                f1ap_log_prefix{ue.context, name()});
    CORO_EARLY_RETURN(f1ap_ue_context_modification_confirm{
        false, f1ap_ue_context_modification_confirm::outcome_type::not_started, {}});
  }
  if (ue.ue_ctx_mod_required_running) {
    logger.info("{}: Procedure not started. Cause: Another gNB-DU initiated UE Context Modification is running",
                f1ap_log_prefix{ue.context, name()});
    CORO_EARLY_RETURN(f1ap_ue_context_modification_confirm{
        false, f1ap_ue_context_modification_confirm::outcome_type::not_started, {}});
  }
  ue.ue_ctx_mod_required_running = true;

  logger.debug("{}: Procedure started...", f1ap_log_prefix{ue.context, name()});

  // Subscribe to the outcome before sending, so that an answer cannot be missed.
  transaction_sink.subscribe_to(ue.ue_ctx_mod_required_outcome, timeout);

  send_ue_context_modification_required();

  CORO_AWAIT(transaction_sink);

  if (transaction_sink.cancelled()) {
    // The UE context is gone: it must not be accessed any more.
    logger.info("ue={}: \"{}\" cancelled. Cause: The UE context was removed", ue_index, name());
    CORO_EARLY_RETURN(
        f1ap_ue_context_modification_confirm{false, f1ap_ue_context_modification_confirm::outcome_type::cancelled, {}});
  }

  result = handle_outcome();

  // "If the UE CONTEXT MODIFICATION CONFIRM message contains the RRC-Container IE, the gNB-DU shall send the
  // corresponding RRC message to the UE" (TS 38.473, Section 8.3.5.2). The UE applies the configuration on that RRC
  // message: the procedure ends once the UE acknowledged it, so that the DU does not apply the configuration before.
  if (srb1_for_rrc_container != nullptr) {
    CORO_AWAIT_VALUE(rrc_container_delivered,
                     srb1_for_rrc_container->handle_pdu_and_await_delivery(
                         std::move(rrc_container), false, rrc_container_delivery_timeout));
    if (not rrc_container_delivered) {
      logger.warning("ue={}: \"{}\": The UE did not acknowledge the RRC container of the confirm within {} ms",
                     ue_index,
                     name(),
                     rrc_container_delivery_timeout.count());
    }
  }

  CORO_RETURN(result);
}

void f1ap_du_ue_context_modification_required_procedure::send_ue_context_modification_required()
{
  f1ap_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
  ue_context_mod_required_s& req = msg.pdu.init_msg().value.ue_context_mod_required();

  req->gnb_du_ue_f1ap_id = to_underlying(ue.context.gnb_du_ue_f1ap_id);
  req->gnb_cu_ue_f1ap_id = to_underlying(ue.context.gnb_cu_ue_f1ap_id);

  // DU to CU RRC Information IE: the CellGroupConfig that the DU changed (TS 38.473, Section 9.3.1.26).
  req->du_to_cu_rrc_info_present        = true;
  req->du_to_cu_rrc_info.cell_group_cfg = request.cell_group_cfg.copy();
  if (not request.meas_gap_cfg.empty()) {
    req->du_to_cu_rrc_info.meas_gap_cfg = request.meas_gap_cfg.copy();
  }

  switch (request.cause) {
    case f1ap_ue_context_modification_required::cause_type::action_desirable_for_radio_reasons:
      req->cause.set_radio_network().value = cause_radio_network_opts::action_desirable_for_radio_reasons;
      break;
    case f1ap_ue_context_modification_required::cause_type::om_intervention:
      req->cause.set_misc().value = cause_misc_opts::om_intervention;
      break;
  }

  ue.f1ap_msg_notifier.on_new_message(msg);
}

f1ap_ue_context_modification_confirm f1ap_du_ue_context_modification_required_procedure::handle_outcome()
{
  ue.ue_ctx_mod_required_running = false;

  f1ap_ue_context_modification_confirm outcome;
  if (transaction_sink.successful()) {
    const ue_context_mod_confirm_s& confirm = transaction_sink.response();
    outcome.success                         = true;
    outcome.outcome                         = f1ap_ue_context_modification_confirm::outcome_type::confirmed;

    // The RRC-Container IE of the confirm goes to the UE on SRB1.
    if (confirm->rrc_container_present and not confirm->rrc_container.empty()) {
      if (f1c_bearer* srb1 = ue.bearers.find_srb(srb_id_t::srb1); srb1 != nullptr) {
        ue.context.rrc_state   = f1ap_ue_context::ue_rrc_state::config_pending;
        srb1_for_rrc_container = srb1;
        rrc_container          = confirm->rrc_container.copy();
      } else {
        logger.warning("{}: Discarding the RRC-Container IE. Cause: The UE has no SRB1",
                       f1ap_log_prefix{ue.context, name()});
      }
    }
    logger.debug("{}: Procedure finished successfully", f1ap_log_prefix{ue.context, name()});
    return outcome;
  }

  if (transaction_sink.failed()) {
    outcome.outcome      = f1ap_ue_context_modification_confirm::outcome_type::refused;
    outcome.refuse_cause = transaction_sink.failure()->cause.type().to_string();
    logger.info("{}: Procedure refused by the gNB-CU", f1ap_log_prefix{ue.context, name()});
    return outcome;
  }

  outcome.outcome = f1ap_ue_context_modification_confirm::outcome_type::timeout;
  logger.warning("{}: Procedure failed. Cause: No answer of the gNB-CU within {} ms",
                 f1ap_log_prefix{ue.context, name()},
                 timeout.count());
  return outcome;
}
