// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixture_common.h"
#include "ocudu/dapp/use_cases/v1/beamformer.h"
#include <cmath>
#include <complex>
#include <new>

namespace {

struct worker_context {
  fixture_control* control;
  uint32_t         worker_id;
};

ocudu_dapp_status_v1 create_worker(void* instance, uint32_t worker_id, void** output)
{
  if (instance == nullptr || output == nullptr) {
    return OCUDU_DAPP_INVALID_INPUT_V1;
  }
  auto* control = static_cast<fixture_control*>(instance);
  auto* worker  = new (std::nothrow) worker_context{control, worker_id};
  if (worker == nullptr) {
    return OCUDU_DAPP_RESOURCE_V1;
  }
  control->data_worker_creates.fetch_add(1, std::memory_order_relaxed);
  *output = worker;
  return OCUDU_DAPP_OK_V1;
}

void destroy_worker(void*, void* context)
{
  auto* worker = static_cast<worker_context*>(context);
  worker->control->data_worker_destroys.fetch_add(1, std::memory_order_relaxed);
  delete worker;
}

ocudu_dapp_status_v1 invoke(void*                                 context,
                            const ocudu_dapp_beamformer_input_v1* input,
                            ocudu_dapp_beamformer_output_v1*      output)
{
  auto* worker = static_cast<worker_context*>(context);
  if (worker == nullptr || input == nullptr || output == nullptr || input->invocation.worker_id != worker->worker_id) {
    return OCUDU_DAPP_INVALID_INPUT_V1;
  }
  auto& control = *worker->control;
  control.data_invocations.fetch_add(1, std::memory_order_relaxed);
  const auto status = control.data_status.load(std::memory_order_relaxed);
  if (status != OCUDU_DAPP_OK_V1) {
    return status;
  }
  if (control.replace_data_output.load(std::memory_order_relaxed)) {
    ++output->weights.allocation_id;
    return OCUDU_DAPP_OK_V1;
  }

  const auto& bf = *static_cast<const ocudu_dapp_beamformer_metadata_v1*>(input->metadata.metadata.data);
  const bool  has_channel  = (bf.flags & OCUDU_DAPP_BEAMFORMER_FLAG_CHANNEL_VALID_V1) != 0;
  const bool  has_codebook = (bf.flags & OCUDU_DAPP_BEAMFORMER_FLAG_CODEBOOK_VALID_V1) != 0;
  const auto* ch           = has_channel ? reinterpret_cast<const std::complex<float>*>(
                                     static_cast<uintptr_t>(input->channel_matrix.native_handle +
                                                            input->channel_matrix.byte_offset))
                                         : nullptr;
  const auto* cb           = has_codebook ? reinterpret_cast<const std::complex<float>*>(
                                      static_cast<uintptr_t>(input->codebook.native_handle +
                                                             input->codebook.byte_offset))
                                          : nullptr;

  if ((bf.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1) != 0) {
    auto* weights = reinterpret_cast<std::complex<float>*>(
        static_cast<uintptr_t>(output->weights.native_handle + output->weights.byte_offset));
    for (uint32_t prg = 0; prg != bf.nof_prgs; ++prg) {
      for (uint32_t layer = 0; layer != bf.nof_layers; ++layer) {
        double norm_sq = 0.0;
        for (uint32_t ant = 0; ant != bf.nof_antennas; ++ant) {
          std::complex<float> w{0.0F, 0.0F};
          if (ch != nullptr) {
            const uint32_t tx_port = layer % bf.nof_tx_ports;
            w                      = std::conj(ch[(static_cast<size_t>(ant) * bf.nof_tx_ports + tx_port) * bf.nof_prgs + prg]);
          } else {
            w = (ant == layer) ? std::complex<float>{1.0F, 0.0F} : std::complex<float>{0.0F, 0.0F};
          }
          weights[(static_cast<size_t>(prg) * bf.nof_antennas + ant) * bf.nof_layers + layer] = w;
          norm_sq += static_cast<double>(std::norm(w));
        }
        if (norm_sq <= 1e-12) {
          weights[(static_cast<size_t>(prg) * bf.nof_antennas + layer) * bf.nof_layers + layer] = {1.0F, 0.0F};
          norm_sq = 1.0;
        }
        const float inv = static_cast<float>(1.0 / std::sqrt(norm_sq));
        for (uint32_t ant = 0; ant != bf.nof_antennas; ++ant) {
          weights[(static_cast<size_t>(prg) * bf.nof_antennas + ant) * bf.nof_layers + layer] *= inv;
        }
      }
    }
  }

  if ((bf.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1) != 0) {
    auto* beam_ids = reinterpret_cast<uint16_t*>(
        static_cast<uintptr_t>(output->beam_ids.native_handle + output->beam_ids.byte_offset));
    for (uint32_t prg = 0; prg != bf.nof_prgs; ++prg) {
      for (uint32_t layer = 0; layer != bf.nof_layers; ++layer) {
        uint16_t best_beam = 0;
        if (ch != nullptr && cb != nullptr) {
          const uint32_t tx_port   = layer % bf.nof_tx_ports;
          double         best_gain = -1.0;
          for (uint32_t b = 0; b != bf.nof_codebook_beams; ++b) {
            std::complex<double> acc{0.0, 0.0};
            for (uint32_t ant = 0; ant != bf.nof_antennas; ++ant) {
              const auto h = ch[(static_cast<size_t>(ant) * bf.nof_tx_ports + tx_port) * bf.nof_prgs + prg];
              const auto w = cb[static_cast<size_t>(b) * bf.nof_antennas + ant];
              acc += std::complex<double>(h.real(), h.imag()) * std::complex<double>(w.real(), w.imag());
            }
            const double gain = std::norm(acc);
            if (gain > best_gain) {
              best_gain = gain;
              best_beam = static_cast<uint16_t>(b);
            }
          }
        }
        beam_ids[static_cast<size_t>(prg) * bf.nof_layers + layer] = best_beam;
      }
    }
  }

  output->valid_modes    = bf.requested_modes;
  output->confidence_q16 = 65536U;
  return OCUDU_DAPP_OK_V1;
}

const ocudu_dapp_worker_api_v1           worker_api = {sizeof(ocudu_dapp_worker_api_v1),
                                                       OCUDU_DAPP_ABI_MAJOR_V1,
                                                       OCUDU_DAPP_ABI_MINOR_V1,
                                                       create_worker,
                                                       destroy_worker,
                                                       {}};
const ocudu_dapp_beamformer_interface_v1 beamformer = {worker_api, invoke, {}};
const ocudu_dapp_beamformer_profile_v1   profile    = {sizeof(ocudu_dapp_beamformer_profile_v1),
                                                       OCUDU_DAPP_ABI_MAJOR_V1,
                                                       OCUDU_DAPP_ABI_MINOR_V1,
                                                       OCUDU_DAPP_BEAMFORMER_PROFILE_V1,
                                                       8,
                                                       2,
                                                       16,
                                                       OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1,
                                                       0,
                                                       {}};
const ocudu_dapp_interface_descriptor_v1 interface  = {sizeof(ocudu_dapp_interface_descriptor_v1),
                                                       OCUDU_DAPP_ABI_MAJOR_V1,
                                                       OCUDU_DAPP_ABI_MINOR_V1,
                                                       OCUDU_DAPP_INTERFACE_BEAMFORMER_V1,
                                                       1,
                                                       0,
                                                       OCUDU_DAPP_CLASS_A_INLINE_V1,
                                                       1U << (OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1 - 1),
                                                       OCUDU_DAPP_THREADING_PER_WORKER_V1,
                                                       0,
                                                       &beamformer,
                                                       0,
                                                       &profile,
                                                       {}};

} // namespace

extern "C" OCUDU_DAPP_EXPORT_V1 ocudu_dapp_status_v1 ocudu_dapp_query_v1(const ocudu_dapp_host_info_v1*,
                                                                         ocudu_dapp_module_v1* module)
{
  populate_valid_module(module);
  module->interfaces     = &interface;
  module->nof_interfaces = 1;
  return OCUDU_DAPP_OK_V1;
}
