// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

using namespace ocudu;
using namespace seams;

class seam_drain_worker::impl
{
public:
  explicit impl(seam_registry& registry_) : registry(registry_) {}

  ~impl()
  {
    stop();
    std::lock_guard<std::mutex> lock(mutex);
    for (size_t seam = 0; seam != nof_seams; ++seam) {
      for (size_t i = 0; i != taps[seam].size(); ++i) {
        registry.disarm(static_cast<seam_id>(seam));
      }
    }
  }

  bool add_tap(seam_tap& tap, span<const seam_id> ids)
  {
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (const auto& seam_taps : taps) {
        if (std::find(seam_taps.begin(), seam_taps.end(), &tap) != seam_taps.end()) {
          return false;
        }
      }
      for (seam_id id : ids) {
        if (id >= seam_id::count) {
          continue;
        }
        auto& seam_taps = taps[static_cast<size_t>(id)];
        if (std::find(seam_taps.begin(), seam_taps.end(), &tap) != seam_taps.end()) {
          continue;
        }
        if (not registry.arm(id)) {
          remove_tap_nolock(tap);
          return false;
        }
        seam_taps.push_back(&tap);
        nof_subscriptions.fetch_add(1, std::memory_order_relaxed);
      }
    }
    // The thread sleeps while no tap is subscribed. The empty critical section orders this wake-up after the check
    // of the thread, so that it is not lost.
    {
      std::lock_guard<std::mutex> lock(thread_mutex);
    }
    stop_cv.notify_all();
    return true;
  }

  void remove_tap(seam_tap& tap)
  {
    std::lock_guard<std::mutex> lock(mutex);
    remove_tap_nolock(tap);
  }

  size_t run_once() noexcept
  {
    std::lock_guard<std::mutex> lock(mutex);
    emit_stats_if_due();

    size_t count = 0;
    for (size_t seam = 0; seam != nof_seams; ++seam) {
      if (taps[seam].empty()) {
        continue;
      }
      fan_out visitor{taps[seam]};
      count += registry.drain(static_cast<seam_id>(seam), visitor);
    }
    return count;
  }

  void set_stats_period(std::chrono::milliseconds period) noexcept
  {
    std::lock_guard<std::mutex> lock(mutex);
    stats_period = period;
  }

  void start(std::chrono::microseconds poll_period)
  {
    std::lock_guard<std::mutex> lock(thread_mutex);
    if (thread.joinable()) {
      return;
    }
    stop_requested = false;
    thread         = std::thread([this, poll_period]() {
      std::unique_lock<std::mutex> thread_lock(thread_mutex);
      while (not stop_requested) {
        thread_lock.unlock();
        run_once();
        thread_lock.lock();
        if (nof_subscriptions.load(std::memory_order_relaxed) == 0) {
          // No seam of this worker is armed, so there is nothing to drain until a tap subscribes.
          stop_cv.wait_for(thread_lock, idle_period(poll_period), [this]() {
            return stop_requested or nof_subscriptions.load(std::memory_order_relaxed) != 0;
          });
        } else {
          stop_cv.wait_for(thread_lock, poll_period, [this]() { return stop_requested; });
        }
      }
    });
  }

  void stop()
  {
    std::thread to_join;
    {
      std::lock_guard<std::mutex> lock(thread_mutex);
      stop_requested = true;
      to_join        = std::move(thread);
    }
    stop_cv.notify_all();
    if (to_join.joinable()) {
      to_join.join();
    }
  }

private:
  struct fan_out final : seam_record_visitor {
    explicit fan_out(const std::vector<seam_tap*>& seam_taps_) : seam_taps(seam_taps_) {}

    void on_record(const seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      for (seam_tap* tap : seam_taps) {
        tap->on_record(header, payload);
      }
    }

    const std::vector<seam_tap*>& seam_taps;
  };

  /// \brief Returns how long the thread sleeps while no tap is subscribed.
  ///
  /// A consumer that subscribes to \c seam.stats through the registry, without a tap, still gets its records on time.
  std::chrono::microseconds idle_period(std::chrono::microseconds poll_period)
  {
    // [Implementation-defined] Longest sleep of a thread that has nothing to drain.
    static constexpr std::chrono::seconds longest_sleep{1};
    if (not armed(seam_id::seam_stats)) {
      return longest_sleep;
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (stats_period.count() == 0) {
      return longest_sleep;
    }
    return std::min<std::chrono::microseconds>(longest_sleep,
                                               std::max<std::chrono::microseconds>(stats_period, poll_period));
  }

  struct discard_visitor final : seam_record_visitor {
    void on_record(const seam_record_header&, span<const uint8_t>) noexcept override {}
  };

  void remove_tap_nolock(seam_tap& tap)
  {
    for (size_t seam = 0; seam != nof_seams; ++seam) {
      auto& seam_taps = taps[seam];
      auto  it        = std::find(seam_taps.begin(), seam_taps.end(), &tap);
      if (it != seam_taps.end()) {
        seam_taps.erase(it);
        registry.disarm(static_cast<seam_id>(seam));
        nof_subscriptions.fetch_sub(1, std::memory_order_relaxed);
        if (registry.nof_subscribers(static_cast<seam_id>(seam)) == 0) {
          // Nobody is left to read what the seam still holds, and a later subscriber did not ask for records that
          // precede its subscription.
          discard_visitor discard;
          registry.drain(static_cast<seam_id>(seam), discard);
        }
      }
    }
  }

  void emit_stats_if_due() noexcept
  {
    if (stats_period.count() == 0 || not armed(seam_id::seam_stats)) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_stats < stats_period) {
      return;
    }
    last_stats = now;
    for (size_t seam = 0; seam != nof_seams; ++seam) {
      const seam_stats_record record = registry.stats(static_cast<seam_id>(seam));
      // Seams that never fired carry no information.
      if (record.hits != 0 || record.nof_subscribers != 0) {
        emit(record);
      }
    }
  }

  seam_registry& registry;

  /// Protects the taps and the statistics schedule.
  std::mutex                                    mutex;
  std::array<std::vector<seam_tap*>, nof_seams> taps;
  /// Number of entries in \c taps, for the thread to read without the mutex of the taps.
  std::atomic<unsigned>                         nof_subscriptions{0};
  std::chrono::milliseconds                     stats_period{1000};
  std::chrono::steady_clock::time_point         last_stats{};

  /// Protects the thread handle and its stop request.
  std::mutex              thread_mutex;
  std::condition_variable stop_cv;
  bool                    stop_requested = false;
  std::thread             thread;
};

seam_drain_worker::seam_drain_worker(seam_registry& registry) : pimpl(std::make_unique<impl>(registry)) {}

seam_drain_worker::~seam_drain_worker() = default;

bool seam_drain_worker::add_tap(seam_tap& tap, span<const seam_id> ids)
{
  return pimpl->add_tap(tap, ids);
}

void seam_drain_worker::remove_tap(seam_tap& tap)
{
  pimpl->remove_tap(tap);
}

size_t seam_drain_worker::run_once() noexcept
{
  return pimpl->run_once();
}

void seam_drain_worker::set_stats_period(std::chrono::milliseconds period) noexcept
{
  pimpl->set_stats_period(period);
}

void seam_drain_worker::start(std::chrono::microseconds poll_period)
{
  pimpl->start(poll_period);
}

void seam_drain_worker::stop()
{
  pimpl->stop();
}
