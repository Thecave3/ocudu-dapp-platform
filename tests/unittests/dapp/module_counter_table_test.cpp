// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/runtime/module_counter_table.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

using namespace ocudu::dapp;

namespace {

uint64_t value_of(const module_counter_snapshot& snapshot, uint32_t id)
{
  const auto found = std::find_if(
      snapshot.counters.begin(), snapshot.counters.end(), [id](const auto& counter) { return counter.id == id; });
  return found != snapshot.counters.end() ? found->value : UINT64_MAX;
}

} // namespace

TEST(module_counter_table, adds_per_id_including_id_zero)
{
  module_counter_table table;
  EXPECT_TRUE(table.snapshot().counters.empty());
  table.add(0, 2);
  table.add(0x30035, 1);
  table.add(0x30035, 4);
  const auto snapshot = table.snapshot();
  ASSERT_EQ(snapshot.counters.size(), 2U);
  EXPECT_EQ(value_of(snapshot, 0), 2U);
  EXPECT_EQ(value_of(snapshot, 0x30035), 5U);
  EXPECT_EQ(snapshot.dropped, 0U);
}

TEST(module_counter_table, ids_beyond_the_capacity_are_counted_as_dropped)
{
  module_counter_table table;
  for (uint32_t id = 0; id != module_counter_table::capacity + 3; ++id) {
    table.add(id, 1);
  }
  // A known id still counts when the table is full.
  table.add(0, 1);
  const auto snapshot = table.snapshot();
  EXPECT_EQ(snapshot.counters.size(), module_counter_table::capacity);
  EXPECT_EQ(snapshot.dropped, 3U);
  EXPECT_EQ(value_of(snapshot, 0), 2U);
}

TEST(module_counter_table, concurrent_additions_are_not_lost)
{
  module_counter_table     table;
  constexpr unsigned       nof_threads   = 4;
  constexpr unsigned       nof_additions = 10000;
  std::vector<std::thread> threads;
  for (unsigned thread = 0; thread != nof_threads; ++thread) {
    threads.emplace_back([&table] {
      for (unsigned i = 0; i != nof_additions; ++i) {
        table.add(i % 8, 1);
      }
    });
  }
  for (auto& thread : threads) {
    thread.join();
  }
  const auto snapshot = table.snapshot();
  ASSERT_EQ(snapshot.counters.size(), 8U);
  for (uint32_t id = 0; id != 8; ++id) {
    EXPECT_EQ(value_of(snapshot, id), nof_threads * nof_additions / 8);
  }
}
