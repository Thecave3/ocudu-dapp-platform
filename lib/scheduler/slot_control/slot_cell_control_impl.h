// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/mpmc_queue.h"
#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>

namespace ocudu {

/// DL grants of external schedulers that a cell holds for one slot, in the order of their arrival.
struct slot_dl_grant_batch {
  struct entry {
    slot_dl_grant grant;
    /// Request identifier of the actuation that carried the grant.
    uint64_t request_id;
    /// Slots after the HARQ-ACK of the grant during which its retransmission is left to the external scheduler.
    uint32_t retx_grace_slots;
  };

  unsigned nof_grants = 0;
  entry    grants[MAX_SLOT_DL_GRANTS];
};

/// Scheduler-side executor of the actuations of a cell. Called by the scheduler thread only.
class slot_actuation_handler
{
public:
  virtual ~slot_actuation_handler() = default;

  /// \brief Hands over the DL grants of external schedulers for the slot that the scheduler starts to decide.
  ///
  /// The batch stays valid until the scheduler starts the next slot.
  virtual void apply_dl_grants(const slot_dl_grant_batch& batch) noexcept { static_cast<void>(batch); }

  /// Applies an actuation to the cell.
  /// \return \c applied, \c applied_partially, or \c discarded when nothing was applied.
  virtual slot_actuation_result apply(const slot_actuation& actuation) noexcept = 0;

  /// Writes into \c baseline the actuation that restores the state that actuations of the given kind change.
  virtual void capture(slot_actuation_kind kind, slot_actuation& baseline) noexcept = 0;
};

namespace detail {

/// Bounded single-producer single-consumer ring of plain-data elements. It never allocates.
template <typename T, size_t N>
class slot_spsc_ring
{
  static_assert((N & (N - 1)) == 0, "The capacity is a power of two");

public:
  bool try_push(const T& value) noexcept
  {
    const uint32_t tail = tail_pos.load(std::memory_order_relaxed);
    if (tail - head_pos.load(std::memory_order_acquire) == N) {
      return false;
    }
    data[tail & (N - 1)] = value;
    tail_pos.store(tail + 1, std::memory_order_release);
    return true;
  }

  bool try_pop(T& value) noexcept
  {
    const uint32_t head = head_pos.load(std::memory_order_relaxed);
    if (head == tail_pos.load(std::memory_order_acquire)) {
      return false;
    }
    value = data[head & (N - 1)];
    head_pos.store(head + 1, std::memory_order_release);
    return true;
  }

private:
  alignas(64) std::atomic<uint32_t> head_pos{0};
  alignas(64) std::atomic<uint32_t> tail_pos{0};
  std::array<T, N> data{};
};

} // namespace detail

/// \brief Slot-synchronous state of one cell.
///
/// The methods of \c slot_cell_control serve the consumers. The remaining public methods belong to the scheduler
/// thread of the cell and never block.
class slot_cell_control_impl final : public slot_cell_control
{
public:
  explicit slot_cell_control_impl(du_cell_index_t cell_index_);

  // See interface for documentation.
  bool read_clock(slot_clock_reading& reading) const noexcept override;
  void set_timing_source(slot_timing_source source) noexcept override
  {
    timing_source.store(static_cast<uint8_t>(source), std::memory_order_relaxed);
  }
  void subscribe_snapshot() noexcept override;
  void unsubscribe_snapshot() noexcept override;
  void                   subscribe_snapshot(slot_snapshot_detail detail) noexcept override;
  void                   unsubscribe_snapshot(slot_snapshot_detail detail) noexcept override;
  bool                   read_snapshot(slot_snapshot& snapshot) const noexcept override;
  uint64_t               nof_snapshots() const noexcept override { return snapshot_seq.load(); }
  bool                   read_snapshot(uint64_t number, slot_snapshot& snapshot) const noexcept override;
  bool                   read_snapshot_clock(uint64_t number, slot_clock_reading& reading) const noexcept override;
  bool     set_lower_layers_snapshot_period(uint32_t nof_slots) noexcept override;
  uint64_t nof_lower_layers_snapshots() const noexcept override { return lower_layers_seq.load(); }
  bool     read_lower_layers_snapshot(uint64_t number, slot_lower_layers_snapshot& snapshot) const noexcept override;
  unsigned               minimum_lead_slots() const noexcept override;
  unsigned ul_grant_lead_slots() const noexcept override { return ul_grant_lead.load(std::memory_order_relaxed); }
  void                   set_minimum_lead_slots(unsigned nof_slots) noexcept override;
  slot_mailbox_client_id open_mailbox_client() noexcept override;
  slot_submit_result     submit(slot_mailbox_client_id client, const slot_actuation& actuation) noexcept override;
  size_t   poll_outcomes(slot_mailbox_client_id client, span<slot_actuation_outcome> outcomes) noexcept override;
  uint64_t nof_lost_outcomes(slot_mailbox_client_id client) const noexcept override;
  bool     set_actor(slot_actor& actor, const slot_actor_config& config) noexcept override;
  void     clear_actor() noexcept override;
  slot_actor_stats actor_stats() const noexcept override;
  bool             open_lc_control_records() noexcept override;
  size_t           poll_lc_control_records(span<slot_lc_control_record> records) noexcept override;
  uint64_t         nof_lost_lc_control_records() const noexcept override
  {
    return lc_records_lost.load(std::memory_order_relaxed);
  }
  bool             read_sensing_state(slot_sensing_state& state) const noexcept override;
  bool             mark_quiet_prbs(slot_point                         transmission_slot,
                                   const dapp::sensing_slot_schedule& configured,
                                   bool                               merge,
                                   span<uint8_t>                      quiet_prbs) const noexcept override;

  /// \brief Publishes the slot that the scheduler starts to decide and applies the actuations that target it.
  ///
  /// With an empty mailbox and no slot actor, the mailbox costs one relaxed load and one branch.
  void on_slot_start(slot_point_extended                   sl_tx,
                     std::chrono::steady_clock::time_point start_tp,
                     slot_actuation_handler&               handler) noexcept
  {
    const uint64_t monotonic_ns = publish_clock(sl_tx, start_tp);
    if (OCUDU_UNLIKELY(attention.load(std::memory_order_relaxed) != 0)) {
      run_mailbox(monotonic_ns, handler);
    }
  }

  /// Publishes the largest distance in slots between the decision of an uplink grant and its slot on the air.
  void set_ul_grant_lead_slots(unsigned nof_slots) noexcept
  {
    ul_grant_lead.store(nof_slots, std::memory_order_relaxed);
  }

  /// Drops the actuations that wait for a slot. The scheduler thread calls it when the cell stops.
  void on_cell_stop() noexcept;

  /// \brief Reports to a client the outcome of an actuation that \c submit() refused.
  ///
  /// For submitters that run on the scheduler thread and have no other way to answer their client. The outcome is
  /// \c target_slot_missed for a missed target and \c discarded otherwise.
  void report_refused(slot_mailbox_client_id    client,
                      const slot_actuation&     actuation,
                      const slot_submit_result& result) noexcept;

  /// Returns true if the records of the logical channel control have a reader. For the scheduler thread.
  bool lc_control_records_armed() const noexcept { return lc_records.load(std::memory_order_relaxed) != nullptr; }

  /// \brief Writes a record of the logical channel control, stamped with the slot that the scheduler last started.
  ///
  /// For the scheduler thread of the cell. The record is dropped and counted when the reader is too slow, and dropped
  /// when there is no reader.
  void push_lc_control_record(slot_lc_control_record& record) noexcept;

  /// Returns true if the snapshot of the slot has a reader.
  bool snapshot_armed() const noexcept { return snapshot_readers.load(std::memory_order_relaxed) != 0; }

  /// Returns the highest level of the snapshot that a reader needs. For a cell whose snapshot is armed.
  slot_snapshot_detail snapshot_detail() const noexcept
  {
    // The scheduler found the snapshot armed with a relaxed load. Pairs with the release of subscribe_snapshot(), so
    // that the level of a reader that armed it is seen here.
    std::atomic_thread_fence(std::memory_order_acquire);
    for (unsigned level = nof_slot_snapshot_details; level-- > 1;) {
      if (detail_readers[level].load(std::memory_order_relaxed) != 0) {
        return static_cast<slot_snapshot_detail>(level);
      }
    }
    return slot_snapshot_detail::summary;
  }

  /// \brief Opens the snapshot of the slot for writing and returns it.
  ///
  /// The header is zeroed. The lists keep stale entries beyond their counts.
  slot_snapshot& begin_snapshot() noexcept;

  /// Publishes the snapshot opened by \c begin_snapshot().
  void commit_snapshot() noexcept;

  /// \brief Returns true if the lower layers snapshot of the slot that the scheduler last started is due.
  ///
  /// Without a period it costs one relaxed load and one branch.
  bool lower_layers_snapshot_due() const noexcept
  {
    const uint32_t period = lower_layers_period.load(std::memory_order_relaxed);
    return OCUDU_UNLIKELY(period != 0) and current_slot().count() % period == 0;
  }

  /// \brief Opens the lower layers snapshot of the slot for writing and returns it.
  ///
  /// The header is zeroed. The lists keep stale entries beyond their counts.
  slot_lower_layers_snapshot& begin_lower_layers_snapshot() noexcept;

  /// Publishes the snapshot opened by \c begin_lower_layers_snapshot().
  void commit_lower_layers_snapshot() noexcept;

  /// Returns the last published snapshot, or nullptr if there is none. For the scheduler thread only.
  const slot_snapshot* last_snapshot() const noexcept
  {
    const uint64_t seq = snapshot_seq.load(std::memory_order_relaxed);
    return seq != 0 ? &snapshots[seq & snapshot_ring_mask] : nullptr;
  }

  /// Returns the slot that the scheduler last started. For the scheduler thread, after the first slot.
  slot_point_extended current_slot() const noexcept
  {
    return unpack_slot(clock[clock_seq.load(std::memory_order_relaxed) & 1U].slot.load(std::memory_order_relaxed));
  }

  /// Returns the count of the slot that the scheduler last started. For the scheduler thread, after the first slot.
  uint64_t current_slot_count() const noexcept
  {
    return clock[clock_seq.load(std::memory_order_relaxed) & 1U].slot_count.load(std::memory_order_relaxed);
  }

  du_cell_index_t cell_index() const noexcept { return cell_idx; }

private:
  /// [Implementation-defined] Capacity of the queue between the submitters and the scheduler.
  static constexpr size_t submit_ring_size = 64;
  /// [Implementation-defined] Largest number of actuations that wait for their target slot.
  static constexpr unsigned max_pending = 64;
  /// [Implementation-defined] Largest number of mailbox clients of a cell.
  static constexpr unsigned max_clients = 8;
  /// [Implementation-defined] Capacity of the outcome ring of a client.
  static constexpr size_t outcome_ring_size = 128;
  /// Number of kinds of actuations, plus one because the kinds start at one.
  static constexpr unsigned nof_kinds = 6;

  /// Bits of \c attention.
  static constexpr uint32_t attention_submitted = 1U << 0U;
  static constexpr uint32_t attention_waiting   = 1U << 1U;
  static constexpr uint32_t attention_actor     = 1U << 2U;

  /// DL grants of external schedulers for one slot, with the sets that they came in.
  struct grant_slot {
    struct set_info {
      uint64_t               request_id;
      slot_mailbox_client_id client;
    };

    /// Value of \c slot_count of an entry that holds nothing.
    static constexpr uint64_t no_slot = ~uint64_t{0};

    uint64_t            slot_count = no_slot;
    unsigned            nof_sets   = 0;
    set_info            sets[MAX_SLOT_DL_GRANTS];
    slot_dl_grant_batch batch;
  };
  using grant_table = std::array<grant_slot, SLOT_DL_GRANT_HORIZON>;

  /// Actuation with its resolved target.
  struct queued_actuation {
    slot_actuation actuation;
    /// Count of the target slot. Ignored for a next-slot target.
    uint64_t               target_count = 0;
    slot_mailbox_client_id client       = no_slot_mailbox_client;
  };

  /// Pending restoration of the state that a timed actuation replaced.
  struct revert_state {
    bool                   active       = false;
    uint64_t               due_count    = 0;
    uint64_t               request_id   = 0;
    uint64_t               target_count = 0;
    slot_mailbox_client_id client       = no_slot_mailbox_client;
    slot_actuation         baseline;
  };

  struct client_state {
    detail::slot_spsc_ring<slot_actuation_outcome, outcome_ring_size> outcomes;
    std::atomic<uint64_t>                                             nof_lost{0};
  };

  class actor_sink;

  /// Publishes the slot clock and returns the monotonic time of the start of the slot in nanoseconds.
  uint64_t publish_clock(slot_point_extended sl_tx, std::chrono::steady_clock::time_point start_tp) noexcept
  {
    const uint64_t monotonic_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(start_tp.time_since_epoch()).count());
    const uint32_t seq        = clock_seq.load(std::memory_order_relaxed);
    uint64_t       slot_count = 0;
    if (OCUDU_LIKELY(seq != 0)) {
      // A slot that does not advance still gets its own count, so that the count identifies one decision.
      const clock_entry& previous = clock[seq & 1U];
      const int          advance  = sl_tx - unpack_slot(previous.slot.load(std::memory_order_relaxed));
      slot_count                  = previous.slot_count.load(std::memory_order_relaxed) + (advance > 0 ? advance : 1);
    }

    // Write the entry that the readers do not use, then publish it. A reader of the reading before last may still copy
    // that entry: its writes must not become visible before the last count, or the reader would find that count
    // unchanged after a torn copy. Pairs with the fence of read_clock_without_realtime().
    std::atomic_thread_fence(std::memory_order_release);
    clock_entry& entry = clock[(seq + 1) & 1U];
    entry.slot.store(pack_slot(sl_tx), std::memory_order_relaxed);
    entry.slot_count.store(slot_count, std::memory_order_relaxed);
    entry.monotonic_ns.store(monotonic_ns, std::memory_order_relaxed);
    clock_seq.store(seq + 1);

    OCUDU_SEAM(slot_clock, emit_clock_record(slot_count, monotonic_ns));
    return monotonic_ns;
  }

  /// Slow path of \c on_slot_start().
  void run_mailbox(uint64_t monotonic_ns, slot_actuation_handler& handler) noexcept;
  void run_actor(uint64_t monotonic_ns) noexcept;
  /// Inserts an actuation in the pending list, or reports why it cannot wait.
  bool insert_pending(const queued_actuation& entry, uint64_t now_count, uint64_t monotonic_ns) noexcept;
  void apply(const queued_actuation& entry,
             uint64_t                now_count,
             uint64_t                monotonic_ns,
             slot_actuation_handler& handler) noexcept;
  void report(slot_mailbox_client_id client,
              uint64_t               request_id,
              slot_actuation_kind    kind,
              slot_actuation_result  result,
              uint64_t               target_count,
              uint64_t               now_count,
              uint64_t               monotonic_ns) noexcept;
  void emit_outcome_record(const slot_actuation_outcome& outcome, slot_mailbox_client_id client) const noexcept;
  /// Keeps the grants of a set for their slot, or reports why the cell does not.
  void store_dl_grants(const queued_actuation& entry, uint64_t now_count, uint64_t monotonic_ns) noexcept;
  /// Hands the grants of the slot to the scheduler, and reports the sets whose slot the scheduler skipped.
  void run_dl_grants(uint64_t now_count, uint64_t monotonic_ns, slot_actuation_handler& handler) noexcept;
  /// Reports one result for every set of a slot and empties the slot.
  void
  finish_grant_slot(grant_slot& slot, slot_actuation_result result, uint64_t now_count, uint64_t monotonic_ns) noexcept;
  /// Part of \c mark_quiet_prbs() for a cell in whose slots an entry of the sensing state may hold. Kept out of line
  /// so that the short path of a cell without one stays short.
  [[gnu::noinline]] bool mark_quiet_prbs_in_use(slot_point                         transmission_slot,
                                              const dapp::sensing_slot_schedule& configured,
                                              bool                               merge,
                                              span<uint8_t>                      quiet_prbs) const noexcept;
  /// Applies an actuation that changes the sensing state of the cell, which the mailbox itself keeps.
  void apply_sensing(const slot_actuation& actuation, uint64_t now_count) noexcept;
  /// Publishes a change of the sensing state to the readers on other threads.
  template <typename Change>
  void change_sensing(Change&& change) noexcept
  {
    sensing_seq.store(sensing_seq.load(std::memory_order_relaxed) + 1);
    // The writes of the change must not become visible before the odd count: a reader that finds the even count
    // before and after its copy would otherwise keep a torn state. Pairs with the fence of read_sensing_state().
    std::atomic_thread_fence(std::memory_order_release);
    change(sensing);
    ++sensing.generation;
    sensing_seq.store(sensing_seq.load(std::memory_order_relaxed) + 1);
    // The scheduler looks at the state only while an entry of it holds in a slot that it can still allocate.
    sensing_busy_until = sensing.busy_until();
    sensing_in_use.store(sensing_busy_until > current_slot_count() ? 1 : 0, std::memory_order_relaxed);
  }
  /// Resolves the target of an actuation against a slot and its count.
  static bool
  resolve_target(const slot_target& target, slot_point_extended now, uint64_t now_count, int64_t& lead) noexcept;
  struct clock_entry {
    /// Numerology and extended slot count.
    std::atomic<uint64_t> slot{0};
    std::atomic<uint64_t> slot_count{0};
    std::atomic<uint64_t> monotonic_ns{0};
  };

  void emit_clock_record(uint64_t slot_count, uint64_t monotonic_ns) const noexcept;
  /// Reads the slot clock without the wall-clock time, which costs two clock reads.
  bool read_clock_without_realtime(slot_clock_reading& reading) const noexcept;
  /// Fills the wall-clock and TAI times of a reading from its monotonic time, and its synchronisation state.
  void fill_time_reference(slot_clock_reading& reading) const noexcept;

  static uint64_t pack_slot(slot_point_extended slot) noexcept
  {
    return (static_cast<uint64_t>(slot.numerology()) << 32U) | slot.count();
  }

  static slot_point_extended unpack_slot(uint64_t packed) noexcept
  {
    return slot_point_extended{to_subcarrier_spacing(static_cast<unsigned>(packed >> 32U)),
                               static_cast<uint32_t>(packed)};
  }

  const du_cell_index_t cell_idx;
  /// Source of the slot boundaries, a value of \c slot_timing_source.
  std::atomic<uint8_t> timing_source{0};

  /// \brief Slot clock: number of published readings and the two entries that hold the last two of them.
  ///
  /// Reading \c n lives in entry \c n modulo two. The scheduler overwrites an entry one slot after it published the
  /// other one, thus a reader that finds the same count before and after its copy holds a consistent reading.
  ///
  /// The clock and the flags that the scheduler reads every slot share one cache line. The consumers write that line
  /// only when they subscribe.
  alignas(64) std::atomic<uint32_t> clock_seq{0};
  /// Number of readers of the snapshots. Written by the consumers only.
  std::atomic<uint32_t> snapshot_readers{0};
  /// Number of readers of the snapshots by the level that they need. Written by the consumers only.
  std::array<std::atomic<uint32_t>, nof_slot_snapshot_details> detail_readers{};
  /// Period of the lower layers snapshots in slots, or zero. Written by its owner only.
  std::atomic<uint32_t> lower_layers_period{0};
  clock_entry           clock[2];
  /// Reasons for the scheduler to run the mailbox at the start of a slot.
  std::atomic<uint32_t> attention{0};

  /// Entries of the snapshot ring: the snapshots that a reader can copy and the one that the scheduler writes.
  static constexpr uint64_t snapshot_ring_size = SLOT_SNAPSHOT_HISTORY + 1;
  static constexpr uint64_t snapshot_ring_mask = snapshot_ring_size - 1;
  static_assert((snapshot_ring_size & snapshot_ring_mask) == 0, "The size of the snapshot ring is a power of two");

  /// \brief Number of published snapshots and the ring that holds the last of them.
  ///
  /// Snapshot \c n lives in entry \c n modulo the size of the ring. The scheduler writes the entry after the one that
  /// it published last, thus a reader holds a consistent copy of snapshot \c n if the count is less than
  /// \c SLOT_SNAPSHOT_HISTORY ahead of \c n after the copy.
  alignas(64) std::atomic<uint64_t> snapshot_seq{0};
  const std::unique_ptr<slot_snapshot[]> snapshots;

  /// Entries of the ring of lower layers snapshots.
  static constexpr uint64_t lower_layers_ring_size = SLOT_LOWER_LAYERS_HISTORY + 1;
  static constexpr uint64_t lower_layers_ring_mask = lower_layers_ring_size - 1;
  static_assert((lower_layers_ring_size & lower_layers_ring_mask) == 0, "The size of the ring is a power of two");

  /// \brief Number of published lower layers snapshots and the ring that holds the last of them.
  ///
  /// The ring follows the rule of the ring of slot snapshots. It is allocated when a period is first set, before the
  /// scheduler sees the period.
  std::atomic<uint64_t>                         lower_layers_seq{0};
  std::unique_ptr<slot_lower_layers_snapshot[]> lower_layers_snapshots;

  /// [Implementation-defined] Capacity of the ring of records of the logical channel control.
  static constexpr size_t lc_record_ring_size = 128;
  using lc_record_ring                        = detail::slot_spsc_ring<slot_lc_control_record, lc_record_ring_size>;

  /// Ring of records of the logical channel control, or null while the cell has no reader of them. The reader
  /// allocates it once and the cell keeps it.
  std::atomic<lc_record_ring*>    lc_records{nullptr};
  std::unique_ptr<lc_record_ring> lc_records_storage;
  std::atomic<uint64_t>           lc_records_lost{0};

  /// Mailbox state shared with the submitters.
  std::atomic<uint32_t> min_lead_slots{1};
  std::atomic<uint32_t> ul_grant_lead{0};
  std::atomic<uint32_t> nof_clients{0};
  /// Actuations on their way to the scheduler thread. Lock-free, so that a submitter may be a real-time thread.
  concurrent_queue<queued_actuation, concurrent_queue_policy::lockfree_mpmc, concurrent_queue_wait_policy::non_blocking>
                                                             submitted{submit_ring_size};
  std::array<client_state, max_clients>                      clients;

  /// Mailbox state owned by the scheduler thread: the actuations that wait, ordered by target slot.
  std::array<queued_actuation, max_pending> pending;
  /// Indices into \c pending in the order of application.
  std::array<uint8_t, max_pending> pending_order{};
  unsigned                         nof_pending = 0;
  /// Bit \c i is set when entry \c i of \c pending is free.
  uint64_t                            pending_free = ~uint64_t{0};
  std::array<revert_state, nof_kinds> reverts;

  /// \brief DL grants of external schedulers by slot: the grants of the slot with count \c n are in entry \c n modulo
  /// the horizon. Null until the first grant set is submitted; the submitter allocates it and the cell keeps it.
  std::atomic<grant_table*>    dl_grants{nullptr};
  std::unique_ptr<grant_table> dl_grants_storage;
  std::mutex                   dl_grants_mutex;
  /// Number of entries of the table that hold grants, and count of the last slot whose entry was looked at. Owned by
  /// the scheduler thread.
  unsigned nof_grant_slots     = 0;
  uint64_t grant_checked_count = 0;

  /// Sensing state that the actuations of the kinds quiet_window and sensing_schedule set. The scheduler thread
  /// writes it between two increments of \c sensing_seq, which is odd during a write.
  slot_sensing_state    sensing;
  std::atomic<uint64_t> sensing_seq{0};
  /// Nonzero while an entry of the sensing state holds in the slot that the scheduler decides or in a later one.
  /// The scheduler thread clears it in \c mark_quiet_prbs() once the slot count reaches \c sensing_busy_until.
  mutable std::atomic<uint32_t> sensing_in_use{0};
  /// Slot count from which no entry of the sensing state holds. Owned by the scheduler thread.
  uint64_t sensing_busy_until = 0;
  /// Sensing state to restore when the validity of a timed actuation of each of the two kinds expires.
  slot_quiet_window     quiet_baseline;
  slot_sensing_schedule schedule_baseline;

  /// Slot actor of the cell and its limits.
  std::mutex               actor_mutex;
  std::atomic<slot_actor*> actor{nullptr};
  std::atomic<bool>        actor_running{false};
  std::atomic<int64_t>     actor_budget_ns{0};
  std::atomic<uint32_t>    actor_max_overruns{0};
  std::atomic<bool>        actor_needs_snapshot{false};
  std::atomic<uint8_t>     actor_client{no_slot_mailbox_client};
  std::atomic<uint64_t>    actor_calls{0};
  std::atomic<uint64_t>    actor_overruns{0};
  std::atomic<uint64_t>    actor_max_call_ns{0};
  std::atomic<bool>        actor_tripped{false};
  unsigned                 actor_consecutive_overruns = 0;
};

} // namespace ocudu
