// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/ran/slot_target.h"
#include "ocudu/scheduler/slot_control/slot_sensing.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <cstdint>

namespace ocudu {

/// Kind of a slot actuation. The values are stable.
enum class slot_actuation_kind : uint8_t {
  /// RB limits of the slices of the cell.
  slice_allocation = 1,
  /// Uplink RBs kept free of new PUSCH.
  quiet_window = 2,
  /// Periodic uplink slots kept free of new PUSCH.
  sensing_schedule = 3,
};

/// [Implementation-defined] Largest number of slices that one slice allocation actuation changes.
constexpr unsigned MAX_SLICE_ALLOCATION_ENTRIES = 16;

/// RB limits of one slice, identified by its RRM policy member.
struct slice_allocation_entry {
  /// Value of \c sd when the S-NSSAI has no slice differentiator.
  static constexpr uint32_t no_sd = 0xffffff;

  /// PLMN identity in BCD form.
  uint32_t plmn_bcd;
  /// Slice differentiator, or \c no_sd.
  uint32_t sd;
  uint8_t  sst;
  uint8_t  reserved;
  /// Dedicated RBs.
  uint16_t ded_rbs;
  /// Dedicated plus prioritized RBs.
  uint16_t min_rbs;
  /// Dedicated plus prioritized plus shared RBs.
  uint16_t max_rbs;
};

/// \brief RB limits of a set of slices of a cell.
///
/// A slice that the actuation does not name keeps its limits.
struct slice_allocation_actuation {
  uint32_t               nof_slices;
  slice_allocation_entry slices[MAX_SLICE_ALLOCATION_ENTRIES];
};

/// \brief Uplink RBs that the scheduler keeps free of new PUSCH.
///
/// The window begins \c air_offset_slots after the slot at which the actuation is applied. With an offset of at
/// least \c slot_cell_control::ul_grant_lead_slots(), the largest distance between the decision of an uplink grant
/// and its slot on the air, no grant issued earlier falls into the window; with a smaller offset the grants that are
/// out for the first slots of the window stay as they are. With a validity, the window ends that many slots after
/// the slot of application (the validity includes the offset), and the window that preceded the first timed one holds
/// again from that slot on. An actuation without ranges closes the window in force.
struct quiet_window_actuation {
  uint32_t        nof_ranges;
  quiet_prb_range ranges[MAX_QUIET_WINDOW_RANGES];
  uint16_t        air_offset_slots;
  /// Tag of the submitter. The sensing state of the cell carries it.
  uint16_t owner;
};

/// \brief Sensing-slot schedule that replaces the configured one.
///
/// It holds from \c air_offset_slots after the slot at which the actuation is applied, as a quiet window does. A zero
/// period keeps no slot for sensing.
struct sensing_schedule_actuation {
  uint32_t period_slots;
  uint32_t slot_offset;
  uint32_t duration_slots;
  uint16_t air_offset_slots;
  uint16_t owner;
};

/// \brief Typed control that the scheduler applies at the start of the decision of a target slot.
///
/// Plain data. The submitter validates it against the static limits before it reaches the scheduler thread.
struct slot_actuation {
  /// Identifier chosen by the submitter. The outcome carries it back.
  uint64_t request_id = 0;
  /// Slot at which the scheduler applies the actuation.
  slot_target target;
  /// Number of slots after which the scheduler restores the state that preceded the actuation. Zero keeps it.
  uint32_t            validity_slots = 0;
  slot_actuation_kind kind           = slot_actuation_kind::slice_allocation;
  union {
    slice_allocation_actuation slice_allocation;
    quiet_window_actuation     quiet_window;
    sensing_schedule_actuation sensing_schedule;
  };

  slot_actuation() : slice_allocation{} {}
};

/// Result of an actuation that the mailbox of a cell accepted.
enum class slot_actuation_result : uint8_t {
  /// The scheduler applied the actuation at its target slot.
  applied = 0,
  /// The scheduler applied the part of the actuation that names objects of the cell.
  applied_partially,
  /// The target slot had passed when the scheduler saw the actuation. Nothing was applied.
  target_slot_missed,
  /// The validity of the actuation expired and the scheduler restored the previous state.
  reverted,
  /// A later actuation of the same kind replaced this one before its validity expired.
  superseded,
  /// The scheduler dropped the actuation: its pending list was full or the cell stopped.
  discarded
};

/// Outcome of an actuation, reported by the scheduler thread.
struct slot_actuation_outcome {
  uint64_t              request_id;
  slot_actuation_result result;
  slot_actuation_kind   kind;
  /// Slot at which the scheduler acted, or the slot that it was deciding when it found the target missed.
  slot_time slot;
  /// Count of \c slot, see \c slot_clock_reading::slot_count.
  uint64_t slot_count;
  /// Count of the target slot.
  uint64_t target_slot_count;
  /// Monotonic time of the start of the decision of \c slot, in nanoseconds.
  uint64_t monotonic_ns;
};

/// Immediate answer to the submission of an actuation.
enum class slot_submit_status : uint8_t {
  /// The actuation is queued. Its outcome follows.
  queued = 0,
  /// The actuation is malformed.
  invalid,
  /// The target is closer than the minimum lead of the cell, or has passed.
  target_slot_missed,
  /// The mailbox of the cell is full.
  mailbox_full,
  /// The target cannot be resolved because the scheduler has not run a slot of the cell yet.
  no_slot_clock
};

struct slot_submit_result {
  slot_submit_status status = slot_submit_status::invalid;
  /// Slot that the scheduler last started when the actuation was submitted. Invalid if there is none.
  slot_time slot_seen;
  /// Count of \c slot_seen.
  uint64_t slot_seen_count = 0;
  /// Count of the resolved target slot. Zero for a next-slot target.
  uint64_t target_slot_count = 0;
};

/// Handle of a submitter of actuations of one cell.
using slot_mailbox_client_id = uint8_t;

/// Value of \c slot_mailbox_client_id of a submitter that receives no outcome.
constexpr slot_mailbox_client_id no_slot_mailbox_client = 0xff;

} // namespace ocudu
