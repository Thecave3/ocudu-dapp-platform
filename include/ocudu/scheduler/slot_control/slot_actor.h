// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/scheduler/slot_control/slot_actuation.h"
#include "ocudu/scheduler/slot_control/slot_snapshot.h"
#include <chrono>

namespace ocudu {

/// Receives the actuations that a slot actor issues during its call.
class slot_actuation_sink
{
public:
  virtual ~slot_actuation_sink() = default;

  /// \brief Queues an actuation for the slot that the scheduler is starting or for a later one.
  ///
  /// A next-slot target and a target equal to the current slot apply before the decision of the current slot.
  /// \return False if the actuation is malformed, its target has passed or the pending list is full.
  virtual bool push(const slot_actuation& actuation) noexcept = 0;
};

/// \brief In-process code that observes every slot of a cell and may act on it.
///
/// The scheduler thread calls it at the start of the decision of each slot. It must not allocate, lock or block.
class slot_actor
{
public:
  virtual ~slot_actor() = default;

  /// \brief Called at the start of the decision of a slot.
  /// \param[in] now       Slot that the scheduler starts to decide.
  /// \param[in] completed Snapshot of the last completed slot, or nullptr if the actor asked for none or none exists.
  /// \param[in] sink      Sink of the actuations of the actor. Valid during the call only.
  virtual void
  on_slot(const slot_clock_reading& now, const slot_snapshot* completed, slot_actuation_sink& sink) noexcept = 0;
};

/// Limits that the scheduler enforces on a slot actor.
struct slot_actor_config {
  /// Time that one call may take.
  std::chrono::nanoseconds budget{std::chrono::microseconds(20)};
  /// Number of consecutive calls over the budget after which the scheduler stops calling the actor.
  unsigned max_consecutive_overruns = 3;
  /// Whether the actor reads the snapshot of the last completed slot.
  bool needs_snapshot = true;
  /// Mailbox client that receives the outcomes of the actuations of the actor.
  slot_mailbox_client_id client = no_slot_mailbox_client;
};

/// Counters of the slot actor of a cell.
struct slot_actor_stats {
  uint64_t nof_calls    = 0;
  uint64_t nof_overruns = 0;
  /// Longest call in nanoseconds.
  uint64_t max_call_ns = 0;
  /// True once the scheduler stopped calling the actor because of its overruns.
  bool tripped = false;
};

} // namespace ocudu
