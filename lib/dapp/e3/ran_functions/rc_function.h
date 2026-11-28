// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include <memory>

namespace ocudu::dapp::e3 {

/// \brief Creates RAN function 15, E3SM-RC: the slice-level PRB quota of E2SM-RC as a slot-targeted E3 control.
///
/// The control goes through the slot mailbox of the cell, the one path of every slice allocation.
/// Creates the E3SM-RC function, served under the given identifier.
std::shared_ptr<e3_ran_function> create_rc_function(std::shared_ptr<slot_control_plane> slot_control,
                                                    const e3ap_rc_control_config&       config,
                                                    uint16_t ran_function_id = e3ap_ran_function_rc);

} // namespace ocudu::dapp::e3
