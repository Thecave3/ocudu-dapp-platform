// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_dapp_factory.h"
#include "e2sm_dapp_asn1_packer.h"
#include "e2sm_dapp_control_service_impl.h"
#include "e2sm_dapp_impl.h"

using namespace ocudu;

void ocudu::add_e2sm_dapp_module(e2_agent_dependencies&               dependencies,
                                 e2ap_config&                         cfg,
                                 std::shared_ptr<e2sm_dapp_e3_bridge> bridge)
{
  if (not cfg.e2sm_dapp_enabled) {
    return;
  }
  if (bridge == nullptr) {
    dependencies.logger.warning("E2SM-DAPP is enabled but this node hosts no E3 agent. The service model is left out");
    cfg.e2sm_dapp_enabled = false;
    return;
  }

  auto packer = std::make_unique<e2sm_dapp_asn1_packer>(*bridge);
  auto iface  = std::make_unique<e2sm_dapp_impl>(
      dependencies.logger, *packer, bridge, dependencies.task_exec, make_e2sm_dapp_node_id(cfg));
  iface->add_e2sm_control_service(
      std::make_unique<e2sm_dapp_control_service>(bridge, cfg.e2sm_dapp, dependencies.timers, dependencies.task_exec));
  dependencies.e2sm_modules.emplace_back(
      e2sm_module{e2sm_dapp_asn1_packer::ran_func_id, e2sm_dapp_asn1_packer::oid, std::move(packer), std::move(iface)});
}
