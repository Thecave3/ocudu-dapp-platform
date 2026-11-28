// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "apps/services/dapp/dapp_service.h"
#include "fixtures/e3_test_peer.h"
#include "fixtures/sctp_support.h"
#include "fixtures/synthetic_slot_cell.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include "ocudu/dapp/e3/e3sm_rc.h"
#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <array>
#include <cstring>
#include <gtest/gtest.h>
#include <set>
#include <unistd.h>

using namespace ocudu;
using namespace ocudu::app_services;
using namespace ocudu::dapp::e3;

namespace {

/// Directory of the local management socket that the portable data store of the service requires.
class temporary_endpoint
{
public:
  temporary_endpoint()
  {
    std::array<char, 64> pattern{};
    std::strcpy(pattern.data(), "/tmp/ocudu-dapp-wiring-XXXXXX");
    if (char* created = ::mkdtemp(pattern.data()); created != nullptr) {
      directory = created;
      path      = directory + "/management.sock";
    }
  }
  ~temporary_endpoint()
  {
    static_cast<void>(::unlink(path.c_str()));
    static_cast<void>(::rmdir(directory.c_str()));
  }

  std::string directory;
  std::string path;
};

dapp_service_config service_config(const temporary_endpoint& local)
{
  dapp_service_config result;
  result.catalog_root                            = DAPP_TEST_CATALOG;
  result.native_preflight_helper                 = DAPP_PREFLIGHT_HELPER;
  result.package_signatures.mode                 = dapp::package_signature_mode::allow_unsigned;
  result.package_signatures.minimum_policy_epoch = 0;
  dapp_service_cell_config cell;
  cell.cell_id                    = 0;
  cell.nof_uplink_producer_shards = 4;
  cell.nof_ul_prbs                = 51;
  cell.nof_dl_prbs                = 51;
  result.cells                    = {cell};
  result.nof_pusch_lanes          = 2;
  result.nof_srs_lanes            = 1;
  result.nof_scheduler_lanes      = 1;
  result.maximum_transactions     = 32;
  result.maximum_queued_jobs      = 8;
  result.maximum_retained_jobs    = 32;
  result.local_e3                 = dapp_local_e3_config{local.path, ::geteuid(), std::chrono::seconds(1)};
  result.portable_e3_data         = dapp_portable_e3_data_config{};
  return result;
}

dapp_e3ap_sctp_config endpoint()
{
  dapp_e3ap_sctp_config config;
  // The kernel chooses the port.
  config.port = 0;
  return config;
}

std::set<uint16_t> functions_of(uint16_t port, bool& radio_time)
{
  e3_test_peer peer(port, e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time});
  auto         setup = peer.setup();
  EXPECT_TRUE(setup);
  std::set<uint16_t> ids;
  if (setup) {
    for (const auto& function : setup->ran_functions) {
      ids.insert(function.ran_function_identifier);
    }
    radio_time = setup->capabilities && setup->capabilities->has(e3ap_capability::radio_time);
  }
  return ids;
}

} // namespace

TEST(dapp_service_e3_wiring, a_service_without_the_endpoint_creates_and_arms_nothing)
{
  temporary_endpoint local;
  auto               created = dapp_service::create(service_config(local));
  ASSERT_TRUE(created) << created.detail;
  EXPECT_FALSE(created.service->has_e3ap_sctp());
  EXPECT_EQ(created.service->e3ap_sctp_port(), 0U);
  for (size_t id = 0; id != seams::nof_seams; ++id) {
    EXPECT_FALSE(seams::armed(static_cast<seams::seam_id>(id))) << id;
  }
}

TEST(dapp_service_e3_wiring, the_endpoint_serves_the_ran_events_by_default_and_the_ran_control_on_request)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  auto               plane = create_slot_control_plane();
  temporary_endpoint local;

  // Defaults: slot timing and function 17, no control function.
  {
    auto config         = service_config(local);
    config.e3ap_sctp    = endpoint();
    config.slot_control = plane;
    auto created        = dapp_service::create(std::move(config));
    ASSERT_TRUE(created) << created.detail;
    ASSERT_NE(created.service->e3ap_sctp_port(), 0U);
    bool radio_time = false;
    // The default role of a dApp leaves out the management function, which needs the operator role.
    EXPECT_EQ(functions_of(created.service->e3ap_sctp_port(), radio_time),
              (std::set<uint16_t>{e3ap_ran_function_telemetry, e3ap_ran_function_isac, e3ap_ran_function_ran_events}));
    EXPECT_TRUE(radio_time);
    // Nothing is armed and no snapshot is written while no dApp subscribes.
    for (size_t id = 0; id != seams::nof_seams; ++id) {
      EXPECT_FALSE(seams::armed(static_cast<seams::seam_id>(id))) << id;
    }
    EXPECT_FALSE(slot_control_plane_impl::from(*plane).cell_impl(to_du_cell_index(0))->snapshot_armed());
    created.service->stop();
  }
  // The bypass of the roles serves every function, the management function included.
  {
    auto config                       = service_config(local);
    config.e3ap_sctp                  = endpoint();
    config.e3ap_sctp->security.bypass = true;
    config.slot_control               = plane;
    auto created                      = dapp_service::create(std::move(config));
    ASSERT_TRUE(created) << created.detail;
    bool radio_time = false;
    EXPECT_EQ(functions_of(created.service->e3ap_sctp_port(), radio_time),
              (std::set<uint16_t>{e3ap_ran_function_telemetry,
                                  e3ap_ran_function_isac,
                                  e3ap_ran_function_management,
                                  e3ap_ran_function_ran_events}));
    created.service->stop();
  }
  // The operator enables the control function: it controls the cells of the DU, with their RB counts.
  {
    auto config                             = service_config(local);
    config.e3ap_sctp                        = endpoint();
    config.e3ap_sctp->rc_control            = true;
    config.e3ap_sctp->rc_minimum_lead_slots = 3;
    config.slot_control                     = plane;
    auto created                            = dapp_service::create(std::move(config));
    ASSERT_TRUE(created) << created.detail;
    e3_test_peer peer(created.service->e3ap_sctp_port(), e3ap_capabilities{e3ap_capability::radio_time});
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    bool found = false;
    for (const auto& function : setup->ran_functions) {
      if (function.ran_function_identifier == e3ap_ran_function_rc) {
        auto data = e3rc_codec::decode_function(function.ran_function_data);
        ASSERT_TRUE(data) << data.detail;
        ASSERT_EQ(data.value->cells.size(), 1U);
        EXPECT_EQ(data.value->cells[0].cell, 0U);
        EXPECT_EQ(data.value->cells[0].nof_prbs, 51U);
        EXPECT_EQ(data.value->cells[0].minimum_lead_slots, 3U);
        found = true;
      }
    }
    EXPECT_TRUE(found);
    created.service->stop();
  }
  // The operator switches the events function off; without a plane there is no slot timing either.
  {
    auto config                  = service_config(local);
    config.e3ap_sctp             = endpoint();
    config.e3ap_sctp->ran_events = false;
    auto created                 = dapp_service::create(std::move(config));
    ASSERT_TRUE(created) << created.detail;
    bool radio_time = true;
    EXPECT_EQ(functions_of(created.service->e3ap_sctp_port(), radio_time),
              (std::set<uint16_t>{e3ap_ran_function_telemetry, e3ap_ran_function_isac}));
    EXPECT_FALSE(radio_time);
    created.service->stop();
  }
  // The sensing function describes the cells of the DU. The operator lets dApps set sensing tasks: the function
  // advertises them with the budget of the configuration. Without the scheduler's plane there is nothing to set.
  {
    auto config                                   = service_config(local);
    config.e3ap_sctp                              = endpoint();
    config.e3ap_sctp->isac_tasks                  = true;
    config.e3ap_sctp->isac_air_lead_slots         = 6;
    config.e3ap_sctp->isac_maximum_muted_permille = 40;
    config.slot_control                           = plane;
    auto created                                  = dapp_service::create(std::move(config));
    ASSERT_TRUE(created) << created.detail;
    e3_test_peer peer(created.service->e3ap_sctp_port(), e3ap_capabilities{e3ap_capability::radio_time});
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    bool found = false;
    for (const auto& function : setup->ran_functions) {
      if (function.ran_function_identifier == e3ap_ran_function_isac) {
        EXPECT_EQ(function.ran_function_name, "E3SM-ISAC");
        EXPECT_EQ(function.control_identifiers,
                  (std::vector<uint16_t>{isac_task_sensing_schedule, isac_task_quiet_window}));
        auto data = isac_codec::decode_function(function.ran_function_data);
        ASSERT_TRUE(data) << data.detail;
        ASSERT_EQ(data.value->cells.size(), 1U);
        EXPECT_EQ(data.value->cells[0].nof_resource_blocks, std::optional<uint16_t>(51));
        // The configuration of the test states no array geometry: the function claims none.
        EXPECT_EQ(data.value->cells[0].array.layout, isac_array_layout::unknown);
        // Six slots for the grants on their way to the air, after the three that the plane asks for since the
        // control function above raised its lead.
        EXPECT_EQ(data.value->cells[0].minimum_lead_slots, std::optional<uint16_t>(9));
        ASSERT_TRUE(data.value->cells[0].budget.has_value());
        EXPECT_EQ(data.value->cells[0].budget->maximum_muted_permille, 40);
        found = true;
      }
    }
    EXPECT_TRUE(found);
    created.service->stop();
  }
  {
    auto without                  = service_config(local);
    without.e3ap_sctp             = endpoint();
    without.e3ap_sctp->isac_tasks = true;
    auto refused                  = dapp_service::create(std::move(without));
    EXPECT_FALSE(refused);
    EXPECT_NE(refused.detail.find("isac_tasks"), std::string::npos) << refused.detail;
  }
  // The control function cannot act without the scheduler's plane.
  {
    auto config                  = service_config(local);
    config.e3ap_sctp             = endpoint();
    config.e3ap_sctp->rc_control = true;
    auto created                 = dapp_service::create(std::move(config));
    EXPECT_FALSE(created);
    EXPECT_NE(created.detail.find("slot control plane"), std::string::npos) << created.detail;
  }
}

TEST(dapp_service_e3_wiring, a_dapp_reads_the_scheduler_plane_that_the_application_shares_with_the_endpoint)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  temporary_endpoint local;
  auto               plane  = create_slot_control_plane();
  auto               config = service_config(local);
  config.e3ap_sctp          = endpoint();
  config.slot_control       = plane;
  auto created              = dapp_service::create(std::move(config));
  ASSERT_TRUE(created) << created.detail;
  // The scheduler of the DU would drive the plane; a synthetic cell does it here.
  synthetic_slot_cell cell(*plane, to_du_cell_index(0), slot_point{1, 10, 0});
  cell.run_slot();

  e3_test_peer peer(created.service->e3ap_sctp_port(), e3ap_capabilities{e3ap_capability::radio_time});
  ASSERT_TRUE(peer.setup());
  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = e3ap_ran_function_ran_events;
  request.telemetry_identifiers   = {static_cast<uint16_t>(ran_events_stream::slice_allocation)};
  auto response                   = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_TRUE(seams::armed(seams::seam_id::slice_allocation));
  const auto slot = cell.run_slot();
  // The seam drain worker of the service hands the records to the endpoint.
  auto indication = peer.next_indication();
  ASSERT_TRUE(indication);
  auto records = ran_events_codec::decode_indication(indication->payload);
  ASSERT_TRUE(records) << records.detail;
  ASSERT_FALSE(records.value->empty());
  ASSERT_TRUE(records.value->front().header.radio_time);
  EXPECT_EQ(records.value->front().header.radio_time->slot, slot.slot_index());
  created.service->stop();
  EXPECT_FALSE(seams::armed(seams::seam_id::slice_allocation)) << "stopping the service disarms what its dApps armed";
}
