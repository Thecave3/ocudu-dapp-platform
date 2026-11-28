// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_slice_policy.h"
#include "ocudu/support/async/async_timer.h"
#include <atomic>

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

/// Outcome that the completion of the core leaves for the task, from whichever thread collects it.
struct wait_state {
  slice_policy_outcome outcome;
  std::atomic<bool>    done{false};
};

} // namespace

async_task<slice_policy_outcome> ocudu::e2sm_execute_slice_policy(std::shared_ptr<slice_policy_service> service,
                                                                  slice_policy_request                  request,
                                                                  timer_factory                         timers)
{
  return launch_async(
      [service = std::move(service),
       request = std::move(request),
       timer   = timers.create_timer(),
       state   = std::make_shared<wait_state>()](coro_context<async_task<slice_policy_outcome>>& ctx) mutable {
        CORO_BEGIN(ctx);
        service->execute(request, [waiting = state](const slice_policy_outcome& outcome) {
          waiting->outcome = outcome;
          waiting->done.store(true, std::memory_order_release);
        });
        while (not state->done.load(std::memory_order_acquire)) {
          service->poll();
          if (state->done.load(std::memory_order_acquire)) {
            break;
          }
          CORO_AWAIT(async_wait_for(timer, std::chrono::milliseconds(1)));
        }
        // The completion wrote the outcome before it set the flag.
        CORO_RETURN(state->outcome);
      });
}

std::array<uint8_t, 8> ocudu::e2sm_ntp_timestamp(uint64_t utc_ns)
{
  // Seconds between the prime epoch of NTP and the Unix epoch.
  constexpr uint64_t ntp_unix_offset_s = 2208988800ULL;
  // The seconds are those of the NTP era of the instant: they wrap in 2036, as the format does.
  const uint32_t         seconds  = static_cast<uint32_t>(utc_ns / 1'000'000'000ULL + ntp_unix_offset_s);
  const uint32_t         fraction = static_cast<uint32_t>(((utc_ns % 1'000'000'000ULL) << 32U) / 1'000'000'000ULL);
  std::array<uint8_t, 8> stamp;
  for (unsigned i = 0; i != 4; ++i) {
    stamp[i]     = static_cast<uint8_t>(seconds >> (24U - 8U * i));
    stamp[4 + i] = static_cast<uint8_t>(fraction >> (24U - 8U * i));
  }
  return stamp;
}

ran_functions::slice_policy_request ocudu::with_e2_origin(ran_functions::slice_policy_request request,
                                                          const e2sm_ric_control_request&     ric_request)
{
  request.origin.interface = ran_functions::control_interface::e2;
  request.origin.peer      = ric_request.ric_index;
  return request;
}

e2sm_ric_control_response ocudu::with_slice_policy_detail(e2sm_ric_control_response                  response,
                                                          const ran_functions::slice_policy_outcome& outcome)
{
  std::string overrides = ran_functions::describe_overrides(outcome.overrides);
  if (not ran_functions::is_applied(outcome.status) and not outcome.detail.empty()) {
    response.detail = outcome.detail;
  } else if (not overrides.empty()) {
    response.detail = std::move(overrides);
  }
  return response;
}

e2sm_ric_control_response
ocudu::with_slice_policy_detail(e2sm_ric_control_response                               response,
                                const std::vector<ran_functions::slice_policy_outcome>& outcomes)
{
  std::string detail;
  for (const ran_functions::slice_policy_outcome& outcome : outcomes) {
    std::string text = with_slice_policy_detail(e2sm_ric_control_response{}, outcome).detail;
    if (not text.empty()) {
      detail += (detail.empty() ? "" : "; ") + text;
    }
  }
  response.detail = std::move(detail);
  return response;
}
