// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/function_counters.h"
#include <algorithm>

using namespace ocudu;
using namespace ocudu::ran_functions;

void peer_counter::count(const audit_record& record) noexcept
{
  if (record.peer_id != 0) {
    peer_id.store(record.peer_id, std::memory_order_relaxed);
  }
  if (record.association != 0) {
    association.store(record.association, std::memory_order_relaxed);
  }
  switch (record.event) {
    case audit_event::association_up:
      associations_up.fetch_add(1, std::memory_order_relaxed);
      break;
    case audit_event::association_down:
      associations_down.fetch_add(1, std::memory_order_relaxed);
      break;
    case audit_event::association_refused:
      associations_refused.fetch_add(1, std::memory_order_relaxed);
      break;
    case audit_event::control_refused:
      controls_refused.fetch_add(1, std::memory_order_relaxed);
      break;
    case audit_event::control:
      controls_admitted.fetch_add(1, std::memory_order_relaxed);
      break;
    case audit_event::subscription_refused:
    case audit_event::data_channel_refused:
      break;
  }
  if (record.is_refusal()) {
    const auto kind = static_cast<size_t>(record.refusal);
    refusals[kind < nof_audit_refusals ? kind : 0].fetch_add(1, std::memory_order_relaxed);
    last_refusal_utc_ns.store(record.utc_ns, std::memory_order_relaxed);
  }
  // Last: a row is listed once a record is counted in full.
  nof_records.fetch_add(1, std::memory_order_release);
}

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

std::shared_ptr<peer_counter> function_counter_table::open_peer(counted_interface  interface,
                                                                const std::string& identity)
{
  std::lock_guard<std::mutex> lock(mutex);
  auto                        found = std::find_if(peers.begin(), peers.end(), [&](const peer_row& row) {
    return row.interface == interface and row.identity == identity;
  });
  if (found != peers.end()) {
    return found->counter;
  }
  if (peers.size() >= maximum_peer_rows) {
    auto unheld =
        std::find_if(peers.begin(), peers.end(), [](const peer_row& row) { return row.counter.use_count() == 1; });
    peers.erase(unheld != peers.end() ? unheld : peers.begin());
  }
  peers.push_back({interface, identity, std::make_shared<peer_counter>()});
  return peers.back().counter;
}

std::vector<peer_counter_record> function_counter_table::peer_snapshot() const
{
  std::vector<peer_counter_record> rows;
  std::lock_guard<std::mutex>      lock(mutex);
  rows.reserve(peers.size());
  for (const peer_row& row : peers) {
    const peer_counter& counter = *row.counter;
    if (counter.nof_records.load(std::memory_order_acquire) == 0) {
      // A peer that no record names, such as one that connected and said nothing, is not listed.
      continue;
    }
    peer_counter_record record;
    record.interface            = row.interface;
    record.identity             = row.identity;
    record.peer_id              = counter.peer_id.load(std::memory_order_relaxed);
    record.association          = counter.association.load(std::memory_order_relaxed);
    record.associations_up      = counter.associations_up.load(std::memory_order_relaxed);
    record.associations_down    = counter.associations_down.load(std::memory_order_relaxed);
    record.associations_refused = counter.associations_refused.load(std::memory_order_relaxed);
    for (size_t kind = 0; kind != nof_audit_refusals; ++kind) {
      record.refusals[kind] = counter.refusals[kind].load(std::memory_order_relaxed);
    }
    record.controls_admitted   = counter.controls_admitted.load(std::memory_order_relaxed);
    record.controls_refused    = counter.controls_refused.load(std::memory_order_relaxed);
    record.last_refusal_utc_ns = counter.last_refusal_utc_ns.load(std::memory_order_relaxed);
    rows.push_back(std::move(record));
  }
  return rows;
}

void function_counter_table::clear_peers()
{
  std::lock_guard<std::mutex> lock(mutex);
  peers.clear();
}
