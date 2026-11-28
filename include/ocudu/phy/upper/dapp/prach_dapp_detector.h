// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/dapp/runtime/native_worker.h"
#include <chrono>
#include <cstdint>
#include <memory>

namespace ocudu {

class prach_detector_factory;
class prach_generator_factory;

namespace dapp {
class native_hook_point;
}

/// Pre-bound Class-A PRACH detector target. Each lane is entered by one PRACH detection at a time.
class prach_dapp_detector_target
{
public:
  virtual ~prach_dapp_detector_target() = default;

  virtual bool     active() const noexcept                 = 0;
  virtual uint32_t lane_count() const noexcept             = 0;
  virtual uint32_t worker_id(uint32_t lane) const noexcept = 0;
  virtual uint32_t backend_id() const noexcept             = 0;
  /// OCUDU_DAPP_PRACH_PROFILE_* flags of the bound module.
  virtual uint32_t                       profile_flags() const noexcept { return 0; }
  virtual dapp::native_invocation_result invoke(uint32_t                                  lane,
                                                const ocudu_dapp_prach_detector_input_v1& input,
                                                ocudu_dapp_prach_detector_output_v1&      output) noexcept    = 0;
  virtual void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept = 0;
  virtual void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept             = 0;
  /// Soft completion wall of an accelerator invocation: the module's queued work outlived \p deadline_ns.
  virtual void report_completion_deadline(uint32_t                        lane,
                                          const ocudu_dapp_invocation_v1& invocation,
                                          uint64_t                        observed_latency_ns,
                                          uint64_t                        deadline_ns) noexcept = 0;
};

struct prach_dapp_detector_config {
  /// \brief Lanes handed out: the n-th detector the factory creates takes lane n modulo \c nof_lanes.
  ///
  /// The PRACH executor concurrency: the detector pool creates one detector per concurrent worker, and an executor
  /// of concurrency one runs one detection at a time, so the detectors sharing a lane never overlap. A detector whose
  /// lane the target does not have keeps the host detector.
  unsigned nof_lanes;
  /// Invocation deadline handed to the module; the host falls back when the call returns later.
  std::chrono::nanoseconds deadline{std::chrono::milliseconds(2)};
  /// Soft wall on the completion of a CUDA module's queued work and the readback: a late result is still used and
  /// counted in class_a.completion.deadline_misses.
  std::chrono::nanoseconds completion_deadline{std::chrono::milliseconds(2)};
  /// \brief CUDA packages: whether the module's detections are read through mapped pinned host memory.
  ///
  /// When true (the default) and the device can map host memory, the module writes its detections straight to host
  /// memory and the readback is the stream synchronization alone; otherwise the detections are copied from device
  /// memory after the module's work. Both are valid on every CUDA memory model (discrete, integrated, coherent).
  bool map_results = true;
  /// \brief CUDA packages: how long the lane stream is polled for completion before a blocking synchronization.
  ///
  /// Until this long after the invocation the adapter queries the stream (cudaStreamQuery), which avoids the wake-up
  /// latency of a yielding or blocking synchronization. Zero synchronizes at once.
  std::chrono::nanoseconds completion_poll{std::chrono::microseconds(200)};
  /// \brief CUDA packages: whether a module with OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1 reads the PRACH buffer in place.
  ///
  /// When true (the default), the module declares the flag and the occasion's buffer is CUDA-readable with a strided
  /// layout, the rx tensor is the buffer itself (CBF16) and the adapter's conversion kernel is not run; the module
  /// reports the window energy. Otherwise the adapter converts the symbols to the CF32 tensor.
  bool rx_in_place = true;
};

/// \brief Creates the Class-A PRACH detector adapter.
///
/// Each detector the factory creates wraps one detector of \p fallback. While the target is active, a PRACH occasion
/// the adapter can describe is detected by the module: the adapter converts the occasion's PRACH symbols to CF32
/// (on the host for a host package, on the device for a CUDA package, unless the module reads the CUDA-readable PRACH
/// buffer in place, see prach_dapp_detector_config::rx_in_place), generates the root sequences, invokes the
/// module and maps the detected rows to a prach_detection_result. Any other occasion, and any failed invocation, is
/// detected by the fallback. Detectors created with a logger are wrapped by the logging decorator of
/// prach_detector_factory, so the logged detection time covers the dApp path.
std::shared_ptr<prach_detector_factory>
create_prach_dapp_detector_factory(std::shared_ptr<prach_detector_factory>     fallback,
                                   std::shared_ptr<prach_dapp_detector_target> target,
                                   std::shared_ptr<prach_generator_factory>    generator_factory,
                                   prach_dapp_detector_config                  config) noexcept;

/// Adapts an activated native hook point of OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1 to the adapter target.
std::shared_ptr<prach_dapp_detector_target>
create_native_prach_dapp_detector_target(std::shared_ptr<dapp::native_hook_point> point) noexcept;

} // namespace ocudu
