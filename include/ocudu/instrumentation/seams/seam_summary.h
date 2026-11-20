// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <chrono>

namespace ocudu {
namespace seams {

/// Returns true if at least one of two seams is armed. It costs two relaxed loads and one branch.
OCUDU_FORCE_INLINE bool armed_any(seam_id a, seam_id b) noexcept
{
  return (detail::armed_flags[static_cast<size_t>(a)].load(std::memory_order_relaxed) |
          detail::armed_flags[static_cast<size_t>(b)].load(std::memory_order_relaxed)) != 0;
}

/// Returns a time point of the steady clock in nanoseconds, the clock of the record headers.
inline uint64_t monotonic_ns(std::chrono::steady_clock::time_point tp) noexcept
{
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(tp.time_since_epoch()).count());
}

/// Returns the current time of the steady clock in nanoseconds.
inline uint64_t monotonic_now_ns() noexcept
{
  return monotonic_ns(std::chrono::steady_clock::now());
}

/// Converts nanoseconds to microseconds, saturated to 32 bits.
inline uint32_t saturated_us(uint64_t ns) noexcept
{
  const uint64_t us = ns / 1000U;
  return us > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(us);
}

/// Adds the delay of one SDU to the delay fields of a PDCP or RLC summary record.
template <typename Record>
void add_l2_delay(Record& record, uint64_t delay_ns) noexcept
{
  record.delay_sum_ns += delay_ns;
  const uint32_t us = saturated_us(delay_ns);
  if (us > record.delay_max_us) {
    record.delay_max_us = us;
  }
  unsigned bucket = 0;
  while (bucket != nof_l2_delay_buckets - 1 && us >= l2_delay_bucket_bounds_us[bucket]) {
    ++bucket;
  }
  ++record.delay_hist[bucket];
}

/// \brief Window of a summary seam on one thread of an entity.
///
/// The entity calls \c add() for each event while the seam is armed, and the counters of the returned record. The first
/// call of a window reports it through \c opened, and the entity then runs a timer of \c l2_summary_window_ms whose
/// expiry calls \c close() on the same thread. Hence the cost of an armed summary seam is a few additions per event and
/// one timer and one record per window, and an idle entity costs nothing. Nothing allocates.
template <typename Record>
class summary_window
{
public:
  /// Sets the fields that identify the entity in every record.
  void set_identity(const Record& identity_) noexcept
  {
    identity = identity_;
    if (not open) {
      current = identity;
    }
  }

  /// Returns the record of the current window. Sets \c opened when the call opens the window.
  Record& add(bool& opened) noexcept
  {
    opened = not open;
    if (opened) {
      open     = true;
      start_ns = monotonic_now_ns();
    }
    return current;
  }

  /// Returns the record of the current window, which must be open.
  Record& record() noexcept { return current; }

  bool is_open() const noexcept { return open; }

  /// Emits the record of the window, if one is open, and clears its counters.
  void close(const seam_point& where = {}, uint8_t extra_flags = 0) noexcept
  {
    if (not open) {
      return;
    }
    current.window_us = saturated_us(monotonic_now_ns() - start_ns);
    current.flags |= extra_flags;
    if (armed(Record::id)) {
      emit(current, where);
    }
    current = identity;
    open    = false;
  }

private:
  Record   identity{};
  Record   current{};
  uint64_t start_ns = 0;
  bool     open     = false;
};

} // namespace seams
} // namespace ocudu

/// \brief Hook of a summary seam and of an event seam at one call site.
///
/// Evaluates the statements only while one of the two seams is armed.
#define OCUDU_SEAM2(seam_a, seam_b, ...)                                                                               \
  do {                                                                                                                 \
    if (OCUDU_UNLIKELY(::ocudu::seams::armed_any(::ocudu::seams::seam_id::seam_a, ::ocudu::seams::seam_id::seam_b))) { \
      __VA_ARGS__;                                                                                                     \
    }                                                                                                                  \
  } while (false)
