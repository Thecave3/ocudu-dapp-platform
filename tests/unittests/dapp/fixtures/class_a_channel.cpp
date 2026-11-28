// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixture_common.h"
#include "ocudu/dapp/use_cases/v1/channel_emulator.h"
#include <cstring>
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

/// Halves every element in place (a 6 dB flat channel on the bfloat16 words) and copies it to the mirror: enough to
/// see the host deliver the strided grid it promises.
ocudu_dapp_status_v1
invoke(void* context, const ocudu_dapp_channel_emulator_input_v1* input, ocudu_dapp_channel_emulator_output_v1* output)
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
    ++output->mirror.allocation_id;
    return OCUDU_DAPP_OK_V1;
  }
  const auto& grid = input->grid;
  auto*       base = reinterpret_cast<char*>(grid.native_handle + grid.byte_offset);
  auto*       copy = output->mirror.struct_size != 0
                         ? reinterpret_cast<char*>(output->mirror.native_handle + output->mirror.byte_offset)
                         : nullptr;
  for (uint64_t port = 0; port != grid.dimensions[0]; ++port) {
    for (uint64_t symbol = 0; symbol != grid.dimensions[1]; ++symbol) {
      for (uint64_t k = 0; k != grid.dimensions[2]; ++k) {
        uint32_t word = 0;
        char* element = base + port * grid.byte_strides[0] + symbol * grid.byte_strides[1] + k * grid.byte_strides[2];
        std::memcpy(&word, element, sizeof(word));
        // Halving a bfloat16 lowers its exponent by one (non-zero normal values).
        const auto halve = [](uint32_t half) { return (half & 0x7f80U) != 0 ? half - 0x0080U : half; };
        word             = halve(word & 0xffffU) | (halve(word >> 16U) << 16U);
        std::memcpy(element, &word, sizeof(word));
        if (copy != nullptr) {
          std::memcpy(copy + port * output->mirror.byte_strides[0] + symbol * output->mirror.byte_strides[1] +
                          k * output->mirror.byte_strides[2],
                      &word,
                      sizeof(word));
        }
      }
    }
  }
  return OCUDU_DAPP_OK_V1;
}

const ocudu_dapp_worker_api_v1                 worker_api = {sizeof(ocudu_dapp_worker_api_v1),
                                                             OCUDU_DAPP_ABI_MAJOR_V1,
                                                             OCUDU_DAPP_ABI_MINOR_V1,
                                                             create_worker,
                                                             destroy_worker,
                                                             {}};
const ocudu_dapp_channel_emulator_interface_v1 emulator   = {worker_api, invoke, {}};
/// Two ports, 624 subcarriers, uplink and downlink only.
const ocudu_dapp_channel_emulator_profile_v1 profile   = {sizeof(ocudu_dapp_channel_emulator_profile_v1),
                                                          OCUDU_DAPP_ABI_MAJOR_V1,
                                                          OCUDU_DAPP_ABI_MINOR_V1,
                                                          OCUDU_DAPP_CHANNEL_EMULATOR_PROFILE_V1,
                                                          2,
                                                          624,
                                                          (1U << OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1) |
                                                              (1U << OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1),
                                                          0,
                                                          0,
                                                          {}};
const ocudu_dapp_interface_descriptor_v1     interface = {sizeof(ocudu_dapp_interface_descriptor_v1),
                                                          OCUDU_DAPP_ABI_MAJOR_V1,
                                                          OCUDU_DAPP_ABI_MINOR_V1,
                                                          OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1,
                                                          1,
                                                          0,
                                                          OCUDU_DAPP_CLASS_A_INLINE_V1,
                                                          1U << (OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1 - 1),
                                                          OCUDU_DAPP_THREADING_PER_WORKER_V1,
                                                          0,
                                                          &emulator,
                                                          0,
                                                          &profile,
                                                          {}};

} // namespace

extern "C" OCUDU_DAPP_EXPORT_V1 ocudu_dapp_status_v1 ocudu_dapp_query_v1(const ocudu_dapp_host_info_v1*,
                                                                         ocudu_dapp_module_v1* module)
{
  populate_valid_module(module);
  module->global_name    = "org.ocudu.test.class-a-channel";
  module->nof_interfaces = 1;
  module->interfaces     = &interface;
  return OCUDU_DAPP_OK_V1;
}
