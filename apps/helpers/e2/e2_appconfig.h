// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "apps/helpers/network/dtls_appconfig.h"
#include "apps/helpers/network/sctp_appconfig.h"
#include "ocudu/ran_functions/authority.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

/// Connection to one Near-RT RIC of an E2 node that connects to several.
struct e2_ric_appconfig {
  /// RIC addresses. Several addresses are the SCTP multi-homing of one RIC.
  std::vector<std::string> ip_addrs;
  /// RIC port.
  uint16_t port = 36421;
  /// Local addresses to bind. Empty: the bind addresses of the E2 configuration.
  std::vector<std::string> bind_addrs;
  /// Name that the DTLS certificate of the RIC must carry: the identity to which roles are bound.
  std::string ric_name;
  /// RAN functions offered to the RIC, by short name (kpm, rc, ccc, llc, dapp, or the E2SM short name) or RAN function
  /// ID. Empty: those of the E2 configuration.
  std::vector<std::string> functions;
  /// Whether E2SM-CCC lists O-NRCellDU and O-BWP to the RIC. Absent: that of the E2 configuration.
  std::optional<bool> e2sm_ccc_cell_structures;
  /// Whether E2SM-KPM states the bins of its distributions to the RIC. Absent: that of the E2 configuration.
  std::optional<bool> e2sm_kpm_advertise_bin_ranges;
};

/// Bulk data by reference to a co-located Near-RT RIC.
struct e2_bulk_appconfig {
  /// Whether the DU offers delivery by reference to the RICs on its host.
  bool enabled = false;
  /// Address of the data channel. Empty: an abstract name unique to the process. A leading '@' names the abstract
  /// namespace; anything else is a path in the file system, which a RIC in another container mounts at the same path.
  std::string data_channel_path;
  /// File mode of a data channel socket in the file system, in octal.
  std::string data_channel_mode = "0660";
  /// User that every process on the data channel must run as (SO_PEERCRED). Absent admits every user that can reach
  /// the socket; the role of each RIC may name its own user (data_channel_uid of its binding).
  std::optional<unsigned> allowed_uid;
  /// Rows of the region of one RAN function for one RIC.
  unsigned rows = 8;
  /// Largest indication message of a row, in KiB.
  unsigned row_kib = 4096;
  /// Shortest time in microseconds for which a written row keeps its octets.
  unsigned row_retention_us = 1000;
  /// Memory of all regions together, in MiB.
  unsigned budget_mib = 128;
  /// Time in seconds for which the token of an offer admits a connection.
  unsigned token_lifetime_s = 30;
};

/// E2 Agent configuration.
struct e2_config {
  /// Whether to enable E2 agent.
  bool enable_unit_e2 = false;
  /// RIC IP addresses.
  std::vector<std::string> ip_addrs = {"127.0.0.1"};
  /// RIC port.
  uint16_t port = 36421;
  /// Local IP addresses to bind for RIC connection.
  std::vector<std::string> bind_addrs = {"127.0.0.1"};
  /// Configuration for SCTP socket parameters.
  sctp_appconfig sctp;
  /// DTLS over SCTP with mutual authentication to the Near-RT RIC, on when a certificate is given. The node
  /// is the DTLS client.
  dtls_appconfig dtls;
  /// Name that the certificate of the Near-RT RIC must carry. With DTLS it is the identity of the RIC to which roles
  /// are bound; empty accepts any certificate of the CA.
  std::string ric_name;
  /// Roles of the Near-RT RIC. Without roles the RIC holds every RAN function that the node serves.
  ran_functions::authority_config authority;
  /// \brief Near-RT RICs that the node connects to, in the order of their RIC indexes.
  ///
  /// Empty: one RIC, at \c ip_addrs and \c port. Otherwise each RIC has its own TNL association, E2 Setup,
  /// subscriptions and role; \c ip_addrs, \c port and \c ric_name are not used.
  std::vector<e2_ric_appconfig> rics;
  /// \brief RAN functions offered to every Near-RT RIC that lists none of its own, by short name (kpm, rc, ccc, llc,
  /// dapp, or the E2SM short name) or RAN function ID.
  ///
  /// Empty: every RAN function that the node serves. A function must also be enabled to be offered.
  std::vector<std::string> functions;
  /// Bulk data by reference to the RICs on the host of the node. DU only.
  e2_bulk_appconfig bulk;
  /// Whether the E2 node sends an E2 REMOVAL REQUEST before it closes the E2 TNL association on shutdown.
  bool e2_removal_on_stop = false;
  /// Whether to enable KPM service module.
  bool e2sm_kpm_enabled = false;
  /// \brief Whether the E2SM-KPM RAN Function Definition states the bins of the distribution measurements
  /// (binRangeDef).
  ///
  /// Without them a RIC still subscribes to a distribution by its bin labels. FlexRIC does not decode the definition
  /// with them.
  bool e2sm_kpm_advertise_bin_ranges = true;
  /// Whether to enable RC service module.
  bool e2sm_rc_enabled = false;
  /// Whether E2SM-RC serves REPORT style 1, Message Copy, on the CU-CP: copies of the RRC, F1AP, NGAP, E1AP and XnAP
  /// messages. The copies carry UE identities and NAS messages.
  bool e2sm_rc_message_copy = false;
  /// Whether to enable CCC service module.
  bool e2sm_ccc_enabled = false;
  /// \brief Whether the E2SM-CCC RAN Function Definition of the DU lists O-NRCellDU and O-BWP for every cell besides
  /// O-RRMPolicyRatio.
  ///
  /// They add about 15.7 kB to the E2 Setup Request per cell. Without them E2SM-CCC offers O-RRMPolicyRatio alone,
  /// which keeps the request of a DU with a few cells within reach of Near-RT RICs that read 8 KiB per message.
  bool e2sm_ccc_cell_structures = true;
  /// Whether to enable the E2SM-DAPP service module, which relays between xApps and the dApps of the E3 agent.
  bool e2sm_dapp_enabled = false;
  /// Whether to enable the E2SM-LLC service module (Lower Layers Control) on the DU.
  bool e2sm_llc_enabled = false;
  /// Whether the E2SM-LLC service module accepts RIC Control Requests: the authority of the Near-RT RIC over the
  /// scheduler of the DU.
  bool e2sm_llc_control_enabled = false;
  /// Slots without a grant of the Near-RT RIC after which the scheduler takes the delegated logical channels of a UE
  /// back. Zero keeps them.
  unsigned e2sm_llc_delegation_timeout_slots = 200;
  /// Smallest distance in slots between the arrival of an E2SM-LLC control and the first slot that it names.
  unsigned e2sm_llc_minimum_lead_slots = 2;
  /// Whether the E2 node sends without blocking on a Near-RT RIC that does not read: what it cannot send waits in
  /// the node, with the bounds that follow for RIC Indications.
  bool tx_non_blocking = true;
  /// Largest number of RIC Indications of one action that wait to be sent; a new one beyond it drops the oldest.
  unsigned tx_max_pending_indications = 8;
  /// Report periods after which a RIC Indication is stale and dropped instead of sent. Zero never drops.
  unsigned tx_stale_report_periods = 4;
  /// Smallest age in milliseconds at which a RIC Indication is stale.
  unsigned tx_stale_report_min_age_ms = 20;
  /// Largest age in milliseconds at which a RIC Indication is stale.
  unsigned tx_stale_report_max_age_ms = 1000;
};

} // namespace ocudu
