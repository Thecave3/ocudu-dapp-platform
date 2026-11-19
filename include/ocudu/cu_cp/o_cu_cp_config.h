// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/cu_cp/cu_cp_configuration.h"
#include "ocudu/e2/e2ap_config.h"

namespace ocudu {

class e2_cu_metrics_interface;

namespace ocucp {

/// O-RAN CU-CP configuration.
struct o_cu_cp_config {
  /// CU-CP configuration.
  cu_cp_configuration cu_cp_config;
  /// E2AP configuration.
  e2ap_config e2ap_cfg;
};

/// O-RAN CU-CP dependencies.
struct o_cu_cp_dependencies {
  /// E2 connection client.
  e2_connection_client* e2_client = nullptr;
  /// E2 CU metrics interface.
  e2_cu_metrics_interface* e2_cu_metric_iface = nullptr;
  /// E3 side of the E2SM-DAPP service model. Null if the node of the CU-CP hosts no E3 agent.
  std::shared_ptr<e2sm_dapp_e3_bridge> e2sm_dapp_bridge = nullptr;
  /// Core of the REPORT services of E2SM-RC, shared with the E3 agent of the node. Null: E2SM-RC serves no REPORT.
  std::shared_ptr<ran_functions::ran_function_core> rc_report_core = nullptr;
  // E2 CU configurator.
  cu_configurator* cu_cfg = nullptr;
  /// \brief Timers of the E2 agent, or nullptr for the timers of the CU-CP.
  ///
  /// An application whose CU-CP runs on timers that are not ticked (the test mode of a gNB) gives the E2 agent timers
  /// that are: the report periods and the procedure timers of the agent need them.
  timer_manager* e2_timers = nullptr;
  /// CU-CP dependencies.
  cu_cp_dependencies cu_cp_deps;
};

} // namespace ocucp
} // namespace ocudu
