// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_asn1_packer.h"
#include "e2sm_ccc_cfg_defs.h"
#include "e2sm_ccc_report_service.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include <algorithm>
#include <cctype>
#include <chrono>

using namespace asn1::e2ap;
using namespace asn1::e2sm_ccc;
using namespace ocudu;

// The IEs are generated from the E2SM CCC v06.00 (2025) release. Unlike the other service models, E2SM-CCC is JSON
// encoded and its specification defines no module OID to copy, so the OID below cannot be checked against it.
const std::string e2sm_ccc_asn1_packer::short_name       = "ORAN-E2SM-CCC";
const std::string e2sm_ccc_asn1_packer::oid              = "1.3.6.1.4.1.53148.1.6.2.4";
const std::string e2sm_ccc_asn1_packer::func_description = "Cell Configuration and Control";
const uint32_t    e2sm_ccc_asn1_packer::ran_func_id      = 4;
const uint32_t    e2sm_ccc_asn1_packer::revision         = 0;

/// Appends a default element to an ASN.1 list and returns it.
template <typename List>
auto& append_item(List& list)
{
  list.resize(list.size() + 1);
  return list.back();
}

static asn1::unbounded_octstring<true> json_to_octstring(const nlohmann::ordered_json& j)
{
  std::string          json_str = j.dump();
  std::vector<uint8_t> json_bytes(json_str.begin(), json_str.end());

  asn1::unbounded_octstring<true> octstr;
  if (not octstr.resize(json_bytes.size())) {
    ocudulog::fetch_basic_logger("E2SM-CCC").error("Failed to pack E2SM-CCC JSON message.");
    asn1::unbounded_octstring<true> empty;
    return empty;
  }
  std::copy(json_bytes.begin(), json_bytes.end(), octstr.begin());
  return octstr;
}

static expected<nlohmann::ordered_json, std::string> octstring_to_json(const asn1::unbounded_octstring<true>& octstr)
{
  std::string json_str(octstr.begin(), octstr.end());
  try {
    nlohmann::ordered_json j = nlohmann::ordered_json::parse(json_str);
    return j;
  } catch (const nlohmann::json::parse_error& e) {
    return make_unexpected(std::string("E2SM-CCC JSON parse error: ") + e.what());
  }
}

e2sm_ccc_asn1_packer::e2sm_ccc_asn1_packer(e2sm_ccc_cfg_provider* cfg_provider_) :
  logger(ocudulog::fetch_basic_logger("E2SM-CCC")), cfg_provider(cfg_provider_)
{
}

bool e2sm_ccc_asn1_packer::add_e2sm_control_service(e2sm_control_service* control_service)
{
  control_services.emplace(control_service->get_style_type(), control_service);
  return true;
}

void e2sm_ccc_asn1_packer::add_controllable_attribute(const std::string& cfg_structure_name,
                                                      const std::string& attribute_name)
{
  controllable_attributes[cfg_structure_name].push_back(attribute_name);
}

void e2sm_ccc_asn1_packer::set_report_cells(std::vector<ran_functions::slice_policy_cell> cells, bool reported_)
{
  // A core that controls no cell gives the definition no cell to name, and nothing to report.
  if (cells.empty()) {
    return;
  }
  report_cells = std::move(cells);
  reported     = reported_;
}

/// Lower bound of the period of a periodic event trigger, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.1.3.
static constexpr std::chrono::milliseconds min_event_trigger_period{10};
/// \brief [Implementation-defined] Upper bound of the period of a periodic event trigger.
///
/// The specification allows up to 2^32-1 ms. The E2 agent reports at most once an hour, so a longer period is refused
/// rather than served at another period than the one that the RIC asked for.
static constexpr std::chrono::milliseconds max_event_trigger_period{std::chrono::hours(1)};

e2sm_event_trigger_definition
e2sm_ccc_asn1_packer::handle_packed_event_trigger_definition(const ocudu::byte_buffer& event_trigger_definition)
{
  e2sm_event_trigger_definition trigger_def;
  trigger_def.ric_service_type = e2sm_event_trigger_definition::e2sm_ric_service_type_t::UNKNOWN;
  trigger_def.report_period    = 0;

  std::string json_str(event_trigger_definition.begin(), event_trigger_definition.end());
  auto        j = nlohmann::ordered_json::parse(json_str, nullptr, false);
  if (j.is_discarded()) {
    logger.error("Failed to unpack E2SM-CCC Event Trigger Definition: not a JSON document");
    return trigger_def;
  }

  ric_event_trigger_definition_s definition;
  asn1::openapi::read_context    ctx;
  ctx.reject_unknown_keys = true;
  if (not asn1::openapi::from_json(j, definition, ctx)) {
    logger.error("Failed to unpack E2SM-CCC Event Trigger Definition at '{}'", ctx.path);
    return trigger_def;
  }
  // Formats 1 and 2 belong to Event Trigger Style 1, upon a configuration change, which the slice policy core serves.
  if (definition.event_trigger_definition_format.type() !=
      event_trigger_definition_format_c::types::event_trigger_definition_format3) {
    return handle_change_event_trigger_definition(event_trigger_definition);
  }
  // Format 3 belongs to Event Trigger Style 2, periodic, which reports the structures of the provider.
  if (cfg_provider == nullptr) {
    logger.info("E2SM-CCC: periodic event trigger refused: no provider of the configuration structures");
    return trigger_def;
  }
  const std::chrono::milliseconds period{
      definition.event_trigger_definition_format.event_trigger_definition_format3().period};
  if (period < min_event_trigger_period or period > max_event_trigger_period) {
    logger.info("E2SM-CCC: periodic event trigger refused: the period of {} ms is not within {} ms and {} ms",
                period.count(),
                min_event_trigger_period.count(),
                max_event_trigger_period.count());
    return trigger_def;
  }

  trigger_def.ric_service_type = e2sm_event_trigger_definition::e2sm_ric_service_type_t::REPORT;
  trigger_def.report_period    = period.count();
  return trigger_def;
}

e2sm_event_trigger_definition
e2sm_ccc_asn1_packer::handle_change_event_trigger_definition(const ocudu::byte_buffer& event_trigger_definition)
{
  e2sm_event_trigger_definition definition = {};
  definition.ric_service_type              = e2sm_event_trigger_definition::UNKNOWN;
  const bool core_reports                  = report_cells.has_value() and reported;
  if (not core_reports and cfg_provider == nullptr) {
    logger.info("E2SM-CCC: event trigger refused: the function serves no REPORT");
    return definition;
  }
  std::string detail;
  if (not e2sm_ccc_read_event_trigger(event_trigger_definition,
                                      core_reports ? *report_cells : std::vector<ran_functions::slice_policy_cell>{},
                                      detail,
                                      cfg_provider)
              .has_value()) {
    logger.info("E2SM-CCC: event trigger refused: {}", detail);
    return definition;
  }
  // A cell-level configuration change is reported when it happens: no report period applies.
  definition.ric_service_type = e2sm_event_trigger_definition::REPORT;
  definition.event_driven     = true;
  return definition;
}

namespace {

bool is_digits(const std::string& str)
{
  return std::all_of(str.begin(), str.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// The codec bounds the length of an MCC and an MNC, but not their characters, which the schema limits to digits.
bool is_valid_plmn_id(const plmn_id_s& plmn)
{
  return (not plmn.mcc_present or is_digits(plmn.mcc.to_string())) and
         (not plmn.mnc_present or is_digits(plmn.mnc.to_string()));
}

bool is_valid_cell_cfg(const cell_cfg_to_be_reported_for_adf_s& cell)
{
  if (not cell.cell_global_id_present) {
    return true;
  }
  switch (cell.cell_global_id.type()) {
    case cell_global_id_c::types::nr_cgi:
      return is_valid_plmn_id(cell.cell_global_id.nr_cgi().plmn_id);
    case cell_global_id_c::types::eutra_cgi:
      return is_valid_plmn_id(cell.cell_global_id.eutra_cgi().plmn_id);
    default:
      return false;
  }
}

// The schema leaves the list of both formats optional, so {} reads as a format that asks for nothing, while the lists
// hold at least one item.
bool is_valid_action_definition(const ric_action_definition_s& definition)
{
  const action_definition_format_c& format = definition.action_definition_format;
  switch (format.type()) {
    case action_definition_format_c::types::action_definition_format1:
      return format.action_definition_format1().list_of_node_level_ran_cfg_structures_for_adf.size() != 0;
    case action_definition_format_c::types::action_definition_format2: {
      const auto& cells = format.action_definition_format2().list_of_cell_cfgs_to_be_reported_for_adf;
      return cells.size() != 0 and std::all_of(cells.begin(), cells.end(), is_valid_cell_cfg);
    }
    default:
      return false;
  }
}

} // namespace

e2sm_action_definition
e2sm_ccc_asn1_packer::handle_packed_e2sm_action_definition(const ocudu::byte_buffer& action_definition)
{
  e2sm_action_definition action_def;
  action_def.service_model = e2sm_service_model_t::UNKNOWN_SM;

  std::string json_str(action_definition.begin(), action_definition.end());
  auto        j = nlohmann::ordered_json::parse(json_str, nullptr, false);
  if (j.is_discarded()) {
    logger.error("Failed to unpack E2SM-CCC Action Definition: not a JSON document");
    return action_def;
  }

  ric_action_definition_s     definition;
  asn1::openapi::read_context ctx;
  // A key the definition does not carry is something the RIC asked to report that the gNB cannot, so it is refused.
  ctx.reject_unknown_keys = true;
  if (not asn1::openapi::from_json(j, definition, ctx)) {
    logger.error("Failed to unpack E2SM-CCC Action Definition at '{}'", ctx.path);
    return action_def;
  }
  if (not is_valid_action_definition(definition)) {
    logger.error("Failed to unpack E2SM-CCC Action Definition: nothing to report or invalid PLMN");
    return action_def;
  }
  action_def.action_definition = definition;
  action_def.service_model     = e2sm_service_model_t::CCC;
  return action_def;
}

e2sm_ric_control_request
e2sm_ccc_asn1_packer::handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req)
{
  e2sm_ric_control_request ric_control_request     = {};
  ric_control_request.service_model                = e2sm_service_model_t::CCC;
  ric_control_request.ric_call_process_id_present  = req->ric_call_process_id_present;
  ric_control_request.ric_ctrl_ack_request_present = req->ric_ctrl_ack_request_present;

  if (ric_control_request.ric_call_process_id_present) {
    ric_control_request.ric_call_process_id = req->ric_call_process_id.to_number();
  }
  if (ric_control_request.ric_ctrl_ack_request_present) {
    ric_control_request.ric_ctrl_ack_request =
        req->ric_ctrl_ack_request.value == asn1::e2ap::ric_ctrl_ack_request_e::ack;
  }
  // A request whose header or message does not read is given back undecoded: the RIC Control procedure refuses it
  // (control-message-invalid) before it selects a service, as it does for E2SM-RC.
  auto ctrl_hdr_json_exp = octstring_to_json(req->ric_ctrl_hdr);
  if (not ctrl_hdr_json_exp) {
    logger.error("Failed to unpack E2SM-CCC Control Request Header: {}", ctrl_hdr_json_exp.error());
    ric_control_request.decoded = false;
    return ric_control_request;
  }
  {
    ric_ctrl_hdr_s              ric_ctrl_hdr;
    asn1::openapi::read_context ctx;
    // A control request configures the node, so a key the structure does not carry is a request the gNB cannot
    // perform as asked. Dropping it would report an attribute written that was never applied.
    ctx.reject_unknown_keys = true;
    if (not asn1::openapi::from_json(ctrl_hdr_json_exp.value(), ric_ctrl_hdr, ctx)) {
      logger.error("Failed to unpack E2SM-CCC Control Request Header at '{}'", ctx.path);
      ric_control_request.decoded = false;
      return ric_control_request;
    }
    ric_control_request.request_ctrl_hdr = ric_ctrl_hdr;
  }

  auto ctrl_msg_json_exp = octstring_to_json(req->ric_ctrl_msg);
  if (not ctrl_msg_json_exp) {
    logger.info("Failed to unpack E2SM-CCC Control Request Message: {}", ctrl_msg_json_exp.error());
    ric_control_request.decoded = false;
    return ric_control_request;
  }
  {
    ric_ctrl_msg_s              ric_ctrl_msg;
    asn1::openapi::read_context ctx;
    ctx.reject_unknown_keys = true;
    if (not asn1::openapi::from_json(ctrl_msg_json_exp.value(), ric_ctrl_msg, ctx)) {
      logger.info("Failed to unpack E2SM-CCC Control Request Message at '{}'", ctx.path);
      ric_control_request.decoded = false;
      return ric_control_request;
    }
    ric_control_request.request_ctrl_msg = ric_ctrl_msg;
  }
  return ric_control_request;
}

e2_ric_control_response e2sm_ccc_asn1_packer::pack_ric_control_response(const e2sm_ric_control_response& e2sm_response)
{
  e2_ric_control_response e2_control_response = {};
  e2_control_response.success                 = e2sm_response.success;

  // The outcome carries the alternative of whichever service model built the response, and it is written only when
  // it both holds one and writes whole: an outcome the RIC cannot read says less than none at all.
  nlohmann::ordered_json outcome_json;
  bool                   outcome_written = false;
  if (e2sm_response.ric_ctrl_outcome_present) {
    const auto* ctrl_outcome = std::get_if<ctrl_outcome_format_c>(&e2sm_response.ric_ctrl_outcome);
    if (ctrl_outcome == nullptr) {
      logger.error("The E2SM-CCC control response holds no outcome of its own service model.");
    } else {
      // The outcome is a RIC-Control-Outcome: the format is carried in its controlOutcomeFormat member, as the header
      // and the message carry theirs.
      ric_ctrl_outcome_s ric_ctrl_outcome;
      ric_ctrl_outcome.ctrl_outcome_format = *ctrl_outcome;
      if (not asn1::openapi::to_json(outcome_json, ric_ctrl_outcome)) {
        logger.error("Failed to pack the E2SM-CCC RIC Control Outcome.");
      } else {
        outcome_written = true;
      }
    }
  }

  if (e2_control_response.success) {
    if (outcome_written) {
      e2_control_response.ack->ric_ctrl_outcome_present = true;
      e2_control_response.ack->ric_ctrl_outcome         = json_to_octstring(outcome_json);
    }
  } else {
    if (outcome_written) {
      e2_control_response.failure->ric_ctrl_outcome_present = true;
      e2_control_response.failure->ric_ctrl_outcome         = json_to_octstring(outcome_json);
    }
    e2_control_response.failure->cause = e2sm_response.cause;
  }

  return e2_control_response;
}

/// Returns Event Trigger Style 2, Periodic, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 7.3.3.
static event_trigger_style_s make_periodic_event_trigger_style()
{
  event_trigger_style_s style;
  style.event_trigger_style_type = E2SM_CCC_PERIODIC_EVENT_TRIGGER_STYLE;
  style.event_trigger_style_name.from_string("Periodic");
  style.event_trigger_format_type = 3;
  return style;
}

/// Returns Event Trigger Style 1, upon change, for a cell-level structure, which Event Trigger Definition Format 2
/// states.
static event_trigger_style_s make_upon_change_event_trigger_style()
{
  event_trigger_style_s style;
  style.event_trigger_style_type = e2sm_ccc_event_trigger_style_upon_change;
  style.event_trigger_style_name.from_string("Cell-Level Configuration Change");
  style.event_trigger_format_type = 2;
  return style;
}

/// Returns Event Trigger Style 1, upon change, for a node-level structure, which Event Trigger Definition Format 1
/// states.
static event_trigger_style_s make_node_upon_change_event_trigger_style()
{
  event_trigger_style_s style;
  style.event_trigger_style_type = e2sm_ccc_event_trigger_style_upon_change;
  style.event_trigger_style_name.from_string("Node-Level Configuration Change");
  style.event_trigger_format_type = 1;
  return style;
}

/// \brief Returns REPORT Service Style 1, Node-Level Configuration, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section
/// 7.4.2, upon the given event trigger styles.
static report_style_s make_node_level_report_style(const list_of_supported_event_trigger_styles_l& triggers)
{
  report_style_s style;
  style.report_service_style_type = E2SM_CCC_NODE_LEVEL_REPORT_STYLE;
  style.report_service_style_name.from_string("Node-Level Configuration");
  for (const event_trigger_style_s& trigger : triggers) {
    event_trigger_style_type_s event_trigger_style;
    event_trigger_style.event_trigger_style_type = trigger.event_trigger_style_type;
    style.list_of_supported_event_trigger_styles_for_report_style.push_back(event_trigger_style);
  }
  style.report_service_action_definition_format_type = 1;
  style.report_service_ind_hdr_format_type           = 1;
  style.report_service_ind_msg_format_type           = 1;
  return style;
}

/// \brief Returns REPORT Service Style 2, Cell-Level Configuration, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section
/// 7.4.3, upon the given event trigger styles.
static report_style_s make_cell_level_report_style(const list_of_supported_event_trigger_styles_l& triggers)
{
  report_style_s style;
  style.report_service_style_type = E2SM_CCC_CELL_LEVEL_REPORT_STYLE;
  style.report_service_style_name.from_string("Cell-Level Configuration");
  for (const event_trigger_style_s& trigger : triggers) {
    event_trigger_style_type_s event_trigger_style;
    event_trigger_style.event_trigger_style_type = trigger.event_trigger_style_type;
    style.list_of_supported_event_trigger_styles_for_report_style.push_back(event_trigger_style);
  }
  style.report_service_action_definition_format_type = 2;
  style.report_service_ind_hdr_format_type           = 1;
  style.report_service_ind_msg_format_type           = 2;
  return style;
}

/// Returns CONTROL Service Style 2, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 7.6.1.
static ctrl_style_s make_cell_cfg_ctrl_style()
{
  ctrl_style_s style;
  style.ctrl_service_style_type = 2;
  style.ctrl_service_style_name.from_string("Cell Configuration and Control");
  style.ctrl_service_hdr_format_type            = 1;
  style.ctrl_service_msg_format_type            = 2;
  style.ric_call_process_id_format_type_present = false;
  style.ctrl_service_ctrl_outcome_format_type   = 2;
  return style;
}

/// Checks if an attribute of O-RRMPolicyRatio is one of the ratios, which change at run time.
static bool is_ratio_attribute(const std::string& name)
{
  for (e2sm_ccc_ratio_attribute attribute : {e2sm_ccc_ratio_attribute::max_ratio,
                                             e2sm_ccc_ratio_attribute::min_ratio,
                                             e2sm_ccc_ratio_attribute::dedicated_ratio}) {
    if (name == to_string(attribute)) {
      return true;
    }
  }
  return false;
}

ran_cfg_structure_s
e2sm_ccc_asn1_packer::make_cell_level_cfg_structure(const std::string&              name,
                                                    const std::vector<std::string>& attributes) const
{
  // CONTROL Service Style 2 writes O-RRMPolicyRatio, through the slice policy core.
  const bool is_rrm_policy_ratio = name == E2SM_CCC_RRM_POLICY_RATIO_NAME;

  ran_cfg_structure_s out;
  out.ran_cfg_structure_name.from_string(name);
  for (const std::string& attribute_name : attributes) {
    attribute_s attribute;
    attribute.attribute_name.from_string(attribute_name);
    ric_services_s& services = attribute.supported_services;

    // Event Trigger Style 2, periodic: every attribute that the provider fills. Event Trigger Style 1, upon change: the
    // ratios, whose changes the slice policy core reports.
    list_of_supported_event_trigger_styles_l triggers;
    if (cfg_provider != nullptr) {
      triggers.push_back(make_periodic_event_trigger_style());
    }
    if (is_rrm_policy_ratio and is_ratio_attribute(attribute_name) and report_cells.has_value() and reported) {
      triggers.push_back(make_upon_change_event_trigger_style());
    }
    // The configuration provider reports the changes of the attributes of the other structures that change at run time.
    if (not is_rrm_policy_ratio and cfg_provider != nullptr and
        is_e2sm_ccc_attribute_reported_upon_change(name, attribute_name)) {
      triggers.push_back(make_upon_change_event_trigger_style());
    }
    if (triggers.size() != 0) {
      services.event_trigger_present                                = true;
      services.event_trigger.list_of_supported_event_trigger_styles = triggers;
      services.report_service_present                               = true;
      services.report_service.list_of_supported_report_styles.push_back(make_cell_level_report_style(triggers));
    }
    const auto controllable = controllable_attributes.find(name);
    if (is_rrm_policy_ratio or (controllable != controllable_attributes.end() and
                                std::find(controllable->second.begin(), controllable->second.end(), attribute_name) !=
                                    controllable->second.end())) {
      services.ctrl_service_present = true;
      services.ctrl_service.list_of_supported_ctrl_styles.push_back(make_cell_cfg_ctrl_style());
    }
    out.list_of_supported_attributes.push_back(attribute);
  }
  return out;
}

ran_cfg_structure_s
e2sm_ccc_asn1_packer::make_node_level_cfg_structure(const std::string&              name,
                                                    const std::vector<std::string>& attributes) const
{
  ran_cfg_structure_s out;
  out.ran_cfg_structure_name.from_string(name);
  for (const std::string& attribute_name : attributes) {
    attribute_s attribute;
    attribute.attribute_name.from_string(attribute_name);
    ric_services_s&                          services = attribute.supported_services;
    list_of_supported_event_trigger_styles_l triggers;
    triggers.push_back(make_node_upon_change_event_trigger_style());
    triggers.push_back(make_periodic_event_trigger_style());
    services.event_trigger_present                                = true;
    services.event_trigger.list_of_supported_event_trigger_styles = triggers;
    services.report_service_present                               = true;
    services.report_service.list_of_supported_report_styles.push_back(make_node_level_report_style(triggers));
    out.list_of_supported_attributes.push_back(attribute);
  }
  return out;
}

asn1::unbounded_octstring<true> e2sm_ccc_asn1_packer::pack_ran_function_description()
{
  ran_function_definition_s ran_function_desc;

  // RAN Function name.
  ran_function_desc.ran_function_name.ran_function_short_name.resize(short_name.size());
  ran_function_desc.ran_function_name.ran_function_short_name.from_string(short_name);
  ran_function_desc.ran_function_name.ran_function_service_model_o_id.resize(oid.size());
  ran_function_desc.ran_function_name.ran_function_service_model_o_id.from_string(oid);
  ran_function_desc.ran_function_name.ran_function_description.resize(func_description.size());
  ran_function_desc.ran_function_name.ran_function_description.from_string(func_description);
  ran_function_desc.ran_function_name.ran_function_instance_present = true;
  ran_function_desc.ran_function_name.ran_function_instance         = revision;

  // The node-level structures that the provider fills: REPORT style 1 upon change and periodically.
  ran_function_desc.list_of_supported_node_level_cfg_structures.clear();
  if (cfg_provider != nullptr) {
    for (const std::string& name : cfg_provider->get_supported_cfg_structure_names(e2sm_ccc_cfg_level::node)) {
      ran_function_desc.list_of_supported_node_level_cfg_structures.push_back(
          make_node_level_cfg_structure(name, cfg_provider->get_supported_attribute_names(name)));
    }
  }

  // One entry per cell of the DU: the cells of the slice policy core, which the configuration names before the DU
  // starts, else those that the provider learnt from the DU. Without either, one placeholder cell.
  std::vector<cell_global_id_c> cell_ids;
  if (report_cells.has_value()) {
    for (const auto& cell : *report_cells) {
      cell_global_id_c& id     = cell_ids.emplace_back();
      auto&             nr_cgi = id.set_nr_cgi();
      nr_cgi.nr_cell_id.from_number(cell.nr_cgi.nci.value());
      nr_cgi.plmn_id.mcc_present = true;
      nr_cgi.plmn_id.mcc.from_string(cell.nr_cgi.plmn_id.mcc().to_string());
      nr_cgi.plmn_id.mnc_present = true;
      nr_cgi.plmn_id.mnc.from_string(cell.nr_cgi.plmn_id.mnc().to_string());
    }
  } else if (cfg_provider != nullptr) {
    cell_ids = cfg_provider->get_cells();
  }
  if (cell_ids.empty()) {
    cell_global_id_c& id     = cell_ids.emplace_back();
    auto&             nr_cgi = id.set_nr_cgi();
    nr_cgi.nr_cell_id.from_number(6733824);
    nr_cgi.plmn_id.mcc_present = true;
    nr_cgi.plmn_id.mcc.from_string("001");
    nr_cgi.plmn_id.mnc_present = true;
    nr_cgi.plmn_id.mnc.from_string("01");
  }

  // The cell-level structures: those that the provider fills, which O-RRMPolicyRatio is one of, or O-RRMPolicyRatio
  // alone without a provider. Every cell holds the same.
  std::vector<ran_cfg_structure_s> cfg_structures;
  if (cfg_provider != nullptr) {
    for (const std::string& name : cfg_provider->get_supported_cfg_structure_names(e2sm_ccc_cfg_level::cell)) {
      cfg_structures.push_back(make_cell_level_cfg_structure(name, cfg_provider->get_supported_attribute_names(name)));
    }
  } else {
    cfg_structures.push_back(make_cell_level_cfg_structure(std::string(E2SM_CCC_RRM_POLICY_RATIO_NAME),
                                                           {"resourceType",
                                                            "rRMPolicyMemberList",
                                                            to_string(e2sm_ccc_ratio_attribute::max_ratio),
                                                            to_string(e2sm_ccc_ratio_attribute::min_ratio),
                                                            to_string(e2sm_ccc_ratio_attribute::dedicated_ratio)}));
  }
  for (const cell_global_id_c& id : cell_ids) {
    auto& cell_desc          = append_item(ran_function_desc.list_of_cells_for_ran_function_definition);
    cell_desc.cell_global_id = id;
    for (const ran_cfg_structure_s& cfg_structure : cfg_structures) {
      cell_desc.list_of_supported_cell_level_ran_cfg_structures.push_back(cfg_structure);
    }
  }

  nlohmann::ordered_json json;
  if (not asn1::openapi::to_json(json, ran_function_desc)) {
    logger.error("Failed to pack the E2SM-CCC RAN function description.");
    return {};
  }
  // A definition that differs from the one packed before is a new revision of the RAN function.
  std::string dumped = json.dump();
  if (not last_definition.empty() and dumped != last_definition) {
    ++definition_revision;
  }
  last_definition = dumped;
  return json_to_octstring(json);
}
