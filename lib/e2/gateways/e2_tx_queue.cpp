// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_tx_queue.h"
#include "ocudu/pcap/dlt_pcap.h"
#include "ocudu/ran_functions/function_counters.h"
#include <algorithm>
#include <thread>

using namespace ocudu;
using namespace std::chrono;

/// Longest wait of the thread for the association to become writable, which is also how often stale indications are
/// dropped while the RIC does not read.
static constexpr milliseconds writable_wait{10};
/// Pause after the association said it is writable but took nothing, so that the thread does not spin.
static constexpr milliseconds no_progress_pause{1};
/// Shortest interval between two logs of drops.
static constexpr seconds drop_log_period{1};

e2_tx_queue::e2_tx_queue(std::unique_ptr<sctp_association_sdu_notifier> sender_,
                         const e2_tx_backpressure_config&               cfg_,
                         dlt_pcap&                                      pcap_,
                         ocudulog::basic_logger&                        logger_,
                         bool                                           drain_thread) :
  sender(std::move(sender_)), cfg(cfg_), pcap(pcap_), logger(logger_)
{
  if (cfg.non_blocking_send and drain_thread) {
    thread = unique_thread("e2_tx", [this]() { run_drain_thread(); });
  }
}

e2_tx_queue::~e2_tx_queue()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
  }
  cvar.notify_all();
  thread.join();
}

steady_clock::duration e2_tx_queue::stale_after(const e2_tx_backpressure_config& cfg, microseconds period)
{
  steady_clock::duration bound = cfg.stale_report_max_age;
  if (period.count() > 0) {
    bound = period * cfg.stale_report_periods;
  }
  bound = std::max<steady_clock::duration>(bound, cfg.stale_report_min_age);
  return std::min<steady_clock::duration>(bound, cfg.stale_report_max_age);
}

void e2_tx_queue::push(const e2_message& msg, byte_buffer pdu)
{
  const steady_clock::time_point now = steady_clock::now();

  const bool is_indication =
      msg.delivery.has_value() and msg.pdu.type().value == asn1::e2ap::e2ap_pdu_c::types_opts::init_msg and
      msg.pdu.init_msg().value.type().value == asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind;

  std::optional<steady_clock::time_point> deadline;
  if (is_indication and cfg.stale_report_periods > 0) {
    deadline = msg.delivery->produced + stale_after(cfg, msg.delivery->period);
  }

  if (not cfg.non_blocking_send) {
    if (deadline.has_value() and now > *deadline) {
      std::lock_guard<std::mutex> lock(mutex);
      count_drop_locked(msg.delivery->counter, drop_cause::stale);
      return;
    }
    push_blocking(msg, std::move(pdu));
    return;
  }

  std::unique_lock<std::mutex> lock(mutex);

  if (deadline.has_value() and now > *deadline) {
    // The report waited too long on the E2 executor already.
    count_drop_locked(msg.delivery->counter, drop_cause::stale);
    return;
  }

  // A RIC Indication of a subscription that the RIC deleted would only reach it after the answer.
  if (msg.pdu.type().value == asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome and
      msg.pdu.successful_outcome().value.type().value ==
          asn1::e2ap::e2ap_elem_procs_o::successful_outcome_c::types_opts::ric_sub_delete_resp) {
    const auto& resp = msg.pdu.successful_outcome().value.ric_sub_delete_resp();
    drop_subscription_locked(
        resp->ric_request_id.ric_requestor_id, resp->ric_request_id.ric_instance_id, resp->ran_function_id);
  }

  if (not has_backlog_locked()) {
    // Nothing waits: the PDU goes at once, unless the association takes nothing.
    sctp_send_result result = sender->try_send(pdu);
    if (result == sctp_send_result::sent) {
      on_sent_locked(pdu, is_indication ? &msg.delivery->counter : nullptr);
      return;
    }
    if (result == sctp_send_result::failed) {
      if (is_indication) {
        count_drop_locked(msg.delivery->counter, drop_cause::failed);
      }
      return;
    }
    on_blocked_locked(now);
  }

  if (not is_indication) {
    procedures.push_back(std::move(pdu));
  } else {
    const auto&      ind = msg.pdu.init_msg().value.ric_ind();
    const action_key key{ind->ric_request_id.ric_requestor_id,
                         ind->ric_request_id.ric_instance_id,
                         static_cast<uint16_t>(ind->ran_function_id),
                         static_cast<uint16_t>(ind->ric_action_id)};
    size_t           nof_of_action = std::count_if(
        indications.begin(), indications.end(), [&key](const pending_indication& p) { return p.action == key; });
    if (nof_of_action >= std::max(cfg.max_pending_indications_per_action, 1U)) {
      // The oldest indication of the action is the one most out of date.
      auto oldest = std::find_if(
          indications.begin(), indications.end(), [&key](const pending_indication& p) { return p.action == key; });
      count_drop_locked(oldest->counter, drop_cause::full);
      indications.erase(oldest);
    }
    indications.push_back(pending_indication{
        std::move(pdu), key, deadline.value_or(steady_clock::time_point::max()), msg.delivery->counter});
  }

  // What waits may go now already; the thread tries again once the association is writable.
  drain_locked(now);
  if (has_backlog_locked()) {
    lock.unlock();
    cvar.notify_one();
  }
}

void e2_tx_queue::push_blocking(const e2_message& msg, byte_buffer pdu)
{
  const bool is_indication = msg.delivery.has_value();
  // The send blocks: the lock is only taken for the counts.
  byte_buffer                 copy = pdu.copy();
  bool                        sent = sender->on_new_sdu(std::move(pdu));
  std::lock_guard<std::mutex> lock(mutex);
  if (sent) {
    on_sent_locked(copy, is_indication ? &msg.delivery->counter : nullptr);
  } else if (is_indication) {
    count_drop_locked(msg.delivery->counter, drop_cause::failed);
  }
}

void e2_tx_queue::drain()
{
  std::lock_guard<std::mutex> lock(mutex);
  drain_locked(steady_clock::now());
}

bool e2_tx_queue::drain_locked(steady_clock::time_point now)
{
  if (not has_backlog_locked()) {
    return false;
  }
  drop_stale_locked(now);

  bool progress = false;
  while (not procedures.empty()) {
    sctp_send_result result = sender->try_send(procedures.front());
    if (result == sctp_send_result::would_block) {
      return progress;
    }
    if (result == sctp_send_result::sent) {
      on_sent_locked(procedures.front(), nullptr);
      progress = true;
    }
    // A PDU that failed is gone with its association; the gateway logged it.
    procedures.pop_front();
  }
  while (not indications.empty()) {
    pending_indication& front  = indications.front();
    sctp_send_result    result = sender->try_send(front.pdu);
    if (result == sctp_send_result::would_block) {
      return progress;
    }
    if (result == sctp_send_result::sent) {
      on_sent_locked(front.pdu, &front.counter);
      progress = true;
    } else {
      count_drop_locked(front.counter, drop_cause::failed);
    }
    indications.pop_front();
  }
  on_backlog_empty_locked(now);
  return progress;
}

void e2_tx_queue::drop_stale_locked(steady_clock::time_point now)
{
  for (auto it = indications.begin(); it != indications.end();) {
    if (now > it->deadline) {
      count_drop_locked(it->counter, drop_cause::stale);
      it = indications.erase(it);
    } else {
      ++it;
    }
  }
}

void e2_tx_queue::drop_subscription_locked(uint32_t requestor_id, uint32_t instance_id, uint16_t ran_function_id)
{
  for (auto it = indications.begin(); it != indications.end();) {
    if (it->action.requestor_id == requestor_id and it->action.instance_id == instance_id and
        it->action.ran_function_id == ran_function_id) {
      count_drop_locked(it->counter, drop_cause::deleted);
      it = indications.erase(it);
    } else {
      ++it;
    }
  }
}

void e2_tx_queue::count_drop_locked(const std::shared_ptr<ran_functions::subscription_counter>& counter,
                                    drop_cause                                                  cause)
{
  if (counter != nullptr) {
    counter->count_dropped();
  }
  switch (cause) {
    case drop_cause::full:
      ++counts.dropped_full;
      break;
    case drop_cause::stale:
      ++counts.dropped_stale;
      break;
    case drop_cause::failed:
      ++counts.dropped_failed;
      break;
    case drop_cause::deleted:
      ++counts.dropped_deleted;
      break;
  }

  const steady_clock::time_point now = steady_clock::now();
  if (drops_since_start == 0) {
    drops_started = now;
  }
  ++drops_since_start;
  ++drops_since_log;
  // At most one log of drops per period, the first one at once.
  if (last_drop_log == steady_clock::time_point{} or now - last_drop_log >= drop_log_period) {
    logger.warning("Dropped {} RIC Indication(s) that could not be sent in time. Dropped so far: {} "
                   "with a full queue, {} stale, {} of deleted subscriptions, {} unsent. Waiting: {} indication(s), "
                   "{} other PDU(s)",
                   drops_since_log,
                   counts.dropped_full,
                   counts.dropped_stale,
                   counts.dropped_deleted,
                   counts.dropped_failed,
                   indications.size(),
                   procedures.size());
    drops_since_log = 0;
    last_drop_log   = now;
    drops_logged    = true;
  }
}

void e2_tx_queue::on_sent_locked(const byte_buffer&                                          pdu,
                                 const std::shared_ptr<ran_functions::subscription_counter>* counter)
{
  if (pcap.is_write_enabled()) {
    pcap.push_pdu(pdu.copy());
  }
  if (counter == nullptr) {
    return;
  }
  if (*counter != nullptr) {
    (*counter)->count_sent();
  }
  if (drops_since_start > 0 and not has_backlog_locked()) {
    // The end of drops is logged when their start was.
    if (drops_logged) {
      logger.info("RIC Indications are sent again. {} were dropped in {} ms",
                  drops_since_start,
                  duration_cast<milliseconds>(steady_clock::now() - drops_started).count());
    }
    drops_since_start = 0;
    drops_since_log   = 0;
    drops_logged      = false;
  }
}

void e2_tx_queue::on_blocked_locked(steady_clock::time_point now)
{
  if (blocked) {
    return;
  }
  blocked       = true;
  blocked_since = now;
  logger.warning("The Near-RT RIC does not take E2AP PDUs. They wait in the E2 node: RIC Indications at most {} per "
                 "action and until they are stale ({} report periods, {} to {} ms), other PDUs without a bound",
                 cfg.max_pending_indications_per_action,
                 cfg.stale_report_periods,
                 cfg.stale_report_min_age.count(),
                 cfg.stale_report_max_age.count());
}

void e2_tx_queue::on_backlog_empty_locked(steady_clock::time_point now)
{
  if (not blocked) {
    return;
  }
  blocked = false;
  logger.info("Nothing waits for the Near-RT RIC any more, after {} ms. RIC Indications dropped meanwhile: {}",
              duration_cast<milliseconds>(now - blocked_since).count(),
              drops_since_start);
  drops_since_start = 0;
  drops_since_log   = 0;
  drops_logged      = false;
}

e2_tx_queue::state e2_tx_queue::get_state() const
{
  std::lock_guard<std::mutex> lock(mutex);
  state                       result = counts;
  result.pending_procedures          = procedures.size();
  result.pending_indications         = indications.size();
  return result;
}

void e2_tx_queue::run_drain_thread()
{
  std::unique_lock<std::mutex> lock(mutex);
  while (true) {
    cvar.wait(lock, [this]() { return stop or has_backlog_locked(); });
    if (stop) {
      return;
    }
    // The wait for the association is made without the lock, so that the E2 executor is never held by it.
    lock.unlock();
    bool writable = sender->wait_writable(writable_wait);
    lock.lock();
    if (stop) {
      return;
    }
    bool progress = drain_locked(steady_clock::now());
    if (writable and not progress and has_backlog_locked()) {
      lock.unlock();
      std::this_thread::sleep_for(no_progress_pause);
      lock.lock();
    }
  }
}
