// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/sensing_slots.h"
#include <cstdint>

namespace ocudu {

/// [Implementation-defined] Largest number of RB ranges of one quiet window.
constexpr unsigned MAX_QUIET_WINDOW_RANGES = 16;

/// Contiguous RBs of the uplink carrier.
struct quiet_prb_range {
  uint16_t first_prb;
  uint16_t nof_prbs;
};

/// Value of the last slot count of a quiet window or schedule without an end.
constexpr uint64_t slot_sensing_no_end = ~uint64_t{0};

/// \brief Uplink RBs that the scheduler keeps free of new PUSCH over a range of transmission slots.
///
/// The range is [\c first_slot_count, \c end_slot_count) in slot counts of the cell, see
/// \c slot_clock_reading::slot_count.
struct slot_quiet_window {
  uint64_t        first_slot_count = 0;
  uint64_t        end_slot_count   = 0;
  uint32_t        nof_ranges       = 0;
  quiet_prb_range ranges[MAX_QUIET_WINDOW_RANGES];
  /// Tag of the submitter of the actuation that set the window.
  uint16_t owner = 0;

  bool covers(uint64_t slot_count) const noexcept
  {
    return nof_ranges != 0 and slot_count >= first_slot_count and slot_count < end_slot_count;
  }
};

/// Sensing-slot schedule that replaces the configured one over a range of transmission slots.
struct slot_sensing_schedule {
  bool                        valid            = false;
  uint64_t                    first_slot_count = 0;
  uint64_t                    end_slot_count   = 0;
  dapp::sensing_slot_schedule schedule;
  uint16_t                    owner = 0;

  bool covers(uint64_t slot_count) const noexcept
  {
    return valid and slot_count >= first_slot_count and slot_count < end_slot_count;
  }
};

/// \brief Sensing state of a cell that slot actuations set.
///
/// Entry zero of each pair is the last actuation applied; entry one is what it replaced, which holds for the
/// transmission slots before entry zero begins.
struct slot_sensing_state {
  /// Number of actuations applied or reverted.
  uint64_t              generation = 0;
  slot_quiet_window     quiet[2];
  slot_sensing_schedule schedule[2];
};

} // namespace ocudu
