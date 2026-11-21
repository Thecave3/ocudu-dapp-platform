// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/instrumentation/seams/seam_registry.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>

using namespace ocudu;
using namespace seams;

namespace {

/// Static table of the seams, in \c seam_id order.
constexpr seam_descriptor seam_table[] = {
    {seam_id::seam_stats,
     "seam.stats",
     seam_layer::registry,
     seam_trigger::periodic,
     seam_cost::low,
     1,
     sizeof(seam_stats_record),
     256},
    {seam_id::slot_clock,
     "slot.clock",
     seam_layer::scheduler,
     seam_trigger::slot,
     seam_cost::medium,
     2,
     sizeof(slot_clock_record),
     1024},
    {seam_id::slot_control_applied,
     "slot.control_applied",
     seam_layer::scheduler,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(slot_control_applied_record),
     256},
    {seam_id::ue_identity,
     "ue.identity",
     seam_layer::du_manager,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(ue_identity_record),
     1024},
    {seam_id::fapi_dl_tti,
     "fapi.dl_tti",
     seam_layer::fapi,
     seam_trigger::slot,
     seam_cost::high,
     1,
     sizeof(fapi_dl_tti_record),
     4096},
    {seam_id::fapi_ul_tti,
     "fapi.ul_tti",
     seam_layer::fapi,
     seam_trigger::slot,
     seam_cost::high,
     1,
     sizeof(fapi_ul_tti_record),
     4096},
    {seam_id::fapi_ul_dci,
     "fapi.ul_dci",
     seam_layer::fapi,
     seam_trigger::slot,
     seam_cost::medium,
     1,
     sizeof(fapi_ul_dci_record),
     1024},
    {seam_id::fapi_tx_data,
     "fapi.tx_data",
     seam_layer::fapi,
     seam_trigger::slot,
     seam_cost::high,
     1,
     sizeof(fapi_tx_data_record),
     2048},
    {seam_id::fapi_crc,
     "fapi.crc",
     seam_layer::fapi,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(fapi_crc_record),
     2048},
    {seam_id::fapi_uci,
     "fapi.uci",
     seam_layer::fapi,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(fapi_uci_record),
     2048},
    {seam_id::fapi_srs,
     "fapi.srs",
     seam_layer::fapi,
     seam_trigger::event,
     seam_cost::medium,
     1,
     sizeof(fapi_srs_record),
     1024},
    {seam_id::fapi_rach,
     "fapi.rach",
     seam_layer::fapi,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(fapi_rach_record),
     256},
    {seam_id::fapi_rx_data,
     "fapi.rx_data",
     seam_layer::fapi,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(fapi_rx_data_record),
     2048},
    {seam_id::slice_allocation,
     "slice.allocation",
     seam_layer::scheduler,
     seam_trigger::slot,
     seam_cost::medium,
     1,
     sizeof(slice_allocation_record),
     2048},
    {seam_id::uci_csi_raw,
     "uci.csi_raw",
     seam_layer::mac,
     seam_trigger::event,
     seam_cost::medium,
     1,
     sizeof(uci_csi_raw_record),
     2048},
    {seam_id::rlc_dl_buffer_state,
     "rlc.dl_buffer_state",
     seam_layer::rlc,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(rlc_dl_buffer_state_record),
     4096},
    {seam_id::sched_input,
     "sched.input",
     seam_layer::scheduler,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(sched_input_record),
     4096},
    {seam_id::sched_harq,
     "sched.harq",
     seam_layer::scheduler,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(sched_harq_record),
     4096},
    {seam_id::ue_lifecycle,
     "ue.lifecycle",
     seam_layer::scheduler,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(ue_lifecycle_record),
     1024},
    {seam_id::rrc_procedure,
     "rrc.procedure",
     seam_layer::cu_cp,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(rrc_procedure_record),
     1024},
    {seam_id::ngap_procedure,
     "ngap.procedure",
     seam_layer::cu_cp,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(ngap_procedure_record),
     1024},
    {seam_id::e1ap_bearer,
     "e1ap.bearer",
     seam_layer::cu_cp,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(e1ap_bearer_record),
     1024},
    {seam_id::msg_copy,
     "msg.copy",
     seam_layer::cu_cp,
     seam_trigger::event,
     seam_cost::medium,
     1,
     sizeof(msg_copy_record),
     256},
    {seam_id::pdcp_dl,
     "pdcp.dl",
     seam_layer::pdcp,
     seam_trigger::periodic,
     seam_cost::medium,
     1,
     sizeof(pdcp_dl_record),
     4096},
    {seam_id::pdcp_ul,
     "pdcp.ul",
     seam_layer::pdcp,
     seam_trigger::periodic,
     seam_cost::medium,
     1,
     sizeof(pdcp_ul_record),
     4096},
    {seam_id::rlc_dl,
     "rlc.dl",
     seam_layer::rlc,
     seam_trigger::periodic,
     seam_cost::medium,
     1,
     sizeof(rlc_dl_record),
     4096},
    {seam_id::rlc_ul,
     "rlc.ul",
     seam_layer::rlc,
     seam_trigger::periodic,
     seam_cost::medium,
     1,
     sizeof(rlc_ul_record),
     4096},
    {seam_id::pdcp_event,
     "pdcp.event",
     seam_layer::pdcp,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(pdcp_event_record),
     16384},
    {seam_id::rlc_event,
     "rlc.event",
     seam_layer::rlc,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(rlc_event_record),
     16384},
    {seam_id::bearer_identity,
     "bearer.identity",
     seam_layer::cu_up,
     seam_trigger::event,
     seam_cost::low,
     1,
     sizeof(bearer_identity_record),
     1024},
    {seam_id::srs_raw,
     "srs.raw",
     seam_layer::phy,
     seam_trigger::event,
     seam_cost::high,
     1,
     sizeof(srs_raw_record),
     256},
};
static_assert(sizeof(seam_table) / sizeof(seam_table[0]) == nof_seams, "The seam table misses a seam");

/// The duration of one copy out of this many is measured.
constexpr uint64_t copy_sample_period = 64;

/// Attempts of a producer to claim a ring slot before it counts the record as dropped.
constexpr unsigned max_claim_attempts = 16;

constexpr size_t cache_line_bytes = 64;

/// Slot of a seam ring. The payload follows the header.
struct ring_slot {
  /// Position of the record that the slot holds plus one, or the position that the slot is free for.
  std::atomic<uint64_t> seq;
  seam_record_header    header;
};

constexpr uint64_t pack_filter(const seam_filter& filter)
{
  return static_cast<uint64_t>(filter.cell) | (static_cast<uint64_t>(filter.rnti) << 16U) |
         (static_cast<uint64_t>(filter.every_n == 0 ? 1 : filter.every_n) << 32U);
}

constexpr uint64_t pass_all_filter = pack_filter({});

/// State of one seam. The members are grouped by the thread that writes them.
struct seam_state {
  /// Ring storage. Set once by the first subscription and never released while the process runs.
  std::atomic<uint8_t*> ring{nullptr};
  uint64_t              mask   = 0;
  size_t                stride = 0;
  std::atomic<uint64_t> filter{pass_all_filter};
  std::atomic<uint32_t> nof_subscribers{0};

  /// Position of the next record. Shared by the producers.
  alignas(cache_line_bytes) std::atomic<uint64_t> tail{0};

  /// Counters written by the producers on the paths that do not copy.
  alignas(cache_line_bytes) std::atomic<uint64_t> dropped{0};
  std::atomic<uint64_t> filtered{0};
  std::atomic<uint64_t> decimation{0};

  /// Copy-time statistics, written for one record out of \c copy_sample_period.
  alignas(cache_line_bytes) std::atomic<uint64_t> copy_samples{0};
  std::atomic<uint64_t> copy_sum_ns{0};
  std::atomic<uint32_t> copy_max_ns{0};
  /// 64-bit: one sample out of \c copy_sample_period at 100k records/s would wrap 32 bits in about a month. The record
  /// of the statistics keeps 32-bit buckets, which saturate.
  std::atomic<uint64_t> copy_hist[nof_copy_time_buckets]{};

  /// Position of the next record to drain. Owned by the thread that holds \c draining.
  alignas(cache_line_bytes) uint64_t head = 0;
  std::atomic_flag draining               = ATOMIC_FLAG_INIT;

  ~seam_state() { std::free(ring.load(std::memory_order_relaxed)); }
};

seam_state states[nof_seams];

/// Serializes the subscriptions. Never taken by a producer.
std::mutex subscription_mutex;

ring_slot* slot_at(uint8_t* ring, const seam_state& state, uint64_t position)
{
  return reinterpret_cast<ring_slot*>(ring + (position & state.mask) * state.stride);
}

uint64_t monotonic_now_ns()
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

void record_copy_time(seam_state& state, uint64_t duration_ns, uint64_t count = 1)
{
  state.copy_samples.fetch_add(count, std::memory_order_relaxed);
  state.copy_sum_ns.fetch_add(duration_ns * count, std::memory_order_relaxed);
  const uint32_t clamped = duration_ns > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(duration_ns);
  // A lost update of the maximum between two producers is acceptable for a statistic.
  if (clamped > state.copy_max_ns.load(std::memory_order_relaxed)) {
    state.copy_max_ns.store(clamped, std::memory_order_relaxed);
  }
  unsigned bucket = 0;
  while (bucket != nof_copy_time_buckets - 1 && clamped >= copy_time_bucket_bounds_ns[bucket]) {
    ++bucket;
  }
  state.copy_hist[bucket].fetch_add(count, std::memory_order_relaxed);
}

} // namespace

std::atomic<uint8_t> seams::detail::armed_flags[nof_seams] = {};

void seams::detail::add_copy_time_samples(seam_id id, uint64_t duration_ns, uint64_t count) noexcept
{
  if (id < seam_id::count) {
    record_copy_time(states[static_cast<size_t>(id)], duration_ns, count);
  }
}

bool seams::detail::push(seam_id id, const seam_point& where, const void* payload, size_t payload_bytes) noexcept
{
  seam_state&    state = states[static_cast<size_t>(id)];
  uint8_t* const ring  = state.ring.load(std::memory_order_acquire);
  if (ring == nullptr) {
    return false;
  }

  const uint64_t filter = state.filter.load(std::memory_order_relaxed);
  if (filter != pass_all_filter) {
    const uint16_t cell    = static_cast<uint16_t>(filter);
    const uint16_t rnti    = static_cast<uint16_t>(filter >> 16U);
    const uint32_t every_n = static_cast<uint32_t>(filter >> 32U);
    if ((cell != seam_point::none && cell != where.cell) || (rnti != seam_point::none && rnti != where.rnti) ||
        (every_n > 1 && state.decimation.fetch_add(1, std::memory_order_relaxed) % every_n != 0)) {
      state.filtered.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
  }

  const uint64_t start_ns = monotonic_now_ns();

  // Claim one slot. The loop is bounded so that contention between producers cannot stall a real-time thread.
  uint64_t   position = state.tail.load(std::memory_order_relaxed);
  ring_slot* slot     = nullptr;
  for (unsigned attempt = 0; attempt != max_claim_attempts; ++attempt) {
    ring_slot*     candidate = slot_at(ring, state, position);
    const uint64_t seq       = candidate->seq.load(std::memory_order_acquire);
    const int64_t  diff      = static_cast<int64_t>(seq - position);
    if (diff == 0) {
      if (state.tail.compare_exchange_weak(position, position + 1, std::memory_order_relaxed)) {
        slot = candidate;
        break;
      }
    } else if (diff < 0) {
      // The ring is full.
      break;
    } else {
      position = state.tail.load(std::memory_order_relaxed);
    }
  }
  if (slot == nullptr) {
    state.dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  const seam_descriptor& desc  = seam_table[static_cast<size_t>(id)];
  const size_t           bytes = payload_bytes < desc.record_bytes ? payload_bytes : desc.record_bytes;
  seam_record_header&    hdr   = slot->header;
  hdr.monotonic_ns             = start_ns;
  hdr.sequence                 = static_cast<uint32_t>(position);
  hdr.seam                     = static_cast<uint16_t>(id);
  hdr.payload_bytes            = static_cast<uint16_t>(bytes);
  hdr.cell                     = where.cell;
  hdr.rnti                     = where.rnti;
  hdr.sfn                      = where.sfn;
  hdr.slot                     = where.slot;
  hdr.numerology               = where.numerology;
  hdr.flags                    = where.numerology != 0xff ? seam_record_header::flag_has_slot : 0;
  std::memset(hdr.reserved, 0, sizeof(hdr.reserved));
  std::memcpy(reinterpret_cast<uint8_t*>(slot) + sizeof(ring_slot), payload, bytes);
  slot->seq.store(position + 1, std::memory_order_release);

  if (position % copy_sample_period == 0) {
    record_copy_time(state, monotonic_now_ns() - start_ns);
  }
  return true;
}

seam_registry& seam_registry::instance() noexcept
{
  static seam_registry registry;
  return registry;
}

span<const seam_descriptor> seam_registry::descriptors() noexcept
{
  return span<const seam_descriptor>(seam_table);
}

const seam_descriptor* seam_registry::find(std::string_view name) noexcept
{
  for (const seam_descriptor& desc : seam_table) {
    if (name == desc.name) {
      return &desc;
    }
  }
  return nullptr;
}

bool seam_registry::arm(seam_id id) noexcept
{
  if (id >= seam_id::count) {
    return false;
  }
  seam_state&                 state = states[static_cast<size_t>(id)];
  std::lock_guard<std::mutex> lock(subscription_mutex);
  if (state.ring.load(std::memory_order_relaxed) == nullptr) {
    const seam_descriptor& desc = seam_table[static_cast<size_t>(id)];
    const size_t           stride =
        (sizeof(ring_slot) + desc.record_bytes + cache_line_bytes - 1) / cache_line_bytes * cache_line_bytes;
    auto* ring = static_cast<uint8_t*>(std::aligned_alloc(cache_line_bytes, stride * desc.ring_capacity));
    if (ring == nullptr) {
      return false;
    }
    std::memset(ring, 0, stride * desc.ring_capacity);
    state.mask   = desc.ring_capacity - 1;
    state.stride = stride;
    for (uint64_t i = 0; i != desc.ring_capacity; ++i) {
      new (ring + i * stride) ring_slot{};
      slot_at(ring, state, i)->seq.store(i, std::memory_order_relaxed);
    }
    state.ring.store(ring, std::memory_order_release);
  }
  if (state.nof_subscribers.fetch_add(1, std::memory_order_relaxed) == 0) {
    detail::armed_flags[static_cast<size_t>(id)].store(1, std::memory_order_release);
  }
  return true;
}

void seam_registry::disarm(seam_id id) noexcept
{
  if (id >= seam_id::count) {
    return;
  }
  seam_state&                 state = states[static_cast<size_t>(id)];
  std::lock_guard<std::mutex> lock(subscription_mutex);
  const uint32_t              count = state.nof_subscribers.load(std::memory_order_relaxed);
  if (count == 0) {
    return;
  }
  state.nof_subscribers.store(count - 1, std::memory_order_relaxed);
  if (count == 1) {
    detail::armed_flags[static_cast<size_t>(id)].store(0, std::memory_order_release);
  }
}

unsigned seam_registry::nof_subscribers(seam_id id) const noexcept
{
  return id < seam_id::count ? states[static_cast<size_t>(id)].nof_subscribers.load(std::memory_order_relaxed) : 0;
}

void seam_registry::set_filter(seam_id id, const seam_filter& filter) noexcept
{
  if (id < seam_id::count) {
    states[static_cast<size_t>(id)].filter.store(pack_filter(filter), std::memory_order_relaxed);
  }
}

size_t seam_registry::drain(seam_id id, seam_record_visitor& visitor, size_t max_records) noexcept
{
  if (id >= seam_id::count) {
    return 0;
  }
  seam_state& state = states[static_cast<size_t>(id)];
  if (state.draining.test_and_set(std::memory_order_acquire)) {
    return 0;
  }
  size_t         count = 0;
  uint8_t* const ring  = state.ring.load(std::memory_order_acquire);
  if (ring != nullptr) {
    for (; count != max_records; ++count) {
      ring_slot* slot = slot_at(ring, state, state.head);
      if (slot->seq.load(std::memory_order_acquire) != state.head + 1) {
        break;
      }
      visitor.on_record(
          slot->header,
          span<const uint8_t>(reinterpret_cast<const uint8_t*>(slot) + sizeof(ring_slot), slot->header.payload_bytes));
      // Free the slot for the producer that reaches it after one lap.
      slot->seq.store(state.head + state.mask + 1, std::memory_order_release);
      ++state.head;
    }
  }
  state.draining.clear(std::memory_order_release);
  return count;
}

seam_stats_record seam_registry::stats(seam_id id) const noexcept
{
  seam_stats_record out{};
  if (id >= seam_id::count) {
    return out;
  }
  const seam_state& state = states[static_cast<size_t>(id)];
  out.seam                = static_cast<uint16_t>(id);
  out.nof_subscribers     = static_cast<uint16_t>(state.nof_subscribers.load(std::memory_order_relaxed));
  out.filtered            = state.filtered.load(std::memory_order_relaxed);
  out.emitted             = state.tail.load(std::memory_order_relaxed);
  out.dropped             = state.dropped.load(std::memory_order_relaxed);
  out.hits                = out.filtered + out.emitted + out.dropped;
  out.copy_samples        = state.copy_samples.load(std::memory_order_relaxed);
  out.copy_sum_ns         = state.copy_sum_ns.load(std::memory_order_relaxed);
  out.copy_max_ns         = state.copy_max_ns.load(std::memory_order_relaxed);
  for (unsigned i = 0; i != nof_copy_time_buckets; ++i) {
    out.copy_hist[i] = static_cast<uint32_t>(
        std::min<uint64_t>(state.copy_hist[i].load(std::memory_order_relaxed), std::numeric_limits<uint32_t>::max()));
  }
  return out;
}
