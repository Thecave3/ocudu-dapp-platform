// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/adt/mpmc_queue.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/ran_functions/authority.h"
#include "ocudu/ran_functions/function_counters.h"
#include "fmt/format.h"
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;

const char* ocudu::ran_functions::to_string(audit_event event) noexcept
{
  switch (event) {
    case audit_event::association_up:
      return "association_up";
    case audit_event::association_down:
      return "association_down";
    case audit_event::association_refused:
      return "association_refused";
    case audit_event::subscription_refused:
      return "subscription_refused";
    case audit_event::control_refused:
      return "control_refused";
    case audit_event::control:
      return "control";
    case audit_event::data_channel_refused:
      return "data_channel_refused";
  }
  return "unknown";
}

const char* ocudu::ran_functions::to_string(audit_refusal kind) noexcept
{
  switch (kind) {
    case audit_refusal::other:
      return "other";
    case audit_refusal::no_role:
      return "no_role";
    case audit_refusal::function_not_granted:
      return "function_not_granted";
    case audit_refusal::telemetry_not_granted:
      return "telemetry_not_granted";
    case audit_refusal::control_not_granted:
      return "control_not_granted";
    case audit_refusal::authentication:
      return "authentication";
    case audit_refusal::data_channel:
      return "data_channel";
  }
  return "unknown";
}

bool audit_record::is_refusal() const noexcept
{
  return event == audit_event::association_refused or event == audit_event::subscription_refused or
         event == audit_event::control_refused or event == audit_event::data_channel_refused;
}

void audit_record::set_text(std::array<char, text_length + 1>& field, const std::string& text) noexcept
{
  const size_t length = std::min(text.size(), text_length);
  std::copy(text.begin(), text.begin() + length, field.begin());
  field[length] = '\0';
}

namespace {

std::string slot_text(const slot_time& slot)
{
  if (not slot.valid()) {
    return "-";
  }
  return fmt::format("{}.{}.{}", slot.hyper_sfn, slot.sfn, slot.slot);
}

uint64_t utc_now_ns()
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
}

class audit_log_impl final : public audit_log
{
public:
  audit_log_impl() : queue(queue_size) {}

  bool record(const audit_record& item) noexcept override
  {
    audit_record stamped = item;
    if (stamped.utc_ns == 0) {
      stamped.utc_ns = utc_now_ns();
    }
    if (not queue.try_push(stamped)) {
      nof_dropped.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    nof_recorded.fetch_add(1, std::memory_order_relaxed);
    if (not started.load(std::memory_order_acquire)) {
      start();
    }
    return true;
  }

  void flush() override
  {
    std::lock_guard<std::mutex> lock(write_mutex);
    drain();
  }

  std::vector<audit_record> recent() const override
  {
    std::lock_guard<std::mutex> lock(write_mutex);
    return {last.begin(), last.end()};
  }

  audit_counters counters() const noexcept override
  {
    return {nof_recorded.load(std::memory_order_relaxed),
            nof_dropped.load(std::memory_order_relaxed),
            nof_written.load(std::memory_order_relaxed)};
  }

private:
  void start() noexcept
  {
    std::lock_guard<std::mutex> lock(start_mutex);
    if (started.load(std::memory_order_relaxed)) {
      return;
    }
    try {
      // The logger exists before the exit handler is registered, so that the handler runs while it still exists. A
      // flush() on another thread reads it in drain(), under the write mutex.
      {
        std::lock_guard<std::mutex> guard(write_mutex);
        if (logger == nullptr) {
          logger = &ocudulog::fetch_basic_logger("AUDIT", false);
        }
      }
      std::atexit([]() { static_cast<audit_log_impl&>(audit_log::instance()).stop_at_exit(); });
      // The log lives for the life of the process, and so does its writer: it polls instead of being woken, so that
      // a record never makes a system call.
      writer = std::thread([this]() {
        while (true) {
          std::this_thread::sleep_for(std::chrono::milliseconds(50));
          std::lock_guard<std::mutex> guard(write_mutex);
          if (exiting) {
            return;
          }
          drain();
        }
      });
      writer.detach();
      started.store(true, std::memory_order_release);
    } catch (...) {
      // Without a writer the records wait for flush().
    }
  }

  /// Writes what waits and stops the writer before the logger goes at the exit of the process.
  void stop_at_exit()
  {
    std::lock_guard<std::mutex> guard(write_mutex);
    drain();
    exiting = true;
  }

  /// Writes the records that wait. Called with \c write_mutex held.
  void drain()
  {
    audit_record item;
    while (not exiting and queue.try_pop(item)) {
      if (logger == nullptr) {
        logger = &ocudulog::fetch_basic_logger("AUDIT", false);
      }
      logger->info("{}", format(item));
      nof_written.fetch_add(1, std::memory_order_relaxed);
      if (last.size() == recent_size) {
        last.pop_front();
      }
      last.push_back(item);
    }
  }

  concurrent_queue<audit_record, concurrent_queue_policy::lockfree_mpmc, concurrent_queue_wait_policy::non_blocking>
                    queue;
  std::atomic<bool> started{false};
  /// Set at the exit of the process. Guarded by \c write_mutex.
  bool                     exiting = false;
  std::mutex               start_mutex;
  mutable std::mutex       write_mutex;
  std::thread              writer;
  /// Guarded by \c write_mutex.
  ocudulog::basic_logger*  logger = nullptr;
  std::deque<audit_record> last;
  std::atomic<uint64_t>    nof_recorded{0};
  std::atomic<uint64_t>    nof_dropped{0};
  std::atomic<uint64_t>    nof_written{0};
};

} // namespace

bool audit_log::record_for(peer_counter* counter, const audit_record& item) noexcept
{
  audit_record stamped = item;
  if (stamped.utc_ns == 0) {
    stamped.utc_ns = utc_now_ns();
  }
  if (counter != nullptr) {
    counter->count(stamped);
  }
  return record(stamped);
}

audit_log& audit_log::instance()
{
  // Never destroyed: its writer runs until the process ends.
  static audit_log_impl* log = new audit_log_impl();
  return *log;
}

std::string audit_log::format(const audit_record& item)
{
  if (item.is_refusal()) {
    return fmt::format("{} refusal={}", format_fields(item), to_string(item.refusal));
  }
  return format_fields(item);
}

std::string audit_log::format_fields(const audit_record& item)
{
  return fmt::format("event={} if={} assoc={} peer_id={} peer=\"{}\" fn={} item={} result={} cause={} target={} "
                     "applied={} detail=\"{}\" utc_ns={}",
                     to_string(item.event),
                     to_string(item.interface),
                     item.association,
                     item.peer_id,
                     item.peer.data(),
                     item.ran_function,
                     item.item,
                     item.positive ? "positive" : "negative",
                     item.cause,
                     slot_text(item.target_slot),
                     slot_text(item.applied_slot),
                     item.detail.data(),
                     item.utc_ns);
}
