// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include <cstdint>

namespace ocudu {

/// \brief Slot at which a control takes effect, on the timeline of the scheduler decisions.
///
/// The slot is the one whose scheduling decision first uses the control.
struct slot_target {
  enum class kind_t : uint8_t {
    /// First slot that the scheduler decides after it receives the control. It is never missed.
    next_slot,
    /// Given SFN and slot, optionally with the hyper SFN. Without it, the next occurrence of the SFN and slot.
    absolute,
    /// Given number of slots after the slot that the scheduler last started when the control was submitted.
    relative
  };

  /// Largest value of \c relative_slots.
  static constexpr uint32_t max_relative_slots = 20480;

  kind_t kind = kind_t::next_slot;
  /// Whether \c hyper_sfn qualifies an absolute target.
  bool     has_hyper_sfn = false;
  uint16_t hyper_sfn     = 0;
  /// System frame number of an absolute target. Values: {0, ..., 1023}.
  uint16_t sfn = 0;
  /// Slot index in the frame of an absolute target.
  uint16_t slot = 0;
  /// Distance of a relative target in slots. Values: {1, ..., 20480}.
  uint32_t relative_slots = 0;

  static constexpr slot_target next() { return {}; }

  static constexpr slot_target at(uint16_t sfn_, uint16_t slot_)
  {
    slot_target target;
    target.kind = kind_t::absolute;
    target.sfn  = sfn_;
    target.slot = slot_;
    return target;
  }

  static constexpr slot_target at(uint16_t hyper_sfn_, uint16_t sfn_, uint16_t slot_)
  {
    slot_target target   = at(sfn_, slot_);
    target.has_hyper_sfn = true;
    target.hyper_sfn     = hyper_sfn_;
    return target;
  }

  static constexpr slot_target after(uint32_t nof_slots)
  {
    slot_target target;
    target.kind           = kind_t::relative;
    target.relative_slots = nof_slots;
    return target;
  }
};

} // namespace ocudu
