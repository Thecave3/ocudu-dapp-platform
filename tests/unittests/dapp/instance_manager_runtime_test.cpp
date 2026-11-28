// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

// The instance manager against a scripted instance runtime: the process placement of load(), the lifecycle refusals
// of control(), the rule that decides which incidents advance an instance generation, and the bounds of the management
// queries on what a runtime returns.

#include "ocudu/dapp/runtime/instance_manager.h"
#include "ocudu/dapp/use_cases/v1/spectrum.h"
#include "ocudu/dapp/use_cases/v1/srs_isac.h"
#include <cstring>
#include <gtest/gtest.h>
#include <new>
#include <stdexcept>

using namespace ocudu::dapp;
using namespace ocudu::dapp::management;

namespace {

identifier id(uint64_t value)
{
  identifier result;
  std::memcpy(result.bytes.data() + 8, &value, sizeof(value));
  return result;
}

ocudu_dapp_host_info_v1 host_info()
{
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  return host;
}

ocudu_dapp_host_api_v1 host_api()
{
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  return api;
}

/// How a scripted management call answers.
enum class reply_mode { ok, fail, oversized, shrinks, malformed, changes_generation, no_description };

/// Script and observations of one scripted runtime, shared with the test.
struct runtime_script {
  ocudu_dapp_lifecycle_state_v1 state{OCUDU_DAPP_STATE_LOADED_V1};
  ocudu_dapp_status_v1          lifecycle_status{OCUDU_DAPP_OK_V1};
  uint64_t                      capabilities{OCUDU_DAPP_MANAGEMENT_CONFIG_V1 | OCUDU_DAPP_MANAGEMENT_METRICS_V1 |
                        OCUDU_DAPP_MANAGEMENT_MODELS_V1};
  reply_mode                    describe_config_reply{reply_mode::ok};
  reply_mode                    get_config_reply{reply_mode::ok};
  reply_mode                    describe_metrics_reply{reply_mode::ok};
  reply_mode                    read_metrics_reply{reply_mode::ok};
  ocudu_dapp_status_v1          failure_status{OCUDU_DAPP_UNSUPPORTED_V1};
  uint64_t                      config_generation{1};
  std::vector<incident_record>  pending_incidents;
  uint64_t                      next_incident_id{1};
  uint64_t                      next_incident_time{1'000'000'000ULL};
  uint64_t                      identity[2]{};
  uint64_t                      identity_generation{};
  unsigned                      lifecycle_calls{};
  unsigned                      reset_breaker_calls{};
  unsigned                      retry_quiescence_calls{};
  unsigned                      get_config_calls{};

  /// Queues one incident of the instance; the incidents are 2 s apart so that the store keeps each of them.
  void raise(incident_action action, incident_phase phase, incident_cause cause = incident_cause::returned_error)
  {
    incident_record record{};
    record.incident_id   = next_incident_id++;
    record.monotonic_ns  = next_incident_time;
    record.context.phase = phase;
    record.cause         = cause;
    record.action        = action;
    record.native_status = OCUDU_DAPP_INVALID_OUTPUT_V1;
    record.breaker_open  = action == incident_action::breaker_opened;
    next_incident_time += 2'000'000'000ULL;
    pending_incidents.push_back(record);
  }
};

class scripted_runtime final : public instance_runtime
{
public:
  explicit scripted_runtime(std::shared_ptr<runtime_script> script_) : script(std::move(script_)) {}

  instance_operation_result prepare(const void*, const void*) override { return step(OCUDU_DAPP_STATE_PREPARED_V1); }
  instance_operation_result arm(const void*) override { return step(OCUDU_DAPP_STATE_ARMED_V1); }
  instance_operation_result enter_shadow() override { return step(OCUDU_DAPP_STATE_SHADOW_V1); }
  instance_operation_result activate() override { return step(OCUDU_DAPP_STATE_ACTIVE_V1); }
  instance_operation_result drain(std::chrono::steady_clock::time_point) override
  {
    return step(OCUDU_DAPP_STATE_INACTIVE_V1);
  }
  instance_operation_result retry_quiescence(std::chrono::steady_clock::time_point) override
  {
    ++script->retry_quiescence_calls;
    return step(OCUDU_DAPP_STATE_INACTIVE_V1);
  }
  instance_operation_result unload() override { return step(OCUDU_DAPP_STATE_UNLOADED_V1); }
  instance_operation_result reset_breakers() override
  {
    ++script->reset_breaker_calls;
    return {OCUDU_DAPP_OK_V1, script->state, {}};
  }

  uint64_t                 management_capabilities() const override { return script->capabilities; }
  instance_health_snapshot health() const override
  {
    instance_health_snapshot snapshot;
    snapshot.state   = script->state;
    snapshot.breaker = breaker_state::closed;
    return snapshot;
  }

  management_call_result describe_config(ocudu_dapp_config_descriptor_v1* descriptors, uint32_t capacity) override
  {
    const auto mode = script->describe_config_reply;
    if (mode == reply_mode::fail) {
      return failure();
    }
    if (mode == reply_mode::oversized) {
      return ok(2048);
    }
    if (descriptors == nullptr) {
      return ok(1);
    }
    if (mode == reply_mode::shrinks) {
      return ok(0);
    }
    descriptors[0]             = {};
    descriptors[0].struct_size = sizeof(descriptors[0]);
    descriptors[0].key         = mode == reply_mode::malformed ? "" : "threshold";
    descriptors[0].description = mode == reply_mode::no_description ? nullptr : "detection threshold";
    descriptors[0].value_kind  = OCUDU_DAPP_VALUE_UINT64_V1;
    static_cast<void>(capacity);
    return ok(1);
  }

  management_call_result get_config(ocudu_dapp_config_entry_v1* entries, uint32_t) override
  {
    ++script->get_config_calls;
    const auto mode = script->get_config_reply;
    if (mode == reply_mode::fail) {
      return failure();
    }
    if (mode == reply_mode::oversized) {
      return ok(2048);
    }
    if (entries == nullptr) {
      return ok(1);
    }
    if (mode == reply_mode::changes_generation) {
      ++script->config_generation;
    }
    entries[0]                          = {};
    entries[0].key                      = mode == reply_mode::malformed ? nullptr : "threshold";
    entries[0].value.kind               = OCUDU_DAPP_VALUE_UINT64_V1;
    entries[0].value.value.uint64_value = 7;
    return ok(1);
  }

  management_call_result set_config(const ocudu_dapp_config_update_v1& update) override
  {
    if (update.expected_generation != script->config_generation) {
      return {{OCUDU_DAPP_CONFLICT_V1, script->state, "config generation mismatch"}, 0, script->config_generation};
    }
    if (!update.dry_run) {
      ++script->config_generation;
    }
    return {{OCUDU_DAPP_OK_V1, script->state, {}}, update.nof_entries, script->config_generation};
  }

  management_call_result describe_metrics(ocudu_dapp_metric_descriptor_v1* descriptors, uint32_t) override
  {
    const auto mode = script->describe_metrics_reply;
    if (mode == reply_mode::fail) {
      return failure();
    }
    if (descriptors == nullptr) {
      return ok(1);
    }
    descriptors[0]             = {};
    descriptors[0].struct_size = sizeof(descriptors[0]);
    descriptors[0].name        = "vendor.detections";
    descriptors[0].description = nullptr;
    descriptors[0].unit        = nullptr;
    descriptors[0].value_kind  = OCUDU_DAPP_VALUE_UINT64_V1;
    // A metric is a counter or a gauge, never both.
    descriptors[0].flags = mode == reply_mode::malformed ? OCUDU_DAPP_METRIC_COUNTER_V1 | OCUDU_DAPP_METRIC_GAUGE_V1
                                                         : OCUDU_DAPP_METRIC_COUNTER_V1;
    return ok(1);
  }

  management_call_result read_metrics(ocudu_dapp_metric_sample_v1* samples, uint32_t) override
  {
    const auto mode = script->read_metrics_reply;
    if (mode == reply_mode::fail) {
      return failure();
    }
    if (samples == nullptr) {
      return ok(1);
    }
    samples[0]                          = {};
    samples[0].name                     = mode == reply_mode::malformed ? nullptr : "vendor.detections";
    samples[0].value.kind               = OCUDU_DAPP_VALUE_UINT64_V1;
    samples[0].value.value.uint64_value = 3;
    samples[0].monotonic_timestamp_ns   = 5;
    return ok(1);
  }

  management_call_result manage_model(const ocudu_dapp_model_request_v1&) override { return ok(0); }

  ocudu_dapp_lifecycle_state_v1 state() const override { return script->state; }

  std::size_t drain_incidents(incident_store& destination) override
  {
    const std::size_t count = script->pending_incidents.size();
    for (auto record : script->pending_incidents) {
      record.context.instance_id[0] = script->identity[0];
      record.context.instance_id[1] = script->identity[1];
      destination.ingest(record);
    }
    script->pending_incidents.clear();
    return count;
  }

  void set_incident_identity(const uint64_t instance_id[2], const uint64_t[2], uint64_t generation) override
  {
    script->identity[0]         = instance_id[0];
    script->identity[1]         = instance_id[1];
    script->identity_generation = generation;
  }

private:
  instance_operation_result step(ocudu_dapp_lifecycle_state_v1 next)
  {
    ++script->lifecycle_calls;
    if (script->lifecycle_status != OCUDU_DAPP_OK_V1) {
      script->state = OCUDU_DAPP_STATE_ERROR_V1;
      return {script->lifecycle_status, script->state, "scripted lifecycle failure"};
    }
    script->state = next;
    return {OCUDU_DAPP_OK_V1, script->state, {}};
  }

  management_call_result ok(uint32_t count) const
  {
    return {{OCUDU_DAPP_OK_V1, script->state, {}}, count, script->config_generation};
  }
  management_call_result failure() const
  {
    return {{script->failure_status, script->state, "scripted management failure"}, 0, script->config_generation};
  }

  std::shared_ptr<runtime_script> script;
};

interface_record process_interface(uint32_t interface_id, binding_requirement requirement)
{
  interface_record interface{OCUDU_DAPP_INTERFACE_SPECTRUM_V1,
                             1,
                             0,
                             OCUDU_DAPP_CLASS_C_OPEN_LOOP_V1,
                             OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1,
                             OCUDU_DAPP_THREADING_PER_WORKER_V1,
                             0};
  interface.interface_id = interface_id;
  interface.requirement  = requirement;
  return interface;
}

/// A process package over the Class-C worker image with one required and one optional interface.
package_record process_package(identifier package_id = id(1))
{
  artifact_verifier verifier(DAPP_TEST_CATALOG);
  auto              inspected = verifier.inspect(DAPP_CLASS_C_PROCESS_WORKER);
  EXPECT_TRUE(inspected) << inspected.detail;
  package_record package;
  package.package_id              = package_id;
  package.global_name             = "org.ocudu.test.scripted-process";
  package.vendor                  = "OCUDU";
  package.version                 = "1.0.0";
  package.canonical_artifact_path = DAPP_CLASS_C_PROCESS_WORKER;
  package.content_digest          = inspected.digest;
  package.placement_mask          = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  package.backends                = {backend::cpu};
  package.interfaces              = {process_interface(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, binding_requirement::required),
                                     process_interface(OCUDU_DAPP_INTERFACE_SRS_ISAC_V1, binding_requirement::optional)};
  return package;
}

/// Manager with one registered process package whose factory hands out scripted runtimes.
struct scripted_manager {
  explicit scripted_manager(std::size_t maximum_transactions = 64) :
    manager(DAPP_TEST_CATALOG, host_info(), host_api(), maximum_transactions)
  {
    EXPECT_TRUE(manager.register_package(process_package()));
    auto registered = manager.register_process_factory(
        id(1), [this](std::unique_ptr<approved_artifact>, backend) -> process_runtime_create_result {
          if (throw_bad_alloc) {
            throw std::bad_alloc();
          }
          if (throw_other) {
            throw std::runtime_error("factory failure");
          }
          if (create_status != OCUDU_DAPP_OK_V1) {
            return {{create_status, OCUDU_DAPP_STATE_ERROR_V1, "scripted create failure"}, {}, {}};
          }
          auto created          = std::make_shared<runtime_script>();
          created->capabilities = capabilities;
          scripts.push_back(created);
          process_runtime_create_result result{{OCUDU_DAPP_OK_V1, OCUDU_DAPP_STATE_LOADED_V1, {}},
                                               std::make_unique<scripted_runtime>(created),
                                               bindings};
          return result;
        });
    EXPECT_TRUE(registered) << registered.detail;
  }

  operation_result load(uint64_t transaction)
  {
    load_request request;
    request.transaction_id = id(transaction);
    request.package_id     = id(1);
    request.placement      = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
    return manager.load(request);
  }

  operation_result control(const identifier&       instance_id,
                           uint64_t                transaction,
                           lifecycle_action        action,
                           std::optional<uint64_t> generation = std::nullopt,
                           bool                    dry_run    = false)
  {
    lifecycle_request request;
    request.transaction_id      = id(transaction);
    request.instance_id         = instance_id;
    request.action              = action;
    request.expected_generation = generation;
    request.dry_run             = dry_run;
    return manager.control(request);
  }

  uint64_t generation(const identifier& instance_id)
  {
    auto record = manager.instance(instance_id);
    EXPECT_TRUE(record);
    return record ? record->generation : 0;
  }

  instance_manager                             manager;
  std::vector<std::shared_ptr<runtime_script>> scripts;
  std::vector<binding_state>                   bindings;
  ocudu_dapp_status_v1                         create_status{OCUDU_DAPP_OK_V1};
  uint64_t capabilities{OCUDU_DAPP_MANAGEMENT_CONFIG_V1 | OCUDU_DAPP_MANAGEMENT_METRICS_V1 |
                        OCUDU_DAPP_MANAGEMENT_MODELS_V1};
  bool     throw_bad_alloc{};
  bool     throw_other{};
};

} // namespace

TEST(dapp_instance_manager_runtime, construction_refuses_invalid_parameters)
{
  auto bad_host        = host_info();
  bad_host.struct_size = 1;
  auto bad_api         = host_api();
  bad_api.abi_major    = OCUDU_DAPP_ABI_MAJOR_V1 + 1;
  EXPECT_THROW(instance_manager(DAPP_TEST_CATALOG, host_info(), host_api(), 0), std::invalid_argument);
  EXPECT_THROW(instance_manager(DAPP_TEST_CATALOG, bad_host, host_api()), std::invalid_argument);
  EXPECT_THROW(instance_manager(DAPP_TEST_CATALOG, host_info(), bad_api), std::invalid_argument);
  EXPECT_THROW(instance_manager(DAPP_TEST_CATALOG, host_info(), host_api(), 8, {}, {}, std::chrono::milliseconds(0)),
               std::invalid_argument);
}

TEST(dapp_instance_manager_runtime, catalog_outcomes_map_onto_management_results)
{
  instance_manager manager(DAPP_TEST_CATALOG, host_info(), host_api());
  auto             package = process_package();
  EXPECT_EQ(manager.register_package(package).code, result_code::ok);
  // The same content again is accepted; other content under the same identifier is a conflict.
  auto again = manager.register_package(package);
  EXPECT_EQ(again.code, result_code::ok);
  EXPECT_EQ(again.detail, "package already registered");
  auto renamed        = package;
  renamed.global_name = "org.ocudu.test.renamed";
  EXPECT_EQ(manager.register_package(renamed).code, result_code::conflict);
  EXPECT_EQ(manager.replace_package(renamed).code, result_code::conflict);

  // An artifact whose digest differs from the approved one fails verification.
  auto tampered = process_package(id(2));
  tampered.content_digest[0] ^= 0xffU;
  EXPECT_EQ(manager.register_package(tampered).code, result_code::verification_failed);
  auto incomplete   = process_package(id(3));
  incomplete.vendor = "";
  EXPECT_EQ(manager.register_package(incomplete).code, result_code::invalid_request);

  auto factory = [](std::unique_ptr<approved_artifact>, backend) { return process_runtime_create_result{}; };
  EXPECT_EQ(manager.register_process_factory(id(9), factory).code, result_code::not_found);
  EXPECT_EQ(manager.register_process_factory(id(1), {}).code, result_code::invalid_request);
  EXPECT_EQ(manager.register_process_factory(id(1), factory).code, result_code::ok);
  EXPECT_EQ(manager.register_process_factory(id(1), factory).code, result_code::conflict);
}

TEST(dapp_instance_manager_runtime, catalog_admission_refuses_requests_it_cannot_verify)
{
  instance_manager      manager(DAPP_TEST_CATALOG, host_info(), host_api());
  catalog_admit_request request;
  EXPECT_EQ(manager.admit_package(request).code, result_code::invalid_request);

  request.transaction_id = id(10);
  auto no_package        = manager.admit_package(request);
  EXPECT_EQ(no_package.code, result_code::invalid_request);
  EXPECT_EQ(no_package.detail, "package ID is required");
  // The answer is remembered under its transaction.
  EXPECT_EQ(manager.admit_package(request).detail, "package ID is required");

  request.transaction_id                = id(11);
  request.package_id                    = id(1);
  request.expected_inventory_generation = 1000;
  EXPECT_EQ(manager.admit_package(request).code, result_code::conflict);

  // Without a signature verifier no package is admitted at run time.
  request.transaction_id                = id(12);
  request.expected_inventory_generation = std::nullopt;
  auto unsigned_admission               = manager.admit_package(request);
  EXPECT_EQ(unsigned_admission.code, result_code::verification_failed);
  EXPECT_EQ(unsigned_admission.detail, "runtime catalog admission requires a signature verifier");
}

TEST(dapp_instance_manager_runtime, load_refuses_malformed_requests_and_replays_its_answers)
{
  scripted_manager harness;
  load_request     request;
  request.package_id = id(1);
  request.placement  = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  EXPECT_EQ(harness.manager.load(request).code, result_code::invalid_request);

  request.transaction_id                = id(20);
  request.expected_inventory_generation = 1000;
  EXPECT_EQ(harness.manager.load(request).code, result_code::conflict);
  // A transaction identifier reused for another request is refused; the same request replays the answer.
  request.expected_inventory_generation = std::nullopt;
  EXPECT_EQ(harness.manager.load(request).code, result_code::transaction_mismatch);
  request.expected_inventory_generation = 1000;
  EXPECT_EQ(harness.manager.load(request).code, result_code::conflict);

  request.transaction_id                = id(21);
  request.expected_inventory_generation = std::nullopt;
  request.package_id                    = id(7);
  EXPECT_EQ(harness.manager.load(request).code, result_code::not_found);

  request.transaction_id = id(22);
  request.package_id     = id(1);
  request.placement      = static_cast<ocudu_dapp_placement_v1>(0);
  EXPECT_EQ(harness.manager.load(request).code, result_code::invalid_request);

  // A process has no in-process creation arguments.
  int create_args        = 0;
  request.transaction_id = id(23);
  request.placement      = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  request.create_args    = &create_args;
  EXPECT_EQ(harness.manager.load(request).code, result_code::invalid_request);

  // The package offers no in-process placement.
  request.transaction_id = id(24);
  request.placement      = OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1;
  request.create_args    = nullptr;
  EXPECT_EQ(harness.manager.load(request).code, result_code::incompatible);

  request.transaction_id = id(25);
  request.placement      = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  request.dry_run        = true;
  EXPECT_EQ(harness.manager.load(request).code, result_code::dry_run_ok);
  EXPECT_TRUE(harness.scripts.empty());
  EXPECT_TRUE(harness.manager.inventory().instances.empty());
}

TEST(dapp_instance_manager_runtime, a_process_package_without_a_factory_is_incompatible)
{
  instance_manager manager(DAPP_TEST_CATALOG, host_info(), host_api());
  ASSERT_TRUE(manager.register_package(process_package()));
  load_request request;
  request.transaction_id = id(30);
  request.package_id     = id(1);
  request.placement      = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  EXPECT_EQ(manager.load(request).code, result_code::incompatible);
}

TEST(dapp_instance_manager_runtime, a_failing_process_factory_loads_no_instance)
{
  scripted_manager harness;
  harness.throw_bad_alloc = true;
  auto exhausted          = harness.load(40);
  EXPECT_EQ(exhausted.code, result_code::lifecycle_failed);
  EXPECT_EQ(exhausted.detail, "process factory allocation failed");

  harness.throw_bad_alloc = false;
  harness.throw_other     = true;
  auto thrown             = harness.load(41);
  EXPECT_EQ(thrown.code, result_code::lifecycle_failed);
  EXPECT_EQ(thrown.detail, "process factory threw");

  harness.throw_other   = false;
  harness.create_status = OCUDU_DAPP_RESOURCE_V1;
  auto refused          = harness.load(42);
  EXPECT_EQ(refused.code, result_code::lifecycle_failed);
  EXPECT_EQ(refused.detail, "scripted create failure");
  EXPECT_TRUE(harness.manager.inventory().instances.empty());
}

TEST(dapp_instance_manager_runtime, process_bindings_must_cover_every_interface_and_bind_one)
{
  scripted_manager harness;
  // Two interfaces, one of them optional: an empty binding list is not completed by the manager.
  auto implicit = harness.load(50);
  EXPECT_EQ(implicit.code, result_code::lifecycle_failed);
  EXPECT_EQ(implicit.detail, "process factory returned incomplete binding state");

  harness.bindings = {binding_state::bound};
  EXPECT_EQ(harness.load(51).detail, "process factory returned incomplete binding state");

  // A required interface must be bound; unbound is never a valid answer.
  harness.bindings = {binding_state::unavailable, binding_state::bound};
  EXPECT_EQ(harness.load(52).detail, "process factory returned invalid binding state");
  harness.bindings = {binding_state::bound, binding_state::unbound};
  EXPECT_EQ(harness.load(53).detail, "process factory returned invalid binding state");
  EXPECT_TRUE(harness.manager.inventory().instances.empty());

  harness.bindings = {binding_state::bound, binding_state::unavailable};
  auto loaded      = harness.load(54);
  ASSERT_TRUE(loaded) << loaded.detail;
  ASSERT_TRUE(loaded.instance_id);
  const auto instance_id = *loaded.instance_id;
  ASSERT_TRUE(harness.control(instance_id, 55, lifecycle_action::prepare));
  ASSERT_TRUE(harness.control(instance_id, 56, lifecycle_action::arm));
  ASSERT_TRUE(harness.control(instance_id, 57, lifecycle_action::enter_shadow));
  ASSERT_TRUE(harness.control(instance_id, 58, lifecycle_action::activate));
  // The active record carries the binding of each interface; a deactivate unbinds them all.
  auto active = harness.manager.instance(instance_id);
  ASSERT_TRUE(active);
  ASSERT_EQ(active->interfaces.size(), 2U);
  EXPECT_EQ(active->interfaces[0].state, binding_state::bound);
  EXPECT_EQ(active->interfaces[1].state, binding_state::unavailable);
  ASSERT_TRUE(harness.control(instance_id, 59, lifecycle_action::deactivate));
  auto inactive = harness.manager.instance(instance_id);
  ASSERT_TRUE(inactive);
  EXPECT_EQ(inactive->interfaces[0].state, binding_state::unbound);
  EXPECT_EQ(inactive->interfaces[1].state, binding_state::unbound);
}

TEST(dapp_instance_manager_runtime, a_process_with_only_optional_interfaces_must_bind_one)
{
  instance_manager manager(DAPP_TEST_CATALOG, host_info(), host_api());
  auto             package = process_package();
  for (auto& interface : package.interfaces) {
    interface.requirement = binding_requirement::optional;
  }
  ASSERT_TRUE(manager.register_package(package));
  ASSERT_TRUE(manager.register_process_factory(
      id(1), [](std::unique_ptr<approved_artifact>, backend) -> process_runtime_create_result {
        return {{OCUDU_DAPP_OK_V1, OCUDU_DAPP_STATE_LOADED_V1, {}},
                std::make_unique<scripted_runtime>(std::make_shared<runtime_script>()),
                {binding_state::unavailable, binding_state::unavailable}};
      }));
  load_request request;
  request.transaction_id = id(60);
  request.package_id     = id(1);
  request.placement      = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  auto loaded            = manager.load(request);
  EXPECT_EQ(loaded.code, result_code::lifecycle_failed);
  EXPECT_EQ(loaded.detail, "process factory resolved no callable interface");
}

TEST(dapp_instance_manager_runtime, control_refuses_bad_requests_and_illegal_transitions)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(70);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto&      script      = *harness.scripts.front();

  lifecycle_request bad_timeout;
  bad_timeout.transaction_id = id(71);
  bad_timeout.instance_id    = instance_id;
  bad_timeout.timeout_us     = 3'600'000'001ULL;
  EXPECT_EQ(harness.manager.control(bad_timeout).code, result_code::invalid_request);
  EXPECT_EQ(harness.control(id(99), 72, lifecycle_action::prepare).code, result_code::not_found);

  // Activate is illegal from loaded; the refusal names the generation and state, and calls nothing.
  auto illegal = harness.control(instance_id, 73, lifecycle_action::activate);
  EXPECT_EQ(illegal.code, result_code::lifecycle_failed);
  EXPECT_EQ(illegal.detail, "action is illegal in current state");
  EXPECT_EQ(illegal.state, OCUDU_DAPP_STATE_LOADED_V1);
  EXPECT_EQ(illegal.instance_generation, 1U);
  EXPECT_EQ(script.lifecycle_calls, 0U);
  EXPECT_EQ(harness.control(instance_id, 74, lifecycle_action::retry_quiescence).code, result_code::lifecycle_failed);

  // A dry run validates without calling the runtime or advancing the generation.
  auto dry = harness.control(instance_id, 75, lifecycle_action::prepare, 1, true);
  EXPECT_EQ(dry.code, result_code::dry_run_ok);
  EXPECT_EQ(dry.instance_generation, 1U);
  EXPECT_EQ(script.lifecycle_calls, 0U);

  // The breaker probe reaches the runtime in any loaded state and advances the generation once.
  auto probed = harness.control(instance_id, 76, lifecycle_action::breaker_probe, 1);
  ASSERT_TRUE(probed) << probed.detail;
  EXPECT_EQ(script.reset_breaker_calls, 1U);
  EXPECT_EQ(probed.instance_generation, 2U);

  // A failing lifecycle step records its error and still advances the generation.
  script.lifecycle_status = OCUDU_DAPP_DEVICE_ERROR_V1;
  auto failed             = harness.control(instance_id, 77, lifecycle_action::prepare, 2);
  EXPECT_EQ(failed.code, result_code::lifecycle_failed);
  EXPECT_EQ(failed.state, OCUDU_DAPP_STATE_ERROR_V1);
  EXPECT_EQ(failed.instance_generation, 3U);
  auto record = harness.manager.instance(instance_id);
  ASSERT_TRUE(record);
  EXPECT_EQ(record->last_error, "scripted lifecycle failure");
}

TEST(dapp_instance_manager_runtime, a_resident_quarantine_is_retried_through_the_runtime)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(80);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  auto& script = *harness.scripts.front();
  script.state = OCUDU_DAPP_STATE_QUARANTINED_RESIDENT_V1;
  // The state change itself advances the generation when the manager next looks.
  EXPECT_EQ(harness.generation(*loaded.instance_id), 2U);
  auto retried = harness.control(*loaded.instance_id, 81, lifecycle_action::retry_quiescence, 2);
  ASSERT_TRUE(retried) << retried.detail;
  EXPECT_EQ(script.retry_quiescence_calls, 1U);
  EXPECT_EQ(retried.state, OCUDU_DAPP_STATE_INACTIVE_V1);
  EXPECT_TRUE(harness.control(*loaded.instance_id, 82, lifecycle_action::unload, retried.instance_generation));
}

TEST(dapp_instance_manager_runtime, data_path_fallbacks_leave_the_instance_generation_alone)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(90);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto&      script      = *harness.scripts.front();

  const uint64_t inventory_before = harness.manager.inventory().generation;
  script.raise(incident_action::invocation_fallback, incident_phase::invoke);
  script.raise(incident_action::invocation_fallback, incident_phase::completion);
  script.raise(incident_action::invocation_fallback, incident_phase::report);
  script.raise(incident_action::observed, incident_phase::configure);
  EXPECT_EQ(harness.manager.drain_incidents(), 4U);
  EXPECT_EQ(harness.generation(instance_id), 1U);
  // The incidents stay in the history and change the inventory.
  EXPECT_EQ(harness.manager.incidents().size(), 4U);
  EXPECT_GT(harness.manager.inventory().generation, inventory_before);
  // A mutation that names the generation it read lands.
  EXPECT_TRUE(harness.control(instance_id, 91, lifecycle_action::prepare, 1));
}

TEST(dapp_instance_manager_runtime, a_breaker_that_opened_advances_the_generation_whatever_follows_it)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(100);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto&      script      = *harness.scripts.front();

  // The breaker opens and a later fallback of the data path is drained in the same refresh.
  script.raise(incident_action::breaker_opened, incident_phase::invoke, incident_cause::invalid_output);
  script.raise(incident_action::invocation_fallback, incident_phase::invoke, incident_cause::deadline_miss);
  harness.manager.drain_incidents();
  EXPECT_EQ(harness.generation(instance_id), 2U);
  EXPECT_EQ(script.identity_generation, 2U);

  // A fallback first, then the breaker.
  script.raise(incident_action::invocation_fallback, incident_phase::report, incident_cause::invalid_output);
  script.raise(incident_action::breaker_opened, incident_phase::invoke, incident_cause::device_error);
  harness.manager.drain_incidents();
  EXPECT_EQ(harness.generation(instance_id), 3U);

  // Only fallbacks of the data path: no change.
  script.raise(incident_action::invocation_fallback, incident_phase::invoke);
  harness.manager.drain_incidents();
  EXPECT_EQ(harness.generation(instance_id), 3U);
}

TEST(dapp_instance_manager_runtime, a_failed_management_call_advances_the_generation)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(110);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto&      script      = *harness.scripts.front();

  // A guarded management call labels its failure as an invocation fallback of a management phase.
  uint64_t expected = 1;
  for (auto phase : {incident_phase::configure, incident_phase::prepare, incident_phase::stop, incident_phase::query}) {
    script.raise(incident_action::invocation_fallback, phase);
    harness.manager.drain_incidents();
    EXPECT_EQ(harness.generation(instance_id), ++expected);
  }
  // Every other action counts as well.
  script.raise(incident_action::quarantined, incident_phase::quiesce, incident_cause::quiescence_timeout);
  harness.manager.drain_incidents();
  EXPECT_EQ(harness.generation(instance_id), ++expected);

  // A mutation that names an older generation is refused with the current one.
  auto stale = harness.control(instance_id, 111, lifecycle_action::prepare, 1);
  EXPECT_EQ(stale.code, result_code::conflict);
  EXPECT_EQ(stale.instance_generation, expected);
}

TEST(dapp_instance_manager_runtime, config_queries_bound_what_the_runtime_returns)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(120);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto&      script      = *harness.scripts.front();

  EXPECT_EQ(harness.manager.config_schema(id(99)).code, result_code::not_found);
  script.describe_config_reply = reply_mode::no_description;
  auto schema                  = harness.manager.config_schema(instance_id);
  ASSERT_TRUE(schema) << schema.detail;
  ASSERT_EQ(schema.value.size(), 1U);
  EXPECT_EQ(schema.value[0].description, "");
  script.describe_config_reply = reply_mode::malformed;
  EXPECT_EQ(harness.manager.config_schema(instance_id).code, result_code::invalid_request);
  script.describe_config_reply = reply_mode::oversized;
  EXPECT_EQ(harness.manager.config_schema(instance_id).code, result_code::resource_exhausted);
  script.describe_config_reply = reply_mode::shrinks;
  EXPECT_EQ(harness.manager.config_schema(instance_id).code, result_code::conflict);
  script.describe_config_reply = reply_mode::fail;
  EXPECT_EQ(harness.manager.config_schema(instance_id).code, result_code::incompatible);

  EXPECT_EQ(harness.manager.config(id(99)).code, result_code::not_found);
  auto snapshot = harness.manager.config(instance_id);
  ASSERT_TRUE(snapshot) << snapshot.detail;
  ASSERT_EQ(snapshot.value.entries.size(), 1U);
  EXPECT_EQ(snapshot.value.entries[0].key, "threshold");
  script.get_config_reply = reply_mode::fail;
  EXPECT_EQ(harness.manager.config(instance_id).code, result_code::incompatible);
  script.get_config_reply = reply_mode::oversized;
  EXPECT_EQ(harness.manager.config(instance_id).code, result_code::resource_exhausted);
  script.get_config_reply = reply_mode::changes_generation;
  auto torn               = harness.manager.config(instance_id);
  EXPECT_EQ(torn.code, result_code::conflict);
  EXPECT_EQ(torn.detail, "config changed during snapshot");
  script.get_config_reply = reply_mode::malformed;
  EXPECT_EQ(harness.manager.config(instance_id).code, result_code::invalid_request);
}

TEST(dapp_instance_manager_runtime, metric_queries_add_the_module_metrics_to_the_host_ones)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(130);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto&      script      = *harness.scripts.front();

  EXPECT_EQ(harness.manager.metric_schema(id(99)).code, result_code::not_found);
  EXPECT_EQ(harness.manager.metrics(id(99)).code, result_code::not_found);

  // Without the metrics capability the host metrics are the whole answer.
  harness.capabilities = 0;
  auto host_load       = harness.load(131);
  ASSERT_TRUE(host_load && host_load.instance_id) << host_load.detail;
  auto host_schema  = harness.manager.metric_schema(*host_load.instance_id);
  auto host_samples = harness.manager.metrics(*host_load.instance_id);
  ASSERT_TRUE(host_schema && host_samples);
  EXPECT_FALSE(host_schema.value.empty());

  auto schema  = harness.manager.metric_schema(instance_id);
  auto samples = harness.manager.metrics(instance_id);
  ASSERT_TRUE(schema) << schema.detail;
  ASSERT_TRUE(samples) << samples.detail;
  ASSERT_EQ(schema.value.size(), host_schema.value.size() + 1);
  ASSERT_EQ(samples.value.size(), host_samples.value.size() + 1);
  EXPECT_EQ(schema.value.back().name, "vendor.detections");
  EXPECT_EQ(schema.value.back().unit, "");
  EXPECT_EQ(samples.value.back().name, "vendor.detections");
  EXPECT_EQ(samples.value.back().monotonic_timestamp_ns, 5U);

  script.describe_metrics_reply = reply_mode::malformed;
  EXPECT_EQ(harness.manager.metric_schema(instance_id).code, result_code::invalid_request);
  script.describe_metrics_reply = reply_mode::fail;
  EXPECT_EQ(harness.manager.metric_schema(instance_id).code, result_code::incompatible);
  script.read_metrics_reply = reply_mode::malformed;
  EXPECT_EQ(harness.manager.metrics(instance_id).code, result_code::invalid_request);
  script.read_metrics_reply = reply_mode::fail;
  EXPECT_EQ(harness.manager.metrics(instance_id).code, result_code::incompatible);
}

TEST(dapp_instance_manager_runtime, mutations_refuse_bad_requests_and_stale_generations)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(140);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;

  config_set_request config;
  config.transaction_id             = id(141);
  config.instance_id                = id(99);
  config.expected_config_generation = 1;
  config.entries.push_back({"threshold", uint64_t{4}});
  EXPECT_EQ(harness.manager.set_config(config).code, result_code::not_found);

  config.transaction_id               = id(142);
  config.instance_id                  = instance_id;
  config.expected_instance_generation = 5;
  auto stale                          = harness.manager.set_config(config);
  EXPECT_EQ(stale.code, result_code::conflict);
  EXPECT_EQ(stale.instance_generation, 1U);

  config.transaction_id               = id(143);
  config.expected_instance_generation = std::nullopt;
  config.entries                      = {{"", uint64_t{4}}};
  EXPECT_EQ(harness.manager.set_config(config).detail, "invalid config entry");
  config.transaction_id = id(144);
  config.entries        = {{"label", std::string(5000, 'x')}};
  EXPECT_EQ(harness.manager.set_config(config).detail, "invalid config entry");
  config.transaction_id = id(145);
  config.entries        = {{std::string(129, 'k'), uint64_t{4}}};
  EXPECT_EQ(harness.manager.set_config(config).detail, "invalid config entry");
  // Boundaries just outside the defined ones, still inside the range the enumeration can hold.
  config.transaction_id = id(146);
  config.boundary       = static_cast<ocudu_dapp_config_boundary_v1>(0);
  EXPECT_EQ(harness.manager.set_config(config).detail, "invalid config request");
  config.transaction_id = id(148);
  config.boundary       = static_cast<ocudu_dapp_config_boundary_v1>(5);
  EXPECT_EQ(harness.manager.set_config(config).detail, "invalid config request");

  // A dry run reaches the runtime but leaves the generations as they are.
  config.transaction_id = id(147);
  config.boundary       = OCUDU_DAPP_CONFIG_BOUNDARY_IMMEDIATE_V1;
  config.entries        = {{"threshold", uint64_t{4}}};
  config.dry_run        = true;
  auto dry              = harness.manager.set_config(config);
  EXPECT_EQ(dry.code, result_code::dry_run_ok);
  EXPECT_EQ(dry.instance_generation, 1U);
  EXPECT_EQ(dry.resource_generation, 1U);

  model_request model;
  model.transaction_id            = id(150);
  model.instance_id               = id(99);
  model.expected_model_generation = 1;
  model.action                    = OCUDU_DAPP_MODEL_ACTIVATE_V1;
  model.model_id                  = "model";
  EXPECT_EQ(harness.manager.manage_model(model).code, result_code::not_found);
  EXPECT_EQ(harness.manager.manage_model(model).code, result_code::not_found);
  model.transaction_id = id(151);
  model.model_id       = "";
  EXPECT_EQ(harness.manager.manage_model(model).code, result_code::invalid_request);
  model.transaction_id               = id(152);
  model.model_id                     = "model";
  model.instance_id                  = instance_id;
  model.expected_instance_generation = 9;
  EXPECT_EQ(harness.manager.manage_model(model).code, result_code::conflict);
  model.transaction_id               = id(153);
  model.expected_instance_generation = 1;
  model.dry_run                      = true;
  auto dry_model                     = harness.manager.manage_model(model);
  EXPECT_EQ(dry_model.code, result_code::dry_run_ok);
  EXPECT_EQ(dry_model.instance_generation, 1U);
}

TEST(dapp_instance_manager_runtime, an_unloaded_instance_answers_no_management_query)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  auto loaded      = harness.load(160);
  ASSERT_TRUE(loaded && loaded.instance_id) << loaded.detail;
  const auto instance_id = *loaded.instance_id;
  auto       unloaded    = harness.control(instance_id, 161, lifecycle_action::unload, 1);
  ASSERT_TRUE(unloaded) << unloaded.detail;
  EXPECT_EQ(unloaded.state, OCUDU_DAPP_STATE_UNLOADED_V1);

  EXPECT_EQ(harness.manager.config_schema(instance_id).code, result_code::incompatible);
  EXPECT_EQ(harness.manager.config(instance_id).code, result_code::incompatible);
  EXPECT_EQ(harness.manager.metric_schema(instance_id).code, result_code::incompatible);
  EXPECT_EQ(harness.manager.metrics(instance_id).code, result_code::incompatible);
  config_set_request config;
  config.transaction_id             = id(162);
  config.instance_id                = instance_id;
  config.expected_config_generation = 1;
  EXPECT_EQ(harness.manager.set_config(config).code, result_code::incompatible);
  model_request model;
  model.transaction_id            = id(163);
  model.instance_id               = instance_id;
  model.expected_model_generation = 1;
  model.action                    = OCUDU_DAPP_MODEL_ACTIVATE_V1;
  model.model_id                  = "model";
  EXPECT_EQ(harness.manager.manage_model(model).code, result_code::incompatible);
  EXPECT_EQ(harness.control(instance_id, 164, lifecycle_action::breaker_probe).code, result_code::lifecycle_failed);
}

TEST(dapp_instance_manager_runtime, the_transaction_history_forgets_its_oldest_answer)
{
  scripted_manager harness(2);
  load_request     request;
  request.package_id = id(1);
  request.placement  = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
  request.dry_run    = true;
  for (uint64_t transaction = 170; transaction != 173; ++transaction) {
    request.transaction_id = id(transaction);
    EXPECT_EQ(harness.manager.load(request).code, result_code::dry_run_ok);
  }
  // The first transaction was evicted: another request under it runs instead of being refused as a reuse.
  request.transaction_id = id(170);
  request.dry_run        = false;
  harness.bindings       = {binding_state::bound, binding_state::bound};
  EXPECT_EQ(harness.manager.load(request).code, result_code::ok);
  // The newest transaction is still remembered.
  request.transaction_id = id(172);
  EXPECT_EQ(harness.manager.load(request).code, result_code::transaction_mismatch);
}

TEST(dapp_instance_manager_runtime, the_host_incident_source_is_registered_once_and_contained)
{
  scripted_manager harness;
  EXPECT_FALSE(harness.manager.set_host_incident_drain({}));
  bool throw_from_drain = false;
  ASSERT_TRUE(harness.manager.set_host_incident_drain([&throw_from_drain](incident_store& store) -> std::size_t {
    if (throw_from_drain) {
      throw std::runtime_error("host incident source failure");
    }
    incident_record record{};
    record.incident_id = 1000;
    store.ingest(record);
    return 1;
  }));
  EXPECT_FALSE(harness.manager.set_host_incident_drain([](incident_store&) -> std::size_t { return 0; }));
  EXPECT_EQ(harness.manager.drain_incidents(), 1U);
  EXPECT_TRUE(harness.manager.incidents().get(1000));
  throw_from_drain = true;
  EXPECT_EQ(harness.manager.drain_incidents(), 0U);
}

TEST(dapp_instance_manager_runtime, the_inventory_lists_instances_in_identifier_order)
{
  scripted_manager harness;
  harness.bindings = {binding_state::bound, binding_state::bound};
  for (uint64_t transaction = 180; transaction != 184; ++transaction) {
    ASSERT_TRUE(harness.load(transaction));
  }
  auto inventory = harness.manager.inventory();
  ASSERT_EQ(inventory.instances.size(), 4U);
  ASSERT_EQ(inventory.packages.size(), 1U);
  for (std::size_t index = 1; index != inventory.instances.size(); ++index) {
    EXPECT_LT(inventory.instances[index - 1].instance_id.bytes, inventory.instances[index].instance_id.bytes);
  }
  EXPECT_TRUE(harness.manager.package(id(1)));
  EXPECT_FALSE(harness.manager.package(id(2)));
  EXPECT_FALSE(harness.manager.instance(id(2)));
}
