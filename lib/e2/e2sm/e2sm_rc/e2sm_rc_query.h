// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief QUERY services of E2SM-RC: the query styles, the reading of the query header and definition, and the E2 Node
/// Information query of the served cells of a DU.
///
/// The E2SM-RC text is not in the tree. The styles, formats and RAN parameters follow the generated ASN.1 of
/// E2SM-RC: query header format 1, query definition format 1, query outcome format 1 (a list of cells) and format 2 (a
/// list of UEs).

#pragma once

#include "ocudu/asn1/e2ap/e2ap_ies.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

/// \brief [Implementation-defined] RIC Style Types of the QUERY services.
///
/// Style 1 answers with query outcome format 1, the cells of the node; style 2 with query outcome format 2, the UEs.
constexpr int64_t e2sm_rc_query_style_node_info = 1;
constexpr int64_t e2sm_rc_query_style_ue_info   = 2;

/// \brief [Implementation-defined] RAN parameters of the QUERY services.
///
/// The identifiers are those of the REPORT style that reports the same information: style 3 for the cells, style 2
/// for the UEs.
namespace e2sm_rc_query_param {

/// E2 Node Information: the Served Cell Information of the cell, as REPORT style 3 reports it.
constexpr uint64_t cell_context_info = 1;
/// UE Information: the current UE ID, the current RRC state and the cell global ID, as REPORT style 2 reports them.
constexpr uint64_t current_ue_id     = 1;
constexpr uint64_t current_rrc_state = 3;
constexpr uint64_t cell_global_id    = 6;

} // namespace e2sm_rc_query_param

/// Query header format 1 and the RAN parameters of the query definition format 1, once read.
struct e2sm_rc_query {
  asn1::e2sm::e2sm_rc_query_hdr_format1_s header;
  std::vector<uint64_t>                   params;
};

/// \brief Reads the query header.
/// \return The header, or nothing with the reason in \c detail when it does not decode.
std::optional<asn1::e2sm::e2sm_rc_query_hdr_format1_s> e2sm_rc_read_query_header(span<const uint8_t> octets,
                                                                                 std::string&        detail);

/// \brief Reads a query of a style against the RAN parameters that the style serves.
///
/// A header that names another style, a condition on the E2 node, or a RAN parameter that the style does not serve is
/// refused.
/// \return The query, or nothing with the refusal in \c refusal.
std::optional<e2sm_rc_query> e2sm_rc_read_query(const ran_functions::query_request& request,
                                                int64_t                             style,
                                                span<const uint64_t>                served_params,
                                                ran_functions::query_answer&        refusal);

/// Returns the item of the RAN function definition of the E2 Node Information query.
asn1::e2sm::ran_function_definition_query_item_s e2sm_rc_node_info_query_style();

/// Answers an E2 Node Information query from the served cells of the DU, with query outcome format 1.
ran_functions::query_answer e2sm_rc_answer_node_info_query(const ran_functions::query_request&   request,
                                                           const std::vector<e2sm_rc_cell_info>& cells);

/// Returns the cause of a RIC QUERY FAILURE for the refusal of a query.
asn1::e2ap::cause_c e2sm_rc_query_failure_cause(ran_functions::query_refusal refusal);

} // namespace ocudu
