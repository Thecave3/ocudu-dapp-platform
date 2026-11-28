// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/async/async_task.h"
#include "ocudu/support/timers.h"
#include <array>
#include <vector>

namespace ocudu {

/// \brief Executes a slice policy request for a RIC Control procedure and waits for its outcome.
///
/// The task runs on the E2 executor. While the scheduler has not answered it collects the outcomes of the core at
/// every tick of the timers, so that the answer leaves within a tick of the application.
async_task<ran_functions::slice_policy_outcome>
e2sm_execute_slice_policy(std::shared_ptr<ran_functions::slice_policy_service> service,
                          ran_functions::slice_policy_request                  request,
                          timer_factory                                        timers);

/// Returns the request with the origin of the Near-RT RIC that sent a RIC Control Request.
ran_functions::slice_policy_request with_e2_origin(ran_functions::slice_policy_request request,
                                                   const e2sm_ric_control_request&     ric_request);

/// Returns the response with the text of the outcome for the audit log: the limits of other origins it replaced.
e2sm_ric_control_response with_slice_policy_detail(e2sm_ric_control_response                  response,
                                                   const ran_functions::slice_policy_outcome& outcome);

/// Returns the response with the texts of the outcomes of the cells of a request for the audit log.
e2sm_ric_control_response with_slice_policy_detail(e2sm_ric_control_response                               response,
                                                   const std::vector<ran_functions::slice_policy_outcome>& outcomes);

/// Converts nanoseconds since the Unix epoch into the 64-bit timestamp format of RFC 5905, Section 6.
std::array<uint8_t, 8> e2sm_ntp_timestamp(uint64_t utc_ns);

} // namespace ocudu
