// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Tests of the E3 management service on its own: the checks of the requests, the RAN controls that it hands
/// to the host, and the services that a host may lack.

#include "ocudu/dapp/e3/embedded_agent.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/dapp/runtime/pusch_route_table.h"
#include <gtest/gtest.h>
#include <limits>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::management;

namespace {

identifier test_id(uint8_t value)
{
  identifier result;
  result.bytes[15] = value;
  return result;
}

std::unique_ptr<instance_manager> make_manager()
{
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  return std::make_unique<instance_manager>(DAPP_TEST_CATALOG, host, api, 32);
}

/// Host side of the RAN controls that records the requests and accepts them as told.
class recording_ran_control final : public ran_control_handler
{
public:
  bool request_ue_release(uint16_t serving_pci, uint16_t rnti) noexcept override
  {
    calls.push_back("release " + std::to_string(serving_pci) + " " + std::to_string(rnti));
    return accept;
  }
  bool request_handover(uint16_t serving_pci, uint16_t rnti, uint16_t target_pci) noexcept override
  {
    calls.push_back("handover " + std::to_string(serving_pci) + " " + std::to_string(rnti) + " " +
                    std::to_string(target_pci));
    return accept;
  }
  bool set_tx_gain(uint8_t port_id, double gain_db) noexcept override
  {
    calls.push_back("tx " + std::to_string(port_id) + " " + std::to_string(static_cast<int>(gain_db)));
    return accept;
  }
  bool set_rx_gain(uint8_t port_id, double gain_db) noexcept override
  {
    calls.push_back("rx " + std::to_string(port_id) + " " + std::to_string(static_cast<int>(gain_db)));
    return accept;
  }
  std::vector<cell_descriptor> cells() const noexcept override
  {
    cell_descriptor cell;
    cell.cell_id = 0;
    cell.pci     = 1;
    cell.plmn    = "00101";
    return {cell};
  }
  ran_control_capabilities capabilities() const noexcept override { return caps; }

  ran_control_capabilities caps{true, true, true, true};
  bool                     accept = true;
  std::vector<std::string> calls;
};

class management_service_test : public ::testing::Test
{
protected:
  management_service_test() : manager(make_manager()), agent(*manager, 8, 32) {}

  template <typename Request>
  static Request with_transaction(Request request, uint8_t transaction = 1)
  {
    request.header.transaction_id = test_id(transaction);
    return request;
  }

  static ran_control release(uint16_t pci, uint16_t rnti)
  {
    ran_control control;
    control.header.transaction_id = test_id(9);
    control.action                = ran_control_action::release_ue_to_idle;
    control.serving_pci           = pci;
    control.rnti                  = rnti;
    return control;
  }

  static ran_control gain(ran_control_action action, std::optional<double> gain_db, std::optional<uint8_t> port = {})
  {
    ran_control control;
    control.header.transaction_id = test_id(9);
    control.action                = action;
    control.gain_db               = gain_db;
    control.port_id               = port;
    return control;
  }

  std::unique_ptr<instance_manager>      manager;
  embedded_agent                         agent;
  std::shared_ptr<recording_ran_control> ran = std::make_shared<recording_ran_control>();
};

} // namespace

TEST_F(management_service_test, a_request_without_transaction_is_refused)
{
  management_service  service(agent);
  management_response response = service.handle(inventory_query{});
  EXPECT_EQ(response.code, result_code::invalid_request);
  EXPECT_EQ(response.error_text, "transaction ID is required");
}

TEST_F(management_service_test, queries_with_header_fields_they_do_not_take_are_refused_with_their_transaction)
{
  management_service service(agent);

  inventory_query inventory    = with_transaction(inventory_query{}, 3);
  inventory.header.dry_run     = true;
  management_response response = service.handle(inventory);
  EXPECT_EQ(response.code, result_code::invalid_request);
  EXPECT_EQ(response.transaction_id, test_id(3));

  health_query health       = with_transaction(health_query{});
  health.header.instance_id = test_id(5);
  EXPECT_EQ(service.handle(health).code, result_code::invalid_request);

  job_query jobs                            = with_transaction(job_query{});
  jobs.header.expected_inventory_generation = 1;
  EXPECT_EQ(service.handle(jobs).code, result_code::invalid_request);

  config_query config = with_transaction(config_query{});
  EXPECT_EQ(service.handle(config).code, result_code::invalid_request) << "a config query requires an instance";

  metric_query metric = with_transaction(metric_query{});
  EXPECT_EQ(service.handle(metric).code, result_code::invalid_request) << "a metric query requires an instance";

  cell_info_query cells                     = with_transaction(cell_info_query{});
  cells.header.expected_instance_generation = 2;
  EXPECT_EQ(service.handle(cells).code, result_code::invalid_request);
}

TEST_F(management_service_test, job_queries_name_a_job_only_when_they_act_on_one)
{
  management_service service(agent);

  job_query list = with_transaction(job_query{});
  list.job_id    = test_id(7);
  EXPECT_EQ(service.handle(list).code, result_code::invalid_request);

  job_query get = with_transaction(job_query{});
  get.action    = job_query_action::get;
  EXPECT_EQ(service.handle(get).code, result_code::invalid_request);
  get.job_id = test_id(7);
  EXPECT_EQ(service.handle(get).code, result_code::not_found);

  list.job_id                  = std::nullopt;
  management_response response = service.handle(list);
  ASSERT_EQ(response.code, result_code::ok);
  ASSERT_TRUE(std::holds_alternative<job_result>(response.payload));
  EXPECT_TRUE(std::get<job_result>(response.payload).jobs.empty());
}

TEST_F(management_service_test, incident_queries_are_bounded_and_a_clear_takes_only_the_acknowledged_incident)
{
  management_service service(agent);

  incident_query none  = with_transaction(incident_query{});
  none.maximum_records = 0;
  EXPECT_EQ(service.handle(none).code, result_code::invalid_request);
  incident_query too_many  = with_transaction(incident_query{});
  too_many.maximum_records = 1025;
  EXPECT_EQ(service.handle(too_many).code, result_code::invalid_request);

  incident_query clear = with_transaction(incident_query{});
  clear.action         = incident_query_action::clear_through;
  EXPECT_EQ(service.handle(clear).code, result_code::invalid_request);
  clear.after_incident_id  = 4;
  clear.header.instance_id = test_id(2);
  EXPECT_EQ(service.handle(clear).code, result_code::invalid_request);
  clear.header.instance_id     = std::nullopt;
  management_response response = service.handle(clear);
  ASSERT_EQ(response.code, result_code::ok);
  ASSERT_TRUE(std::holds_alternative<incident_result>(response.payload));
  ASSERT_TRUE(std::get<incident_result>(response.payload).cleared_count.has_value());
  EXPECT_EQ(*std::get<incident_result>(response.payload).cleared_count, 0U);

  incident_query list     = with_transaction(incident_query{});
  list.header.instance_id = test_id(2);
  response                = service.handle(list);
  ASSERT_EQ(response.code, result_code::ok);
  EXPECT_TRUE(std::get<incident_result>(response.payload).incidents.empty());
}

TEST_F(management_service_test, lifecycle_requests_take_the_fields_of_their_action_only)
{
  management_service service(agent);

  // A load without package, placement and backend.
  lifecycle_control load = with_transaction(lifecycle_control{});
  load.action            = e3::lifecycle_action::load;
  EXPECT_EQ(service.handle(load).code, result_code::invalid_request);

  // An action on an instance that names no instance, or that carries the fields of a load.
  lifecycle_control activate = with_transaction(lifecycle_control{});
  activate.action            = e3::lifecycle_action::activate;
  EXPECT_EQ(service.handle(activate).code, result_code::invalid_request);
  activate.header.instance_id = test_id(4);
  activate.package_id         = test_id(5);
  EXPECT_EQ(service.handle(activate).code, result_code::invalid_request);

  catalog_admit admit = with_transaction(catalog_admit{});
  EXPECT_EQ(service.handle(admit).code, result_code::invalid_request) << "an admission requires a package";

  config_set set = with_transaction(config_set{});
  EXPECT_EQ(service.handle(set).code, result_code::invalid_request) << "a config update requires an instance";

  model_control model      = with_transaction(model_control{});
  model.header.instance_id = test_id(4);
  EXPECT_EQ(service.handle(model).code, result_code::invalid_request) << "a model control requires a model";
}

TEST_F(management_service_test, portable_data_requests_are_incompatible_without_the_portable_data_profile)
{
  management_service service(agent);

  data_subscription_control subscriptions = with_transaction(data_subscription_control{});
  management_response       response      = service.handle(subscriptions);
  EXPECT_EQ(response.code, result_code::incompatible);
  EXPECT_EQ(response.error_text, "portable E3 data profile is unavailable");

  data_poll_query poll = with_transaction(data_poll_query{});
  poll.subscription_id = test_id(1);
  EXPECT_EQ(service.handle(poll).code, result_code::incompatible);
}

TEST_F(management_service_test, cell_info_lists_the_cells_and_capabilities_of_the_host)
{
  management_service  without_host(agent);
  management_response response = without_host.handle(with_transaction(cell_info_query{}));
  ASSERT_EQ(response.code, result_code::ok);
  ASSERT_TRUE(std::holds_alternative<cell_info_result>(response.payload));
  EXPECT_TRUE(std::get<cell_info_result>(response.payload).cells.empty());
  EXPECT_FALSE(std::get<cell_info_result>(response.payload).capabilities.ue_release);

  ran->caps = {true, false, true, false};
  management_service with_host(agent, {}, {}, ran);
  response = with_host.handle(with_transaction(cell_info_query{}));
  ASSERT_EQ(response.code, result_code::ok);
  const auto& info = std::get<cell_info_result>(response.payload);
  ASSERT_EQ(info.cells.size(), 1U);
  EXPECT_EQ(info.cells[0].pci, 1U);
  EXPECT_TRUE(info.capabilities.ue_release);
  EXPECT_FALSE(info.capabilities.handover);
  EXPECT_TRUE(info.capabilities.tx_gain);
}

TEST_F(management_service_test, ran_controls_that_are_malformed_are_refused_before_they_reach_the_host)
{
  management_service service(agent, {}, {}, ran);

  // A serving PCI outside 0..1007.
  EXPECT_EQ(service.handle(release(1008, 0x4601)).code, result_code::invalid_request);
  // A UE action without RNTI.
  EXPECT_EQ(service.handle(release(1, 0)).code, result_code::invalid_request);
  // An action that this version does not know.
  ran_control unknown = release(1, 0x4601);
  unknown.action      = static_cast<ran_control_action>(9);
  EXPECT_EQ(service.handle(unknown).code, result_code::invalid_request);
  // A request for an instance.
  ran_control for_instance        = release(1, 0x4601);
  for_instance.header.instance_id = test_id(3);
  EXPECT_EQ(service.handle(for_instance).code, result_code::invalid_request);

  // A handover without target, to the serving cell, or to an invalid PCI.
  ran_control handover = release(1, 0x4601);
  handover.action      = ran_control_action::handover_ue;
  EXPECT_EQ(service.handle(handover).code, result_code::invalid_request);
  handover.target_pci = 1;
  EXPECT_EQ(service.handle(handover).code, result_code::invalid_request);
  handover.target_pci = 1008;
  EXPECT_EQ(service.handle(handover).code, result_code::invalid_request);

  // A gain without value, not finite, or outside -30..90 dB.
  EXPECT_EQ(service.handle(gain(ran_control_action::set_tx_gain, std::nullopt)).code, result_code::invalid_request);
  EXPECT_EQ(service.handle(gain(ran_control_action::set_rx_gain, std::numeric_limits<double>::quiet_NaN())).code,
            result_code::invalid_request);
  EXPECT_EQ(service.handle(gain(ran_control_action::set_tx_gain, -30.5)).code, result_code::invalid_request);
  EXPECT_EQ(service.handle(gain(ran_control_action::set_rx_gain, 90.5)).code, result_code::invalid_request);

  EXPECT_TRUE(ran->calls.empty());
}

TEST_F(management_service_test, ran_controls_need_the_authority_and_the_capability_of_the_host)
{
  management_service without_host(agent);
  EXPECT_EQ(without_host.handle(release(1, 0x4601)).code, result_code::incompatible);

  ran->caps = {false, false, false, false};
  management_service  service(agent, {}, {}, ran);
  management_response response = service.handle(release(1, 0x4601));
  EXPECT_EQ(response.code, result_code::incompatible);
  EXPECT_EQ(response.error_text, "UE release is not available on this host");
  ran_control handover = release(1, 0x4601);
  handover.action      = ran_control_action::handover_ue;
  handover.target_pci  = 2;
  EXPECT_EQ(service.handle(handover).error_text, "UE handover is not available on this host");
  EXPECT_EQ(service.handle(gain(ran_control_action::set_tx_gain, 10.0)).error_text,
            "TX gain change is not available on this host");
  EXPECT_EQ(service.handle(gain(ran_control_action::set_rx_gain, 10.0)).error_text,
            "RX gain change is not available on this host");
  EXPECT_TRUE(ran->calls.empty());
}

TEST_F(management_service_test, a_dry_run_ran_control_is_checked_and_not_applied)
{
  management_service service(agent, {}, {}, ran);
  ran_control        control   = release(1, 0x4601);
  control.header.dry_run       = true;
  management_response response = service.handle(control);
  EXPECT_EQ(response.code, result_code::dry_run_ok);
  ASSERT_TRUE(response.result.has_value());
  EXPECT_EQ(response.result->code, result_code::dry_run_ok);
  EXPECT_EQ(response.transaction_id, test_id(9));
  EXPECT_TRUE(ran->calls.empty());
}

TEST_F(management_service_test, ran_controls_reach_the_host_with_their_parameters)
{
  management_service service(agent, {}, {}, ran);

  EXPECT_EQ(service.handle(release(17, 0x4601)).code, result_code::accepted);
  ran_control handover = release(17, 0x4602);
  handover.action      = ran_control_action::handover_ue;
  handover.target_pci  = 18;
  EXPECT_EQ(service.handle(handover).code, result_code::accepted);
  management_response tx = service.handle(gain(ran_control_action::set_tx_gain, -30.0, 2));
  EXPECT_EQ(tx.code, result_code::accepted);
  ASSERT_TRUE(tx.result.has_value());
  EXPECT_EQ(tx.result->detail, "TX gain change applied on the radio unit");
  // Without port, the gain applies to port 0.
  EXPECT_EQ(service.handle(gain(ran_control_action::set_rx_gain, 90.0)).code, result_code::accepted);

  EXPECT_EQ(ran->calls, (std::vector<std::string>{"release 17 17921", "handover 17 17922 18", "tx 2 -30", "rx 0 90"}));

  // A control that the host rejects.
  ran->accept                  = false;
  management_response rejected = service.handle(release(17, 0x4601));
  EXPECT_EQ(rejected.code, result_code::resource_exhausted);
  EXPECT_EQ(rejected.error_text, "UE release was rejected by the host");
}

TEST_F(management_service_test, pusch_routing_is_incompatible_without_a_route_table_and_checks_its_shape)
{
  management_service without_table(agent);
  EXPECT_EQ(without_table.handle(with_transaction(pusch_routing{})).code, result_code::incompatible);

  auto               routes = std::make_shared<pusch_route_table>(1);
  management_service service(agent, {}, {}, {}, routes);

  pusch_routing       query    = with_transaction(pusch_routing{});
  management_response response = service.handle(query);
  ASSERT_EQ(response.code, result_code::ok);
  ASSERT_TRUE(std::holds_alternative<pusch_route_state>(response.payload));
  EXPECT_TRUE(std::get<pusch_route_state>(response.payload).entries.empty());

  // Only a replacement takes a default; a query takes no entries.
  pusch_routing update  = with_transaction(pusch_routing{});
  update.action         = pusch_routing_action::update;
  update.default_target = pusch_route_target{};
  EXPECT_EQ(service.handle(update).code, result_code::invalid_request);
  query.entries.push_back(pusch_route_entry{0, 0x4601, {}});
  EXPECT_EQ(service.handle(query).code, result_code::invalid_request);

  // A dry run replacement applies nothing.
  pusch_routing replace = with_transaction(pusch_routing{});
  replace.action        = pusch_routing_action::replace;
  replace.entries.push_back(pusch_route_entry{0, 0x4601, {pusch_route_target::kind::conventional, {}}});
  replace.header.dry_run = true;
  response               = service.handle(replace);
  ASSERT_EQ(response.code, result_code::dry_run_ok);
  EXPECT_TRUE(std::get<pusch_route_state>(response.payload).entries.empty());

  replace.header.dry_run = false;
  response               = service.handle(replace);
  ASSERT_EQ(response.code, result_code::ok);
  EXPECT_EQ(std::get<pusch_route_state>(response.payload).entries.size(), 1U);

  pusch_routing clear = with_transaction(pusch_routing{});
  clear.action        = pusch_routing_action::clear;
  response            = service.handle(clear);
  ASSERT_EQ(response.code, result_code::ok);
  EXPECT_TRUE(std::get<pusch_route_state>(response.payload).entries.empty());
}

TEST_F(management_service_test, well_formed_requests_become_jobs_of_the_agent_that_a_job_query_finds)
{
  management_service service(agent);

  // A catalog admission, an action on an instance, a config update and a model control are accepted as jobs.
  catalog_admit admit = with_transaction(catalog_admit{}, 10);
  admit.package_id    = test_id(40);

  lifecycle_control activate  = with_transaction(lifecycle_control{}, 11);
  activate.action             = e3::lifecycle_action::activate;
  activate.header.instance_id = test_id(41);

  config_set set         = with_transaction(config_set{}, 12);
  set.header.instance_id = test_id(41);

  model_control model      = with_transaction(model_control{}, 13);
  model.header.instance_id = test_id(41);
  model.model_id           = "detector";

  std::vector<identifier> jobs;
  for (const management_request& request : std::vector<management_request>{admit, activate, set, model}) {
    management_response response = service.handle(request);
    ASSERT_EQ(response.code, result_code::accepted) << response.error_text;
    ASSERT_TRUE(response.job_id.has_value());
    jobs.push_back(*response.job_id);
  }

  // A job query finds each job by its identifier, and the list holds them all.
  for (const identifier& job : jobs) {
    job_query get                = with_transaction(job_query{}, 20);
    get.action                   = job_query_action::get;
    get.job_id                   = job;
    management_response response = service.handle(get);
    ASSERT_EQ(response.code, result_code::ok) << response.error_text;
    ASSERT_EQ(std::get<job_result>(response.payload).jobs.size(), 1U);
    EXPECT_EQ(std::get<job_result>(response.payload).jobs[0].job_id, job);
  }
  management_response list = service.handle(with_transaction(job_query{}, 21));
  ASSERT_EQ(list.code, result_code::ok);
  EXPECT_EQ(std::get<job_result>(list.payload).jobs.size(), jobs.size());
}

TEST_F(management_service_test, queries_of_an_instance_that_does_not_exist_are_answered_not_found)
{
  management_service service(agent);
  for (query_kind kind : {query_kind::schema, query_kind::effective}) {
    config_query config       = with_transaction(config_query{});
    config.kind               = kind;
    config.header.instance_id = test_id(50);
    EXPECT_EQ(service.handle(config).code, result_code::not_found);

    metric_query metric       = with_transaction(metric_query{});
    metric.kind               = kind;
    metric.header.instance_id = test_id(50);
    EXPECT_EQ(service.handle(metric).code, result_code::not_found);
  }
}
