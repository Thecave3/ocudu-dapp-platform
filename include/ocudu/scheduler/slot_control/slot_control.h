// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/ran/du_cell_index.h"
#include "ocudu/scheduler/slot_control/slot_actor.h"
#include "ocudu/scheduler/slot_control/slot_actuation.h"
#include "ocudu/scheduler/slot_control/slot_lc_control.h"
#include "ocudu/scheduler/slot_control/slot_lower_layers_snapshot.h"
#include "ocudu/scheduler/slot_control/slot_snapshot.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <memory>

namespace ocudu {

/// \brief Slot-synchronous access to one cell of the scheduler.
///
/// Every method is safe to call from any thread and none of them blocks the scheduler. \c submit() takes no lock,
/// thus a real-time thread may call it; the other methods are for non-real-time threads.
class slot_cell_control
{
public:
  virtual ~slot_cell_control() = default;

  /// \brief Reads the slot clock of the cell.
  /// \return False if the scheduler has not run a slot of the cell yet.
  virtual bool read_clock(slot_clock_reading& reading) const noexcept = 0;

  /// \brief States the source of the slot boundaries of the cell, which the readings and seam \c slot.clock carry.
  ///
  /// The application sets it from the radio unit before the cell runs. The default is \c slot_timing_source::radio.
  virtual void set_timing_source(slot_timing_source source) noexcept {}

  /// \brief Adds one reader of the full slot snapshots.
  ///
  /// The scheduler writes the snapshot of a slot only while the cell has a reader.
  virtual void subscribe_snapshot() noexcept = 0;
  /// Removes one reader of the full slot snapshots.
  virtual void unsubscribe_snapshot() noexcept = 0;
  /// \brief Adds one reader of the slot snapshots that needs the given level of them.
  ///
  /// The scheduler writes the highest level that a reader of the cell needs.
  virtual void subscribe_snapshot(slot_snapshot_detail detail) noexcept
  {
    static_cast<void>(detail);
    subscribe_snapshot();
  }
  /// Removes one reader added with the given level.
  virtual void unsubscribe_snapshot(slot_snapshot_detail detail) noexcept
  {
    static_cast<void>(detail);
    unsubscribe_snapshot();
  }

  /// \brief Copies the snapshot of the last slot that the scheduler completed.
  /// \return False if no snapshot is available, or if the scheduler overwrote it during every attempt to copy it.
  virtual bool read_snapshot(slot_snapshot& snapshot) const noexcept = 0;

  /// \brief Returns the number of snapshots that the scheduler published for the cell.
  ///
  /// The snapshots are numbered from one in the order of their publication. The number never wraps.
  virtual uint64_t nof_snapshots() const noexcept = 0;

  /// \brief Copies the snapshot with the given number.
  ///
  /// The cell keeps its last \c SLOT_SNAPSHOT_HISTORY snapshots, so a reader that runs late, or a scheduler that
  /// decides several slots in a row, does not cost the reader a snapshot.
  /// \return False if the cell has not published the snapshot yet or does not keep it any more.
  virtual bool read_snapshot(uint64_t number, slot_snapshot& snapshot) const noexcept = 0;

  /// \brief Copies the slot clock of the snapshot with the given number, without the rest of the snapshot.
  /// \return False if the cell has not published the snapshot yet or does not keep it any more.
  virtual bool read_snapshot_clock(uint64_t number, slot_clock_reading& clock) const noexcept = 0;

  /// \brief Sets the period, in slots, at which the scheduler writes the lower layers snapshot of the cell.
  ///
  /// The scheduler writes the snapshot of every slot whose count within the hyper frame cycle,
  /// <tt>(hyper frame * 1024 + frame) * slots per frame + slot</tt>, is a multiple of the period. Zero stops the
  /// snapshots, which is the initial state. The cell has one owner of this period. The first call that sets a period
  /// allocates the snapshots, thus the method is for non-real-time threads.
  /// \return False if the snapshots cannot be allocated.
  virtual bool set_lower_layers_snapshot_period(uint32_t nof_slots) noexcept = 0;

  /// \brief Returns the number of lower layers snapshots that the scheduler published for the cell.
  ///
  /// The snapshots are numbered from one in the order of their publication. The number never wraps.
  virtual uint64_t nof_lower_layers_snapshots() const noexcept = 0;

  /// \brief Copies the lower layers snapshot with the given number.
  ///
  /// The cell keeps its last \c SLOT_LOWER_LAYERS_HISTORY snapshots.
  /// \return False if the cell has not published the snapshot yet or does not keep it any more.
  virtual bool read_lower_layers_snapshot(uint64_t number, slot_lower_layers_snapshot& snapshot) const noexcept = 0;

  /// \brief Returns the smallest distance in slots between the slot that the scheduler last started and the target of
  /// an actuation submitted from outside the scheduler thread.
  virtual unsigned minimum_lead_slots() const noexcept = 0;

  /// Sets the minimum lead of the cell. Values: {1, ..., 20480}.
  virtual void set_minimum_lead_slots(unsigned nof_slots) noexcept = 0;

  /// \brief Returns the largest number of slots between the slot in which the scheduler of the cell decides an uplink
  /// grant and the slot of that grant on the air (the largest k2 of the cell, plus its NTN offset).
  ///
  /// The scheduler publishes it when the cell is created. Zero: the cell has no scheduler yet. A sensing actuation
  /// whose \c air_offset_slots is at least this value finds no grant already issued for its first slot or a later one.
  virtual unsigned ul_grant_lead_slots() const noexcept { return 0; }

  /// \brief Registers a submitter of actuations and returns its handle.
  ///
  /// The handle is valid as long as the plane. Returns \c no_slot_mailbox_client when no handle is left.
  virtual slot_mailbox_client_id open_mailbox_client() noexcept = 0;

  /// \brief Submits an actuation to the mailbox of the cell.
  ///
  /// The call validates the actuation, resolves its target against the slot clock and queues it. It never waits for
  /// the scheduler. The scheduler reports the outcome of a queued actuation to the given client.
  virtual slot_submit_result submit(slot_mailbox_client_id client, const slot_actuation& actuation) noexcept = 0;

  /// \brief Moves the pending outcomes of a client into \c outcomes, oldest first.
  ///
  /// One thread at a time polls a given client.
  /// \return The number of outcomes written.
  virtual size_t poll_outcomes(slot_mailbox_client_id client, span<slot_actuation_outcome> outcomes) noexcept = 0;

  /// Returns the number of outcomes of a client that were lost because the client did not poll them in time.
  virtual uint64_t nof_lost_outcomes(slot_mailbox_client_id client) const noexcept = 0;

  /// \brief Starts the records of the logical channel control of the cell: what the scheduler did with delegated DL
  /// logical channels beyond the outcomes of the actuations.
  ///
  /// The cell has one reader of these records. The first call allocates their ring, thus the method is for
  /// non-real-time threads. Without a reader the scheduler writes no record.
  /// \return False if the ring cannot be allocated or the cell does not keep such records.
  virtual bool open_lc_control_records() noexcept { return false; }

  /// \brief Moves the pending records of the logical channel control into \c records, oldest first.
  ///
  /// One thread at a time polls the records of a cell.
  /// \return The number of records written.
  virtual size_t poll_lc_control_records(span<slot_lc_control_record> records) noexcept { return 0; }

  /// Returns the number of records of the logical channel control that were lost because the reader did not poll them
  /// in time.
  virtual uint64_t nof_lost_lc_control_records() const noexcept { return 0; }

  /// \brief Copies the sensing state that slot actuations set: quiet windows and sensing-slot schedule.
  /// \return False if the scheduler changed the state during every attempt to copy it.
  virtual bool read_sensing_state(slot_sensing_state& state) const noexcept = 0;

  /// \brief Marks the uplink RBs that a slot actuation keeps free of new PUSCH in a transmission slot.
  ///
  /// For the scheduler thread of the cell only, while it decides a slot. It costs one relaxed load while nothing that
  /// an actuation of these kinds set holds in the slot that the scheduler decides or in a later one: before the first
  /// such actuation, and again after the last window and the last schedule ended or were closed.
  /// \param[in]  transmission_slot Uplink slot that the scheduler allocates, at or after the slot that it decides.
  /// \param[in]  configured        Sensing-slot schedule of the configuration, which holds unless an actuation
  ///                               replaced it for the slot.
  /// \param[in]  merge             Keeps the entries that the method does not mark. Otherwise it clears them, and
  ///                               only when it marks an RB.
  /// \param[out] quiet_prbs        One entry per RB of the cell, set to one for a quiet RB.
  /// \return True if the method marked an RB.
  virtual bool mark_quiet_prbs(slot_point                         transmission_slot,
                               const dapp::sensing_slot_schedule& configured,
                               bool                               merge,
                               span<uint8_t>                      quiet_prbs) const noexcept = 0;

  /// \brief Installs the slot actor of the cell and resets its counters.
  ///
  /// The actor stays valid until \c clear_actor() returns. Returns false if the cell already has an actor.
  virtual bool set_actor(slot_actor& actor, const slot_actor_config& config) noexcept = 0;

  /// Removes the slot actor of the cell. The scheduler does not call the actor after the method returns.
  virtual void clear_actor() noexcept = 0;

  /// Returns the counters of the slot actor of the cell.
  virtual slot_actor_stats actor_stats() const noexcept = 0;
};

/// \brief Owner of the slot-synchronous state of the cells of one scheduler.
///
/// The application creates it, hands it to the scheduler through its configuration and shares it with the consumers.
class slot_control_plane
{
public:
  virtual ~slot_control_plane() = default;

  /// \brief Returns the control of a cell and creates it on first use.
  ///
  /// The control lives as long as the plane. Returns nullptr for an invalid cell index or when out of memory.
  virtual slot_cell_control* cell(du_cell_index_t cell_index) noexcept = 0;
};

/// Creates the slot control plane of a scheduler.
std::shared_ptr<slot_control_plane> create_slot_control_plane();

} // namespace ocudu
