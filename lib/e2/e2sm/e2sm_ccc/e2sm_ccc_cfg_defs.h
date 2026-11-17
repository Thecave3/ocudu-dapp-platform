// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include <array>
#include <cstdint>
#include <string_view>

namespace ocudu {

/// RIC Style Type of Event Trigger Style 2, Periodic, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 7.3.1.
constexpr int64_t E2SM_CCC_PERIODIC_EVENT_TRIGGER_STYLE = 2;
/// RIC Style Type of REPORT Service Style 2, Cell-Level Configuration, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00,
/// Section 7.4.1.
constexpr int64_t E2SM_CCC_CELL_LEVEL_REPORT_STYLE = 2;

/// Name of the O-NRCellDU RAN Configuration Structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.2.2.
constexpr std::string_view E2SM_CCC_NR_CELL_DU_NAME = "O-NRCellDU";
/// Name of the O-BWP RAN Configuration Structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.2.2.
constexpr std::string_view E2SM_CCC_BWP_NAME = "O-BWP";
/// Name of the O-RRMPolicyRatio RAN Configuration Structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.2.2.
constexpr std::string_view E2SM_CCC_RRM_POLICY_RATIO_NAME = "O-RRMPolicyRatio";

/// RAN Configuration Structure of E2SM-CCC.
struct e2sm_ccc_cfg_structure_t {
  /// Name of the structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.2.
  std::string_view name;
  /// Level of the structure.
  e2sm_ccc_cfg_level level;
  /// Names of the attributes of the structure that a DU fills, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.8.
  span<const std::string_view> attributes;
};

/// Returns the RAN Configuration Structures that a DU holds.
inline span<const e2sm_ccc_cfg_structure_t> get_e2sm_ccc_cfg_structures()
{
  // Attributes of O-NRCellDU, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.8.2.2, except arfcnSUL,
  // bSChannelBwSUL, ssbOffset, ssbDuration and partitionList, which the parameters of a DU cell do not carry.
  static constexpr std::array<std::string_view, 15> nr_cell_du_attributes = {"cellLocalId",
                                                                             "operationalState",
                                                                             "administrativeState",
                                                                             "cellState",
                                                                             "pLMNInfoList",
                                                                             "nRPCI",
                                                                             "nRTAC",
                                                                             "arfcnDL",
                                                                             "arfcnUL",
                                                                             "bSChannelBwDL",
                                                                             "ssbFrequency",
                                                                             "ssbPeriodicity",
                                                                             "ssbSubCarrierSpacing",
                                                                             "bSChannelBwUL",
                                                                             "bWPList"};
  // Attributes of O-BWP, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.8.2.3, except cyclicPrefix, to which the
  // JSON schema of Section 9.4.2 gives the values of a subcarrier spacing.
  static constexpr std::array<std::string_view, 5> bwp_attributes = {
      "bwpContext", "isInitialBwp", "subCarrierSpacing", "startRB", "numberOfRBs"};
  // Attributes of O-RRMPolicyRatio, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.8.1.4.
  static constexpr std::array<std::string_view, 5> rrm_policy_ratio_attributes = {
      "resourceType", "rRMPolicyMemberList", "rRMPolicyMaxRatio", "rRMPolicyMinRatio", "rRMPolicyDedicatedRatio"};

  static const std::array<e2sm_ccc_cfg_structure_t, 3> cfg_structures = {{
      {E2SM_CCC_NR_CELL_DU_NAME, e2sm_ccc_cfg_level::cell, nr_cell_du_attributes},
      {E2SM_CCC_BWP_NAME, e2sm_ccc_cfg_level::cell, bwp_attributes},
      {E2SM_CCC_RRM_POLICY_RATIO_NAME, e2sm_ccc_cfg_level::cell, rrm_policy_ratio_attributes},
  }};
  return cfg_structures;
}

} // namespace ocudu
