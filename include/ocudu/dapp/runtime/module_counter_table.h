// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace ocudu::dapp {

/// One counter that a native module pushed with the metric_add callback of the host.
struct module_counter_sample {
  uint32_t id{};
  uint64_t value{};
};

/// Counters of one native instance, as the management plane reads them.
struct module_counter_snapshot {
  std::vector<module_counter_sample> counters;
  /// Additions refused because the table held \c module_counter_table::capacity other ids.
  uint64_t dropped{};
};

/// \brief Fixed table of the counters that one native module pushes with metric_add.
///
/// \c add() is lock-free, allocation-free and bounded (at most \c capacity probes), so a module may call it from the
/// invocation path. The first \c capacity distinct ids get a slot; later ids are counted in \c dropped and not
/// stored, as the host API allows ("drops under pressure").
class module_counter_table
{
public:
  static constexpr unsigned capacity = 64;

  void add(uint32_t id, uint64_t value) noexcept
  {
    // The key of a used slot is the id with bit 32 set, so that id 0 is a valid id and 0 marks an empty slot.
    const uint64_t key   = (uint64_t{1} << 32U) | id;
    unsigned       index = static_cast<unsigned>((id * 2654435761U) >> 26U) % capacity;
    for (unsigned probe = 0; probe != capacity; ++probe, index = (index + 1) % capacity) {
      slot&    entry   = slots[index];
      uint64_t current = entry.key.load(std::memory_order_acquire);
      if (current == 0 &&
          entry.key.compare_exchange_strong(current, key, std::memory_order_acq_rel, std::memory_order_acquire)) {
        current = key;
      }
      if (current == key) {
        entry.value.fetch_add(value, std::memory_order_relaxed);
        return;
      }
    }
    nof_dropped.fetch_add(1, std::memory_order_relaxed);
  }

  module_counter_snapshot snapshot() const
  {
    module_counter_snapshot result;
    for (const slot& entry : slots) {
      const uint64_t key = entry.key.load(std::memory_order_acquire);
      if (key != 0) {
        result.counters.push_back({static_cast<uint32_t>(key), entry.value.load(std::memory_order_relaxed)});
      }
    }
    result.dropped = nof_dropped.load(std::memory_order_relaxed);
    return result;
  }

private:
  struct slot {
    std::atomic<uint64_t> key{0};
    std::atomic<uint64_t> value{0};
  };
  std::array<slot, capacity> slots{};
  std::atomic<uint64_t>      nof_dropped{0};
};

} // namespace ocudu::dapp
