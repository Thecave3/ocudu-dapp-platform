// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/phy/upper/diagnostics/phy_diagnostics.h"
#include <memory>
#include <string>

namespace ocudu {

/// Creates a diagnostic sink from a runtime-loaded plugin.
std::shared_ptr<phy_diagnostic_sink> create_diagnostic_plugin_sink(const std::string& endpoint);

} // namespace ocudu
