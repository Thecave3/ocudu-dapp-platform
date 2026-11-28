// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "management_protocol.h"
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace ocudu::dapp::e3 {

/// Bounded management-plane mirror of downstream E3AP associations.
///
/// Updates originate only on the SCTP server thread. Inventory queries may run
/// on another control thread, so snapshots take a short mutex; no radio-path
/// producer references this registry.
///
/// A change handler hears of every update that alters what a consumer of the dApp set sees: the dApps that
/// completed setup and the RAN functions each one subscribed to. Updates that only move counters or change
/// the telemetry of a subscription are silent.
class e3_connection_registry
{
public:
  static constexpr std::size_t maximum_connections = 64;
  /// Subscriptions kept per association.
  static constexpr std::size_t maximum_subscriptions = 64;

  /// \brief Sets the receiver of dApp set changes, or clears it with an empty one.
  ///
  /// The handler runs on the thread that updates the registry (the E3 agent's), after the update and with no
  /// lock of the registry held, so it may call \ref snapshot. It must not block. A call that began before the
  /// handler was cleared may still be running when this returns. There is one receiver: a handler is refused while
  /// another one is set, so that a second receiver cannot silently take the changes of the first one.
  /// \return False if the handler was refused.
  bool set_change_handler(std::function<void()> handler)
  {
    auto            shared = handler ? std::make_shared<const std::function<void()>>(std::move(handler)) : nullptr;
    std::lock_guard lock(mutex);
    if (shared and change_handler) {
      return false;
    }
    change_handler = std::move(shared);
    return true;
  }

  bool upsert(e3_connection_record record) noexcept
  {
    try {
      record.peer_address.resize(std::min<std::size_t>(record.peer_address.size(), 128));
      record.dapp_name.resize(std::min<std::size_t>(record.dapp_name.size(), 128));
      record.subscriptions.resize(std::min<std::size_t>(record.subscriptions.size(), maximum_subscriptions));
      for (auto& subscription : record.subscriptions) {
        subscription.telemetry_identifiers.resize(std::min<std::size_t>(subscription.telemetry_identifiers.size(), 64));
      }
      const advertised_view after = advertised(record);
      handler_ptr           handler;
      {
        std::lock_guard lock(mutex);
        auto            found = records.find(record.association_id);
        if (found == records.end()) {
          if (records.size() >= maximum_connections) {
            return false;
          }
          records.emplace(record.association_id, std::move(record));
          if (after.dapp_id != 0) {
            handler = change_handler;
          }
        } else {
          if (!(advertised(found->second) == after)) {
            handler = change_handler;
          }
          found->second = std::move(record);
        }
      }
      // Outside the lock: the handler reads the registry.
      if (handler) {
        (*handler)();
      }
      return true;
    } catch (...) {
      return false;
    }
  }

  void erase(uint64_t association_id) noexcept
  {
    try {
      handler_ptr handler;
      {
        std::lock_guard lock(mutex);
        auto            found = records.find(association_id);
        if (found == records.end()) {
          return;
        }
        if (advertised(found->second).dapp_id != 0) {
          handler = change_handler;
        }
        records.erase(found);
      }
      if (handler) {
        (*handler)();
      }
    } catch (...) {
    }
  }

  /// \brief Sets the source of the counters of the RAN functions of the node, or clears it with an empty one.
  ///
  /// The E3 agent sets it. The source is called from the thread of an inventory query and must not block.
  void set_function_counters_source(std::function<std::vector<ran_function_counter_record>()> source)
  {
    std::lock_guard lock(mutex);
    counters_source = std::move(source);
  }

  /// Returns the counters of the RAN functions of the node, or nothing when no source is set.
  std::vector<ran_function_counter_record> function_counters() const
  {
    std::function<std::vector<ran_function_counter_record>()> source;
    {
      std::lock_guard lock(mutex);
      source = counters_source;
    }
    return source ? source() : std::vector<ran_function_counter_record>{};
  }

  /// \brief Sets the source of the counters of the peers of the node, or clears it with an empty one.
  ///
  /// The E3 agent sets it. The source is called from the thread of an inventory query and must not block.
  void set_peer_counters_source(std::function<std::vector<ran_peer_counter_record>()> source)
  {
    std::lock_guard lock(mutex);
    peer_source = std::move(source);
  }

  /// Returns the counters of the peers of the node, or nothing when no source is set.
  std::vector<ran_peer_counter_record> peer_counters() const
  {
    std::function<std::vector<ran_peer_counter_record>()> source;
    {
      std::lock_guard lock(mutex);
      source = peer_source;
    }
    return source ? source() : std::vector<ran_peer_counter_record>{};
  }

  std::vector<e3_connection_record> snapshot() const
  {
    std::lock_guard                   lock(mutex);
    std::vector<e3_connection_record> result;
    result.reserve(records.size());
    for (const auto& [id, record] : records) {
      static_cast<void>(id);
      result.push_back(record);
    }
    return result;
  }

private:
  std::function<std::vector<ran_function_counter_record>()> counters_source;
  std::function<std::vector<ran_peer_counter_record>()>     peer_source;
  using handler_ptr = std::shared_ptr<const std::function<void()>>;

  /// What a consumer of the dApp set sees of one association. It lives on the stack: an update that changes
  /// nothing costs no allocation.
  struct advertised_view {
    /// Identifier of the dApp once its setup is complete, zero before.
    uint16_t dapp_id{};
    /// RAN functions the dApp subscribed to, ascending and without repeats.
    std::array<uint16_t, maximum_subscriptions> ran_functions{};
    std::size_t                                 nof_ran_functions{};

    bool operator==(const advertised_view& other) const noexcept
    {
      return dapp_id == other.dapp_id && nof_ran_functions == other.nof_ran_functions &&
             std::equal(ran_functions.begin(), ran_functions.begin() + nof_ran_functions, other.ran_functions.begin());
    }
  };

  static advertised_view advertised(const e3_connection_record& record) noexcept
  {
    advertised_view view;
    if (!record.setup_complete || !record.dapp_id.has_value()) {
      return view;
    }
    view.dapp_id = *record.dapp_id;
    for (const auto& subscription : record.subscriptions) {
      if (view.nof_ran_functions == view.ran_functions.size()) {
        break;
      }
      view.ran_functions[view.nof_ran_functions++] = subscription.ran_function_id;
    }
    const auto begin = view.ran_functions.begin();
    const auto end   = begin + view.nof_ran_functions;
    std::sort(begin, end);
    view.nof_ran_functions = static_cast<std::size_t>(std::unique(begin, end) - begin);
    return view;
  }

  mutable std::mutex                       mutex;
  handler_ptr                              change_handler;
  std::map<uint64_t, e3_connection_record> records;
};

} // namespace ocudu::dapp::e3
