// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "apps/helpers/network/dtls_appconfig.h"
#include "apps/helpers/network/sctp_appconfig.h"
#include "ocudu/ran_functions/authority.h"
#include <cstdint>
#include <string>
#include <vector>

namespace ocudu {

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
  /// DTLS over SCTP with mutual authentication to the Near-RT RIC (E2M-04), on when a certificate is given. The node
  /// is the DTLS client.
  dtls_appconfig dtls;
  /// Name that the certificate of the Near-RT RIC must carry. With DTLS it is the identity of the RIC to which roles
  /// are bound; empty accepts any certificate of the CA.
  std::string ric_name;
  /// Roles of the Near-RT RIC (E2M-04). Without roles the RIC holds every RAN function that the node serves.
  ran_functions::authority_config authority;
  /// Whether the E2 node sends an E2 REMOVAL REQUEST before it closes the E2 TNL association on shutdown.
  bool e2_removal_on_stop = false;
  /// Whether to enable KPM service module.
  bool e2sm_kpm_enabled = false;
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
