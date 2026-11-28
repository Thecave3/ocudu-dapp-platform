// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Uplink slots kept for spectrum sensing.

#pragma once

#include "ocudu/ran/slot_point.h"
#include <cstdint>

namespace ocudu::dapp {

/// \brief A repeating set of uplink slots kept for spectrum sensing (dapp.sensing_slots).
///
/// The slots whose index within the hyperframe (SFN * slots per frame + slot) modulo \c period_slots is in
/// [\c slot_offset, \c slot_offset + \c duration_slots). A period that divides 10240 selects the same slots in every
/// hyperframe at any numerology. A zero period selects no slot.
struct sensing_slot_schedule {
  uint32_t period_slots{0};
  uint32_t slot_offset{0};
  uint32_t duration_slots{1};

  bool enabled() const noexcept { return period_slots != 0; }

  bool contains(slot_point slot) const noexcept
  {
    if (!enabled() || !slot.valid()) {
      return false;
    }
    const uint32_t position = slot.count() % period_slots;
    return position >= slot_offset && position - slot_offset < duration_slots;
  }
};

} // namespace ocudu::dapp
