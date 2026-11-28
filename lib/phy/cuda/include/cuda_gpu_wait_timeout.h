// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <cuda_runtime.h>
#include <limits>
#include <sys/prctl.h>
#include <thread>

/// \brief Gets the longest a host thread waits for GPU work before treating it as failed.
///
/// A healthy wait lasts at most a few slots; reaching this bound means the GPU work is stuck, and the wait reports a
/// failure instead of blocking the thread for ever. Set it with OCUDU_CUDA_GPU_WAIT_TIMEOUT_US, in microseconds. The
/// upper PHY reads the same variable, with the same default, through phy_acceleration_gpu_wait_timeout().
inline std::chrono::microseconds ocudu_cuda_gpu_wait_timeout()
{
  static const std::chrono::microseconds timeout = []() {
    static constexpr unsigned long default_timeout_us = 100000;
    const char*                    value              = std::getenv("OCUDU_CUDA_GPU_WAIT_TIMEOUT_US");
    if ((value == nullptr) || (value[0] == '\0')) {
      return std::chrono::microseconds(default_timeout_us);
    }
    // Same rules as phy_acceleration_env_unsigned() in the upper PHY: a negative, malformed, out-of-range or zero value
    // selects the default.
    if (value[0] == '-') {
      return std::chrono::microseconds(default_timeout_us);
    }
    char* end                  = nullptr;
    errno                      = 0;
    const unsigned long parsed = std::strtoul(value, &end, 10);
    if ((end == value) || (*end != '\0') || (errno == ERANGE) || (parsed > std::numeric_limits<unsigned>::max()) ||
        (parsed == 0)) {
      return std::chrono::microseconds(default_timeout_us);
    }
    return std::chrono::microseconds(parsed);
  }();
  return timeout;
}

/// \brief Parses a GPU wait poll sleep, in microseconds.
/// \return The sleep, or \c default_sleep if \c value is null, empty, malformed, negative or above one millisecond.
inline std::chrono::microseconds ocudu_cuda_parse_poll_sleep(const char* value, std::chrono::microseconds default_sleep)
{
  static constexpr unsigned long max_sleep_us = 1000;
  if ((value == nullptr) || (value[0] == '\0') || (value[0] == '-')) {
    return default_sleep;
  }
  char*               end    = nullptr;
  const unsigned long parsed = std::strtoul(value, &end, 10);
  if ((end == value) || (*end != '\0') || (parsed > max_sleep_us)) {
    return default_sleep;
  }
  return std::chrono::microseconds(parsed);
}

/// \brief Gets the sleep between the polls of a GPU wait once its continuous polling phase is over.
///
/// Set it with OCUDU_CUDA_SYNC_SLEEP_US, in microseconds, up to 1000; zero polls continuously. Defaults to 10 us.
inline std::chrono::microseconds ocudu_cuda_poll_sleep()
{
  static const std::chrono::microseconds sleep =
      ocudu_cuda_parse_poll_sleep(std::getenv("OCUDU_CUDA_SYNC_SLEEP_US"), std::chrono::microseconds(10));
  return sleep;
}

/// \brief Paces the polls of one GPU wait.
///
/// For \c continuous_poll_duration after construction, a pause only yields. Later pauses sleep for the poll sleep.
/// While the pacer sleeps, the timer slack of the calling thread is at its minimum; the destructor restores it.
class ocudu_cuda_poll_pacer
{
public:
  /// Duration, from construction, during which a pause only yields.
  static constexpr std::chrono::microseconds continuous_poll_duration{20};

  /// Creates a pacer that sleeps for \c sleep_ between later polls; zero only yields.
  explicit ocudu_cuda_poll_pacer(std::chrono::microseconds sleep_ = ocudu_cuda_poll_sleep()) : sleep(sleep_) {}

  ~ocudu_cuda_poll_pacer()
  {
    if (previous_timer_slack > 0) {
      prctl(PR_SET_TIMERSLACK, static_cast<unsigned long>(previous_timer_slack), 0UL, 0UL, 0UL);
    }
  }

  ocudu_cuda_poll_pacer(const ocudu_cuda_poll_pacer&)            = delete;
  ocudu_cuda_poll_pacer& operator=(const ocudu_cuda_poll_pacer&) = delete;

  /// Pauses between two polls.
  void pause()
  {
    // Every cudaEventQuery() or cudaStreamQuery() takes a driver lock that the threads enqueuing GPU work need as
    // well. Under multi-sector load many threads wait at once, and back-to-back polls delay the work they wait for.
    if ((sleep.count() == 0) || (std::chrono::steady_clock::now() - start < continuous_poll_duration)) {
      std::this_thread::yield();
      return;
    }
    // The default timer slack of a thread without real-time priority, 50 us, would stretch every sleep.
    if (previous_timer_slack == 0) {
      const int current = prctl(PR_GET_TIMERSLACK, 0UL, 0UL, 0UL, 0UL);
      if ((current > 1) && (prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL) == 0)) {
        previous_timer_slack = current;
      } else {
        previous_timer_slack = -1;
      }
    }
    const auto     sleep_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(sleep);
    const timespec duration = {static_cast<time_t>(sleep_ns.count() / 1000000000),
                               static_cast<long>(sleep_ns.count() % 1000000000)};
    nanosleep(&duration, nullptr);
  }

private:
  const std::chrono::microseconds             sleep;
  const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  /// Timer slack to restore on destruction: zero before the first sleep, negative if there is nothing to restore.
  int previous_timer_slack = 0;
};

/// Gets the steady-clock instant at which a GPU wait that starts now gives up.
inline std::chrono::steady_clock::time_point ocudu_cuda_gpu_wait_deadline()
{
  return std::chrono::steady_clock::now() + ocudu_cuda_gpu_wait_timeout();
}

/// \brief Waits for all the work queued on \c stream, for at most the GPU wait timeout.
/// \return The stream status, or cudaErrorTimeout if the work did not finish in time.
inline cudaError_t ocudu_cuda_stream_wait_bounded(cudaStream_t stream)
{
  const auto            deadline = ocudu_cuda_gpu_wait_deadline();
  ocudu_cuda_poll_pacer pacer;
  cudaError_t           status;
  while ((status = cudaStreamQuery(stream)) == cudaErrorNotReady) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return cudaErrorTimeout;
    }
    pacer.pause();
  }
  return status;
}

/// \brief Waits for \c event, for at most the GPU wait timeout.
/// \return The event status, or cudaErrorTimeout if the event did not complete in time.
inline cudaError_t ocudu_cuda_event_wait_bounded(cudaEvent_t event)
{
  const auto            deadline = ocudu_cuda_gpu_wait_deadline();
  ocudu_cuda_poll_pacer pacer;
  cudaError_t           status;
  while ((status = cudaEventQuery(event)) == cudaErrorNotReady) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return cudaErrorTimeout;
    }
    pacer.pause();
  }
  return status;
}
