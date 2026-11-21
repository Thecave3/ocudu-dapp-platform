// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>

using namespace ocudu;
using namespace seams;

namespace {

/// Status of a slot, in the two low bits of its state word. The generation of the slot is in the other bits.
constexpr uint64_t status_free      = 0;
constexpr uint64_t status_writing   = 1;
constexpr uint64_t status_published = 2;
constexpr uint64_t status_reading   = 3;
constexpr uint64_t status_mask      = 3;

constexpr uint64_t make_state(uint32_t generation, uint64_t status)
{
  return (static_cast<uint64_t>(generation) << 2U) | status;
}

constexpr uint32_t generation_of(uint64_t state)
{
  return static_cast<uint32_t>(state >> 2U);
}

constexpr size_t area_alignment = 64;

uint64_t monotonic_now_ns() noexcept
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

/// Areas of the seams. Set once and never released while the process runs.
std::atomic<seam_bulk_area*> areas[nof_seams] = {};
std::mutex                   reserve_mutex;

} // namespace

struct seam_bulk_area::slot_state {
  std::atomic<uint64_t> state{make_state(0, status_free)};
  /// Monotonic time of the publication of the slot.
  std::atomic<uint64_t> published_ns{0};
};

seam_bulk_area* seam_bulk_area::of(seam_id id) noexcept
{
  return id < seam_id::count ? areas[static_cast<size_t>(id)].load(std::memory_order_acquire) : nullptr;
}

seam_bulk_area* seam_bulk_area::reserve(seam_id id, unsigned nof_slots, size_t slot_bytes) noexcept
{
  if (id >= seam_id::count or nof_slots == 0 or slot_bytes == 0) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(reserve_mutex);
  seam_bulk_area*             existing = areas[static_cast<size_t>(id)].load(std::memory_order_relaxed);
  if (existing != nullptr) {
    return existing->nof_slots() >= nof_slots and existing->slot_bytes() >= slot_bytes ? existing : nullptr;
  }
  auto* created = new (std::nothrow) seam_bulk_area(nof_slots, slot_bytes);
  if (created == nullptr) {
    return nullptr;
  }
  if (not created->valid()) {
    delete created;
    return nullptr;
  }
  areas[static_cast<size_t>(id)].store(created, std::memory_order_release);
  return created;
}

seam_bulk_area::seam_bulk_area(unsigned nof_slots, size_t slot_bytes) :
  slots_count(nof_slots), slot_size((slot_bytes + area_alignment - 1) / area_alignment * area_alignment)
{
  states.reset(new (std::nothrow) slot_state[slots_count]);
  if (states == nullptr) {
    return;
  }
  storage = static_cast<uint8_t*>(std::aligned_alloc(area_alignment, slot_size * slots_count));
  if (storage != nullptr) {
    // The pages are touched here, so that no producer takes a page fault on its first use of a slot.
    std::memset(storage, 0, slot_size * slots_count);
  }
}

seam_bulk_area::~seam_bulk_area()
{
  std::free(storage);
}

std::optional<seam_bulk_area::lease> seam_bulk_area::acquire(size_t bytes) noexcept
{
  if (bytes > slot_size) {
    nof_too_large.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  const uint32_t start = next_slot.fetch_add(1, std::memory_order_relaxed);
  // One pass for a free slot.
  for (unsigned i = 0; i != slots_count; ++i) {
    const uint32_t index = (start + i) % slots_count;
    uint64_t       state = states[index].state.load(std::memory_order_relaxed);
    if ((state & status_mask) != status_free) {
      continue;
    }
    const uint32_t generation = generation_of(state) + 1;
    if (states[index].state.compare_exchange_strong(
            state, make_state(generation, status_writing), std::memory_order_acquire, std::memory_order_relaxed)) {
      nof_acquired.fetch_add(1, std::memory_order_relaxed);
      return lease{index, generation, span<uint8_t>(storage + static_cast<size_t>(index) * slot_size, bytes)};
    }
  }
  // A second pass takes back the published slot whose lease ran out longest ago.
  const uint64_t now              = monotonic_now_ns();
  const uint64_t lease_t          = lease_ns.load(std::memory_order_relaxed);
  uint32_t       oldest           = slots_count;
  uint64_t       oldest_published = UINT64_MAX;
  uint64_t       oldest_state     = 0;
  for (unsigned index = 0; index != slots_count; ++index) {
    const uint64_t state = states[index].state.load(std::memory_order_acquire);
    if ((state & status_mask) != status_published) {
      continue;
    }
    const uint64_t published = states[index].published_ns.load(std::memory_order_relaxed);
    if (now >= published and now - published >= lease_t and published < oldest_published) {
      oldest           = index;
      oldest_published = published;
      oldest_state     = state;
    }
  }
  if (oldest != slots_count) {
    const uint32_t generation = generation_of(oldest_state) + 1;
    if (states[oldest].state.compare_exchange_strong(oldest_state,
                                                     make_state(generation, status_writing),
                                                     std::memory_order_acquire,
                                                     std::memory_order_relaxed)) {
      nof_reclaimed.fetch_add(1, std::memory_order_relaxed);
      nof_acquired.fetch_add(1, std::memory_order_relaxed);
      return lease{oldest, generation, span<uint8_t>(storage + static_cast<size_t>(oldest) * slot_size, bytes)};
    }
  }
  nof_exhausted.fetch_add(1, std::memory_order_relaxed);
  return std::nullopt;
}

void seam_bulk_area::publish(const lease& held) noexcept
{
  if (held.slot >= slots_count) {
    return;
  }
  states[held.slot].published_ns.store(monotonic_now_ns(), std::memory_order_relaxed);
  // The release orders the octets of the slot before its publication.
  states[held.slot].state.store(make_state(held.generation, status_published), std::memory_order_release);
}

bool seam_bulk_area::release(uint32_t slot, uint32_t generation, uint64_t from_status) noexcept
{
  if (slot >= slots_count) {
    return false;
  }
  uint64_t expected = make_state(generation, from_status);
  return states[slot].state.compare_exchange_strong(
      expected, make_state(generation, status_free), std::memory_order_release, std::memory_order_relaxed);
}

void seam_bulk_area::cancel(const lease& held) noexcept
{
  if (not release(held.slot, held.generation, status_published)) {
    release(held.slot, held.generation, status_writing);
  }
}

span<const uint8_t> seam_bulk_area::open(uint32_t slot, uint32_t generation, size_t bytes) noexcept
{
  if (slot >= slots_count or bytes > slot_size) {
    nof_expired.fetch_add(1, std::memory_order_relaxed);
    return {};
  }
  uint64_t expected = make_state(generation, status_published);
  if (not states[slot].state.compare_exchange_strong(
          expected, make_state(generation, status_reading), std::memory_order_acquire, std::memory_order_relaxed)) {
    nof_expired.fetch_add(1, std::memory_order_relaxed);
    return {};
  }
  return span<const uint8_t>(storage + static_cast<size_t>(slot) * slot_size, bytes);
}

void seam_bulk_area::close(uint32_t slot, uint32_t generation) noexcept
{
  release(slot, generation, status_reading);
}

void seam_bulk_area::discard(uint32_t slot, uint32_t generation) noexcept
{
  release(slot, generation, status_published);
}

unsigned seam_bulk_area::nof_busy() const noexcept
{
  unsigned busy = 0;
  for (unsigned i = 0; i != slots_count; ++i) {
    busy += (states[i].state.load(std::memory_order_relaxed) & status_mask) != status_free ? 1 : 0;
  }
  return busy;
}

seam_bulk_stats seam_bulk_area::stats() const noexcept
{
  seam_bulk_stats out;
  out.acquired  = nof_acquired.load(std::memory_order_relaxed);
  out.exhausted = nof_exhausted.load(std::memory_order_relaxed);
  out.too_large = nof_too_large.load(std::memory_order_relaxed);
  out.reclaimed = nof_reclaimed.load(std::memory_order_relaxed);
  out.expired   = nof_expired.load(std::memory_order_relaxed);
  return out;
}
