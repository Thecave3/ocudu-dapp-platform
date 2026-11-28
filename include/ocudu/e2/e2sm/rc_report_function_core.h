// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Core of the REPORT services of E2SM-RC: served once, to the E2 agent and to the E3 agent.
///
/// The core serves REPORT style 1 (Message Copy), style 2 (Call Process Outcome), style 4 (UE Information) and style 5
/// (On Demand Report) of O-RAN.WG3.E2SM-RC from the seams of the CU-CP: msg.copy, ue.identity, rrc.procedure,
/// ngap.procedure and e1ap.bearer. It decodes the event trigger and the action definition of a subscription,
/// evaluates the conditions of the event trigger on its own thread and encodes the indication header and message. It
/// also answers QUERY style 2 (UE Information) from the UEs that it tracks.

#pragma once

#include "ocudu/ran_functions/ran_function_core.h"
#include <array>
#include <cstdint>
#include <memory>

namespace ocudu {

namespace seams {
class seam_drain_worker;
} // namespace seams

/// RAN parameter identifiers of the REPORT services, as per O-RAN.WG3.E2SM-RC, Section 8.2.
namespace e2sm_rc_report_param {

/// Style 1, Message Copy (Section 8.2.1): the encoded NI message, the encoded RRC message, the UE ID.
constexpr uint64_t ni_message  = 2;
constexpr uint64_t rrc_message = 3;
constexpr uint64_t ue_id       = 4;
/// Style 2, Call Process Outcome (Section 8.2.2): the current UE ID, the current RRC state, the cell global ID.
constexpr uint64_t current_ue_id     = 1;
constexpr uint64_t current_rrc_state = 3;
constexpr uint64_t cell_global_id    = 6;
/// Style 4, UE Information (Section 8.2.4): the RRC state that the UE changed to.
constexpr uint64_t rrc_state_changed_to = 202;
/// Style 5, On Demand Report (Section 8.2.5): the UE context information.
constexpr uint64_t ue_context_information = 1;
/// [Implementation-defined] Members of the STRUCTURE of one UE in the LIST of the UE context information. The RAN
/// function definition describes them.
constexpr uint64_t ue_context_ue_id          = 1;
constexpr uint64_t ue_context_c_rnti         = 2;
constexpr uint64_t ue_context_rrc_state      = 3;
constexpr uint64_t ue_context_cell_global_id = 4;

} // namespace e2sm_rc_report_param

/// \brief [Implementation-defined] Call process types of REPORT style 2, as the RAN function definition lists them.
///
/// Each procedure of the CU-CP that a seam reports is a call process type with two breakpoints: its successful and
/// its unsuccessful end.
enum class e2sm_rc_call_process : uint32_t {
  rrc_setup                 = 1,
  rrc_reconfiguration       = 2,
  rrc_reestablishment       = 3,
  rrc_release               = 4,
  ng_initial_context_setup  = 5,
  ng_ue_context_release     = 6,
  ng_pdu_session_setup      = 7,
  ng_pdu_session_modify     = 8,
  ng_pdu_session_release    = 9,
  e1_bearer_context_setup   = 10,
  e1_bearer_context_modify  = 11,
  e1_bearer_context_release = 12,
};
/// [Implementation-defined] Breakpoints of every call process type of REPORT style 2.
constexpr uint32_t e2sm_rc_breakpoint_success = 1;
constexpr uint32_t e2sm_rc_breakpoint_failure = 2;

/// Parameters of the core.
struct rc_report_function_core_config {
  /// Worker that drains the seams of the process. The core keeps seams ue.identity, rrc.procedure, ngap.procedure and
  /// e1ap.bearer armed while it exists, and msg.copy while a subscription to REPORT style 1 exists.
  std::shared_ptr<seams::seam_drain_worker> seams;
  /// Whether the core serves REPORT style 1, Message Copy. The copies carry UE identities and NAS messages.
  bool message_copy = false;
  /// GUAMI that the UE ID of a report states, as per TS 38.413: the PLMN identity and the AMF identifiers. The CU-CP
  /// does not hand the GUAMI of a UE to the seams.
  std::array<uint8_t, 3> guami_plmn    = {};
  uint8_t                amf_region_id = 0;
  uint16_t               amf_set_id    = 0;
  uint8_t                amf_pointer   = 0;
  /// [Implementation-defined] Seam records that wait for the thread of the core. A record beyond is dropped and
  /// counted.
  uint32_t queue_records = 1024;
};

/// \brief Creates the core of the REPORT services of E2SM-RC.
/// \return The core, or nullptr without a seam drain worker.
std::shared_ptr<ran_functions::ran_function_core> create_rc_report_function_core(rc_report_function_core_config config);

} // namespace ocudu
