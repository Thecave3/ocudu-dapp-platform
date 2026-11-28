// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/result.h"
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace ocudu::dapp::e3 {

/// Control identifier of the slice-level PRB quota: E2SM-RC CONTROL style 2, action 6.
constexpr uint16_t e3rc_control_slice_prb_quota = 1;
/// RIC Style Type and RIC Control Action ID of the slice-level PRB quota, as per O-RAN.WG3.E2SM-RC, Section 7.6.3.
constexpr uint16_t e3rc_style_radio_resource_allocation = 2;
constexpr uint16_t e3rc_action_slice_level_prb_quota    = 6;

/// RRM Policy Member: RAN parameters 6 to 10 of the action.
struct e3rc_policy_member {
  /// PLMN Identity, as per TS 38.473, Section 9.3.1.14.
  std::array<uint8_t, 3> plmn_identity{};
  uint8_t                sst{};
  /// Slice differentiator, 24 bits.
  std::optional<uint32_t> sd;
};

/// RRM Policy Ratio Group: RAN parameters 2 to 13 of the action. The ratios are percentages of the RBs of the cell.
struct e3rc_policy_ratio_group {
  std::vector<e3rc_policy_member> members;
  /// Dedicated plus prioritized.
  uint8_t min_prb_policy_ratio{};
  /// Dedicated plus prioritized plus shared.
  uint8_t max_prb_policy_ratio{100};
  uint8_t dedicated_prb_policy_ratio{};
};

/// Content of E3RC-ControlMessage.
struct e3rc_control_message {
  uint16_t ric_style_type{e3rc_style_radio_resource_allocation};
  uint16_t ric_control_action_id{e3rc_action_slice_level_prb_quota};
  /// DU cell index. Absent: the only cell of the DU.
  std::optional<uint16_t>              cell;
  std::vector<e3rc_policy_ratio_group> rrm_policy_ratio_list;
};

/// Content of E3RC-ControlOutcome.
struct e3rc_control_outcome {
  /// True when the cell has no slice for some members of the control and the others were applied.
  bool applied_partially{};
  /// Number of slots that the scheduler of the cell had run or skipped before the slot of the application.
  uint64_t slot_count{};
};

struct e3rc_control_action {
  uint16_t    control_identifier{};
  uint16_t    ric_style_type{};
  uint16_t    ric_control_action_id{};
  std::string name;
  bool        slot_targeted{};
};

struct e3rc_cell {
  /// DU cell index.
  uint16_t cell{};
  /// RBs of the downlink bandwidth, to which the ratios apply.
  uint16_t nof_prbs{};
  /// Smallest distance in slots between the slot in which a control arrives and its target.
  uint16_t minimum_lead_slots{1};
};

/// Content of E3RC-RanFunctionData.
struct e3rc_function_data {
  std::vector<e3rc_control_action> actions;
  std::vector<e3rc_cell>           cells;
  /// E2SM-RC RAN function definition of the REPORT services. Empty: the function serves none.
  std::vector<uint8_t> report_definition;
};

/// APER codec of the service model E3SM-RC.
class e3rc_codec
{
public:
  static codec_result<std::vector<uint8_t>> encode(const e3rc_control_message& message) noexcept;
  static codec_result<std::vector<uint8_t>> encode(const e3rc_control_outcome& outcome) noexcept;
  static codec_result<std::vector<uint8_t>> encode(const e3rc_function_data& data) noexcept;

  static codec_result<e3rc_control_message> decode_control(span<const uint8_t> bytes) noexcept;
  static codec_result<e3rc_control_outcome> decode_outcome(span<const uint8_t> bytes) noexcept;
  static codec_result<e3rc_function_data>   decode_function(span<const uint8_t> bytes) noexcept;
};

} // namespace ocudu::dapp::e3
