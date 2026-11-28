// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "pusch_dapp_inline_receiver.h"
#include "native_cuda_control_context.h"
#include "pusch_inline_replacement.h"
#include "pusch_resident_dapp_cuda.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/support/math/math_utils.h"
#include <cmath>
#include <cstdlib>
#include <cuda_runtime.h>
#include <pusch_e2e_dapp.h>

using namespace ocudu;

namespace {

/// \brief Post-EQ SINR from the mean of the equalized noise variances (scheduler-facing CSI).
///
/// When a Class-A dApp replaces the equalization, the conventional SINR is not computed. Derive the SINR from the same
/// post-EQ noise tensor used by the soft demapper: SINR_dB = -10 log10(mean σ²), that is, the SINR under an assumed
/// unit signal power. Reference Class-A estimators publish the physical post-equalization disturbance in that
/// normalization, so no calibration is required by default.
///
/// A positive default used by the older self-fit-residual estimator is unsafe with the physical-noise contract:
/// closed-loop PUSCH power control interprets the inflated SINR as excess link margin and repeatedly commands the UE
/// down. Keep an explicit override (OCUDU_DAPP_UL_SINR_CAL_DB) for legacy or vendor modules with a documented noise
/// convention, but never apply an empirical offset to every Class-A module.
bool post_eq_sinr_db_from_mean_noise(float mean, float& sinr_db)
{
  static const float host_convention_cal_db = []() {
    if (const char* env = std::getenv("OCUDU_DAPP_UL_SINR_CAL_DB")) {
      char*       end   = nullptr;
      const float value = std::strtof(env, &end);
      if (end != env && std::isfinite(value) && value >= -20.0f && value <= 20.0f) {
        return value;
      }
    }
    return 0.0f;
  }();

  // Per-RE erasure filtering is performed on device before reduction. Do not
  // filter the rounded mean again: a mean near 1e5 may round to that boundary.
  if (!std::isfinite(mean) || mean <= 0.0f) {
    return false;
  }
  sinr_db = -convert_power_to_dB(mean) + host_convention_cal_db;
  return std::isfinite(sinr_db);
}

} // namespace

pusch_dapp_inline_receiver::pusch_dapp_inline_receiver(std::shared_ptr<pusch_resident_dapp> dapp_) :
  dapp(std::move(dapp_))
{
}

bool pusch_dapp_inline_receiver::bind(void* stream, void* metrics_context_)
{
  if (!dapp || (stream == nullptr)) {
    return false;
  }
  auto context = capture_native_cuda_control_context(reinterpret_cast<uintptr_t>(stream));
  if (!context || !dapp->bind_control_context(std::move(context))) {
    return false;
  }
  metrics_context = metrics_context_;

  // Resolve the metric kernels at setup, with an empty input. Never read uninitialized data and never defer the first
  // launch setup to a live grant.
  if (metrics_context != nullptr) {
    if (pusch_e2e_dapp_noise_async(
            static_cast<pusch_e2e_handle_t>(metrics_context), nullptr, 0, static_cast<cudaStream_t>(stream)) !=
        NR_LDPC_SUCCESS) {
      ocudulog::fetch_basic_logger("PHY").warning("PUSCH dApp noise reduction warmup failed");
    }
    static_cast<void>(cudaStreamSynchronize(static_cast<cudaStream_t>(stream)));
  }
  return true;
}

pusch_inline_receiver_result pusch_dapp_inline_receiver::process(const pusch_inline_receiver_buffers&    buffers,
                                                                 const pusch_demodulator::configuration& config,
                                                                 const pusch_inline_receiver_grant&      grant,
                                                                 pusch_inline_receiver_services&         services)
{
  // Overwrite permission is independent of successful output: a partial or uncertain submission can fail AND forbid
  // the conventional recovery.
  pusch_inline_replacement replacement;
  bool                     replaced            = false;
  bool                     post_eq_noise_valid = false;
  bool                     equalized_valid     = false;

  // Per-UE routing: one route per grant, before the mode is chosen.
  dapp->select_route(dapp->resolve_route(config.cell_id, to_underlying(config.rnti)));
  const pusch_resident_dapp_mode mode =
      dapp->mode_with_pilot_admission(grant.common_pilot_csi_requested, grant.common_pilot_csi_admitted);

  if (mode != pusch_resident_dapp_mode::inactive) {
    // A full receiver writes the equalized symbols only for the optional constellation capture.
    pusch_resident_dapp_buffers dapp_buffers = buffers;
    if ((mode == pusch_resident_dapp_mode::receiver) && !grant.capture_requested) {
      dapp_buffers.equalized_cf32 = nullptr;
    }
    auto stream = reinterpret_cast<cudaStream_t>(buffers.execution_stream);

    if (mode == pusch_resident_dapp_mode::channel_estimator) {
      const auto invoked = dapp->invoke_channel_estimator(dapp_buffers, config);
      replacement.invoked(invoked);
      if ((invoked.status == OCUDU_DAPP_OK_V1) && !invoked.invoke_fallback && (config.nof_tx_layers <= 2)) {
        const bool eq_ok =
            launch_pusch_resident_ce_equalizer(static_cast<const uint32_t*>(buffers.grid_cbf16),
                                               static_cast<const float2*>(dapp->channel_estimates_cf32()),
                                               dapp->channel_noise_f32(),
                                               buffers.data_re_indices,
                                               static_cast<float2*>(buffers.equalized_cf32),
                                               static_cast<float*>(buffers.post_eq_noise_f32),
                                               buffers.nof_grid_ports,
                                               config.nof_tx_layers,
                                               buffers.nof_grid_symbols,
                                               buffers.nof_grid_subcarriers,
                                               buffers.nof_data_re,
                                               stream);
        if (eq_ok) {
          // The constellation is available even if the soft demodulation fails later.
          services.capture_equalized_symbols();
        }
        replaced = eq_ok && services.demodulate_equalized();
        // The demapper variance of the first equalization has already been consumed by the soft demodulation on this
        // stream. If the channel estimator supplied a distinct scheduler disturbance, recompute only the post-EQ
        // reporting buffer after the soft demodulation. This keeps MMSE and LLRs calibrated while making the scheduler
        // SINR include the channel estimation error, without a host copy.
        if (replaced) {
          if (const float* scheduler_noise = dapp->channel_scheduler_noise_f32(); scheduler_noise != nullptr) {
            replaced =
                launch_pusch_resident_ce_scheduler_noise(static_cast<const float2*>(dapp->channel_estimates_cf32()),
                                                         scheduler_noise,
                                                         buffers.data_re_indices,
                                                         static_cast<float*>(buffers.post_eq_noise_f32),
                                                         buffers.nof_grid_ports,
                                                         config.nof_tx_layers,
                                                         buffers.nof_grid_symbols,
                                                         buffers.nof_grid_subcarriers,
                                                         buffers.nof_data_re,
                                                         stream);
          }
        }
        post_eq_noise_valid = replaced;
        equalized_valid     = replaced;
      }
    } else if (mode == pusch_resident_dapp_mode::equalizer) {
      const auto invoked = dapp->invoke_equalizer(dapp_buffers, config);
      replacement.invoked(invoked);
      if ((invoked.status == OCUDU_DAPP_OK_V1) && !invoked.invoke_fallback) {
        // The equalization is already enqueued on the stream: the constellation capture overlaps the soft
        // demodulation and the decoding.
        services.capture_equalized_symbols();
        replaced            = services.demodulate_equalized();
        post_eq_noise_valid = replaced;
        equalized_valid     = replaced;
      }
    } else if (mode == pusch_resident_dapp_mode::receiver) {
      const auto invoked = dapp->invoke_receiver(dapp_buffers, config);
      replacement.invoked(invoked);
      if ((invoked.status == OCUDU_DAPP_OK_V1) && !invoked.invoke_fallback) {
        replaced            = services.descramble_llrs();
        post_eq_noise_valid = replaced && dapp->receiver_post_eq_noise_valid();
        equalized_valid     = replaced && dapp->receiver_equalized_symbols_valid();
        if (equalized_valid) {
          // Bounded optional diagnostic tap: stream-ordered, caller-owned symbols, no synchronous telemetry work and no
          // stale baseline constellation.
          services.capture_equalized_symbols();
        }
      }
    }
  }

  if (!replaced) {
    replacement.continuation_failed();
  }
  if (!dapp->on_inline_output_enqueued(buffers.completion_slot, replaced)) {
    replacement.continuation_failed();
    replaced = false;
    // Any accepted constellation must follow the receiver that supplied the final LLRs.
    services.discard_captured_symbols();
  }

  return {.replaced                = replaced,
          .discard                 = replacement.must_discard(),
          .post_eq_noise_valid     = post_eq_noise_valid,
          .equalized_symbols_valid = equalized_valid};
}

bool pusch_dapp_inline_receiver::enqueue_metrics(const float* post_eq_noise,
                                                 const void*  equalized,
                                                 unsigned     nof_values,
                                                 unsigned     modulation_bits,
                                                 void*        stream)
{
  // Same stream as the producer: the completion fence of the grant covers the reduction and its readback. The
  // equalized symbols add the decision-directed EVM, with the QAM convention of the conventional demodulation, in the
  // same pass. No allocation, full tensor copy or synchronization.
  return pusch_e2e_dapp_metrics_async(static_cast<pusch_e2e_handle_t>(metrics_context),
                                      post_eq_noise,
                                      static_cast<const float2*>(equalized),
                                      nof_values,
                                      modulation_bits,
                                      static_cast<cudaStream_t>(stream)) == NR_LDPC_SUCCESS;
}

float pusch_dapp_inline_receiver::get_post_eq_sinr_dB() const
{
  float sinr_dB = NAN;
  if (!post_eq_sinr_db_from_mean_noise(pusch_e2e_dapp_noise_get_mean(static_cast<pusch_e2e_handle_t>(metrics_context)),
                                       sinr_dB)) {
    return NAN;
  }
  return sinr_dB;
}
