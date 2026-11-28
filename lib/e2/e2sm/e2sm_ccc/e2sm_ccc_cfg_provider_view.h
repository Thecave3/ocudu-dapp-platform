// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include <memory>

namespace ocudu {

/// \brief Returns a view of the RAN Configuration Structures of a provider that holds O-RRMPolicyRatio alone.
///
/// It is the provider of the E2SM-CCC function of a Near-RT RIC that is offered no cell-level structures while the node
/// holds them for another RIC (\c e2ap_ric_offer::e2sm_ccc_cell_structures). The view states the cells of the provider
/// and their O-RRMPolicyRatio, no other structure, and no change but those of the definition.
/// \param[in] base Provider of the node, which outlives the view.
std::unique_ptr<e2sm_ccc_cfg_provider> create_e2sm_ccc_rrm_policy_ratio_view(e2sm_ccc_cfg_provider& base);

} // namespace ocudu
