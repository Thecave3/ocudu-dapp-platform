// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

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
    uint16_t                              cell{0};
    isac_task_outcome                     body;
    std::chrono::steady_clock::time_point deadline;
  };

  e3ap_isac_config                 config;
  radio_clock                      clock;
  std::map<uint16_t, cell_state>   cells;
  std::map<uint64_t, pending_task> waiting;
};

} // namespace ocudu::dapp::e3
