// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_utils.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include <algorithm>
#include <cctype>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

bool ocudu::is_same_e2sm_ccc_name(std::string_view lhs, std::string_view rhs)
{
  // The tables of O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.8, and its JSON schema, Section 9.4, spell some names
  // with a different case, as nRPCI and nrPci.
  return lhs.size() == rhs.size() and std::equal(lhs.begin(), lhs.end(), rhs.begin(), [](char l, char r) {
           return std::tolower(static_cast<unsigned char>(l)) == std::tolower(static_cast<unsigned char>(r));
         });
}

const std::string* ocudu::find_e2sm_ccc_name(const std::vector<std::string>& names, std::string_view name)
{
  const auto it = std::find_if(
      names.begin(), names.end(), [name](const std::string& held) { return is_same_e2sm_ccc_name(held, name); });
  return it != names.end() ? &*it : nullptr;
}

bool ocudu::is_same_nr_cell(const cell_global_id_c& lhs, const cell_global_id_c& rhs)
{
  if (lhs.type() != cell_global_id_c::types::nr_cgi or rhs.type() != cell_global_id_c::types::nr_cgi) {
    return false;
  }
  const nr_cgi_s& lhs_cgi = lhs.nr_cgi();
  const nr_cgi_s& rhs_cgi = rhs.nr_cgi();
  return lhs_cgi.plmn_id.mcc.to_string() == rhs_cgi.plmn_id.mcc.to_string() and
         lhs_cgi.plmn_id.mnc.to_string() == rhs_cgi.plmn_id.mnc.to_string() and
         lhs_cgi.nr_cell_id.to_number() == rhs_cgi.nr_cell_id.to_number();
}

std::optional<nlohmann::ordered_json> ocudu::e2sm_ccc_values_to_json(std::string_view                    name,
                                                                     const e2sm_ccc_ran_cfg_structure_c& values)
{
  ric_ind_msg_s   msg;
  cfg_structure_s item;
  item.change_type.value = cfg_structure_s::change_type_opts::none;
  item.ran_cfg_structure_name.from_string(std::string(name));
  item.values_of_attributes.ran_cfg_structure = values;
  msg.ind_msg_format.set_ind_msg_format1().list_of_cfg_structures_reported.push_back(item);
  nlohmann::ordered_json json;
  if (not asn1::openapi::to_json(json, msg)) {
    return std::nullopt;
  }
  return json["indicationMessageFormat"]["listOfConfigurationStructuresReported"][0]["valuesOfAttributes"]
             ["ranConfigurationStructure"];
}

std::vector<std::string> ocudu::e2sm_ccc_changed_attributes(const nlohmann::ordered_json& before,
                                                            const nlohmann::ordered_json& after)
{
  std::vector<std::string> names;
  for (auto it = after.begin(); it != after.end(); ++it) {
    if (not before.contains(it.key()) or before.at(it.key()) != it.value()) {
      names.push_back(it.key());
    }
  }
  for (auto it = before.begin(); it != before.end(); ++it) {
    if (not after.contains(it.key())) {
      names.push_back(it.key());
    }
  }
  return names;
}

void ocudu::e2sm_ccc_keep_attributes(nlohmann::ordered_json& values, const std::vector<std::string>& names)
{
  if (names.empty() or not values.is_object()) {
    return;
  }
  for (auto it = values.begin(); it != values.end();) {
    it = find_e2sm_ccc_name(names, it.key()) != nullptr ? std::next(it) : values.erase(it);
  }
}
