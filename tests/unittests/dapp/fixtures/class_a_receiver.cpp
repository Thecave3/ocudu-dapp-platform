// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixture_common.h"
#include "ocudu/dapp/use_cases/v1/equalizer.h"
#include "ocudu/dapp/use_cases/v1/receiver_completion.h"
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>

// Class-A equalizer and receiver. The receiver is accelerator resident; it offers the receiver completion service
// when the host offers it. OCUDU_DAPP_TEST_RECEIVER_COMPLETION selects how the completion query answers: "reject"
// refuses the host, "throw" throws, "malformed" returns an incomplete table; any other value answers normally.

namespace {

struct worker_context {
  fixture_control* control;
  uint32_t         worker_id;
  uint64_t         next_receipt;
};

ocudu_dapp_status_v1 create_worker(void* instance, uint32_t worker_id, void** output)
{
  if (instance == nullptr || output == nullptr) {
    return OCUDU_DAPP_INVALID_INPUT_V1;
  }
  auto* control = static_cast<fixture_control*>(instance);
  auto* worker  = new (std::nothrow) worker_context{control, worker_id, 1};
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

/// Applies the data-path controls shared by both interfaces; returns the status that the invocation reports.
ocudu_dapp_status_v1 enter(worker_context* worker, uint32_t worker_id)
{
  if (worker == nullptr || worker_id != worker->worker_id) {
    return OCUDU_DAPP_INVALID_INPUT_V1;
  }
  auto& control = *worker->control;
  control.data_invocations.fetch_add(1, std::memory_order_relaxed);
  if (control.throw_data_invocation.load(std::memory_order_relaxed)) {
    throw std::runtime_error("fixture receiver invocation exception");
  }
  return control.data_status.load(std::memory_order_relaxed);
}

ocudu_dapp_status_v1
invoke_equalizer(void* context, const ocudu_dapp_equalizer_input_v1* input, ocudu_dapp_equalizer_output_v1* output)
{
  auto*      worker = static_cast<worker_context*>(context);
  const auto status = enter(worker, input->invocation.worker_id);
  if (status != OCUDU_DAPP_OK_V1) {
    return status;
  }
  if (worker->control->replace_data_output.load(std::memory_order_relaxed)) {
    ++output->equalized_symbols.allocation_id;
  }
  return OCUDU_DAPP_OK_V1;
}

void fill_receiver_output(const fixture_control& control, ocudu_dapp_receiver_output_v1& output)
{
  if (output.metrics.metadata.data != nullptr) {
    output.reserved0 |= OCUDU_DAPP_RECEIVER_METRICS_VALID_V1;
    const auto* metrics = static_cast<const ocudu_dapp_receiver_metrics_v1*>(output.metrics.metadata.data);
    if (metrics->struct_size >= OCUDU_DAPP_RECEIVER_EQUALIZED_SYMBOLS_MIN_SIZE_V1 &&
        metrics->equalized_symbols.struct_size != 0) {
      output.reserved0 |= OCUDU_DAPP_RECEIVER_EQUALIZED_SYMBOLS_VALID_V1;
    }
  }
  output.confidence_q16 = 1U << 15U;
  if (control.invalid_data_output.load(std::memory_order_relaxed)) {
    output.confidence_q16 = 2U << 16U;
  }
  if (control.replace_data_output.load(std::memory_order_relaxed)) {
    ++output.llrs.allocation_id;
  }
}

ocudu_dapp_status_v1
invoke_receiver(void* context, const ocudu_dapp_receiver_input_v1* input, ocudu_dapp_receiver_output_v1* output)
{
  auto*      worker = static_cast<worker_context*>(context);
  const auto status = enter(worker, input->invocation.worker_id);
  if (status != OCUDU_DAPP_OK_V1) {
    return status;
  }
  fill_receiver_output(*worker->control, *output);
  return OCUDU_DAPP_OK_V1;
}

ocudu_dapp_status_v1 invoke_deferred(void*                               context,
                                     const ocudu_dapp_receiver_input_v1* input,
                                     ocudu_dapp_receiver_output_v1*      output,
                                     ocudu_dapp_receiver_receipt_v1*     receipt)
{
  auto*      worker = static_cast<worker_context*>(context);
  const auto status = enter(worker, input->invocation.worker_id);
  if (status != OCUDU_DAPP_OK_V1) {
    return status;
  }
  fill_receiver_output(*worker->control, *output);
  if (!worker->control->receiver_skip_receipt.load(std::memory_order_relaxed)) {
    receipt->opaque[0] = worker->next_receipt++;
    receipt->opaque[1] = input->invocation.invocation_id;
  }
  return OCUDU_DAPP_OK_V1;
}

void tamper(const fixture_control& control, const ocudu_dapp_receiver_receipt_v1* receipt)
{
  if (control.receiver_tamper_receipt.load(std::memory_order_relaxed)) {
    // The host hands the module a copy of the receipt; a module that alters it is caught by the host.
    const_cast<ocudu_dapp_receiver_receipt_v1*>(receipt)->opaque[7] ^= 1U;
  }
}

ocudu_dapp_status_v1 inspect(void* context,
                             const ocudu_dapp_invocation_v1*,
                             const ocudu_dapp_receiver_receipt_v1*     receipt,
                             ocudu_dapp_receiver_completion_result_v1* result)
{
  auto& control = *static_cast<worker_context*>(context)->control;
  control.receiver_inspects.fetch_add(1, std::memory_order_relaxed);
  tamper(control, receipt);
  result->ready = control.receiver_ready.load(std::memory_order_relaxed);
  result->valid = control.receiver_valid.load(std::memory_order_relaxed);
  return control.receiver_inspect_status.load(std::memory_order_relaxed);
}

ocudu_dapp_status_v1
release(void* context, const ocudu_dapp_invocation_v1*, const ocudu_dapp_receiver_receipt_v1* receipt)
{
  auto& control = *static_cast<worker_context*>(context)->control;
  control.receiver_releases.fetch_add(1, std::memory_order_relaxed);
  tamper(control, receipt);
  return control.receiver_release_status.load(std::memory_order_relaxed);
}

ocudu_dapp_status_v1 retire(void* context)
{
  auto& control = *static_cast<worker_context*>(context)->control;
  control.receiver_retires.fetch_add(1, std::memory_order_relaxed);
  return control.receiver_retire_status.load(std::memory_order_relaxed);
}

const ocudu_dapp_worker_api_v1          worker_api = {sizeof(ocudu_dapp_worker_api_v1),
                                                      OCUDU_DAPP_ABI_MAJOR_V1,
                                                      OCUDU_DAPP_ABI_MINOR_V1,
                                                      create_worker,
                                                      destroy_worker,
                                                      {}};
const ocudu_dapp_equalizer_interface_v1 equalizer  = {worker_api, invoke_equalizer, {}};
const ocudu_dapp_receiver_interface_v1  receiver   = {worker_api, invoke_receiver, {}};
const ocudu_dapp_pusch_profile_v1       profile    = {sizeof(ocudu_dapp_pusch_profile_v1),
                                                      OCUDU_DAPP_ABI_MAJOR_V1,
                                                      OCUDU_DAPP_ABI_MINOR_V1,
                                                      OCUDU_DAPP_PUSCH_PROFILE_V1,
                                                      52,
                                                      4,
                                                      1,
                                                      OCUDU_DAPP_PUSCH_MODULATION_QPSK_V1,
                                                      OCUDU_DAPP_PUSCH_DMRS_TYPE1_V1,
                                                      0,
                                                      0,
                                                      {}};

constexpr ocudu_dapp_interface_descriptor_v1
descriptor(uint32_t interface_id, const void* vtable, uint64_t capabilities)
{
  return {sizeof(ocudu_dapp_interface_descriptor_v1),
          OCUDU_DAPP_ABI_MAJOR_V1,
          OCUDU_DAPP_ABI_MINOR_V1,
          interface_id,
          1,
          0,
          OCUDU_DAPP_CLASS_A_INLINE_V1,
          1U << (OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1 - 1),
          OCUDU_DAPP_THREADING_PER_WORKER_V1,
          0,
          vtable,
          capabilities,
          &profile,
          {}};
}

// One table per host kind: a later query must not change the descriptor of a module already loaded.
const ocudu_dapp_interface_descriptor_v1 synchronous_interfaces[] = {
    descriptor(OCUDU_DAPP_INTERFACE_EQUALIZER_V1, &equalizer, 0),
    descriptor(OCUDU_DAPP_INTERFACE_RECEIVER_V1, &receiver, OCUDU_DAPP_PUSCH_CAP_RESIDENT_ACCELERATOR_V1)};
const ocudu_dapp_interface_descriptor_v1 completion_interfaces[] = {
    descriptor(OCUDU_DAPP_INTERFACE_EQUALIZER_V1, &equalizer, 0),
    descriptor(OCUDU_DAPP_INTERFACE_RECEIVER_V1,
               &receiver,
               OCUDU_DAPP_PUSCH_CAP_RESIDENT_ACCELERATOR_V1 | OCUDU_DAPP_RECEIVER_CAP_COMPLETION_V1)};

} // namespace

extern "C" OCUDU_DAPP_EXPORT_V1 ocudu_dapp_status_v1 ocudu_dapp_query_v1(const ocudu_dapp_host_info_v1* host,
                                                                         ocudu_dapp_module_v1*          module)
{
  populate_valid_module(module);
  module->global_name    = "org.ocudu.test.class-a-receiver";
  module->nof_interfaces = 2;
  module->interfaces     = (host->host_capabilities & OCUDU_DAPP_HOST_CAP_RECEIVER_COMPLETION_V1) != 0
                               ? completion_interfaces
                               : synchronous_interfaces;
  return OCUDU_DAPP_OK_V1;
}

extern "C" OCUDU_DAPP_EXPORT_V1 ocudu_dapp_status_v1
ocudu_dapp_query_receiver_completion_v1(const ocudu_dapp_host_info_v1*, ocudu_dapp_receiver_completion_api_v1* api)
{
  const char* mode = std::getenv("OCUDU_DAPP_TEST_RECEIVER_COMPLETION");
  if (mode != nullptr && std::strcmp(mode, "reject") == 0) {
    return OCUDU_DAPP_UNSUPPORTED_V1;
  }
  if (mode != nullptr && std::strcmp(mode, "throw") == 0) {
    throw std::runtime_error("fixture receiver completion query exception");
  }
  api->invoke  = invoke_deferred;
  api->inspect = inspect;
  api->release = release;
  api->retire  = mode != nullptr && std::strcmp(mode, "malformed") == 0 ? nullptr : retire;
  return OCUDU_DAPP_OK_V1;
}
