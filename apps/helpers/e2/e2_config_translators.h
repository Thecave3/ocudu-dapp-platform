// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "apps/helpers/e2/e2_appconfig.h"
#include "apps/helpers/network/dtls_config_translators.h"
#include "apps/helpers/network/sctp_config_translators.h"
#include "ocudu/e2/e2_bulk.h"
#include "ocudu/e2/e2_ric_offer.h"
#include "ocudu/e2/e2ap_config.h"
#include "ocudu/e2/gateways/e2_network_client_factory.h"
#include "ocudu/support/error_handling.h"

namespace ocudu {

/// Retuns the E2 SCTP gateway configuration from the given parameters.
inline e2_sctp_gateway_config generate_e2_client_gateway_config(const e2_config& e2_cfg,
                                                                io_broker&       broker,
                                                                task_executor&   io_rx_executor,
                                                                dlt_pcap&        f1ap_pcap,
                                                                uint16_t         ppid)
{
  sctp_network_connector_config e2ap_sctp{};
  e2ap_sctp.if_name           = "E2";
  e2ap_sctp.dest_name         = "Near-RT-RIC";
  e2ap_sctp.connect_addresses = e2_cfg.ip_addrs;
  e2ap_sctp.connect_port      = e2_cfg.port;
  e2ap_sctp.ppid              = ppid;
  e2ap_sctp.bind_addresses    = e2_cfg.bind_addrs;
  fill_sctp_network_gateway_config_socket_params(e2ap_sctp, e2_cfg.sctp);
  if (not e2_cfg.dtls.cert_filename.empty()) {
    // DTLS over SCTP (RFC 6083), mutually authenticated. A PDU is then at most 9100 bytes.
    dtls_context_config dtls_cfg{};
    fill_dtls_network_gateway_config_params(dtls_cfg, e2_cfg.dtls);
    dtls_cfg.mode       = dtls_mode::client;
    dtls_cfg.session_id = "e2";
    dtls_cfg.peer_name  = e2_cfg.ric_name;
    e2ap_sctp.dtls_cfg  = dtls_cfg;
  }

  const std::string         logger_id = (ppid == E2_DU_PPID)   ? "E2-DU"
                                        : (ppid == E2_UP_PPID) ? "E2-CU-UP"
                                        : (ppid == E2_CP_PPID) ? "E2-CU-CP"
                                                               : "E2";
  e2_tx_backpressure_config backpressure;
  backpressure.non_blocking_send                  = e2_cfg.tx_non_blocking;
  backpressure.max_pending_indications_per_action = e2_cfg.tx_max_pending_indications;
  backpressure.stale_report_periods               = e2_cfg.tx_stale_report_periods;
  backpressure.stale_report_min_age               = std::chrono::milliseconds{e2_cfg.tx_stale_report_min_age_ms};
  backpressure.stale_report_max_age               = std::chrono::milliseconds{e2_cfg.tx_stale_report_max_age_ms};

  return {e2ap_sctp, broker, io_rx_executor, f1ap_pcap, ocudulog::fetch_basic_logger(logger_id), backpressure};
}

/// Returns the configuration of the bulk plane of an E2 configuration.
inline e2_bulk_plane_config generate_e2_bulk_plane_config(const e2_config& e2_cfg)
{
  e2_bulk_plane_config out;
  out.path           = e2_cfg.bulk.data_channel_path;
  out.mode           = static_cast<uint32_t>(std::stoul(e2_cfg.bulk.data_channel_mode, nullptr, 8));
  out.rows           = static_cast<uint16_t>(e2_cfg.bulk.rows);
  out.row_bytes      = uint64_t{e2_cfg.bulk.row_kib} * 1024;
  out.row_retention  = std::chrono::microseconds{e2_cfg.bulk.row_retention_us};
  out.budget_bytes   = uint64_t{e2_cfg.bulk.budget_mib} * 1024 * 1024;
  out.token_lifetime = std::chrono::seconds{e2_cfg.bulk.token_lifetime_s};
  if (e2_cfg.bulk.allowed_uid.has_value()) {
    out.allowed_uid = *e2_cfg.bulk.allowed_uid;
  }
  return out;
}

/// Returns the E2 configuration of each Near-RT RIC that the node connects to, in the order of the RIC indexes.
inline std::vector<e2_config> e2_configs_per_ric(const e2_config& e2_cfg)
{
  if (e2_cfg.rics.empty()) {
    return {e2_cfg};
  }
  std::vector<e2_config> out;
  for (const e2_ric_appconfig& ric : e2_cfg.rics) {
    e2_config item = e2_cfg;
    item.rics.clear();
    item.ip_addrs = ric.ip_addrs;
    item.port     = ric.port;
    item.ric_name = ric.ric_name;
    if (not ric.bind_addrs.empty()) {
      item.bind_addrs = ric.bind_addrs;
    }
    out.push_back(std::move(item));
  }
  return out;
}

/// Returns the E2 SCTP gateway configuration of every Near-RT RIC of the node.
inline std::vector<e2_sctp_gateway_config> generate_e2_client_gateway_configs(const e2_config& e2_cfg,
                                                                              io_broker&       broker,
                                                                              task_executor&   io_rx_executor,
                                                                              dlt_pcap&        pcap,
                                                                              uint16_t         ppid)
{
  std::vector<e2_sctp_gateway_config> out;
  for (const e2_config& ric : e2_configs_per_ric(e2_cfg)) {
    out.push_back(generate_e2_client_gateway_config(ric, broker, io_rx_executor, pcap, ppid));
  }
  return out;
}

/// Returns the identity of the Near-RT RIC of an E2 configuration, as its transport proves it.
inline ran_functions::peer_identity e2_ric_identity(const e2_config& e2_cfg)
{
  ran_functions::peer_identity identity;
  identity.interface = ran_functions::control_interface::e2;
  identity.address   = e2_cfg.ip_addrs.empty() ? std::string() : e2_cfg.ip_addrs.front();
  if (not e2_cfg.dtls.cert_filename.empty()) {
    // The handshake proves the certificate of the RIC, and that it carries ric_name when one is set.
    identity.kind        = ran_functions::identity_kind::certificate;
    identity.common_name = e2_cfg.ric_name;
    if (not e2_cfg.ric_name.empty()) {
      identity.alt_names = {"dns:" + e2_cfg.ric_name};
    }
  } else {
    identity.kind = ran_functions::identity_kind::address;
  }
  return identity;
}

/// \brief Fills what the node offers to each Near-RT RIC into the configuration of an E2 agent.
///
/// Every RIC has its RAN functions, its E2SM-CCC cell-level structures and its E2SM-KPM bins, its own or those of the
/// E2 configuration. The node holds the cell-level structures of E2SM-CCC when a RIC that is offered the function
/// takes them.
inline void fill_e2_ric_offers(e2ap_config& out_cfg, const e2_config& e2_cfg)
{
  auto make_offer = [&e2_cfg](const std::vector<std::string>& functions,
                              std::optional<bool>             ccc_cell_structures,
                              std::optional<bool>             kpm_bin_ranges) {
    e2ap_ric_offer                  offer;
    const std::vector<std::string>& list = functions.empty() ? e2_cfg.functions : functions;
    if (not list.empty()) {
      offer.functions = list;
    }
    offer.e2sm_ccc_cell_structures      = ccc_cell_structures.value_or(e2_cfg.e2sm_ccc_cell_structures);
    offer.e2sm_kpm_advertise_bin_ranges = kpm_bin_ranges.value_or(e2_cfg.e2sm_kpm_advertise_bin_ranges);
    return offer;
  };
  out_cfg.e2sm_kpm_advertise_bin_ranges = e2_cfg.e2sm_kpm_advertise_bin_ranges;
  out_cfg.ric_offers.clear();
  if (e2_cfg.rics.empty()) {
    out_cfg.ric_offer = make_offer({}, std::nullopt, std::nullopt);
  } else {
    for (const e2_ric_appconfig& ric : e2_cfg.rics) {
      out_cfg.ric_offers.push_back(
          make_offer(ric.functions, ric.e2sm_ccc_cell_structures, ric.e2sm_kpm_advertise_bin_ranges));
    }
    out_cfg.ric_offer = out_cfg.ric_offers.front();
    if (out_cfg.ric_offers.size() == 1) {
      // One RIC: its agent takes the offer of the RIC of the agent.
      out_cfg.ric_offers.clear();
    }
  }

  const std::vector<e2ap_ric_offer>& offers =
      out_cfg.ric_offers.empty() ? std::vector<e2ap_ric_offer>{out_cfg.ric_offer} : out_cfg.ric_offers;
  bool ccc_offered         = false;
  bool ccc_cell_structures = false;
  for (const e2ap_ric_offer& offer : offers) {
    if (e2_ric_offer_includes_model(offer, "ccc")) {
      ccc_offered = true;
      ccc_cell_structures |= offer.e2sm_ccc_cell_structures.value_or(e2_cfg.e2sm_ccc_cell_structures);
    }
  }
  if (ccc_offered) {
    out_cfg.e2sm_ccc_cell_structures = ccc_cell_structures;
  }
}

/// Fills the authority of the Near-RT RICs and their identities into the configuration of an E2 agent.
inline void fill_e2_ric_authority(e2ap_config& out_cfg, const e2_config& e2_cfg)
{
  const std::vector<e2_config> rics = e2_configs_per_ric(e2_cfg);
  out_cfg.ric_identity              = e2_ric_identity(rics.front());
  out_cfg.ric_identities.clear();
  if (rics.size() > 1) {
    // Each RIC is resolved against the roles on its own.
    for (const e2_config& ric : rics) {
      out_cfg.ric_identities.push_back(e2_ric_identity(ric));
    }
  }
  const auto& authority = e2_cfg.authority;
  if (authority.roles.empty() and authority.bindings.empty() and authority.default_role.empty()) {
    return;
  }
  auto policy = ran_functions::authority_policy::create(authority);
  report_error_if_not(policy.has_value(), "e2.security: {}", policy.has_value() ? std::string() : policy.error());
  out_cfg.authority = std::move(*policy);
}

} // namespace ocudu
