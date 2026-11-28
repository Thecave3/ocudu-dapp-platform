// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include "ocudu/support/executors/task_executor.h"
#include "ocudu/support/timers.h"

namespace ocudu {

/// \brief Control service of E2SM-DAPP (control style 1).
///
/// Relays a RIC control to its dApp as an E3-XAppControlAction and answers with what the dApp did with it. A control
/// that asks for no acknowledge is relayed and answered with what the E3 side says of the relay.
class e2sm_dapp_control_service final : public e2sm_control_service
{
public:
  e2sm_dapp_control_service(std::shared_ptr<e2sm_dapp_e3_bridge> bridge_,
                            const e2sm_dapp_config&              config_,
                            timer_factory                        timers_,
                            task_executor&                       e2_exec_);

  // See interface for documentation.
  uint32_t                                        get_style_type() override { return 1; }
  asn1::e2sm::ran_function_definition_ctrl_item_s get_control_style_definition() override { return {}; }
  bool add_e2sm_rc_control_action_executor(std::unique_ptr<e2sm_control_action_executor> act_executor) override
  {
    return false;
  }
  bool                                  control_request_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_control_request(const e2sm_ric_control_request& req) override;

  /// Builds the response to a control from the outcome of the E3 side.
  static e2sm_ric_control_response
  make_response(const e2sm_dapp_e3_control_outcome& outcome, std::optional<uint32_t> sequence_id, int64_t timestamp_ns);

private:
  ocudulog::basic_logger&              logger;
  std::shared_ptr<e2sm_dapp_e3_bridge> bridge;
  const e2sm_dapp_config               config;
  timer_factory                        timers;
  task_executor&                       e2_exec;
};

} // namespace ocudu
