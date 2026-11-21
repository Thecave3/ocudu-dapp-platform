// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_registry.h"
#include <chrono>
#include <memory>

namespace ocudu {
namespace seams {

/// \brief Consumer of the records of one or more seams.
///
/// The drain worker calls it from its thread. An implementation bounds its own work and its own queues.
class seam_tap : public seam_record_visitor
{
public:
  /// \brief How long the records of this tap may wait in their seams before the worker drains them.
  ///
  /// Zero, the default, asks for a drain every poll period. A longer delay lets the worker poll less often while the
  /// seams of its taps are quiet: a tap of rare records (such as \c bearer.identity) then does not keep the worker
  /// waking up every poll period on its own.
  std::chrono::microseconds tolerated_delay{0};
};

/// \brief Drains the armed seams on a non-real-time thread and fans the records out to the taps.
///
/// One worker serves the registry. It also produces the records of seam \c seam.stats.
class seam_drain_worker
{
public:
  explicit seam_drain_worker(seam_registry& registry = seam_registry::instance());
  ~seam_drain_worker();

  seam_drain_worker(const seam_drain_worker&)            = delete;
  seam_drain_worker& operator=(const seam_drain_worker&) = delete;

  /// \brief Subscribes a tap to a set of seams and arms them.
  ///
  /// The tap outlives its subscription. Returns false if the tap is already subscribed or a seam cannot be armed.
  bool add_tap(seam_tap& tap, span<const seam_id> ids);

  /// \brief Removes a tap and releases its subscriptions. The tap is not called after the method returns.
  ///
  /// The records still pending in a seam that is left without subscriber are discarded.
  void remove_tap(seam_tap& tap);

  /// \brief Drains every seam that has a tap once.
  ///
  /// Call it from a single non-real-time thread or executor when the worker thread is not started.
  /// \return The number of records handed to the taps.
  size_t run_once() noexcept;

  /// Sets how often the worker produces the records of seam \c seam.stats. Zero stops them.
  void set_stats_period(std::chrono::milliseconds period) noexcept;

  /// \brief Starts a thread that calls \c run_once() with the given period.
  ///
  /// While no tap is subscribed the thread sleeps for up to a second at a time. While a round finds no record, the
  /// thread doubles its wait, up to the shortest \c seam_tap::tolerated_delay of the subscribed taps (the poll period
  /// when a tap tolerates no delay); a round that finds a record brings it back to the poll period.
  void start(std::chrono::microseconds poll_period = std::chrono::milliseconds(1));

  /// Stops the thread of the worker. The taps stay subscribed.
  void stop();

  /// Number of rounds the thread of the worker has run since it started, for diagnostics.
  uint64_t nof_rounds() const noexcept;

private:
  class impl;
  std::unique_ptr<impl> pimpl;
};

} // namespace seams
} // namespace ocudu
