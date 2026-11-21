// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/instrumentation/seams/seam.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>

namespace ocudu {
namespace seams {

/// Counters of a bulk area since the process started.
struct seam_bulk_stats {
  /// Slots that producers took.
  uint64_t acquired = 0;
  /// Acquisitions that found no slot: the record was not made.
  uint64_t exhausted = 0;
  /// Acquisitions that asked for more octets than a slot holds.
  uint64_t too_large = 0;
  /// Slots taken back from a record that no consumer opened within the lease.
  uint64_t reclaimed = 0;
  /// Slots that a consumer found taken back or reused when it opened them.
  uint64_t expired = 0;
};

/// \brief Bulk storage of a seam whose records reference payloads too large for its ring.
///
/// The area is a fixed set of slots of equal size, allocated and touched when it is reserved, and kept for the life of
/// the process, as the rings of the seams are. A producer takes a slot, fills it, publishes it and emits a record that
/// names the slot and its generation; when the record does not reach the ring it gives the slot back. The consumer of
/// the record opens the slot, reads it and closes it. A published slot that no consumer opens within the lease of the
/// area goes back to the producers, so that a consumer that drops records (a tap that does not know the seam, a full
/// queue) cannot starve them; a consumer that opens such a slot late finds it gone.
///
/// Producers take and publish slots without locks and in a bounded number of steps: one pass over the slots, two at
/// most when no slot is free. They never allocate and never block.
class seam_bulk_area
{
public:
  /// Slot of the area that a producer holds.
  struct lease {
    uint32_t      slot       = 0;
    uint32_t      generation = 0;
    span<uint8_t> bytes;
  };

  /// [Implementation-defined] Time for which a published slot waits for its consumer.
  static constexpr std::chrono::milliseconds default_lease{50};

  /// \brief Returns the area of a seam, or nullptr when none was reserved.
  ///
  /// It costs one acquire load: producers call it behind the armed flag of their seam.
  static seam_bulk_area* of(seam_id id) noexcept;

  /// \brief Reserves the area of a seam.
  ///
  /// The first call allocates the area and touches its memory. A later call returns the area that exists when it has
  /// at least the requested slots of at least the requested size, and nullptr otherwise.
  /// \return The area, or nullptr when it cannot be allocated.
  static seam_bulk_area* reserve(seam_id id, unsigned nof_slots, size_t slot_bytes) noexcept;

  seam_bulk_area(unsigned nof_slots, size_t slot_bytes);
  ~seam_bulk_area();
  seam_bulk_area(const seam_bulk_area&)            = delete;
  seam_bulk_area& operator=(const seam_bulk_area&) = delete;

  /// Returns false when the memory of the area could not be allocated.
  bool valid() const noexcept { return storage != nullptr; }

  unsigned nof_slots() const noexcept { return slots_count; }
  size_t   slot_bytes() const noexcept { return slot_size; }

  /// \brief Takes a free slot for a payload of the given size.
  ///
  /// When no slot is free, the published slot whose lease ran out longest ago is taken back.
  /// \return The slot, whose span is \c bytes long, or nothing when the payload does not fit a slot or no slot is free.
  std::optional<lease> acquire(size_t bytes) noexcept;

  /// Marks a slot as written, from the time of the call on the lease runs.
  void publish(const lease& held) noexcept;

  /// Gives back a slot that a producer took or published and whose record did not reach the consumer.
  void cancel(const lease& held) noexcept;

  /// \brief Opens a published slot for reading.
  /// \return The octets of the slot, or an empty span when the slot is not the published slot of that generation any
  ///         more. The span stays valid until \c close().
  span<const uint8_t> open(uint32_t slot, uint32_t generation, size_t bytes) noexcept;

  /// Closes a slot that \c open() returned, and frees it.
  void close(uint32_t slot, uint32_t generation) noexcept;

  /// Frees a published slot that the consumer does not read.
  void discard(uint32_t slot, uint32_t generation) noexcept;

  /// Sets the lease of the published slots.
  void set_lease(std::chrono::nanoseconds duration) noexcept
  {
    lease_ns.store(static_cast<uint64_t>(duration.count()), std::memory_order_relaxed);
  }

  /// Number of slots that are not free.
  unsigned nof_busy() const noexcept;

  seam_bulk_stats stats() const noexcept;

private:
  struct slot_state;

  bool release(uint32_t slot, uint32_t generation, uint64_t from_status) noexcept;

  const unsigned                slots_count;
  const size_t                  slot_size;
  uint8_t*                      storage = nullptr;
  std::unique_ptr<slot_state[]> states;
  std::atomic<uint32_t>         next_slot{0};
  std::atomic<uint64_t>         lease_ns{std::chrono::nanoseconds(default_lease).count()};
  std::atomic<uint64_t>         nof_acquired{0};
  std::atomic<uint64_t>         nof_exhausted{0};
  std::atomic<uint64_t>         nof_too_large{0};
  std::atomic<uint64_t>         nof_reclaimed{0};
  std::atomic<uint64_t>         nof_expired{0};
};

} // namespace seams
} // namespace ocudu
