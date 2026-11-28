// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/du/du_high/du_manager/du_cell_admin_state.h"
#include "ocudu/ran/arfcn.h"
#include "ocudu/ran/bwp/bwp_configuration.h"
#include "ocudu/ran/carrier_configuration.h"
#include "ocudu/ran/gnb_du_id.h"
#include "ocudu/ran/nr_cgi.h"
#include "ocudu/ran/pci.h"
#include "ocudu/ran/rrm.h"
#include "ocudu/ran/ssb/ssb_properties.h"
#include "ocudu/ran/subcarrier_spacing.h"
#include "ocudu/ran/tac.h"
#include <optional>
#include <string>
#include <vector>

namespace ocudu {
namespace odu {

/// Parameters that a DU cell holds during its operation.
struct du_cell_param_report {
  /// Operating state of a DU cell.
  enum class state_t { inactive, active, deactivating };

  /// NR Cell Global ID of the cell.
  nr_cell_global_id_t nr_cgi;
  /// Operating state of the cell.
  state_t state = state_t::inactive;
  /// Administrative state that a request from outside the DU gave the cell, if any. Without one, the administrative
  /// state follows the operating state.
  std::optional<du_cell_admin_state> admin_state;
  /// Physical Cell ID.
  pci_t pci = 0;
  /// Tracking Area Code.
  tac_t tac = 0;
  /// DL carrier configuration.
  carrier_configuration dl_carrier;
  /// UL carrier configuration.
  carrier_configuration ul_carrier;
  /// NR-ARFCN of the SSB reference frequency (SS_ref), as per TS 38.104, Section 5.4.3.1.
  arfcn_t ssb_arfcn = 0;
  /// SSB periodicity.
  ssb_periodicity ssb_period = ssb_periodicity::ms20;
  /// SSB subcarrier spacing.
  subcarrier_spacing ssb_scs = subcarrier_spacing::kHz15;
  /// Initial DL BWP.
  bwp_configuration init_dl_bwp;
  /// Initial UL BWP.
  bwp_configuration init_ul_bwp;
  /// Number of PRBs that the DU uses to convert RRM policy ratios into PRB limits.
  unsigned nof_rrm_policy_prbs = 0;
  /// RRM policy members of the cell and their PRB limits.
  std::vector<du_cell_slice_reconfig_request::rrm_policy_config> rrm_policies;
};

/// Parameters that a DU holds during its operation.
struct du_param_report {
  /// gNB-DU ID of the DU.
  gnb_du_id_t gnb_du_id = gnb_du_id_t::min;
  /// gNB-DU name of the DU.
  std::string gnb_du_name;
  /// Configured cells of the DU.
  std::vector<du_cell_param_report> cells;
};

/// Notifier of the parameters that a DU holds.
class du_param_report_notifier
{
public:
  virtual ~du_param_report_notifier() = default;

  /// Notifies the parameters of the DU after each update of its cells.
  virtual void on_new_param_report(const du_param_report& report) = 0;
};

} // namespace odu
} // namespace ocudu
