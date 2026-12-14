// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/phy/upper/dapp/dl_dapp_beamformer.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>

using namespace ocudu;

namespace {

uint64_t steady_now_ns() noexcept
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

ocudu_dapp_tensor_view_v1 make_host_tensor(void*           data,
                                           uint32_t        element_type,
                                           uint32_t        layout_id,
                                           uint32_t        rank,
                                           const uint64_t* dimensions,
                                           const uint64_t* byte_strides,
                                           uint64_t        byte_length,
                                           uint32_t        access) noexcept
{
  ocudu_dapp_tensor_view_v1 view{};
  view.struct_size    = sizeof(view);
  view.abi_major      = OCUDU_DAPP_ABI_MAJOR_V1;
  view.abi_minor      = OCUDU_DAPP_ABI_MINOR_V1;
  view.domain         = OCUDU_DAPP_MEM_HOST_V1;
  view.backend_id     = OCUDU_DAPP_BACKEND_HOST_V1;
  view.element_type   = element_type;
  view.rank           = rank;
  view.access                = access;
  view.allocation_id         = 1;
  view.allocation_generation = 1;
  view.lease_token           = 1;
  view.native_handle         = reinterpret_cast<uint64_t>(data);
  view.byte_length    = byte_length;
  view.layout_id      = layout_id;
  view.layout_version = 1;
  for (uint32_t i = 0; i != rank; ++i) {
    view.dimensions[i]   = dimensions[i];
    view.byte_strides[i] = byte_strides[i];
  }
  return view;
}

class native_dl_dapp_beamformer_target final : public dl_dapp_beamformer_target
{
public:
  explicit native_dl_dapp_beamformer_target(std::shared_ptr<dapp::native_hook_point> point_) :
    point(std::move(point_))
  {
  }

  bool     active() const noexcept override { return point != nullptr && point->active(); }
  uint32_t lane_count() const noexcept override { return point != nullptr ? point->lane_count() : 0U; }
  uint32_t worker_id(uint32_t lane) const noexcept override
  {
    return point != nullptr ? point->worker_id(lane) : 0U;
  }
  uint32_t backend_id() const noexcept override
  {
    return point != nullptr ? point->backend_id() : OCUDU_DAPP_BACKEND_HOST_V1;
  }
  dapp::native_invocation_result invoke(uint32_t                              lane,
                                        const ocudu_dapp_beamformer_input_v1& input,
                                        ocudu_dapp_beamformer_output_v1&      output) noexcept override
  {
    return point != nullptr ? point->invoke(lane, input, output)
                            : dapp::native_invocation_result{OCUDU_DAPP_BYPASS_V1, true};
  }
  void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept override
  {
    if (point != nullptr) {
      point->report_failure(lane, invocation, OCUDU_DAPP_INVALID_OUTPUT_V1);
    }
  }
  void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept override
  {
    if (point != nullptr) {
      point->record_class_a_fallback(lane, reason);
    }
  }

private:
  std::shared_ptr<dapp::native_hook_point> point;
};

} // namespace

std::shared_ptr<dl_dapp_beamformer_target>
ocudu::create_native_dl_dapp_beamformer_target(std::shared_ptr<dapp::native_hook_point> point) noexcept
{
  if (!point || point->interface_id() != OCUDU_DAPP_INTERFACE_BEAMFORMER_V1) {
    return nullptr;
  }
  return std::make_shared<native_dl_dapp_beamformer_target>(std::move(point));
}

dl_dapp_beamformer::dl_dapp_beamformer(std::shared_ptr<dl_dapp_beamformer_target> target,
                                       std::chrono::nanoseconds                   deadline) :
  target_(std::move(target)), deadline_(deadline)
{
}

dl_dapp_beamformer_result dl_dapp_beamformer::compute_conventional(const dl_dapp_beamformer_request& request)
{
  dl_dapp_beamformer_result result{};
  result.used_dapp      = false;
  result.valid_modes    = request.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1;
  result.confidence_q16 = 65536U;

  const uint32_t nof_ant    = std::max(1U, request.nof_antennas);
  const uint32_t nof_layers = std::max(1U, std::min(request.nof_layers, nof_ant));
  const uint32_t nof_prgs   = std::max(1U, request.nof_prgs);
  const bool     has_chan =
      !request.channel_matrix.empty() &&
      request.channel_matrix.size() ==
          static_cast<size_t>(nof_ant) * static_cast<size_t>(std::max(1U, request.nof_tx_ports)) * nof_prgs;

  if ((request.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1) != 0) {
    result.weights.assign(static_cast<size_t>(nof_prgs) * nof_ant * nof_layers, cf_t{0.0F, 0.0F});
    for (uint32_t prg = 0; prg != nof_prgs; ++prg) {
      for (uint32_t layer = 0; layer != nof_layers; ++layer) {
        double norm_sq = 0.0;
        for (uint32_t ant = 0; ant != nof_ant; ++ant) {
          cf_t w{0.0F, 0.0F};
          if (has_chan) {
            const uint32_t tx_port = layer % std::max(1U, request.nof_tx_ports);
            const size_t   ch_idx  = (static_cast<size_t>(ant) * request.nof_tx_ports + tx_port) * nof_prgs + prg;
            w                      = std::conj(request.channel_matrix[ch_idx]);
          } else {
            w = (ant == layer) ? cf_t{1.0F, 0.0F} : cf_t{0.0F, 0.0F};
          }
          const size_t w_idx = (static_cast<size_t>(prg) * nof_ant + ant) * nof_layers + layer;
          result.weights[w_idx] = w;
          norm_sq += static_cast<double>(std::norm(w));
        }
        if (norm_sq <= 1e-12) {
          const size_t w_idx    = (static_cast<size_t>(prg) * nof_ant + (layer % nof_ant)) * nof_layers + layer;
          result.weights[w_idx] = cf_t{1.0F, 0.0F};
          norm_sq               = 1.0;
        }
        if (request.normalize_weights) {
          const float inv_norm = static_cast<float>(1.0 / std::sqrt(norm_sq));
          for (uint32_t ant = 0; ant != nof_ant; ++ant) {
            const size_t w_idx = (static_cast<size_t>(prg) * nof_ant + ant) * nof_layers + layer;
            result.weights[w_idx] *= inv_norm;
          }
        }
      }
    }
  }

  if ((request.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1) != 0) {
    result.beam_ids.assign(static_cast<size_t>(nof_prgs) * nof_layers, to_beam_id(0));
    const uint32_t nof_beams = request.codebook != nullptr ? request.codebook->get_nof_beams() : 0U;
    if (has_chan && nof_beams > 0 && request.codebook->get_nof_antennas() == nof_ant) {
      for (uint32_t prg = 0; prg != nof_prgs; ++prg) {
        for (uint32_t layer = 0; layer != nof_layers; ++layer) {
          const uint32_t tx_port   = layer % std::max(1U, request.nof_tx_ports);
          uint16_t       best_beam = 0;
          double         best_gain = -1.0;
          for (uint32_t b = 0; b != nof_beams; ++b) {
            std::complex<double> inner{0.0, 0.0};
            for (uint32_t ant = 0; ant != nof_ant; ++ant) {
              const size_t ch_idx = (static_cast<size_t>(ant) * request.nof_tx_ports + tx_port) * nof_prgs + prg;
              const cf_t   h      = request.channel_matrix[ch_idx];
              const cf_t   w      = request.codebook->get_coefficient(to_beam_id(static_cast<uint16_t>(b)), ant);
              inner += std::complex<double>(h.real(), h.imag()) * std::complex<double>(w.real(), w.imag());
            }
            const double gain = std::norm(inner);
            if (gain > best_gain) {
              best_gain = gain;
              best_beam = static_cast<uint16_t>(b);
            }
          }
          result.beam_ids[static_cast<size_t>(prg) * nof_layers + layer] = to_beam_id(best_beam);
        }
      }
    }
  }

  return result;
}

dl_dapp_beamformer_result dl_dapp_beamformer::compute(const dl_dapp_beamformer_request& request, uint32_t lane) const
{
  if (!target_ || !target_->active() || lane >= target_->lane_count() ||
      target_->backend_id() != OCUDU_DAPP_BACKEND_HOST_V1) {
    return compute_conventional(request);
  }

  static std::atomic<uint64_t> next_invocation_id{1};

  ocudu_dapp_beamformer_metadata_v1 metadata{};
  metadata.struct_size     = sizeof(metadata);
  metadata.abi_major       = OCUDU_DAPP_ABI_MAJOR_V1;
  metadata.abi_minor       = OCUDU_DAPP_ABI_MINOR_V1;
  metadata.nof_antennas    = request.nof_antennas;
  metadata.nof_tx_ports    = request.nof_tx_ports;
  metadata.nof_layers      = request.nof_layers;
  metadata.nof_prgs        = request.nof_prgs;
  metadata.requested_modes = request.requested_modes;
  metadata.rnti            = request.rnti;
  if (request.topology.has_value()) {
    const antenna_topology topo = *request.topology;
    metadata.nof_panels         = static_cast<uint16_t>(get_nof_antenna_panels(topo));
    metadata.nof_pols           = static_cast<uint16_t>((static_cast<uint16_t>(topo) & 0xfU) + 1U);
    metadata.nof_ant_dim1       = static_cast<uint16_t>(get_nof_antenna_elements_dim1(topo));
    metadata.nof_ant_dim2       = static_cast<uint16_t>(get_nof_antenna_elements_dim2(topo));
  }
  if (request.csi_valid) {
    metadata.flags |= OCUDU_DAPP_BEAMFORMER_FLAG_CSI_VALID_V1;
    metadata.sinr_db        = request.sinr_db;
    metadata.rsrp_db        = request.rsrp_db;
    metadata.noise_variance = request.noise_variance;
    metadata.cqi            = request.cqi;
  }
  if (request.normalize_weights) {
    metadata.flags |= OCUDU_DAPP_BEAMFORMER_FLAG_NORMALIZE_WEIGHTS_V1;
  }

  ocudu_dapp_beamformer_input_v1 input{};
  input.invocation.struct_size        = sizeof(input.invocation);
  input.invocation.abi_major          = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor          = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id      = next_invocation_id.fetch_add(1, std::memory_order_relaxed);
  input.invocation.cell_id            = request.cell_id;
  input.invocation.worker_id          = target_->worker_id(lane);
  input.invocation.radio_time.sfn     = request.slot.valid() ? request.slot.sfn() : 0U;
  input.invocation.radio_time.slot    = request.slot.valid() ? request.slot.slot_index() : 0U;
  input.invocation.deadline_monotonic_ns = steady_now_ns() + static_cast<uint64_t>(deadline_.count());

  std::vector<cf_t> channel_buf;
  if (!request.channel_matrix.empty()) {
    metadata.flags |= OCUDU_DAPP_BEAMFORMER_FLAG_CHANNEL_VALID_V1;
    channel_buf.assign(request.channel_matrix.begin(), request.channel_matrix.end());
    const uint64_t dims[3]    = {request.nof_antennas, request.nof_tx_ports, request.nof_prgs};
    const uint64_t strides[3] = {static_cast<uint64_t>(request.nof_tx_ports) * request.nof_prgs * 8U,
                                 static_cast<uint64_t>(request.nof_prgs) * 8U,
                                 8U};
    input.channel_matrix      = make_host_tensor(channel_buf.data(),
                                            OCUDU_DAPP_ELEMENT_CF32_V1,
                                            OCUDU_DAPP_LAYOUT_BEAMFORMER_CHANNEL_ANT_TX_PRG_CF32_V1,
                                            3,
                                            dims,
                                            strides,
                                            channel_buf.size() * sizeof(cf_t),
                                            OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1);
  }

  std::vector<cf_t> codebook_buf;
  if (request.codebook != nullptr && request.codebook->get_nof_beams() > 0 &&
      request.codebook->get_nof_antennas() == request.nof_antennas) {
    const uint32_t nof_beams = request.codebook->get_nof_beams();
    metadata.nof_codebook_beams = nof_beams;
    metadata.flags |= OCUDU_DAPP_BEAMFORMER_FLAG_CODEBOOK_VALID_V1;
    codebook_buf.resize(static_cast<size_t>(nof_beams) * request.nof_antennas);
    for (uint32_t b = 0; b != nof_beams; ++b) {
      for (uint32_t ant = 0; ant != request.nof_antennas; ++ant) {
        codebook_buf[static_cast<size_t>(b) * request.nof_antennas + ant] =
            request.codebook->get_coefficient(to_beam_id(static_cast<uint16_t>(b)), ant);
      }
    }
    const uint64_t dims[2]    = {nof_beams, request.nof_antennas};
    const uint64_t strides[2] = {static_cast<uint64_t>(request.nof_antennas) * 8U, 8U};
    input.codebook            = make_host_tensor(codebook_buf.data(),
                                      OCUDU_DAPP_ELEMENT_CF32_V1,
                                      OCUDU_DAPP_LAYOUT_BEAMFORMER_CODEBOOK_BEAM_ANT_CF32_V1,
                                      2,
                                      dims,
                                      strides,
                                      codebook_buf.size() * sizeof(cf_t),
                                      OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1);
  }

  input.metadata.struct_size             = sizeof(input.metadata);
  input.metadata.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
  input.metadata.abi_minor               = OCUDU_DAPP_ABI_MINOR_V1;
  input.metadata.metadata_schema_id      = OCUDU_DAPP_METADATA_BEAMFORMER_V1;
  input.metadata.metadata_schema_version = 1;
  input.metadata.metadata.data           = &metadata;
  input.metadata.metadata.size           = sizeof(metadata);

  ocudu_dapp_beamformer_output_v1 output{};
  output.struct_size = sizeof(output);
  output.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  output.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;

  std::vector<cf_t> weights_buf;
  if ((request.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1) != 0) {
    weights_buf.resize(static_cast<size_t>(request.nof_prgs) * request.nof_antennas * request.nof_layers);
    const uint64_t dims[3]    = {request.nof_prgs, request.nof_antennas, request.nof_layers};
    const uint64_t strides[3] = {static_cast<uint64_t>(request.nof_antennas) * request.nof_layers * 8U,
                                 static_cast<uint64_t>(request.nof_layers) * 8U,
                                 8U};
    output.weights            = make_host_tensor(weights_buf.data(),
                                      OCUDU_DAPP_ELEMENT_CF32_V1,
                                      OCUDU_DAPP_LAYOUT_BEAMFORMER_WEIGHTS_PRG_ANT_LAYER_CF32_V1,
                                      3,
                                      dims,
                                      strides,
                                      weights_buf.size() * sizeof(cf_t),
                                      OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1 |
                                          OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1);
  }

  std::vector<uint16_t> beam_id_buf;
  if ((request.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1) != 0) {
    beam_id_buf.resize(static_cast<size_t>(request.nof_prgs) * request.nof_layers);
    const uint64_t dims[2]    = {request.nof_prgs, request.nof_layers};
    const uint64_t strides[2] = {static_cast<uint64_t>(request.nof_layers) * 2U, 2U};
    output.beam_ids           = make_host_tensor(beam_id_buf.data(),
                                       OCUDU_DAPP_ELEMENT_U16_V1,
                                       OCUDU_DAPP_LAYOUT_BEAMFORMER_BEAM_IDS_PRG_LAYER_U16_V1,
                                       2,
                                       dims,
                                       strides,
                                       beam_id_buf.size() * sizeof(uint16_t),
                                       OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1 |
                                           OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1);
  }

  const auto invoke_result = target_->invoke(lane, input, output);
  if (invoke_result.invoke_fallback || invoke_result.status != OCUDU_DAPP_OK_V1) {
    return compute_conventional(request);
  }

  dl_dapp_beamformer_result result{};
  result.used_dapp      = true;
  result.valid_modes    = output.valid_modes;
  result.confidence_q16 = output.confidence_q16;
  result.weights        = std::move(weights_buf);
  result.beam_ids.reserve(beam_id_buf.size());
  for (uint16_t id : beam_id_buf) {
    result.beam_ids.push_back(to_beam_id(id));
  }
  return result;
}
