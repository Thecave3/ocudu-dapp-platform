// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <chrono>
#include <memory>

namespace ocudu::dapp::e3 {

/// \brief Converts slots of the RAN into E3-RadioTime with the slot clocks of the slot control plane.
///
/// The UTC of a slot is the wall-clock time at which the scheduler starts to decide that slot, extrapolated from the
/// last reading of the slot clock of the cell. It is absent while the cell has no clock.
class radio_clock
{
public:
  radio_clock() = default;
  explicit radio_clock(std::shared_ptr<slot_control_plane> plane_) : plane(std::move(plane_)) {}

  bool available() const noexcept { return plane != nullptr; }

  slot_control_plane* control_plane() const noexcept { return plane.get(); }

  /// Returns the slot control of a cell, or nullptr when there is no plane or the index is not a DU cell index.
  slot_cell_control* cell(unsigned cell_index) const noexcept
  {
    return plane != nullptr && cell_index < MAX_NOF_DU_CELLS ? plane->cell(to_du_cell_index(cell_index)) : nullptr;
  }

  /// Number of slots of a frame of the given numerology.
  static constexpr uint16_t slots_per_frame(uint8_t numerology) noexcept
  {
    return static_cast<uint16_t>(10U << numerology);
  }

  /// Number of slots between frame 0 slot 0 of hyper frame 0 and the given slot.
  static uint64_t slot_index(const slot_time& slot) noexcept
  {
    return (static_cast<uint64_t>(slot.hyper_sfn) * 1024U + slot.sfn) * slots_per_frame(slot.numerology) + slot.slot;
  }

  /// Radio time of a slot whose hyper frame is known, such as a slot that the scheduler reported.
  e3ap_radio_time at(unsigned cell_index, const slot_time& slot) const noexcept
  {
    e3ap_radio_time time;
    time.frame           = slot.sfn;
    time.slot            = slot.slot;
    time.slots_per_frame = slots_per_frame(slot.numerology);
    time.hyper_frame     = slot.hyper_sfn;
    time.cell            = static_cast<uint16_t>(cell_index);
    slot_clock_reading now;
    if (read(cell_index, now) && now.slot.numerology == slot.numerology) {
      const int64_t distance = static_cast<int64_t>(slot_index(slot)) - static_cast<int64_t>(slot_index(now.slot));
      time.utc_ns            = utc_at(now, distance);
    }
    return time;
  }

  /// \brief Radio time of a slot whose decision the scheduler started at a known monotonic time.
  ///
  /// The UTC is that instant on the wall clock, not an extrapolation.
  e3ap_radio_time at(unsigned cell_index, const slot_time& slot, uint64_t decision_monotonic_ns) const noexcept
  {
    e3ap_radio_time time;
    time.frame           = slot.sfn;
    time.slot            = slot.slot;
    time.slots_per_frame = slots_per_frame(slot.numerology);
    time.hyper_frame     = slot.hyper_sfn;
    time.cell            = static_cast<uint16_t>(cell_index);
    if (decision_monotonic_ns != 0) {
      const int64_t monotonic_now =
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count();
      const int64_t realtime_now =
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
              .count();
      const int64_t utc = realtime_now - (monotonic_now - static_cast<int64_t>(decision_monotonic_ns));
      if (utc > 0) {
        time.utc_ns = static_cast<uint64_t>(utc);
      }
    }
    return time;
  }

  /// \brief Radio time of a slot given by its frame and slot only, such as the slot of a FAPI message.
  ///
  /// The slot is taken as the occurrence closest to the slot that the scheduler is deciding.
  e3ap_radio_time at(unsigned cell_index, uint16_t sfn, uint16_t slot, uint8_t numerology) const noexcept
  {
    e3ap_radio_time time;
    time.frame           = sfn;
    time.slot            = slot;
    time.slots_per_frame = slots_per_frame(numerology);
    time.cell            = static_cast<uint16_t>(cell_index);
    slot_clock_reading now;
    if (read(cell_index, now) && now.slot.numerology == numerology) {
      const int64_t period   = 1024LL * time.slots_per_frame;
      int64_t       distance = (static_cast<int64_t>(sfn) * time.slots_per_frame + slot) -
                         (static_cast<int64_t>(now.slot.sfn) * time.slots_per_frame + now.slot.slot);
      if (distance > period / 2) {
        distance -= period;
      } else if (distance < -period / 2) {
        distance += period;
      }
      // The hyper frame follows from the position of the slot relative to the slot of the clock.
      const int64_t wrap  = 1024LL * period;
      const int64_t index = ((static_cast<int64_t>(slot_index(now.slot)) + distance) % wrap + wrap) % wrap;
      time.hyper_frame    = static_cast<uint16_t>(index / period);
      time.utc_ns         = utc_at(now, distance);
    }
    return time;
  }

private:
  bool read(unsigned cell_index, slot_clock_reading& now) const noexcept
  {
    auto* control = cell(cell_index);
    return control != nullptr && control->read_clock(now) && now.slot.valid();
  }

  static std::optional<uint64_t> utc_at(const slot_clock_reading& now, int64_t distance_slots) noexcept
  {
    if (now.realtime_ns == 0) {
      return std::nullopt;
    }
    // A slot lasts 1 ms divided by two to the power of the numerology.
    const int64_t slot_ns = 1'000'000LL >> now.slot.numerology;
    const int64_t utc     = static_cast<int64_t>(now.realtime_ns) + distance_slots * slot_ns;
    return utc > 0 ? std::optional<uint64_t>(static_cast<uint64_t>(utc)) : std::nullopt;
  }

  std::shared_ptr<slot_control_plane> plane;
};

} // namespace ocudu::dapp::e3
