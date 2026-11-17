// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/du/du_high/du_manager/du_param_report_notifier.h"
#include "ocudu/e2/e2ap_config.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/support/executors/task_executor.h"
#include "ocudu/support/synchronization/stop_event.h"

namespace ocudu {

/// \brief Provider of the RAN Configuration Structures of a DU.
///
/// The provider builds the cell-level structures from the parameters that the DU notifies. It handles each
/// notification in the E2 execution context, where its other methods are called.
class e2sm_ccc_du_cfg_provider_impl : public e2sm_ccc_cfg_provider, public odu::du_param_report_notifier
{
public:
  e2sm_ccc_du_cfg_provider_impl(const e2ap_config& e2ap_cfg, task_executor& e2_exec_);
  ~e2sm_ccc_du_cfg_provider_impl() override;

  // See interface for documentation.
  std::vector<std::string> get_supported_cfg_structure_names(e2sm_ccc_cfg_level level) override;
  std::vector<std::string> get_supported_attribute_names(const std::string& cfg_structure_name) override;

  // See interface for documentation.
  std::vector<asn1::e2sm_ccc::cell_global_id_c> get_cells() override;

  // See interface for documentation.
  bool get_cell_cfg_structures(const asn1::e2sm_ccc::cell_global_id_c&                    cell,
                               const std::string&                                         cfg_structure_name,
                               std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values) override;

  // See interface for documentation.
  void on_new_param_report(const odu::du_param_report& report) override;

private:
  /// Cell-level RAN Configuration Structures of a DU cell.
  struct cell_cfg_structures {
    /// Global ID of the cell.
    asn1::e2sm_ccc::cell_global_id_c cell_global_id;
    /// O-NRCellDU of the cell.
    asn1::e2sm_ccc::o_nr_cell_du_s nr_cell_du;
    /// O-BWP of the initial DL BWP and of the initial UL BWP of the cell.
    std::vector<asn1::e2sm_ccc::o_bwp_s> bwps;
    /// O-RRMPolicyRatio of each RRM policy member of the cell.
    std::vector<asn1::e2sm_ccc::o_rrm_policy_ratio_s> rrm_policy_ratios;
  };

  /// Rebuilds the cell-level structures from the parameters of the DU.
  void handle_param_report(const odu::du_param_report& report);

  /// Number of bits of the gNB ID in the NR Cell Identity.
  const unsigned          gnb_id_bit_length;
  task_executor&          e2_exec;
  ocudulog::basic_logger& logger;
  /// Cell-level structures of the cells of the DU, as of the last notification.
  std::vector<cell_cfg_structures> cells;
  /// Stop control of the notifications that wait for the E2 execution context.
  stop_event_source stop_ctrl;
};

} // namespace ocudu
