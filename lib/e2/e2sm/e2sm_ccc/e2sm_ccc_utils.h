// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "nlohmann/json.hpp"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ocudu {

/// Checks if two names of a RAN Configuration Structure or of an attribute are the same, regardless of case.
bool is_same_e2sm_ccc_name(std::string_view lhs, std::string_view rhs);

/// Returns the name of a list that is the same as a given name, or nullptr.
const std::string* find_e2sm_ccc_name(const std::vector<std::string>& names, std::string_view name);

/// Checks if two global IDs name the same NR cell.
bool is_same_nr_cell(const asn1::e2sm_ccc::cell_global_id_c& lhs, const asn1::e2sm_ccc::cell_global_id_c& rhs);

/// \brief Returns the JSON object of the values of a RAN Configuration Structure, or nothing if they do not encode.
///
/// The codec writes whole messages only, so the values are written within an indication message.
std::optional<nlohmann::ordered_json> e2sm_ccc_values_to_json(std::string_view                                    name,
                                                              const asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c& values);

/// Returns the names of the attributes whose values differ between two JSON objects of a structure.
std::vector<std::string> e2sm_ccc_changed_attributes(const nlohmann::ordered_json& before,
                                                     const nlohmann::ordered_json& after);

/// Removes from the JSON object of a structure the attributes that a list does not name. An empty list names all.
void e2sm_ccc_keep_attributes(nlohmann::ordered_json& values, const std::vector<std::string>& names);

} // namespace ocudu
