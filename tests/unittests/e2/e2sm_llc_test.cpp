// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the E2SM-LLC service model on a DU E2 agent, between a scripted RIC and a scripted scheduler.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/e2sm/e2sm_llc/e2sm_llc_asn1_packer.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "ocudu/e2/e2_bulk.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <cstring>
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::llc;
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
#include "e2sm_llc_golden.inc"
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

byte_buffer to_buffer(const std::vector<uint8_t>& octets)
{
  return byte_buffer::create(octets).value();
}

std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

} // namespace

class e2sm_llc_test : public ::testing::Test
{
protected:
  static constexpr uint16_t ran_function_id = 5;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::debug);
    ocudulog::init();
    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.gnb_id           = {411, 22};
    cfg.plmn             = "00101";
    cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled = false;
    cfg.e2sm_rc_enabled  = false;
    cfg.e2sm_ccc_enabled = false;
    cfg.e2sm_llc_enabled = true;
    factory              = timer_factory{timers, task_worker};

    drain->start(std::chrono::microseconds(200));
    service_config config;
    config.slot_control = plane;
    config.seams        = drain;
    cell_config cell;
    cell.scs  = subcarrier_spacing::kHz30;
    cell.plmn = {0x00, 0xf1, 0x10};
    cell.nci  = 0x00066c001ULL;
    config.cells.push_back(cell);
    service    = create_llc_service(std::move(config));
    ue_ids.ids = {{to_du_ue_index(0), 100}, {to_du_ue_index(1), 101}};
    service->set_ue_id_resolver(&ue_ids);
  }

  void TearDown() override
  {
    e2agent.reset();
    bulk_plane.reset();
    service.reset();
    drain->stop();
    ocudulog::flush();
  }

  void create_du_agent(std::shared_ptr<llc_service> llc)
  {
    auto collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
    e2agent = create_e2_du_agent(cfg,
                                 e2ap_dependencies{.e2_client                      = client,
                                                   .e2_metrics_var                 = &du_metrics,
                                                   .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                   .du_configurator                = &du_configurator,
                                                   .timers                         = factory,
                                                   .e2_exec                        = task_worker,
                                                   .node_component_config_provider = std::move(collector),
                                                   .logger      = ocudulog::fetch_basic_logger("TEST"),
                                                   .llc_service = std::move(llc),
                                                   .bulk_plane  = bulk_plane});
    task_worker.run_pending_tasks();
  }

  /// Starts the agent and returns the E2 Setup Request it sends.
  e2_message start_agent()
  {
    e2agent->start();
    task_worker.run_pending_tasks();
    EXPECT_FALSE(client.tx_pdus.empty());
    return client.tx_pdus.empty() ? e2_message{} : client.tx_pdus.back();
  }

  /// Creates and starts a DU agent, and has the RIC accept the E2SM-LLC RAN function.
  void connect()
  {
    create_du_agent(service);
    e2_message setup_request  = start_agent();
    e2_message setup_response = generate_e2_setup_response(get_transaction_id(setup_request.pdu).value());
    setup_response.pdu.successful_outcome()
        .value.e2setup_resp()
        ->ran_functions_accepted[0]
        ->ran_function_id_item()
        .ran_function_id = ran_function_id;
    rx(setup_response);
    ASSERT_TRUE(e2agent->is_ric_connected());
    client.tx_pdus.clear();
  }

  void rx(const e2_message& msg)
  {
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
  }

  static const ran_function_item_s* find_llc_function(const e2_message& setup_request)
  {
    for (const auto& item : setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added) {
      if (item.value().ran_function_item().ran_function_id == ran_function_id) {
        return &item.value().ran_function_item();
      }
    }
    return nullptr;
  }

  static e2_message make_subscription_request(uint32_t                    requestor_id,
                                              const std::vector<uint8_t>& trigger,
                                              const std::vector<uint8_t>& action,
                                              ric_action_type_e::options  type      = ric_action_type_e::report,
                                              uint16_t                    action_id = 3)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = to_buffer(trigger);
    req->ric_sub_details.ric_action_to_be_setup_list.resize(1);
    auto& item                 = req->ric_sub_details.ric_action_to_be_setup_list[0]->ric_action_to_be_setup_item();
    item.ric_action_id         = action_id;
    item.ric_action_type       = type;
    item.ric_action_definition = to_buffer(action);
    return msg;
  }

  /// Sends a subscription request and returns the one PDU that answers it.
  e2_message subscribe(uint32_t                    requestor_id,
                       const std::vector<uint8_t>& trigger,
                       const std::vector<uint8_t>& action,
                       ric_action_type_e::options  type = ric_action_type_e::report)
  {
    client.tx_pdus.clear();
    rx(make_subscription_request(requestor_id, trigger, action, type));
    EXPECT_EQ(1U, client.tx_pdus.size());
    e2_message answer = client.tx_pdus.empty() ? e2_message{} : client.tx_pdus[0];
    client.tx_pdus.clear();
    return answer;
  }

  void unsubscribe(uint32_t requestor_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE);
    ric_sub_delete_request_s& req        = msg.pdu.init_msg().value.ric_sub_delete_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    rx(msg);
    client.tx_pdus.clear();
  }

  /// Runs the E2 executor until the RIC holds the given number of indications, or about ten seconds have passed.
  bool wait_for_indications(size_t count)
  {
    for (unsigned i = 0; i != 10000; ++i) {
      task_worker.run_pending_tasks();
      if (client.tx_pdus.size() >= count) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }

  static const ric_ind_s& indication_of(const e2_message& msg)
  {
    EXPECT_EQ(e2ap_pdu_c::types_opts::init_msg, msg.pdu.type().value);
    EXPECT_EQ(e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind, msg.pdu.init_msg().value.type().value);
    return msg.pdu.init_msg().value.ric_ind();
  }

  /// Snapshot of two UEs with one data radio bearer each.
  static std::unique_ptr<slot_lower_layers_snapshot> make_snapshot()
  {
    auto snapshot = std::make_unique<slot_lower_layers_snapshot>();
    std::memset(static_cast<void*>(snapshot.get()), 0, offsetof(slot_lower_layers_snapshot, ues));
    for (unsigned i = 0; i != 2; ++i) {
      auto& ue    = snapshot->ues[snapshot->nof_ues++];
      ue          = {};
      ue.ue_index = static_cast<uint16_t>(i);
      ue.rnti     = static_cast<uint16_t>(0x4601 + i);
      ue.first_lc = snapshot->nof_lcs;
      ue.nof_lcs  = 1;
      auto& drb   = snapshot->lcs[snapshot->nof_lcs++];
      drb         = {};
      drb.lcid    = 4;
      drb.flags   = slot_lower_layers_lc::flag_pdb_valid;
      drb.pdb_ms  = 300;
    }
    return snapshot;
  }

  /// Runs the scripted scheduler for one slot.
  slot_clock_reading run_slot(uint64_t index, const slot_lower_layers_snapshot& content)
  {
    auto&                    cell   = plane->cells[0];
    const slot_clock_reading clock  = cell.start_slot(index);
    const uint32_t           period = cell.current_period();
    if (period != 0 and index % period == 0) {
      cell.publish(content);
    }
    return clock;
  }

  e2ap_config                               cfg;
  timer_factory                             factory;
  timer_manager                             timers;
  manual_task_worker                        task_worker{64};
  recording_e2_connection_client            client;
  dummy_e2_du_metrics                       du_metrics;
  dummy_f1ap_ue_id_translator               f1ap_ue_id_mapper;
  dummy_du_configurator                     du_configurator;
  std::shared_ptr<scripted_control_plane>   plane = std::make_shared<scripted_control_plane>();
  std::shared_ptr<seams::seam_drain_worker> drain = std::make_shared<seams::seam_drain_worker>();
  scripted_ue_ids                           ue_ids;
  std::shared_ptr<llc_service>              service;
  /// Bulk plane of the agent, or null.
  std::shared_ptr<e2_bulk_plane> bulk_plane;
  std::unique_ptr<e2_agent>      e2agent;
};

// The E2 Setup Request announces the function with the O-RAN object identifier and the description that
// asn1c produces from the specification's module for the styles that are implemented.
TEST_F(e2sm_llc_test, e2_setup_announces_the_function_with_the_report_styles)
{
  create_du_agent(service);
  e2_message                 setup = start_agent();
  const ran_function_item_s* item  = find_llc_function(setup);
  ASSERT_NE(nullptr, item);
  EXPECT_EQ(0, item->ran_function_revision);
  EXPECT_EQ("1.3.6.1.4.1.53148.1.1.2.5", item->ran_function_o_id.to_string());
  // The octets are those of the reference encoders for: name, event trigger styles 1 and 2, REPORT styles 1 and 2,
  // no CONTROL style.
  EXPECT_EQ(to_octets(item->ran_function_definition), golden("ran_function_definition_report"));

  e2sm_llc_ran_function_definition_s def;
  ASSERT_TRUE(unpack_llc(def, to_octets(item->ran_function_definition)));
  EXPECT_EQ("ORAN-E2SM-LLC", def.ran_function_name.ran_function_short_name.to_string());
  EXPECT_EQ("Lower Layers Control", def.ran_function_name.ran_function_description.to_string());
  EXPECT_FALSE(def.ran_function_name.ran_function_instance_present);
  EXPECT_TRUE(def.ric_ctrl_style_list.empty());
  // The function is the only one of this agent.
  EXPECT_EQ(setup.pdu.init_msg().value.e2setup_request()->ran_functions_added.size(), 1U);
}

// A node without the Lower Layers Control core, or whose core has no source, does not announce the function.
TEST_F(e2sm_llc_test, the_function_is_not_announced_without_a_source_of_its_reports)
{
  create_du_agent(nullptr);
  e2_message setup = start_agent();
  EXPECT_EQ(nullptr, find_llc_function(setup));
  EXPECT_EQ(setup.pdu.init_msg().value.e2setup_request()->ran_functions_added.size(), 0U);

  client.tx_pdus.clear();
  e2agent.reset();
  service_config config;
  create_du_agent(create_llc_service(std::move(config)));
  setup = start_agent();
  EXPECT_EQ(nullptr, find_llc_function(setup));
}

// A periodic subscription is admitted and answered with RIC Indications that hold
// the measurements of each slot of its grid.
TEST_F(e2sm_llc_test, periodic_subscription_yields_indications_with_the_measurements)
{
  connect();
  e2_message answer = subscribe(21,
                                periodic_trigger(10),
                                measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status,
                                                     lower_layers_meas_type_e::dl_harq_statistics,
                                                     lower_layers_meas_type_e::slot_time_stamp}));
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, answer.pdu.type().value);
  const auto& response = answer.pdu.successful_outcome().value.ric_sub_resp();
  EXPECT_EQ(response->ran_function_id, ran_function_id);
  ASSERT_EQ(response->ric_actions_admitted.size(), 1U);
  EXPECT_EQ(response->ric_actions_admitted[0]->ric_action_admitted_item().ric_action_id, 3);
  EXPECT_EQ(response->ric_actions_not_admitted.size(), 0U);
  // The scheduler is asked for its snapshot every 10 ms, which is 20 slots.
  EXPECT_EQ(plane->cells[0].current_period(), 20U);

  auto snapshot                  = make_snapshot();
  snapshot->lcs[0].pending_bytes = 12000;
  snapshot->lcs[0].hol_age_slots = 40;
  snapshot->lcs[0].flags |= slot_lower_layers_lc::flag_hol_age_valid;
  snapshot->ues[1].dl_harq_acks = 5;

  // First slot of the grid: buffers and slot time stamp. The HARQ counts start here.
  const slot_clock_reading first = run_slot(4000, *snapshot);
  ASSERT_TRUE(wait_for_indications(1));
  // Second slot of the grid: UE 1 had 7 positive and 2 negative reports since.
  snapshot->ues[1].dl_harq_acks  = 12;
  snapshot->ues[1].dl_harq_nacks = 2;
  snapshot->lcs[0].pending_bytes = 500;
  snapshot->lcs[0].hol_age_slots = 2;
  for (uint64_t index = 4001; index != 4020; ++index) {
    run_slot(index, *snapshot);
  }
  EXPECT_EQ(client.tx_pdus.size(), 1U);
  const slot_clock_reading second = run_slot(4020, *snapshot);
  ASSERT_TRUE(wait_for_indications(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 2U);

  const slot_clock_reading clocks[] = {first, second};
  for (unsigned n = 0; n != 2; ++n) {
    const ric_ind_s& ind = indication_of(client.tx_pdus[n]);
    EXPECT_EQ(ind->ric_request_id.ric_requestor_id, 21U);
    EXPECT_EQ(ind->ric_request_id.ric_instance_id, 0U);
    EXPECT_EQ(ind->ran_function_id, ran_function_id);
    EXPECT_EQ(ind->ric_action_id, 3);
    EXPECT_EQ(ind->ric_ind_type.value, ric_ind_type_e::report);
    // The header is the reference encoding of format 1 without a condition.
    EXPECT_EQ(to_octets(ind->ric_ind_hdr), golden("indication_header_plain"));

    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, to_octets(ind->ric_ind_msg)));
    const auto& items = std::get<e2sm_llc_ind_msg_format2_s>(message.ric_ind_msg_formats).lower_layers_meas_list;
    ASSERT_EQ(items.size(), n == 0 ? 2U : 3U);
    EXPECT_LE(items.size(), maxnoof_meass);
    for (const auto& item : items) {
      EXPECT_EQ(item.slot_time_stamp.slot_info.scs, slot_info_s::scs_e::scs_30);
    }
    EXPECT_EQ(items[0].slot_time_stamp.slot_info.sfn, clocks[n].slot.sfn);
    EXPECT_EQ(items[0].slot_time_stamp.slot_info.slot_index, clocks[n].slot.slot);
    // The time stamp is the wall-clock time of the slot, in whole seconds here: the clocks are read apart.
    const auto expected = to_ntp_timestamp(clocks[n].realtime_ns);
    const auto seconds  = [](const std::array<uint8_t, 8>& stamp) {
      return (static_cast<int64_t>(stamp[0]) << 24U) | (static_cast<int64_t>(stamp[1]) << 16U) |
             (static_cast<int64_t>(stamp[2]) << 8U) | stamp[3];
    };
    EXPECT_LE(std::abs(seconds(items[0].slot_time_stamp.slot_start_time) - seconds(expected)), 1);

    const auto& rlc = std::get<dl_rlc_buffer_status_s>(items[0].lower_layers_meas_type);
    ASSERT_EQ(rlc.dl_rlc_ue_ids_list.size(), 2U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 100U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0].lc_id, 4);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0].dl_rlc_buffer_occupancy, n == 0 ? 12000 : 500);
    // 300 ms less 40 slots (20 ms), then less 2 slots (1 ms), in units of 0.5 ms.
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0].dl_rlc_hol_time_to_live, n == 0 ? 560 : 598);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[1].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[1].dl_rlc_ue_bearers_list[0].dl_rlc_buffer_occupancy, 0);

    if (n == 1) {
      const auto& harq = std::get<dl_harq_statistics_s>(items[1].lower_layers_meas_type);
      ASSERT_EQ(harq.dl_harq_ue_id_list.size(), 1U);
      EXPECT_EQ(harq.dl_harq_ue_id_list[0].harq_ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
      EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_ack_count, 7);
      EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_nack_count, 2);
      EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_dtx_count, 0);
      EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_mu_ack_count, 0);
    }
    EXPECT_TRUE(std::holds_alternative<slot_time_stamp_meas_s>(items.back().lower_layers_meas_type));
  }

  // The end of the subscription ends the indications and the snapshots.
  unsubscribe(21);
  EXPECT_EQ(plane->cells[0].current_period(), 0U);
  run_slot(4040, *snapshot);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  task_worker.run_pending_tasks();
  EXPECT_TRUE(client.tx_pdus.empty());
}

// One core: two RIC subscriptions to the same report receive the same octets from one collection.
TEST_F(e2sm_llc_test, two_subscriptions_to_one_report_share_the_collection)
{
  connect();
  const auto trigger = periodic_trigger(1);
  const auto action =
      measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status, lower_layers_meas_type_e::slot_time_stamp});
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, subscribe(31, trigger, action).pdu.type().value);
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, subscribe(32, trigger, action).pdu.type().value);
  EXPECT_EQ(service->stats().nof_streams, 1U);

  auto snapshot = make_snapshot();
  run_slot(600, *snapshot);
  ASSERT_TRUE(wait_for_indications(2));
  const ric_ind_s& a = indication_of(client.tx_pdus[0]);
  const ric_ind_s& b = indication_of(client.tx_pdus[1]);
  EXPECT_NE(a->ric_request_id.ric_requestor_id, b->ric_request_id.ric_requestor_id);
  EXPECT_EQ(to_octets(a->ric_ind_msg), to_octets(b->ric_ind_msg));
  EXPECT_EQ(to_octets(a->ric_ind_hdr), to_octets(b->ric_ind_hdr));
  EXPECT_EQ(service->stats().nof_collections, 1U);
}

// A subscription to the copy of CSI is answered with one RIC Indication per arrival, whose header names the
// condition of the trigger.
TEST_F(e2sm_llc_test, csi_copy_subscription_yields_an_indication_per_arrival)
{
  connect();
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome,
            subscribe(41, golden("event_trigger_csi_any_ue"), golden("action_definition_csi")).pdu.type().value);
  ASSERT_TRUE(seams::armed(seams::seam_id::uci_csi_raw));
  plane->cells[0].start_slot(100 * 20 + 12);

  seams::uci_csi_raw_record record{};
  record.du_ue_index    = 1;
  record.rnti           = 0x4602;
  record.report_cfg_id  = 0;
  record.channel        = seams::uci_csi_raw_record::channel_pucch;
  record.part1_nof_bits = 7;
  record.part1[0]       = 0xb4;
  seams::seam_point where;
  where.cell       = 0;
  where.rnti       = 0x4602;
  where.sfn        = 100;
  where.slot       = 8;
  where.numerology = 1;
  seams::emit(record, where);

  ASSERT_TRUE(wait_for_indications(1));
  const ric_ind_s& ind = indication_of(client.tx_pdus[0]);
  EXPECT_EQ(ind->ric_request_id.ric_requestor_id, 41U);
  EXPECT_EQ(ind->ric_ind_type.value, ric_ind_type_e::report);
  e2sm_llc_ind_hdr_s header;
  ASSERT_TRUE(unpack_llc(header, to_octets(ind->ric_ind_hdr)));
  EXPECT_EQ(header.ric_event_trigger_condition_id, 1U);
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, to_octets(ind->ric_ind_msg)));
  const auto& format1 = std::get<e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats);
  EXPECT_EQ(format1.slot_time_stamp.slot_info.sfn, 100);
  EXPECT_EQ(format1.slot_time_stamp.slot_info.slot_index, 8);
  const auto& csi = std::get<csi_s>(format1.lower_layers_info_type);
  ASSERT_EQ(csi.csi_ue_id_list.size(), 1U);
  EXPECT_EQ(csi.csi_ue_id_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
  EXPECT_EQ(csi.csi_ue_id_list[0].ch_carrying_uci, csi_ue_id_item_s::ch_carrying_uci_e::pucch);
  EXPECT_EQ(csi.csi_ue_id_list[0].csi_report_list[0].csi_report_cfg_id, 0);
  EXPECT_EQ(csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1.nof_bits, 7U);
  EXPECT_EQ(csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1.octets, (std::vector<uint8_t>{0xb4}));

  unsubscribe(41);
  EXPECT_FALSE(seams::armed(seams::seam_id::uci_csi_raw));
}

// An SRS copy is sent in one RIC Indication when it fits one E2AP PDU. A larger one is not split, since the
// SRS information element names neither its antennas nor its symbols: it is not sent, and counted.
TEST_F(e2sm_llc_test, srs_copy_subscription_sends_what_fits_one_e2ap_pdu)
{
  connect();
  // The DU UE manager made UE 1 with C-RNTI 0x4602: gNB-CU UE F1AP ID 101.
  seams::ue_identity_record identity{};
  identity.source = seams::ue_identity_record::source_du;
  identity.valid  = seams::ue_identity_record::valid_du_ue_index | seams::ue_identity_record::valid_crnti |
                   seams::ue_identity_record::valid_pcell_index;
  identity.du_ue_index = 1;
  identity.crnti       = 0x4602;
  seams::emit(identity);
  e2sm_llc_event_trigger_s trigger;
  trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>().msg_list.push_back(
      {4, lower_layers_info_type_e::srs, std::nullopt, std::nullopt});
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome,
            subscribe(43, pack_llc(trigger), golden("action_definition_srs")).pdu.type().value);
  ASSERT_TRUE(seams::armed(seams::seam_id::srs_raw));
  plane->cells[0].start_slot(100 * 20 + 12);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  // The copy of a reception of 273 PRBs of nof_ports receive ports and nof_symbols symbols.
  const auto emit_srs = [](unsigned nof_ports, unsigned nof_symbols) {
    seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
    ASSERT_NE(area, nullptr);
    const size_t bytes = static_cast<size_t>(nof_ports) * nof_symbols * 273 * 12 * 4;
    auto         held  = area->acquire(bytes);
    ASSERT_TRUE(held.has_value());
    std::memset(held->bytes.data(), 0x3c, bytes);
    area->publish(*held);
    seams::srs_raw_record record{};
    record.bulk_slot       = held->slot;
    record.bulk_generation = held->generation;
    record.bulk_bytes      = static_cast<uint32_t>(bytes);
    record.nof_prbs        = 273;
    record.grid_prbs       = 273;
    record.start_symbol    = 14 - nof_symbols;
    record.nof_symbols     = static_cast<uint8_t>(nof_symbols);
    record.nof_rx_ports    = static_cast<uint8_t>(nof_ports);
    record.flags           = seams::srs_raw_record::flag_whole_carrier;
    seams::seam_point where;
    where.cell       = 0;
    where.rnti       = 0x4602;
    where.sfn        = 100;
    where.slot       = 8;
    where.numerology = 1;
    ASSERT_TRUE(seams::try_emit(record, where));
  };
  // Block floating point of 9 bits: 4 x 1 x 273 PRBs is about 30 kB, 8 x 4 x 273 PRBs about 245 kB.
  emit_srs(8, 4);
  emit_srs(4, 1);

  ASSERT_TRUE(wait_for_indications(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  const ric_ind_s& ind = indication_of(client.tx_pdus[0]);
  EXPECT_EQ(ind->ric_request_id.ric_requestor_id, 43U);
  e2sm_llc_ind_hdr_s header;
  ASSERT_TRUE(unpack_llc(header, to_octets(ind->ric_ind_hdr)));
  EXPECT_EQ(header.ric_event_trigger_condition_id, 4U);
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, to_octets(ind->ric_ind_msg)));
  EXPECT_GT(ind->ric_ind_msg.size(), 30000U);
  const auto& srs =
      std::get<srs_s>(std::get<e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats).lower_layers_info_type);
  ASSERT_EQ(srs.srs_receive_ant_list.size(), 4U);
  ASSERT_EQ(srs.srs_receive_ant_list[3].srs_symbol_list.size(), 1U);
  EXPECT_EQ(srs.srs_receive_ant_list[3].srs_symbol_list[0].raw_srs.length(), 4U + 273U * 28U);
  // The whole E2AP PDU of the indication fits the SCTP gateway.
  {
    byte_buffer   packed;
    asn1::bit_ref bref(packed);
    ASSERT_EQ(asn1::pack(bref, client.tx_pdus[0].pdu), asn1::OCUDUASN_SUCCESS);
    EXPECT_LE(packed.length(), 65535U);
  }
  EXPECT_EQ(service->stats().nof_oversized_reports, 1U);
  EXPECT_EQ(service->stats().nof_srs_copies, 2U);

  unsubscribe(43);
  EXPECT_FALSE(seams::armed(seams::seam_id::srs_raw));
}

// What is not implemented is refused with the cause that E2AP has for it, and leaves no subscription behind.
TEST_F(e2sm_llc_test, unsupported_requests_are_refused_with_a_cause)
{
  connect();
  const auto rlc_action = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status});

  // An event trigger for SRS and CSI: the copy of an action is of one type.
  e2sm_llc_event_trigger_s srs;
  auto&                    event = srs.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>();
  event.msg_list.push_back({1, lower_layers_info_type_e::srs, std::nullopt, logical_or_e::true_value});
  event.msg_list.push_back({2, lower_layers_info_type_e::csi, std::nullopt, std::nullopt});
  e2_message answer = subscribe(51, pack_llc(srs), golden("action_definition_srs"));
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);
  const auto& failure = answer.pdu.unsuccessful_outcome().value.ric_sub_fail();
  ASSERT_EQ(failure->cause.type().value, cause_c::types_opts::ric_request);
  EXPECT_EQ(failure->cause.ric_request().value, cause_ric_request_e::event_trigger_not_supported);

  // Octets that are no event trigger definition.
  answer = subscribe(52, {0xff, 0xff}, rlc_action);
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::event_trigger_not_supported);

  // The copy of SRS under a trigger that is served.
  answer = subscribe(53, golden("event_trigger_csi_any_ue"), golden("action_definition_srs"));
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::action_not_supported);

  // The DL PDCP buffer status, which a DU does not have.
  answer = subscribe(54, periodic_trigger(10), golden("action_definition_all_measurements"));
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::action_not_supported);

  // REPORT style 1 under the periodic trigger of style 2.
  answer = subscribe(55, periodic_trigger(10), golden("action_definition_csi"));
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);

  // An INSERT or POLICY action: the service model has neither service.
  answer = subscribe(56, periodic_trigger(10), rlc_action, ric_action_type_e::insert);
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);
  answer = subscribe(57, periodic_trigger(10), rlc_action, ric_action_type_e::policy);
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, answer.pdu.type().value);

  // Nothing was reserved, and a valid request is served afterwards under an identifier that was refused before.
  EXPECT_EQ(service->stats().nof_streams, 0U);
  EXPECT_TRUE(plane->cells[0].periods.empty());
  answer = subscribe(51, periodic_trigger(10), rlc_action);
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, answer.pdu.type().value);
  EXPECT_EQ(service->stats().nof_streams, 1U);
}

// A RIC Control Request for the function is answered with a failure: no CONTROL service is implemented.
TEST_F(e2sm_llc_test, control_requests_are_refused)
{
  connect();
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  ric_ctrl_request_s& req              = msg.pdu.init_msg().value.ric_ctrl_request();
  req->ran_function_id                 = ran_function_id;
  req->ric_request_id.ric_requestor_id = 3;
  req->ric_request_id.ric_instance_id  = 4;
  req->ric_ctrl_hdr                    = to_buffer({0x00, 0x01, 0x01, 0x00, 0x00, 0x00});
  req->ric_ctrl_msg                    = to_buffer({0x00});
  req->ric_ctrl_ack_request_present    = true;
  req->ric_ctrl_ack_request.value      = ric_ctrl_ack_request_e::ack;
  rx(msg);
  ASSERT_EQ(1U, client.tx_pdus.size());
  EXPECT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, client.tx_pdus[0].pdu.type().value);
}

#ifdef OCUDU_E2_BULK_TEST
#include "ocudu/dapp/e3/data_channel_client.h"

namespace {

/// Emits an SRS reception of 273 PRBs of the given receive ports and symbols for UE 1 (C-RNTI 0x4602).
void emit_srs_reception(unsigned nof_ports, unsigned nof_symbols, uint8_t fill)
{
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  ASSERT_NE(area, nullptr);
  const size_t bytes = static_cast<size_t>(nof_ports) * nof_symbols * 273 * 12 * 4;
  auto         held  = area->acquire(bytes);
  ASSERT_TRUE(held.has_value());
  std::memset(held->bytes.data(), fill, bytes);
  area->publish(*held);
  seams::srs_raw_record record{};
  record.bulk_slot       = held->slot;
  record.bulk_generation = held->generation;
  record.bulk_bytes      = static_cast<uint32_t>(bytes);
  record.nof_prbs        = 273;
  record.grid_prbs       = 273;
  record.start_symbol    = 14 - nof_symbols;
  record.nof_symbols     = static_cast<uint8_t>(nof_symbols);
  record.nof_rx_ports    = static_cast<uint8_t>(nof_ports);
  record.flags           = seams::srs_raw_record::flag_whole_carrier;
  seams::seam_point where;
  where.cell       = 0;
  where.rnti       = 0x4602;
  where.sfn        = 100;
  where.slot       = 8;
  where.numerology = 1;
  ASSERT_TRUE(seams::try_emit(record, where));
}

} // namespace

// The SRS copy of 8 receive ports and 4 symbols, about 245 kB and beyond any E2AP PDU, reaches a co-located RIC
// by reference, with the octets that an in-band indication would carry.
TEST_F(e2sm_llc_test, an_srs_copy_too_large_for_e2_reaches_a_co_located_ric_by_reference)
{
  e2_bulk_plane_config plane_cfg;
  plane_cfg.rows          = 4;
  plane_cfg.row_bytes     = 1024 * 1024;
  plane_cfg.row_retention = std::chrono::microseconds{0};
  std::string detail;
  bulk_plane = create_e2_bulk_plane(plane_cfg, &detail);
  ASSERT_NE(bulk_plane, nullptr) << detail;
  connect();
  seams::ue_identity_record identity{};
  identity.source = seams::ue_identity_record::source_du;
  identity.valid  = seams::ue_identity_record::valid_du_ue_index | seams::ue_identity_record::valid_crnti |
                   seams::ue_identity_record::valid_pcell_index;
  identity.du_ue_index = 1;
  identity.crnti       = 0x4602;
  seams::emit(identity);
  e2sm_llc_event_trigger_s trigger;
  trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>().msg_list.push_back(
      {4, lower_layers_info_type_e::srs, std::nullopt, std::nullopt});
  // The RIC asks for every SRS copy of 64 kB or more by reference.
  const std::vector<uint8_t> action = encode_e2_bulk_action_definition({64 * 1024, golden("action_definition_srs")});
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, subscribe(43, pack_llc(trigger), action).pdu.type().value);
  ASSERT_TRUE(seams::armed(seams::seam_id::srs_raw));
  plane->cells[0].start_slot(100 * 20 + 12);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));

  // A copy of 4 ports and 1 symbol travels in band; the header offers the data channel.
  emit_srs_reception(4, 1, 0x3c);
  ASSERT_TRUE(wait_for_indications(1));
  std::optional<e2_bulk_indication_header> header =
      decode_e2_bulk_indication_header(to_octets(indication_of(client.tx_pdus[0])->ric_ind_hdr));
  ASSERT_TRUE(header.has_value());
  const e2_bulk_data_channel offer = *std::get<e2_bulk_in_band>(header->delivery).data_channel;
  e2sm_llc_ind_hdr_s         llc_header;
  ASSERT_TRUE(unpack_llc(llc_header, header->indication_header));
  EXPECT_EQ(llc_header.ric_event_trigger_condition_id, 4U);
  const std::vector<uint8_t> in_band_small = to_octets(indication_of(client.tx_pdus[0])->ric_ind_msg);
  client.tx_pdus.clear();

  dapp::e3::e3_data_channel_client reader;
  ASSERT_EQ(reader.connect(offer.path, offer.token, offer.peer_identifier), "");
  // The node serves the hello on the worker of the plane.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  // The large copy: by reference. Its row decodes as the E2SM-LLC indication message of 8 receive ports.
  emit_srs_reception(8, 4, 0x5a);
  ASSERT_TRUE(wait_for_indications(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  const ric_ind_s& ind = indication_of(client.tx_pdus[0]);
  EXPECT_EQ(ind->ric_ind_msg.size(), 0U);
  header = decode_e2_bulk_indication_header(to_octets(ind->ric_ind_hdr));
  ASSERT_TRUE(header.has_value());
  ASSERT_TRUE(std::holds_alternative<e2_bulk_reference>(header->delivery));
  const e2_bulk_reference& reference = std::get<e2_bulk_reference>(header->delivery);
  EXPECT_GT(reference.byte_length, 200000U);
  reader.poll(100);
  const dapp::e3::e3_region_mapping* mapping = reader.region(reference.region_name);
  ASSERT_NE(mapping, nullptr) << reader.error();
  std::vector<uint8_t> row(reference.byte_length);
  ASSERT_TRUE(mapping->read(
      reference.row_index, reference.byte_offset, reference.byte_length, reference.generation, row.data()));
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, row));
  const auto& srs =
      std::get<srs_s>(std::get<e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats).lower_layers_info_type);
  ASSERT_EQ(srs.srs_receive_ant_list.size(), 8U);
  ASSERT_EQ(srs.srs_receive_ant_list[7].srs_symbol_list.size(), 4U);
  EXPECT_EQ(service->stats().nof_oversized_reports, 0U);
  EXPECT_FALSE(in_band_small.empty());

  unsubscribe(43);
  EXPECT_EQ(bulk_plane->stats().live_regions, 0U);
}
#endif
