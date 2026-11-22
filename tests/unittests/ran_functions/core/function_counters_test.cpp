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

namespace {

audit_record refusal_of(audit_event event, audit_refusal kind, uint64_t utc_ns)
{
  audit_record record;
  record.event   = event;
  record.refusal = kind;
  record.utc_ns  = utc_ns;
  return record;
}

const peer_counter_record* peer_of(const std::vector<peer_counter_record>& rows, const std::string& identity)
{
  for (const peer_counter_record& row : rows) {
    if (row.identity == identity) {
      return &row;
    }
  }
  return nullptr;
}

} // namespace

TEST(function_counters, a_peer_counts_its_audit_records_by_event_and_kind)
{
  function_counter_table table;
  auto                   counter = table.open_peer(counted_interface::e3, "certificate:cn=dapp");
  EXPECT_TRUE(table.peer_snapshot().empty()) << "a peer that no record names is not listed";

  audit_record up;
  up.event       = audit_event::association_up;
  up.association = 5;
  up.peer_id     = 3;
  counter->count(up);
  counter->count(refusal_of(audit_event::subscription_refused, audit_refusal::telemetry_not_granted, 10));
  counter->count(refusal_of(audit_event::subscription_refused, audit_refusal::function_not_granted, 11));
  counter->count(refusal_of(audit_event::control_refused, audit_refusal::control_not_granted, 12));
  counter->count(refusal_of(audit_event::control_refused, audit_refusal::other, 13));
  counter->count(refusal_of(audit_event::data_channel_refused, audit_refusal::data_channel, 14));
  audit_record control;
  control.event = audit_event::control;
  counter->count(control);
  control.positive = true;
  counter->count(control);
  audit_record down;
  down.event = audit_event::association_down;
  counter->count(down);

  const auto rows = table.peer_snapshot();
  ASSERT_EQ(rows.size(), 1U);
  const peer_counter_record& row = rows[0];
  EXPECT_EQ(row.interface, counted_interface::e3);
  EXPECT_EQ(row.peer_id, 3U);
  EXPECT_EQ(row.association, 5U);
  EXPECT_EQ(row.associations_up, 1U);
  EXPECT_EQ(row.associations_down, 1U);
  EXPECT_EQ(row.associations_refused, 0U);
  EXPECT_EQ(row.refused(audit_refusal::telemetry_not_granted), 1U);
  EXPECT_EQ(row.refused(audit_refusal::function_not_granted), 1U);
  EXPECT_EQ(row.refused(audit_refusal::control_not_granted), 1U);
  EXPECT_EQ(row.refused(audit_refusal::other), 1U);
  EXPECT_EQ(row.refused(audit_refusal::data_channel), 1U);
  EXPECT_EQ(row.refused(audit_refusal::no_role), 0U);
  EXPECT_EQ(row.controls_admitted, 2U) << "a control that reached its function counts whatever its outcome";
  EXPECT_EQ(row.controls_refused, 2U);
  EXPECT_EQ(row.last_refusal_utc_ns, 14U);
}

TEST(function_counters, the_counts_of_an_identity_go_on_across_its_associations)
{
  function_counter_table table;
  {
    auto first = table.open_peer(counted_interface::e2, "address:addr=192.0.2.1");
    first->count(refusal_of(audit_event::association_refused, audit_refusal::no_role, 1));
  }
  auto again = table.open_peer(counted_interface::e2, "address:addr=192.0.2.1");
  again->count(refusal_of(audit_event::association_refused, audit_refusal::no_role, 2));
  // The same identity over the other interface is another peer.
  table.open_peer(counted_interface::e3, "address:addr=192.0.2.1")
      ->count(refusal_of(audit_event::association_refused, audit_refusal::authentication, 3));
  const auto rows = table.peer_snapshot();
  ASSERT_EQ(rows.size(), 2U);
  EXPECT_EQ(rows[0].interface, counted_interface::e2);
  EXPECT_EQ(rows[0].associations_refused, 2U);
  EXPECT_EQ(rows[0].refused(audit_refusal::no_role), 2U);
  EXPECT_EQ(rows[1].refused(audit_refusal::authentication), 1U);
  table.clear_peers();
  EXPECT_TRUE(table.peer_snapshot().empty());
}

TEST(function_counters, a_new_peer_beyond_the_bound_replaces_the_oldest_row_that_no_agent_holds)
{
  function_counter_table table;
  auto                   held = table.open_peer(counted_interface::e3, "peer-0");
  held->count(refusal_of(audit_event::association_refused, audit_refusal::other, 1));
  for (size_t index = 1; index != function_counter_table::maximum_peer_rows; ++index) {
    table.open_peer(counted_interface::e3, "peer-" + std::to_string(index))
        ->count(refusal_of(audit_event::association_refused, audit_refusal::other, 1));
  }
  ASSERT_EQ(table.peer_snapshot().size(), function_counter_table::maximum_peer_rows);
  table.open_peer(counted_interface::e3, "newcomer")
      ->count(refusal_of(audit_event::association_refused, audit_refusal::other, 1));
  const auto rows = table.peer_snapshot();
  EXPECT_EQ(rows.size(), function_counter_table::maximum_peer_rows);
  EXPECT_NE(peer_of(rows, "peer-0"), nullptr) << "a row that an agent holds stays";
  EXPECT_EQ(peer_of(rows, "peer-1"), nullptr) << "the oldest row that no agent holds goes";
  EXPECT_NE(peer_of(rows, "newcomer"), nullptr);
}

TEST(function_counters, the_audit_log_counts_a_record_in_the_counters_of_its_peer)
{
  function_counter_table table;
  auto                   counter = table.open_peer(counted_interface::e2, "address:addr=192.0.2.2");
  audit_record           record  = refusal_of(audit_event::control_refused, audit_refusal::control_not_granted, 0);
  record.interface               = control_interface::e2;
  audit_log::instance().record_for(counter.get(), record);
  audit_log::instance().record_for(nullptr, record);
  const auto rows = table.peer_snapshot();
  ASSERT_EQ(rows.size(), 1U);
  EXPECT_EQ(rows[0].controls_refused, 1U);
  EXPECT_NE(rows[0].last_refusal_utc_ns, 0U) << "the log stamps the record before it counts it";
  audit_log::instance().flush();
  const auto recent = audit_log::instance().recent();
  ASSERT_FALSE(recent.empty());
  EXPECT_NE(audit_log::format(recent.back()).find(" refusal=control_not_granted"), std::string::npos);
}
