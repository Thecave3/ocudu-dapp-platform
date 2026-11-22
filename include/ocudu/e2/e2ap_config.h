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

class e2_bulk_plane;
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

/// \brief What the E2 node offers to one Near-RT RIC.
///
/// A RAN function that the node does not offer to a RIC is not in its E2 Setup Request nor in its RIC Service Updates,
/// and its subscriptions and controls are refused with cause ricRequest \c ran-function-id-invalid.
struct e2ap_ric_offer {
  /// \brief RAN functions offered to the RIC, each by short name or by RAN function ID.
  ///
  /// A short name is that of the E2SM (\c ORAN-E2SM-KPM, case-insensitive) or its key: \c kpm, \c rc, \c ccc, \c llc
  /// or \c dapp. Absent: every RAN function that the node serves.
  std::optional<std::vector<std::string>> functions;
  /// Whether E2SM-CCC lists O-NRCellDU and O-BWP to the RIC. Absent: \c e2ap_config::e2sm_ccc_cell_structures.
  std::optional<bool> e2sm_ccc_cell_structures;
  /// Whether E2SM-KPM states the bins of the distributions to the RIC. Absent:
  /// \c e2ap_config::e2sm_kpm_advertise_bin_ranges.
  std::optional<bool> e2sm_kpm_advertise_bin_ranges;
};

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
  /// \brief Whether the E2SM-KPM RAN Function Definition states the bins of the distribution measurements
  /// (\c binRangeDef).
  ///
  /// Without them a RIC still subscribes to a distribution by the bin labels of its action definition. Some Near-RT
  /// RICs do not decode the definition with them (FlexRIC).
  bool                          e2sm_kpm_advertise_bin_ranges = true;
  bool                          e2sm_rc_enabled             = false;
  bool                          e2sm_ccc_enabled            = false;
  /// \brief Whether the E2SM-CCC RAN Function Definition of a DU lists O-NRCellDU and O-BWP for every cell besides
  /// O-RRMPolicyRatio, and the function reports them.
  ///
  /// The two structures add about 15.7 kB to the E2 SETUP REQUEST per cell. Without them the function offers
  /// O-RRMPolicyRatio alone, upon change and periodically, and CONTROL of it. It is that of the node, which holds the
  /// structures when any RIC is offered them; \c e2ap_ric_offer::e2sm_ccc_cell_structures narrows it for one RIC.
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
  /// Roles of the Near-RT RICs: which RAN functions and CONTROL styles a RIC may control and which RAN
  /// functions it may subscribe to. Absent: the RIC holds every RAN function that the node serves.
  std::optional<ran_functions::authority_policy> authority;
  /// Identity of the Near-RT RIC of the agent, as its transport proves it: the name that its DTLS certificate carries,
  /// otherwise its address.
  ran_functions::peer_identity ric_identity;
  /// \brief Identities of the Near-RT RICs of an agent that connects to several, by RIC index.
  ///
  /// The agent connects to as many RICs as its connection client has (\c e2_connection_client::nof_rics()). The RIC
  /// of index i has the identity of index i; without one, \c ric_identity. Every RIC is resolved against \c authority
  /// on its own, so each has its own role.
  std::vector<ran_functions::peer_identity> ric_identities;
  /// \brief Index of the Near-RT RIC that the agent serves, among the RICs of the node.
  ///
  /// The factory sets it for each RIC. It names the RIC in the controls that reach the RAN function cores, in the
  /// counters of the RAN functions and in the logs.
  unsigned ric_index = 0;
  /// What the node offers to the Near-RT RIC of the agent.
  e2ap_ric_offer ric_offer;
  /// \brief What the node offers to each Near-RT RIC of an agent that connects to several, by RIC index.
  ///
  /// The RIC of index i has the offer of index i; without one, \c ric_offer.
  std::vector<e2ap_ric_offer> ric_offers;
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
  /// Bulk plane of the node for co-located Near-RT RICs, shared by the agents of every RIC. Null: every report
  /// travels in band.
  std::shared_ptr<e2_bulk_plane> bulk_plane = {};
};

} // namespace ocudu
