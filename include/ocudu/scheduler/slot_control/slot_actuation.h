// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ran/slot_target.h"
#include "ocudu/scheduler/slot_control/slot_lc_control.h"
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
  /// DL logical channels of UEs that an external scheduler serves instead of the DU.
  lc_delegation = 4,
  /// DL grants of an external scheduler for the delegated logical channels, for one slot.
  dl_grant_set = 5,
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

/// [Implementation-defined] Largest number of UEs of a cell that have delegated logical channels at one time, and
/// largest number of UEs that one delegation actuation names.
constexpr unsigned MAX_LC_DELEGATION_UES = 16;

/// DL logical channels of one UE that are delegated to an external scheduler.
struct lc_delegation_entry {
  /// LCIDs that can be delegated: the data radio bearers, LCID 4 to 32. An SRB is never delegated.
  static constexpr uint64_t delegable_lcids = 0x1fffffff0ULL;

  /// DU UE index.
  uint16_t ue_index;
  uint16_t reserved;
  uint32_t reserved2;
  /// Bit \c i is set when the DL logical channel with LCID \c i becomes delegated.
  uint64_t dl_lcids_to_add;
  /// Bit \c i is set when the DL logical channel with LCID \c i is released. Releasing a channel that is not
  /// delegated changes nothing. No channel is in both sets.
  uint64_t dl_lcids_to_release;
};

/// \brief DL logical channels that the scheduler of the DU stops serving, per UE (O-RAN E2SM-LLC, clause 8.3.25).
///
/// The channels to add join the delegated set of a named UE and the channels to release leave it. From the slot at
/// which the actuation is applied, the scheduler allocates no new DL bytes to a delegated channel. Nothing else serves
/// the channel unless an external scheduler grants for it.
///
/// The actuation is applied in full or not at all: when it names a UE that the cell does not have, a channel to add
/// that is not a configured data radio bearer of its UE, or more UEs than the cell can hold, the outcome is
/// \c discarded and no channel changes hands.
///
/// The validity of the actuation is that of the channels that it adds: each returns to the DU that many slots after
/// the application, unless a later actuation releases it or adds it anew. It does not restore earlier state of the
/// cell, and an actuation for one UE does not touch the validity of the channels of another.
struct lc_delegation_actuation {
  uint32_t nof_ues;
  /// When nonzero, the UEs of the cell that the actuation does not name are released.
  uint32_t release_others;
  /// \brief Number of slots without a grant of the external scheduler after which the delegated channels of a named UE
  /// return to the DU. Zero keeps them.
  ///
  /// The count starts at the application and restarts with every grant of the external scheduler for the UE that the
  /// scheduler executes.
  uint32_t            watchdog_slots;
  uint32_t            reserved;
  lc_delegation_entry ues[MAX_LC_DELEGATION_UES];
};

/// \brief DL grants of an external scheduler for one slot of a cell (O-RAN E2SM-LLC, clause 8.3.26).
///
/// The scheduler tries each grant in the decision of the target slot, before its own UE allocations, and places it
/// when the grant is valid against the state of the slot. A grant that is not valid is skipped with its cause; the
/// scheduler alters no grant. The grants carry bytes of delegated logical channels only.
///
/// The target of the actuation is absolute with its hyper frame, or relative, and at most \c SLOT_DL_GRANT_HORIZON
/// slots ahead. The actuation has no validity. The cell keeps the grants of the sets of a slot in the order of their
/// arrival, up to \c MAX_SLOT_DL_GRANTS; the others are answered with \c slot_dl_grant_status::too_many_grants. The
/// outcome of the actuation says that the grants reached the scheduler at their slot; what the scheduler did with
/// each is a record of the logical channel control of the cell.
struct dl_grant_set_actuation {
  uint32_t nof_grants;
  /// \brief Number of slots after the HARQ-ACK of a transport block of these grants during which the scheduler of the
  /// DU leaves its retransmission to the external scheduler. After them the DU retransmits the block itself.
  uint32_t      retx_grace_slots;
  slot_dl_grant grants[MAX_SLOT_DL_GRANTS];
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
    lc_delegation_actuation    lc_delegation;
    dl_grant_set_actuation     dl_grant_set;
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
  /// The scheduler dropped the actuation: its pending list was full, the cell stopped, or the actuation is of a kind
  /// that applies in full or not at all and names an object that the cell does not have. Nothing was applied.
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
