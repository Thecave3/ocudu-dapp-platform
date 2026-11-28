// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_query.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include <algorithm>

using namespace asn1::e2sm;
using namespace ocudu;
using ran_functions::query_answer;
using ran_functions::query_refusal;

namespace {

query_answer refuse(query_refusal cause, std::string detail)
{
  query_answer answer;
  answer.cause  = cause;
  answer.detail = std::move(detail);
  return answer;
}

template <typename T>
bool unpack_octets(T& value, span<const uint8_t> octets)
{
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return false;
  }
  asn1::cbit_ref bref(buffer.value());
  return asn1::unpack(value, bref) == asn1::OCUDUASN_SUCCESS;
}

void fill_cgi(cgi_c& cgi, const nr_cell_global_id_t& value)
{
  auto&      nr_cgi = cgi.set_nr_cgi();
  const auto bytes  = value.plmn_id.to_bytes();
  std::copy(bytes.begin(), bytes.end(), nr_cgi.plmn_id.begin());
  nr_cgi.nr_cell_id.from_number(value.nci.value());
}

} // namespace

std::optional<e2sm_rc_query_hdr_format1_s> ocudu::e2sm_rc_read_query_header(span<const uint8_t> octets,
                                                                            std::string&        detail)
{
  e2sm_rc_query_hdr_s header;
  if (octets.empty() or not unpack_octets(header, octets)) {
    detail = "the query header does not decode";
    return std::nullopt;
  }
  // Format 1 is the only alternative of the header.
  return header.ric_query_hdr_formats.query_hdr_format1();
}

std::optional<e2sm_rc_query> ocudu::e2sm_rc_read_query(const ran_functions::query_request& request,
                                                       int64_t                             style,
                                                       span<const uint64_t>                served_params,
                                                       query_answer&                       refusal)
{
  e2sm_rc_query query;
  std::string   detail;
  auto          header = e2sm_rc_read_query_header(request.header, detail);
  if (not header.has_value()) {
    refusal = refuse(query_refusal::invalid_request, detail);
    return std::nullopt;
  }
  query.header = std::move(*header);
  if (query.header.ric_style_type != style) {
    refusal = refuse(query_refusal::style_not_supported,
                     "QUERY style " + std::to_string(query.header.ric_style_type) + " is not served");
    return std::nullopt;
  }
  if (query.header.associated_e2_node_info.size() != 0) {
    refusal = refuse(query_refusal::invalid_request, "conditions on the E2 node are not served");
    return std::nullopt;
  }

  e2sm_rc_query_definition_s definition;
  if (request.definition.empty() or not unpack_octets(definition, request.definition)) {
    refusal = refuse(query_refusal::invalid_request, "the query definition does not decode");
    return std::nullopt;
  }
  for (const auto& item : definition.ric_query_definition_formats.query_request_format1().ran_p_list) {
    if (std::find(served_params.begin(), served_params.end(), item.ran_param_id) == served_params.end()) {
      refusal = refuse(query_refusal::invalid_request,
                       "QUERY style " + std::to_string(style) + " does not serve RAN parameter " +
                           std::to_string(item.ran_param_id));
      return std::nullopt;
    }
    if (std::find(query.params.begin(), query.params.end(), item.ran_param_id) == query.params.end()) {
      query.params.push_back(item.ran_param_id);
    }
  }
  return query;
}

ran_function_definition_query_item_s ocudu::e2sm_rc_node_info_query_style()
{
  ran_function_definition_query_item_s style;
  style.ric_query_style_type = e2sm_rc_query_style_node_info;
  style.ric_query_style_name.from_string("E2 Node Information");
  style.ric_query_hdr_format_type        = 1;
  style.ric_query_definition_format_type = 1;
  style.ric_query_outcome_format_type    = 1;
  query_ran_param_item_s param;
  param.ran_param_id = e2sm_rc_query_param::cell_context_info;
  param.ran_param_name.from_string("Cell Context Information");
  style.ran_query_params_list.push_back(param);
  return style;
}

query_answer ocudu::e2sm_rc_answer_node_info_query(const ran_functions::query_request&   request,
                                                   const std::vector<e2sm_rc_cell_info>& cells)
{
  static constexpr uint64_t served[] = {e2sm_rc_query_param::cell_context_info};
  query_answer              answer;
  auto                      query = e2sm_rc_read_query(request, e2sm_rc_query_style_node_info, served, answer);
  if (not query.has_value()) {
    return answer;
  }
  if (query->header.associated_ue_info_present) {
    return refuse(query_refusal::invalid_request, "the E2 Node Information query names no UE");
  }
  if (cells.empty()) {
    // The outcome lists at least one cell.
    return refuse(query_refusal::info_unavailable, "the DU serves no cell yet");
  }

  e2sm_rc_query_outcome_s outcome;
  auto&                   format1 = outcome.ric_query_outcome_formats.set_query_outcome_format1();
  for (const auto& cell : cells) {
    e2sm_rc_query_outcome_format1_item_cell_s item;
    fill_cgi(item.cell_global_id, cell.nr_cgi);
    for (const uint64_t param : query->params) {
      e2sm_rc_query_outcome_format1_item_params_s value;
      value.ran_param_id                 = param;
      value.ran_param_value_type_present = true;
      auto& element                      = value.ran_param_value_type.set_ran_p_choice_elem_false();
      element.ran_param_value_present    = true;
      if (not element.ran_param_value.set_value_oct_s().append(cell.served_cell_info)) {
        return refuse(query_refusal::info_unavailable, "no buffer for the information of a cell");
      }
      item.ran_p_list.push_back(value);
    }
    format1.cell_info_list.push_back(item);
  }

  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (asn1::pack(bref, outcome) != asn1::OCUDUASN_SUCCESS) {
    return refuse(query_refusal::info_unavailable, "the query outcome does not encode");
  }
  answer.cause   = query_refusal::none;
  answer.outcome = std::vector<uint8_t>(buffer.begin(), buffer.end());
  return answer;
}

asn1::e2ap::cause_c ocudu::e2sm_rc_query_failure_cause(query_refusal refusal)
{
  asn1::e2ap::cause_c cause;
  switch (refusal) {
    case query_refusal::invalid_request:
      cause.set_ric_request() = asn1::e2ap::cause_ric_request_e::invalid_info_request;
      break;
    case query_refusal::info_unavailable:
      cause.set_ric_request() = asn1::e2ap::cause_ric_request_e::requested_info_unavailable;
      break;
    case query_refusal::style_not_supported:
    case query_refusal::none:
    default:
      cause.set_ric_request() = asn1::e2ap::cause_ric_request_e::action_not_supported;
      break;
  }
  return cause;
}
