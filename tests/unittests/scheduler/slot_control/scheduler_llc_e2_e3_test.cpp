// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief The Lower Layers Control REPORT services of a scheduler, seen by an xApp over E2 and by a dApp over E3.
///
/// One scheduler of the test bench feeds one Lower Layers Control core. The DU E2 agent serves it to a scripted RIC as
/// E2SM-LLC and the E3 agent serves it to a dApp on SCTP as E3SM-LLC.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/test_doubles/scheduler/cell_config_builder_profiles.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/unittests/dapp/fixtures/e3_test_peer.h"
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

std::vector<uint8_t> golden(const std::string& name)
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

std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Encoded E3LLC-SubscriptionData.
std::vector<uint8_t> subscription_data(const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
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

class scheduler_llc_e2_e3_test : public scheduler_test_simulator, public ::testing::Test
{
protected:
  static constexpr uint16_t e2_ran_function_id = 5;

  scheduler_llc_e2_e3_test() : scheduler_llc_e2_e3_test(create_slot_control_plane()) {}

  explicit scheduler_llc_e2_e3_test(std::shared_ptr<slot_control_plane> plane_) :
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
    service = create_llc_service(std::move(core));
    service->set_ue_id_resolver(&ue_ids);

    // E3 adapter.
    e3ap_sctp_server_config e3;
    e3.transport.port         = 0;
    e3.transport.idle_timeout = std::chrono::seconds(5);
    e3.transport.timer_period = std::chrono::milliseconds(1);
    e3.slot_control           = plane;
    e3.cell_ids               = {0};
    e3.ran_events             = false;
    e3.ran_functions.push_back(create_e3sm_llc_function({.service = service}));
    agent = e3ap_sctp_server::create(nullptr, make_test_store(), e3);
    EXPECT_TRUE(agent) << agent.detail;

    // E2 adapter.
    e2_cfg                  = config_helpers::make_default_e2ap_config();
    e2_cfg.gnb_id           = {411, 22};
    e2_cfg.plmn             = "00101";
    e2_cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    e2_cfg.e2sm_kpm_enabled = false;
    e2_cfg.e2sm_rc_enabled  = false;
    e2_cfg.e2sm_ccc_enabled = false;
    e2_cfg.e2sm_llc_enabled = true;
    factory                 = timer_factory{timers, task_worker};
    auto collector          = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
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

    dapp = std::make_unique<e3_test_peer>(
        agent.server->port(), e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time});
  }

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
  e2_message e2_subscribe(uint32_t requestor_id, const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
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
};

// COH-01, G-21: the E3 agent advertises the function by the name E3SM-LLC, the version of the specification and the
// O-RAN object identifier, with the E2SM-LLC RAN function definition as its data.
TEST_F(scheduler_llc_e2_e3_test, e3_setup_advertises_e3sm_llc_with_the_e2sm_llc_function_definition)
{
  const auto response = dapp->setup();
  ASSERT_TRUE(response.has_value());
  const e3ap_ran_function_definition* function = nullptr;
  for (const auto& candidate : response->ran_functions) {
    if (candidate.ran_function_name == "E3SM-LLC") {
      function = &candidate;
    }
  }
  ASSERT_NE(function, nullptr);
  EXPECT_EQ(function->ran_function_identifier, 13);
  EXPECT_EQ(function->ran_function_version, "01.00.05");
  EXPECT_EQ(function->ran_function_oid, (std::vector<uint32_t>{1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 5}));
  // One telemetry identifier per REPORT style, and no control.
  EXPECT_EQ(function->telemetry_identifiers, (std::vector<uint16_t>{1, 2}));
  EXPECT_TRUE(function->control_identifiers.empty());
  // The function data is the RAN function definition that the E2 Setup Request carries.
  EXPECT_EQ(function->ran_function_data, golden("ran_function_definition_report"));
  EXPECT_EQ(function->ran_function_data, service->ran_function_definition());
}

// What the function cannot serve is refused with a cause and a text, and reserves nothing.
TEST_F(scheduler_llc_e2_e3_test, e3_subscriptions_that_cannot_be_served_are_refused)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto trigger = periodic_trigger(5);
  const auto action  = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status});
  const auto refused = [](const std::optional<e3ap_subscription_response>& response, e3ap_cause cause) {
    EXPECT_TRUE(response.has_value());
    if (response.has_value()) {
      EXPECT_EQ(response->response_code, e3ap_response_code::negative);
      EXPECT_EQ(response->cause, std::optional<e3ap_cause>(cause));
      EXPECT_FALSE(response->detail.empty());
    }
  };

  // No subscription data, and data that is not the container.
  refused(e3_subscribe(2, {}), e3ap_cause::invalid_request);
  refused(e3_subscribe(2, {0xff, 0xff, 0xff}), e3ap_cause::invalid_request);
  // The telemetry identifier is not the style of the action.
  refused(e3_subscribe(1, subscription_data(trigger, action)), e3ap_cause::invalid_request);
  // A period other than that of the event trigger.
  refused(e3_subscribe(2, subscription_data(trigger, action), {}, std::chrono::microseconds(7000)),
          e3ap_cause::invalid_request);
  // SRS, DL PDCP buffer status, and events connected by "and".
  refused(e3_subscribe(1, subscription_data(golden("event_trigger_csi_any_ue"), golden("action_definition_srs"))),
          e3ap_cause::invalid_request);
  refused(e3_subscribe(2, subscription_data(trigger, golden("action_definition_all_measurements"))),
          e3ap_cause::invalid_request);
  refused(e3_subscribe(1,
                       subscription_data(golden("event_trigger_srs_or_csi_global_group"),
                                         golden("action_definition_csi"))),
          e3ap_cause::invalid_request);
  // A slot grid for a report that follows events.
  refused(e3_subscribe(1,
                       subscription_data(golden("event_trigger_csi_any_ue"), golden("action_definition_csi")),
                       e3ap_time_alignment{4, 0, std::nullopt}),
          e3ap_cause::invalid_request);
  // A cell that the DU does not serve.
  refused(e3_subscribe(2, subscription_data(trigger, action), e3ap_time_alignment{4, 0, uint16_t{3}}),
          e3ap_cause::invalid_request);
  EXPECT_EQ(service->stats().nof_streams, 0U);

  // The same request without the fault is admitted, and the response states its period in microseconds.
  auto response = e3_subscribe(2, subscription_data(trigger, action), {}, std::chrono::microseconds(5000));
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->response_code, e3ap_response_code::positive);
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(5000)));
  EXPECT_EQ(service->stats().nof_streams, 1U);
}

// Parity: for the same report, the octets of the RIC Indication header and message that the xApp receives over E2
// are the octets that the dApp receives in protocolData over E3, for every slot of the report grid.
TEST_F(scheduler_llc_e2_e3_test, e2_and_e3_receive_the_same_octets_for_the_same_slot)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto trigger = periodic_trigger(5);
  const auto action  = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status,
                                            lower_layers_meas_type_e::dl_harq_statistics,
                                            lower_layers_meas_type_e::slot_time_stamp});

  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, e2_subscribe(7, trigger, action).pdu.type().value);
  auto response = e3_subscribe(2, subscription_data(trigger, action));
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(5000)));
  // One stream for the two subscribers.
  EXPECT_EQ(service->stats().nof_streams, 1U);

  unsigned nof_reports     = 0;
  int64_t  nof_acks        = 0;
  int64_t  largest_buffer  = 0;
  uint64_t previous_e3_seq = 0;
  for (unsigned n = 0; n != 400; ++n) {
    // UE 0 has a full buffer, UE 1 a small one that the scheduler empties.
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 500000});
    if (n % 40 == 0) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), LCID_MIN_DRB, 300});
    }
    run_slot();
    const uint64_t index = current_index();
    // 5 ms are 10 slots of 30 kHz.
    if (index % 10 != 0) {
      continue;
    }
    const auto over_e2 = next_e2_indication();
    const auto over_e3 = next_e3_indication();
    ASSERT_TRUE(over_e2.has_value()) << "slot " << index;
    ASSERT_TRUE(over_e3.has_value()) << "slot " << index;
    ++nof_reports;

    // The octets are the same.
    EXPECT_EQ(to_octets((*over_e2)->ric_ind_msg), over_e3->message) << "slot " << index;
    EXPECT_EQ(to_octets((*over_e2)->ric_ind_hdr), over_e3->header) << "slot " << index;
    EXPECT_EQ((*over_e2)->ran_function_id, e2_ran_function_id);
    EXPECT_EQ(over_e3->telemetry_id, 2);
    // The agent numbers the indications of the subscription without a gap.
    EXPECT_EQ(over_e3->sequence, previous_e3_seq + 1);
    previous_e3_seq = over_e3->sequence;

    // The radio time of the E3 indication is the slot of the measurements, and the slot that the scheduler decided.
    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, over_e3->message));
    const auto& items = std::get<e2sm_llc_ind_msg_format2_s>(message.ric_ind_msg_formats).lower_layers_meas_list;
    ASSERT_GE(items.size(), 2U);
    ASSERT_LE(items.size(), 3U);
    const auto& stamp = items[0].slot_time_stamp;
    EXPECT_EQ(over_e3->time.frame, stamp.slot_info.sfn);
    EXPECT_EQ(over_e3->time.slot, stamp.slot_info.slot_index);
    EXPECT_EQ(over_e3->time.slots_per_frame, 20);
    EXPECT_EQ(over_e3->time.cell, std::optional<uint16_t>(0));
    EXPECT_EQ((static_cast<uint64_t>(over_e3->time.hyper_frame.value_or(0)) * 1024U + over_e3->time.frame) * 20U +
                  over_e3->time.slot,
              index);
    ASSERT_TRUE(over_e3->time.utc_ns.has_value());
    EXPECT_EQ(stamp.slot_start_time, to_ntp_timestamp(*over_e3->time.utc_ns));

    // The contents are those of the scheduler: the buffers of the two UEs, and the HARQ feedback of UE 0.
    const auto& rlc = std::get<dl_rlc_buffer_status_s>(items[0].lower_layers_meas_type);
    ASSERT_EQ(rlc.dl_rlc_ue_ids_list.size(), 2U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 100U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].ue_id.gnb_du_ue_id().cell_rnti->c_rnti, 0x4601U);
    // The signalling radio bearers with the largest time to live, and the data radio bearer last.
    const auto& bearers = rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list;
    ASSERT_GE(bearers.size(), 2U);
    for (size_t b = 0; b + 1 != bearers.size(); ++b) {
      EXPECT_LT(bearers[b].lc_id, 4);
      EXPECT_EQ(bearers[b].dl_rlc_hol_time_to_live, 1023);
    }
    EXPECT_EQ(bearers.back().lc_id, 4);
    largest_buffer = std::max(largest_buffer, bearers.back().dl_rlc_buffer_occupancy);
    EXPECT_GT(bearers.back().dl_rlc_buffer_occupancy, 100000);
    // The scheduler was told no arrival time: the whole budget of 5QI 9, 300 ms.
    EXPECT_EQ(bearers.back().dl_rlc_hol_time_to_live, 600);
    for (const auto& item : items) {
      if (const auto* harq = std::get_if<dl_harq_statistics_s>(&item.lower_layers_meas_type)) {
        for (const auto& ue : harq->dl_harq_ue_id_list) {
          ASSERT_EQ(ue.dl_harq_codeword_list.size(), 1U);
          nof_acks += ue.dl_harq_codeword_list[0].dl_su_ack_count;
          EXPECT_EQ(ue.dl_harq_codeword_list[0].dl_mu_ack_count, 0);
        }
      }
    }
    EXPECT_TRUE(std::holds_alternative<slot_time_stamp_meas_s>(items.back().lower_layers_meas_type));
  }
  EXPECT_EQ(nof_reports, 40U);
  EXPECT_GT(nof_acks, 20);
  EXPECT_GT(largest_buffer, 400000);
  // One collection per slot of the grid, for the two subscribers.
  EXPECT_EQ(service->stats().nof_collections, 40U);
  EXPECT_EQ(service->stats().nof_indications, 80U);
  EXPECT_EQ(service->stats().nof_missed_snapshots, 0U);
}

// COH-ENH (d): a dApp that states its period in slots, with timeAlignment, joins the stream of an xApp whose period
// in milliseconds is the same grid.
TEST_F(scheduler_llc_e2_e3_test, a_slot_aligned_e3_subscription_shares_the_report_of_an_e2_subscription)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto action = measurements_action(
      {lower_layers_meas_type_e::dl_rlc_buffer_status, lower_layers_meas_type_e::slot_time_stamp});
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, e2_subscribe(7, periodic_trigger(2), action).pdu.type().value);
  // The reporting period of the trigger is replaced by the grid: 4 slots of 30 kHz are the 2 ms of the xApp.
  auto response = e3_subscribe(2, subscription_data(periodic_trigger(1000), action), e3ap_time_alignment{4, 0, uint16_t{0}});
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(2000)));
  EXPECT_EQ(service->stats().nof_streams, 1U);

  unsigned nof_reports = 0;
  for (unsigned n = 0; n != 40; ++n) {
    run_slot();
    if (current_index() % 4 != 0) {
      continue;
    }
    const auto over_e2 = next_e2_indication();
    const auto over_e3 = next_e3_indication();
    ASSERT_TRUE(over_e2.has_value());
    ASSERT_TRUE(over_e3.has_value());
    EXPECT_EQ(to_octets((*over_e2)->ric_ind_msg), over_e3->message);
    EXPECT_EQ(over_e3->time.slot % 4, 0);
    ++nof_reports;
  }
  EXPECT_EQ(nof_reports, 10U);
}

// LLC-04 over both interfaces: the copy of a CSI report reaches the xApp and the dApp with the same octets.
TEST_F(scheduler_llc_e2_e3_test, csi_copies_reach_e2_and_e3_with_the_same_octets)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto trigger = golden("event_trigger_csi_any_ue");
  const auto action  = golden("action_definition_csi");
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, e2_subscribe(9, trigger, action).pdu.type().value);
  auto response = e3_subscribe(1, subscription_data(trigger, action));
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // A report that follows events has no period.
  EXPECT_FALSE(response->periodicity.has_value());

  run_slot();
  slot_clock_reading clock;
  ASSERT_TRUE(control->read_clock(clock));
  // A UCI received four slots before the slot that the scheduler decides.
  const slot_point sl_rx = to_slot_point_extended(clock.slot).without_hyper_sfn() - 4;

  seams::uci_csi_raw_record record{};
  record.du_ue_index    = 1;
  record.rnti           = 0x4602;
  record.report_cfg_id  = 0;
  record.channel        = seams::uci_csi_raw_record::channel_pucch;
  record.part1_nof_bits = 7;
  record.part1[0]       = 0xb4;
  seams::emit(record, seams::make_seam_point(0, sl_rx, to_rnti(0x4602)));

  const auto over_e2 = next_e2_indication();
  const auto over_e3 = next_e3_indication();
  ASSERT_TRUE(over_e2.has_value());
  ASSERT_TRUE(over_e3.has_value());
  EXPECT_EQ(to_octets((*over_e2)->ric_ind_msg), over_e3->message);
  EXPECT_EQ(to_octets((*over_e2)->ric_ind_hdr), over_e3->header);
  EXPECT_EQ(over_e3->telemetry_id, 1);
  EXPECT_EQ(over_e3->time.frame, sl_rx.sfn());
  EXPECT_EQ(over_e3->time.slot, sl_rx.slot_index());

  e2sm_llc_ind_hdr_s header;
  ASSERT_TRUE(unpack_llc(header, over_e3->header));
  EXPECT_EQ(header.ric_event_trigger_condition_id, 1U);
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, over_e3->message));
  const auto& format1 = std::get<e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats);
  EXPECT_EQ(format1.slot_time_stamp.slot_info.sfn, sl_rx.sfn());
  EXPECT_EQ(format1.slot_time_stamp.slot_info.slot_index, sl_rx.slot_index());
  const auto& csi = std::get<csi_s>(format1.lower_layers_info_type);
  ASSERT_EQ(csi.csi_ue_id_list.size(), 1U);
  EXPECT_EQ(csi.csi_ue_id_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
  EXPECT_EQ(csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1.octets, (std::vector<uint8_t>{0xb4}));
}

} // namespace
