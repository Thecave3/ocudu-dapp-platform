// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "CLI/CLI11.hpp"

namespace ocudu {

namespace ran_functions {
struct authority_config;
} // namespace ran_functions

/// \brief Adds the roles and bindings of the authority model of E2 and E3 (\c roles, \c bindings, \c default_role).
///
/// Options are added flat, at the level of the caller's other options.
void configure_cli11_authority_args(CLI::App& app, ran_functions::authority_config& config);

} // namespace ocudu
