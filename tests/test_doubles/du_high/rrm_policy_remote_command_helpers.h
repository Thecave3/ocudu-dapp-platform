// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/expected.h"
#include "ocudu/ran/plmn_identity.h"
#include <memory>

namespace ocudu {
struct s_nssai_t;

namespace ran_functions {
class slice_policy_service;
} // namespace ran_functions

namespace test_helpers {

/// \brief Builds an RRM policy ratio remote-command request and executes it against the given slice policy core.
///
/// The call returns once the scheduler applied the ratios, thus the scheduler has to run meanwhile.
error_type<std::string> apply_rrm_policy_reconfiguration(std::shared_ptr<ran_functions::slice_policy_service> service,
                                                         plmn_identity                                        plmn_id,
                                                         s_nssai_t                                            s_nssai,
                                                         unsigned                                             min_rbs,
                                                         unsigned                                             max_rbs);

} // namespace test_helpers
} // namespace ocudu
