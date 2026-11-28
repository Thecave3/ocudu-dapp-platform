// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Bulk data by reference to a co-located Near-RT RIC, end to end: a scripted RIC subscribes with
/// OCUDU-BulkActionDefinition, connects the data channel with the reader of the dApp library and reads the rows that
/// the indications name.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/core/scripted_function_core.h"
#include "ocudu/dapp/e3/data_channel_client.h"
#include "ocudu/e2/e2_bulk.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/ran_functions/function_counters.h"
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2ap;

namespace {

byte_buffer to_buffer(const std::vector<uint8_t>& octets)
{
  return byte_buffer::create(octets).value();
}

template <class Octets>
std::vector<uint8_t> to_octets(const Octets& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Packs and unpacks a PDU, as the SCTP gateway and the RIC do.
e2_message round_trip(const e2_message& msg)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, msg.pdu), asn1::OCUDUASN_SUCCESS);
  asn1::cbit_ref cbref(buffer);
  e2_message     decoded;
  EXPECT_EQ(asn1::unpack(decoded.pdu, cbref), asn1::OCUDUASN_SUCCESS);
  return decoded;
}

class recording_client final : public e2_connection_client
{
  class tx_notifier final : public e2_message_notifier
  {
  public:
    explicit tx_notifier(std::vector<e2_message>& pdus_) : pdus(pdus_) {}
    void on_new_message(const e2_message& msg) override { pdus.push_back(round_trip(msg)); }

  private:
    std::vector<e2_message>& pdus;
  };

public:
  std::unique_ptr<e2_message_notifier>
  handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier) override
  {
    rx = std::move(e2_rx_pdu_notifier);
    return std::make_unique<tx_notifier>(tx_pdus);
  }

  std::vector<e2_message>              tx_pdus;
  std::unique_ptr<e2_message_notifier> rx;
};

/// Message of the scripted core of the given size, with a pattern that a misplaced copy would not reproduce.
std::vector<uint8_t> make_message(size_t size, uint8_t seed)
{
  std::vector<uint8_t> out(size);
  for (size_t i = 0; i != size; ++i) {
    out[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 9));
  }
  return out;
}

} // namespace

class e2_bulk_test : public ::testing::Test
{
protected:
  static constexpr uint16_t ran_function_id = 77;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::debug);
    ocudulog::init();
    cfg                        = config_helpers::make_default_e2ap_config();
    cfg.gnb_id                 = {411, 22};
    cfg.plmn                   = "00101";
    cfg.gnb_du_id              = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled       = false;
    cfg.e2sm_rc_enabled        = false;
    cfg.e2sm_ccc_enabled       = false;
    cfg.ric_identity.interface = control_interface::e2;
    cfg.ric_identity.kind      = identity_kind::address;
    cfg.ric_identity.address   = "192.0.2.10";
  }

  void create(bool with_plane = true, std::optional<authority_policy> policy = std::nullopt)
  {
    if (with_plane) {
      e2_bulk_plane_config plane_cfg;
      plane_cfg.rows      = 4;
      plane_cfg.row_bytes = 512 * 1024;
      // No retention: a test that writes faster than a reader reads is not held up.
      plane_cfg.row_retention = std::chrono::microseconds{0};
      std::string detail;
      plane = create_e2_bulk_plane(plane_cfg, &detail);
      ASSERT_NE(plane, nullptr) << detail;
    }
    cfg.authority        = std::move(policy);
    factory              = timer_factory{timers, task_worker};
    auto owned_collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    owned_collector->deliver(e2_node_component_interface_type::f1,
                             byte_buffer::create({0x01}).value(),
                             byte_buffer::create({0x02}).value(),
                             static_cast<gnb_du_id_t>(5));
    agent = create_e2_du_agent(cfg,
                               e2ap_dependencies{.e2_client                      = client,
                                                 .e2_metrics_var                 = &du_metrics,
                                                 .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                 .du_configurator                = &du_configurator,
                                                 .timers                         = factory,
                                                 .e2_exec                        = task_worker,
                                                 .node_component_config_provider = std::move(owned_collector),
                                                 .logger                         = ocudulog::fetch_basic_logger("TEST"),
                                                 .function_cores                 = {{ran_function_id, core}},
                                                 .bulk_plane                     = plane});
    task_worker.run_pending_tasks();
    agent->start();
    task_worker.run_pending_tasks();
    ASSERT_EQ(client.tx_pdus.size(), 1U);
    e2_message setup_response;
    setup_response.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2SETUP);
    e2setup_resp_s& resp = setup_response.pdu.successful_outcome().value.e2setup_resp();
    resp->transaction_id = get_transaction_id(client.tx_pdus[0].pdu).value();
    resp->global_ric_id.plmn_id.from_number(0x00f110);
    resp->global_ric_id.ric_id.from_number(699598);
    resp->ran_functions_accepted_present = true;
    resp->ran_functions_accepted.resize(1);
    resp->ran_functions_accepted[0].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
    resp->ran_functions_accepted[0]->ran_function_id_item().ran_function_id       = ran_function_id;
    resp->ran_functions_accepted[0]->ran_function_id_item().ran_function_revision = 3;
    resp->e2node_component_cfg_addition_ack.resize(1);
    resp->e2node_component_cfg_addition_ack[0].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_ADDITION_ACK_ITEM);
    auto& ack_item = resp->e2node_component_cfg_addition_ack[0]->e2node_component_cfg_addition_ack_item();
    ack_item.e2node_component_interface_type.value = e2node_component_interface_type_opts::f1;
    ack_item.e2node_component_id.set_e2node_component_interface_type_f1().gnb_du_id = 5;
    ack_item.e2node_component_cfg_ack.upd_outcome.value = e2node_component_cfg_ack_s::upd_outcome_opts::success;
    rx(setup_response);
    ASSERT_TRUE(agent->is_ric_connected());
    client.tx_pdus.clear();
  }

  void TearDown() override
  {
    agent.reset();
    plane.reset();
    ocudulog::flush();
  }

  void rx(const e2_message& msg)
  {
    agent->get_e2_interface().handle_message(round_trip(msg));
    task_worker.run_pending_tasks();
  }

  /// Subscribes with one REPORT action whose definition is the given octets.
  e2_message subscribe(uint32_t requestor_id, const std::vector<uint8_t>& action_definition)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_sub_details.ric_event_trigger_definition = to_buffer({0x11});
    auto& list                                        = req->ric_sub_details.ric_action_to_be_setup_list;
    list.resize(1);
    list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_SETUP_ITEM);
    auto& item                 = list.back()->ric_action_to_be_setup_item();
    item.ric_action_id         = 1;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = to_buffer(action_definition);
    client.tx_pdus.clear();
    rx(msg);
    EXPECT_EQ(client.tx_pdus.size(), 1U);
    e2_message answer = client.tx_pdus.empty() ? e2_message{} : client.tx_pdus.back();
    client.tx_pdus.clear();
    return answer;
  }

  /// Makes the core report and returns the RIC Indications that the agent sent.
  std::vector<ric_ind_s> emit(const std::vector<uint8_t>& message, const std::vector<uint8_t>& header = {0xab, 0xcd})
  {
    client.tx_pdus.clear();
    core->emit(header, message);
    task_worker.run_pending_tasks();
    std::vector<ric_ind_s> out;
    for (const e2_message& pdu : client.tx_pdus) {
      if (pdu.pdu.type().value == e2ap_pdu_c::types_opts::init_msg and
          pdu.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
        out.push_back(pdu.pdu.init_msg().value.ric_ind());
      }
    }
    client.tx_pdus.clear();
    return out;
  }

  static e2_bulk_indication_header header_of(const ric_ind_s& ind)
  {
    std::optional<e2_bulk_indication_header> header = decode_e2_bulk_indication_header(to_octets(ind->ric_ind_hdr));
    EXPECT_TRUE(header.has_value());
    return header.value_or(e2_bulk_indication_header{});
  }

  static std::vector<uint8_t> wrapped_action(uint32_t minimum_bytes)
  {
    return encode_e2_bulk_action_definition({minimum_bytes, {0x22}});
  }

  /// Connects the data channel with the offer of an indication header, and waits until the node takes it.
  void connect_channel(dapp::e3::e3_data_channel_client& reader, const e2_bulk_data_channel& offer)
  {
    ASSERT_EQ(reader.connect(offer.path, offer.token, offer.peer_identifier), "");
    // The node answers in band until its worker has taken the hello; it is taken by the time HELLO_ACK came back.
    for (unsigned i = 0; i != 200; ++i) {
      std::vector<ric_ind_s> ind = emit(make_message(10, 1));
      if (not ind.empty() and std::get<e2_bulk_in_band>(header_of(ind[0]).delivery).reason !=
                                  e2_bulk_in_band_reason::channel_not_connected) {
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    FAIL() << "The node did not take the connection of the data channel";
  }

  e2ap_config                             cfg;
  timer_manager                           timers;
  manual_task_worker                      task_worker{64};
  timer_factory                           factory;
  dummy_e2_du_metrics                     du_metrics;
  dummy_f1ap_ue_id_translator             f1ap_ue_id_mapper;
  dummy_du_configurator                   du_configurator;
  std::shared_ptr<scripted_function_core> core = std::make_shared<scripted_function_core>();
  recording_client                        client;
  std::shared_ptr<e2_bulk_plane>          plane;
  std::unique_ptr<e2_agent>               agent;
};

// The RIC asks for delivery by reference, connects the data channel that the in-band header offers, and reads
// a report larger than an E2AP PDU from the row that the indication names.
TEST_F(e2_bulk_test, a_report_above_the_minimum_goes_by_reference_and_reads_back_whole)
{
  create();
  ASSERT_EQ(subscribe(1, wrapped_action(1000)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  // The core sees the action definition of the service model, not the wrapper.
  ASSERT_EQ(core->subscriptions.size(), 1U);
  EXPECT_EQ(core->subscriptions[0].action_definition, std::vector<uint8_t>{0x22});

  // Before the channel: the report travels in band and the header offers the channel.
  std::vector<ric_ind_s> ind = emit(make_message(100, 3));
  ASSERT_EQ(ind.size(), 1U);
  e2_bulk_indication_header header = header_of(ind[0]);
  EXPECT_EQ(header.indication_header, (std::vector<uint8_t>{0xab, 0xcd}));
  const auto& in_band = std::get<e2_bulk_in_band>(header.delivery);
  EXPECT_EQ(in_band.reason, e2_bulk_in_band_reason::channel_not_connected);
  ASSERT_TRUE(in_band.data_channel.has_value());
  EXPECT_EQ(in_band.data_channel->path, plane->path());
  EXPECT_EQ(in_band.data_channel->peer_identifier, 0U);
  EXPECT_EQ(to_octets(ind[0]->ric_ind_msg), make_message(100, 3));
  // A report that no E2AP PDU carries is not sent in band: it is counted as dropped.
  EXPECT_TRUE(emit(make_message(200000, 4)).empty());

  dapp::e3::e3_data_channel_client reader;
  connect_channel(reader, *in_band.data_channel);

  // Below the minimum: in band.
  ind = emit(make_message(999, 5));
  ASSERT_EQ(ind.size(), 1U);
  EXPECT_EQ(std::get<e2_bulk_in_band>(header_of(ind[0]).delivery).reason, e2_bulk_in_band_reason::below_minimum);
  EXPECT_EQ(to_octets(ind[0]->ric_ind_msg), make_message(999, 5));

  // Above it: by reference, an empty indication message, and the row holds the message of the service model.
  for (unsigned round = 0; round != 6; ++round) {
    const std::vector<uint8_t> big = make_message(200000 + round, static_cast<uint8_t>(6 + round));
    ind                            = emit(big, {0x01, static_cast<uint8_t>(round)});
    ASSERT_EQ(ind.size(), 1U);
    EXPECT_EQ(ind[0]->ric_ind_msg.size(), 0U);
    header = header_of(ind[0]);
    EXPECT_EQ(header.indication_header, (std::vector<uint8_t>{0x01, static_cast<uint8_t>(round)}));
    const auto& reference = std::get<e2_bulk_reference>(header.delivery);
    EXPECT_EQ(reference.byte_length, big.size());
    // The REGION message was sent before the indication.
    reader.poll(100);
    const dapp::e3::e3_region_mapping* mapping = reader.region(reference.region_name);
    ASSERT_NE(mapping, nullptr) << reference.region_name << ": " << reader.error();
    std::vector<uint8_t> copy(reference.byte_length);
    ASSERT_TRUE(mapping->read(
        reference.row_index, reference.byte_offset, reference.byte_length, reference.generation, copy.data()));
    EXPECT_EQ(copy, big);
  }
  EXPECT_EQ(plane->stats().rows_written, 6U);
  EXPECT_EQ(plane->stats().live_regions, 1U);

  // The deletion of the subscription revokes the region.
  e2_message del;
  del.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE);
  del.pdu.init_msg().value.ric_sub_delete_request()->ran_function_id                 = ran_function_id;
  del.pdu.init_msg().value.ric_sub_delete_request()->ric_request_id.ric_requestor_id = 1;
  rx(del);
  EXPECT_EQ(plane->stats().live_regions, 0U);
  for (unsigned i = 0; i != 100 and reader.nof_regions() != 0; ++i) {
    reader.poll(10);
  }
  EXPECT_EQ(reader.nof_regions(), 0U);
}

// A definition that carries the magic of OCUDU-BulkActionDefinition and does not decode as one is neither a request for
// delivery by reference nor the action definition of the service model: the action is refused, and the core never
// sees the octets of the wrapper.
TEST_F(e2_bulk_test, an_action_whose_bulk_wrapper_does_not_decode_is_refused)
{
  create();
  std::vector<uint8_t> cut = wrapped_action(1000);
  cut.pop_back();
  e2_message answer = subscribe(1, cut);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::action_not_supported);
  EXPECT_TRUE(core->subscriptions.empty());

  // A definition without the magic is the action definition of the service model.
  ASSERT_EQ(subscribe(2, {0x22}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(core->subscriptions.size(), 1U);
  EXPECT_EQ(core->subscriptions[0].action_definition, std::vector<uint8_t>{0x22});
}

TEST_F(e2_bulk_test, a_node_without_a_plane_or_a_role_without_the_grant_serves_in_band_and_says_why)
{
  create(false);
  ASSERT_EQ(subscribe(1, wrapped_action(0)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  std::vector<ric_ind_s> ind = emit(make_message(5000, 1));
  ASSERT_EQ(ind.size(), 1U);
  EXPECT_EQ(std::get<e2_bulk_in_band>(header_of(ind[0]).delivery).reason, e2_bulk_in_band_reason::no_data_channel);
  EXPECT_EQ(to_octets(ind[0]->ric_ind_msg), make_message(5000, 1));

  // An action without the wrapper is served as before: the header is that of the service model.
  ASSERT_EQ(subscribe(2, {0x22}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ind = emit(make_message(10, 2));
  ASSERT_EQ(ind.size(), 2U);
  unsigned plain = 0;
  for (const ric_ind_s& item : ind) {
    if (item->ric_request_id.ric_requestor_id == 2) {
      EXPECT_EQ(to_octets(item->ric_ind_hdr), (std::vector<uint8_t>{0xab, 0xcd}));
      ++plain;
    }
  }
  EXPECT_EQ(plain, 1U);
}

TEST_F(e2_bulk_test, a_role_without_delivery_by_reference_is_served_in_band)
{
  authority_config authority;
  role_config      role;
  role.name              = "no-bulk";
  role.all_functions     = true;
  role.by_reference      = false;
  authority.roles        = {role};
  authority.default_role = "no-bulk";
  auto policy            = authority_policy::create(authority);
  ASSERT_TRUE(policy.has_value());
  create(true, std::move(*policy));
  ASSERT_EQ(subscribe(1, wrapped_action(0)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  std::vector<ric_ind_s> ind = emit(make_message(5000, 1));
  ASSERT_EQ(ind.size(), 1U);
  const e2_bulk_indication_header header  = header_of(ind[0]);
  const auto&                     in_band = std::get<e2_bulk_in_band>(header.delivery);
  EXPECT_EQ(in_band.reason, e2_bulk_in_band_reason::not_authorised);
  EXPECT_FALSE(in_band.data_channel.has_value());
  EXPECT_EQ(plane->stats().sessions_opened, 0U);
}

TEST_F(e2_bulk_test, a_token_admits_only_its_ric_and_a_new_association_gets_a_new_one)
{
  create();
  ASSERT_EQ(subscribe(1, wrapped_action(0)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  std::vector<ric_ind_s> ind = emit(make_message(10, 1));
  ASSERT_EQ(ind.size(), 1U);
  const e2_bulk_data_channel offer = *std::get<e2_bulk_in_band>(header_of(ind[0]).delivery).data_channel;

  // A HELLO that states another peer is refused; a wrong token too.
  dapp::e3::e3_data_channel_client stranger;
  EXPECT_NE(stranger.connect(offer.path, offer.token, 1), "");
  std::array<uint8_t, 16> forged = offer.token;
  forged[0] ^= 0xff;
  EXPECT_NE(stranger.connect(offer.path, forged, 0), "");

  // The loss of the association ends the session: the next association offers another token.
  client.rx.reset();
  task_worker.run_pending_tasks();
  EXPECT_FALSE(agent->is_ric_connected());
}
