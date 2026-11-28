// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/fixture_common.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_hook_slot.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/dapp/use_cases/v1/channel_emulator.h"
#include "ocudu/dapp/use_cases/v1/prach_detector.h"
#include "ocudu/dapp/use_cases/v1/pucch_detector.h"
#include "ocudu/dapp/use_cases/v1/srs_channel_estimator.h"
#include <array>
#include <cmath>
#include <gtest/gtest.h>
#include <initializer_list>
#include <limits>
#include <thread>
#include <vector>

using namespace ocudu::dapp;
using namespace std::chrono_literals;

namespace {

std::shared_ptr<native_module_library> load_fixture(const char* path = DAPP_VALID_FIXTURE)
{
  artifact_verifier verifier(DAPP_TEST_CATALOG);
  auto              inspected = verifier.inspect(path);
  if (!inspected) {
    return {};
  }
  auto approved = verifier.verify(path, inspected.digest);
  if (!approved) {
    return {};
  }
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  auto loaded      = load_native_module(std::move(*approved.artifact), host);
  return loaded.library;
}

uint64_t fixture_monotonic_ns(void* context)
{
  return static_cast<fixture_control*>(context)->monotonic_ns.load(std::memory_order_relaxed);
}

ocudu_dapp_host_api_v1 host_api(fixture_control* control = nullptr)
{
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  if (control != nullptr) {
    api.host_context = control;
    api.monotonic_ns = fixture_monotonic_ns;
  }
  return api;
}

instance_create_result create_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(), host_api(), &control);
}

instance_create_result create_class_a_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_A_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_a_srs_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_A_SRS_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_a_prach_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_A_PRACH_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_a_channel_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_A_CHANNEL_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_a_pucch_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_A_PUCCH_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_b_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_B_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_c_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_C_FIXTURE), host_api(&control), &control);
}

instance_create_result create_class_c_srs_fixture(fixture_control& control)
{
  return native_instance::create(load_fixture(DAPP_CLASS_C_SRS_FIXTURE), host_api(&control), &control);
}

struct complex32 {
  float real;
  float imag;
};

class controllable_completion_barrier final : public native_completion_barrier
{
public:
  bool wait_until(std::chrono::steady_clock::time_point) noexcept override
  {
    waits.fetch_add(1, std::memory_order_relaxed);
    return complete.load(std::memory_order_acquire);
  }

  std::atomic<bool>     complete{};
  std::atomic<uint32_t> waits{};
};

ocudu_dapp_tensor_view_v1 make_tensor(const complex32* data)
{
  ocudu_dapp_tensor_view_v1 tensor{};
  tensor.struct_size           = sizeof(tensor);
  tensor.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  tensor.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
  tensor.domain                = OCUDU_DAPP_MEM_HOST_V1;
  tensor.element_type          = OCUDU_DAPP_ELEMENT_CF32_V1;
  tensor.rank                  = 2;
  tensor.access                = OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
  tensor.allocation_id         = 1;
  tensor.allocation_generation = 1;
  tensor.native_handle         = reinterpret_cast<uintptr_t>(data);
  tensor.byte_length           = 4 * sizeof(complex32);
  tensor.dimensions[0]         = 2;
  tensor.dimensions[1]         = 2;
  tensor.byte_strides[0]       = 2 * sizeof(complex32);
  tensor.byte_strides[1]       = sizeof(complex32);
  tensor.lease_token           = 1;
  return tensor;
}

ocudu_dapp_channel_estimator_input_v1
make_channel_estimator_input(uint32_t worker_id, const complex32* data, uint32_t nof_layers = 1)
{
  static thread_local ocudu_dapp_pusch_metadata_v1 pusch;
  static thread_local ocudu_dapp_dmrs_metadata_v1  dmrs;
  pusch                 = {};
  pusch.struct_size     = sizeof(pusch);
  pusch.abi_major       = OCUDU_DAPP_ABI_MAJOR_V1;
  pusch.nof_rx_ports    = 1;
  pusch.nof_layers      = nof_layers;
  pusch.modulation      = OCUDU_DAPP_MODULATION_UNSPECIFIED_V1;
  pusch.nof_symbols     = 1;
  pusch.nof_subcarriers = 1;
  dmrs                  = {};
  dmrs.struct_size      = sizeof(dmrs);
  dmrs.abi_major        = OCUDU_DAPP_ABI_MAJOR_V1;
  dmrs.nof_pilots       = 1;
  dmrs.flags =
      OCUDU_DAPP_DMRS_REFERENCE_SYMBOLS_LAYER_COMPLETE_V1 | OCUDU_DAPP_DMRS_COORDINATES_SHARED_ACROSS_LAYERS_V1;
  dmrs.dmrs_type = 1;
  ocudu_dapp_channel_estimator_input_v1 input{};
  input.invocation.struct_size        = sizeof(input.invocation);
  input.invocation.abi_major          = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor          = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id      = worker_id + 100;
  input.invocation.worker_id          = worker_id;
  input.rx_grid                       = make_tensor(data);
  input.pusch.struct_size             = sizeof(input.pusch);
  input.pusch.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
  input.pusch.metadata_schema_id      = OCUDU_DAPP_METADATA_PUSCH_V1;
  input.pusch.metadata_schema_version = 1;
  input.pusch.metadata                = {reinterpret_cast<const uint8_t*>(&pusch), sizeof(pusch)};
  input.dmrs.struct_size              = sizeof(input.dmrs);
  input.dmrs.abi_major                = OCUDU_DAPP_ABI_MAJOR_V1;
  input.dmrs.metadata_schema_id       = OCUDU_DAPP_METADATA_DMRS_V1;
  input.dmrs.metadata_schema_version  = 1;
  input.dmrs.metadata                 = {reinterpret_cast<const uint8_t*>(&dmrs), sizeof(dmrs)};
  return input;
}

ocudu_dapp_channel_estimator_output_v1 make_channel_estimator_output(const ocudu_dapp_channel_estimator_input_v1& input)
{
  ocudu_dapp_channel_estimator_output_v1 output{};
  output.channel_estimates            = input.rx_grid;
  output.channel_estimates.access     = OCUDU_DAPP_ACCESS_WRITE_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
  output.noise_variances              = input.rx_grid;
  output.noise_variances.element_type = OCUDU_DAPP_ELEMENT_F32_V1;
  output.noise_variances.access       = OCUDU_DAPP_ACCESS_WRITE_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
  return output;
}

ocudu_dapp_scheduler_input_v1
make_scheduler_input(uint32_t worker_id, const ocudu_dapp_scheduler_candidate_v1* candidates, uint32_t nof_candidates)
{
  ocudu_dapp_scheduler_input_v1 input{};
  input.invocation.struct_size   = sizeof(input.invocation);
  input.invocation.abi_major     = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor     = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id = worker_id + 200;
  input.invocation.worker_id     = worker_id;
  input.direction                = OCUDU_DAPP_SCHEDULER_UL_V1;
  input.nof_candidates           = nof_candidates;
  input.cell_nof_prbs            = 52;
  input.candidate_generation     = 9;
  input.candidates               = candidates;
  return input;
}

ocudu_dapp_scheduler_output_v1 make_scheduler_output(ocudu_dapp_scheduler_intent_v1* intents, uint32_t capacity)
{
  ocudu_dapp_scheduler_output_v1 output{};
  output.struct_size     = sizeof(output);
  output.abi_major       = OCUDU_DAPP_ABI_MAJOR_V1;
  output.abi_minor       = OCUDU_DAPP_ABI_MINOR_V1;
  output.intents         = intents;
  output.intent_capacity = capacity;
  return output;
}

void advance_to_active(native_instance& instance)
{
  ASSERT_TRUE(instance.prepare(nullptr, nullptr));
  ASSERT_TRUE(instance.arm(nullptr));
  ASSERT_TRUE(instance.enter_shadow());
  ASSERT_TRUE(instance.activate());
}

} // namespace

TEST(dapp_native_instance, executes_nominal_lifecycle_and_unloads_only_after_quiescence)
{
  fixture_control control;
  auto            created = create_fixture(control);
  ASSERT_TRUE(created) << created.operation.detail;
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_LOADED_V1);
  advance_to_active(*created.instance);
  EXPECT_TRUE(created.instance->accepts_activity());
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_INACTIVE_V1);
  EXPECT_TRUE(created.instance->unload());
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_UNLOADED_V1);
  EXPECT_EQ(control.creates, 1U);
  EXPECT_EQ(control.configures, 1U);
  EXPECT_EQ(control.prepares, 1U);
  EXPECT_EQ(control.warmups, 1U);
  EXPECT_EQ(control.starts, 1U);
  EXPECT_EQ(control.stops, 1U);
  EXPECT_EQ(control.quiesces, 1U);
  EXPECT_EQ(control.destroys, 1U);
}

TEST(dapp_native_instance, outstanding_activity_causes_resident_quarantine_then_retry)
{
  fixture_control control;
  auto            created = create_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto invocation = created.instance->try_enter();
  auto lease      = created.instance->try_enter(activity_kind::lease);
  auto gpu_work   = created.instance->try_enter(activity_kind::accelerator_work);
  ASSERT_TRUE(invocation && lease && gpu_work);

  auto drained = created.instance->drain(std::chrono::steady_clock::now() + 2ms);
  EXPECT_FALSE(drained);
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_QUARANTINED_RESIDENT_V1);
  EXPECT_FALSE(created.instance->try_enter());
  EXPECT_FALSE(created.instance->unload());

  invocation.reset();
  lease.reset();
  gpu_work.reset();
  EXPECT_TRUE(created.instance->retry_quiescence(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, throwing_stop_is_contained_and_quarantines_module)
{
  fixture_control control;
  control.throw_stop = true;
  auto created       = create_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  EXPECT_FALSE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_QUARANTINED_RESIDENT_V1);
  incident_record incident;
  bool            saw_exception = false;
  while (created.instance->try_pop_incident(incident)) {
    saw_exception |= incident.cause == incident_cause::standard_exception;
  }
  EXPECT_TRUE(saw_exception);
}

TEST(dapp_native_instance, throwing_destroy_never_releases_executable_image)
{
  fixture_control control;
  control.throw_destroy = true;
  auto created          = create_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  ASSERT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_FALSE(created.instance->unload());
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_QUARANTINED_RESIDENT_V1);
  EXPECT_FALSE(created.instance->retry_quiescence(std::chrono::steady_clock::now() + 100ms));
  const auto before = quarantined_native_library_count();
  created.instance.reset();
  EXPECT_EQ(quarantined_native_library_count(), before + 1);
}

TEST(dapp_native_instance, preparation_error_is_visible_and_prevents_activation)
{
  fixture_control control;
  control.prepare_status = OCUDU_DAPP_RESOURCE_V1;
  auto created           = create_fixture(control);
  ASSERT_TRUE(created);
  auto prepared = created.instance->prepare(nullptr, nullptr);
  EXPECT_EQ(prepared.status, OCUDU_DAPP_RESOURCE_V1);
  EXPECT_EQ(created.instance->state(), OCUDU_DAPP_STATE_ERROR_V1);
  EXPECT_FALSE(created.instance->arm(nullptr));
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, loaded_but_unused_instance_can_be_destroyed_without_start_stop)
{
  fixture_control control;
  auto            created = create_fixture(control);
  ASSERT_TRUE(created);
  EXPECT_TRUE(created.instance->unload());
  EXPECT_EQ(control.starts, 0U);
  EXPECT_EQ(control.stops, 0U);
  EXPECT_EQ(control.destroys, 1U);
}

TEST(dapp_native_instance, unsafe_owner_destruction_retains_tracker_until_outstanding_token_releases)
{
  fixture_control control;
  auto            created = create_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto token = created.instance->try_enter();
  ASSERT_TRUE(token);
  const auto before = quarantined_native_library_count();
  created.instance.reset();
  EXPECT_EQ(quarantined_native_library_count(), before + 1);
  token.reset();
}

TEST(dapp_native_instance, common_management_is_available_independently_of_data_path_class)
{
  fixture_control control;
  auto            created = create_fixture(control);
  ASSERT_TRUE(created);
  EXPECT_EQ(created.instance->management_capabilities(),
            OCUDU_DAPP_MANAGEMENT_CONFIG_V1 | OCUDU_DAPP_MANAGEMENT_METRICS_V1 | OCUDU_DAPP_MANAGEMENT_MODELS_V1);

  auto config_count = created.instance->describe_config(nullptr, 0);
  ASSERT_TRUE(config_count);
  EXPECT_EQ(config_count.count, 1U);
  ocudu_dapp_config_descriptor_v1 config_descriptor{};
  EXPECT_TRUE(created.instance->describe_config(&config_descriptor, 1));
  EXPECT_STREQ(config_descriptor.key, "threshold");

  ocudu_dapp_config_entry_v1 entry{};
  auto                       snapshot = created.instance->get_config(&entry, 1);
  ASSERT_TRUE(snapshot);
  EXPECT_EQ(snapshot.generation, 1U);
  EXPECT_STREQ(entry.key, "threshold");

  ocudu_dapp_config_update_v1 update{};
  update.struct_size         = sizeof(update);
  update.expected_generation = snapshot.generation;
  update.boundary            = OCUDU_DAPP_CONFIG_BOUNDARY_INVOCATION_V1;
  auto updated               = created.instance->set_config(update);
  ASSERT_TRUE(updated);
  EXPECT_EQ(updated.generation, 2U);

  auto metric_count = created.instance->describe_metrics(nullptr, 0);
  ASSERT_TRUE(metric_count);
  EXPECT_EQ(metric_count.count, 1U);
  ocudu_dapp_metric_sample_v1 metric{};
  EXPECT_TRUE(created.instance->read_metrics(&metric, 1));
  EXPECT_STREQ(metric.name, "fixture.calls");

  ocudu_dapp_model_request_v1 model{};
  model.struct_size         = sizeof(model);
  model.action              = OCUDU_DAPP_MODEL_ACTIVATE_V1;
  model.model_id            = "fixture-model";
  model.expected_generation = 1;
  auto modeled              = created.instance->manage_model(model);
  ASSERT_TRUE(modeled);
  EXPECT_EQ(modeled.generation, 2U);
}

TEST(dapp_native_instance, management_exceptions_are_contained_and_reported)
{
  fixture_control control;
  auto            created = create_fixture(control);
  ASSERT_TRUE(created);
  control.throw_management = true;
  auto queried             = created.instance->get_config(nullptr, 0);
  EXPECT_FALSE(queried);
  EXPECT_EQ(queried.operation.status, OCUDU_DAPP_EXCEPTION_V1);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::standard_exception);
}

TEST(dapp_native_instance, class_a_worker_contexts_execute_concurrently_without_a_global_hot_path_lock)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto first  = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 3);
  auto second = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 4);
  ASSERT_TRUE(first) << first.detail;
  ASSERT_TRUE(second) << second.detail;
  EXPECT_EQ(first.worker->backend_id(), OCUDU_DAPP_BACKEND_HOST_V1);
  EXPECT_EQ(second.worker->backend_id(), OCUDU_DAPP_BACKEND_HOST_V1);

  const std::array<complex32, 4> samples{{{1, 0}, {0, 1}, {1, 1}, {2, 0}}};
  auto                           input_first  = make_channel_estimator_input(3, samples.data());
  auto                           input_second = make_channel_estimator_input(4, samples.data());
  input_first.invocation.cell_id              = 1;
  input_second.invocation.cell_id             = 3;
  auto                     output_first       = make_channel_estimator_output(input_first);
  auto                     output_second      = make_channel_estimator_output(input_second);
  native_invocation_result result_first;
  native_invocation_result result_second;
  control.block_data_invocations.store(true, std::memory_order_release);
  std::thread first_thread([&] { result_first = first.worker->invoke(input_first, output_first); });
  std::thread second_thread([&] { result_second = second.worker->invoke(input_second, output_second); });

  const auto deadline = std::chrono::steady_clock::now() + 500ms;
  while (control.active_data_invocations.load(std::memory_order_acquire) != 2 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(control.active_data_invocations.load(std::memory_order_acquire), 2U);
  control.block_data_invocations.store(false, std::memory_order_release);
  first_thread.join();
  second_thread.join();

  EXPECT_TRUE(result_first);
  EXPECT_TRUE(result_second);
  const auto health = created.instance->health();
  EXPECT_EQ(health.input_cell_bitmap, (uint32_t{1} << 1U) | (uint32_t{1} << 3U));
  EXPECT_EQ(health.native_workers, 2U);
  EXPECT_EQ(health.active_native_workers, 2U);
  EXPECT_GE(control.maximum_active_data_invocations.load(std::memory_order_relaxed), 2U);
  EXPECT_EQ(control.data_worker_creates.load(std::memory_order_relaxed), 2U);
  first.worker.reset();
  second.worker.reset();
  EXPECT_EQ(control.data_worker_destroys.load(std::memory_order_relaxed), 2U);
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

/// A one-port-pair SRS occasion of four comb-4 pilots, with host tensors the test owns.
struct srs_invocation_fixture {
  explicit srs_invocation_fixture(uint32_t worker_id, uint32_t nof_rx_ports = 1)
  {
    metadata.struct_size              = sizeof(metadata);
    metadata.abi_major                = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.nof_rx_ports             = nof_rx_ports;
    metadata.nof_tx_ports             = 1;
    metadata.start_symbol             = 13;
    metadata.nof_symbols              = 1;
    metadata.sequence_length          = 4;
    metadata.comb_size                = 4;
    metadata.nof_pilot_sets           = 1;
    metadata.n_cs_max                 = 12;
    metadata.subcarrier_spacing_hz    = 30000;
    metadata.numerology               = 1;
    metadata.grid_nof_subcarriers     = 48;
    metadata.max_time_alignment_s     = 1.0 / (12.0 * 30000.0 * 4.0);
    input.invocation.struct_size      = sizeof(input.invocation);
    input.invocation.abi_major        = OCUDU_DAPP_ABI_MAJOR_V1;
    input.invocation.invocation_id    = worker_id + 200;
    input.invocation.worker_id        = worker_id;
    input.invocation.cell_id          = 2;
    input.rx_symbols                  = tensor(rx.data(),
                              OCUDU_DAPP_ELEMENT_CF32_V1,
                              sizeof(complex32),
                              OCUDU_DAPP_ACCESS_READ_V1,
                              OCUDU_DAPP_LAYOUT_SRS_RX_SET_PORT_SYMBOL_PILOT_CF32_V1,
                                               {1, nof_rx_ports, 1, 4},
                              1);
    input.reference_symbols           = tensor(reference.data(),
                                     OCUDU_DAPP_ELEMENT_CF32_V1,
                                     sizeof(complex32),
                                     OCUDU_DAPP_ACCESS_READ_V1,
                                     OCUDU_DAPP_LAYOUT_SRS_REFERENCE_TX_PILOT_CF32_V1,
                                               {1, 4},
                                     2);
    input.srs.struct_size             = sizeof(input.srs);
    input.srs.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    input.srs.metadata_schema_id      = OCUDU_DAPP_METADATA_SRS_CHANNEL_ESTIMATOR_V1;
    input.srs.metadata_schema_version = 1;
    input.srs.metadata                = {&metadata, sizeof(metadata), 0};
    output.channel_matrix             = tensor(channel.data(),
                                   OCUDU_DAPP_ELEMENT_CF32_V1,
                                   sizeof(complex32),
                                   OCUDU_DAPP_ACCESS_WRITE_V1,
                                   OCUDU_DAPP_LAYOUT_SRS_CHANNEL_MATRIX_RX_TX_CF32_V1,
                                               {nof_rx_ports, 1},
                                   3);
    output.measurements               = tensor(measurements.data(),
                                 OCUDU_DAPP_ELEMENT_F32_V1,
                                 sizeof(float),
                                 OCUDU_DAPP_ACCESS_WRITE_V1,
                                 OCUDU_DAPP_LAYOUT_SRS_MEASUREMENTS_F32_V1,
                                               {OCUDU_DAPP_SRS_MEASUREMENT_COUNT_V1},
                                 4);
  }

  static ocudu_dapp_tensor_view_v1 tensor(void*                           data,
                                          uint32_t                        element_type,
                                          uint32_t                        element_size,
                                          uint32_t                        access,
                                          uint32_t                        layout_id,
                                          std::initializer_list<uint64_t> dimensions,
                                          uint64_t                        allocation)
  {
    ocudu_dapp_tensor_view_v1 view{};
    view.struct_size           = sizeof(view);
    view.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    view.domain                = OCUDU_DAPP_MEM_HOST_V1;
    view.element_type          = element_type;
    view.rank                  = dimensions.size();
    view.access                = access | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
    view.allocation_id         = allocation;
    view.allocation_generation = 1;
    view.lease_token           = 1;
    view.native_handle         = reinterpret_cast<uintptr_t>(data);
    view.layout_id             = layout_id;
    view.layout_version        = 1;
    uint64_t elements          = 1;
    uint32_t index             = 0;
    for (uint64_t dimension : dimensions) {
      view.dimensions[index++] = dimension;
      elements *= dimension;
    }
    uint64_t stride = element_size;
    for (uint32_t dimension = view.rank; dimension != 0; --dimension) {
      view.byte_strides[dimension - 1] = stride;
      stride *= view.dimensions[dimension - 1];
    }
    view.byte_length = elements * element_size;
    return view;
  }

  ocudu_dapp_srs_channel_estimator_metadata_v1           metadata{};
  std::array<complex32, 8>                               rx{{{2, 0}, {0, 2}, {-2, 0}, {0, -2}, {1, 0}, {0, 1}}};
  std::array<complex32, 4>                               reference{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
  std::array<complex32, 2>                               channel{};
  std::array<float, OCUDU_DAPP_SRS_MEASUREMENT_COUNT_V1> measurements{};
  ocudu_dapp_srs_channel_estimator_input_v1              input{};
  ocudu_dapp_srs_channel_estimator_output_v1             output{};
};

TEST(dapp_native_instance, srs_channel_estimator_worker_invokes_the_module_with_validated_tensors)
{
  fixture_control control;
  auto            created = create_class_a_srs_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SRS_CHANNEL_ESTIMATOR_V1, 6);
  ASSERT_TRUE(worker) << worker.detail;
  EXPECT_EQ(worker.worker->backend_id(), OCUDU_DAPP_BACKEND_HOST_V1);

  srs_invocation_fixture call(6);
  EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_FLOAT_EQ(call.channel[0].real, 2.0F);
  EXPECT_FLOAT_EQ(call.channel[0].imag, 0.0F);
  EXPECT_FLOAT_EQ(call.measurements[OCUDU_DAPP_SRS_MEASUREMENT_RSRP_DB_V1], 2.0F);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 2U);

  // The worker of another interface is not an SRS estimator.
  EXPECT_FALSE(created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 7));
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, srs_channel_estimator_profile_and_contract_are_checked_before_module_callback)
{
  fixture_control control;
  auto            created = create_class_a_srs_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SRS_CHANNEL_ESTIMATOR_V1, 6);
  ASSERT_TRUE(worker) << worker.detail;
  const auto reason_count = [&](class_a_fallback_reason reason) {
    return created.instance->health().class_a_fallbacks.reasons[static_cast<std::size_t>(reason)];
  };

  // The profile admits two rx ports, one tx port and comb 4.
  {
    srs_invocation_fixture call(6);
    call.metadata.comb_size = 2;
    call.metadata.n_cs_max  = 8;
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_allocation), 1U);
  }
  {
    srs_invocation_fixture call(6, 2);
    EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
    EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  }
  // Occasions the SRS configuration cannot produce, and tensors that disagree with the metadata.
  const auto malformed = {
      +[](srs_invocation_fixture& call) { call.metadata.n_cs_max = 8; },
      +[](srs_invocation_fixture& call) { call.metadata.cyclic_shift[0] = 12; },
      +[](srs_invocation_fixture& call) { call.metadata.flags = OCUDU_DAPP_SRS_FLAG_INTERLEAVED_PILOTS_V1; },
      +[](srs_invocation_fixture& call) { call.metadata.first_subcarrier[0] = 40; },
      +[](srs_invocation_fixture& call) { call.metadata.subcarrier_spacing_hz = 15000; },
      +[](srs_invocation_fixture& call) { call.input.srs.metadata_schema_id = OCUDU_DAPP_METADATA_PUSCH_V1; },
  };
  for (const auto corrupt : malformed) {
    srs_invocation_fixture call(6);
    corrupt(call);
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_metadata), malformed.size());
  const auto invalid = {
      +[](srs_invocation_fixture& call) { call.input.rx_symbols.layout_id = 0; },
      +[](srs_invocation_fixture& call) { call.input.reference_symbols.dimensions[1] = 3; },
      +[](srs_invocation_fixture& call) { call.output.channel_matrix.dimensions[0] = 2; },
      +[](srs_invocation_fixture& call) { call.output.measurements.access = OCUDU_DAPP_ACCESS_READ_V1; },
      +[](srs_invocation_fixture& call) { call.output.measurements.domain = OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1; },
  };
  for (const auto corrupt : invalid) {
    srs_invocation_fixture call(6);
    corrupt(call);
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::invalid_input), invalid.size());
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);

  // A module that swaps the host-owned output storage produced an invalid output.
  control.replace_data_output.store(true, std::memory_order_relaxed);
  srs_invocation_fixture call(6);
  const auto             replaced = worker.worker->invoke(call.input, call.output);
  EXPECT_NE(replaced.status, OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(replaced.invoke_fallback);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

/// A PRACH occasion monitoring two preambles, with host tensors the test owns. The received sequence is twice the
/// first root, so the fixture detects preamble 0 only.
struct prach_invocation_fixture {
  explicit prach_invocation_fixture(uint32_t worker_id) : rx(8 * 12 * 839), roots(64 * 839), detections(64 * 8)
  {
    metadata.struct_size           = sizeof(metadata);
    metadata.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.format                = OCUDU_DAPP_PRACH_FORMAT_B4_V1;
    metadata.subcarrier_spacing_hz = 30000;
    metadata.nof_rx_ports          = 1;
    metadata.nof_symbols           = 12;
    metadata.sequence_length       = 139;
    metadata.nof_preamble_indices  = 2;
    metadata.nof_shifts_per_root   = 1;
    metadata.nof_roots             = 64;
    for (uint32_t root = 0; root != 64; ++root) {
      metadata.root_u[root] = root + 1;
    }
    metadata.cyclic_prefix_s            = 936.0 / (139.0 * 30000.0 * 16.0);
    metadata.max_time_advance_s         = 1e-6;
    input.invocation.struct_size        = sizeof(input.invocation);
    input.invocation.abi_major          = OCUDU_DAPP_ABI_MAJOR_V1;
    input.invocation.invocation_id      = worker_id + 300;
    input.invocation.worker_id          = worker_id;
    input.invocation.cell_id            = 3;
    input.prach.struct_size             = sizeof(input.prach);
    input.prach.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    input.prach.metadata_schema_id      = OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1;
    input.prach.metadata_schema_version = 1;
    input.prach.metadata                = {&metadata, sizeof(metadata), 0};
    build();
  }

  /// Fills the roots and the received sequence, and describes the tensors of the occasion in the metadata.
  void build()
  {
    const uint32_t length = metadata.sequence_length;
    for (uint32_t root = 0; root != metadata.nof_roots; ++root) {
      for (uint32_t k = 0; k != length; ++k) {
        // Zadoff-Chu-like phases keep the roots nearly orthogonal.
        const float phase                             = static_cast<float>(M_PI * (root + 1) * k * (k + 1) / length);
        roots[static_cast<size_t>(root) * length + k] = {std::cos(phase), std::sin(phase)};
      }
    }
    for (uint32_t k = 0; k != length; ++k) {
      rx[k] = {2.0F * roots[k].real, 2.0F * roots[k].imag};
    }
    input.rx_symbols     = srs_invocation_fixture::tensor(rx.data(),
                                                      OCUDU_DAPP_ELEMENT_CF32_V1,
                                                      sizeof(complex32),
                                                      OCUDU_DAPP_ACCESS_READ_V1,
                                                      OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                                                          {metadata.nof_rx_ports, metadata.nof_symbols, length},
                                                      1);
    input.root_sequences = srs_invocation_fixture::tensor(roots.data(),
                                                          OCUDU_DAPP_ELEMENT_CF32_V1,
                                                          sizeof(complex32),
                                                          OCUDU_DAPP_ACCESS_READ_V1,
                                                          OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1,
                                                          {metadata.nof_roots, length},
                                                          2);
    output.detections =
        srs_invocation_fixture::tensor(detections.data(),
                                       OCUDU_DAPP_ELEMENT_F32_V1,
                                       sizeof(float),
                                       OCUDU_DAPP_ACCESS_WRITE_V1,
                                       OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1,
                                       {metadata.nof_preamble_indices, OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1},
                                       3);
  }

  /// Turns the occasion into a format-0 one with N_CS = 15: 55 preambles per root, two roots.
  void make_long(uint32_t restricted_set)
  {
    metadata.format                = OCUDU_DAPP_PRACH_FORMAT_0_V1;
    metadata.subcarrier_spacing_hz = 1250;
    metadata.nof_symbols           = 1;
    metadata.sequence_length       = 839;
    metadata.restricted_set        = restricted_set;
    metadata.zero_correlation_zone = 1;
    metadata.cyclic_shift_length   = 15;
    metadata.nof_shifts_per_root   = 55;
    metadata.nof_roots             = 2;
    build();
  }

  float field(uint32_t row, uint32_t column) const
  {
    return detections[static_cast<size_t>(row) * OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1 + column];
  }

  ocudu_dapp_prach_detector_metadata_v1 metadata{};
  std::vector<complex32>                rx;
  std::vector<complex32>                roots;
  std::vector<float>                    detections;
  ocudu_dapp_prach_detector_input_v1    input{};
  ocudu_dapp_prach_detector_output_v1   output{};
};

/// A host uplink slot of two ports and 24 subcarriers, every symbol, in a strided buffer (padding between symbols
/// and ports), with a mirror.
struct channel_invocation_fixture {
  static constexpr uint32_t ports = 2, symbols = 14, subcarriers = 24, symbol_stride = 25, port_stride = 14 * 25 + 3;

  explicit channel_invocation_fixture(uint32_t worker_id) :
    grid(ports * port_stride, 0x3f803f80U), mirror(ports * port_stride, 0U)
  {
    metadata.struct_size                  = sizeof(metadata);
    metadata.abi_major                    = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.direction                    = OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1;
    metadata.nof_ports                    = ports;
    metadata.nof_symbols                  = symbols;
    metadata.nof_subcarriers              = subcarriers;
    metadata.nof_symbols_per_slot         = 14;
    metadata.slot_count                   = 7;
    metadata.subcarrier_spacing_hz        = 30e3;
    metadata.slot_duration_s              = 5e-4;
    metadata.grid_subcarrier_step         = 1.0;
    metadata.nof_grid_subcarriers         = subcarriers;
    input.invocation.struct_size          = sizeof(input.invocation);
    input.invocation.abi_major            = OCUDU_DAPP_ABI_MAJOR_V1;
    input.invocation.worker_id            = worker_id;
    input.channel.struct_size             = sizeof(input.channel);
    input.channel.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    input.channel.metadata_schema_id      = OCUDU_DAPP_METADATA_CHANNEL_EMULATOR_V1;
    input.channel.metadata_schema_version = 1;
    input.channel.metadata                = {&metadata, sizeof(metadata), 0};
    input.grid                            = view(grid.data(),
                      OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                      OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                      1);
    output.mirror =
        view(mirror.data(), OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_MIRROR_CBF16_V1, OCUDU_DAPP_ACCESS_WRITE_V1, 2);
  }

  static ocudu_dapp_tensor_view_v1 view(uint32_t* data, uint32_t layout, uint32_t access, uint64_t allocation)
  {
    ocudu_dapp_tensor_view_v1 tensor{};
    tensor.struct_size           = sizeof(tensor);
    tensor.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    tensor.domain                = OCUDU_DAPP_MEM_HOST_V1;
    tensor.backend_id            = OCUDU_DAPP_BACKEND_HOST_V1;
    tensor.element_type          = OCUDU_DAPP_ELEMENT_CBF16_V1;
    tensor.rank                  = 3;
    tensor.access                = access | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
    tensor.allocation_id         = allocation;
    tensor.allocation_generation = 1;
    tensor.lease_token           = 1;
    tensor.native_handle         = reinterpret_cast<uintptr_t>(data);
    tensor.layout_id             = layout;
    tensor.layout_version        = 1;
    tensor.dimensions[0]         = ports;
    tensor.dimensions[1]         = symbols;
    tensor.dimensions[2]         = subcarriers;
    tensor.byte_strides[0]       = port_stride * sizeof(uint32_t);
    tensor.byte_strides[1]       = symbol_stride * sizeof(uint32_t);
    tensor.byte_strides[2]       = sizeof(uint32_t);
    tensor.byte_length           = ports * port_stride * sizeof(uint32_t);
    return tensor;
  }

  std::vector<uint32_t>                   grid;
  std::vector<uint32_t>                   mirror;
  ocudu_dapp_channel_emulator_metadata_v1 metadata{};
  ocudu_dapp_channel_emulator_input_v1    input{};
  ocudu_dapp_channel_emulator_output_v1   output{};
};

TEST(dapp_native_instance, channel_emulator_worker_processes_the_strided_grid_in_place)
{
  fixture_control control;
  auto            created = create_class_a_channel_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1, 6);
  ASSERT_TRUE(worker) << worker.detail;
  EXPECT_EQ(worker.worker->backend_id(), OCUDU_DAPP_BACKEND_HOST_V1);

  // Every element of the tensor is halved in place and mirrored; the padding is untouched.
  channel_invocation_fixture call(6);
  EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  for (uint32_t port = 0; port != call.ports; ++port) {
    for (uint32_t symbol = 0; symbol != call.symbols; ++symbol) {
      for (uint32_t k = 0; k != call.subcarriers; ++k) {
        const size_t index = port * call.port_stride + symbol * call.symbol_stride + k;
        EXPECT_EQ(call.grid[index], 0x3f003f00U);
        EXPECT_EQ(call.mirror[index], 0x3f003f00U);
      }
    }
  }
  EXPECT_EQ(call.grid[call.subcarriers], 0x3f803f80U);

  // Outside the profile (PRACH, three ports, more subcarriers) and malformed requests do not reach the module.
  const auto reason_count = [&](class_a_fallback_reason reason) {
    return created.instance->health().class_a_fallbacks.reasons[static_cast<std::size_t>(reason)];
  };
  {
    channel_invocation_fixture prach(6);
    prach.metadata.direction = OCUDU_DAPP_CHANNEL_EMULATOR_PRACH_V1;
    EXPECT_EQ(worker.worker->invoke(prach.input, prach.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_allocation), 1U);
  }
  const auto invalid = {
      +[](channel_invocation_fixture& fixture) { fixture.input.grid.layout_id = 0; },
      +[](channel_invocation_fixture& fixture) { fixture.input.grid.access = OCUDU_DAPP_ACCESS_READ_V1; },
      +[](channel_invocation_fixture& fixture) { fixture.input.grid.byte_strides[2] = 8; },
      +[](channel_invocation_fixture& fixture) { fixture.input.grid.dimensions[1] = 13; },
      +[](channel_invocation_fixture& fixture) {
        fixture.output.mirror.layout_id = OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1;
      },
      +[](channel_invocation_fixture& fixture) { fixture.output.mirror.domain = OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1; },
  };
  for (const auto corrupt : invalid) {
    channel_invocation_fixture call_invalid(6);
    corrupt(call_invalid);
    EXPECT_EQ(worker.worker->invoke(call_invalid.input, call_invalid.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::invalid_input), invalid.size());
  {
    channel_invocation_fixture malformed(6);
    malformed.metadata.nof_symbols_per_slot = 13;
    EXPECT_EQ(worker.worker->invoke(malformed.input, malformed.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_metadata), 1U);
  }
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);

  // A module that swaps the host-owned mirror produced an invalid output.
  control.replace_data_output.store(true, std::memory_order_relaxed);
  channel_invocation_fixture replaced(6);
  const auto                 result = worker.worker->invoke(replaced.input, replaced.output);
  EXPECT_NE(result.status, OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(result.invoke_fallback);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, prach_detector_worker_invokes_the_module_with_validated_tensors)
{
  fixture_control control;
  auto            created = create_class_a_prach_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1, 6);
  ASSERT_TRUE(worker) << worker.detail;
  EXPECT_EQ(worker.worker->backend_id(), OCUDU_DAPP_BACKEND_HOST_V1);

  prach_invocation_fixture call(6);
  EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_FLOAT_EQ(call.field(0, OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1), 1.0F);
  EXPECT_NEAR(call.field(0, OCUDU_DAPP_PRACH_DETECTION_METRIC_V1), 2.0F, 1e-4F);
  EXPECT_FLOAT_EQ(call.field(1, OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1), 0.0F);
  EXPECT_LT(call.field(1, OCUDU_DAPP_PRACH_DETECTION_METRIC_V1), 1.0F);
  EXPECT_TRUE(std::isnan(call.field(0, OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1)));
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 3U);

  // The PRACH input does not reach the worker of another interface, nor another interface's input this worker.
  EXPECT_FALSE(created.instance->create_worker(OCUDU_DAPP_INTERFACE_SRS_CHANNEL_ESTIMATOR_V1, 7));
  srs_invocation_fixture srs(6);
  EXPECT_EQ(worker.worker->invoke(srs.input, srs.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, prach_detector_profile_and_contract_are_checked_before_module_callback)
{
  fixture_control control;
  auto            created = create_class_a_prach_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1, 6);
  ASSERT_TRUE(worker) << worker.detail;
  const auto reason_count = [&](class_a_fallback_reason reason) {
    return created.instance->health().class_a_fallbacks.reasons[static_cast<std::size_t>(reason)];
  };

  // The profile admits two rx ports, formats 0 and B4, and unrestricted sets.
  {
    prach_invocation_fixture call(6);
    call.metadata.nof_rx_ports = 3;
    call.build();
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_rx_ports), 1U);
  }
  {
    prach_invocation_fixture call(6);
    call.metadata.format      = OCUDU_DAPP_PRACH_FORMAT_C0_V1;
    call.metadata.nof_symbols = 1;
    call.build();
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    prach_invocation_fixture restricted(6);
    restricted.make_long(OCUDU_DAPP_PRACH_RESTRICTED_TYPE_A_V1);
    EXPECT_EQ(worker.worker->invoke(restricted.input, restricted.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_allocation), 2U);
  }
  {
    prach_invocation_fixture call(6);
    call.make_long(OCUDU_DAPP_PRACH_UNRESTRICTED_V1);
    call.metadata.nof_rx_ports = 2;
    call.build();
    EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
    EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  }
  // Occasions the PRACH configuration cannot produce, and tensors that disagree with the metadata.
  const auto malformed = {
      +[](prach_invocation_fixture& call) { call.metadata.sequence_length = 839; },
      +[](prach_invocation_fixture& call) { call.metadata.nof_symbols = 11; },
      +[](prach_invocation_fixture& call) { call.metadata.subcarrier_spacing_hz = 1250; },
      +[](prach_invocation_fixture& call) { call.metadata.nof_shifts_per_root = 2; },
      +[](prach_invocation_fixture& call) { call.metadata.nof_roots = 63; },
      +[](prach_invocation_fixture& call) { call.metadata.start_preamble_index = 63; },
      +[](prach_invocation_fixture& call) { call.metadata.nof_preamble_indices = 0; },
      +[](prach_invocation_fixture& call) { call.metadata.root_u[1] = 0; },
      +[](prach_invocation_fixture& call) { call.metadata.root_u[63] = 139; },
      +[](prach_invocation_fixture& call) { call.metadata.restricted_set = OCUDU_DAPP_PRACH_RESTRICTED_TYPE_A_V1; },
      +[](prach_invocation_fixture& call) { call.metadata.format = OCUDU_DAPP_PRACH_FORMAT_COUNT_V1; },
      +[](prach_invocation_fixture& call) { call.metadata.flags = 1; },
      +[](prach_invocation_fixture& call) { call.metadata.max_time_advance_s = std::nan(""); },
      +[](prach_invocation_fixture& call) { call.input.prach.metadata_schema_id = OCUDU_DAPP_METADATA_PUSCH_V1; },
  };
  for (const auto corrupt : malformed) {
    prach_invocation_fixture call(6);
    corrupt(call);
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_metadata), malformed.size());
  const auto invalid = {
      +[](prach_invocation_fixture& call) { call.input.rx_symbols.layout_id = 0; },
      +[](prach_invocation_fixture& call) { call.input.rx_symbols.element_type = OCUDU_DAPP_ELEMENT_F32_V1; },
      +[](prach_invocation_fixture& call) { call.input.rx_symbols.dimensions[1] = 11; },
      +[](prach_invocation_fixture& call) { call.input.root_sequences.dimensions[0] = 63; },
      +[](prach_invocation_fixture& call) { call.output.detections.dimensions[1] = 5; },
      +[](prach_invocation_fixture& call) { call.output.detections.access = OCUDU_DAPP_ACCESS_READ_V1; },
      +[](prach_invocation_fixture& call) { call.output.detections.domain = OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1; },
      // A window energy output with the CF32 rx tensor.
      +[](prach_invocation_fixture& call) { call.output.window_energy = call.output.detections; },
      // The in-place CBF16 rx tensor, to a module whose profile does not declare it.
      +[](prach_invocation_fixture& call) {
        call.input.rx_symbols.element_type    = OCUDU_DAPP_ELEMENT_CBF16_V1;
        call.input.rx_symbols.layout_id       = OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1;
        call.input.rx_symbols.byte_strides[2] = sizeof(uint32_t);
      },
  };
  for (const auto corrupt : invalid) {
    prach_invocation_fixture call(6);
    corrupt(call);
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::invalid_input), invalid.size());
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);

  // A module that swaps the host-owned output storage produced an invalid output.
  control.replace_data_output.store(true, std::memory_order_relaxed);
  prach_invocation_fixture call(6);
  const auto               replaced = worker.worker->invoke(call.input, call.output);
  EXPECT_NE(replaced.status, OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(replaced.invoke_fallback);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

/// A PUCCH reception with host tensors the test owns. Format 1 (the default): 14 symbols, one port, two UEs on initial
/// cyclic shifts 0 and 3; the received symbols are twice the reference, so the fixture detects the first UE only.
struct pucch_invocation_fixture {
  explicit pucch_invocation_fixture(uint32_t worker_id) :
    rx(OCUDU_DAPP_PUCCH_MAX_RX_PORTS_V1 * OCUDU_DAPP_PUCCH_MAX_SYMBOLS_V1 * OCUDU_DAPP_PUCCH_MAX_PRBS_V1 * 12),
    reference(OCUDU_DAPP_PUCCH_MAX_SYMBOLS_V1 * OCUDU_DAPP_PUCCH_MAX_PRBS_V1 * 12),
    decisions(OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1 * OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1),
    soft_bits(OCUDU_DAPP_PUCCH_MAX_CODEWORD_BITS_V1)
  {
    metadata.struct_size                     = sizeof(metadata);
    metadata.abi_major                       = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.format                          = OCUDU_DAPP_PUCCH_FORMAT_1_V1;
    metadata.subcarrier_spacing_hz           = 30000;
    metadata.nof_rx_ports                    = 1;
    metadata.nof_symbols                     = 14;
    metadata.nof_prb                         = 1;
    metadata.second_hop_prb                  = UINT32_MAX;
    metadata.nof_entries                     = 2;
    metadata.entries[0].nof_harq_ack         = 1;
    metadata.entries[1].nof_harq_ack         = 1;
    metadata.entries[1].initial_cyclic_shift = 3;
    for (uint32_t symbol = 0; symbol != metadata.nof_symbols; symbol += 2) {
      metadata.symbol_flags[symbol] = OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1;
    }
    input.invocation.struct_size        = sizeof(input.invocation);
    input.invocation.abi_major          = OCUDU_DAPP_ABI_MAJOR_V1;
    input.invocation.invocation_id      = worker_id + 400;
    input.invocation.worker_id          = worker_id;
    input.invocation.cell_id            = 2;
    input.pucch.struct_size             = sizeof(input.pucch);
    input.pucch.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    input.pucch.metadata_schema_id      = OCUDU_DAPP_METADATA_PUCCH_DETECTOR_V1;
    input.pucch.metadata_schema_version = 1;
    input.pucch.metadata                = {&metadata, sizeof(metadata), 0};
    build();
  }

  /// Turns the reception into a format 2 one: two symbols, two PRBs, 64 codeword bits.
  void make_format2()
  {
    metadata.format            = OCUDU_DAPP_PUCCH_FORMAT_2_V1;
    metadata.nof_symbols       = 2;
    metadata.nof_prb           = 2;
    metadata.nof_entries       = 1;
    metadata.nof_codeword_bits = 64;
    std::fill(std::begin(metadata.symbol_flags), std::end(metadata.symbol_flags), 0);
    metadata.symbol_flags[0] = OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1;
    metadata.symbol_flags[1] = OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1;
    build();
  }

  /// Fills the reference and the received symbols, and describes the tensors of the reception.
  void build()
  {
    const uint32_t subcarriers = metadata.nof_prb * 12;
    const uint32_t nof_res     = metadata.nof_symbols * subcarriers;
    for (uint32_t index = 0; index != nof_res; ++index) {
      const float phase = static_cast<float>(M_PI) * static_cast<float>(index * index % 24) / 12.0F;
      reference[index]  = {std::cos(phase), std::sin(phase)};
      rx[index]         = {2.0F * reference[index].real, 2.0F * reference[index].imag};
    }
    const bool sequence = metadata.format <= OCUDU_DAPP_PUCCH_FORMAT_1_V1;
    input.rx_symbols    = srs_invocation_fixture::tensor(rx.data(),
                                                      OCUDU_DAPP_ELEMENT_CF32_V1,
                                                      sizeof(complex32),
                                                      OCUDU_DAPP_ACCESS_READ_V1,
                                                      OCUDU_DAPP_LAYOUT_PUCCH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                                                         {metadata.nof_rx_ports, metadata.nof_symbols, subcarriers},
                                                      1);
    input.reference     = srs_invocation_fixture::tensor(reference.data(),
                                                     OCUDU_DAPP_ELEMENT_CF32_V1,
                                                     sizeof(complex32),
                                                     OCUDU_DAPP_ACCESS_READ_V1,
                                                     OCUDU_DAPP_LAYOUT_PUCCH_REFERENCE_SYMBOL_SUBCARRIER_CF32_V1,
                                                         {metadata.nof_symbols, subcarriers},
                                                     2);
    output.decisions =
        sequence ? srs_invocation_fixture::tensor(decisions.data(),
                                                  OCUDU_DAPP_ELEMENT_F32_V1,
                                                  sizeof(float),
                                                  OCUDU_DAPP_ACCESS_WRITE_V1,
                                                  OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1,
                                                  {metadata.nof_entries, OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1},
                                                  3)
                 : srs_invocation_fixture::tensor(decisions.data(),
                                                  OCUDU_DAPP_ELEMENT_F32_V1,
                                                  sizeof(float),
                                                  OCUDU_DAPP_ACCESS_WRITE_V1,
                                                  OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1,
                                                  {OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1},
                                                  3);
    output.soft_bits = sequence ? ocudu_dapp_tensor_view_v1{}
                                : srs_invocation_fixture::tensor(soft_bits.data(),
                                                                 OCUDU_DAPP_ELEMENT_F32_V1,
                                                                 sizeof(float),
                                                                 OCUDU_DAPP_ACCESS_WRITE_V1,
                                                                 OCUDU_DAPP_LAYOUT_PUCCH_SOFT_BITS_F32_V1,
                                                                 {metadata.nof_codeword_bits},
                                                                 4);
  }

  float field(uint32_t row, uint32_t column) const
  {
    return decisions[static_cast<size_t>(row) * OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1 + column];
  }

  ocudu_dapp_pucch_detector_metadata_v1 metadata{};
  std::vector<complex32>                rx;
  std::vector<complex32>                reference;
  std::vector<float>                    decisions;
  std::vector<float>                    soft_bits;
  ocudu_dapp_pucch_detector_input_v1    input{};
  ocudu_dapp_pucch_detector_output_v1   output{};
};

TEST(dapp_native_instance, pucch_detector_worker_invokes_the_module_with_validated_tensors)
{
  fixture_control control;
  auto            created = create_class_a_pucch_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1, 5);
  ASSERT_TRUE(worker) << worker.detail;
  EXPECT_EQ(worker.worker->backend_id(), OCUDU_DAPP_BACKEND_HOST_V1);
  EXPECT_EQ(worker.worker->profile_limits().format_mask,
            (1U << OCUDU_DAPP_PUCCH_FORMAT_1_V1) | (1U << OCUDU_DAPP_PUCCH_FORMAT_2_V1));
  EXPECT_EQ(worker.worker->profile_limits().max_nof_rx_ports, 2U);
  EXPECT_EQ(worker.worker->profile_limits().max_nof_prb, 4U);

  pucch_invocation_fixture call(5);
  EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_FLOAT_EQ(call.field(0, OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1), 1.0F);
  EXPECT_NEAR(call.field(0, OCUDU_DAPP_PUCCH_DECISION_METRIC_V1), 2.0F, 1e-4F);
  EXPECT_FLOAT_EQ(call.field(1, OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1), 0.0F);
  EXPECT_LT(call.field(1, OCUDU_DAPP_PUCCH_DECISION_METRIC_V1), 1.0F);
  EXPECT_TRUE(std::isnan(call.field(0, OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1)));
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 2U);

  // Format 2: the module writes the soft bits of the codeword.
  pucch_invocation_fixture coded(5);
  coded.make_format2();
  EXPECT_TRUE(worker.worker->invoke(coded.input, coded.output));
  EXPECT_FLOAT_EQ(coded.soft_bits[0], 2.0F * coded.reference[0].real);
  EXPECT_FLOAT_EQ(coded.soft_bits[47], 2.0F * coded.reference[47].real);
  EXPECT_FLOAT_EQ(coded.soft_bits[63], 2.0F * coded.reference[15].real);

  // The PUCCH input does not reach the worker of another interface, nor another interface's input this worker.
  EXPECT_FALSE(created.instance->create_worker(OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1, 7));
  srs_invocation_fixture srs(5);
  EXPECT_EQ(worker.worker->invoke(srs.input, srs.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 2U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, pucch_detector_profile_and_contract_are_checked_around_the_module_callback)
{
  fixture_control control;
  auto            created = create_class_a_pucch_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1, 5);
  ASSERT_TRUE(worker) << worker.detail;
  const auto reason_count = [&](class_a_fallback_reason reason) {
    return created.instance->health().class_a_fallbacks.reasons[static_cast<std::size_t>(reason)];
  };

  // The profile admits two rx ports, formats 1 and 2, and four PRBs.
  {
    pucch_invocation_fixture call(5);
    call.metadata.nof_rx_ports = 3;
    call.build();
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_rx_ports), 1U);
  }
  {
    pucch_invocation_fixture call(5);
    call.metadata.format      = OCUDU_DAPP_PUCCH_FORMAT_0_V1;
    call.metadata.nof_symbols = 2;
    call.metadata.nof_entries = 1;
    std::fill(std::begin(call.metadata.symbol_flags), std::end(call.metadata.symbol_flags), 0);
    call.build();
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    pucch_invocation_fixture wide(5);
    wide.make_format2();
    wide.metadata.nof_prb           = 5;
    wide.metadata.nof_codeword_bits = 160;
    wide.build();
    EXPECT_EQ(worker.worker->invoke(wide.input, wide.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
    EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_allocation), 2U);
  }
  {
    pucch_invocation_fixture call(5);
    call.metadata.nof_rx_ports = 2;
    call.build();
    EXPECT_TRUE(worker.worker->invoke(call.input, call.output));
    EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  }
  // Receptions the PUCCH configuration cannot produce, and tensors that disagree with the metadata.
  const auto malformed = {
      +[](pucch_invocation_fixture& call) { call.metadata.format = OCUDU_DAPP_PUCCH_FORMAT_COUNT_V1; },
      +[](pucch_invocation_fixture& call) { call.metadata.nof_symbols = 3; },
      +[](pucch_invocation_fixture& call) { call.metadata.start_symbol_index = 1; },
      +[](pucch_invocation_fixture& call) { call.metadata.nof_prb = 2; },
      +[](pucch_invocation_fixture& call) { call.metadata.subcarrier_spacing_hz = 1250; },
      +[](pucch_invocation_fixture& call) { call.metadata.flags = 1U << 4U; },
      +[](pucch_invocation_fixture& call) { call.metadata.flags = OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1; },
      +[](pucch_invocation_fixture& call) { call.metadata.flags = OCUDU_DAPP_PUCCH_FLAG_INTRA_SLOT_HOPPING_V1; },
      +[](pucch_invocation_fixture& call) { call.metadata.symbol_flags[1] = OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1; },
      +[](pucch_invocation_fixture& call) { call.metadata.symbol_flags[13] = OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1; },
      +[](pucch_invocation_fixture& call) { call.metadata.nof_entries = 0; },
      +[](pucch_invocation_fixture& call) { call.metadata.nof_entries = OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1 + 1; },
      +[](pucch_invocation_fixture& call) { call.metadata.entries[1].initial_cyclic_shift = 0; },
      +[](pucch_invocation_fixture& call) { call.metadata.entries[1].initial_cyclic_shift = 12; },
      +[](pucch_invocation_fixture& call) { call.metadata.entries[1].time_domain_occ = 7; },
      +[](pucch_invocation_fixture& call) { call.metadata.entries[0].nof_harq_ack = 3; },
      +[](pucch_invocation_fixture& call) { call.metadata.nof_codeword_bits = 4; },
      +[](pucch_invocation_fixture& call) { call.metadata.occ_length = 2; },
      +[](pucch_invocation_fixture& call) {
        call.make_format2();
        call.metadata.nof_codeword_bits = 32;
      },
      +[](pucch_invocation_fixture& call) {
        call.make_format2();
        call.metadata.symbol_flags[1] = 0;
      },
      +[](pucch_invocation_fixture& call) {
        call.input.pucch.metadata_schema_id = OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1;
      },
      +[](pucch_invocation_fixture& call) { call.metadata.struct_size = 8; },
  };
  for (const auto corrupt : malformed) {
    pucch_invocation_fixture call(5);
    corrupt(call);
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::unsupported_metadata), malformed.size());
  const auto invalid = {
      +[](pucch_invocation_fixture& call) { call.input.rx_symbols.layout_id = 0; },
      +[](pucch_invocation_fixture& call) { call.input.rx_symbols.element_type = OCUDU_DAPP_ELEMENT_F32_V1; },
      +[](pucch_invocation_fixture& call) { call.input.rx_symbols.dimensions[1] = 13; },
      +[](pucch_invocation_fixture& call) { call.input.reference.dimensions[1] = 24; },
      +[](pucch_invocation_fixture& call) { call.output.decisions.dimensions[0] = 1; },
      +[](pucch_invocation_fixture& call) {
        call.output.decisions.layout_id = OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1;
      },
      +[](pucch_invocation_fixture& call) { call.output.decisions.access = OCUDU_DAPP_ACCESS_READ_V1; },
      +[](pucch_invocation_fixture& call) { call.output.decisions.domain = OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1; },
      // A soft-bit output on a sequence format.
      +[](pucch_invocation_fixture& call) { call.output.soft_bits = call.output.decisions; },
      // A coded format without its soft-bit output, or with the wrong length.
      +[](pucch_invocation_fixture& call) {
        call.make_format2();
        call.output.soft_bits = {};
      },
      +[](pucch_invocation_fixture& call) {
        call.make_format2();
        call.output.soft_bits.dimensions[0] = 63;
      },
  };
  for (const auto corrupt : invalid) {
    pucch_invocation_fixture call(5);
    corrupt(call);
    EXPECT_EQ(worker.worker->invoke(call.input, call.output).status, OCUDU_DAPP_INVALID_INPUT_V1);
  }
  EXPECT_EQ(reason_count(class_a_fallback_reason::invalid_input), invalid.size());
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);

  // A non-finite metric, or a NaN soft bit, is an invalid output.
  control.invalid_data_output.store(true, std::memory_order_relaxed);
  {
    pucch_invocation_fixture call(5);
    const auto               result = worker.worker->invoke(call.input, call.output);
    EXPECT_EQ(result.status, OCUDU_DAPP_INVALID_OUTPUT_V1);
    EXPECT_TRUE(result.invoke_fallback);
    pucch_invocation_fixture coded(5);
    coded.make_format2();
    EXPECT_EQ(worker.worker->invoke(coded.input, coded.output).status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  }
  control.invalid_data_output.store(false, std::memory_order_relaxed);

  // A module that swaps the host-owned output storage produced an invalid output.
  control.replace_data_output.store(true, std::memory_order_relaxed);
  pucch_invocation_fixture call(5);
  const auto               replaced = worker.worker->invoke(call.input, call.output);
  EXPECT_NE(replaced.status, OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(replaced.invoke_fallback);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_profile_rejects_unsupported_shape_before_module_callback)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 15);
  ASSERT_TRUE(worker) << worker.detail;

  const std::array<complex32, 4> samples{{{1, 0}, {0, 1}, {1, 1}, {2, 0}}};
  auto                           input = make_channel_estimator_input(15, samples.data(), 2);
  input.invocation.cell_id             = 5;
  auto output                          = make_channel_estimator_output(input);
  auto result                          = worker.worker->invoke(input, output);
  EXPECT_EQ(result.status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_TRUE(result.invoke_fallback);
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, 0U);
  EXPECT_EQ(created.instance->health()
                .class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::unsupported_layers)],
            1U);

  input                    = make_channel_estimator_input(15, samples.data(), 1);
  input.invocation.cell_id = 4;
  output                   = make_channel_estimator_output(input);
  EXPECT_TRUE(worker.worker->invoke(input, output));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 4U);

  auto* pusch = const_cast<ocudu_dapp_pusch_metadata_v1*>(
      static_cast<const ocudu_dapp_pusch_metadata_v1*>(input.pusch.metadata.data));
  pusch->flags = OCUDU_DAPP_PUSCH_TRANSFORM_PRECODING_V1;
  EXPECT_EQ(worker.worker->invoke(input, output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_EQ(created.instance->health().class_a_fallbacks.reasons[static_cast<std::size_t>(
                class_a_fallback_reason::unsupported_transform_precoding)],
            1U);
  pusch->flags = 0;

  auto* dmrs = const_cast<ocudu_dapp_dmrs_metadata_v1*>(
      static_cast<const ocudu_dapp_dmrs_metadata_v1*>(input.dmrs.metadata.data));
  dmrs->flags = 0;
  EXPECT_EQ(worker.worker->invoke(input, output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  dmrs->flags = OCUDU_DAPP_DMRS_REFERENCE_SYMBOLS_LAYER_COMPLETE_V1 |
                OCUDU_DAPP_DMRS_COORDINATES_SHARED_ACROSS_LAYERS_V1 | (UINT32_C(1) << 31U);
  EXPECT_EQ(worker.worker->invoke(input, output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(created.instance->health()
                .class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::unsupported_metadata)],
            2U);
}

TEST(dapp_native_instance, resident_backend_requires_a_matching_class_a_capability)
{
  fixture_control control;
  auto            created = native_instance::create(
      load_fixture(DAPP_CLASS_A_FIXTURE), host_api(&control), &control, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_TRUE(created);
  EXPECT_EQ(created.instance->backend_id(), OCUDU_DAPP_BACKEND_CUDA_V1);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 17);
  EXPECT_FALSE(worker);
  EXPECT_EQ(worker.status, OCUDU_DAPP_UNSUPPORTED_V1);
}

TEST(dapp_native_instance, class_b_scheduler_may_use_cuda_internally_with_host_records)
{
  fixture_control control;
  auto            created = native_instance::create(
      load_fixture(DAPP_CLASS_B_FIXTURE), host_api(&control), &control, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_TRUE(created);
  EXPECT_EQ(created.instance->backend_id(), OCUDU_DAPP_BACKEND_CUDA_V1);
  advance_to_active(*created.instance);

  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SCHEDULER_V1, 19);
  ASSERT_TRUE(worker) << worker.detail;
  EXPECT_EQ(worker.worker->backend_id(), OCUDU_DAPP_BACKEND_CUDA_V1);

  std::array<ocudu_dapp_scheduler_candidate_v1, 1> candidates{};
  candidates[0].struct_size           = sizeof(candidates[0]);
  candidates[0].candidate_id          = 0;
  candidates[0].conventional_priority = 2.0;
  std::array<ocudu_dapp_scheduler_intent_v1, 1> intents{};
  auto                                          input  = make_scheduler_input(19, candidates.data(), candidates.size());
  auto                                          output = make_scheduler_output(intents.data(), intents.size());
  EXPECT_TRUE(worker.worker->invoke(input, output));
  EXPECT_EQ(output.nof_intents, 1U);
  EXPECT_EQ(output.intents[0].candidate_id, 0U);
  EXPECT_EQ(output.intents[0].priority, 3.0);
  EXPECT_EQ(control.data_worker_creates.load(std::memory_order_relaxed), 1U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_module_unsupported_is_counted_without_opening_the_breaker)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 18);
  ASSERT_TRUE(worker);
  const std::array<complex32, 4> samples{};
  auto                           input  = make_channel_estimator_input(18, samples.data());
  auto                           output = make_channel_estimator_output(input);

  control.data_status.store(OCUDU_DAPP_UNSUPPORTED_V1, std::memory_order_relaxed);
  for (unsigned count = 0; count != 4; ++count) {
    EXPECT_EQ(worker.worker->invoke(input, output).status, OCUDU_DAPP_UNSUPPORTED_V1);
  }
  const auto health = created.instance->health();
  EXPECT_NE(health.breaker, breaker_state::open);
  EXPECT_EQ(health.class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::module_unsupported)],
            4U);

  control.data_status.store(OCUDU_DAPP_OK_V1, std::memory_order_relaxed);
  EXPECT_TRUE(worker.worker->invoke(input, output));
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, async_completion_deadline_is_an_incident_but_not_a_current_call_fallback)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 19);
  ASSERT_TRUE(worker);
  const std::array<complex32, 4> samples{};
  auto                           input = make_channel_estimator_input(19, samples.data());

  worker.worker->report_completion_deadline(input.invocation, 125'000, 100'000);
  const auto health = created.instance->health();
  EXPECT_EQ(health.class_a_completion.deadline_misses, 1U);
  EXPECT_EQ(health.class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::deadline)], 0U);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.context.phase, incident_phase::completion);
  EXPECT_EQ(incident.cause, incident_cause::deadline_miss);
  EXPECT_EQ(incident.action, incident_action::observed);
  EXPECT_EQ(incident.observed_latency_ns, 125'000U);
  EXPECT_EQ(incident.deadline_ns, 100'000U);
  EXPECT_FALSE(incident.fallback_succeeded);

  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_b_scheduler_uses_caller_owned_bounded_intents)
{
  fixture_control control;
  auto            created = create_class_b_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SCHEDULER_V1, 12);
  ASSERT_TRUE(worker) << worker.detail;

  std::array<ocudu_dapp_scheduler_candidate_v1, 2> candidates{};
  for (uint32_t index = 0; index != candidates.size(); ++index) {
    // A v1-base producer remains valid after reserved-tail feature promotion.
    candidates[index].struct_size           = OCUDU_DAPP_SCHEDULER_CANDIDATE_BASE_SIZE_V1;
    candidates[index].candidate_id          = index;
    candidates[index].conventional_priority = static_cast<double>(index);
  }
  std::array<ocudu_dapp_scheduler_intent_v1, 2> intents{};
  auto                                          input = make_scheduler_input(12, candidates.data(), candidates.size());
  input.invocation.cell_id                            = 2;
  auto output                                         = make_scheduler_output(intents.data(), intents.size());
  auto result                                         = worker.worker->invoke(input, output);
  ASSERT_TRUE(result);
  ASSERT_EQ(output.nof_intents, candidates.size());
  EXPECT_EQ(output.decision_generation, input.candidate_generation);
  EXPECT_EQ(output.intents, intents.data());
  EXPECT_DOUBLE_EQ(output.intents[0].priority, 1.0);
  EXPECT_DOUBLE_EQ(output.intents[1].priority, 2.0);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 2U);

  control.replace_data_output.store(true, std::memory_order_relaxed);
  output = make_scheduler_output(intents.data(), intents.size());
  result = worker.worker->invoke(input, output);
  EXPECT_EQ(result.status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  EXPECT_TRUE(result.invoke_fallback);

  input.allowed_output_flags = 1U << 31U;
  input.invocation.cell_id   = 5;
  output                     = make_scheduler_output(intents.data(), intents.size());
  result                     = worker.worker->invoke(input, output);
  EXPECT_EQ(result.status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_TRUE(result.invoke_fallback);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 2U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_b_scheduler_exception_is_contained_and_opens_only_its_worker)
{
  fixture_control control;
  auto            created = create_class_b_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SCHEDULER_V1, 14);
  ASSERT_TRUE(worker) << worker.detail;

  std::array<ocudu_dapp_scheduler_candidate_v1, 1> candidates{};
  candidates[0].struct_size  = sizeof(candidates[0]);
  candidates[0].candidate_id = 0;
  std::array<ocudu_dapp_scheduler_intent_v1, 1> intents{};
  auto                                          input  = make_scheduler_input(14, candidates.data(), candidates.size());
  auto                                          output = make_scheduler_output(intents.data(), intents.size());
  control.throw_data_invocation.store(true, std::memory_order_relaxed);
  auto result = worker.worker->invoke(input, output);
  EXPECT_EQ(result.status, OCUDU_DAPP_EXCEPTION_V1);
  EXPECT_TRUE(result.invoke_fallback);
  control.throw_data_invocation.store(false, std::memory_order_relaxed);
  output = make_scheduler_output(intents.data(), intents.size());
  EXPECT_EQ(worker.worker->invoke(input, output).status, OCUDU_DAPP_BYPASS_V1);

  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::standard_exception);
  EXPECT_EQ(incident.context.hook_id, OCUDU_DAPP_INTERFACE_SCHEDULER_V1);
  EXPECT_EQ(incident.context.worker_id, 14U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_exception_opens_only_the_faulting_worker_and_records_context)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto first  = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 1);
  auto second = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 2);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  const std::array<complex32, 4> samples{};
  auto                           input_first  = make_channel_estimator_input(1, samples.data());
  auto                           input_second = make_channel_estimator_input(2, samples.data());
  auto                           output       = make_channel_estimator_output(input_first);

  control.throw_data_invocation.store(true, std::memory_order_relaxed);
  auto failed = first.worker->invoke(input_first, output);
  EXPECT_EQ(failed.status, OCUDU_DAPP_EXCEPTION_V1);
  EXPECT_TRUE(failed.invoke_fallback);
  control.throw_data_invocation.store(false, std::memory_order_relaxed);
  EXPECT_TRUE(second.worker->invoke(input_second, output));
  EXPECT_EQ(first.worker->invoke(input_first, output).status, OCUDU_DAPP_BYPASS_V1);
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 2U);
  const auto health = created.instance->health();
  EXPECT_EQ(health.class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::exception)], 1U);
  EXPECT_EQ(health.class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::breaker_open)], 1U);

  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::standard_exception);
  EXPECT_EQ(incident.context.hook_id, OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1);
  EXPECT_EQ(incident.context.worker_id, 1U);
  first.worker.reset();
  second.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, reset_breakers_closes_leftover_worker_latches)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto first  = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 1);
  auto second = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 2);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  const std::array<complex32, 4> samples{};
  auto                           input_first = make_channel_estimator_input(1, samples.data());
  auto                           output      = make_channel_estimator_output(input_first);

  control.throw_data_invocation.store(true, std::memory_order_relaxed);
  EXPECT_EQ(first.worker->invoke(input_first, output).status, OCUDU_DAPP_EXCEPTION_V1);
  control.throw_data_invocation.store(false, std::memory_order_relaxed);
  EXPECT_EQ(created.instance->health().breaker, breaker_state::open);

  EXPECT_TRUE(created.instance->reset_breakers());
  const auto health = created.instance->health();
  EXPECT_EQ(health.breaker, breaker_state::closed);
  EXPECT_EQ(health.consecutive_failures, 0U);
  EXPECT_TRUE(first.worker->invoke(input_first, output));

  first.worker.reset();
  second.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_invalid_output_is_rejected_before_the_phy_can_consume_it)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 5);
  ASSERT_TRUE(worker);
  const std::array<complex32, 4> samples{};
  auto                           input  = make_channel_estimator_input(5, samples.data());
  auto                           output = make_channel_estimator_output(input);
  control.invalid_data_output.store(true, std::memory_order_relaxed);
  auto invoked = worker.worker->invoke(input, output);
  EXPECT_EQ(invoked.status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  EXPECT_TRUE(invoked.invoke_fallback);
  EXPECT_EQ(created.instance->health()
                .class_a_fallbacks.reasons[static_cast<std::size_t>(class_a_fallback_reason::invalid_output)],
            1U);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::invalid_output);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_read_only_output_is_rejected_before_the_phy_can_consume_it)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 5);
  ASSERT_TRUE(worker);
  const std::array<complex32, 4> samples{};
  auto                           input  = make_channel_estimator_input(5, samples.data());
  auto                           output = make_channel_estimator_output(input);
  output.channel_estimates.access       = OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
  auto invoked                          = worker.worker->invoke(input, output);
  EXPECT_EQ(invoked.status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  EXPECT_TRUE(invoked.invoke_fallback);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::invalid_output);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_cannot_replace_caller_owned_output_storage)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 5);
  ASSERT_TRUE(worker);
  const std::array<complex32, 4> samples{};
  auto                           input  = make_channel_estimator_input(5, samples.data());
  auto                           output = make_channel_estimator_output(input);
  control.replace_data_output.store(true, std::memory_order_relaxed);
  auto invoked = worker.worker->invoke(input, output);
  EXPECT_EQ(invoked.status, OCUDU_DAPP_INVALID_OUTPUT_V1);
  EXPECT_TRUE(invoked.invoke_fallback);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::invalid_output);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_a_deadline_is_checked_before_output_is_committed)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 6);
  ASSERT_TRUE(worker);
  const std::array<complex32, 4> samples{};
  auto                           input   = make_channel_estimator_input(6, samples.data());
  input.invocation.deadline_monotonic_ns = 100;
  control.monotonic_ns.store(101, std::memory_order_relaxed);
  auto output  = make_channel_estimator_output(input);
  auto invoked = worker.worker->invoke(input, output);
  EXPECT_EQ(invoked.status, OCUDU_DAPP_DEADLINE_V1);
  EXPECT_TRUE(invoked.invoke_fallback);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::deadline_miss);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, in_process_class_c_uses_a_prebound_worker_callback)
{
  fixture_control control;
  auto            created = create_class_c_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, 8);
  ASSERT_TRUE(worker) << worker.detail;
  const std::array<complex32, 4> samples{};
  ocudu_dapp_spectrum_input_v1   input{};
  input.invocation.struct_size               = sizeof(input.invocation);
  input.invocation.abi_major                 = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor                 = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id             = 108;
  input.invocation.cell_id                   = 6;
  input.invocation.worker_id                 = 8;
  input.invocation.input_generation          = 108;
  input.uplink_resource_grid                 = make_tensor(samples.data());
  input.uplink_resource_grid.rank            = 3;
  input.uplink_resource_grid.dimensions[0]   = 1;
  input.uplink_resource_grid.dimensions[1]   = 2;
  input.uplink_resource_grid.dimensions[2]   = 2;
  input.uplink_resource_grid.byte_strides[0] = 4 * sizeof(complex32);
  input.uplink_resource_grid.byte_strides[1] = 2 * sizeof(complex32);
  input.uplink_resource_grid.byte_strides[2] = sizeof(complex32);
  ocudu_dapp_spectrum_slot_metadata_v1 metadata{};
  metadata.struct_size                        = sizeof(metadata);
  metadata.abi_major                          = OCUDU_DAPP_ABI_MAJOR_V1;
  metadata.bandwidth_hz                       = 30'000;
  metadata.rx_ports                           = 1;
  metadata.symbols                            = 2;
  metadata.subcarriers                        = 2;
  metadata.amplitude_scale                    = 1.0F;
  input.slot_metadata.struct_size             = sizeof(input.slot_metadata);
  input.slot_metadata.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
  input.slot_metadata.metadata_schema_id      = OCUDU_DAPP_METADATA_SPECTRUM_SLOT_V1;
  input.slot_metadata.metadata_schema_version = 1;
  input.slot_metadata.metadata                = {&metadata, sizeof(metadata), 0};
  input.source_sequence                       = input.invocation.input_generation;
  EXPECT_TRUE(worker.worker->publish(input));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 6U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, class_c_advance_plan_is_validated_and_exceptions_open_only_the_worker)
{
  fixture_control control;
  auto            created = create_class_c_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, 8);
  ASSERT_TRUE(worker) << worker.detail;

  ocudu_dapp_ul_resource_span_v1 span{};
  span.struct_size   = sizeof(span);
  span.symbol_start  = 2;
  span.symbol_count  = 4;
  span.first_prb     = 10;
  span.nof_prbs      = 8;
  span.use_category  = OCUDU_DAPP_UL_USE_PUSCH_V1;
  span.allocation_id = 1;
  ocudu_dapp_ul_resource_plan_v1 plan{};
  plan.struct_size                     = sizeof(plan);
  plan.abi_major                       = OCUDU_DAPP_ABI_MAJOR_V1;
  plan.abi_minor                       = OCUDU_DAPP_ABI_MINOR_V1;
  plan.context.struct_size             = sizeof(plan.context);
  plan.context.schema_id               = OCUDU_DAPP_CONTEXT_UL_RESOURCE_PLAN_V1;
  plan.context.schema_version          = 1;
  plan.context.producer_instance_id[0] = 1;
  plan.context.producer_generation     = 1;
  plan.context.source_sequence         = 9;
  plan.context.cell_id                 = 9;
  plan.context.confidence_q16          = 1U << 16U;
  plan.planned_time                    = {10, 4, 1, 0};
  plan.context.created                 = plan.planned_time;
  plan.context.valid_from              = plan.planned_time;
  plan.context.valid_until             = plan.planned_time;
  plan.plan_generation                 = 9;
  plan.spans                           = &span;
  plan.nof_spans                       = 1;
  plan.flags                           = OCUDU_DAPP_UL_RESOURCE_PLAN_COMPLETE_V1;
  plan.cell_nof_prbs                   = 52;

  EXPECT_TRUE(worker.worker->publish(plan));
  EXPECT_EQ(control.data_invocations.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, 0U);
  plan.cell_nof_prbs = 0;
  EXPECT_EQ(worker.worker->publish(plan).status, OCUDU_DAPP_INVALID_INPUT_V1);
  plan.cell_nof_prbs = 52;
  control.throw_data_invocation.store(true, std::memory_order_relaxed);
  EXPECT_EQ(worker.worker->publish(plan).status, OCUDU_DAPP_EXCEPTION_V1);
  control.throw_data_invocation.store(false, std::memory_order_relaxed);
  EXPECT_EQ(worker.worker->publish(plan).status, OCUDU_DAPP_BYPASS_V1);

  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::standard_exception);
  EXPECT_EQ(incident.context.hook_id, OCUDU_DAPP_INTERFACE_SPECTRUM_V1);
  EXPECT_EQ(incident.context.worker_id, 8U);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, in_process_srs_records_only_valid_callback_input_cells)
{
  fixture_control control;
  auto            created = create_class_c_srs_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SRS_ISAC_V1, 9);
  ASSERT_TRUE(worker) << worker.detail;

  const std::array<complex32, 4> response{};
  auto                           tensor = make_tensor(response.data());
  tensor.rank                           = 3;
  tensor.dimensions[0]                  = 1;
  tensor.dimensions[1]                  = 1;
  tensor.dimensions[2]                  = response.size();
  tensor.byte_strides[0]                = sizeof(response);
  tensor.byte_strides[1]                = sizeof(response);
  tensor.byte_strides[2]                = sizeof(complex32);
  ocudu_dapp_srs_isac_metadata_v1 metadata{};
  metadata.struct_size           = sizeof(metadata);
  metadata.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  metadata.srs_resource_id       = 17;
  metadata.srs_config_id         = 19;
  metadata.rx_ports              = 1;
  metadata.tx_ports              = 1;
  metadata.comb_size             = 2;
  metadata.subcarrier_spacing_hz = 30'000;
  metadata.frequency_points      = response.size();
  ocudu_dapp_srs_isac_input_v1 input{};
  input.invocation.struct_size               = sizeof(input.invocation);
  input.invocation.abi_major                 = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor                 = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id             = 109;
  input.invocation.cell_id                   = 11;
  input.invocation.worker_id                 = 9;
  input.invocation.input_generation          = 109;
  input.channel_estimates                    = tensor;
  input.srs_metadata.struct_size             = sizeof(input.srs_metadata);
  input.srs_metadata.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
  input.srs_metadata.metadata_schema_id      = OCUDU_DAPP_METADATA_SRS_ISAC_V1;
  input.srs_metadata.metadata_schema_version = 1;
  input.srs_metadata.metadata                = {&metadata, sizeof(metadata), 0};
  input.source_sequence                      = 109;

  EXPECT_TRUE(worker.worker->publish(input));
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 11U);
  input.invocation.cell_id              = 12;
  input.srs_metadata.metadata_schema_id = OCUDU_DAPP_METADATA_SPECTRUM_SLOT_V1;
  EXPECT_EQ(worker.worker->publish(input).status, OCUDU_DAPP_INVALID_INPUT_V1);
  EXPECT_EQ(created.instance->health().input_cell_bitmap, uint32_t{1} << 11U);

  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_instance, in_process_srs_accepts_an_occasion_that_the_host_did_not_measure)
{
  // The router states an occasion without received sounding power with NaN powers and noise and the delay sentinel
  // (ocudu_dapp_srs_isac_metadata_v1): the worker hands it to the package, which decides what to do with it.
  fixture_control control;
  auto            created = create_class_c_srs_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_SRS_ISAC_V1, 9);
  ASSERT_TRUE(worker) << worker.detail;

  const std::array<complex32, 4> response{};
  auto                           tensor = make_tensor(response.data());
  tensor.rank                           = 3;
  tensor.dimensions[0]                  = 1;
  tensor.dimensions[1]                  = 1;
  tensor.dimensions[2]                  = response.size();
  tensor.byte_strides[0]                = sizeof(response);
  tensor.byte_strides[1]                = sizeof(response);
  tensor.byte_strides[2]                = sizeof(complex32);
  ocudu_dapp_srs_isac_metadata_v1 metadata{};
  metadata.struct_size           = sizeof(metadata);
  metadata.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  metadata.rx_ports              = 1;
  metadata.tx_ports              = 1;
  metadata.comb_size             = 2;
  metadata.subcarrier_spacing_hz = 30'000;
  metadata.frequency_points      = response.size();
  metadata.noise_variance        = std::numeric_limits<float>::quiet_NaN();
  metadata.rsrp_db               = std::numeric_limits<float>::quiet_NaN();
  metadata.epre_db               = std::numeric_limits<float>::quiet_NaN();
  metadata.timing_advance_ns     = OCUDU_DAPP_SRS_ISAC_TA_NOT_MEASURED_V1;
  ocudu_dapp_srs_isac_input_v1 input{};
  input.invocation.struct_size               = sizeof(input.invocation);
  input.invocation.abi_major                 = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor                 = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id             = 110;
  input.invocation.cell_id                   = 11;
  input.invocation.worker_id                 = 9;
  input.invocation.input_generation          = 110;
  input.channel_estimates                    = tensor;
  input.srs_metadata.struct_size             = sizeof(input.srs_metadata);
  input.srs_metadata.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
  input.srs_metadata.metadata_schema_id      = OCUDU_DAPP_METADATA_SRS_ISAC_V1;
  input.srs_metadata.metadata_schema_version = 1;
  input.srs_metadata.metadata                = {&metadata, sizeof(metadata), 0};
  input.source_sequence                      = 110;
  EXPECT_TRUE(worker.worker->publish(input));

  // An infinity is not a value the host states; it stays refused.
  metadata.rsrp_db                  = -std::numeric_limits<float>::infinity();
  input.invocation.invocation_id    = 111;
  input.invocation.input_generation = 111;
  input.source_sequence             = 111;
  EXPECT_EQ(worker.worker->publish(input).status, OCUDU_DAPP_INVALID_INPUT_V1);

  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_hook_slot, unpublishes_before_waiting_for_an_active_reader)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 9);
  ASSERT_TRUE(worker);
  native_hook_slot slot(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1);
  auto             gate = std::make_shared<native_activation_gate>();
  ASSERT_EQ(slot.bind(worker.worker, gate), OCUDU_DAPP_OK_V1);
  gate->enabled.store(true, std::memory_order_release);
  worker.worker.reset();

  const std::array<complex32, 4> samples{};
  auto                           input  = make_channel_estimator_input(9, samples.data());
  auto                           output = make_channel_estimator_output(input);
  native_invocation_result       invoked;
  control.block_data_invocations.store(true, std::memory_order_release);
  std::thread invocation_thread([&] { invoked = slot.invoke(input, output); });
  const auto  enter_deadline = std::chrono::steady_clock::now() + 500ms;
  while (control.active_data_invocations.load(std::memory_order_acquire) == 0 &&
         std::chrono::steady_clock::now() < enter_deadline) {
    std::this_thread::yield();
  }
  ASSERT_EQ(control.active_data_invocations.load(std::memory_order_acquire), 1U);

  EXPECT_EQ(slot.clear(std::chrono::steady_clock::now()), OCUDU_DAPP_DEADLINE_V1);
  EXPECT_FALSE(slot.bound());
  auto bypass_output = make_channel_estimator_output(input);
  EXPECT_EQ(slot.invoke(input, bypass_output).status, OCUDU_DAPP_BYPASS_V1);
  control.block_data_invocations.store(false, std::memory_order_release);
  invocation_thread.join();
  EXPECT_TRUE(invoked);
  EXPECT_EQ(slot.clear(std::chrono::steady_clock::now() + 100ms), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(control.data_worker_destroys.load(std::memory_order_relaxed), 1U);
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_hook_slot, rejects_a_worker_for_a_different_interface)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 10);
  ASSERT_TRUE(worker);
  native_hook_slot spectrum_slot(OCUDU_DAPP_INTERFACE_SPECTRUM_V1);
  EXPECT_EQ(spectrum_slot.bind(worker.worker, std::make_shared<native_activation_gate>()), OCUDU_DAPP_INVALID_INPUT_V1);
  worker.worker.reset();
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_hook_slot, retains_worker_until_accelerator_completion_barrier_finishes)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto worker = created.instance->create_worker(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 11);
  ASSERT_TRUE(worker);

  native_hook_slot slot(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1);
  auto             gate    = std::make_shared<native_activation_gate>();
  auto             barrier = std::make_shared<controllable_completion_barrier>();
  ASSERT_TRUE(slot.set_completion_barrier(barrier));
  ASSERT_EQ(slot.bind(worker.worker, gate), OCUDU_DAPP_OK_V1);
  gate->enabled.store(true, std::memory_order_release);
  worker.worker.reset();

  EXPECT_EQ(slot.clear(std::chrono::steady_clock::now()), OCUDU_DAPP_DEADLINE_V1);
  EXPECT_FALSE(slot.bound());
  EXPECT_EQ(control.data_worker_destroys.load(std::memory_order_relaxed), 0U);
  EXPECT_EQ(barrier->waits.load(std::memory_order_relaxed), 1U);

  barrier->complete.store(true, std::memory_order_release);
  EXPECT_EQ(slot.clear(std::chrono::steady_clock::now() + 100ms), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(control.data_worker_destroys.load(std::memory_order_relaxed), 1U);
  EXPECT_EQ(barrier->waits.load(std::memory_order_relaxed), 2U);
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_hook_point, validates_and_activates_the_complete_phy_lane_set)
{
  EXPECT_FALSE(native_hook_point::create(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 0, 0));
  EXPECT_FALSE(native_hook_point::create(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 65535, 2));

  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto point = native_hook_point::create(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 100, 3);
  ASSERT_TRUE(point);

  const std::array<complex32, 4> samples{};
  for (uint32_t lane = 0; lane != point.point->lane_count(); ++lane) {
    auto input  = make_channel_estimator_input(point.point->worker_id(lane), samples.data());
    auto output = make_channel_estimator_output(input);
    EXPECT_EQ(point.point->invoke(lane, input, output).status, OCUDU_DAPP_BYPASS_V1);
  }

  ASSERT_EQ(point.point->activate(*created.instance), OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(point.point->active());
  EXPECT_EQ(control.data_worker_creates.load(std::memory_order_relaxed), 3U);
  for (uint32_t lane = 0; lane != point.point->lane_count(); ++lane) {
    auto input  = make_channel_estimator_input(point.point->worker_id(lane), samples.data());
    auto output = make_channel_estimator_output(input);
    EXPECT_TRUE(point.point->invoke(lane, input, output));
  }
  auto failed_input = make_channel_estimator_input(point.point->worker_id(1), samples.data());
  point.point->report_failure(1, failed_input.invocation, OCUDU_DAPP_INVALID_OUTPUT_V1);
  incident_record incident;
  ASSERT_TRUE(created.instance->try_pop_incident(incident));
  EXPECT_EQ(incident.cause, incident_cause::invalid_output);
  EXPECT_EQ(incident.context.worker_id, point.point->worker_id(1));
  EXPECT_EQ(point.point->activate(*created.instance), OCUDU_DAPP_CONFLICT_V1);
  EXPECT_EQ(point.point->deactivate(std::chrono::steady_clock::now() + 100ms), OCUDU_DAPP_OK_V1);
  EXPECT_FALSE(point.point->active());
  EXPECT_EQ(control.data_worker_destroys.load(std::memory_order_relaxed), 3U);
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}

TEST(dapp_native_hook_point, disables_all_lanes_before_a_bounded_grace_period)
{
  fixture_control control;
  auto            created = create_class_a_fixture(control);
  ASSERT_TRUE(created);
  advance_to_active(*created.instance);
  auto point = native_hook_point::create(OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1, 200, 2);
  ASSERT_TRUE(point);
  ASSERT_EQ(point.point->activate(*created.instance), OCUDU_DAPP_OK_V1);

  const std::array<complex32, 4> samples{};
  auto                           input0  = make_channel_estimator_input(200, samples.data());
  auto                           output0 = make_channel_estimator_output(input0);
  native_invocation_result       invoked;
  control.block_data_invocations.store(true, std::memory_order_release);
  std::thread invocation_thread([&] { invoked = point.point->invoke(0, input0, output0); });
  const auto  enter_deadline = std::chrono::steady_clock::now() + 500ms;
  while (control.active_data_invocations.load(std::memory_order_acquire) == 0 &&
         std::chrono::steady_clock::now() < enter_deadline) {
    std::this_thread::yield();
  }
  ASSERT_EQ(control.active_data_invocations.load(std::memory_order_acquire), 1U);

  EXPECT_EQ(point.point->deactivate(std::chrono::steady_clock::now()), OCUDU_DAPP_DEADLINE_V1);
  EXPECT_FALSE(point.point->active());
  auto input1  = make_channel_estimator_input(201, samples.data());
  auto output1 = make_channel_estimator_output(input1);
  EXPECT_EQ(point.point->invoke(1, input1, output1).status, OCUDU_DAPP_BYPASS_V1);
  EXPECT_EQ(point.point->activate(*created.instance), OCUDU_DAPP_CONFLICT_V1);

  control.block_data_invocations.store(false, std::memory_order_release);
  invocation_thread.join();
  EXPECT_TRUE(invoked);
  EXPECT_EQ(point.point->deactivate(std::chrono::steady_clock::now() + 100ms), OCUDU_DAPP_OK_V1);
  EXPECT_EQ(control.data_worker_destroys.load(std::memory_order_relaxed), 2U);
  EXPECT_TRUE(created.instance->drain(std::chrono::steady_clock::now() + 100ms));
  EXPECT_TRUE(created.instance->unload());
}
