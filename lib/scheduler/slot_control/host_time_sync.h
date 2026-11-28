// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include <cstdint>

namespace ocudu {

/// \brief Synchronisation of the wall clock of the host, as the kernel states it.
///
/// The state is read with \c adjtimex(), a system call, by \c refresh() and kept in one atomic word that
/// \c load() reads with one relaxed load. The scheduler thread only loads it.
struct host_time_sync_state {
  /// The kernel states that the clock is synchronised.
  bool synchronised = false;
  /// The kernel knows the offset between TAI and UTC.
  bool tai_known = false;
  /// TAI minus UTC in seconds, when known.
  int32_t tai_offset_s = 0;
  /// Estimated maximum error of the clock in microseconds, saturated to 2^24 - 1.
  uint32_t max_error_us = 0;
};

/// Process-wide cache of the synchronisation of the wall clock of the host.
class host_time_sync
{
public:
  /// [Implementation-defined] Age after which \c refresh_if_stale() reads the kernel again.
  static constexpr uint64_t refresh_period_ns = 1'000'000'000;

  /// Returns the last state read from the kernel. It is unsynchronised until the first refresh. Real-time safe.
  static host_time_sync_state load() noexcept;

  /// Reads the state from the kernel. Not for a real-time thread: it is a system call.
  static void refresh() noexcept;

  /// Reads the state from the kernel when the cached one is older than \c refresh_period_ns.
  static void refresh_if_stale(uint64_t monotonic_now_ns) noexcept;

  /// Replaces the cached state, for tests. \c refresh_if_stale() keeps it until \c clear_test_state().
  static void set_for_test(const host_time_sync_state& state) noexcept;

  /// Forgets the state set by \c set_for_test().
  static void clear_test_state() noexcept;
};

} // namespace ocudu
