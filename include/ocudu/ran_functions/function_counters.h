// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Counters of the RAN functions of the node, per interface, function, peer and subscription.
///
/// The E2 agents and the E3 agent of the process count into one table, which the management inventory reads. Nothing
/// of it runs on a radio thread: the agents count from their own executors.

#pragma once

#include "ocudu/scheduler/slot_control/slot_time.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace ocudu {
namespace ran_functions {

/// Interface over which a RAN function is served.
enum class counted_interface : uint8_t { e2 = 0, e3 = 1 };

/// \brief What a row of the table counts.
///
/// A row of a subscription counts indications. A row without a subscription counts the controls of one peer of one
/// function.
struct counter_key {
  counted_interface interface       = counted_interface::e2;
  uint16_t          ran_function_id = 0;
  /// Peer on its interface: the RIC Requestor ID over E2, the dApp identifier over E3.
  uint32_t peer = 0;
  /// Subscription: the RIC Instance ID over E2, the subscription identifier over E3. Absent for a row of controls.
  std::optional<uint32_t> subscription;

  bool operator==(const counter_key& other) const
  {
    return interface == other.interface and ran_function_id == other.ran_function_id and peer == other.peer and
           subscription == other.subscription;
  }
};

/// One row of the table.
struct counter_record {
  counter_key key;
  uint64_t    indications_sent    = 0;
  uint64_t    indications_dropped = 0;
  uint64_t    controls_executed   = 0;
  uint64_t    controls_refused    = 0;
  /// Slot at which the last control that took effect was applied, as the outcome stated it.
  std::optional<slot_time> last_applied_slot;
};

/// Counters of one subscription. The agent that serves the subscription holds it while the subscription exists.
class subscription_counter
{
public:
  void count_sent() noexcept { sent.fetch_add(1, std::memory_order_relaxed); }
  void count_dropped(uint64_t nof = 1) noexcept { dropped.fetch_add(nof, std::memory_order_relaxed); }

private:
  friend class function_counter_table;

  std::atomic<uint64_t> sent{0};
  std::atomic<uint64_t> dropped{0};
};

/// \brief Table of the counters of the RAN functions of the process.
///
/// Every method is safe to call from any thread that is not a radio thread.
class function_counter_table
{
public:
  /// [Implementation-defined] Largest number of rows of controls. The oldest row goes when a new peer exceeds it.
  static constexpr size_t maximum_control_rows = 256;

  /// Returns the table of the process.
  static function_counter_table& instance();

  /// \brief Opens the counters of a subscription. The row lives as long as the returned handle.
  ///
  /// A modification of the subscription keeps its handle, so its counts go on.
  std::shared_ptr<subscription_counter> open_subscription(const counter_key& key);

  /// Counts one control of a peer of a function: executed when it took effect, refused otherwise.
  void count_control(counted_interface        interface,
                     uint16_t                 ran_function_id,
                     uint32_t                 peer,
                     bool                     executed,
                     std::optional<slot_time> applied_slot = std::nullopt);

  /// Returns the rows of the subscriptions that exist and of the controls, subscriptions first.
  std::vector<counter_record> snapshot() const;

  /// Removes every row of controls. For tests.
  void clear_controls();

private:
  struct subscription_row {
    counter_key                         key;
    std::weak_ptr<subscription_counter> counter;
  };

  mutable std::mutex            mutex;
  std::vector<subscription_row> subscriptions;
  std::vector<counter_record>   controls;
};

} // namespace ran_functions
} // namespace ocudu
