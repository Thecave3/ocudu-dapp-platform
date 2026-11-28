// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "dapp_service.h"
#include <yaml-cpp/yaml.h>

namespace ocudu::app_services {

/// Writes only operator-controlled fields; DU topology is always derived at construction.
void fill_dapp_service_config_in_yaml_schema(YAML::Node& node, const std::optional<dapp_service_config>& config);

} // namespace ocudu::app_services
