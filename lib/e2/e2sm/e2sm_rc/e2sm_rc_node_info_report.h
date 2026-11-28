// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief E2SM-RC REPORT style 3, E2 Node Information, of the served cells of a DU.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include "ocudu/support/executors/task_executor.h"
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ocudu {

/// REPORT style, event trigger style and formats of the E2 Node Information report.
constexpr int64_t e2sm_rc_report_style_node_info        = 3;
constexpr int64_t e2sm_rc_event_trigger_style_node_info = 3;

/// \brief RAN parameters of REPORT style 3, as per O-RAN.WG3.E2SM-RC, Section 8.2.3.
enum class e2sm_rc_node_info_param : uint64_t { cell_context_info = 1, cell_deleted = 2, neighbour_relation_table = 3 };

/// \brief [Implementation-defined] Values of E2 Node Information Change ID that the DU serves.
///
/// The identifier selects the change that triggers a report: a cell whose information is new or changed, or a cell
/// that the DU no longer serves.
enum class e2sm_rc_node_info_change_id : uint16_t { cell_configuration = 1, cell_deletion = 2 };

/// One E2 Node Information Change of an event trigger.
struct e2sm_rc_node_info_trigger {
  uint32_t                           condition_id = 1;
  e2sm_rc_node_info_change_id        change       = e2sm_rc_node_info_change_id::cell_configuration;
  std::optional<nr_cell_global_id_t> cell;
};

/// What an action of REPORT style 3 asks for, once read.
struct e2sm_rc_node_info_request {
  std::vector<e2sm_rc_node_info_trigger> triggers;
  /// The action lists the Cell Deleted parameter.
  bool report_deleted = false;
};

/// \brief Reads an event trigger definition of format 3.
///
/// \return The changes, or nothing with the reason in \c detail when the trigger is not one that the DU serves.
std::optional<std::vector<e2sm_rc_node_info_trigger>> e2sm_rc_read_node_info_event_trigger(const byte_buffer& octets,
                                                                                           std::string&       detail);

/// \brief Reads an action definition of REPORT style 3 against the triggers of its subscription.
///
/// \return The request, or nothing with the reason in \c detail when the action is not one that the DU serves.
std::optional<e2sm_rc_node_info_request>
e2sm_rc_read_node_info_action_definition(const byte_buffer&                     octets,
                                         std::vector<e2sm_rc_node_info_trigger> triggers,
                                         std::string&                           detail);

/// \brief Builds the indications of a change for a request: one per trigger condition that the change satisfies.
///
/// Each is RIC Indication Header format 1 with the condition and RIC Indication Message format 3 with the cells.
std::vector<std::pair<byte_buffer, byte_buffer>>
e2sm_rc_make_node_info_indications(const e2sm_rc_node_info_request& request, const e2sm_rc_node_info_change& change);

/// Returns the REPORT style item and the event trigger style item that the RAN function definition advertises.
asn1::e2sm::ran_function_definition_report_item_s              e2sm_rc_node_info_report_style();
asn1::e2sm::ran_function_definition_event_trigger_style_item_s e2sm_rc_node_info_event_trigger_style();

/// \brief Creates the report service of one action.
///
/// The service reports the cells that the source knows once the subscription starts, then each change. It sends from
/// the E2 executor.
std::unique_ptr<e2sm_report_service>
create_e2sm_rc_node_info_report_service(std::shared_ptr<e2sm_rc_node_info_source> source,
                                        task_executor&                            e2_exec,
                                        e2sm_rc_node_info_request                 request);

} // namespace ocudu
