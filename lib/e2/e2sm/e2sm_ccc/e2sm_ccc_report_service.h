// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief E2SM-CCC REPORT upon change: style 1 (node-level configuration) and style 2 (cell-level configuration).
///
/// The changes of \c O-RRMPolicyRatio come from the slice policy core, which E2SM-RC, E2SM-CCC CONTROL, the E3 function
/// E3SM-RC and the operator command of the DU share: whichever interface changed the limits of a cell, the change is
/// reported once the scheduler applied it. The changes of \c O-GNBDUFunction, \c O-NRCellDU and \c O-BWP come from the
/// configuration provider, which the DU manager notifies after every change of its cells, whichever path made it.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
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
/// REPORT style 2, cell-level configuration.
constexpr int64_t e2sm_ccc_report_style_cell_level = 2;
/// \brief Event trigger style 1, upon change. A cell-level change is stated in event trigger definition format 2.
///
/// Event trigger style 2 is the periodic trigger of format 3. A style names one format in the RAN function definition,
/// and style 1 names format 2 for the cell-level structures, as other implementations of the service model do.
constexpr int64_t e2sm_ccc_event_trigger_style_upon_change = 1;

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
  /// Configuration provider of the DU, which reports the changes of the other structures, if any.
  e2sm_ccc_cfg_provider* cfg_provider = nullptr;
};

/// Cells and attributes that one entry of an event trigger or of an action definition names.
struct e2sm_ccc_cell_selection {
  /// Cell, or every cell of the DU.
  std::optional<nr_cell_global_id_t> cell;
  /// Attributes, as a mask of \c e2sm_ccc_ratio_attribute.
  uint8_t attributes = e2sm_ccc_all_ratio_attributes;
  /// Action definition only: true to report every selected attribute of a changed member, false for the changed ones.
  bool report_all = false;
  /// Name of the structure, as the DU spells it.
  std::string structure = e2sm_ccc_o_rrm_policy_ratio;
  /// Whether the structure is a node-level one.
  bool node_level = false;
  /// Attributes of a structure other than \c O-RRMPolicyRatio, as the DU spells them. Empty for all of them.
  std::vector<std::string> attribute_names;

  /// Returns whether the selection names the ratios of \c O-RRMPolicyRatio, whose changes the slice policy core gives.
  bool is_rrm_policy_ratio() const { return not node_level and structure == e2sm_ccc_o_rrm_policy_ratio; }
};

/// What a subscription asks for, once read.
struct e2sm_ccc_report_request {
  std::vector<e2sm_ccc_cell_selection> triggers;
  std::vector<e2sm_ccc_cell_selection> actions;
  /// Whether the subscription is node level: REPORT style 1 upon event trigger format 1.
  bool node_level = false;

  /// Returns whether a selection of the request names \c O-RRMPolicyRatio.
  bool names_rrm_policy_ratio() const;
  /// Returns whether a selection of the request names a structure of the configuration provider.
  bool names_provider_structures() const;
};

/// \brief Reads an event trigger definition of a cell-level configuration change.
///
/// \return The selections, or nothing with the reason in \c detail when the trigger is not one that the DU serves.
std::optional<std::vector<e2sm_ccc_cell_selection>>
e2sm_ccc_read_event_trigger(const byte_buffer&                                   octets,
                            const std::vector<ran_functions::slice_policy_cell>& cells,
                            std::string&                                         detail,
                            e2sm_ccc_cfg_provider*                               provider = nullptr);

/// \brief Reads an action definition of REPORT style 2.
///
/// \return The selections, or nothing with the reason in \c detail when the action is not one that the DU serves.
std::optional<std::vector<e2sm_ccc_cell_selection>>
e2sm_ccc_read_action_definition(const byte_buffer&                                   octets,
                                const std::vector<ran_functions::slice_policy_cell>& cells,
                                std::string&                                         detail,
                                e2sm_ccc_cfg_provider*                               provider = nullptr);

/// \brief Builds the indication of changes of the configuration provider for a subscription, or nothing when the
/// subscription does not ask for any of them.
///
/// The message is RIC Indication Header format 1 (reason "upon change") and RIC Indication Message format 1 (node
/// level) or 2 (cell level): per changed instance that the trigger names and the action asks for, the structure with
/// the attributes that the action asks for, and the old values of a modification.
std::optional<std::pair<byte_buffer, byte_buffer>>
e2sm_ccc_make_cfg_change_indication(const e2sm_ccc_report_request&          request,
                                    const std::vector<e2sm_ccc_cfg_change>& changes);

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

/// \brief Returns the ratios of RB limits: those of the request that set them, or else those that give their RBs.
///
/// A RIC that writes these ratios back over E2SM-CCC or E2SM-RC CONTROL sets the same RB limits.
ran_functions::slice_policy_ratios
e2sm_ccc_ratios_of(const rrm_policy_ratio_rb_limits&                        limits,
                   const std::optional<ran_functions::slice_policy_ratios>& requested,
                   uint16_t                                                 nof_prbs);

/// Returns the format of an event trigger definition, or nothing when it does not read.
std::optional<asn1::e2sm_ccc::event_trigger_definition_format_c::types>
e2sm_ccc_event_trigger_format(const byte_buffer& octets);

/// Creates the report service of one action of a subscription.
std::unique_ptr<e2sm_report_service> create_e2sm_ccc_report_service(const e2sm_ccc_report_source& source,
                                                                    e2sm_ccc_report_request       request,
                                                                    ocudulog::basic_logger&       logger);

} // namespace ocudu
