// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/function_counters.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

std::vector<counter_record> rows_of(const function_counter_table& table, counted_interface interface, uint16_t function)
{
  std::vector<counter_record> result;
  for (const counter_record& row : table.snapshot()) {
    if (row.key.interface == interface and row.key.ran_function_id == function) {
      result.push_back(row);
    }
  }
  return result;
}

} // namespace

TEST(function_counters, a_subscription_is_counted_while_it_exists)
{
  function_counter_table table;
  {
    auto counter = table.open_subscription({counted_interface::e2, 2, 7, 9});
    counter->count_sent();
    counter->count_sent();
    counter->count_dropped();
    auto rows = rows_of(table, counted_interface::e2, 2);
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows[0].key.peer, 7U);
    EXPECT_EQ(rows[0].key.subscription, 9U);
    EXPECT_EQ(rows[0].indications_sent, 2U);
    EXPECT_EQ(rows[0].indications_dropped, 1U);
  }
  EXPECT_TRUE(rows_of(table, counted_interface::e2, 2).empty());
}

TEST(function_counters, the_same_identifiers_over_e2_and_e3_are_different_rows)
{
  function_counter_table table;
  auto                   e2 = table.open_subscription({counted_interface::e2, 14, 1, 1});
  auto                   e3 = table.open_subscription({counted_interface::e3, 14, 1, 1});
  e3->count_sent();
  EXPECT_EQ(rows_of(table, counted_interface::e2, 14).at(0).indications_sent, 0U);
  EXPECT_EQ(rows_of(table, counted_interface::e3, 14).at(0).indications_sent, 1U);
}

TEST(function_counters, controls_are_counted_per_peer_with_the_last_applied_slot)
{
  function_counter_table table;
  slot_time              first;
  first.sfn        = 10;
  first.slot       = 3;
  first.numerology = 0;
  slot_time second;
  second.sfn        = 11;
  second.slot       = 4;
  second.numerology = 0;
  table.count_control(counted_interface::e3, 15, 3, true, first);
  table.count_control(counted_interface::e3, 15, 3, false);
  table.count_control(counted_interface::e3, 15, 3, true, second);
  table.count_control(counted_interface::e3, 15, 4, false);
  auto rows = rows_of(table, counted_interface::e3, 15);
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows[0].key.peer, 3U);
  EXPECT_FALSE(rows[0].key.subscription.has_value());
  EXPECT_EQ(rows[0].controls_executed, 2U);
  EXPECT_EQ(rows[0].controls_refused, 1U);
  ASSERT_TRUE(rows[0].last_applied_slot.has_value());
  EXPECT_EQ(rows[0].last_applied_slot->sfn, 11U);
  EXPECT_EQ(rows[0].last_applied_slot->slot, 4U);
  EXPECT_EQ(rows[1].key.peer, 4U);
  EXPECT_EQ(rows[1].controls_refused, 1U);
  EXPECT_FALSE(rows[1].last_applied_slot.has_value());
}

TEST(function_counters, the_rows_of_controls_are_bounded)
{
  function_counter_table table;
  for (uint32_t peer = 0; peer != function_counter_table::maximum_control_rows + 5; ++peer) {
    table.count_control(counted_interface::e2, 3, peer, true);
  }
  auto rows = rows_of(table, counted_interface::e2, 3);
  ASSERT_EQ(rows.size(), function_counter_table::maximum_control_rows);
  EXPECT_EQ(rows.front().key.peer, 5U);
}
