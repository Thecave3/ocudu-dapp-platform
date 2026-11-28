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

class pucch_processor_factory;
class uci_decoder_factory;

namespace dapp {
class native_hook_point;
}

/// Pre-bound Class-A PUCCH detector target. Each lane is entered by one PUCCH processor at a time.
class pucch_dapp_detector_target
{
public:
  virtual ~pucch_dapp_detector_target() = default;

  virtual bool     active() const noexcept                 = 0;
  virtual uint32_t lane_count() const noexcept             = 0;
  virtual uint32_t worker_id(uint32_t lane) const noexcept = 0;
  virtual uint32_t backend_id() const noexcept             = 0;
  /// Whether the bound module's profile admits a reception of \p format (OCUDU_DAPP_PUCCH_FORMAT_*) on
  /// \p nof_rx_ports ports and \p nof_prb PRBs.
  virtual bool serves(uint32_t format, uint32_t nof_rx_ports, uint32_t nof_prb) const noexcept           = 0;
  virtual dapp::native_invocation_result invoke(uint32_t                                  lane,
                                                const ocudu_dapp_pucch_detector_input_v1& input,
                                                ocudu_dapp_pucch_detector_output_v1&      output) noexcept    = 0;
  virtual void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept = 0;
  virtual void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept             = 0;
  /// Soft completion wall of an accelerator invocation: the module's queued work outlived \p deadline_ns.
  virtual void report_completion_deadline(uint32_t                        lane,
                                          const ocudu_dapp_invocation_v1& invocation,
                                          uint64_t                        observed_latency_ns,
                                          uint64_t                        deadline_ns) noexcept = 0;
};

struct pucch_dapp_detector_config {
  /// \brief Lanes handed out: the n-th processor the factory creates takes lane n modulo \c nof_lanes.
  ///
  /// The PUCCH executor concurrency: the processor pool creates one processor per concurrent worker, and an executor
  /// of concurrency one runs one reception at a time, so the processors sharing a lane never overlap. A processor
  /// whose lane the target does not have keeps the host processor.
  unsigned nof_lanes;
  /// Invocation deadline handed to the module; the host falls back when the call returns later.
  std::chrono::nanoseconds deadline{std::chrono::milliseconds(1)};
  /// Soft wall on the completion of a CUDA module's queued work and the readback: a late result is still used and
  /// counted in class_a.completion.deadline_misses.
  std::chrono::nanoseconds completion_deadline{std::chrono::milliseconds(1)};
  /// \brief CUDA packages: whether the tensors live in mapped pinned host memory.
  ///
  /// When true (the default) and the device can map host memory, the host writes the inputs and reads the results in
  /// place, and the exchange costs the stream synchronization alone; otherwise the tensors live in device memory and
  /// are copied around the module's work.
  bool map_results = true;
  /// \brief CUDA packages: how long the lane stream is polled for completion before a blocking synchronization.
  ///
  /// Zero synchronizes at once.
  std::chrono::nanoseconds completion_poll{std::chrono::microseconds(200)};
};

/// \brief Creates the Class-A PUCCH detector adapter.
///
/// Each processor the factory creates wraps one processor of \p fallback. While the target is active, a PUCCH
/// reception the module's profile admits is detected (formats 0 and 1) or demodulated (formats 2, 3 and 4) by the
/// module: the adapter extracts the resource elements of the PUCCH resource from the grid, generates the reference
/// sequences, invokes the module and maps its decisions to the processor result; for formats 2, 3 and 4 it quantizes
/// and descrambles the module's soft bits and decodes the UCI with a decoder of \p decoder_factory, as the host
/// processor does. Any other reception, and any failed invocation, is processed by the fallback. Processors created
/// with a logger are wrapped by the logging decorator of pucch_processor_factory.
std::shared_ptr<pucch_processor_factory>
create_pucch_dapp_processor_factory(std::shared_ptr<pucch_processor_factory>    fallback,
                                    std::shared_ptr<pucch_dapp_detector_target> target,
                                    std::shared_ptr<uci_decoder_factory>        decoder_factory,
                                    pucch_dapp_detector_config                  config) noexcept;

/// Adapts an activated native hook point of OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1 to the adapter target.
std::shared_ptr<pucch_dapp_detector_target>
create_native_pucch_dapp_detector_target(std::shared_ptr<dapp::native_hook_point> point) noexcept;

} // namespace ocudu
