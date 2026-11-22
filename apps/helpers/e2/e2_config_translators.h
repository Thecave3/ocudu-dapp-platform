// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "apps/helpers/e2/e2_appconfig.h"
#include "apps/helpers/network/dtls_config_translators.h"
#include "apps/helpers/network/sctp_config_translators.h"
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

  const std::string logger_id = (ppid == E2_DU_PPID)   ? "E2-DU"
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

/// Fills the authority of the Near-RT RIC and its identity into the configuration of an E2 agent.
inline void fill_e2_ric_authority(e2ap_config& out_cfg, const e2_config& e2_cfg)
{
  out_cfg.ric_identity.interface = ran_functions::control_interface::e2;
  out_cfg.ric_identity.address   = e2_cfg.ip_addrs.empty() ? std::string() : e2_cfg.ip_addrs.front();
  if (not e2_cfg.dtls.cert_filename.empty()) {
    // The handshake proves the certificate of the RIC, and that it carries ric_name when one is set.
    out_cfg.ric_identity.kind        = ran_functions::identity_kind::certificate;
    out_cfg.ric_identity.common_name = e2_cfg.ric_name;
    if (not e2_cfg.ric_name.empty()) {
      out_cfg.ric_identity.alt_names = {"dns:" + e2_cfg.ric_name};
    }
  } else {
    out_cfg.ric_identity.kind = ran_functions::identity_kind::address;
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
