// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/flat_map.h"
#include "ocudu/adt/slotted_array.h"
#include "ocudu/adt/slotted_vector.h"
#include "ocudu/adt/static_vector.h"
#include "ocudu/f1u/du/f1u_config.h"
#include "ocudu/mac/mac_cell_group_config.h"
#include "ocudu/mac/mac_lc_config.h"
#include "ocudu/ran/drx_config.h"
#include "ocudu/ran/logical_channel/lcid.h"
#include "ocudu/ran/meas_gap_config.h"
#include "ocudu/ran/pdsch/pdsch_mcs.h"
#include "ocudu/ran/physical_cell_group.h"
#include "ocudu/ran/qos/qos_parameters.h"
#include "ocudu/ran/rb_id.h"
#include "ocudu/ran/s_nssai.h"
#include "ocudu/ran/sr_configuration.h"
#include "ocudu/rlc/rlc_config.h"
#include "ocudu/scheduler/scheduler_configurator.h"

namespace ocudu {
namespace odu {

/// This struct stores the accumulated CellGroupConfig.
struct cell_group_config {
  mac_cell_group_config                       mcg_cfg;
  physical_cell_group_config                  pcg_cfg;
  flat_map<serv_cell_index_t, ue_cell_config> cells;
};

/// Parameters of an SRB of the DU UE context.
struct du_ue_srb_config {
  srb_id_t      srb_id;
  rlc_config    rlc_cfg;
  mac_lc_config mac_cfg;
};

/// Parameters of a DRB of the DU UE context.
struct du_ue_drb_config {
  drb_id_t                      drb_id;
  lcid_t                        lcid;
  pdcp_sn_size                  pdcp_sn_len = pdcp_sn_size::invalid;
  s_nssai_t                     s_nssai;
  qos_flow_level_qos_parameters qos;
  f1u_config                    f1u;
  rlc_config                    rlc_cfg;
  mac_lc_config                 mac_cfg;

  bool operator==(const du_ue_drb_config& other) const
  {
    return drb_id == other.drb_id and pdcp_sn_len == other.pdcp_sn_len and s_nssai == other.s_nssai and
           qos == other.qos and f1u == other.f1u;
  }
};

/// Contention-free random access (CFRA) configuration for a UE.
struct cfra_config {
  unsigned preamble_id;
};

/// \brief RRC configuration of a UE that a RIC chose through the DU (E2SM-RC CONTROL style 2, actions 1, 2, 4 and 5).
///
/// The DU keeps it over the UE configuration updates that the gNB-CU requests: the resource managers apply it after
/// their own choices. A field that is absent leaves the choice to the DU.
struct du_ue_ric_rrc_config {
  /// DRX of the UE. Present once a RIC chose it; an empty inner value is a released DRX. The DRX offset that the DU
  /// allocates from its pool is returned to the pool once a RIC chose the DRX.
  std::optional<std::optional<drx_config>> drx;
  /// SR period of the UE, a multiple of the SR period of the cell.
  std::optional<sr_periodicity> sr_period;
  /// Whether the UE has a configured grant: true to configure one from the pool of the cell, false to release it.
  std::optional<bool> configured_grant;
  /// PDSCH MCS table of the UE, which sets the CQI table of its CSI reports (TS 38.214, Table 5.2.2.1-[1-4]).
  std::optional<pdsch_mcs_table> mcs_table;

  bool empty() const
  {
    return not drx.has_value() and not sr_period.has_value() and not configured_grant.has_value() and
           not mcs_table.has_value();
  }
};

/// Maximum number of PRS frequency layers of a LocationMeasurementInfo, as per TS 38.331 NR-PRS-MeasurementInfoList.
constexpr unsigned MAX_NOF_PRS_FREQ_LAYERS = 4;

/// Snapshot of the DU resources taken by a UE at a given instant.
struct du_ue_resource_config {
  slotted_id_table<srb_id_t, du_ue_srb_config, MAX_NOF_SRBS> srbs;
  /// Upper layer configuration of UE DRBs
  slotted_id_vector<drb_id_t, du_ue_drb_config> drbs;
  /// CellGroupConfiguration of the RAN resources allocated to a UE.
  cell_group_config cell_group;
  /// measGapConfig chosen for the UE, enclosing \c ssb_meas_gap and \c prs_meas_gaps.
  std::optional<meas_gap_config> meas_gap;
  /// Measurement gap required by the measConfig of the UE.
  std::optional<meas_gap_config> ssb_meas_gap;
  /// Measurement gaps required by the PRS of each frequency layer of the UE location measurements.
  static_vector<meas_gap_config, MAX_NOF_PRS_FREQ_LAYERS> prs_meas_gaps;
  /// Resources allocated for contention-free random access (CFRA).
  std::optional<cfra_config> cfra;
  /// Whether the UE accepts a Differential Koffset MAC CE, as per TS 38.321, Section 5.18.24.
  bool ue_specific_koffset_supported = false;
  /// RRC configuration of the UE that a RIC chose, which the DU keeps over later updates.
  du_ue_ric_rrc_config ric_rrc_cfg;
};

} // namespace odu
} // namespace ocudu
