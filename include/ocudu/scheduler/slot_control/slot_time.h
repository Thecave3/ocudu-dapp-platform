// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ran/slot_point_extended.h"
#include <cstdint>

namespace ocudu {

/// Plain-data form of a slot of the scheduler timeline.
struct slot_time {
  /// Hyper system frame number. Values: {0, ..., 1023}.
  uint16_t hyper_sfn = 0;
  /// System frame number. Values: {0, ..., 1023}.
  uint16_t sfn = 0;
  /// Slot index in the frame.
  uint16_t slot = 0;
  /// Numerology of the slot, or \c invalid_numerology.
  uint8_t numerology = invalid_numerology;
  uint8_t reserved   = 0;

  static constexpr uint8_t invalid_numerology = 0xff;

  bool valid() const { return numerology != invalid_numerology; }

  bool operator==(const slot_time& other) const
  {
    return hyper_sfn == other.hyper_sfn and sfn == other.sfn and slot == other.slot and numerology == other.numerology;
  }
  bool operator!=(const slot_time& other) const { return not(*this == other); }
};

/// Converts a slot of the scheduler into its plain-data form.
inline slot_time to_slot_time(slot_point_extended slot)
{
  slot_time out;
  if (slot.valid()) {
    out.hyper_sfn  = static_cast<uint16_t>(slot.hyper_sfn());
    out.sfn        = static_cast<uint16_t>(slot.sfn());
    out.slot       = static_cast<uint16_t>(slot.slot_index());
    out.numerology = static_cast<uint8_t>(slot.numerology());
  }
  return out;
}

/// Converts the plain-data form of a slot into a slot of the scheduler. The slot is valid.
inline slot_point_extended to_slot_point_extended(const slot_time& slot)
{
  return slot_point_extended{slot_point{slot.numerology, slot.sfn, slot.slot}, slot.hyper_sfn};
}

/// Source of the slot boundaries of a cell.
enum class slot_timing_source : uint8_t {
  /// The radio sets the slot boundaries; their relation to an absolute time scale is not known.
  radio = 0,
  /// The slot boundaries follow the wall clock of the host, with frame zero of hyper frame zero at the GPS epoch plus
  /// the configured offset of the fronthaul (O-RAN.WG4.CUS, GPS alpha and beta).
  host_clock_gps_epoch = 1,
};

/// Flags of \c slot_clock_reading::sync_flags.
struct slot_clock_sync {
  /// The kernel states that the wall clock of the host is synchronised (no STA_UNSYNC, no clock error).
  static constexpr uint8_t synchronised = 1U << 0U;
  /// The kernel knows the offset between TAI and UTC, thus \c slot_clock_reading::tai_ns holds a value.
  static constexpr uint8_t tai_known = 1U << 1U;
};

/// [Implementation-defined] Seconds between the Unix epoch and the GPS epoch (1980-01-06T00:00:00 UTC).
constexpr uint64_t unix_to_gps_epoch_seconds = 315964800;
/// Seconds by which TAI is ahead of GPS time, as per IERS (a constant since the GPS epoch).
constexpr uint64_t tai_minus_gps_seconds = 19;

/// \brief Reading of the slot clock of a cell.
///
/// The slot is the one that the scheduler last started to decide, which is ahead of the slot on the air by the
/// processing delay of the cell.
struct slot_clock_reading {
  slot_time slot;
  /// Number of slots that the scheduler ran or skipped for this cell before this one. It never wraps.
  uint64_t slot_count = 0;
  /// Monotonic time at the start of the decision of the slot, in nanoseconds.
  uint64_t monotonic_ns = 0;
  /// Wall-clock time at the start of the decision of the slot, in nanoseconds since the Unix epoch.
  uint64_t realtime_ns = 0;
  /// \brief TAI at the start of the decision of the slot, in nanoseconds since 1970-01-01T00:00:00 TAI.
  ///
  /// Zero unless \c sync_flags holds both \c slot_clock_sync::synchronised and \c slot_clock_sync::tai_known. GPS time
  /// since the GPS epoch is \c tai_ns minus (\c unix_to_gps_epoch_seconds + \c tai_minus_gps_seconds) seconds.
  uint64_t tai_ns = 0;
  /// Estimated maximum error of the wall clock as the kernel states it, in microseconds. Zero when not known.
  uint32_t max_error_us = 0;
  /// Synchronisation of the wall clock of the host, bits of \c slot_clock_sync.
  uint8_t sync_flags = 0;
  /// Source of the slot boundaries of the cell.
  slot_timing_source timing_source = slot_timing_source::radio;
};

} // namespace ocudu
