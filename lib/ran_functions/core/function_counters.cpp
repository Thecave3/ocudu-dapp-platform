// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/function_counters.h"
#include <algorithm>

using namespace ocudu;
using namespace ocudu::ran_functions;

function_counter_table& function_counter_table::instance()
{
  static function_counter_table table;
  return table;
}

std::shared_ptr<subscription_counter> function_counter_table::open_subscription(const counter_key& key)
{
  auto                        counter = std::make_shared<subscription_counter>();
  std::lock_guard<std::mutex> lock(mutex);
  // The rows of subscriptions that ended go when a row is added, which bounds the table by the subscriptions.
  subscriptions.erase(std::remove_if(subscriptions.begin(),
                                     subscriptions.end(),
                                     [](const subscription_row& row) { return row.counter.expired(); }),
                      subscriptions.end());
  subscriptions.push_back({key, counter});
  return counter;
}

void function_counter_table::count_control(counted_interface        interface,
                                           uint16_t                 ran_function_id,
                                           uint32_t                 peer,
                                           bool                     executed,
                                           std::optional<slot_time> applied_slot)
{
  const counter_key           key{interface, ran_function_id, peer, std::nullopt};
  std::lock_guard<std::mutex> lock(mutex);
  auto                        found =
      std::find_if(controls.begin(), controls.end(), [&key](const counter_record& row) { return row.key == key; });
  if (found == controls.end()) {
    if (controls.size() == maximum_control_rows) {
      controls.erase(controls.begin());
    }
    controls.push_back(counter_record{key});
    found = std::prev(controls.end());
  }
  if (executed) {
    ++found->controls_executed;
    if (applied_slot.has_value() and applied_slot->valid()) {
      found->last_applied_slot = applied_slot;
    }
  } else {
    ++found->controls_refused;
  }
}

std::vector<counter_record> function_counter_table::snapshot() const
{
  std::vector<counter_record> rows;
  std::lock_guard<std::mutex> lock(mutex);
  rows.reserve(subscriptions.size() + controls.size());
  for (const subscription_row& row : subscriptions) {
    if (auto counter = row.counter.lock()) {
      counter_record record;
      record.key                 = row.key;
      record.indications_sent    = counter->sent.load(std::memory_order_relaxed);
      record.indications_dropped = counter->dropped.load(std::memory_order_relaxed);
      rows.push_back(record);
    }
  }
  rows.insert(rows.end(), controls.begin(), controls.end());
  return rows;
}

void function_counter_table::clear_controls()
{
  std::lock_guard<std::mutex> lock(mutex);
  controls.clear();
}
