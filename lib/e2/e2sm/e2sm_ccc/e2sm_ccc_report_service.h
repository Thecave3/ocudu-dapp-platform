// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief E2SM-CCC REPORT style 2 (cell-level configuration change) of the \c O-RRMPolicyRatio structure.
///
/// The changes come from the slice policy core, which E2SM-RC, E2SM-CCC CONTROL, the E3 function E3SM-RC and the
/// operator command of the DU share: whichever interface changed the limits of a cell, the change is reported once the
/// scheduler applied it.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/executors/task_executor.h"
#include "ocudu/support/timers.h"
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

/// Name of the configuration structure whose changes are reported.
constexpr const char* e2sm_ccc_o_rrm_policy_ratio = "O-RRMPolicyRatio";
/// REPORT style and event trigger style of a cell-level configuration change, and their formats.
constexpr int64_t e2sm_ccc_report_style_cell_level        = 2;
constexpr int64_t e2sm_ccc_event_trigger_style_cell_level = 2;

/// Attributes of \c O-RRMPolicyRatio that change at run time, and that a report can carry.
enum class e2sm_ccc_ratio_attribute : uint8_t { max_ratio = 1, min_ratio = 2, dedicated_ratio = 4 };
constexpr uint8_t e2sm_ccc_all_ratio_attributes = 7;

/// Returns the name of an attribute in E2SM-CCC.
const char* to_string(e2sm_ccc_ratio_attribute attribute);

/// Source of the reports of a DU.
struct e2sm_ccc_report_source {
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  task_executor*                                       e2_exec = nullptr;
  timer_factory                                        timers;
  /// Interval at which the service collects the outcomes of the scheduler while it reports, so that the expiry of a
  /// validity is reported when no request waits.
  std::chrono::milliseconds poll_period{10};
};

/// Cells and attributes that one entry of an event trigger or of an action definition names.
struct e2sm_ccc_cell_selection {
  /// Cell, or every cell of the DU.
  std::optional<nr_cell_global_id_t> cell;
  /// Attributes, as a mask of \c e2sm_ccc_ratio_attribute.
  uint8_t attributes = e2sm_ccc_all_ratio_attributes;
  /// Action definition only: true to report every selected attribute of a changed member, false for the changed ones.
  bool report_all = false;
};

/// What a subscription asks for, once read.
struct e2sm_ccc_report_request {
  std::vector<e2sm_ccc_cell_selection> triggers;
  std::vector<e2sm_ccc_cell_selection> actions;
};

/// \brief Reads an event trigger definition of a cell-level configuration change.
///
/// \return The selections, or nothing with the reason in \c detail when the trigger is not one that the DU serves.
std::optional<std::vector<e2sm_ccc_cell_selection>>
e2sm_ccc_read_event_trigger(const byte_buffer&                                   octets,
                            const std::vector<ran_functions::slice_policy_cell>& cells,
                            std::string&                                         detail);

/// \brief Reads an action definition of REPORT style 2.
///
/// \return The selections, or nothing with the reason in \c detail when the action is not one that the DU serves.
std::optional<std::vector<e2sm_ccc_cell_selection>>
e2sm_ccc_read_action_definition(const byte_buffer&                                   octets,
                                const std::vector<ran_functions::slice_policy_cell>& cells,
                                std::string&                                         detail);

/// \brief Builds the indication of a change for a subscription, or nothing when the subscription does not ask for it.
///
/// The message is RIC Indication Header format 1 (reason "upon change", the UTC of the slot of the application) and
/// RIC Indication Message format 2: per member whose limits changed, one \c O-RRMPolicyRatio with the member and its
/// ratios, the old values when the core knew them. The ratios are those of the request that set the limits, or for
/// configured limits the smallest that give their RBs.
std::optional<std::pair<byte_buffer, byte_buffer>>
e2sm_ccc_make_change_indication(const e2sm_ccc_report_request&            request,
                                const ran_functions::slice_policy_change& change);

/// Returns the smallest percentage of the RBs of a cell that the DU converts into RBs nearest to the given ones.
unsigned e2sm_ccc_ratio_of(unsigned rbs, uint16_t nof_prbs);

/// Creates the report service of one action of a subscription.
std::unique_ptr<e2sm_report_service> create_e2sm_ccc_report_service(const e2sm_ccc_report_source& source,
                                                                    e2sm_ccc_report_request       request,
                                                                    ocudulog::basic_logger&       logger);

} // namespace ocudu
