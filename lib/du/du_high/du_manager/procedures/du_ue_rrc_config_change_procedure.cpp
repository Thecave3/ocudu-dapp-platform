// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "du_ue_rrc_config_change_procedure.h"
#include "../converters/asn1_rrc_config_helpers.h"
#include "../converters/scheduler_configuration_helpers.h"
#include "ocudu/asn1/rrc_nr/cell_group_config.h"
#include "ocudu/mac/mac_ue_configurator.h"
#include "ocudu/support/async/execute_on_blocking.h"

using namespace ocudu;
using namespace odu;

namespace {

/// Sets the outcome of a step that runs in the task loop of a UE to false if the loop discards the step.
class ue_loop_step_guard
{
public:
  explicit ue_loop_step_guard(std::shared_ptr<manual_event<bool>> ev_) : ev(std::move(ev_)) {}
  ue_loop_step_guard(ue_loop_step_guard&&) noexcept            = default;
  ue_loop_step_guard& operator=(ue_loop_step_guard&&) noexcept = default;
  ue_loop_step_guard(const ue_loop_step_guard&)                = delete;
  ue_loop_step_guard& operator=(const ue_loop_step_guard&)     = delete;
  ~ue_loop_step_guard()
  {
    if (ev != nullptr and not ev->is_set()) {
      ev->set(false);
    }
  }

  void set(bool result)
  {
    if (ev != nullptr and not ev->is_set()) {
      ev->set(result);
    }
  }

private:
  std::shared_ptr<manual_event<bool>> ev;
};

} // namespace

du_ue_rrc_config_change_procedure::du_ue_rrc_config_change_procedure(const du_ue_rrc_config_change_request& request_,
                                                                     du_ue_manager_repository&              ue_mng_,
                                                                     const du_cell_manager&                 cell_mng_,
                                                                     const du_manager_params& du_params_) :
  request(request_),
  ue_mng(ue_mng_),
  cell_mng(cell_mng_),
  du_params(du_params_),
  logger(ocudulog::fetch_basic_logger("DU-MNG"))
{
}

du_ue_rrc_config_change_response
du_ue_rrc_config_change_procedure::make_response(du_ue_rrc_config_change_response::result_type result,
                                                 std::string                                   detail)
{
  du_ue_rrc_config_change_response resp;
  resp.result = result;
  resp.detail = std::move(detail);
  if (result != du_ue_rrc_config_change_response::result_type::applied) {
    logger.info("du_ue={}: \"{}\" failed. Cause: {}", fmt::underlying(request.ue_id), name(), resp.detail);
  }
  return resp;
}

void du_ue_rrc_config_change_procedure::operator()(coro_context<async_task<du_ue_rrc_config_change_response>>& ctx)
{
  using result_type = du_ue_rrc_config_change_response::result_type;

  CORO_BEGIN(ctx);

  // Change execution context to DU manager.
  CORO_AWAIT(execute_on_blocking(du_params.services.du_mng_exec, du_params.services.timers));

  if (not prepare()) {
    CORO_EARLY_RETURN(response);
  }
  if (unchanged) {
    // The UE already has the configuration: nothing is signalled.
    CORO_EARLY_RETURN(make_response(result_type::applied, {}));
  }

  logger.info("ue={} c-rnti={}: \"{}\" started. The gNB-CU is asked to reconfigure the UE", ue_index, ue_rnti, name());

  // gNB-DU initiated UE Context Modification. The task loop of the UE stays free while the gNB-CU answers.
  CORO_AWAIT_VALUE(f1ap_outcome, du_params.f1ap.ue_mng.handle_ue_context_modification_required(f1ap_request));

  if (find_ue() == nullptr) {
    // The UE is gone, and its pending preparation with it.
    CORO_EARLY_RETURN(make_response(result_type::cu_refused, "The UE was removed during the change"));
  }
  if (not f1ap_outcome.success) {
    du_ue* ue                  = find_ue();
    ue->ric_rrc_change_running = false;
    ue->resources.discard_ric_rrc_config();
    switch (f1ap_outcome.outcome) {
      case f1ap_ue_context_modification_confirm::outcome_type::refused:
        CORO_EARLY_RETURN(
            make_response(result_type::cu_refused, fmt::format("The gNB-CU refused ({})", f1ap_outcome.refuse_cause)));
      case f1ap_ue_context_modification_confirm::outcome_type::timeout:
        CORO_EARLY_RETURN(make_response(result_type::cu_timeout, "The gNB-CU did not answer"));
      default:
        CORO_EARLY_RETURN(make_response(result_type::busy, "The UE Context Modification could not be started"));
    }
  }

  // The UE completed the RRC Reconfiguration: the DU takes the configuration.
  apply_event = dispatch_apply();
  CORO_AWAIT_VALUE(applied, *apply_event);

  if (du_ue* ue = find_ue(); ue != nullptr) {
    ue->ric_rrc_change_running = false;
  }
  if (not applied) {
    CORO_EARLY_RETURN(make_response(result_type::resources_unavailable, "The MAC did not take the configuration"));
  }
  logger.info("ue={} c-rnti={}: \"{}\" finished successfully", ue_index, ue_rnti, name());
  CORO_RETURN(make_response(result_type::applied, {}));
}

du_ue* du_ue_rrc_config_change_procedure::find_ue() const
{
  du_ue* ue = ue_mng.find_ue(ue_index);
  // A UE index is reused once its UE is removed: the identifiers tell whether the UE is the same.
  if (ue == nullptr or ue->rnti != ue_rnti or ue->f1ap_ue_id != f1ap_ue_id) {
    return nullptr;
  }
  return ue;
}

bool du_ue_rrc_config_change_procedure::prepare()
{
  using result_type = du_ue_rrc_config_change_response::result_type;

  du_ue* ue = ue_mng.find_f1ap_ue_id(request.ue_id);
  if (ue == nullptr) {
    response = make_response(result_type::ue_not_found, "UE not found");
    return false;
  }
  if (ue->ric_rrc_change_running) {
    response = make_response(result_type::busy, "Another change of the RRC configuration of the UE is running");
    return false;
  }
  if (ue->reestablished_cfg_pending != nullptr) {
    response = make_response(result_type::busy, "The UE is reestablishing");
    return false;
  }
  ue_index   = ue->ue_index;
  ue_rnti    = ue->rnti;
  f1ap_ue_id = ue->f1ap_ue_id;

  du_ue_ric_rrc_config ric_cfg;
  ric_cfg.drx              = request.drx;
  ric_cfg.sr_period        = request.sr_period;
  ric_cfg.configured_grant = request.configured_grant;
  ric_cfg.mcs_table        = request.mcs_table;
  if (ric_cfg.empty()) {
    response = make_response(result_type::not_supported, "The request changes nothing");
    return false;
  }

  expected<du_ue_resource_config, std::string> prepared = ue->resources.prepare_ric_rrc_config(ric_cfg);
  if (not prepared.has_value()) {
    const bool no_resources = prepared.error().find("resources left") != std::string::npos;
    response =
        make_response(no_resources ? result_type::resources_unavailable : result_type::not_supported, prepared.error());
    return false;
  }

  // CellGroupConfig change from the current configuration of the UE to the prepared one.
  const cell_rrm_config&         pcell_rrm = cell_mng.get_cell_rrm_cfg(ue->pcell_index);
  asn1::rrc_nr::cell_group_cfg_s asn1_change;
  calculate_cell_group_config_diff(asn1_change, ue->resources.value(), prepared.value(), pcell_rrm);
  asn1::rrc_nr::cell_group_cfg_s asn1_no_change;
  calculate_cell_group_config_diff(asn1_no_change, ue->resources.value(), ue->resources.value(), pcell_rrm);

  byte_buffer change_bytes;
  byte_buffer no_change_bytes;
  {
    asn1::bit_ref bref{change_bytes};
    if (asn1::pack(bref, asn1_change) != asn1::OCUDUASN_SUCCESS) {
      ue->resources.discard_ric_rrc_config();
      response = make_response(result_type::not_supported, "The CellGroupConfig of the change cannot be encoded");
      return false;
    }
  }
  {
    asn1::bit_ref bref{no_change_bytes};
    if (asn1::pack(bref, asn1_no_change) != asn1::OCUDUASN_SUCCESS) {
      no_change_bytes.clear();
    }
  }
  if (change_bytes == no_change_bytes) {
    ue->resources.commit_ric_rrc_config();
    unchanged = true;
    return true;
  }

  f1ap_request.ue_index       = ue_index;
  f1ap_request.cell_group_cfg = std::move(change_bytes);
  f1ap_request.cause          = f1ap_ue_context_modification_required::cause_type::om_intervention;

  ue->ric_rrc_change_running = true;
  return true;
}

/// Asks the MAC to take the configuration of the UE.
static async_task<mac_ue_reconfiguration_response> reconfigure_mac(const du_ue& ue, const du_manager_params& params)
{
  mac_ue_reconfiguration_request mac_req;
  mac_req.ue_index           = ue.ue_index;
  mac_req.crnti              = ue.rnti;
  mac_req.pcell_index        = ue.pcell_index;
  mac_req.mac_cell_group_cfg = ue.resources->cell_group.mcg_cfg;
  mac_req.phy_cell_group_cfg = ue.resources->cell_group.pcg_cfg;
  mac_req.sched_cfg          = create_scheduler_ue_config_request(ue, *ue.resources);
  // The UE already applies the configuration: the scheduler takes it without the fallback of an RRC procedure.
  mac_req.sched_cfg.cause     = sched_ue_config_request::causes::not_rrc_proc;
  const ue_cell_config& pcell = ue.resources->cell_group.cells.at(SERVING_PCELL_IDX);
  mac_req.cs_rnti_requested =
      pcell.serv_cell_cfg.ul_config.has_value() and pcell.serv_cell_cfg.ul_config->init_ul_bwp.cg_cfg.has_value();
  return params.mac.mgr.get_ue_configurator().handle_ue_reconfiguration_request(mac_req);
}

std::shared_ptr<manual_event<bool>> du_ue_rrc_config_change_procedure::dispatch_apply()
{
  auto ev = std::make_shared<manual_event<bool>>();

  // The step does not refer to the procedure, which may end before the task loop of the UE runs it.
  ue_mng.schedule_async_task(
      ue_index,
      launch_async([&ue_mng  = ue_mng,
                    &params  = du_params,
                    idx      = ue_index,
                    rnti     = ue_rnti,
                    f1ap_id  = f1ap_ue_id,
                    guard    = ue_loop_step_guard{ev},
                    mac_resp = mac_ue_reconfiguration_response{}](coro_context<async_task<void>>& ctx) mutable {
        CORO_BEGIN(ctx);
        {
          du_ue* ue = ue_mng.find_ue(idx);
          if (ue == nullptr or ue->rnti != rnti or ue->f1ap_ue_id != f1ap_id) {
            guard.set(false);
            CORO_EARLY_RETURN();
          }
          ue->resources.commit_ric_rrc_config();
        }
        CORO_AWAIT_VALUE(mac_resp, reconfigure_mac(*ue_mng.find_ue(idx), params));
        {
          du_ue* ue = ue_mng.find_ue(idx);
          if (ue != nullptr and mac_resp.result) {
            if (mac_resp.cs_rnti_allocated.has_value()) {
              ue->resources.set_cs_rnti(*mac_resp.cs_rnti_allocated);
            } else {
              ue->resources.clear_cs_rnti();
            }
          }
        }
        guard.set(mac_resp.result);
        CORO_RETURN();
      }));
  return ev;
}
