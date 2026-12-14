// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/complex.h"
#include "ocudu/adt/span.h"
#include "ocudu/dapp/runtime/native_worker.h"
#include "ocudu/ran/antenna_topology.h"
#include "ocudu/ran/beamforming/beam_identifier.h"
#include "ocudu/ran/beamforming/beam_weights_codebook.h"
#include "ocudu/ran/precoding/precoding_and_beamforming_info.h"
#include "ocudu/ran/slot_point.h"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace ocudu {

namespace dapp {
class native_hook_point;
}

/// Pre-bound Class-A DL beamformer target.
class dl_dapp_beamformer_target
{
public:
  virtual ~dl_dapp_beamformer_target() = default;

  virtual bool                           active() const noexcept                                    = 0;
  virtual uint32_t                       lane_count() const noexcept                                = 0;
  virtual uint32_t                       worker_id(uint32_t lane) const noexcept                    = 0;
  virtual uint32_t                       backend_id() const noexcept                                = 0;
  virtual dapp::native_invocation_result invoke(uint32_t                              lane,
                                                const ocudu_dapp_beamformer_input_v1& input,
                                                ocudu_dapp_beamformer_output_v1&      output) noexcept = 0;
  virtual void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept = 0;
  virtual void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept             = 0;
};

struct dl_dapp_beamformer_request {
  uint32_t cell_id{0};
  slot_point slot{};
  uint16_t rnti{0};
  uint32_t nof_antennas{1};
  uint32_t nof_tx_ports{1};
  uint32_t nof_layers{1};
  uint32_t nof_prgs{1};
  /// Bitmask of OCUDU_DAPP_BEAMFORMER_MODE_*_V1.
  uint32_t requested_modes{OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1};
  /// Optional UL channel matrix flattened as [nof_antennas, nof_tx_ports, nof_prgs].
  span<const cf_t> channel_matrix;
  /// Optional cell beam weights codebook (used for candidate scoring and fallback beam selection).
  const beam_weights_codebook* codebook{nullptr};
  /// Optional antenna array topology metadata.
  std::optional<antenna_topology> topology;
  /// Optional scalar CSI.
  bool  csi_valid{false};
  float sinr_db{0.0F};
  float rsrp_db{0.0F};
  float noise_variance{0.0F};
  float cqi{0.0F};
  /// Require unit-norm output weights per PRG and layer.
  bool normalize_weights{true};
};

struct dl_dapp_beamformer_result {
  bool used_dapp{false};
  /// Flattened [nof_prgs, nof_antennas, nof_layers] when MODE_WEIGHTS_V1 is set.
  std::vector<cf_t> weights;
  /// Flattened [nof_prgs, nof_layers] when MODE_BEAM_ID_V1 is set.
  std::vector<beam_identifier> beam_ids;
  uint32_t                     valid_modes{0};
  uint32_t                     confidence_q16{0};

  /// Converts a single-beam result into OCUDU's downlink precoding_and_beamforming_info.
  precoding_and_beamforming_info to_precoding_and_beamforming_info() const noexcept
  {
    if (!beam_ids.empty()) {
      return make_single_beam_precoding(beam_ids.front());
    }
    return make_default_precoding();
  }
};

/// Host adapter for Class-A DL beamforming with automatic conventional MRT / codebook fallback.
class dl_dapp_beamformer
{
public:
  explicit dl_dapp_beamformer(std::shared_ptr<dl_dapp_beamformer_target> target,
                              std::chrono::nanoseconds                   deadline = std::chrono::microseconds(500));

  dl_dapp_beamformer_result compute(const dl_dapp_beamformer_request& request, uint32_t lane = 0) const;

  /// Conventional host fallback: conjugate MRT weights and/or max-correlation codebook beam selection.
  static dl_dapp_beamformer_result compute_conventional(const dl_dapp_beamformer_request& request);

private:
  std::shared_ptr<dl_dapp_beamformer_target> target_;
  std::chrono::nanoseconds                   deadline_;
};

/// Adapts an activated native hook point of OCUDU_DAPP_INTERFACE_BEAMFORMER_V1 to the adapter target.
std::shared_ptr<dl_dapp_beamformer_target>
create_native_dl_dapp_beamformer_target(std::shared_ptr<dapp::native_hook_point> point) noexcept;

} // namespace ocudu
