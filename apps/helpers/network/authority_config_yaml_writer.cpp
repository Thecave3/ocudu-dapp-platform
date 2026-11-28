// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "authority_config_yaml_writer.h"

using namespace ocudu;
using namespace ocudu::ran_functions;

void ocudu::fill_authority_config_in_yaml_schema(YAML::Node node, const authority_config& config)
{
  for (const auto& role : config.roles) {
    YAML::Node item;
    item["name"]          = role.name;
    item["operator"]      = role.operator_role;
    item["all_functions"] = role.all_functions;
    item["by_reference"]  = role.by_reference;
    for (const auto& scope : role.functions) {
      YAML::Node function;
      if (scope.ran_function != 0) {
        function["ran_function"] = scope.ran_function;
      }
      if (not scope.ran_function_name.empty()) {
        function["ran_function_name"] = scope.ran_function_name;
      }
      function["all_telemetry"] = scope.all_telemetry;
      function["all_controls"]  = scope.all_controls;
      for (uint16_t id : scope.telemetry) {
        function["telemetry"].push_back(id);
      }
      for (uint16_t id : scope.controls) {
        function["controls"].push_back(id);
      }
      item["functions"].push_back(function);
    }
    node["roles"].push_back(item);
  }
  for (const auto& binding : config.bindings) {
    YAML::Node item;
    item["role"] = binding.role;
    if (binding.interface) {
      item["interface"] = to_string(*binding.interface);
    }
    if (not binding.common_name.empty()) {
      item["common_name"] = binding.common_name;
    }
    if (not binding.subject.empty()) {
      item["subject"] = binding.subject;
    }
    if (not binding.alt_name.empty()) {
      item["alt_name"] = binding.alt_name;
    }
    if (binding.uid) {
      item["uid"] = *binding.uid;
    }
    if (not binding.address.empty()) {
      item["address"] = binding.address;
    }
    if (binding.data_channel_uid) {
      item["data_channel_uid"] = *binding.data_channel_uid;
    }
    node["bindings"].push_back(item);
  }
  if (not config.default_role.empty()) {
    node["default_role"] = config.default_role;
  }
}
