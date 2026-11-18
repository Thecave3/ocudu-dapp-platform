// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include <memory>

namespace ocudu {
namespace llc {

/// [Implementation-defined] Default identifier of the E3SM-LLC RAN function, from the registry of
/// docs/dapp/e3_alignment.md. A dApp finds the function by its name.
constexpr uint16_t e3sm_llc_ran_function_id = 13;
/// Name under which the E3 agent advertises the function.
constexpr const char* e3sm_llc_ran_function_name = "E3SM-LLC";

/// Parameters of the E3SM-LLC RAN function.
struct e3sm_llc_function_config {
  /// Identifier under which the function is served.
  uint16_t ran_function_id = e3sm_llc_ran_function_id;
  /// Core of the Lower Layers Control RAN function, shared with the E2 agent of the node.
  std::shared_ptr<llc_service> service;
  /// [Implementation-defined] Indications that a subscription holds between two turns of the E3 agent.
  uint32_t queue_indications = 256;
};

/// \brief Creates the E3SM-LLC RAN function: the E3 adapter of the Lower Layers Control core.
///
/// A dApp subscribes with the octets of an E2SM-LLC event trigger definition and action definition and receives the
/// octets of the E2SM-LLC indication header and message, as an xApp does over E2. The telemetry identifiers of the
/// function are the RIC Style Types of the REPORT styles that the core offers.
/// \return The function, or nullptr when the core offers no REPORT style.
std::shared_ptr<dapp::e3::e3_ran_function> create_e3sm_llc_function(e3sm_llc_function_config config);

} // namespace llc
} // namespace ocudu
