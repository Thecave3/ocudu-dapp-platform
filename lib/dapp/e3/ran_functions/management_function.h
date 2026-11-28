// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include <memory>

namespace ocudu::dapp::e3 {

class management_service;

/// Creates RAN function 11: one control that carries a management request to the management service.
/// Creates the management function, served under the given identifier.
std::unique_ptr<e3_ran_function> create_management_function(management_service& management,
                                                            uint16_t ran_function_id = e3ap_ran_function_management);

} // namespace ocudu::dapp::e3
