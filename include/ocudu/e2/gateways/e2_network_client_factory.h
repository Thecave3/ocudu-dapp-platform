// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/gateways/e2_connection_client.h"
#include "ocudu/gateways/sctp_network_gateway.h"
#include <chrono>
#include <vector>

namespace ocudu {

class dlt_pcap;
class io_broker;
class task_executor;

/// \brief How the E2 node sends to a Near-RT RIC that does not take what it sends.
///
/// RIC Indications of reports may be dropped, and are counted per subscription when they are. Every other E2AP PDU
/// (answers to the RIC, node-initiated procedures) is never dropped and is sent before the indications that wait.
struct e2_tx_backpressure_config {
  /// \brief Whether the E2 node sends without blocking.
  ///
  /// When set, a PDU that the SCTP association cannot take waits in the E2 node and a thread of the association sends
  /// it once the association can take data. When not set, the E2 executor blocks in the send, as F1, NG and E1 do.
  bool non_blocking_send = true;
  /// [Implementation-defined] Largest number of RIC Indications of one action that wait to be sent. A new one beyond
  /// it drops the oldest.
  unsigned max_pending_indications_per_action = 8;
  /// \brief Number of report periods after which a report is stale and dropped instead of sent. Zero never drops.
  ///
  /// The period is that of the subscription for periodic reports, and the measured interval between the reports of
  /// the action for event-driven ones. The age is bounded below and above by the two values that follow, which also
  /// apply while the period is not known.
  unsigned                  stale_report_periods = 4;
  std::chrono::milliseconds stale_report_min_age{20};
  std::chrono::milliseconds stale_report_max_age{1000};
};

struct e2_sctp_gateway_config {
  /// SCTP configuration.
  sctp_network_connector_config sctp;
  /// IO broker responsible for handling SCTP Rx data and notifications.
  io_broker& broker;
  /// Execution context used to process received SCTP packets.
  task_executor& io_rx_executor;
  /// PCAP writer for the E2AP messages.
  dlt_pcap& pcap;
  /// Logger.
  ocudulog::basic_logger& logger;
  /// Sending to a Near-RT RIC that does not take what it sends.
  e2_tx_backpressure_config backpressure = {};
};

/// \brief Create an E2AP gateway connector that the DU can use to connect to the Near-RT RIC.
std::unique_ptr<e2_connection_client> create_e2_gateway_client(const e2_sctp_gateway_config& params);

/// \brief Creates the E2AP gateway connector of an E2 node that connects to several Near-RT RICs.
///
/// Each configuration is the connection to one RIC, in the order of the RIC indexes. With one configuration the
/// connector is that of \c create_e2_gateway_client().
std::unique_ptr<e2_connection_client> create_e2_gateway_client(const std::vector<e2_sctp_gateway_config>& params);

} // namespace ocudu
