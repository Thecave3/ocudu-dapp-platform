// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2_agent_dependencies.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"

namespace ocudu {

/// \brief Adds the E2SM-DAPP service model to the modules of an E2 agent, if the configuration enables it.
///
/// The service model needs the E3 side of the node. Without one, it is not added and \c cfg.e2sm_dapp_enabled is
/// cleared, so that the E2 agent does not announce a RAN function it does not serve.
void add_e2sm_dapp_module(e2_agent_dependencies&               dependencies,
                          e2ap_config&                         cfg,
                          std::shared_ptr<e2sm_dapp_e3_bridge> bridge);

} // namespace ocudu
