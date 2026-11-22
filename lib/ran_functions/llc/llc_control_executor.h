// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace ocudu {
namespace llc {

/// \brief Executor of the CONTROL services of the Lower Layers Control core.
///
/// It turns a control into actuations of the slot mailbox, follows them on a thread of its own and completes the
/// control when the scheduler has passed its last slot. It runs on no radio thread and the scheduler never waits for
/// it.
class control_executor
{
public:
  explicit control_executor(const service_config& config);
  ~control_executor();

  /// Returns true if the executor serves the given CONTROL style.
  bool offers(control_style style) const noexcept;

  void set_ue_id_resolver(ue_id_resolver* resolver_) noexcept;

  void execute(const control_request& request, control_completion on_complete);

  void release_controller(uint64_t controller);

  control_stats stats() const noexcept;

private:
  /// [Implementation-defined] Largest number of actuations that one control becomes.
  static constexpr unsigned max_parts = 64;
  /// [Implementation-defined] Largest number of controls that wait for the scheduler.
  static constexpr unsigned max_pending = 256;
  /// Bit of the request identifier of an actuation that takes back what a failed control delegated.
  static constexpr uint64_t rollback_request_bit = uint64_t{1} << 63U;

  struct cell_state {
    cell_config            cfg;
    slot_cell_control*     control = nullptr;
    slot_mailbox_client_id client  = no_slot_mailbox_client;
  };

  /// One actuation of a control.
  struct part {
    enum class state_t : uint8_t { waiting, applied, failed };

    unsigned       cell = 0;
    slot_actuation actuation;
    state_t        state = state_t::waiting;
    /// Per UE of the actuation, the channels that it added and that the controller did not hold before.
    std::array<uint64_t, MAX_LC_DELEGATION_UES> fresh{};
    /// For a set of DL grants: its slot of the control and the grants of that slot that it carries, in its order.
    unsigned              slot_index = 0;
    std::vector<unsigned> grant_indices;
  };

  /// One DL grant of a DL Scheduling Control and what became of it.
  struct grant_state {
    uint8_t grant_id = 0;
    /// Logical channels of the grant with the bytes asked for and the bytes scheduled.
    std::vector<uint8_t> lcids;
    std::vector<int64_t> requested;
    std::vector<int64_t> scheduled;
    /// Cause of clause 8.3.27 for the bytes that were not scheduled.
    int64_t cause = 0;
    /// Set once the fate of the grant is known.
    bool done     = false;
    bool executed = false;
    /// The transport block of the executed grant had no room for more.
    bool block_full = false;
    /// Name of what the scheduler or the executor found, for the log and the text of a refusal.
    const char* reason = nullptr;
    /// Controller that holds a logical channel of the grant, when it is another one.
    std::optional<uint64_t> holder;
  };

  /// One slot of a DL Scheduling Control.
  struct sched_slot {
    asn1::e2sm_llc::slot_info_s                      slot;
    int64_t                                          lead = 0;
    std::vector<grant_state>                         grants;
    unsigned                                         nof_csi_rs_bands = 0;
    std::vector<asn1::e2sm_llc::add_dl_alloc_item_s> additional;
    bool                                             has_additional = false;
  };

  /// Control that waits for the scheduler.
  struct pending_control {
    uint64_t               controller = 0;
    control_completion     on_complete;
    std::array<uint8_t, 8> received{};
    std::vector<part>      parts;
    unsigned               nof_waiting = 0;
    control_outcome        result;
    bool                   failed = false;
    /// For a DL Scheduling Control: its slots, the monotonic time of its reception and of the latest arrival that
    /// its first slot allowed, and whether a slot of it was decided.
    bool                    scheduling = false;
    std::vector<sched_slot> slots;
    int64_t                 received_monotonic_ns = 0;
    std::optional<int64_t>  first_deadline_ns;
    bool                    any_executed = false;
    /// Set once the outcome was handed over: the control stays to take back what its late actuations delegate.
    bool                                  answered = false;
    std::chrono::steady_clock::time_point deadline;
  };

  /// Key of a delegated logical channel: cell, DU UE index and LCID.
  static uint32_t channel_key(unsigned cell, unsigned ue_index, unsigned lcid) noexcept
  {
    return (cell << 24U) | (ue_index << 8U) | lcid;
  }

  /// Outcome that is ready to be handed to its receiver, outside the lock.
  struct completed_control {
    control_completion on_complete;
    control_outcome    result;
  };

  cell_state* find_cell(du_cell_index_t cell_index) noexcept;
  cell_state* find_cell(const asn1::e2sm::cgi_c& cgi) noexcept;
  /// Opens the mailbox client and the records of a cell. Returns false if the cell has no slot control.
  bool open_cell(cell_state& cell) noexcept;

  /// Executes a Logical Channel Handling Control. Returns true if the control waits for the scheduler.
  bool execute_lc_handling(const control_request&                    request,
                           const asn1::e2sm_llc::lc_handling_ctrl_s& control,
                           pending_control&                          pending,
                           uint64_t                                  id);

  /// Executes a DL Scheduling Control. Returns true if the control waits for the scheduler.
  bool execute_dl_scheduling(const control_request&                 request,
                             const asn1::e2sm_llc::dl_sched_ctrl_s& control,
                             pending_control&                       pending,
                             uint64_t                               id);

  /// Encodes the outcome of a DL Scheduling Control from what is known of its grants, and sets its result.
  void conclude_dl_scheduling(pending_control& control);

  void handle_grant_record(unsigned                        cell,
                           const slot_lc_control_record&   record,
                           std::vector<completed_control>& done) noexcept;

  /// Encodes the outcome of a Logical Channel Handling Control.
  std::vector<uint8_t> make_lc_handling_outcome(const std::array<uint8_t, 8>& received) const;

  void worker_loop() noexcept;
  /// Takes the outcomes and the records of every cell.
  void poll_cells(std::vector<completed_control>& done) noexcept;
  void
  handle_outcome(unsigned cell, const slot_actuation_outcome& outcome, std::vector<completed_control>& done) noexcept;
  void
  handle_record(unsigned cell, const slot_lc_control_record& record, std::vector<completed_control>& done) noexcept;
  /// Records in the table of owners what an applied actuation of a control changed.
  void apply_ownership(const pending_control& control, part& applied) noexcept;
  /// \brief Submits the actuation that releases the channels that an applied actuation of a failed control added
  /// and that the controller did not hold before, and forgets their owner.
  void roll_back(const part& applied) noexcept;
  /// Marks a control as failed, once.
  static void fail(pending_control& control, control_cause cause, std::string detail);
  /// Hands over the outcome of a control whose actuations all reported, and forgets it.
  void finish(std::map<uint64_t, pending_control>::iterator it, std::vector<completed_control>& done) noexcept;
  void check_deadlines(std::vector<completed_control>& done) noexcept;

  std::array<uint8_t, 8> received_timestamp() const noexcept;

  const control_config                      config;
  const std::shared_ptr<slot_control_plane> plane;
  const std::chrono::seconds                host_clock_utc_offset;

  mutable std::mutex      mutex;
  std::condition_variable wake;
  bool                    stopping = false;
  std::vector<cell_state> cells;
  ue_id_resolver*         resolver = nullptr;
  uint64_t                next_id  = 1;
  /// Controls that wait for the scheduler, by their identifier.
  std::map<uint64_t, pending_control> pending;
  /// Controller of each delegated logical channel.
  std::map<uint32_t, uint64_t> owners;
  control_stats                counters;
  std::thread                  worker;
};

} // namespace llc
} // namespace ocudu
