// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Counters of the RAN functions of the node, per interface, function, peer and subscription.
///
/// The E2 agents and the E3 agent of the process count into one table, which the management inventory reads. Nothing
/// of it runs on a radio thread: the agents count from their own executors.

#pragma once

#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {
namespace ran_functions {

/// Interface over which a RAN function is served.
enum class counted_interface : uint8_t { e2 = 0, e3 = 1 };

/// \brief Peer of a row of E2: the RIC Requestor ID (0..65535) of the RIC of the given index among the Near-RT RICs of
/// the node. A node of one RIC counts the RIC Requestor ID alone.
constexpr uint32_t e2_counter_peer(unsigned ric_index, uint64_t ric_requestor_id)
{
  return (static_cast<uint32_t>(ric_index) << 16U) | static_cast<uint32_t>(ric_requestor_id & 0xffffU);
}

/// \brief What a row of the table counts.
///
/// A row of a subscription counts indications. A row without a subscription counts the controls of one peer of one
/// function.
struct counter_key {
  counted_interface interface       = counted_interface::e2;
  uint16_t          ran_function_id = 0;
  /// Peer on its interface: over E2 the RIC Requestor ID, with the index of the RIC above it (\c e2_counter_peer()),
  /// over E3 the dApp identifier.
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

/// Number of kinds of refusal that the counters of a peer sort.
constexpr size_t nof_audit_refusals = static_cast<size_t>(audit_refusal::data_channel) + 1;

/// \brief What the counters of one peer state: an E2 RIC or an E3 dApp, named by its identity.
///
/// The counts are those of the audit records of the peer since the row was made.
struct peer_counter_record {
  counted_interface interface = counted_interface::e2;
  /// Identity of the peer as "<identity kind>:<identity>", for example "certificate:cn=dapp-llc".
  std::string identity;
  /// E3: dApp identifier of the last setup of the peer. E2: zero.
  uint32_t peer_id = 0;
  /// Association of the last record of the peer.
  uint64_t association          = 0;
  uint64_t associations_up      = 0;
  uint64_t associations_down    = 0;
  uint64_t associations_refused = 0;
  /// Refusals of every event, indexed by \c audit_refusal.
  std::array<uint64_t, nof_audit_refusals> refusals{};
  /// Controls that reached their RAN function, whatever their outcome.
  uint64_t controls_admitted = 0;
  /// Controls refused before they reached their RAN function.
  uint64_t controls_refused = 0;
  /// UTC of the last refusal in nanoseconds since the Unix epoch. Zero: none.
  uint64_t last_refusal_utc_ns = 0;

  uint64_t refused(audit_refusal kind) const noexcept { return refusals[static_cast<size_t>(kind)]; }
};

/// \brief Counters of one peer, moved by its audit records.
///
/// Every count is a relaxed atomic operation: counting neither blocks nor allocates.
class peer_counter
{
public:
  /// Counts an audit record of the peer.
  void count(const audit_record& record) noexcept;

private:
  friend class function_counter_table;

  std::atomic<uint64_t>                                 nof_records{0};
  std::atomic<uint32_t>                                 peer_id{0};
  std::atomic<uint64_t>                                 association{0};
  std::atomic<uint64_t>                                 associations_up{0};
  std::atomic<uint64_t>                                 associations_down{0};
  std::atomic<uint64_t>                                 associations_refused{0};
  std::array<std::atomic<uint64_t>, nof_audit_refusals> refusals{};
  std::atomic<uint64_t>                                 controls_admitted{0};
  std::atomic<uint64_t>                                 controls_refused{0};
  std::atomic<uint64_t>                                 last_refusal_utc_ns{0};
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

  /// [Implementation-defined] Largest number of rows of peers. A new peer beyond it takes the place of the oldest
  /// row that no agent holds, or of the oldest row when every row is held.
  static constexpr size_t maximum_peer_rows = 256;

  /// \brief Returns the counters of a peer, made at the first call for its identity.
  ///
  /// The row outlives the handle: the counts of an identity go on across its associations.
  std::shared_ptr<peer_counter> open_peer(counted_interface interface, const std::string& identity);

  /// Returns the rows of the peers that something was counted for, oldest first.
  std::vector<peer_counter_record> peer_snapshot() const;

  /// Removes every row of peers. The handles that agents hold go on counting, unlisted. For tests.
  void clear_peers();

private:
  struct subscription_row {
    counter_key                         key;
    std::weak_ptr<subscription_counter> counter;
  };

  struct peer_row {
    counted_interface             interface;
    std::string                   identity;
    std::shared_ptr<peer_counter> counter;
  };

  mutable std::mutex            mutex;
  std::vector<subscription_row> subscriptions;
  std::vector<counter_record>   controls;
  std::vector<peer_row>         peers;
};

} // namespace ran_functions
} // namespace ocudu
