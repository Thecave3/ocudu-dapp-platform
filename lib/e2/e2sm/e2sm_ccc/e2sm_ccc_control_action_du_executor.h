// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/du/du_high/du_manager/du_configurator.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/executors/task_executor.h"
#include "ocudu/support/timers.h"

namespace ocudu {

namespace odu {
class du_configurator;
} // namespace odu

class e2sm_ccc_control_action_du_executor_base : public e2sm_control_action_executor
{
public:
  e2sm_ccc_control_action_du_executor_base() = delete;
  e2sm_ccc_control_action_du_executor_base(odu::du_configurator& du_configurator_,
                                           task_executor&        continuation_exec_,
                                           uint32_t              action_id_);
  ~e2sm_ccc_control_action_du_executor_base() override = default;

  asn1::e2sm::ran_function_definition_ctrl_action_item_s get_control_action_definition() override;

  /// e2sm_control_request_executor functions.
  uint32_t                              get_action_id() override;
  std::string                           get_action_name() override;
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override = 0;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override   = 0;

protected:
  ocudulog::basic_logger&  logger;
  uint32_t                 action_id;
  std::string              ran_cfg_structure_name;
  std::vector<std::string> attributes;
  odu::du_configurator&    du_param_configurator;
  task_executor&           continuation_exec;
};

/// \brief Executor of the \c O-RRMPolicyRatio configuration structure of E2SM-CCC.
///
/// The ratios of each cell of the request go to the slice policy core that E2SM-RC and the E3 agent also use, one
/// cell after the other. E2SM-CCC states no slot: the scheduler applies the ratios at the next slot that it decides.
class e2sm_ccc_control_o_rrm_policy_ratio_executor : public e2sm_ccc_control_action_du_executor_base
{
public:
  e2sm_ccc_control_o_rrm_policy_ratio_executor(odu::du_configurator&                                du_configurator_,
                                               task_executor&                                       continuation_exec_,
                                               std::shared_ptr<ran_functions::slice_policy_service> slice_policy_,
                                               timer_factory                                        timers_);
  ~e2sm_ccc_control_o_rrm_policy_ratio_executor() override = default;

  /// e2sm_control_request_executor functions.
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override;

private:
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  timer_factory                                        timers;
};

/// \brief Executor of the \c O-NRCellDU configuration structure of E2SM-CCC: its attribute administrativeState.
///
/// LOCKED stops the cell, SHUTTING DOWN bars it and admits no new UE until its last UE is gone, UNLOCKED starts it. The
/// DU manager applies the state in order with its other procedures of the cells, and the MAC stops or starts the cell
/// at a slot boundary. Another attribute is written only with its current value, which the configuration provider
/// states: the DU writes no other attribute of O-NRCellDU while the cell runs.
class e2sm_ccc_control_o_nr_cell_du_executor : public e2sm_ccc_control_action_du_executor_base
{
public:
  e2sm_ccc_control_o_nr_cell_du_executor(odu::du_configurator&  du_configurator_,
                                         task_executor&         continuation_exec_,
                                         e2sm_ccc_cfg_provider* cfg_provider_);

  /// e2sm_control_request_executor functions.
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override;

  /// Names of the attributes that the executor writes.
  static const std::vector<std::string>& written_attributes();

private:
  e2sm_ccc_cfg_provider* cfg_provider;
};

} // namespace ocudu
