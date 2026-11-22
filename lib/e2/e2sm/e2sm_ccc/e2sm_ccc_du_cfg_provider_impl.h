// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/du/du_high/du_manager/du_param_report_notifier.h"
#include "ocudu/e2/e2ap_config.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/executors/task_executor.h"
#include <memory>
#include <mutex>
#include <optional>

namespace ocudu {

/// \brief Provider of the RAN Configuration Structures of a DU.
///
/// The provider builds the cell-level structures from the parameters that the DU notifies. It handles each
/// notification in the E2 execution context, where its other methods are called.
///
/// With the slice policy core, O-RRMPolicyRatio states the limits that the scheduler has in force, as the core reports
/// them to every interface that reads or writes the slices: E2SM-CCC REPORT upon change, E2SM-CCC and E2SM-RC CONTROL,
/// the E3 function E3SM-RC and the operator command. The ratios are those of the request that set the limits, so a RIC
/// that writes them back sets the same limits.
///
/// The provider tells its listeners, in the E2 execution context, which instance of O-GNBDUFunction, O-NRCellDU or O-BWP
/// a notification of the DU changed, whatever made the change: the gNB-CU, the operator or a control of the RIC.
///
/// Without the cell-level structures (\c e2ap_config::e2sm_ccc_cell_structures false), the provider holds
/// O-RRMPolicyRatio alone, for the cells of the slice policy core, and ignores the parameters that the DU notifies: it
/// builds no O-NRCellDU and no O-BWP.
class e2sm_ccc_du_cfg_provider_impl : public e2sm_ccc_du_cfg_provider
{
public:
  e2sm_ccc_du_cfg_provider_impl(const e2ap_config&                                   e2ap_cfg,
                                task_executor&                                       e2_exec_,
                                std::shared_ptr<ran_functions::slice_policy_service> slice_policy_ = nullptr);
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
  bool get_node_cfg_structures(const std::string&                                         cfg_structure_name,
                               std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values) override;

  // See interface for documentation.
  uint64_t add_change_listener(e2sm_ccc_cfg_change_listener listener) override;
  void     remove_change_listener(uint64_t id) override;
  uint64_t add_definition_change_listener(std::function<void()> listener) override;
  void     remove_definition_change_listener(uint64_t id) override;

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

  /// Rebuilds the structures from the parameters of the DU, and tells the listeners what changed.
  void handle_param_report(const odu::du_param_report& report);

  /// Appends the changes between the structures held and those of a new notification.
  void find_changes(const std::vector<cell_cfg_structures>&                     next_cells,
                    const std::optional<asn1::e2sm_ccc::o_gnb_du_function_s>& next_node,
                    std::vector<e2sm_ccc_cfg_change>&                          changes) const;

  /// \brief Link between the provider and the notifications that wait for the E2 execution context.
  ///
  /// A notification that runs after the provider is destroyed finds no provider, so the destructor does not wait for
  /// the queue of the E2 executor, which may never run again at shutdown.
  struct link_state {
    std::mutex                     mutex;
    e2sm_ccc_du_cfg_provider_impl* provider = nullptr;
  };

  /// Limits in force of an RRM policy member, as the slice policy core states them.
  struct policy_member_state {
    rrm_policy_member                                 member;
    rrm_policy_ratio_rb_limits                        limits;
    std::optional<ran_functions::slice_policy_ratios> ratios;
  };
  /// Limits in force of the members of a cell that the slice policy core controls.
  struct policy_cell_state {
    asn1::e2sm_ccc::cell_global_id_c cell_global_id;
    uint16_t                         nof_prbs = 0;
    std::vector<policy_member_state> members;
  };

  /// Takes a change of the limits in force, from the thread that polls the slice policy core.
  void handle_slice_policy_change(const ran_functions::slice_policy_change& change);

  /// \brief Gets the O-RRMPolicyRatio of a cell from the slice policy core.
  /// \return False if the core does not control the cell.
  bool get_core_rrm_policy_ratios(const asn1::e2sm_ccc::cell_global_id_c&                    cell,
                                  std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values);

  /// Number of bits of the gNB ID in the NR Cell Identity.
  const unsigned          gnb_id_bit_length;
  /// gNB ID of the node.
  const uint64_t          gnb_id;
  /// Whether the provider holds O-NRCellDU and O-BWP besides O-RRMPolicyRatio.
  const bool              cell_structures;
  task_executor&          e2_exec;
  ocudulog::basic_logger& logger;
  /// Cell-level structures of the cells of the DU, as of the last notification.
  std::vector<cell_cfg_structures> cells;
  /// O-GNBDUFunction of the node, as of the last notification.
  std::optional<asn1::e2sm_ccc::o_gnb_du_function_s> gnb_du_function;
  /// Link to the provider of the notifications that wait for the E2 execution context.
  std::shared_ptr<link_state> link;
  /// Receivers of the changes, by identifier.
  std::vector<std::pair<uint64_t, e2sm_ccc_cfg_change_listener>> change_listeners;
  uint64_t                                                       next_listener_id = 1;
  /// Receivers of the changes of the cells that the RAN Function Definition names, by identifier: one per agent of a
  /// Near-RT RIC. They are guarded by the mutex of the link.
  std::vector<std::pair<uint64_t, std::function<void()>>> definition_listeners;
  uint64_t                                                next_definition_listener_id = 1;
  /// Slice policy core of the DU, if any, and the receiver of its changes.
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  uint64_t                                             listener_id = 0;
  /// Limits in force as of the last change of the core. The listener writes them from the thread that polls the core.
  std::mutex                     policy_mutex;
  std::vector<policy_cell_state> policy_cells;
};

} // namespace ocudu
