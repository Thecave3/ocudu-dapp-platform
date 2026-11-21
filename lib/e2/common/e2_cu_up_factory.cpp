// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2_cu_up_factory.h"
#include "e2_entity.h"
#include "e2_impl.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_cu_meas_provider_impl.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "ocudu/adt/format.h"
#include "ocudu/e2/e2_agent_dependencies.h"
#include "ocudu/e2/e2sm/e2sm_core_adapter.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"

using namespace ocudu;

std::unique_ptr<e2_agent>
ocudu::create_e2_cu_up_agent(const e2ap_config&                                 e2ap_cfg_,
                             e2_connection_client&                              e2_client_,
                             e2_cu_metrics_interface*                           e2_metrics_,
                             timer_factory                                      timers_,
                             task_executor&                                     e2_exec_,
                             std::unique_ptr<e2_node_component_config_provider> node_component_config_provider_)
{
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("E2-CU-UP");
  e2_agent_dependencies   dependencies{.logger                         = logger,
                                       .e2_client                      = e2_client_,
                                       .timers                         = timers_,
                                       .task_exec                      = e2_exec_,
                                       .node_component_config_provider = std::move(node_component_config_provider_),
                                       .e2sm_modules                   = {}};

  // E2SM-KPM
  if (e2ap_cfg_.e2sm_kpm_enabled) {
    auto kpm_core = create_cu_up_kpm_function_core(kpm_function_core_config{timers_, nullptr});
    e2_metrics_->connect_e2_cu_meas_provider(make_kpm_metrics_forwarder(kpm_core));
    dependencies.e2sm_modules.push_back(
        create_e2sm_core_module(e2sm_kpm_asn1_packer::ran_func_id, std::move(kpm_core), e2_exec_, logger));
  }

  // E2SM-RC
  if (e2ap_cfg_.e2sm_rc_enabled) {
    // The CU-UP serves no E2SM-RC service, so it does not advertise the RAN function.
    logger.warning("E2SM-RC is enabled but the CU-UP serves no E2SM-RC service. The RAN function is not advertised");
  }

  return std::make_unique<e2_entity>(e2ap_cfg_, std::move(dependencies));
}
