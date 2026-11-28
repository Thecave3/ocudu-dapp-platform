// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Phase timestamps of a Class-A PRACH detection, for the PRACH dApp benchmark.
///
/// The probe compiles to nothing unless OCUDU_DAPP_PRACH_PROFILE is defined (CMake option of the same name), in which
/// case each mark stores a steady-clock timestamp in a thread-local record of the calling thread.

#pragma once

#include <cstdint>
#ifdef OCUDU_DAPP_PRACH_PROFILE
#include <chrono>
#endif

namespace ocudu::dapp {

/// Points of a PRACH detection marked by the probe, in the order the detection passes them.
enum class prach_probe_point : unsigned {
  /// Entry of the adapter's detect().
  detect_begin,
  /// The occasion's metadata is ready.
  described,
  /// The root sequences are ready on the host.
  roots_ready,
  /// The PRACH buffer is ordered for device reading (CUDA path).
  buffer_prepared,
  /// The rx symbols and roots are staged for the module.
  inputs_staged,
  /// The invocation's tensor views are built.
  views_ready,
  /// Entry of the runtime worker's PRACH invoke.
  runtime_entered,
  /// The runtime accepted the input.
  input_validated,
  /// The runtime is about to call the module.
  module_entered,
  /// The module call returned.
  module_returned,
  /// The runtime returned to the adapter.
  runtime_returned,
  /// The module's queued work and the readback completed (CUDA path).
  synchronized,
  /// The detection result is built.
  result_mapped,
  count
};

/// Timestamps of the last detection on one thread, in steady-clock nanoseconds; zero marks a point not reached.
struct prach_probe_record {
  uint64_t ns[static_cast<unsigned>(prach_probe_point::count)];
};

#ifdef OCUDU_DAPP_PRACH_PROFILE
inline thread_local prach_probe_record prach_probe{};

/// Stores the current time for \p point.
inline void prach_probe_mark(prach_probe_point point) noexcept
{
  prach_probe.ns[static_cast<unsigned>(point)] = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

/// Clears the record and marks the start of a detection.
inline void prach_probe_begin() noexcept
{
  prach_probe = {};
  prach_probe_mark(prach_probe_point::detect_begin);
}

#define OCUDU_DAPP_PRACH_PROBE_BEGIN() ::ocudu::dapp::prach_probe_begin()
#define OCUDU_DAPP_PRACH_PROBE(point) ::ocudu::dapp::prach_probe_mark(::ocudu::dapp::prach_probe_point::point)
#else
#define OCUDU_DAPP_PRACH_PROBE_BEGIN() static_cast<void>(0)
#define OCUDU_DAPP_PRACH_PROBE(point) static_cast<void>(0)
#endif

} // namespace ocudu::dapp
