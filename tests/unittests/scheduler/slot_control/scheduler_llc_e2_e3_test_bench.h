// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Test bench of the Lower Layers Control RAN function on a scheduler: one scheduler of the scheduler test
/// bench feeds one Lower Layers Control core, which the DU E2 agent serves to a scripted RIC as E2SM-LLC and the E3
/// agent serves to a dApp on SCTP as E3SM-LLC.

#pragma once

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/test_doubles/scheduler/cell_config_builder_profiles.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/unittests/dapp/fixtures/e3_test_peer.h"
#include "tests/unittests/dapp/fixtures/sctp_support.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "tests/unittests/scheduler/test_utils/scheduler_test_simulator.h"
#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ran/qos/five_qi_qos_mapping.h"
#include "ocudu/ran_functions/llc/e3sm_llc_function.h"
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::llc;
using namespace ocudu::dapp::e3;
using namespace asn1::e2ap;
using namespace asn1::e2sm_llc;

namespace {

/// Reference encoding of a value by asn1c and asn1tools.
struct golden_vector {
  const char* name;
  const char* type;
  const char* hex;
};

const golden_vector golden_vectors[] = {
#include "tests/unittests/e2/e2sm_llc_golden.inc"
};

inline std::vector<uint8_t> golden(const std::string& name)
{
  for (const auto& vector : golden_vectors) {
    if (name == vector.name) {
      std::string_view     hex(vector.hex);
      std::vector<uint8_t> out(hex.size() / 2);
      asn1::octet_string_helper::hex_string_to_octets(out, hex);
      return out;
    }
  }
  ADD_FAILURE() << "no reference vector named " << name;
  return {};
}

/// RIC side of the connection that keeps every PDU the E2 agent sends.
class recording_e2_connection_client final : public e2_connection_client
{
  class tx_notifier final : public e2_message_notifier
  {
  public:
    explicit tx_notifier(recording_e2_connection_client& parent_) : parent(parent_) {}
    void on_new_message(const e2_message& msg) override { parent.tx_pdus.push_back(msg); }

  private:
    recording_e2_connection_client& parent;
  };

public:
  std::unique_ptr<e2_message_notifier>
  handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier_) override
  {
    e2_rx_pdu_notifier = std::move(e2_rx_pdu_notifier_);
    return std::make_unique<tx_notifier>(*this);
  }

  std::vector<e2_message> tx_pdus;

private:
  std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier;
};

inline std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Encoded E3LLC-SubscriptionData.
inline std::vector<uint8_t> subscription_data(const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
{
  asn1::e3sm_llc::e3_llc_subscription_data_s data;
  EXPECT_TRUE(data.event_trigger.append(span<const uint8_t>(trigger)));
  EXPECT_TRUE(data.action_definition.append(span<const uint8_t>(action)));
  return pack_llc(data);
}

/// Header and message of an E3SM-LLC indication.
struct e3_llc_indication {
  std::vector<uint8_t> header;
  std::vector<uint8_t> message;
  e3ap_radio_time      time;
  uint16_t             telemetry_id = 0;
  uint64_t             sequence     = 0;
};

/// Authority that a test gives over the scheduler of the bench.
struct llc_bench_authority {
  /// The core executes controls.
  bool core = false;
  /// The E2 agent accepts RIC Control Requests for the function.
  bool e2 = false;
  /// The E3 agent accepts controls for the function.
  bool e3 = false;
  /// Watchdog of the delegations, in slots.
  uint32_t watchdog_slots = 200;
};

class scheduler_llc_e2_e3_test : public scheduler_test_simulator, public ::testing::Test
{
protected:
  static constexpr uint16_t e2_ran_function_id = 5;

  explicit scheduler_llc_e2_e3_test(llc_bench_authority authority = {}) :
    scheduler_llc_e2_e3_test(create_slot_control_plane(), authority)
  {
  }

  scheduler_llc_e2_e3_test(std::shared_ptr<slot_control_plane> plane_, llc_bench_authority authority) :
    scheduler_test_simulator(scheduler_test_sim_config{.tx_rx_delay  = 4,
                                                       .max_scs      = subcarrier_spacing::kHz30,
                                                       .auto_uci     = true,
                                                       .auto_crc     = true,
                                                       .slot_control = plane_}),
    plane(std::move(plane_))
  {
    ocudulog::init();
    cell_config_builder_params builder_params = cell_config_builder_profiles::create(duplex_mode::TDD);
    add_cell(sched_config_helper::make_default_sched_cell_configuration_request(builder_params));
    control = plane->cell(to_du_cell_index(0));

    worker = std::make_shared<seams::seam_drain_worker>();
    worker->start(std::chrono::microseconds(200));

    // One core.
    service_config core;
    core.slot_control = plane;
    core.seams        = worker;
    llc::cell_config cell;
    cell.scs  = subcarrier_spacing::kHz30;
    cell.plmn = {0x00, 0xf1, 0x10};
    cell.nci  = 0x00066c001ULL;
    core.cells.push_back(cell);
    core.control.enabled                   = authority.core;
    core.control.delegation_watchdog_slots = authority.watchdog_slots;
    // The test runs its slots slower than the air, and in a sanitizer build much slower: the wait for the outcome of a
    // control, counted on the clock from its last slot, covers a test that runs late.
    core.control.outcome_grace = std::chrono::seconds(30);
    service                    = create_llc_service(std::move(core));
    service->set_ue_id_resolver(&ue_ids);

    // E3 adapter.
    e3ap_sctp_server_config e3;
    e3.transport.port = 0;
    // Longer than a test, so that the dApp waits through the E2 part of a test without being released as idle.
    e3.transport.idle_timeout = std::chrono::seconds(120);
    e3.transport.timer_period = std::chrono::milliseconds(1);
    e3.slot_control           = plane;
    e3.cell_ids               = {0};
    e3.ran_events             = false;
    e3.ran_functions.push_back(create_e3sm_llc_function({.service = service, .control_enabled = authority.e3}));
    // Without kernel SCTP there is no E3 agent and SetUp() skips the test.
    if (ocudu::dapp::test::sctp_sockets_available()) {
      agent = e3ap_sctp_server::create(nullptr, make_test_store(), e3);
      EXPECT_TRUE(agent) << agent.detail;
    }

    // E2 adapter.
    e2_cfg                          = config_helpers::make_default_e2ap_config();
    e2_cfg.gnb_id                   = {411, 22};
    e2_cfg.plmn                     = "00101";
    e2_cfg.gnb_du_id                = static_cast<gnb_du_id_t>(5);
    e2_cfg.e2sm_kpm_enabled         = false;
    e2_cfg.e2sm_rc_enabled          = false;
    e2_cfg.e2sm_ccc_enabled         = false;
    e2_cfg.e2sm_llc_enabled         = true;
    e2_cfg.e2sm_llc_control_enabled = authority.e2;
    factory                         = timer_factory{timers, task_worker};
    auto collector                  = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
    e2agent = create_e2_du_agent(e2_cfg,
                                 e2ap_dependencies{.e2_client                      = ric,
                                                   .e2_metrics_var                 = &du_metrics,
                                                   .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                   .du_configurator                = &du_configurator,
                                                   .timers                         = factory,
                                                   .e2_exec                        = task_worker,
                                                   .node_component_config_provider = std::move(collector),
                                                   .logger      = ocudulog::fetch_basic_logger("TEST"),
                                                   .llc_service = service});
    task_worker.run_pending_tasks();
    e2agent->start();
    task_worker.run_pending_tasks();
    e2_message setup_request  = ric.tx_pdus.back();
    e2_setup_request          = setup_request;
    e2_message setup_response = generate_e2_setup_response(get_transaction_id(setup_request.pdu).value());
    setup_response.pdu.successful_outcome()
        .value.e2setup_resp()
        ->ran_functions_accepted[0]
        ->ran_function_id_item()
        .ran_function_id = e2_ran_function_id;
    e2agent->get_e2_interface().handle_message(setup_response);
    task_worker.run_pending_tasks();
    EXPECT_TRUE(e2agent->is_ric_connected());
    ric.tx_pdus.clear();

    add_ue_with_drb();
    add_ue_with_drb();
    run_slot();

    if (agent) {
      dapp = std::make_unique<e3_test_peer>(
          agent.server->port(), e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time});
    }
  }

  void SetUp() override { OCUDU_SKIP_WITHOUT_SCTP(); }

  ~scheduler_llc_e2_e3_test() override
  {
    dapp.reset();
    e2agent.reset();
    agent.server.reset();
    service.reset();
    worker->stop();
    ocudulog::flush();
  }

  /// Adds a UE with one DRB of 5QI 9, whose packet delay budget is 300 ms.
  void add_ue_with_drb()
  {
    auto ue_cfg     = sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, {LCID_MIN_DRB});
    ue_cfg.crnti    = to_rnti(0x4601 + ue_count);
    ue_cfg.ue_index = to_du_ue_index(ue_count);
    for (auto& lc : *ue_cfg.cfg.lc_config_list) {
      if (not is_srb(lc.lcid)) {
        lc.qos.emplace();
        lc.qos->qos = *get_5qi_to_qos_characteristics_mapping(uint_to_five_qi(9));
      }
    }
    add_ue(ue_cfg);
    ue_ids.ids[ue_cfg.ue_index] = 100 + ue_count;
    ++ue_count;
  }

  /// Subscribes the xApp and returns the PDU that answers the request.
  e2_message
  e2_subscribe(uint32_t requestor_id, const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = e2_ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = byte_buffer::create(trigger).value();
    req->ric_sub_details.ric_action_to_be_setup_list.resize(1);
    auto& item                 = req->ric_sub_details.ric_action_to_be_setup_list[0]->ric_action_to_be_setup_item();
    item.ric_action_id         = 1;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = byte_buffer::create(action).value();
    ric.tx_pdus.clear();
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
    EXPECT_EQ(ric.tx_pdus.size(), 1U);
    e2_message answer = ric.tx_pdus.empty() ? e2_message{} : ric.tx_pdus[0];
    ric.tx_pdus.clear();
    return answer;
  }

  /// Subscribes the dApp and returns the response of the agent.
  std::optional<e3ap_subscription_response> e3_subscribe(uint16_t                                 telemetry_id,
                                                         std::vector<uint8_t>                     data,
                                                         std::optional<e3ap_time_alignment>       alignment = {},
                                                         std::optional<std::chrono::microseconds> period    = {})
  {
    e3ap_subscription_request request;
    request.dapp_identifier         = dapp->dapp_id;
    request.ran_function_identifier = e3sm_llc_ran_function_id;
    request.telemetry_identifiers   = {telemetry_id};
    request.subscription_data       = std::move(data);
    request.time_alignment          = alignment;
    request.periodicity             = period;
    return dapp->request_as<e3ap_subscription_response>(request);
  }

  /// Waits for the next RIC Indication and removes it from the RIC.
  std::optional<ric_ind_s> next_e2_indication()
  {
    for (unsigned i = 0; i != 2000; ++i) {
      task_worker.run_pending_tasks();
      if (not ric.tx_pdus.empty()) {
        ric_ind_s ind = ric.tx_pdus.front().pdu.init_msg().value.ric_ind();
        ric.tx_pdus.erase(ric.tx_pdus.begin());
        return ind;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::nullopt;
  }

  /// Waits for the next E3 indication of the dApp and opens its container.
  std::optional<e3_llc_indication> next_e3_indication()
  {
    auto indication = dapp->next_indication();
    if (not indication) {
      return std::nullopt;
    }
    asn1::e3sm_llc::e3_llc_ind_data_s data;
    if (not unpack_llc(data, indication->payload)) {
      ADD_FAILURE() << "protocolData is not E3LLC-IndicationData";
      return std::nullopt;
    }
    e3_llc_indication out;
    out.header.assign(data.ind_hdr.begin(), data.ind_hdr.end());
    out.message.assign(data.ind_msg.begin(), data.ind_msg.end());
    EXPECT_TRUE(indication->head.radio_time.has_value());
    out.time         = indication->head.radio_time.value_or(e3ap_radio_time{});
    out.telemetry_id = indication->head.telemetry_identifier.value_or(0);
    out.sequence     = indication->head.sequence.value_or(0);
    return out;
  }

  /// Index of the slot that the scheduler last decided.
  uint64_t current_index() const
  {
    slot_clock_reading clock;
    EXPECT_TRUE(control->read_clock(clock));
    return to_slot_point_extended(clock.slot).count();
  }

  std::shared_ptr<slot_control_plane>       plane;
  slot_cell_control*                        control = nullptr;
  std::shared_ptr<seams::seam_drain_worker> worker;
  scripted_ue_ids                           ue_ids;
  std::shared_ptr<llc_service>              service;
  e3ap_sctp_server_create_result            agent{nullptr, {}};
  std::unique_ptr<e3_test_peer>             dapp;
  unsigned                                  ue_count = 0;

  e2ap_config                    e2_cfg;
  timer_factory                  factory;
  timer_manager                  timers;
  manual_task_worker             task_worker{64};
  recording_e2_connection_client ric;
  dummy_e2_du_metrics            du_metrics;
  dummy_f1ap_ue_id_translator    f1ap_ue_id_mapper;
  dummy_du_configurator          du_configurator;
  std::unique_ptr<e2_agent>      e2agent;
  /// E2 Setup Request that the agent sent.
  e2_message e2_setup_request;
};

} // namespace
