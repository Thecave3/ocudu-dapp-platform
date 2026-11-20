// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/ran_functions/llc/llc_service.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include <memory>

namespace ocudu {
namespace ran_functions {

/// \brief Presents the Lower Layers Control core through the common interface of the RAN function cores.
///
/// The wrapper adds nothing to the service: it renames the types. The REPORT services, the octets and the grouping
/// of identical subscriptions are those of \c llc::llc_service.
/// \return The core, or nullptr when the service is null.
std::shared_ptr<ran_function_core> create_llc_function_core(std::shared_ptr<llc::llc_service> service);

} // namespace ran_functions
} // namespace ocudu
