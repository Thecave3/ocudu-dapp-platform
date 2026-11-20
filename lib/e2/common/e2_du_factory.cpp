// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2_du_factory.h"
#include "e2_entity.h"
#include "e2_impl.h"
#include "e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "e2sm/e2sm_ccc/e2sm_ccc_cfg_defs.h"
#include "e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.h"
#include "e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.h"
#include "e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "e2sm/e2sm_dapp/e2sm_dapp_factory.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "e2sm/e2sm_llc/e2sm_llc_asn1_packer.h"
#include "e2sm/e2sm_llc/e2sm_llc_impl.h"
#include "e2sm/e2sm_rc/e2sm_rc_asn1_packer.h"
#include "e2sm/e2sm_rc/e2sm_rc_control_action_du_executor.h"
#include "e2sm/e2sm_rc/e2sm_rc_control_action_ue_rrc_du_executor.h"
#include "e2sm/e2sm_rc/e2sm_rc_control_service_impl.h"
#include "e2sm/e2sm_rc/e2sm_rc_impl.h"
#include "e2sm/e2sm_rc/e2sm_rc_node_info_report.h"
#include "ocudu/e2/e2_agent_dependencies.h"
#include "ocudu/e2/e2sm/e2sm_core_adapter.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"

using namespace ocudu;

std::unique_ptr<e2_agent> ocudu::create_e2_du_agent(const e2ap_config& e2ap_cfg_, e2ap_dependencies dependencies)
{
  e2_agent_dependencies agent_dependencies{.logger    = dependencies.logger,
                                           .e2_client = dependencies.e2_client,
                                           .timers    = dependencies.timers,
                                           .task_exec = dependencies.e2_exec,
                                           .node_component_config_provider =
                                               std::move(dependencies.node_component_config_provider),
                                           .e2sm_modules = {}};

  // E2SM-KPM
  if (e2ap_cfg_.e2sm_kpm_enabled) {
    ocudu_assert(dependencies.f1ap_ue_id_translator, "Invalid F1AP UE id translator");
    ocudu_assert(dependencies.e2_metrics_var, "Invalid E2 metrics");

    // The KPM core is the one of the node when the application shares it with its E3 agent. An agent on its own
    // creates the core, on its own timers and executor.
    std::shared_ptr<du_kpm_function_core> kpm_core = dependencies.kpm_core;
    if (kpm_core == nullptr) {
      kpm_core = create_du_kpm_function_core(kpm_function_core_config{dependencies.timers, nullptr});
    }
    kpm_core->set_ue_id_translator(dependencies.f1ap_ue_id_translator);
    dependencies.e2_metrics_var->connect_e2_du_meas_provider(make_kpm_metrics_forwarder(kpm_core));
    agent_dependencies.e2sm_modules.push_back(create_e2sm_core_module(
        e2sm_kpm_asn1_packer::ran_func_id, std::move(kpm_core), dependencies.e2_exec, dependencies.logger));
  }

  // E2SM-RC
  if (e2ap_cfg_.e2sm_rc_enabled) {
    ocudu_assert(dependencies.du_configurator, "Invalid DU configurator");
    ocudu_assert(dependencies.f1ap_ue_id_translator, "Invalid F1AP UE id translator");

    auto e2sm_rc_packer             = std::make_unique<e2sm_rc_asn1_packer>();
    auto e2sm_rc_iface              = std::make_unique<e2sm_rc_impl>(dependencies.logger, *e2sm_rc_packer);
    int  control_service_style_id   = 2;
    auto rc_control_service_style   = std::make_unique<e2sm_rc_control_service>(control_service_style_id);
    ocudu_assert(dependencies.slice_policy, "Invalid slice policy core");
    auto rc_control_action_executor =
        std::make_unique<e2sm_rc_control_action_2_6_du_executor>(*dependencies.du_configurator,
                                                                 *dependencies.f1ap_ue_id_translator,
                                                                 dependencies.slice_policy,
                                                                 dependencies.timers);

    rc_control_service_style->add_e2sm_rc_control_action_executor(std::move(rc_control_action_executor));
    // Actions 1 (DRX), 2 (SR periodicity), 4 (configured grant) and 5 (CQI table) change the RRC configuration of the
    // UE, through the gNB-DU initiated UE Context Modification. Action 3 (SPS) is not served: the scheduler has no
    // downlink semi-persistent scheduling.
    for (uint32_t action_id : {1U, 2U, 4U, 5U}) {
      rc_control_service_style->add_e2sm_rc_control_action_executor(
          std::make_unique<e2sm_rc_control_action_ue_rrc_du_executor>(
              *dependencies.du_configurator, *dependencies.f1ap_ue_id_translator, action_id));
    }
    e2sm_rc_packer->add_e2sm_control_service(rc_control_service_style.get());
    e2sm_rc_iface->add_e2sm_control_service(std::move(rc_control_service_style));
    // The slice-level PRB quota waits for its target slot: the RIC Control procedures do not hold up the agent, and
    // keep their order.
    e2sm_rc_iface->set_slot_controls(true);
    // REPORT style 3: the served cells of the DU, as its F1 Setup stated them.
    if (dependencies.rc_node_info != nullptr) {
      e2sm_rc_packer->add_report_style(e2sm_rc_node_info_report_style(), e2sm_rc_node_info_event_trigger_style());
      e2sm_rc_iface->set_node_info_source(dependencies.rc_node_info, dependencies.e2_exec);
    }

    agent_dependencies.e2sm_modules.emplace_back(e2sm_module{e2sm_rc_asn1_packer::ran_func_id,
                                                             e2sm_rc_asn1_packer::oid,
                                                             std::move(e2sm_rc_packer),
                                                             std::move(e2sm_rc_iface)});
  }

  // E2SM-CCC
  if (e2ap_cfg_.e2sm_ccc_enabled) {
    ocudu_assert(dependencies.slice_policy, "Invalid slice policy core");
    // Without a provider, the definition names the cells of the slice policy core.
    auto e2sm_ccc_packer = std::make_unique<e2sm_ccc_asn1_packer>(dependencies.ccc_cfg_provider);
    auto e2sm_ccc_iface =
        std::make_unique<e2sm_ccc_impl>(dependencies.logger, *e2sm_ccc_packer, dependencies.ccc_cfg_provider);
    std::unique_ptr<e2sm_control_service> ccc_control_service_style =
        std::make_unique<e2sm_ccc_control_service_style_2>();
    std::unique_ptr<e2sm_control_action_executor> ccc_control_action_executor =
        std::make_unique<e2sm_ccc_control_o_rrm_policy_ratio_executor>(
            *dependencies.du_configurator, dependencies.e2_exec, dependencies.slice_policy, dependencies.timers);
    ccc_control_service_style->add_e2sm_rc_control_action_executor(std::move(ccc_control_action_executor));
    // O-NRCellDU administrativeState: the DU manager locks, shuts down and unlocks the cells that the provider states.
    if (dependencies.ccc_cfg_provider != nullptr and e2ap_cfg_.e2sm_ccc_cell_structures) {
      ccc_control_service_style->add_e2sm_rc_control_action_executor(
          std::make_unique<e2sm_ccc_control_o_nr_cell_du_executor>(
              *dependencies.du_configurator, dependencies.e2_exec, dependencies.ccc_cfg_provider));
      for (const std::string& attribute : e2sm_ccc_control_o_nr_cell_du_executor::written_attributes()) {
        e2sm_ccc_packer->add_controllable_attribute(std::string(E2SM_CCC_NR_CELL_DU_NAME), attribute);
      }
    }
    e2sm_ccc_packer->add_e2sm_control_service(ccc_control_service_style.get());
    e2sm_ccc_iface->add_e2sm_control_service(std::move(ccc_control_service_style));
    // REPORT style 2: the changes of O-RRMPolicyRatio that the slice policy core reports, whichever interface made
    // them.
    e2sm_ccc_packer->set_report_cells(dependencies.slice_policy->cells(), dependencies.slice_policy->reports_changes());
    e2sm_ccc_iface->set_report_source(
        e2sm_ccc_report_source{dependencies.slice_policy, &dependencies.e2_exec, dependencies.timers});
    // The controls of the function run in order, beside the procedures of the agent: a control that locks a cell waits
    // for the drain of its UEs without holding up the other procedures.
    e2sm_ccc_iface->set_ordered_controls(true);

    agent_dependencies.e2sm_modules.emplace_back(e2sm_module{e2sm_ccc_asn1_packer::ran_func_id,
                                                             e2sm_ccc_asn1_packer::oid,
                                                             std::move(e2sm_ccc_packer),
                                                             std::move(e2sm_ccc_iface)});
  }

  // E2SM-LLC
  e2ap_config e2ap_cfg = e2ap_cfg_;
  if (e2ap_cfg.e2sm_llc_enabled) {
    const auto& service = dependencies.llc_service;
    if (service == nullptr or not(service->offers(llc::report_style::measurements) or
                                  service->offers(llc::report_style::information_copy))) {
      // A function that serves no style is not announced.
      dependencies.logger.warning(
          "E2SM-LLC is enabled but this node has no source for its reports. The service model is left out");
      e2ap_cfg.e2sm_llc_enabled = false;
    } else {
      // The Near-RT RIC has authority over the scheduler when the configuration gives it and the core executes
      // controls.
      const bool control_enabled =
          e2ap_cfg.e2sm_llc_control_enabled and service->offers(llc::control_style::logical_channel_handling);
      auto e2sm_llc_packer = std::make_unique<e2sm_llc_asn1_packer>(service, control_enabled);
      auto e2sm_llc_iface  = std::make_unique<e2sm_llc_impl>(
          dependencies.logger, *e2sm_llc_packer, service, dependencies.e2_exec, control_enabled);
      agent_dependencies.e2sm_modules.emplace_back(e2sm_module{e2sm_llc_asn1_packer::ran_func_id,
                                                               e2sm_llc_asn1_packer::oid,
                                                               std::move(e2sm_llc_packer),
                                                               std::move(e2sm_llc_iface)});
    }
  }

  // RAN function cores served through the adapter of the cores.
  for (auto& function : dependencies.function_cores) {
    if (function.core == nullptr or function.core->definition().oid.empty()) {
      continue;
    }
    e2ap_cfg.core_ran_functions.emplace_back(function.ran_function_id, function.core->definition().oid);
    agent_dependencies.e2sm_modules.push_back(create_e2sm_core_module(
        function.ran_function_id, std::move(function.core), dependencies.e2_exec, dependencies.logger));
  }

  // E2SM-DAPP
  add_e2sm_dapp_module(agent_dependencies, e2ap_cfg, std::move(dependencies.dapp_e3_bridge));

  return std::make_unique<e2_entity>(e2ap_cfg, std::move(agent_dependencies));
}

std::unique_ptr<e2sm_ccc_du_cfg_provider>
ocudu::create_e2sm_ccc_du_cfg_provider(const e2ap_config&                                   e2ap_cfg,
                                       task_executor&                                       e2_exec,
                                       std::shared_ptr<ran_functions::slice_policy_service> slice_policy)
{
  // Without the cell-level structures the provider holds O-RRMPolicyRatio of the slice policy core alone, which needs
  // a core that reports its changes.
  if (not e2ap_cfg.e2sm_ccc_cell_structures and (slice_policy == nullptr or not slice_policy->reports_changes())) {
    return nullptr;
  }
  return std::make_unique<e2sm_ccc_du_cfg_provider_impl>(e2ap_cfg, e2_exec, std::move(slice_policy));
}
