// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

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
};

} // namespace ocudu
