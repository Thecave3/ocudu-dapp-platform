// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixture_common.h"
#include "ocudu/dapp/use_cases/v1/pucch_detector.h"
#include <cmath>
#include <complex>
#include <limits>
#include <new>

namespace {

constexpr uint32_t nof_fields = OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1;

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

/// \brief Answers with enough of a detector to see the host deliver the tensors it promises.
///
/// Formats 0 and 1: the metric of each entry is the magnitude of the correlation of port 0 with the reference at the
/// entry's initial cyclic shift, per resource element. Formats 2, 3 and 4: the soft bits are the real parts of the
/// port 0 samples, in order.
ocudu_dapp_status_v1
invoke(void* context, const ocudu_dapp_pucch_detector_input_v1* input, ocudu_dapp_pucch_detector_output_v1* output)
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
    ++output->decisions.allocation_id;
    return OCUDU_DAPP_OK_V1;
  }
  const auto&    pucch       = *static_cast<const ocudu_dapp_pucch_detector_metadata_v1*>(input->pucch.metadata.data);
  const auto*    rx          = reinterpret_cast<const std::complex<float>*>(input->rx_symbols.native_handle);
  const auto*    reference   = reinterpret_cast<const std::complex<float>*>(input->reference.native_handle);
  auto*          rows        = reinterpret_cast<float*>(output->decisions.native_handle);
  const uint32_t subcarriers = pucch.nof_prb * OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1;
  const uint32_t nof_res     = subcarriers * pucch.nof_symbols;
  const bool  sequence = pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_1_V1;
  const float not_provided = std::numeric_limits<float>::quiet_NaN();
  const uint32_t nof_rows  = sequence ? pucch.nof_entries : 1U;
  for (uint32_t row = 0; row != nof_rows; ++row) {
    float* fields = rows + static_cast<size_t>(row) * nof_fields;
    for (uint32_t field = 0; field != nof_fields; ++field) {
      fields[field] = field >= OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1 ? not_provided : 0.0F;
    }
    if (!sequence) {
      continue;
    }
    const float         shift = 2.0F * static_cast<float>(M_PI) * pucch.entries[row].initial_cyclic_shift / 12.0F;
    std::complex<float> sum;
    for (uint32_t index = 0; index != nof_res; ++index) {
      const uint32_t k = index % subcarriers;
      sum += rx[index] * std::conj(reference[index] * std::polar(1.0F, shift * static_cast<float>(k)));
    }
    const float metric                              = std::abs(sum) / static_cast<float>(nof_res);
    fields[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1]   = metric >= 1.0F ? 1.0F : 0.0F;
    fields[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]     = metric;
    fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1] = 1.0F;
  }
  if (control.invalid_data_output.load(std::memory_order_relaxed)) {
    rows[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1] = not_provided;
  }
  if (!sequence) {
    auto* soft_bits = reinterpret_cast<float*>(output->soft_bits.native_handle);
    for (uint32_t bit = 0; bit != pucch.nof_codeword_bits; ++bit) {
      soft_bits[bit] = rx[bit % nof_res].real();
    }
    if (control.invalid_data_output.load(std::memory_order_relaxed)) {
      soft_bits[0] = not_provided;
    }
  }
  return OCUDU_DAPP_OK_V1;
}

const ocudu_dapp_worker_api_v1               worker_api = {sizeof(ocudu_dapp_worker_api_v1),
                                                           OCUDU_DAPP_ABI_MAJOR_V1,
                                                           OCUDU_DAPP_ABI_MINOR_V1,
                                                           create_worker,
                                                           destroy_worker,
                                                           {}};
const ocudu_dapp_pucch_detector_interface_v1 detector   = {worker_api, invoke, {}};
/// Two rx ports, formats 1 and 2, up to four PRBs.
const ocudu_dapp_pucch_profile_v1        profile   = {sizeof(ocudu_dapp_pucch_profile_v1),
                                                      OCUDU_DAPP_ABI_MAJOR_V1,
                                                      OCUDU_DAPP_ABI_MINOR_V1,
                                                      OCUDU_DAPP_PUCCH_PROFILE_V1,
                                                      2,
                                                      (1U << OCUDU_DAPP_PUCCH_FORMAT_1_V1) |
                                                          (1U << OCUDU_DAPP_PUCCH_FORMAT_2_V1),
                                                      4,
                                                      0,
                                                      0,
                                                      {}};
const ocudu_dapp_interface_descriptor_v1 interface = {sizeof(ocudu_dapp_interface_descriptor_v1),
                                                      OCUDU_DAPP_ABI_MAJOR_V1,
                                                      OCUDU_DAPP_ABI_MINOR_V1,
                                                      OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1,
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
  module->global_name    = "org.ocudu.test.class-a-pucch";
  module->nof_interfaces = 1;
  module->interfaces     = &interface;
  return OCUDU_DAPP_OK_V1;
}
