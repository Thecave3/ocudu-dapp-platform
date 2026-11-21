// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2_cu_cp_factory.h"
#include "e2_entity.h"
#include "e2_impl.h"
#include "e2_multi_ric_agent.h"
#include "e2sm/e2sm_dapp/e2sm_dapp_factory.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_cu_meas_provider_impl.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "e2sm/e2sm_rc/e2sm_rc_asn1_packer.h"
#include "e2sm/e2sm_rc/e2sm_rc_control_action_cu_executor.h"
#include "e2sm/e2sm_rc/e2sm_rc_control_service_impl.h"
#include "e2sm/e2sm_rc/e2sm_rc_impl.h"
#include "ocudu/adt/format.h"
#include "ocudu/e2/e2_agent_dependencies.h"
#include "ocudu/e2/e2_ric_offer.h"
#include "ocudu/e2/e2sm/e2sm_core_adapter.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"

using namespace ocudu;

/// Creates the agent of one Near-RT RIC of the CU-CP. The KPM core is that of every RIC of the node.
static std::unique_ptr<e2_entity>
make_cu_cp_ric_agent(const e2ap_config&                                 node_cfg,
                     e2_connection_client&                              e2_client_,
                     std::shared_ptr<ran_functions::ran_function_core>  kpm_core,
                     cu_configurator&                                   cu_configurator_,
                     timer_factory                                      timers_,
                     task_executor&                                     e2_exec_,
                     std::unique_ptr<e2_node_component_config_provider> node_component_config_provider_,
                     std::shared_ptr<e2sm_dapp_e3_bridge>               dapp_e3_bridge_,
                     std::shared_ptr<ran_functions::ran_function_core>  rc_report_core_,
                     ocudulog::basic_logger&                            logger)
{
  // The service models that the node offers to this RIC, as it offers them.
  const e2ap_config       e2ap_cfg_ = apply_e2_ric_offer(node_cfg);
  e2_agent_dependencies   dependencies{.logger                         = logger,
                                       .e2_client                      = e2_client_,
                                       .timers                         = timers_,
                                       .task_exec                      = e2_exec_,
                                       .node_component_config_provider = std::move(node_component_config_provider_),
                                       .e2sm_modules                   = {}};

  // E2SM-KPM
  if (e2ap_cfg_.e2sm_kpm_enabled) {
    dependencies.e2sm_modules.push_back(create_e2sm_kpm_core_module(e2ap_cfg_, std::move(kpm_core), e2_exec_, logger));
  }

  // E2SM-RC
  if (e2ap_cfg_.e2sm_rc_enabled) {
    auto e2sm_rc_packer             = std::make_unique<e2sm_rc_asn1_packer>();
    auto e2sm_rc_iface              = std::make_unique<e2sm_rc_impl>(logger, *e2sm_rc_packer);
    int  control_service_style_id   = 3;
    auto rc_control_service_style   = std::make_unique<e2sm_rc_control_service>(control_service_style_id);
    auto rc_control_action_executor = std::make_unique<e2sm_rc_control_action_3_1_cu_executor>(cu_configurator_);
    rc_control_service_style->add_e2sm_rc_control_action_executor(std::move(rc_control_action_executor));
    // CONTROL style 255, Multiple Actions Control: actions of styles 3 and 4 in one request.
    auto rc_multiple_actions_style = std::make_unique<e2sm_rc_control_service_style_255>();
    rc_multiple_actions_style->add_indicated_style(*rc_control_service_style);
    e2sm_rc_packer->add_e2sm_control_service(rc_control_service_style.get());
    e2sm_rc_iface->add_e2sm_control_service(std::move(rc_control_service_style));
    // CONTROL style 4 (Radio Access Control): action 4, RRC Connection Release, to RRC_IDLE.
    auto rc_access_control_style = std::make_unique<e2sm_rc_control_service>(4);
    rc_access_control_style->add_e2sm_rc_control_action_executor(
        std::make_unique<e2sm_rc_control_action_4_4_cu_executor>(cu_configurator_));
    rc_multiple_actions_style->add_indicated_style(*rc_access_control_style);
    e2sm_rc_packer->add_e2sm_control_service(rc_access_control_style.get());
    e2sm_rc_iface->add_e2sm_control_service(std::move(rc_access_control_style));
    e2sm_rc_packer->add_e2sm_control_service(rc_multiple_actions_style.get());
    e2sm_rc_iface->add_e2sm_control_service(std::move(rc_multiple_actions_style));
    // The REPORT services of E2SM-RC are those of the report core, which the E3 agent of the node may also serve.
    if (rc_report_core_ != nullptr) {
      e2sm_rc_packer->set_report_core(rc_report_core_);
      e2sm_rc_iface->set_report_core(std::move(rc_report_core_), e2_exec_);
    }
    dependencies.e2sm_modules.emplace_back(e2sm_module{e2sm_rc_asn1_packer::ran_func_id,
                                                       e2sm_rc_asn1_packer::oid,
                                                       std::move(e2sm_rc_packer),
                                                       std::move(e2sm_rc_iface)});
  }

  // E2SM-DAPP
  e2ap_config e2ap_cfg = e2ap_cfg_;
  add_e2sm_dapp_module(dependencies, e2ap_cfg, std::move(dapp_e3_bridge_));

  auto e2_ext = std::make_unique<e2_entity>(e2ap_cfg, std::move(dependencies));
  return e2_ext;
}

std::unique_ptr<e2_agent>
ocudu::create_e2_cu_cp_agent(const e2ap_config&                                 e2ap_cfg_,
                             e2_connection_client&                              e2_client_,
                             e2_cu_metrics_interface*                           e2_metrics_,
                             cu_configurator&                                   cu_configurator_,
                             timer_factory                                      timers_,
                             task_executor&                                     e2_exec_,
                             std::unique_ptr<e2_node_component_config_provider> node_component_config_provider_,
                             std::shared_ptr<e2sm_dapp_e3_bridge>               dapp_e3_bridge_,
                             std::shared_ptr<ran_functions::ran_function_core>  rc_report_core_)
{
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("E2-CU-CP");
  // E2SM-KPM: one core for every RIC, connected once to the metrics of the CU-CP.
  std::shared_ptr<ran_functions::ran_function_core> kpm_core;
  if (e2ap_cfg_.e2sm_kpm_enabled) {
    auto core = create_cu_cp_kpm_function_core(kpm_function_core_config{timers_, nullptr});
    e2_metrics_->connect_e2_cu_meas_provider(make_kpm_metrics_forwarder(core));
    kpm_core = std::move(core);
  }
  const unsigned nof_rics = e2_client_.nof_rics();
  if (nof_rics <= 1) {
    return make_cu_cp_ric_agent(e2ap_cfg_,
                                e2_client_,
                                std::move(kpm_core),
                                cu_configurator_,
                                timers_,
                                e2_exec_,
                                std::move(node_component_config_provider_),
                                std::move(dapp_e3_bridge_),
                                std::move(rc_report_core_),
                                logger);
  }
  // One agent per RIC, on the same cores and the same node component configurations.
  auto fanout = std::make_unique<e2_node_component_config_fanout>(std::move(node_component_config_provider_));
  std::vector<std::unique_ptr<e2_agent>> agents;
  for (unsigned i = 0; i != nof_rics; ++i) {
    agents.push_back(make_cu_cp_ric_agent(make_ric_config(e2ap_cfg_, i, nof_rics),
                                          e2_client_.ric_client(i),
                                          kpm_core,
                                          cu_configurator_,
                                          timers_,
                                          e2_exec_,
                                          fanout->make_view(),
                                          dapp_e3_bridge_,
                                          rc_report_core_,
                                          ric_logger(logger, i)));
  }
  return std::make_unique<e2_multi_ric_agent>(std::move(fanout), std::move(agents));
}
