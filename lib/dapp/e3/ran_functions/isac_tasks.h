// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "radio_clock.h"
#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <chrono>
#include <functional>
#include <map>

namespace ocudu::dapp::e3 {

/// Share of the slots of a schedule that are sensing slots, in thousandths.
unsigned isac_schedule_permille(const dapp::sensing_slot_schedule& schedule) noexcept;

/// Share of the RBs of a budget window that a quiet window of the given length mutes, in thousandths.
unsigned
isac_window_permille(unsigned nof_quiet_prbs, uint64_t nof_slots, unsigned nof_prbs, unsigned budget_slots) noexcept;

/// Returns the number of RBs of a quiet window.
unsigned isac_nof_prbs(const slot_quiet_window& window) noexcept;

/// Returns the sensing-slot schedule that holds for the transmission slots from \c slot_count on.
dapp::sensing_slot_schedule isac_schedule_in_force(const slot_sensing_state&          sensing,
                                                   const dapp::sensing_slot_schedule& configured,
                                                   uint64_t                           slot_count) noexcept;

/// \brief Marks, in the plan of one slot, the resource blocks that a sensing task or the sensing-slot schedule kept
/// quiet in that slot.
///
/// A resource block of a symbol on which the scheduler planned nothing becomes \c isac_expected_use_reserved_quiet.
/// One that carries a transmission keeps its use: a quiet resource is free of new uplink data only, and a
/// retransmission, uplink control or sounding on it is what a receiver of the plan has to expect there.
/// \param[in]     sensing     Sensing state of the cell, which remembers the windows that are over.
/// \param[in]     configured  Sensing-slot schedule of the configuration.
/// \param[in]     slot_count  Count of the slot of the plan, see \c slot_clock_reading::slot_count.
/// \param[in]     slot        The same slot, for the sensing-slot schedule.
/// \param[in]     nof_blocks  Resource blocks per symbol of the plan.
/// \param[in,out] use         Use per symbol and resource block.
/// \return The number of entries of \c use that the function changed.
unsigned isac_mark_reserved_quiet(const slot_sensing_state&          sensing,
                                  const dapp::sensing_slot_schedule& configured,
                                  uint64_t                           slot_count,
                                  slot_point                         slot,
                                  unsigned                           nof_blocks,
                                  span<uint8_t>                      use) noexcept;

/// What the RAN did with a sensing task.
struct isac_task_answer {
  bool        positive{false};
  e3ap_cause  cause{e3ap_cause::unspecified};
  std::string detail;
  /// Result and the muted shares, as ISAC-TaskOutcome states them.
  isac_task_outcome body;
  /// First slot on the air that the task covers, or the slot that the RAN was in when it found the target missed.
  std::optional<e3ap_radio_time> applied_time;
  /// Monotonic time at which the scheduler took the task up, in nanoseconds. Zero when it did not.
  uint64_t applied_monotonic_ns{0};
};

/// \brief Hands sensing tasks to the slot mailbox of their cell.
///
/// It checks a task against the budget of the cell on the calling thread, converts the target of the task, a slot
/// on the air, into the slot at which the scheduler takes the record up, and collects the outcome. Every RAN
/// function that accepts sensing tasks owns one; they share the sensing state of the cell, thus one budget.
class isac_task_executor
{
public:
  /// Opens a mailbox client in every cell. Throws std::runtime_error when the plane or a cell is missing.
  isac_task_executor(const e3ap_isac_config& config, std::shared_ptr<slot_control_plane> slot_control);

  /// Returns the smallest distance in slots between the arrival of a task and its target in a cell.
  uint16_t minimum_lead_slots(uint16_t cell) const noexcept;

  /// \brief Returns the number of slots before the first slot of a task on the air at which the scheduler of a cell
  /// takes the task up.
  ///
  /// It is the configured lead, or the distance between the decision of an uplink grant and its slot on the air that
  /// the scheduler of the cell states when that is larger: no grant is then out for a slot of the task.
  unsigned air_lead_slots(uint16_t cell) const noexcept;

  /// \brief Submits a task.
  /// \return The refusal, or nullopt when the task waits for the scheduler: \c poll() then reports it under \c token.
  std::optional<isac_task_answer> submit(uint64_t                               token,
                                         uint16_t                               dapp_id,
                                         const isac_task_request&               task,
                                         const std::optional<e3ap_time_target>& target_time,
                                         uint32_t                               validity_slots);

  /// Reports the tasks that the scheduler answered, or failed to answer in time.
  void poll(const std::function<void(uint64_t token, isac_task_answer answer)>& done) noexcept;

  /// True while a task waits for the scheduler.
  bool pending() const noexcept { return !waiting.empty(); }

private:
  /// [Implementation-defined] Time that the scheduler has to report an outcome after the target slot.
  static constexpr uint64_t outcome_grace_ns = 2'000'000'000ULL;

  struct cell_state {
    slot_cell_control*     control{nullptr};
    slot_mailbox_client_id client{no_slot_mailbox_client};
    unsigned               nof_prbs{0};
  };

  struct pending_task {
    uint16_t cell{0};
    /// Slots between the slot at which the scheduler takes the task up and its first slot on the air.
    unsigned                              air_lead{0};
    isac_task_outcome                     body;
    std::chrono::steady_clock::time_point deadline;
  };

  unsigned air_lead_of(const cell_state& cell) const noexcept;

  e3ap_isac_config                 config;
  radio_clock                      clock;
  std::map<uint16_t, cell_state>   cells;
  std::map<uint64_t, pending_task> waiting;
};

} // namespace ocudu::dapp::e3
