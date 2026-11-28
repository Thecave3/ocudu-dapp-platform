// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2_agent_dependencies.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include "ocudu/support/executors/task_executor.h"
#include <optional>
#include <vector>

namespace ocudu {

/// \brief Creates the E2 adapter of a RAN function core: the E2 service model module of an E2 agent.
///
/// The module announces the short name, the object identifier and the encoded definition of the core. It hands the
/// core the octets of the RIC Event Trigger Definition and of the RIC Action Definition of a REPORT action, sends each
/// report of the core as a RIC Indication from the E2 executor, and hands the core the octets of the RIC Control
/// Header and Message of a RIC Control Request.
/// \param[in] ran_function_id Identifier under which the E2 node announces the function.
/// \param[in] core            Core of the function, which may also serve other adapters.
/// \param[in] e2_exec         Executor of the E2 agent.
/// \param[in] logger          Logger of the service model.
/// \param[in] announced_definition Encoded definition that the agent announces instead of the one of the core, for a
/// Near-RT RIC that is to see less of the function. The revision is that of the core.
e2sm_module create_e2sm_core_module(uint16_t                                          ran_function_id,
                                    std::shared_ptr<ran_functions::ran_function_core> core,
                                    task_executor&                                    e2_exec,
                                    ocudulog::basic_logger&                           logger,
                                    std::optional<std::vector<uint8_t>> announced_definition = std::nullopt);

/// \brief Creates the report service of one REPORT action of a RAN function core, for an E2 service model that serves
/// other services itself.
///
/// The service subscribes to the core when the action starts and sends each report as a RIC Indication from the E2
/// executor, as the module of \c create_e2sm_core_module does.
std::unique_ptr<e2sm_report_service>
create_e2sm_core_report_service(ocudulog::basic_logger&                           logger,
                                std::shared_ptr<ran_functions::ran_function_core> core,
                                task_executor&                                    e2_exec,
                                const byte_buffer&                                event_trigger_definition,
                                const byte_buffer&                                action_definition);

} // namespace ocudu
