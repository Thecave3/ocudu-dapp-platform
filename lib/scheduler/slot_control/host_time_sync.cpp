// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "host_time_sync.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <sys/timex.h>

using namespace ocudu;

namespace {

// Packed state: bit 63 synchronised, bit 62 TAI known, bits 32 to 47 the TAI offset (signed 16 bits), bits 0 to 23
// the maximum error.
constexpr uint64_t bit_synchronised = uint64_t{1} << 63U;
constexpr uint64_t bit_tai_known    = uint64_t{1} << 62U;
constexpr uint32_t max_error_limit  = (1U << 24U) - 1U;

std::atomic<uint64_t> packed_state{0};
std::atomic<uint64_t> refreshed_at_ns{0};

uint64_t pack(const host_time_sync_state& state)
{
  uint64_t word = static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(state.tai_offset_s))) << 32U;
  word |= std::min(state.max_error_us, max_error_limit);
  if (state.synchronised) {
    word |= bit_synchronised;
  }
  if (state.tai_known) {
    word |= bit_tai_known;
  }
  return word;
}

uint64_t monotonic_now_ns()
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

} // namespace

host_time_sync_state host_time_sync::load() noexcept
{
  const uint64_t       word = packed_state.load(std::memory_order_relaxed);
  host_time_sync_state state;
  state.synchronised = (word & bit_synchronised) != 0;
  state.tai_known    = (word & bit_tai_known) != 0;
  state.tai_offset_s = static_cast<int16_t>(static_cast<uint16_t>(word >> 32U));
  state.max_error_us = static_cast<uint32_t>(word & max_error_limit);
  return state;
}

void host_time_sync::refresh() noexcept
{
  ::timex tx{};
  // A zero mode reads the state without changing it.
  const int clock_state = ::adjtimex(&tx);

  host_time_sync_state state;
  // TIME_ERROR, or the unsynchronised status bit, means that no discipline (NTP, PTP) holds the clock.
  state.synchronised = clock_state >= 0 and clock_state != TIME_ERROR and (tx.status & STA_UNSYNC) == 0;
  // The kernel keeps zero until a time daemon sets the offset (ptp4l/phc2sys or chrony with a leap second table).
  state.tai_known    = clock_state >= 0 and tx.tai > 0;
  state.tai_offset_s = state.tai_known ? tx.tai : 0;
  state.max_error_us =
      clock_state >= 0 and tx.maxerror > 0 ? static_cast<uint32_t>(std::min<long>(tx.maxerror, max_error_limit)) : 0;
  packed_state.store(pack(state), std::memory_order_relaxed);
  refreshed_at_ns.store(std::max<uint64_t>(monotonic_now_ns(), 1), std::memory_order_relaxed);
}

void host_time_sync::refresh_if_stale(uint64_t monotonic_now_ns) noexcept
{
  const uint64_t last = refreshed_at_ns.load(std::memory_order_relaxed);
  // A state set for a test carries a time in the future and is kept.
  if (last != 0 and (monotonic_now_ns < last or monotonic_now_ns - last < refresh_period_ns)) {
    return;
  }
  refresh();
}

void host_time_sync::set_for_test(const host_time_sync_state& state) noexcept
{
  packed_state.store(pack(state), std::memory_order_relaxed);
  refreshed_at_ns.store(UINT64_MAX, std::memory_order_relaxed);
}

void host_time_sync::clear_test_state() noexcept
{
  packed_state.store(0, std::memory_order_relaxed);
  refreshed_at_ns.store(0, std::memory_order_relaxed);
}
