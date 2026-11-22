// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include "ocudu/ocudulog/logger.h"
#include "ocudu/ran/gnb_cu_up_id.h"
#include "ocudu/ran/gnb_du_id.h"
#include "ocudu/ran/gnb_id.h"
#include "ocudu/ran_functions/authority.h"
#include "ocudu/support/timers.h"
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ocudu {

class e2_connection_client;
class e2_du_metrics_interface;
class du_kpm_function_core;
class task_executor;
class e2_node_component_config_provider;
class e2sm_ccc_cfg_provider;
class e2sm_rc_node_info_source;

namespace llc {
class llc_service;
} // namespace llc

namespace ran_functions {
class ran_function_core;
class slice_policy_service;
} // namespace ran_functions

namespace odu {

class f1ap_ue_id_translator;
class du_configurator;

} // namespace odu

/// E2AP configuration.
struct e2ap_config {
  gnb_id_t gnb_id = {0, 22};
  /// Full PLMN as string (without possible filler digit) e.g. "00101"
  std::string                   plmn;
  std::optional<gnb_du_id_t>    gnb_du_id;
  std::optional<gnb_cu_up_id_t> gnb_cu_up_id;
  unsigned                      max_setup_retries           = 5;
  std::chrono::milliseconds     ric_reconnection_retry_time = std::chrono::milliseconds{1000};
  /// Whether the E2 node sends an E2 REMOVAL REQUEST before it closes the E2 TNL association on shutdown.
  bool                          e2_removal_on_stop          = false;
  bool                          e2sm_kpm_enabled            = false;
  bool                          e2sm_rc_enabled             = false;
  bool                          e2sm_ccc_enabled            = false;
  /// \brief Whether the E2SM-CCC RAN Function Definition of a DU lists O-NRCellDU and O-BWP for every cell besides
  /// O-RRMPolicyRatio, and the function reports them.
  ///
  /// The two structures add about 15.7 kB to the E2 SETUP REQUEST per cell. Without them the function offers
  /// O-RRMPolicyRatio alone, upon change and periodically, and CONTROL of it.
  bool e2sm_ccc_cell_structures = true;
  /// Enables E2SM-DAPP. It takes effect on an E2 agent that is given the E3 side of the service model.
  bool             e2sm_dapp_enabled = false;
  e2sm_dapp_config e2sm_dapp;
  /// Enables E2SM-LLC. It takes effect on the E2 agent of a DU that is given the Lower Layers Control core.
  bool e2sm_llc_enabled = false;
  /// Whether the E2SM-LLC RAN function accepts RIC Control Requests: the authority of the Near-RT RIC over the
  /// scheduler of the DU.
  bool e2sm_llc_control_enabled = false;
  /// RAN functions that the agent serves through the adapter of a RAN function core, as identifier and object
  /// identifier. The agent factory fills it from \c e2ap_dependencies::function_cores.
  std::vector<std::pair<uint16_t, std::string>> core_ran_functions;
  /// Roles of the Near-RT RICs (E2M-04): which RAN functions and CONTROL styles a RIC may control and which RAN
  /// functions it may subscribe to. Absent: the RIC holds every RAN function that the node serves.
  std::optional<ran_functions::authority_policy> authority;
  /// Identity of the Near-RT RIC of the agent, as its transport proves it: the name that its DTLS certificate carries,
  /// otherwise its address.
  ran_functions::peer_identity ric_identity;
};

/// RAN function core that an E2 agent serves through the E2 adapter of the cores.
struct e2sm_function_core {
  /// Identifier under which the E2 node announces the function.
  uint16_t                                          ran_function_id = 0;
  std::shared_ptr<ran_functions::ran_function_core> core;
};

/// E2AP dependencies.
struct e2ap_dependencies {
  e2_connection_client&                              e2_client;
  e2_du_metrics_interface*                           e2_metrics_var;
  odu::f1ap_ue_id_translator*                        f1ap_ue_id_translator;
  odu::du_configurator*                              du_configurator;
  e2sm_ccc_cfg_provider*                             ccc_cfg_provider = nullptr;
  timer_factory                                      timers;
  task_executor&                                     e2_exec;
  std::unique_ptr<e2_node_component_config_provider> node_component_config_provider;
  ocudulog::basic_logger&                            logger;
  /// E3 side of E2SM-DAPP. Null if the node hosts no E3 agent.
  std::shared_ptr<e2sm_dapp_e3_bridge> dapp_e3_bridge = {};
  /// Core of the Lower Layers Control RAN function, shared with the E3 agent of the node. Null if the node has none.
  std::shared_ptr<llc::llc_service> llc_service = {};
  /// Core of the slice-level PRB quota, shared with the E3 agent and the operator commands of the node. The DU agent
  /// needs it to serve E2SM-RC and E2SM-CCC.
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy = {};
  /// Core of the KPM Monitor RAN function of the DU, shared with the E3 agent of the node. When null, a DU agent
  /// that serves E2SM-KPM creates its own.
  std::shared_ptr<du_kpm_function_core> kpm_core = {};
  /// RAN function cores that the agent serves besides the service models that its configuration enables.
  std::vector<e2sm_function_core> function_cores = {};
  /// Served cells of the DU that E2SM-RC REPORT style 3 reports. Null if the node has none.
  std::shared_ptr<e2sm_rc_node_info_source> rc_node_info = {};
};

} // namespace ocudu
