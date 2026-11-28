// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ran_functions/authority.h"
#include <yaml-cpp/yaml.h>

namespace ocudu {

/// Writes the roles and bindings of an authority configuration into a node, as \c configure_cli11_authority_args reads
/// them.
void fill_authority_config_in_yaml_schema(YAML::Node node, const ran_functions::authority_config& config);

} // namespace ocudu
