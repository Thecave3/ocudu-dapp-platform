// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/ran/du_cell_index.h"
#include "ocudu/scheduler/slot_control/slot_actor.h"
#include "ocudu/scheduler/slot_control/slot_actuation.h"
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

  /// \brief Adds one reader of the slot snapshots.
  ///
  /// The scheduler writes the snapshot of a slot only while the cell has a reader.
  virtual void subscribe_snapshot() noexcept = 0;

  /// Removes one reader of the slot snapshots.
  virtual void unsubscribe_snapshot() noexcept = 0;

  /// \brief Copies the snapshot of the last slot that the scheduler completed.
  /// \return False if no snapshot is available, or if the scheduler overwrote it during every attempt to copy it.
  virtual bool read_snapshot(slot_snapshot& snapshot) const noexcept = 0;

  /// \brief Returns the smallest distance in slots between the slot that the scheduler last started and the target of
  /// an actuation submitted from outside the scheduler thread.
  virtual unsigned minimum_lead_slots() const noexcept = 0;

  /// Sets the minimum lead of the cell. Values: {1, ..., 20480}.
  virtual void set_minimum_lead_slots(unsigned nof_slots) noexcept = 0;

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
