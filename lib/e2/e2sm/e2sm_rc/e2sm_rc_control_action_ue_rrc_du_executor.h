// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_rc_control_action_du_executor.h"

namespace ocudu {

/// \brief RAN parameters of the CONTROL style 2 actions that change the RRC configuration of a UE (actions 1, 2, 4, 5).
///
/// [Implementation-defined] The identifiers and names are those that the DU advertises with each action in its RAN
/// function definition. They follow the fields of the RRC information elements of TS 38.331 that the actions change.
/// The tables of O-RAN.WG3.E2SM-RC, Section 8.4.3, are not in the tree, so the identifiers could not be checked
/// against them.
namespace e2sm_rc_ue_rrc_param {

/// Action 1, DRX parameter configuration (TS 38.331, DRX-Config). Integers.
enum drx : uint32_t {
  /// drx-onDurationTimer, in milliseconds.
  on_duration_timer = 1,
  /// drx-InactivityTimer, in milliseconds.
  inactivity_timer = 2,
  /// drx-RetransmissionTimerDL, in slots.
  retx_timer_dl = 3,
  /// drx-RetransmissionTimerUL, in slots.
  retx_timer_ul = 4,
  /// Long cycle of drx-LongCycleStartOffset, in milliseconds.
  long_cycle = 5,
  /// Start offset of drx-LongCycleStartOffset, in milliseconds.
  long_start_offset = 6,
  /// BOOLEAN. TRUE releases the DRX of the UE; the other parameters are then absent.
  release = 7
};

/// Action 2, SR periodicity configuration (TS 38.331, SchedulingRequestResourceConfig).
enum sr : uint32_t {
  /// Periodicity of the SR resource of the UE, in slots: 1, 2, 4, 5, 8, 10, 16, 20, 40, 80, 160, 320 or 640.
  periodicity = 1
};

/// Action 4, Configured grant control (TS 38.331, ConfiguredGrantConfig).
enum cg : uint32_t {
  /// BOOLEAN. TRUE configures a configured grant for the UE, FALSE releases it.
  activation = 1
};

/// Action 5, CQI table configuration (TS 38.331, CSI-ReportConfig cqi-Table).
enum cqi : uint32_t {
  /// 1, 2 or 3 for table1, table2 and table3 of TS 38.214, Table 5.2.2.1-2 to 5.2.2.1-4.
  table = 1
};

} // namespace e2sm_rc_ue_rrc_param

/// \brief Executor of the E2SM-RC CONTROL style 2 actions that change the RRC configuration of a UE.
///
/// Action 1 (DRX parameter configuration), 2 (SR periodicity configuration), 4 (Configured grant control) and 5 (CQI
/// table configuration). The UE of the control header has to be a UE of the DU. The DU changes the configuration of
/// the UE through the gNB-DU initiated UE Context Modification of TS 38.473, Section 8.3.5, and acknowledges the
/// control once the UE completed the RRC Reconfiguration that the gNB-CU sent and the scheduler took the change.
class e2sm_rc_control_action_ue_rrc_du_executor : public e2sm_rc_control_action_du_executor_base
{
public:
  e2sm_rc_control_action_ue_rrc_du_executor(odu::du_configurator&       du_configurator_,
                                            odu::f1ap_ue_id_translator& f1ap_ue_id_translator_,
                                            uint32_t                    action_id_);

  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override;

  /// \brief Converts the RAN parameters of a control message into a change of the RRC configuration of a UE.
  /// \return The change, or the reason why the message does not respect the definition of the action.
  expected<odu::du_ue_rrc_config_change_request, std::string>
  parse_control_message(const asn1::e2sm::e2sm_rc_ctrl_msg_format1_s& msg) const;

  /// Converts the outcome of the DU into a RIC Control response.
  static e2sm_ric_control_response make_response(const odu::du_ue_rrc_config_change_response& outcome);
};

} // namespace ocudu
