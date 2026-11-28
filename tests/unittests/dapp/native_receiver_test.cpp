// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/fixture_common.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/dapp/use_cases/v1/equalizer.h"
#include "ocudu/dapp/use_cases/v1/receiver_completion.h"
#include <array>
#include <cstdlib>
#include <gtest/gtest.h>
#include <memory>
#include <vector>

using namespace ocudu::dapp;
using namespace std::chrono_literals;

namespace {

constexpr const char* completion_mode_variable = "OCUDU_DAPP_TEST_RECEIVER_COMPLETION";

ocudu_dapp_host_info_v1 host_info(bool receiver_completion)
{
  ocudu_dapp_host_info_v1 host{};
  host.struct_size       = sizeof(host);
  host.abi_major         = OCUDU_DAPP_ABI_MAJOR_V1;
  host.abi_minor         = OCUDU_DAPP_ABI_MINOR_V1;
  host.host_capabilities = receiver_completion ? OCUDU_DAPP_HOST_CAP_RECEIVER_COMPLETION_V1 : 0;
  return host;
}

/// CUDA control context of the host, which runs its cold callbacks on the calling thread.
class inline_control_context final : public native_control_context
{
public:
  uint32_t             backend_id() const noexcept override { return OCUDU_DAPP_BACKEND_CUDA_V1; }
  uint64_t             identity() const noexcept override { return 1; }
  ocudu_dapp_status_v1 run(ocudu_dapp_status_v1 (*callback)(void*) noexcept, void* argument) noexcept override
  {
    return callback(argument);
  }
};

/// Returns the control context that a CUDA receiver with the completion service needs.
std::shared_ptr<native_control_context> cuda_context()
{
  return std::make_shared<inline_control_context>();
}

module_load_result load_receiver_module(bool receiver_completion)
{
  artifact_verifier verifier(DAPP_TEST_CATALOG);
  auto              inspected = verifier.inspect(DAPP_CLASS_A_RECEIVER_FIXTURE);
  EXPECT_TRUE(inspected) << inspected.detail;
  auto approved = verifier.verify(DAPP_CLASS_A_RECEIVER_FIXTURE, inspected.digest);
  EXPECT_TRUE(approved) << approved.detail;
  return load_native_module(std::move(*approved.artifact), host_info(receiver_completion));
}

/// Loads the receiver fixture with the completion query answering in the given mode.
module_load_result load_receiver_module_in_mode(const char* mode)
{
  ::setenv(completion_mode_variable, mode, 1);
  auto loaded = load_receiver_module(true);
  ::unsetenv(completion_mode_variable);
  return loaded;
}

ocudu_dapp_host_api_v1 host_api()
{
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  return api;
}

std::unique_ptr<native_instance>
create_active_instance(fixture_control& control, bool receiver_completion, uint32_t backend)
{
  auto loaded = load_receiver_module(receiver_completion);
  EXPECT_TRUE(loaded) << loaded.detail;
  auto created = native_instance::create(loaded.library, host_api(), &control, backend);
  EXPECT_TRUE(created) << created.operation.detail;
  if (!created) {
    return nullptr;
  }
  EXPECT_TRUE(created.instance->prepare(nullptr, nullptr));
  EXPECT_TRUE(created.instance->arm(nullptr));
  EXPECT_TRUE(created.instance->enter_shadow());
  EXPECT_TRUE(created.instance->activate());
  return std::move(created.instance);
}

void close_instance(native_instance& instance)
{
  EXPECT_TRUE(instance.drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(instance.unload());
}

struct complex32 {
  float real;
  float imag;
};

ocudu_dapp_tensor_view_v1 tensor(const void* data, uint32_t element_type, uint32_t access)
{
  const uint32_t            element = element_type == OCUDU_DAPP_ELEMENT_CF32_V1 ? 8 : 4;
  ocudu_dapp_tensor_view_v1 result{};
  result.struct_size           = sizeof(result);
  result.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  result.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
  result.domain                = OCUDU_DAPP_MEM_HOST_V1;
  result.element_type          = element_type;
  result.rank                  = 2;
  result.access                = access | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
  result.allocation_id         = 1;
  result.allocation_generation = 1;
  result.native_handle         = reinterpret_cast<uintptr_t>(data);
  result.byte_length           = 4 * element;
  result.dimensions[0]         = 2;
  result.dimensions[1]         = 2;
  result.byte_strides[0]       = 2 * element;
  result.byte_strides[1]       = element;
  result.lease_token           = 1;
  return result;
}

ocudu_dapp_tensor_view_v1 input_tensor(const complex32* data)
{
  return tensor(data, OCUDU_DAPP_ELEMENT_CF32_V1, OCUDU_DAPP_ACCESS_READ_V1);
}

ocudu_dapp_tensor_view_v1 output_tensor(const void* data, uint32_t element_type = OCUDU_DAPP_ELEMENT_CF32_V1)
{
  return tensor(data, element_type, OCUDU_DAPP_ACCESS_WRITE_V1);
}

/// PUSCH and DM-RS metadata of one invocation, inside the profile of the fixture unless a test alters it.
struct pusch_description {
  ocudu_dapp_pusch_metadata_v1 pusch{};
  ocudu_dapp_dmrs_metadata_v1  dmrs{};

  pusch_description()
  {
    pusch.struct_size     = sizeof(pusch);
    pusch.abi_major       = OCUDU_DAPP_ABI_MAJOR_V1;
    pusch.nof_rx_ports    = 1;
    pusch.nof_layers      = 1;
    pusch.modulation      = OCUDU_DAPP_MODULATION_QPSK_V1;
    pusch.nof_symbols     = 1;
    pusch.nof_subcarriers = 4;
    pusch.nof_data_re     = 4;
    pusch.flags           = OCUDU_DAPP_PUSCH_DATA_RE_SELECTION_COMPLETE_V1;
    dmrs.struct_size      = sizeof(dmrs);
    dmrs.abi_major        = OCUDU_DAPP_ABI_MAJOR_V1;
    dmrs.nof_pilots       = 1;
    dmrs.flags =
        OCUDU_DAPP_DMRS_REFERENCE_SYMBOLS_LAYER_COMPLETE_V1 | OCUDU_DAPP_DMRS_COORDINATES_SHARED_ACROSS_LAYERS_V1;
    dmrs.dmrs_type = 1;
  }

  ocudu_dapp_typed_metadata_v1 pusch_wrapper() const
  {
    ocudu_dapp_typed_metadata_v1 wrapper{};
    wrapper.struct_size             = sizeof(wrapper);
    wrapper.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    wrapper.metadata_schema_id      = OCUDU_DAPP_METADATA_PUSCH_V1;
    wrapper.metadata_schema_version = 1;
    wrapper.metadata                = {&pusch, sizeof(pusch)};
    return wrapper;
  }

  ocudu_dapp_typed_metadata_v1 dmrs_wrapper() const
  {
    ocudu_dapp_typed_metadata_v1 wrapper{};
    wrapper.struct_size             = sizeof(wrapper);
    wrapper.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    wrapper.metadata_schema_id      = OCUDU_DAPP_METADATA_DMRS_V1;
    wrapper.metadata_schema_version = 1;
    wrapper.metadata                = {&dmrs, sizeof(dmrs)};
    return wrapper;
  }
};

ocudu_dapp_invocation_v1 invocation(uint32_t worker_id, uint64_t invocation_id)
{
  ocudu_dapp_invocation_v1 result{};
  result.struct_size       = sizeof(result);
  result.abi_major         = OCUDU_DAPP_ABI_MAJOR_V1;
  result.abi_minor         = OCUDU_DAPP_ABI_MINOR_V1;
  result.invocation_id     = invocation_id;
  result.worker_id         = worker_id;
  result.input_generation  = 1;
  result.output_generation = 1;
  result.execution_stream  = 1;
  return result;
}

/// Caller-owned storage of one receiver invocation; the views point into this object, which does not move.
struct receiver_call {
  std::array<complex32, 4>       grid{};
  std::array<complex32, 4>       llrs{};
  std::array<complex32, 4>       symbols{};
  std::array<float, 4>           noise{};
  ocudu_dapp_receiver_metrics_v1 metrics{};
  pusch_description              description;
  ocudu_dapp_receiver_input_v1   input{};
  ocudu_dapp_receiver_output_v1  output{};

  receiver_call(uint32_t worker_id, uint64_t invocation_id)
  {
    input.invocation = invocation(worker_id, invocation_id);
    input.rx_grid    = input_tensor(grid.data());
    input.pusch      = description.pusch_wrapper();
    input.dmrs       = description.dmrs_wrapper();
    output.llrs      = output_tensor(llrs.data());
  }
  receiver_call(const receiver_call&)            = delete;
  receiver_call& operator=(const receiver_call&) = delete;

  /// Asks for the receiver metrics, with the equalized symbols when requested.
  void request_metrics(bool with_symbols)
  {
    metrics.struct_size             = sizeof(metrics);
    metrics.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    metrics.post_equalization_noise = output_tensor(noise.data(), OCUDU_DAPP_ELEMENT_F32_V1);
    if (with_symbols) {
      metrics.equalized_symbols                = output_tensor(symbols.data());
      metrics.equalized_symbols.layout_id      = OCUDU_DAPP_LAYOUT_PUSCH_EQUALIZED_DATA_RE_LAYER_V1;
      metrics.equalized_symbols.layout_version = 1;
    }
    output.metrics.struct_size             = sizeof(output.metrics);
    output.metrics.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    output.metrics.metadata_schema_id      = OCUDU_DAPP_METADATA_RECEIVER_METRICS_V1;
    output.metrics.metadata_schema_version = 1;
    output.metrics.metadata                = {&metrics, sizeof(metrics)};
  }

  /// Clears what a previous invocation wrote into the output.
  void reset_output()
  {
    output.reserved0      = 0;
    output.confidence_q16 = 0;
    output.llrs           = output_tensor(llrs.data());
  }
};

/// Caller-owned storage of one equalizer invocation.
struct equalizer_call {
  std::array<complex32, 4>       grid{};
  std::array<complex32, 4>       channel{};
  std::array<complex32, 4>       symbols{};
  std::array<float, 4>           noise{};
  pusch_description              description;
  ocudu_dapp_equalizer_input_v1  input{};
  ocudu_dapp_equalizer_output_v1 output{};

  equalizer_call(uint32_t worker_id, uint64_t invocation_id)
  {
    input.invocation               = invocation(worker_id, invocation_id);
    input.rx_grid                  = input_tensor(grid.data());
    input.pusch                    = description.pusch_wrapper();
    input.dmrs                     = description.dmrs_wrapper();
    output.channel_estimates       = output_tensor(channel.data());
    output.equalized_symbols       = output_tensor(symbols.data());
    output.post_equalization_noise = output_tensor(noise.data(), OCUDU_DAPP_ELEMENT_F32_V1);
  }
  equalizer_call(const equalizer_call&)            = delete;
  equalizer_call& operator=(const equalizer_call&) = delete;
};

uint64_t fallbacks(const native_instance& instance, class_a_fallback_reason reason)
{
  return instance.health().class_a_fallbacks.reasons[static_cast<std::size_t>(reason)];
}

} // namespace

TEST(dapp_native_receiver, loader_refuses_a_receiver_completion_service_that_does_not_answer_the_host)
{
  auto rejected = load_receiver_module_in_mode("reject");
  EXPECT_EQ(rejected.error, module_load_error::query_rejected);
  EXPECT_EQ(rejected.detail, "receiver completion query rejected host");

  auto thrown = load_receiver_module_in_mode("throw");
  EXPECT_EQ(thrown.error, module_load_error::query_exception);

  auto malformed = load_receiver_module_in_mode("malformed");
  EXPECT_EQ(malformed.error, module_load_error::invalid_descriptor);
  EXPECT_EQ(malformed.detail, "invalid receiver completion table");

  auto completion = load_receiver_module(true);
  ASSERT_TRUE(completion) << completion.detail;
  EXPECT_NE(completion.library->receiver_completion(), nullptr);
  auto synchronous = load_receiver_module(false);
  ASSERT_TRUE(synchronous) << synchronous.detail;
  EXPECT_EQ(synchronous.library->receiver_completion(), nullptr);
}

TEST(dapp_native_receiver, workers_bind_only_on_the_backend_of_their_residency)
{
  fixture_control host_control;
  auto            host = create_active_instance(host_control, false, OCUDU_DAPP_BACKEND_HOST_V1);
  ASSERT_NE(host, nullptr);
  // The receiver is accelerator resident: a host instance cannot bind it, but binds the host equalizer.
  EXPECT_EQ(host->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 1).status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_TRUE(host->create_worker(OCUDU_DAPP_INTERFACE_EQUALIZER_V1, 1));
  close_instance(*host);

  fixture_control cuda_control;
  auto            cuda = create_active_instance(cuda_control, false, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_NE(cuda, nullptr);
  EXPECT_EQ(cuda->create_worker(OCUDU_DAPP_INTERFACE_EQUALIZER_V1, 1).status, OCUDU_DAPP_UNSUPPORTED_V1);
  auto receiver = cuda->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 1);
  ASSERT_TRUE(receiver);
  EXPECT_EQ(receiver.worker->interface_id(), OCUDU_DAPP_INTERFACE_RECEIVER_V1);
  EXPECT_EQ(receiver.worker->backend_id(), static_cast<uint32_t>(OCUDU_DAPP_BACKEND_CUDA_V1));
  EXPECT_FALSE(receiver.worker->receiver_completion_required());
  receiver.worker.reset();
  close_instance(*cuda);
}

TEST(dapp_native_receiver, equalizer_classifies_the_pusch_and_checks_its_output_storage)
{
  fixture_control control;
  auto            instance = create_active_instance(control, false, OCUDU_DAPP_BACKEND_HOST_V1);
  ASSERT_NE(instance, nullptr);
  auto worker = instance->create_worker(OCUDU_DAPP_INTERFACE_EQUALIZER_V1, 3);
  ASSERT_TRUE(worker);

  equalizer_call call(3, 10);
  EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
  EXPECT_EQ(control.data_invocations.load(), 1U);

  // An invocation of another worker is invalid input.
  call.input.invocation.worker_id = 4;
  EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::invalid_input), 1U);
  call.input.invocation.worker_id = 3;

  // Each PUSCH outside the profile falls back with its reason, before the module is called.
  call.description.pusch.flags = 0;
  EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::unsupported_metadata), 1U);
  call.description.pusch.flags = OCUDU_DAPP_PUSCH_DATA_RE_SELECTION_COMPLETE_V1;
  for (auto modulation : {OCUDU_DAPP_MODULATION_QAM16_V1,
                          OCUDU_DAPP_MODULATION_QAM64_V1,
                          OCUDU_DAPP_MODULATION_QAM256_V1,
                          OCUDU_DAPP_MODULATION_UNSPECIFIED_V1}) {
    call.description.pusch.modulation = modulation;
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  }
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::unsupported_modulation), 4U);
  call.description.pusch.modulation = OCUDU_DAPP_MODULATION_QPSK_V1;
  call.description.pusch.nof_layers = 2;
  EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::unsupported_layers), 1U);
  call.description.pusch.nof_layers = 1;
  call.description.dmrs.dmrs_type   = 2;
  EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::unsupported_dmrs), 1U);
  call.description.dmrs.dmrs_type = 1;
  EXPECT_EQ(control.data_invocations.load(), 1U);

  // A module that substitutes caller-owned output storage is rejected.
  control.replace_data_output = true;
  EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::invalid_output), 1U);
  control.replace_data_output = false;

  // Inputs of another interface are refused by the equalizer worker.
  receiver_call receiver(3, 11);
  EXPECT_EQ(worker.worker->invoke(receiver.input, receiver.output).status, OCUDU_DAPP_INVALID_INPUT_V1);

  worker.worker.reset();
  close_instance(*instance);
}

TEST(dapp_native_receiver, synchronous_receiver_checks_metrics_symbols_and_outputs)
{
  fixture_control control;
  auto            instance = create_active_instance(control, false, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_NE(instance, nullptr);
  auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 5);
  ASSERT_TRUE(created);
  auto& worker = *created.worker;

  // Without metrics the module returns no output flags.
  receiver_call plain(5, 20);
  ASSERT_TRUE(worker.invoke(plain.input, plain.output));
  EXPECT_EQ(plain.output.reserved0, 0U);
  EXPECT_EQ(plain.output.confidence_q16, 1U << 15U);

  // A deferred invocation needs the completion service, which this worker does not have.
  native_receiver_ticket ticket;
  EXPECT_EQ(worker.invoke_receiver_deferred(plain.input, plain.output, ticket).status, OCUDU_DAPP_UNSUPPORTED_V1);
  ocudu_dapp_receiver_completion_result_v1 completion{};
  EXPECT_EQ(worker.inspect_receiver(ticket, completion), OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_UNSUPPORTED_V1);

  // Metrics without symbols, then with symbols.
  receiver_call metrics(5, 21);
  metrics.request_metrics(false);
  ASSERT_TRUE(worker.invoke(metrics.input, metrics.output));
  EXPECT_EQ(metrics.output.reserved0, OCUDU_DAPP_RECEIVER_METRICS_VALID_V1);
  receiver_call symbols(5, 22);
  symbols.request_metrics(true);
  ASSERT_TRUE(worker.invoke(symbols.input, symbols.output));
  EXPECT_EQ(symbols.output.reserved0,
            OCUDU_DAPP_RECEIVER_METRICS_VALID_V1 | OCUDU_DAPP_RECEIVER_EQUALIZED_SYMBOLS_VALID_V1);
  EXPECT_EQ(control.data_invocations.load(), 3U);

  // Requests that the host cannot let the module fill are invalid input, and the module is not called.
  symbols.reset_output();
  symbols.metrics.equalized_symbols.layout_id = 0;
  EXPECT_EQ(worker.invoke(symbols.input, symbols.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  symbols.metrics.equalized_symbols.layout_id     = OCUDU_DAPP_LAYOUT_PUSCH_EQUALIZED_DATA_RE_LAYER_V1;
  symbols.metrics.equalized_symbols.native_handle = reinterpret_cast<uintptr_t>(symbols.llrs.data());
  EXPECT_EQ(worker.invoke(symbols.input, symbols.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  symbols.metrics.equalized_symbols.native_handle = reinterpret_cast<uintptr_t>(symbols.symbols.data());
  symbols.metrics.equalized_symbols.dimensions[1] = 1;
  symbols.metrics.equalized_symbols.byte_length   = 2 * sizeof(complex32);
  EXPECT_EQ(worker.invoke(symbols.input, symbols.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  metrics.reset_output();
  metrics.output.metrics.metadata_schema_id = OCUDU_DAPP_METADATA_PUSCH_V1;
  EXPECT_EQ(worker.invoke(metrics.input, metrics.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::invalid_input), 4U);
  EXPECT_EQ(control.data_invocations.load(), 3U);

  // A PUSCH without its data resource elements is outside what a receiver serves.
  plain.reset_output();
  plain.description.pusch.nof_data_re = 0;
  EXPECT_EQ(worker.invoke(plain.input, plain.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  plain.description.pusch.nof_data_re = 4;

  // Outputs that break the contract are rejected after the module returns.
  control.invalid_data_output = true;
  EXPECT_EQ(worker.invoke(plain.input, plain.output).status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  control.invalid_data_output = false;
  plain.reset_output();
  control.replace_data_output = true;
  EXPECT_EQ(worker.invoke(plain.input, plain.output).status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  control.replace_data_output = false;
  EXPECT_EQ(fallbacks(*instance, class_a_fallback_reason::invalid_output), 2U);

  // Equalizer inputs are refused by a receiver worker.
  equalizer_call equalizer(5, 23);
  EXPECT_EQ(worker.invoke(equalizer.input, equalizer.output).status, OCUDU_DAPP_INVALID_INPUT_V1);

  created.worker.reset();
  close_instance(*instance);
}

TEST(dapp_native_receiver, deferred_receiver_issues_inspects_and_releases_tickets)
{
  fixture_control control;
  auto            instance = create_active_instance(control, true, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_NE(instance, nullptr);
  auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 7, cuda_context());
  ASSERT_TRUE(created) << created.detail;
  auto& worker = *created.worker;
  EXPECT_TRUE(worker.receiver_completion_required());

  // The synchronous call is refused when the module completes asynchronously.
  receiver_call first(7, 30);
  EXPECT_EQ(worker.invoke(first.input, first.output).status, OCUDU_DAPP_UNSUPPORTED_V1);

  // A ticket that already names a call, or a call without a stream, is refused.
  native_receiver_ticket used{1, 1};
  EXPECT_EQ(worker.invoke_receiver_deferred(first.input, first.output, used).status, OCUDU_DAPP_INVALID_INPUT_V1);
  first.input.invocation.execution_stream = 0;
  native_receiver_ticket ticket;
  EXPECT_EQ(worker.invoke_receiver_deferred(first.input, first.output, ticket).status, OCUDU_DAPP_INVALID_INPUT_V1);
  first.input.invocation.execution_stream = 1;

  auto issued = worker.invoke_receiver_deferred(first.input, first.output, ticket);
  ASSERT_TRUE(issued);
  // The module may have queued work: the caller must not overwrite its buffers with a fallback.
  EXPECT_FALSE(issued.invoke_fallback);
  EXPECT_NE(ticket.sequence, 0U);
  EXPECT_EQ(worker.pending_receiver_completions(), 1U);

  // The same invocation of the same cell cannot be in flight twice.
  native_receiver_ticket repeated;
  first.reset_output();
  EXPECT_EQ(worker.invoke_receiver_deferred(first.input, first.output, repeated).status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(repeated.sequence, 0U);

  // A ticket of another worker generation is unknown.
  ocudu_dapp_receiver_completion_result_v1 result{};
  EXPECT_EQ(worker.inspect_receiver({ticket.worker_generation + 1, ticket.sequence}, result),
            OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(worker.release_receiver({ticket.worker_generation, ticket.sequence + 1}), OCUDU_DAPP_INVALID_INPUT_V1);

  // Not ready yet: the inspect can be repeated.
  control.receiver_inspect_status = OCUDU_DAPP_RESOURCE_V1;
  control.receiver_ready          = 0;
  control.receiver_valid          = 0;
  EXPECT_EQ(worker.inspect_receiver(ticket, result), OCUDU_DAPP_RESOURCE_V1);
  control.receiver_inspect_status = OCUDU_DAPP_OK_V1;
  control.receiver_ready          = 1;
  control.receiver_valid          = 1;
  ASSERT_EQ(worker.inspect_receiver(ticket, result), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(result.ready, 1U);
  EXPECT_EQ(result.valid, 1U);
  // A result is inspected once.
  EXPECT_EQ(worker.inspect_receiver(ticket, result), OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(control.receiver_inspects.load(), 2U);

  // A release that the module does not acknowledge keeps the receipt.
  control.receiver_release_status = OCUDU_DAPP_DEVICE_ERROR_V1;
  EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_DEVICE_ERROR_V1);
  EXPECT_EQ(worker.pending_receiver_completions(), 1U);
  control.receiver_release_status = OCUDU_DAPP_OK_V1;
  EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(worker.pending_receiver_completions(), 0U);
  EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_INVALID_INPUT_V1);

  // The failed release is an incident of the module: it opens the breaker, and later calls bypass the worker.
  receiver_call          after_failure(7, 39);
  native_receiver_ticket after_failure_ticket;
  EXPECT_EQ(worker.invoke_receiver_deferred(after_failure.input, after_failure.output, after_failure_ticket).status,
            OCUDU_DAPP_BYPASS_V1);

  created.worker.reset();
  close_instance(*instance);
}

TEST(dapp_native_receiver, deferred_receiver_bounds_its_records_and_retires_once)
{
  fixture_control control;
  auto            instance = create_active_instance(control, true, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_NE(instance, nullptr);
  auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 7, cuda_context());
  ASSERT_TRUE(created) << created.detail;
  auto& worker = *created.worker;

  // Four calls fill the records; a fifth waits for a release.
  std::vector<std::unique_ptr<receiver_call>> calls;
  std::vector<native_receiver_ticket>         tickets(5);
  for (uint32_t i = 0; i != 5; ++i) {
    calls.push_back(std::make_unique<receiver_call>(7, 40 + i));
    const auto status = worker.invoke_receiver_deferred(calls.back()->input, calls.back()->output, tickets[i]).status;
    EXPECT_EQ(status, i < 4 ? OCUDU_DAPP_OK_V1 : OCUDU_DAPP_RESOURCE_V1) << i;
  }
  EXPECT_EQ(worker.pending_receiver_completions(), 4U);
  EXPECT_EQ(tickets[4].sequence, 0U);
  for (uint32_t i = 0; i != 4; ++i) {
    EXPECT_EQ(worker.release_receiver(tickets[i]), OCUDU_DAPP_OK_V1);
  }

  // A module that declines a call queues nothing: no ticket, and the record is free again.
  control.data_status = OCUDU_DAPP_BYPASS_V1;
  receiver_call          declined(7, 50);
  native_receiver_ticket declined_ticket;
  EXPECT_EQ(worker.invoke_receiver_deferred(declined.input, declined.output, declined_ticket).status,
            OCUDU_DAPP_BYPASS_V1);
  EXPECT_EQ(declined_ticket.sequence, 0U);
  EXPECT_EQ(worker.pending_receiver_completions(), 0U);
  control.data_status = OCUDU_DAPP_OK_V1;

  // Retirement closes the worker to new work, once.
  EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(control.receiver_retires.load(), 1U);
  receiver_call          late(7, 60);
  native_receiver_ticket late_ticket;
  EXPECT_EQ(worker.invoke_receiver_deferred(late.input, late.output, late_ticket).status, OCUDU_DAPP_BYPASS_V1);

  created.worker.reset();
  close_instance(*instance);
}

TEST(dapp_native_receiver, an_uncertain_deferred_result_poisons_the_worker_until_retirement)
{
  fixture_control control;
  auto            instance = create_active_instance(control, true, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_NE(instance, nullptr);

  // A receipt that the module never filled: the call may have queued work, so the ticket is issued but poisoned.
  {
    auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 8, cuda_context());
    ASSERT_TRUE(created);
    auto&                  worker = *created.worker;
    receiver_call          call(8, 70);
    native_receiver_ticket ticket;
    control.receiver_skip_receipt = true;
    auto issued                   = worker.invoke_receiver_deferred(call.input, call.output, ticket);
    control.receiver_skip_receipt = false;
    EXPECT_EQ(issued.status, OCUDU_DAPP_INVALID_OUTPUT_V1);
    EXPECT_FALSE(issued.invoke_fallback);
    EXPECT_NE(ticket.sequence, 0U);
    ocudu_dapp_receiver_completion_result_v1 result{};
    EXPECT_EQ(worker.inspect_receiver(ticket, result), OCUDU_DAPP_INVALID_INPUT_V1);
    // Without a receipt there is nothing to release; only retirement fences the call.
    EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_INVALID_INPUT_V1);
    receiver_call          next(8, 71);
    native_receiver_ticket next_ticket;
    EXPECT_EQ(worker.invoke_receiver_deferred(next.input, next.output, next_ticket).status, OCUDU_DAPP_BYPASS_V1);

    // A retirement that the module refuses keeps the call pending.
    control.receiver_retire_status = OCUDU_DAPP_DEVICE_ERROR_V1;
    EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_DEVICE_ERROR_V1);
    EXPECT_EQ(worker.pending_receiver_completions(), 1U);
    control.receiver_retire_status = OCUDU_DAPP_OK_V1;
    EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_OK_V1);
    EXPECT_EQ(worker.pending_receiver_completions(), 0U);
  }

  // A completed but invalid result poisons the worker.
  {
    auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 9, cuda_context());
    ASSERT_TRUE(created);
    auto&                  worker = *created.worker;
    receiver_call          call(9, 80);
    native_receiver_ticket ticket;
    ASSERT_TRUE(worker.invoke_receiver_deferred(call.input, call.output, ticket));
    control.receiver_valid = 0;
    ocudu_dapp_receiver_completion_result_v1 result{};
    EXPECT_EQ(worker.inspect_receiver(ticket, result), OCUDU_DAPP_INVALID_OUTPUT_V1);
    EXPECT_EQ(result.valid, 0U);
    control.receiver_valid = 1;
    // The receipt is still acknowledged by its release.
    EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_OK_V1);
    receiver_call          next(9, 81);
    native_receiver_ticket next_ticket;
    EXPECT_EQ(worker.invoke_receiver_deferred(next.input, next.output, next_ticket).status, OCUDU_DAPP_BYPASS_V1);
    EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_OK_V1);
  }

  // A module that alters the receipt it is handed back is caught on inspect and on release.
  {
    auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 10, cuda_context());
    ASSERT_TRUE(created);
    auto&                  worker = *created.worker;
    receiver_call          call(10, 90);
    native_receiver_ticket ticket;
    ASSERT_TRUE(worker.invoke_receiver_deferred(call.input, call.output, ticket));
    control.receiver_tamper_receipt = true;
    ocudu_dapp_receiver_completion_result_v1 result{};
    EXPECT_EQ(worker.inspect_receiver(ticket, result), OCUDU_DAPP_INVALID_OUTPUT_V1);
    EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_INVALID_OUTPUT_V1);
    EXPECT_EQ(worker.pending_receiver_completions(), 1U);
    control.receiver_tamper_receipt = false;
    EXPECT_EQ(worker.release_receiver(ticket), OCUDU_DAPP_OK_V1);
    EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_OK_V1);
  }

  // An exception during a deferred call is contained; the call may have queued work, so it stays pending.
  {
    auto created = instance->create_worker(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 11, cuda_context());
    ASSERT_TRUE(created);
    auto&                  worker = *created.worker;
    receiver_call          call(11, 100);
    native_receiver_ticket ticket;
    control.throw_data_invocation = true;
    EXPECT_EQ(worker.invoke_receiver_deferred(call.input, call.output, ticket).status, OCUDU_DAPP_EXCEPTION_V1);
    control.throw_data_invocation = false;
    EXPECT_NE(ticket.sequence, 0U);
    EXPECT_EQ(worker.pending_receiver_completions(), 1U);
    EXPECT_EQ(worker.retire_receiver(), OCUDU_DAPP_OK_V1);
    EXPECT_EQ(worker.pending_receiver_completions(), 0U);
  }

  EXPECT_EQ(control.data_worker_destroys.load(), 4U);
  close_instance(*instance);
}

TEST(dapp_native_receiver, hook_point_routes_deferred_calls_to_the_worker_that_owns_the_ticket)
{
  fixture_control control;
  auto            instance = create_active_instance(control, true, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_NE(instance, nullptr);
  auto created = native_hook_point::create(OCUDU_DAPP_INTERFACE_RECEIVER_V1, 20, 1);
  ASSERT_TRUE(created);
  auto& point = *created.point;

  // Unbound: every call bypasses and no owner is handed out.
  receiver_call                  call(20, 110);
  native_receiver_ticket         ticket;
  std::shared_ptr<native_worker> owner;
  EXPECT_EQ(point.invoke_receiver_deferred(0, call.input, call.output, ticket, owner).status, OCUDU_DAPP_BYPASS_V1);
  EXPECT_EQ(point.invoke(0, call.input, call.output).status, OCUDU_DAPP_BYPASS_V1);
  EXPECT_EQ(point.invoke_receiver_deferred(1, call.input, call.output, ticket, owner).status,
            OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_FALSE(point.receiver_completion_required());

  ASSERT_TRUE(point.set_control_context(0, cuda_context()));
  ASSERT_EQ(point.activate(*instance), OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(point.receiver_completion_required());
  EXPECT_EQ(point.backend_id(), static_cast<uint32_t>(OCUDU_DAPP_BACKEND_CUDA_V1));
  // A second activation conflicts with the first.
  EXPECT_EQ(point.activate(*instance), OCUDU_DAPP_CONFLICT_V1);

  ASSERT_TRUE(point.invoke_receiver_deferred(0, call.input, call.output, ticket, owner));
  ASSERT_NE(owner, nullptr);
  EXPECT_EQ(owner->pending_receiver_completions(), 1U);
  // An owner already held means the caller tracks another call: refused.
  receiver_call          other(20, 111);
  native_receiver_ticket other_ticket;
  EXPECT_EQ(point.invoke_receiver_deferred(0, other.input, other.output, other_ticket, owner).status,
            OCUDU_DAPP_INVALID_INPUT_V1);

  ocudu_dapp_receiver_completion_result_v1 result{};
  EXPECT_EQ(owner->inspect_receiver(ticket, result), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(owner->release_receiver(ticket), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(owner->retire_receiver(), OCUDU_DAPP_OK_V1);
  owner.reset();

  EXPECT_EQ(point.deactivate(std::chrono::steady_clock::now() + 100ms), OCUDU_DAPP_OK_V1);
  EXPECT_FALSE(point.receiver_completion_required());
  EXPECT_FALSE(point.bound());
  close_instance(*instance);
}
