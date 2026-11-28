// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_impl.h"
#include "e2sm_ccc_asn1_packer.h"
#include "e2sm_ccc_cfg_defs.h"
#include "e2sm_ccc_report_service_impl.h"
#include "e2sm_ccc_utils.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm_ccc;
using namespace ocudu;

/// Checks if an action definition asks for REPORT Service Style 1 in the format of the style.
static bool is_node_level_report(const ric_action_definition_s& definition)
{
  // REPORT Service Style 1 uses RIC Action Definition IE Format 1, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00,
  // Section 7.4.2.
  return definition.ric_style_type == E2SM_CCC_NODE_LEVEL_REPORT_STYLE and
         definition.action_definition_format.type() == action_definition_format_c::types::action_definition_format1;
}

/// Checks if an action definition asks for REPORT Service Style 2 in the format of the style.
static bool is_cell_level_report(const ric_action_definition_s& definition)
{
  // REPORT Service Style 2 uses RIC Action Definition IE Format 2, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00,
  // Section 7.4.3.
  return definition.ric_style_type == E2SM_CCC_CELL_LEVEL_REPORT_STYLE and
         definition.action_definition_format.type() == action_definition_format_c::types::action_definition_format2;
}

e2sm_ccc_impl::e2sm_ccc_impl(ocudulog::basic_logger&                logger_,
                             e2sm_handler&                          e2sm_packer_,
                             e2sm_ccc_cfg_provider*                 cfg_provider_,
                             std::unique_ptr<e2sm_ccc_cfg_provider> owned_cfg_provider_) :
  logger(logger_),
  e2sm_packer(e2sm_packer_),
  owned_cfg_provider(std::move(owned_cfg_provider_)),
  cfg_provider(owned_cfg_provider != nullptr ? owned_cfg_provider.get() : cfg_provider_)
{
}

e2sm_ccc_impl::~e2sm_ccc_impl()
{
  if (cfg_provider != nullptr and definition_listener_id != 0) {
    cfg_provider->remove_definition_change_listener(definition_listener_id);
  }
}

bool e2sm_ccc_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action)
{
  if (ric_action.ric_action_type != ric_action_type_e::report) {
    logger.debug("Only REPORT actions are supported, action {} is not", ric_action.ric_action_id);
    return false;
  }
  e2sm_action_definition action_def =
      e2sm_packer.handle_packed_e2sm_action_definition(ric_action.ric_action_definition);
  if (action_def.service_model != e2sm_service_model_t::CCC) {
    logger.debug("Failed to decode the action definition of action {}", ric_action.ric_action_id);
    return false;
  }
  const auto& definition = std::get<ric_action_definition_s>(action_def.action_definition);
  if (definition.action_definition_format.type() == action_definition_format_c::types::nulltype) {
    logger.debug("Action {} has no action definition format", ric_action.ric_action_id);
    return false;
  }
  // Without a provider, the service model checks only that the definition decodes.
  if (cfg_provider != nullptr and not can_report(definition)) {
    logger.debug("Action {} asks for what the E2 node cannot report", ric_action.ric_action_id);
    return false;
  }
  return true;
}

bool e2sm_ccc_impl::can_report_node(const ric_action_definition_s& definition) const
{
  const std::vector<std::string> names = cfg_provider->get_supported_cfg_structure_names(e2sm_ccc_cfg_level::node);
  for (const ran_cfg_structure_for_adf_s& requested :
       definition.action_definition_format.action_definition_format1().list_of_node_level_ran_cfg_structures_for_adf) {
    const std::string* name = find_e2sm_ccc_name(names, requested.ran_cfg_structure_name.to_string());
    if (name == nullptr) {
      logger.debug("{} is not a node-level structure of the E2 node", requested.ran_cfg_structure_name.to_string());
      return false;
    }
    if (requested.report_type.value != ran_cfg_structure_for_adf_s::report_type_opts::all) {
      logger.debug("Only the report type all is supported for {}", *name);
      return false;
    }
    const std::vector<std::string> attribute_names = cfg_provider->get_supported_attribute_names(*name);
    for (const attribute_name_s& attribute : requested.list_of_attributes) {
      if (find_e2sm_ccc_name(attribute_names, attribute.attribute_name.to_string()) == nullptr) {
        logger.debug(
            "{} is not an attribute of {} that the E2 node fills", attribute.attribute_name.to_string(), *name);
        return false;
      }
    }
  }
  return true;
}

bool e2sm_ccc_impl::can_report(const ric_action_definition_s& definition) const
{
  if (is_node_level_report(definition)) {
    return can_report_node(definition);
  }
  if (not is_cell_level_report(definition)) {
    logger.debug("REPORT Service Style {} is not supported", definition.ric_style_type);
    return false;
  }
  const std::vector<cell_global_id_c> cells = cfg_provider->get_cells();
  const std::vector<std::string>      cfg_structure_names =
      cfg_provider->get_supported_cfg_structure_names(e2sm_ccc_cfg_level::cell);
  for (const cell_cfg_to_be_reported_for_adf_s& entry :
       definition.action_definition_format.action_definition_format2().list_of_cell_cfgs_to_be_reported_for_adf) {
    if (entry.cell_global_id_present and
        std::none_of(cells.begin(), cells.end(), [&entry](const cell_global_id_c& cell) {
          return is_same_nr_cell(cell, entry.cell_global_id);
        })) {
      logger.debug("The E2 node has no cell with the global ID of the action definition");
      return false;
    }
    // An entry holds at least one structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.2.2.
    if (entry.list_of_cell_level_ran_cfg_structures_for_adf.size() == 0) {
      logger.debug("The action definition asks for no structure of a cell");
      return false;
    }
    for (const ran_cfg_structure_for_adf_s& requested : entry.list_of_cell_level_ran_cfg_structures_for_adf) {
      const std::string* name = find_e2sm_ccc_name(cfg_structure_names, requested.ran_cfg_structure_name.to_string());
      if (name == nullptr) {
        logger.debug("{} is not a cell-level structure of the E2 node", requested.ran_cfg_structure_name.to_string());
        return false;
      }
      // Reporting the instances that changed needs the values of the previous report, which the service does not keep.
      if (requested.report_type.value != ran_cfg_structure_for_adf_s::report_type_opts::all) {
        logger.debug("Only the report type all is supported for {}", *name);
        return false;
      }
      const std::vector<std::string> attribute_names = cfg_provider->get_supported_attribute_names(*name);
      for (const attribute_name_s& attribute : requested.list_of_attributes) {
        if (find_e2sm_ccc_name(attribute_names, attribute.attribute_name.to_string()) == nullptr) {
          logger.debug(
              "{} is not an attribute of {} that the E2 node fills", attribute.attribute_name.to_string(), *name);
          return false;
        }
      }
    }
  }
  return true;
}

e2sm_handler& e2sm_ccc_impl::get_e2sm_packer()
{
  return e2sm_packer;
}

std::unique_ptr<e2sm_report_service> e2sm_ccc_impl::get_e2sm_report_service(const ocudu::byte_buffer& action_definition)
{
  if (cfg_provider == nullptr) {
    logger.debug("Failed to create the REPORT service. Cause: no provider of RAN Configuration Structures");
    return nullptr;
  }
  e2sm_action_definition action_def = e2sm_packer.handle_packed_e2sm_action_definition(action_definition);
  if (action_def.service_model != e2sm_service_model_t::CCC) {
    logger.info("Failed to create the REPORT service. Cause: the action definition does not decode");
    return nullptr;
  }
  auto& definition = std::get<ric_action_definition_s>(action_def.action_definition);
  if (is_node_level_report(definition)) {
    if (not can_report_node(definition)) {
      logger.info("Failed to create the REPORT service. Cause: the E2 node does not hold what the action asks for");
      return nullptr;
    }
    return std::make_unique<e2sm_ccc_report_service_style1>(
        std::move(definition.action_definition_format.action_definition_format1()), *cfg_provider);
  }
  if (not is_cell_level_report(definition)) {
    logger.info("REPORT Service Style {} is not supported", definition.ric_style_type);
    return nullptr;
  }
  return std::make_unique<e2sm_ccc_report_service_style2>(
      std::move(definition.action_definition_format.action_definition_format2()), *cfg_provider);
}

void e2sm_ccc_impl::set_report_source(e2sm_ccc_report_source source)
{
  if (source.e2_exec == nullptr) {
    return;
  }
  // A core that reports no change gives no change of O-RRMPolicyRatio to report.
  if (source.slice_policy != nullptr and
      (not source.slice_policy->reports_changes() or source.slice_policy->cells().empty())) {
    source.slice_policy.reset();
  }
  source.cfg_provider = cfg_provider;
  if (source.slice_policy != nullptr or source.cfg_provider != nullptr) {
    report_source = std::move(source);
  }
}

std::vector<ran_functions::slice_policy_cell> e2sm_ccc_impl::core_cells() const
{
  if (not report_source.has_value() or report_source->slice_policy == nullptr) {
    return {};
  }
  return report_source->slice_policy->cells();
}

void e2sm_ccc_impl::set_ran_function_update_notifier(e2sm_ran_function_update_notifier* notifier)
{
  if (cfg_provider == nullptr) {
    return;
  }
  if (definition_listener_id != 0) {
    cfg_provider->remove_definition_change_listener(definition_listener_id);
    definition_listener_id = 0;
  }
  if (notifier == nullptr) {
    return;
  }
  // A change of the cells of the provider changes the definition, which a RIC Service Update gives to the RIC of this
  // agent. The agent of every other RIC that is offered the function has its own receiver.
  definition_listener_id = cfg_provider->add_definition_change_listener(
      [notifier]() { notifier->on_ran_function_definition_update(e2sm_ccc_asn1_packer::oid); });
}

/// Checks if an event trigger definition is of Format 3, the periodic trigger of Event Trigger Style 2.
static bool is_periodic_trigger(const byte_buffer& event_trigger_definition)
{
  return e2sm_ccc_event_trigger_format(event_trigger_definition) ==
         event_trigger_definition_format_c::types::event_trigger_definition_format3;
}

bool e2sm_ccc_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action,
                                     const ocudu::byte_buffer&            event_trigger_definition)
{
  // REPORT Service Style 2 upon Event Trigger Style 2, periodic: the structures of the provider.
  if (is_periodic_trigger(event_trigger_definition)) {
    if (cfg_provider == nullptr) {
      logger.info("E2SM-CCC: action {} not admitted: no provider of the periodic reports", ric_action.ric_action_id);
      return false;
    }
    return action_supported(ric_action);
  }
  // REPORT Service Style 2 upon Event Trigger Style 1, upon change: the changes of the slice policy core.
  if (not report_source.has_value() or ric_action.ric_action_type != ric_action_type_e::report or
      ric_action.ric_action_definition.size() == 0) {
    logger.info("E2SM-CCC: action {} not admitted: the function serves REPORT actions with an action definition only",
                ric_action.ric_action_id);
    return false;
  }
  auto action_definition =
      byte_buffer::create(ric_action.ric_action_definition.begin(), ric_action.ric_action_definition.end());
  if (not action_definition.has_value()) {
    return false;
  }
  std::string detail;
  if (not read_change_request(action_definition.value(), event_trigger_definition, detail).has_value()) {
    logger.info("E2SM-CCC: action {} not admitted: {}", ric_action.ric_action_id, detail);
    return false;
  }
  return true;
}

std::optional<e2sm_ccc_report_request> e2sm_ccc_impl::read_change_request(const byte_buffer& action_definition,
                                                                          const byte_buffer& event_trigger_definition,
                                                                          std::string&       detail) const
{
  const std::vector<ran_functions::slice_policy_cell> cells = core_cells();
  e2sm_ccc_cfg_provider* provider = report_source.has_value() ? report_source->cfg_provider : nullptr;
  auto                   triggers = e2sm_ccc_read_event_trigger(event_trigger_definition, cells, detail, provider);
  if (not triggers.has_value()) {
    return std::nullopt;
  }
  auto actions = e2sm_ccc_read_action_definition(action_definition, cells, detail, provider);
  if (not actions.has_value()) {
    return std::nullopt;
  }
  // Event trigger format 1 and REPORT style 1 are node level, format 2 and REPORT style 2 cell level, as per
  // O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 7.4.
  const bool node_level = triggers->front().node_level;
  if (actions->front().node_level != node_level) {
    detail = "the event trigger and the action definition are not of the same level (node or cell)";
    return std::nullopt;
  }
  // Changes of O-RRMPolicyRatio come from the slice policy core.
  e2sm_ccc_report_request request;
  request.triggers   = std::move(*triggers);
  request.actions    = std::move(*actions);
  request.node_level = node_level;
  if (request.names_rrm_policy_ratio() and (not report_source.has_value() or report_source->slice_policy == nullptr)) {
    detail = "the DU reports no change of O-RRMPolicyRatio: its slice policy core reports none";
    return std::nullopt;
  }
  return request;
}

std::unique_ptr<e2sm_report_service>
e2sm_ccc_impl::get_e2sm_report_service(const ocudu::byte_buffer& action_definition,
                                       const ocudu::byte_buffer& event_trigger_definition)
{
  if (is_periodic_trigger(event_trigger_definition)) {
    return get_e2sm_report_service(action_definition);
  }
  if (not report_source.has_value()) {
    return nullptr;
  }
  std::string                            detail;
  std::optional<e2sm_ccc_report_request> request =
      read_change_request(action_definition, event_trigger_definition, detail);
  if (not request.has_value()) {
    logger.info("E2SM-CCC: REPORT action refused: {}", detail);
    return nullptr;
  }
  return create_e2sm_ccc_report_service(*report_source, std::move(*request), logger);
}

bool e2sm_ccc_impl::add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service)
{
  if (control_service == nullptr) {
    return false;
  }
  // Only 2 control service styles are defined.
  if (control_service->get_style_type() == 0 or control_service->get_style_type() > 2) {
    return false;
  }
  control_services.emplace(control_service->get_style_type(), std::move(control_service));
  return true;
}

e2sm_control_service* e2sm_ccc_impl::get_e2sm_control_service(const e2sm_ric_control_request& request)
{
  // A request that failed to unpack carries the header of another service model, and holds no style to select by.
  const auto* ctrl_hdr = std::get_if<ric_ctrl_hdr_s>(&request.request_ctrl_hdr);
  if (ctrl_hdr == nullptr) {
    return nullptr;
  }
  int64_t ric_style_type = ctrl_hdr->ctrl_hdr_format.ctrl_hdr_format1().ric_style_type;

  if (control_services.find(ric_style_type) != control_services.end()) {
    return control_services.at(ric_style_type).get();
  }
  return nullptr;
}
