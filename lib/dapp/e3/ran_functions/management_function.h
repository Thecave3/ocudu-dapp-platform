// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include <memory>

namespace ocudu::dapp::e3 {

class management_service;

/// Creates RAN function 11: one control that carries a management request to the management service.
std::unique_ptr<e3_ran_function> create_management_function(management_service& management);

} // namespace ocudu::dapp::e3
