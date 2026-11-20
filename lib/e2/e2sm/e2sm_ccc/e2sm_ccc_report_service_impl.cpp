// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_report_service_impl.h"
#include "e2sm_ccc_utils.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

/// Maximum number of cells of an indication message, and of structures of a cell, that the codec writes.
static constexpr uint32_t max_nof_list_items = 64;

namespace {

/// Indication message under construction.
struct cell_level_ind_msg {
  /// Message.
  ric_ind_msg_s msg;
  /// Entry of the action definition of each structure of the message, by cell and in the order of the message.
  std::vector<std::vector<const ran_cfg_structure_for_adf_s*>> requested;
};

} // namespace

/// Returns the current UTC time as a 64-bit NTP timestamp, as per IETF RFC 5905, Section 6.
static uint64_t get_ntp_timestamp()
{
  // Seconds from the NTP epoch, 1900, to the Unix epoch, 1970.
  constexpr uint64_t ntp_epoch_offset = 2208988800ULL;

  const auto     since_epoch  = std::chrono::system_clock::now().time_since_epoch();
  const uint64_t seconds      = std::chrono::duration_cast<std::chrono::seconds>(since_epoch).count();
  const uint64_t microseconds = std::chrono::duration_cast<std::chrono::microseconds>(since_epoch).count() % 1000000;
  // The fraction counts units of 2^-32 seconds.
  const uint64_t fraction = (microseconds << 32U) / 1000000;
  return ((seconds + ntp_epoch_offset) << 32U) | fraction;
}

/// Returns the bytes of a JSON document, or an empty buffer if they cannot be allocated.
static byte_buffer json_to_byte_buffer(const nlohmann::ordered_json& json)
{
  const std::string     str = json.dump();
  expected<byte_buffer> buffer =
      byte_buffer::create(span<const uint8_t>(reinterpret_cast<const uint8_t*>(str.data()), str.size()));
  if (not buffer.has_value()) {
    ocudulog::fetch_basic_logger("E2SM-CCC").warning("Failed to allocate an E2SM-CCC indication");
    return {};
  }
  return std::move(buffer.value());
}

/// Appends to a message the instances of a structure that an entry of the action definition asks for in a cell.
static void collect_cfg_structure(cell_level_ind_msg&                out,
                                  e2sm_ccc_cfg_provider&             cfg_provider,
                                  ocudulog::basic_logger&            logger,
                                  const cell_global_id_c&            cell,
                                  const ran_cfg_structure_for_adf_s& requested)
{
  // The provider knows a structure by the name of its table, which the action may spell with another case.
  const std::vector<std::string> names = cfg_provider.get_supported_cfg_structure_names(e2sm_ccc_cfg_level::cell);
  const std::string*             name  = find_e2sm_ccc_name(names, requested.ran_cfg_structure_name.to_string());
  std::vector<e2sm_ccc_ran_cfg_structure_c> values;
  if (name == nullptr or not cfg_provider.get_cell_cfg_structures(cell, *name, values)) {
    return;
  }

  list_of_cells_reported_l& cells    = out.msg.ind_msg_format.ind_msg_format2().list_of_cells_reported;
  uint32_t                  cell_idx = 0;
  while (cell_idx != cells.size() and not is_same_nr_cell(cells[cell_idx].cell_global_id, cell)) {
    ++cell_idx;
  }
  if (cell_idx == cells.size()) {
    if (cells.size() == max_nof_list_items) {
      logger.warning("Discarded a cell of an E2SM-CCC indication. Cause: the message holds {} cells",
                     max_nof_list_items);
      return;
    }
    cell_reported_s reported_cell;
    reported_cell.cell_global_id = cell;
    cells.push_back(reported_cell);
    out.requested.emplace_back();
  }

  list_of_cfgs_reported_l& reported = cells[cell_idx].list_of_cfg_structures_reported;
  for (const e2sm_ccc_ran_cfg_structure_c& value : values) {
    if (reported.size() == max_nof_list_items) {
      logger.warning("Discarded a structure of an E2SM-CCC indication. Cause: the cell holds {} structures",
                     max_nof_list_items);
      return;
    }
    cfg_structure_s cfg_structure;
    // A periodic report carries no change, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.4.2.
    cfg_structure.change_type.value = cfg_structure_s::change_type_opts::none;
    cfg_structure.ran_cfg_structure_name.from_string(*name);
    cfg_structure.values_of_attributes.ran_cfg_structure = value;
    reported.push_back(cfg_structure);
    out.requested[cell_idx].push_back(&requested);
  }
}

/// Removes from the JSON of a structure the attributes that an entry of the action definition does not list.
static void keep_requested_attributes(nlohmann::ordered_json& values, const ran_cfg_structure_for_adf_s& requested)
{
  // An entry that lists no attribute asks for all of them, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.1.2.
  if (requested.list_of_attributes.size() == 0 or not values.is_object()) {
    return;
  }
  for (auto it = values.begin(); it != values.end();) {
    const std::string& key    = it.key();
    const bool         listed = std::any_of(requested.list_of_attributes.begin(),
                                    requested.list_of_attributes.end(),
                                    [&key](const attribute_name_s& attribute) {
                                      return is_same_e2sm_ccc_name(attribute.attribute_name.to_string(), key);
                                    });
    it                        = listed ? std::next(it) : values.erase(it);
  }
}

e2sm_ccc_report_service_style2::e2sm_ccc_report_service_style2(e2sm_ccc_action_definition_format2_s action_def_,
                                                               e2sm_ccc_cfg_provider&               cfg_provider_) :
  logger(ocudulog::fetch_basic_logger("E2SM-CCC")), action_def(std::move(action_def_)), cfg_provider(cfg_provider_)
{
}

bool e2sm_ccc_report_service_style2::collect_measurements()
{
  ind_msg_bytes.clear();
  event_time = get_ntp_timestamp();

  cell_level_ind_msg out;
  out.msg.ind_msg_format.set_ind_msg_format2();
  for (const cell_cfg_to_be_reported_for_adf_s& entry : action_def.list_of_cell_cfgs_to_be_reported_for_adf) {
    // An entry without a cell asks for the structures of every cell of the E2 node, as per
    // O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.2.2.
    const std::vector<cell_global_id_c> cells =
        entry.cell_global_id_present ? std::vector<cell_global_id_c>{entry.cell_global_id} : cfg_provider.get_cells();
    for (const cell_global_id_c& cell : cells) {
      for (const ran_cfg_structure_for_adf_s& requested : entry.list_of_cell_level_ran_cfg_structures_for_adf) {
        collect_cfg_structure(out, cfg_provider, logger, cell, requested);
      }
    }
  }
  // The message holds at least one cell, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.4.2.
  if (out.msg.ind_msg_format.ind_msg_format2().list_of_cells_reported.size() == 0) {
    return true;
  }

  nlohmann::ordered_json json;
  if (not asn1::openapi::to_json(json, out.msg)) {
    logger.error("Failed to pack the E2SM-CCC RIC Indication Message");
    return false;
  }
  // The structures hold every attribute that the DU fills, and the codec writes only whole messages, so the service
  // removes from the JSON of the message the attributes that the action does not list.
  nlohmann::ordered_json& cells_json = json["indicationMessageFormat"]["listOfCellsReported"];
  for (size_t i = 0, e = std::min<size_t>(cells_json.size(), out.requested.size()); i != e; ++i) {
    nlohmann::ordered_json& structures_json = cells_json[i]["listOfConfigurationStructuresReported"];
    for (size_t j = 0, f = std::min<size_t>(structures_json.size(), out.requested[i].size()); j != f; ++j) {
      keep_requested_attributes(structures_json[j]["valuesOfAttributes"]["ranConfigurationStructure"],
                                *out.requested[i][j]);
    }
  }
  ind_msg_bytes = json_to_byte_buffer(json);
  return not ind_msg_bytes.empty();
}

bool e2sm_ccc_report_service_style2::is_ind_msg_ready()
{
  return not ind_msg_bytes.empty();
}

byte_buffer e2sm_ccc_report_service_style2::get_indication_message()
{
  byte_buffer bytes = std::move(ind_msg_bytes);
  ind_msg_bytes.clear();
  return bytes;
}

byte_buffer e2sm_ccc_report_service_style2::get_indication_header()
{
  ric_ind_hdr_s               hdr;
  e2sm_ccc_ind_hdr_format1_s& format1 = hdr.ind_hdr_format.ind_hdr_format1();
  // The packer decodes Event Trigger Style 2, Periodic, only, so every report is periodic.
  format1.ind_reason.value = e2sm_ccc_ind_hdr_format1_s::ind_reason_opts::periodic;
  format1.event_time.from_number(event_time);

  nlohmann::ordered_json json;
  if (not asn1::openapi::to_json(json, hdr)) {
    logger.error("Failed to pack the E2SM-CCC RIC Indication Header");
    return {};
  }
  return json_to_byte_buffer(json);
}

e2sm_ccc_report_service_style1::e2sm_ccc_report_service_style1(e2sm_ccc_action_definition_format1_s action_def_,
                                                               e2sm_ccc_cfg_provider&               cfg_provider_) :
  logger(ocudulog::fetch_basic_logger("E2SM-CCC")), action_def(std::move(action_def_)), cfg_provider(cfg_provider_)
{
}

bool e2sm_ccc_report_service_style1::collect_measurements()
{
  ind_msg_bytes.clear();
  event_time = get_ntp_timestamp();

  ric_ind_msg_s                                  msg;
  list_of_cfgs_reported_l&                       reported = msg.ind_msg_format.set_ind_msg_format1().list_of_cfg_structures_reported;
  std::vector<const ran_cfg_structure_for_adf_s*> requested;
  const std::vector<std::string> names = cfg_provider.get_supported_cfg_structure_names(e2sm_ccc_cfg_level::node);
  for (const ran_cfg_structure_for_adf_s& entry : action_def.list_of_node_level_ran_cfg_structures_for_adf) {
    const std::string*                        name = find_e2sm_ccc_name(names, entry.ran_cfg_structure_name.to_string());
    std::vector<e2sm_ccc_ran_cfg_structure_c> values;
    if (name == nullptr or not cfg_provider.get_node_cfg_structures(*name, values)) {
      continue;
    }
    for (const e2sm_ccc_ran_cfg_structure_c& value : values) {
      if (reported.size() == max_nof_list_items) {
        break;
      }
      cfg_structure_s cfg_structure;
      // A periodic report carries no change, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.4.1.
      cfg_structure.change_type.value = cfg_structure_s::change_type_opts::none;
      cfg_structure.ran_cfg_structure_name.from_string(*name);
      cfg_structure.values_of_attributes.ran_cfg_structure = value;
      reported.push_back(cfg_structure);
      requested.push_back(&entry);
    }
  }
  // The message holds at least one structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.4.1.
  if (reported.size() == 0) {
    return true;
  }
  nlohmann::ordered_json json;
  if (not asn1::openapi::to_json(json, msg)) {
    logger.error("Failed to pack the E2SM-CCC RIC Indication Message");
    return false;
  }
  nlohmann::ordered_json& structures_json = json["indicationMessageFormat"]["listOfConfigurationStructuresReported"];
  for (size_t i = 0, e = std::min<size_t>(structures_json.size(), requested.size()); i != e; ++i) {
    keep_requested_attributes(structures_json[i]["valuesOfAttributes"]["ranConfigurationStructure"], *requested[i]);
  }
  ind_msg_bytes = json_to_byte_buffer(json);
  return not ind_msg_bytes.empty();
}

bool e2sm_ccc_report_service_style1::is_ind_msg_ready()
{
  return not ind_msg_bytes.empty();
}

byte_buffer e2sm_ccc_report_service_style1::get_indication_message()
{
  byte_buffer bytes = std::move(ind_msg_bytes);
  ind_msg_bytes.clear();
  return bytes;
}

byte_buffer e2sm_ccc_report_service_style1::get_indication_header()
{
  ric_ind_hdr_s               hdr;
  e2sm_ccc_ind_hdr_format1_s& format1 = hdr.ind_hdr_format.ind_hdr_format1();
  format1.ind_reason.value            = e2sm_ccc_ind_hdr_format1_s::ind_reason_opts::periodic;
  format1.event_time.from_number(event_time);
  nlohmann::ordered_json json;
  if (not asn1::openapi::to_json(json, hdr)) {
    logger.error("Failed to pack the E2SM-CCC RIC Indication Header");
    return {};
  }
  return json_to_byte_buffer(json);
}
