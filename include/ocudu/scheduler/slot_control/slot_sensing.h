// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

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

/// [Implementation-defined] Number of quiet windows, and of sensing-slot schedules, that the sensing state of a cell
/// remembers after they left the pair \c slot_sensing_state::quiet (\c slot_sensing_state::schedule).
constexpr unsigned SLOT_SENSING_HISTORY = 16;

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
  /// Number of the actuation that set the window, in the order in which the cell applied them. Of two windows whose
  /// ranges of slots share a slot, the one applied later holds in that slot.
  uint64_t applied = 0;

  /// Returns true if the slot lies in the range of the window, whether or not the window has RBs.
  bool spans(uint64_t slot_count) const noexcept
  {
    return slot_count >= first_slot_count and slot_count < end_slot_count;
  }

  bool covers(uint64_t slot_count) const noexcept { return nof_ranges != 0 and spans(slot_count); }
};

/// Sensing-slot schedule that replaces the configured one over a range of transmission slots.
struct slot_sensing_schedule {
  bool                        valid            = false;
  uint64_t                    first_slot_count = 0;
  uint64_t                    end_slot_count   = 0;
  dapp::sensing_slot_schedule schedule;
  uint16_t                    owner = 0;
  /// Number of the actuation that set the schedule, as \c slot_quiet_window::applied.
  uint64_t applied = 0;

  bool spans(uint64_t slot_count) const noexcept
  {
    return valid and slot_count >= first_slot_count and slot_count < end_slot_count;
  }

  bool covers(uint64_t slot_count) const noexcept { return spans(slot_count); }
};

/// \brief Sensing state of a cell that slot actuations set.
///
/// Entry zero of each pair is the last actuation applied; entry one is what it replaced, which holds for the
/// transmission slots before entry zero begins. When a timed actuation ends, the pair holds what is in force again in
/// entry zero and the actuation that ended in entry one.
///
/// The pairs describe the state for the submitters. What holds in a given transmission slot, a slot that the scheduler
/// is about to allocate or one that is over, is answered by \c quiet_at() and \c schedule_at(): they also look at what
/// is in force again when a timed actuation ends, and at the entries that left the pairs.
struct slot_sensing_state {
  /// Number of actuations applied or reverted.
  uint64_t              generation = 0;
  slot_quiet_window     quiet[2];
  slot_sensing_schedule schedule[2];
  /// What is in force again from the end of the timed entry zero on, until the scheduler restores it as entry zero.
  /// Its range begins at that end. Without RBs (not valid): nothing.
  slot_quiet_window     quiet_resumed;
  slot_sensing_schedule schedule_resumed;
  /// Entries that left the pairs, in a ring. Their ranges are final.
  slot_quiet_window     quiet_past[SLOT_SENSING_HISTORY];
  slot_sensing_schedule schedule_past[SLOT_SENSING_HISTORY];
  uint32_t              nof_quiet_past    = 0;
  uint32_t              nof_schedule_past = 0;

  /// \brief Returns the quiet window that holds in a transmission slot, or nullptr when no RB is quiet in it.
  ///
  /// Of the windows whose range has the slot, the one applied last decides: a window without RBs keeps none quiet.
  const slot_quiet_window* quiet_at(uint64_t slot_count) const noexcept
  {
    const slot_quiet_window* found = nullptr;
    const auto               look  = [&found, slot_count](const slot_quiet_window& window) {
      if (window.spans(slot_count) and (found == nullptr or window.applied > found->applied)) {
        found = &window;
      }
    };
    look(quiet[0]);
    look(quiet[1]);
    look(quiet_resumed);
    for (unsigned i = 0, e = nof_quiet_past < SLOT_SENSING_HISTORY ? nof_quiet_past : SLOT_SENSING_HISTORY; i != e;
         ++i) {
      look(quiet_past[i]);
    }
    return found != nullptr and found->nof_ranges != 0 ? found : nullptr;
  }

  /// \brief Returns the schedule that an actuation set for a transmission slot, or nullptr when the schedule of the
  /// configuration holds in it.
  const slot_sensing_schedule* schedule_at(uint64_t slot_count) const noexcept
  {
    const slot_sensing_schedule* found = nullptr;
    const auto                   look  = [&found, slot_count](const slot_sensing_schedule& entry) {
      if (entry.spans(slot_count) and (found == nullptr or entry.applied > found->applied)) {
        found = &entry;
      }
    };
    look(schedule[0]);
    look(schedule[1]);
    look(schedule_resumed);
    for (unsigned i = 0, e = nof_schedule_past < SLOT_SENSING_HISTORY ? nof_schedule_past : SLOT_SENSING_HISTORY;
         i != e;
         ++i) {
      look(schedule_past[i]);
    }
    return found;
  }

  /// \brief Returns the slot count from which no entry of the state holds any more.
  ///
  /// Zero: nothing was ever set. \c slot_sensing_no_end: an entry without an end holds.
  uint64_t busy_until() const noexcept
  {
    uint64_t   until = 0;
    const auto look  = [&until](bool holds, uint64_t first, uint64_t end) {
      if (holds and end > first and end > until) {
        until = end;
      }
    };
    look(quiet[0].nof_ranges != 0, quiet[0].first_slot_count, quiet[0].end_slot_count);
    look(quiet[1].nof_ranges != 0, quiet[1].first_slot_count, quiet[1].end_slot_count);
    look(quiet_resumed.nof_ranges != 0, quiet_resumed.first_slot_count, quiet_resumed.end_slot_count);
    look(schedule[0].valid, schedule[0].first_slot_count, schedule[0].end_slot_count);
    look(schedule[1].valid, schedule[1].first_slot_count, schedule[1].end_slot_count);
    look(schedule_resumed.valid, schedule_resumed.first_slot_count, schedule_resumed.end_slot_count);
    for (unsigned i = 0; i != SLOT_SENSING_HISTORY; ++i) {
      look(quiet_past[i].nof_ranges != 0, quiet_past[i].first_slot_count, quiet_past[i].end_slot_count);
      look(schedule_past[i].valid, schedule_past[i].first_slot_count, schedule_past[i].end_slot_count);
    }
    return until;
  }
};

} // namespace ocudu
