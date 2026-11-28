// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "apps/services/metrics/metrics_channel.h"
#include "apps/units/application_unit_commands.h"
#include "ocudu/du/du_high/o_du_high.h"
#include "ocudu/du/du_high/o_du_high_config.h"

namespace ocudu {

namespace app_services {
class remote_server_metrics_gateway;
} // namespace app_services

namespace llc {
class llc_service;
} // namespace llc

namespace ran_functions {
class slice_policy_service;
} // namespace ran_functions

namespace odu {
class du_high_executor_mapper;
class f1c_connection_client;
class f1u_du_gateway;
} // namespace odu

template <typename ConnectorType, typename NotifierType, typename InterfaceType>
class e2_metric_connector_manager;
class e2_du_metrics_connector;
class e2_du_metrics_notifier;
class e2_du_metrics_interface;
class du_kpm_function_core;
class e2_bulk_plane;
class e2_connection_client;
class e2sm_dapp_e3_bridge;
class mac_pcap;
class rlc_pcap;
class scheduler_dapp_hook_provider;
class slot_control_plane;
struct du_high_unit_config;
struct o_du_high_unit_config;
using e2_du_metrics_connector_manager =
    e2_metric_connector_manager<e2_du_metrics_connector, e2_du_metrics_notifier, e2_du_metrics_interface>;

/// Prints basic DU info in the stdout and in the GNB logs.
void announce_du_high_cells(const du_high_unit_config& du_high_unit_cfg);

/// O-RAN DU high unit.
struct o_du_high_unit {
  std::unique_ptr<odu::o_du_high>          o_du_hi;
  application_unit_commands                commands;
  app_services::metrics_channel_collection metrics;
};

/// O-RAN DU high unit dependencies.
struct o_du_high_unit_dependencies {
  odu::du_high_executor_mapper&                        execution_mapper;
  odu::f1c_connection_client&                          f1c_client_handler;
  gtpu_teid_pool&                                      f1u_teid_allocator;
  odu::f1u_du_gateway&                                 f1u_gw;
  mac_clock_controller&                                timer_ctrl;
  mac_pcap&                                            mac_p;
  rlc_pcap&                                            rlc_p;
  e2_connection_client&                                e2_client_handler;
  e2_du_metrics_connector_manager&                     e2_metric_connectors;
  ocudulog::basic_logger&                              du_logger;
  app_services::remote_server_metrics_gateway*         remote_metrics_gateway = nullptr;
  std::vector<odu::o_du_high_sector_dependencies>      sectors;
  ocudu_ntn::ntn_doppler_compensation_handler*         ntn_doppler_handler = nullptr;
  std::shared_ptr<scheduler_dapp_hook_provider>        dapp_hooks;
  std::shared_ptr<slot_control_plane>                  slot_control;
  std::shared_ptr<e2sm_dapp_e3_bridge>                 e2sm_dapp_bridge;
  std::shared_ptr<llc::llc_service>                    llc_service;
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  std::shared_ptr<du_kpm_function_core>                kpm_core;
  std::shared_ptr<e2_bulk_plane>                       bulk_plane;
};

/// Creates the O-RAN DU high unit with the given configuration.
o_du_high_unit make_o_du_high_unit(const o_du_high_unit_config&       o_du_high_unit_cfg,
                                   const o_du_high_unit_dependencies& dependencies);

} // namespace ocudu
