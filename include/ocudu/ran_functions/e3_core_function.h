// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include <memory>

namespace ocudu {
namespace ran_functions {

/// Parameters of the E3 adapter of a RAN function core.
struct e3_core_function_config {
  /// Identifier under which the E3 agent serves the function.
  uint16_t ran_function_id = 0;
  /// Name under which the E3 agent advertises the function.
  std::string                        ran_function_name;
  std::shared_ptr<ran_function_core> core;
  /// [Implementation-defined] Indications that a subscription holds between two turns of the E3 agent.
  uint32_t queue_indications = 256;
  /// [Implementation-defined] Time that the core has to report the outcome of a control after its target slot.
  std::chrono::milliseconds outcome_grace{2000};
};

/// \brief Creates the E3 adapter of a RAN function core.
///
/// The function advertises the version, the object identifier and the encoded definition of the core. Its telemetry
/// identifiers are the RIC Style Types of the REPORT services of the core and its control identifiers those of the
/// CONTROL services. A dApp exchanges the octets that an xApp exchanges over E2:
/// - \c subscriptionData is <tt>SEQUENCE { eventTrigger OCTET STRING, actionDefinition OCTET STRING, ... }</tt>;
/// - \c protocolData is <tt>SEQUENCE { indicationHeader OCTET STRING, indicationMessage OCTET STRING, ... }</tt>;
/// - \c actionData of a control is <tt>SEQUENCE { controlHeader OCTET STRING, controlMessage OCTET STRING, ... }</tt>
///   and the control outcome is the one of the service model.
/// \return The function, or nullptr when the core serves no REPORT and no CONTROL service.
std::shared_ptr<dapp::e3::e3_ran_function> create_e3_core_function(e3_core_function_config config);

} // namespace ran_functions
} // namespace ocudu
