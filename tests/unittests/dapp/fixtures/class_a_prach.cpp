// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixture_common.h"
#include "ocudu/dapp/use_cases/v1/prach_detector.h"
#include <cmath>
#include <complex>
#include <limits>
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

/// Zero-lag correlation of the first port and symbol with each preamble's root: enough to see the host deliver the
/// tensors it promises.
ocudu_dapp_status_v1
invoke(void* context, const ocudu_dapp_prach_detector_input_v1* input, ocudu_dapp_prach_detector_output_v1* output)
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
    ++output->detections.allocation_id;
    return OCUDU_DAPP_OK_V1;
  }
  const auto& prach = *static_cast<const ocudu_dapp_prach_detector_metadata_v1*>(input->prach.metadata.data);
  const auto* rx    = reinterpret_cast<const std::complex<float>*>(input->rx_symbols.native_handle);
  const auto* roots = reinterpret_cast<const std::complex<float>*>(input->root_sequences.native_handle);
  auto*       rows  = reinterpret_cast<float*>(output->detections.native_handle);
  for (uint32_t row = 0; row != prach.nof_preamble_indices; ++row) {
    const uint32_t      root = (prach.start_preamble_index + row) / prach.nof_shifts_per_root;
    std::complex<float> sum;
    for (uint32_t k = 0; k != prach.sequence_length; ++k) {
      sum += rx[k] * std::conj(roots[static_cast<size_t>(root) * prach.sequence_length + k]);
    }
    const float metric = std::abs(sum) / static_cast<float>(prach.sequence_length);
    float*      fields = rows + static_cast<size_t>(row) * OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1;
    for (uint32_t field = 0; field != OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1; ++field) {
      fields[field] = 0.0F;
    }
    fields[OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1]       = metric >= 1.0F ? 1.0F : 0.0F;
    fields[OCUDU_DAPP_PRACH_DETECTION_TIME_ADVANCE_S_V1] = 0.0F;
    fields[OCUDU_DAPP_PRACH_DETECTION_METRIC_V1]         = metric;
    fields[OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1]       = std::numeric_limits<float>::quiet_NaN();
    fields[OCUDU_DAPP_PRACH_DETECTION_SNR_DB_V1]         = std::numeric_limits<float>::quiet_NaN();
  }
  return OCUDU_DAPP_OK_V1;
}

const ocudu_dapp_worker_api_v1               worker_api = {sizeof(ocudu_dapp_worker_api_v1),
                                                           OCUDU_DAPP_ABI_MAJOR_V1,
                                                           OCUDU_DAPP_ABI_MINOR_V1,
                                                           create_worker,
                                                           destroy_worker,
                                                           {}};
const ocudu_dapp_prach_detector_interface_v1 detector   = {worker_api, invoke, {}};
/// Two rx ports, formats 0 and B4, unrestricted sets only.
const ocudu_dapp_prach_profile_v1        profile   = {sizeof(ocudu_dapp_prach_profile_v1),
                                                      OCUDU_DAPP_ABI_MAJOR_V1,
                                                      OCUDU_DAPP_ABI_MINOR_V1,
                                                      OCUDU_DAPP_PRACH_PROFILE_V1,
                                                      2,
                                                      (1U << OCUDU_DAPP_PRACH_FORMAT_0_V1) |
                                                          (1U << OCUDU_DAPP_PRACH_FORMAT_B4_V1),
                                                      1U << OCUDU_DAPP_PRACH_UNRESTRICTED_V1,
                                                      0,
                                                      0,
                                                      {}};
const ocudu_dapp_interface_descriptor_v1 interface = {sizeof(ocudu_dapp_interface_descriptor_v1),
                                                      OCUDU_DAPP_ABI_MAJOR_V1,
                                                      OCUDU_DAPP_ABI_MINOR_V1,
                                                      OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1,
                                                      1,
                                                      0,
                                                      OCUDU_DAPP_CLASS_A_INLINE_V1,
                                                      1U << (OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1 - 1),
                                                      OCUDU_DAPP_THREADING_PER_WORKER_V1,
                                                      0,
                                                      &detector,
                                                      0,
                                                      &profile,
                                                      {}};

} // namespace

extern "C" OCUDU_DAPP_EXPORT_V1 ocudu_dapp_status_v1 ocudu_dapp_query_v1(const ocudu_dapp_host_info_v1*,
                                                                         ocudu_dapp_module_v1* module)
{
  populate_valid_module(module);
  module->global_name    = "org.ocudu.test.class-a-prach";
  module->nof_interfaces = 1;
  module->interfaces     = &interface;
  return OCUDU_DAPP_OK_V1;
}
