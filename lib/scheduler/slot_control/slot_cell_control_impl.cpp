// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "slot_cell_control_impl.h"
#include "host_time_sync.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>
#include <type_traits>

using namespace ocudu;

namespace {

/// Attempts of a reader to copy a consistent value before it gives up.
constexpr unsigned max_read_attempts = 8;

uint64_t monotonic_now_ns()
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

uint64_t realtime_now_ns()
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
}

/// Maps a monotonic time stamp of the recent past onto the wall clock.
uint64_t to_realtime_ns(uint64_t monotonic_ns)
{
  return realtime_now_ns() - (monotonic_now_ns() - monotonic_ns);
}

#if defined(__SANITIZE_THREAD__)
/// Copy that the thread sanitizer does not see: the interceptor of memcpy ignores the attribute of its caller.
__attribute__((no_sanitize("thread"), noinline, optimize("no-tree-loop-distribute-patterns"))) void
racy_copy(void* dst, const void* src, size_t nof_bytes) noexcept
{
  auto*       out = static_cast<unsigned char*>(dst);
  const auto* in  = static_cast<const unsigned char*>(src);
  for (size_t i = 0; i != nof_bytes; ++i) {
    out[i] = in[i];
  }
}
#else
void racy_copy(void* dst, const void* src, size_t nof_bytes) noexcept
{
  std::memcpy(dst, src, nof_bytes);
}
#endif

/// \brief Copies the header of a snapshot and the used part of its lists.
///
/// The source may change during the copy. The caller validates the copy with the publication count, thus the list
/// counts are clamped here and the race is hidden from the thread sanitizer.
__attribute__((no_sanitize("thread"))) void copy_snapshot(slot_snapshot& dst, const slot_snapshot& src) noexcept
{
  racy_copy(&dst, &src, offsetof(slot_snapshot, slices));
  dst.nof_slices    = std::min<uint16_t>(dst.nof_slices, MAX_SLOT_SNAPSHOT_SLICES);
  dst.nof_dl_grants = std::min<uint16_t>(dst.nof_dl_grants, MAX_SLOT_SNAPSHOT_GRANTS);
  dst.nof_ul_grants = std::min<uint16_t>(dst.nof_ul_grants, MAX_SLOT_SNAPSHOT_GRANTS);
  dst.nof_ues       = std::min<uint16_t>(dst.nof_ues, MAX_SLOT_SNAPSHOT_UES);
  racy_copy(dst.slices, src.slices, dst.nof_slices * sizeof(slot_snapshot_slice));
  racy_copy(dst.dl_grants, src.dl_grants, dst.nof_dl_grants * sizeof(slot_snapshot_grant));
  racy_copy(dst.ul_grants, src.ul_grants, dst.nof_ul_grants * sizeof(slot_snapshot_grant));
  racy_copy(dst.ues, src.ues, dst.nof_ues * sizeof(slot_snapshot_ue));
}

/// Copies the slot clock of a snapshot that the scheduler may be overwriting. The caller validates the copy.
__attribute__((no_sanitize("thread"))) void copy_snapshot_clock(slot_clock_reading&  dst,
                                                                const slot_snapshot& src) noexcept
{
  racy_copy(&dst, &src.clock, sizeof(dst));
}

/// Copies the header of a lower layers snapshot and the used part of its lists, as \c copy_snapshot() does.
__attribute__((no_sanitize("thread"))) void copy_lower_layers_snapshot(slot_lower_layers_snapshot&       dst,
                                                                       const slot_lower_layers_snapshot& src) noexcept
{
  racy_copy(&dst, &src, offsetof(slot_lower_layers_snapshot, ues));
  dst.nof_ues = std::min<uint16_t>(dst.nof_ues, MAX_SLOT_LOWER_LAYERS_UES);
  dst.nof_lcs = std::min<uint16_t>(dst.nof_lcs, MAX_SLOT_LOWER_LAYERS_LCS);
  racy_copy(dst.ues, src.ues, dst.nof_ues * sizeof(slot_lower_layers_ue));
  racy_copy(dst.lcs, src.lcs, dst.nof_lcs * sizeof(slot_lower_layers_lc));
}

} // namespace

slot_cell_control_impl::slot_cell_control_impl(du_cell_index_t cell_index_) :
  cell_idx(cell_index_), snapshots(std::make_unique<slot_snapshot[]>(snapshot_ring_size))
{
}

bool slot_cell_control_impl::read_clock_without_realtime(slot_clock_reading& reading) const noexcept
{
  for (unsigned attempt = 0; attempt != max_read_attempts; ++attempt) {
    const uint32_t seq = clock_seq.load();
    if (seq == 0) {
      return false;
    }
    const clock_entry& entry        = clock[seq & 1U];
    const uint64_t     packed_slot  = entry.slot.load(std::memory_order_relaxed);
    const uint64_t     count        = entry.slot_count.load(std::memory_order_relaxed);
    const uint64_t     monotonic_ns = entry.monotonic_ns.load(std::memory_order_relaxed);
    // The check below must not run ahead of the loads above.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (clock_seq.load() != seq) {
      continue;
    }
    reading.slot         = to_slot_time(unpack_slot(packed_slot));
    reading.slot_count   = count;
    reading.monotonic_ns = monotonic_ns;
    reading.realtime_ns  = 0;
    return true;
  }
  return false;
}

bool slot_cell_control_impl::read_clock(slot_clock_reading& reading) const noexcept
{
  if (not read_clock_without_realtime(reading)) {
    return false;
  }
  // The callers of this method are not real-time threads: the kernel is asked at most once a second.
  host_time_sync::refresh_if_stale(monotonic_now_ns());
  fill_time_reference(reading);
  return true;
}

void slot_cell_control_impl::fill_time_reference(slot_clock_reading& reading) const noexcept
{
  reading.realtime_ns             = to_realtime_ns(reading.monotonic_ns);
  const host_time_sync_state sync = host_time_sync::load();
  reading.timing_source           = static_cast<slot_timing_source>(timing_source.load(std::memory_order_relaxed));
  reading.max_error_us            = sync.max_error_us;
  reading.sync_flags =
      (sync.synchronised ? slot_clock_sync::synchronised : 0U) | (sync.tai_known ? slot_clock_sync::tai_known : 0U);
  reading.tai_ns = 0;
  if (sync.synchronised and sync.tai_known) {
    reading.tai_ns = reading.realtime_ns + static_cast<uint64_t>(sync.tai_offset_s) * 1'000'000'000ULL;
  }
}

namespace {

/// Decrements a count of readers that never goes below zero.
void release_reader(std::atomic<uint32_t>& readers) noexcept
{
  uint32_t count = readers.load(std::memory_order_relaxed);
  while (count != 0 && not readers.compare_exchange_weak(count, count - 1, std::memory_order_relaxed)) {
  }
}

} // namespace

void slot_cell_control_impl::subscribe_snapshot() noexcept
{
  subscribe_snapshot(slot_snapshot_detail::full);
}

void slot_cell_control_impl::unsubscribe_snapshot() noexcept
{
  unsubscribe_snapshot(slot_snapshot_detail::full);
}

void slot_cell_control_impl::subscribe_snapshot(slot_snapshot_detail detail) noexcept
{
  // The level is counted first: the scheduler reads it only when the snapshot is armed, and the release makes the level
  // visible to a scheduler that sees the snapshot armed by this reader.
  detail_readers[static_cast<unsigned>(detail)].fetch_add(1, std::memory_order_relaxed);
  snapshot_readers.fetch_add(1, std::memory_order_release);
}

void slot_cell_control_impl::unsubscribe_snapshot(slot_snapshot_detail detail) noexcept
{
  release_reader(snapshot_readers);
  release_reader(detail_readers[static_cast<unsigned>(detail)]);
}

bool slot_cell_control_impl::read_snapshot(slot_snapshot& snapshot) const noexcept
{
  for (unsigned attempt = 0; attempt != max_read_attempts; ++attempt) {
    const uint64_t seq = snapshot_seq.load();
    if (seq == 0) {
      return false;
    }
    if (read_snapshot(seq, snapshot)) {
      return true;
    }
  }
  return false;
}

bool slot_cell_control_impl::read_sensing_state(slot_sensing_state& state) const noexcept
{
  static_assert(std::is_trivially_copyable_v<slot_sensing_state>, "the sensing state is copied bytewise");
  for (unsigned attempt = 0; attempt != 8; ++attempt) {
    const uint64_t before = sensing_seq.load(std::memory_order_acquire);
    if ((before & 1U) != 0) {
      continue;
    }
    // The scheduler may be changing the state: the count below rejects a torn copy.
    racy_copy(&state, &sensing, sizeof(state));
    // The check below must not run ahead of the copy. Pairs with the fence of change_sensing().
    std::atomic_thread_fence(std::memory_order_acquire);
    if (sensing_seq.load(std::memory_order_relaxed) == before) {
      return true;
    }
  }
  return false;
}

bool slot_cell_control_impl::read_snapshot(uint64_t number, slot_snapshot& snapshot) const noexcept
{
  const uint64_t seq = snapshot_seq.load();
  if (number == 0 or number > seq or seq - number >= SLOT_SNAPSHOT_HISTORY) {
    return false;
  }
  copy_snapshot(snapshot, snapshots[number & snapshot_ring_mask]);
  // The check below must not run ahead of the copy.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  // The scheduler writes the entry of this snapshot once it has published SLOT_SNAPSHOT_HISTORY newer ones.
  return snapshot_seq.load() - number < SLOT_SNAPSHOT_HISTORY;
}

bool slot_cell_control_impl::read_snapshot_clock(uint64_t number, slot_clock_reading& reading) const noexcept
{
  const uint64_t seq = snapshot_seq.load();
  if (number == 0 or number > seq or seq - number >= SLOT_SNAPSHOT_HISTORY) {
    return false;
  }
  copy_snapshot_clock(reading, snapshots[number & snapshot_ring_mask]);
  // The check below must not run ahead of the copy.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return snapshot_seq.load() - number < SLOT_SNAPSHOT_HISTORY;
}

bool slot_cell_control_impl::set_lower_layers_snapshot_period(uint32_t nof_slots) noexcept
{
  if (nof_slots != 0 and lower_layers_snapshots == nullptr) {
    // The scheduler reads the ring only once it has seen a period, which is stored after the ring exists.
    lower_layers_snapshots.reset(new (std::nothrow) slot_lower_layers_snapshot[lower_layers_ring_size]);
    if (lower_layers_snapshots == nullptr) {
      return false;
    }
  }
  lower_layers_period.store(nof_slots);
  return true;
}

bool slot_cell_control_impl::read_lower_layers_snapshot(uint64_t                    number,
                                                        slot_lower_layers_snapshot& snapshot) const noexcept
{
  const uint64_t seq = lower_layers_seq.load();
  if (number == 0 or number > seq or seq - number >= SLOT_LOWER_LAYERS_HISTORY) {
    return false;
  }
  copy_lower_layers_snapshot(snapshot, lower_layers_snapshots[number & lower_layers_ring_mask]);
  // The check below must not run ahead of the copy above.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  // The scheduler writes the entry of this snapshot once it has published SLOT_LOWER_LAYERS_HISTORY newer ones.
  return lower_layers_seq.load() - number < SLOT_LOWER_LAYERS_HISTORY;
}

slot_lower_layers_snapshot& slot_cell_control_impl::begin_lower_layers_snapshot() noexcept
{
  // The owner of the period creates the ring on its own thread before it stores the period, and
  // lower_layers_snapshot_due() reads the period relaxed: this load makes the ring and its entries visible here.
  (void)lower_layers_period.load(std::memory_order_acquire);
  slot_lower_layers_snapshot& entry =
      lower_layers_snapshots[(lower_layers_seq.load(std::memory_order_relaxed) + 1) & lower_layers_ring_mask];
  std::memset(static_cast<void*>(&entry), 0, offsetof(slot_lower_layers_snapshot, ues));
  return entry;
}

void slot_cell_control_impl::commit_lower_layers_snapshot() noexcept
{
  lower_layers_seq.store(lower_layers_seq.load(std::memory_order_relaxed) + 1);
  // The next write to the entry of the oldest snapshot must not become visible before this publication, as in
  // commit_snapshot(). Pairs with the fence of read_lower_layers_snapshot().
  std::atomic_thread_fence(std::memory_order_release);
}

slot_snapshot& slot_cell_control_impl::begin_snapshot() noexcept
{
  slot_snapshot& entry = snapshots[(snapshot_seq.load(std::memory_order_relaxed) + 1) & snapshot_ring_mask];
  std::memset(static_cast<void*>(&entry), 0, offsetof(slot_snapshot, slices));
  return entry;
}

void slot_cell_control_impl::commit_snapshot() noexcept
{
  snapshot_seq.store(snapshot_seq.load(std::memory_order_relaxed) + 1);
  // The next write to the other entry must not become visible before this publication.
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

void slot_cell_control_impl::emit_clock_record(uint64_t slot_count, uint64_t monotonic_ns) const noexcept
{
  const slot_time    slot = to_slot_time(current_slot());
  slot_clock_reading reading;
  reading.monotonic_ns = monotonic_ns;
  // The synchronisation state is the cached one: the scheduler thread does not ask the kernel.
  fill_time_reference(reading);

  seams::slot_clock_record record{};
  record.slot_count    = slot_count;
  record.monotonic_ns  = monotonic_ns;
  record.realtime_ns   = reading.realtime_ns;
  record.hyper_sfn     = slot.hyper_sfn;
  record.sfn           = slot.sfn;
  record.slot          = slot.slot;
  record.numerology    = slot.numerology;
  record.sync_flags    = reading.sync_flags;
  record.tai_ns        = reading.tai_ns;
  record.max_error_us  = reading.max_error_us;
  record.timing_source = static_cast<uint8_t>(reading.timing_source);

  seams::seam_point where;
  where.cell       = static_cast<uint16_t>(cell_idx);
  where.sfn        = slot.sfn;
  where.slot       = slot.slot;
  where.numerology = slot.numerology;
  seams::emit(record, where);
}
