// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/async/async_task.h"
#include "ocudu/support/timers.h"
#include <array>

namespace ocudu {

/// \brief Executes a slice policy request for a RIC Control procedure and waits for its outcome.
///
/// The task runs on the E2 executor. While the scheduler has not answered it collects the outcomes of the core at
/// every tick of the timers, so that the answer leaves within a tick of the application.
async_task<ran_functions::slice_policy_outcome>
e2sm_execute_slice_policy(std::shared_ptr<ran_functions::slice_policy_service> service,
                          ran_functions::slice_policy_request                  request,
                          timer_factory                                        timers);

/// Converts nanoseconds since the Unix epoch into the 64-bit timestamp format of RFC 5905, Section 6.
std::array<uint8_t, 8> e2sm_ntp_timestamp(uint64_t utc_ns);

} // namespace ocudu
