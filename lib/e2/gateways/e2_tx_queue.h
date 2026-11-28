// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2_messages.h"
#include "ocudu/e2/gateways/e2_network_client_factory.h"
#include "ocudu/gateways/sctp_network_client.h"
#include "ocudu/ocudulog/logger.h"
#include "ocudu/support/executors/unique_thread.h"
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>

namespace ocudu {

class dlt_pcap;

/// \brief Sender of the packed E2AP PDUs of one E2 association, which never blocks on a Near-RT RIC that does not read.
///
/// A PDU that the association cannot take waits here. The PDUs other than RIC Indications wait without a bound and
/// are sent first, in their order. The RIC Indications of reports wait in their order, at most
/// \c max_pending_indications_per_action per action: a new one beyond it drops the oldest of its action, which is
/// the one most out of date. An indication whose report is older than its staleness bound is dropped when it is
/// handed over or when its turn comes. Every drop is counted in the counters of the subscription.
///
/// \c push() is called from the E2 executor. A thread of the queue sends what waits once the association can take
/// data. Without \c non_blocking_send, \c push() sends at once and blocks while the association cannot take data.
class e2_tx_queue
{
public:
  /// Counts of the queue, for logs and tests.
  struct state {
    size_t   pending_procedures  = 0;
    size_t   pending_indications = 0;
    uint64_t dropped_full        = 0;
    uint64_t dropped_stale       = 0;
    uint64_t dropped_failed      = 0;
    uint64_t dropped_deleted     = 0;
  };

  /// \param drain_thread Whether a thread of the queue sends what waits. Without it, \c drain() does.
  e2_tx_queue(std::unique_ptr<sctp_association_sdu_notifier> sender_,
              const e2_tx_backpressure_config&               cfg_,
              dlt_pcap&                                      pcap_,
              ocudulog::basic_logger&                        logger_,
              bool                                           drain_thread = true);
  ~e2_tx_queue();

  /// Sends the packed form of \c msg, or keeps it until the association can take it.
  void push(const e2_message& msg, byte_buffer pdu);

  /// Sends what waits, as far as the association takes it, and drops the indications that became stale.
  void drain();

  /// Returns the counts of the queue.
  state get_state() const;

  /// Staleness bound of a report of the given period.
  static std::chrono::steady_clock::duration stale_after(const e2_tx_backpressure_config& cfg,
                                                         std::chrono::microseconds        period);

private:
  /// Action of a RIC Indication.
  struct action_key {
    uint32_t requestor_id    = 0;
    uint32_t instance_id     = 0;
    uint16_t ran_function_id = 0;
    uint16_t action_id       = 0;
    bool     operator==(const action_key& other) const
    {
      return requestor_id == other.requestor_id and instance_id == other.instance_id and
             ran_function_id == other.ran_function_id and action_id == other.action_id;
    }
  };

  /// RIC Indication that waits.
  struct pending_indication {
    byte_buffer                                          pdu;
    action_key                                           action;
    std::chrono::steady_clock::time_point                deadline;
    std::shared_ptr<ran_functions::subscription_counter> counter;
  };

  enum class drop_cause { full, stale, failed, deleted };

  void push_blocking(const e2_message& msg, byte_buffer pdu);
  /// Sends what waits. Returns whether anything was sent.
  bool drain_locked(std::chrono::steady_clock::time_point now);
  /// Drops the indications whose deadline passed.
  void drop_stale_locked(std::chrono::steady_clock::time_point now);
  /// Drops the indications of a subscription, which the RIC deleted.
  void drop_subscription_locked(uint32_t requestor_id, uint32_t instance_id, uint16_t ran_function_id);
  void count_drop_locked(const std::shared_ptr<ran_functions::subscription_counter>& counter, drop_cause cause);
  void on_sent_locked(const byte_buffer& pdu, const std::shared_ptr<ran_functions::subscription_counter>* counter);
  void on_blocked_locked(std::chrono::steady_clock::time_point now);
  void on_backlog_empty_locked(std::chrono::steady_clock::time_point now);
  bool has_backlog_locked() const { return not procedures.empty() or not indications.empty(); }
  void run_drain_thread();

  std::unique_ptr<sctp_association_sdu_notifier> sender;
  const e2_tx_backpressure_config                cfg;
  dlt_pcap&                                      pcap;
  ocudulog::basic_logger&                        logger;

  mutable std::mutex             mutex;
  std::condition_variable        cvar;
  bool                           stop = false;
  std::deque<byte_buffer>        procedures;
  std::deque<pending_indication> indications;
  state                          counts;

  /// Whether the association did not take a PDU and something waits since.
  bool                                  blocked = false;
  std::chrono::steady_clock::time_point blocked_since;
  /// Drops since the last log of drops, and since the first drop that was not followed by a delivery.
  uint64_t                              drops_since_log   = 0;
  uint64_t                              drops_since_start = 0;
  std::chrono::steady_clock::time_point last_drop_log;
  std::chrono::steady_clock::time_point drops_started;
  /// Whether a log announced the drops since the last delivery.
  bool drops_logged = false;

  /// Declared last, so that it stops before the members it uses go.
  unique_thread thread;
};

} // namespace ocudu
