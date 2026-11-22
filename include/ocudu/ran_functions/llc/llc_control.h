// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief CONTROL services of the Lower Layers Control RAN function, as its transport-neutral core executes them.
///
/// An adapter hands the core the octets of an E2SM-LLC control header and control message. The core validates the
/// control, turns it into actuations of the slot mailbox of the scheduler, collects what the scheduler did and
/// gives back the octets of the E2SM-LLC control outcome. The E2 agent and the E3 agent use the same executor.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/ran/du_types.h"
#include "ocudu/ran/slot_target.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {
namespace llc {

/// CONTROL service styles, as per O-RAN.WG3.TS.E2SM-LLC, Section 7.6.1. The values are the RIC Style Types.
enum class control_style : uint8_t {
  /// Logical Channels Handling Control, action 1: DL logical channels that the Near-RT RIC schedules.
  logical_channel_handling = 1,
  /// Scheduling Parameters Control, action 1: DL grants per slot.
  scheduling_parameters = 2
};

/// Parameters of the CONTROL services of the core.
struct control_config {
  /// \brief Whether the core executes controls.
  ///
  /// This is the authority of the node over its scheduler: without it the core refuses every control and its RAN
  /// function definition lists no CONTROL style.
  bool enabled = false;
  /// \brief [Implementation-defined] Slots without a grant of the controller after which the scheduler takes the
  /// delegated logical channels of a UE back. Zero keeps them.
  uint32_t delegation_watchdog_slots = 200;
  /// [Implementation-defined] Smallest distance in slots between the slot that the scheduler last started when a
  /// control arrives and the first slot that the control names.
  uint32_t minimum_lead_slots = 2;
  /// [Implementation-defined] Time that the scheduler has to report on a control after its last slot.
  std::chrono::milliseconds outcome_grace{2000};
  /// \brief [Implementation-defined] Slots after the HARQ-ACK of a transport block of a DL grant of the controller
  /// during which the DU leaves its retransmission to the controller. After them the DU retransmits the block itself.
  uint32_t retx_grace_slots = 16;
};

/// Control as both adapters state it.
struct control_request {
  /// \brief Party that sends the control.
  ///
  /// A delegated logical channel belongs to the controller that delegated it: another controller neither releases it
  /// nor adds it. An adapter gives each of its peers one value, different from those of the other adapters.
  uint64_t controller = 0;
  /// Encoded E2SM-LLC-ControlHeader.
  span<const uint8_t> header;
  /// Encoded E2SM-LLC-ControlMessage.
  span<const uint8_t> message;
  /// \brief Slot at which the control starts, from the envelope of a transport that states one.
  ///
  /// It replaces the starting slot of every logical channel of a Logical Channel Handling Control. A DL Scheduling
  /// Control names its slots itself and accepts no target.
  std::optional<slot_target> target;
  /// Slots after which the logical channels that the control adds return to the DU. Zero keeps them.
  uint32_t validity_slots = 0;
  /// Cell that the envelope names, when it names one.
  std::optional<du_cell_index_t> cell;
};

/// Reasons for which the core does not execute a control.
enum class control_cause : uint8_t {
  none,
  /// The node does not execute controls of this RAN function.
  not_enabled,
  /// The control header cannot be decoded.
  header_invalid,
  /// The control message cannot be decoded, contradicts its header or itself, or names what a control cannot name.
  message_invalid,
  /// The style, the action or a requested feature is not served.
  not_supported,
  /// The control names a UE that the DU does not have, or one whose cell cannot be told.
  ue_unknown,
  /// The control names a logical channel that another controller holds.
  not_owner,
  /// A slot of the control is closer than the minimum lead of the cell, or has passed.
  target_missed,
  /// The slot mailbox of the cell or the table of the executor is full.
  overloaded,
  /// The scheduler of the cell has not run a slot yet.
  not_ready,
  /// The scheduler refused the control at its slot: it names a logical channel that cannot be delegated, or the cell
  /// holds delegated channels of as many UEs as it can.
  refused,
  /// The scheduler did not report on the control in time.
  timeout
};

/// Result of a control.
struct control_outcome {
  bool          success = false;
  control_cause cause   = control_cause::none;
  std::string   detail;
  /// Encoded E2SM-LLC-ControlOutcome. It accompanies a failure when the control reached the executor.
  std::vector<uint8_t> outcome;
  /// Cell of \c slot.
  du_cell_index_t cell = to_du_cell_index(0);
  /// \brief Slot at which the control took effect: the first slot at which the scheduler applied a part of it. For
  /// a missed target, the slot that the scheduler was in. Invalid when there is neither.
  slot_time slot;
  /// Monotonic time of the start of the decision of \c slot in nanoseconds, or zero.
  uint64_t slot_monotonic_ns = 0;
};

/// \brief Receiver of the outcome of a control.
///
/// The core calls it once: from the call that submits the control when the outcome is known at once, and otherwise
/// from its control thread. An implementation queues the outcome or hands it to its executor: it neither blocks nor
/// calls the core.
using control_completion = std::function<void(control_outcome&&)>;

/// Counters of the CONTROL services.
struct control_stats {
  /// Controls received.
  uint64_t nof_controls = 0;
  /// Controls that the scheduler executed.
  uint64_t nof_executed = 0;
  /// Controls refused before anything reached the scheduler.
  uint64_t nof_refused = 0;
  /// Controls that failed after a part of them reached the scheduler.
  uint64_t nof_failed = 0;
  /// Actuations submitted to take back what a failed control had delegated.
  uint64_t nof_rollbacks = 0;
  /// Delegations that the scheduler ended on its own: validity, watchdog, bearer or UE removed.
  uint64_t nof_delegation_ends = 0;
  /// Of those, the ones that the watchdog ended.
  uint64_t nof_watchdog_ends = 0;
  /// DL grants of controllers that reached the scheduler, and those of them that it executed.
  uint64_t nof_grants          = 0;
  uint64_t nof_grants_executed = 0;
  /// Logical channels that controllers hold.
  uint32_t nof_delegated_channels = 0;
  /// Controls that wait for the scheduler.
  uint32_t nof_pending = 0;
};

} // namespace llc
} // namespace ocudu
