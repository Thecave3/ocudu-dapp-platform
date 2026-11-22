// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/scheduler/slot_control/slot_time.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>

namespace ocudu {
namespace llc {

/// Duration of a slot of the given numerology in nanoseconds.
inline int64_t slot_duration_ns(uint8_t numerology)
{
  return 1'000'000LL >> numerology;
}

/// Length of the cycle of hyper frames in nanoseconds: 1024 hyper frames of 1024 frames of 10 ms.
constexpr int64_t hyper_frame_cycle_ns = 1024LL * 1024LL * 10'000'000LL;

/// \brief Returns the start of a slot on a slot grid that follows the wall clock of the host from the GPS epoch.
///
/// The fronthaul counts frame zero of hyper frame zero from the GPS epoch plus \c gps_epoch_offset (O-RAN.WG4.CUS,
/// GPS alpha and beta) on the wall clock of the host. The slot index repeats every cycle of hyper frames: the start
/// returned is the occurrence closest to \c near_ns.
///
/// \param index Index of the slot in the cycle of hyper frames, (hyper SFN * 1024 + SFN) * slots per frame + slot.
/// \param numerology Numerology of the slot.
/// \param near_ns Wall-clock time near the slot, in nanoseconds since the Unix epoch.
/// \param gps_epoch_offset Offset of the slot grid from the GPS epoch.
/// \return Wall-clock time of the start of the slot, in nanoseconds since the Unix epoch.
inline int64_t
gps_grid_slot_start_ns(uint64_t index, uint8_t numerology, int64_t near_ns, std::chrono::nanoseconds gps_epoch_offset)
{
  const int64_t origin = static_cast<int64_t>(unix_to_gps_epoch_seconds) * 1'000'000'000LL + gps_epoch_offset.count();
  const int64_t start  = origin + static_cast<int64_t>(index) * slot_duration_ns(numerology);
  // Number of cycles, rounded to the nearest, between the first occurrence of the slot and the time given.
  const int64_t distance = near_ns - start + hyper_frame_cycle_ns / 2;
  const int64_t cycles   = distance >= 0 ? distance / hyper_frame_cycle_ns
                                         : -((-distance + hyper_frame_cycle_ns - 1) / hyper_frame_cycle_ns);
  return start + cycles * hyper_frame_cycle_ns;
}

/// \brief Estimator of the slot boundaries of a cell whose radio sets them.
///
/// The scheduler starts to decide a slot when the radio has reached the slot that precedes it by the processing delay,
/// and never before. Each reading of the slot clock thus bounds the boundary of slot count zero from above: the
/// decision time less the slot count times the slot duration. The estimate is the smallest of these bounds over the
/// current and the previous window of about one second, so that it follows a drift between the radio and the host
/// clock.
class slot_boundary_estimator
{
public:
  /// [Implementation-defined] Length of a window of the estimate, in milliseconds of slots.
  static constexpr uint64_t window_ms = 1000;

  /// Takes a reading of the slot clock into the estimate.
  void observe(const slot_clock_reading& clock)
  {
    if (not clock.slot.valid() or clock.monotonic_ns == 0) {
      return;
    }
    const int64_t bound = static_cast<int64_t>(clock.monotonic_ns) -
                          static_cast<int64_t>(clock.slot_count) * slot_duration_ns(clock.slot.numerology);
    if (not valid or clock.slot.numerology != numerology or clock.slot_count < last_count) {
      // First reading, or a cell that started again.
      valid        = true;
      numerology   = clock.slot.numerology;
      current      = bound;
      previous     = bound;
      window_start = clock.slot_count;
    } else if (clock.slot_count - window_start >= (window_ms << numerology)) {
      previous     = current;
      current      = bound;
      window_start = clock.slot_count;
    } else {
      current = std::min(current, bound);
    }
    last_count = clock.slot_count;
  }

  /// \brief Returns the monotonic time, in nanoseconds, at which the slot with the given count starts on the air.
  ///
  /// \param slot_count Count of the slot, as the slot clock counts it.
  /// \param processing_delay_slots Number of slots by which the scheduler decides a slot ahead of the air.
  /// \return The start, or nullopt before the first reading.
  std::optional<int64_t> start_ns(int64_t slot_count, unsigned processing_delay_slots) const
  {
    if (not valid) {
      return std::nullopt;
    }
    return std::min(current, previous) +
           (slot_count + static_cast<int64_t>(processing_delay_slots)) * slot_duration_ns(numerology);
  }

private:
  bool     valid        = false;
  uint8_t  numerology   = slot_time::invalid_numerology;
  int64_t  current      = 0;
  int64_t  previous     = 0;
  uint64_t window_start = 0;
  uint64_t last_count   = 0;
};

} // namespace llc
} // namespace ocudu
