// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of an E2 node that connects to several Near-RT RICs, of the RIC Subscription Audit and of the
/// E2 Connection Update with several TNL associations, between scripted RICs and a scripted RAN function core.
///
/// Every PDU that the agent sends, and every PDU that a scripted RIC sends, goes through the E2AP codec: it is packed,
/// unpacked and packed again, and both encodings must be equal.

#include "lib/du/du_high/adapters/f1_setup_e2_adapter.h"
#include "lib/e2/common/e2_association_set.h"
#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/core/scripted_function_core.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/function_counters.h"
#include <deque>
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2ap;

namespace {

std::vector<uint8_t> pack_pdu(const e2_message& msg)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, msg.pdu), asn1::OCUDUASN_SUCCESS)
      << "E2AP codec cannot pack " << msg.pdu.type().to_string() << "." << get_message_type_str(msg.pdu);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

e2_message round_trip(const e2_message& msg)
{
  std::vector<uint8_t> octets = pack_pdu(msg);
  byte_buffer          buffer = byte_buffer::create(octets).value();
  asn1::cbit_ref       bref(buffer);
  e2_message           decoded;
  EXPECT_EQ(asn1::unpack(decoded.pdu, bref), asn1::OCUDUASN_SUCCESS);
  EXPECT_EQ(pack_pdu(decoded), octets) << "E2AP codec round trip of " << msg.pdu.type().to_string();
  return decoded;
}

byte_buffer to_buffer(const std::vector<uint8_t>& octets)
{
  return byte_buffer::create(octets).value();
}

/// Sender of one association of a scripted RIC: it keeps every PDU after a codec round trip.
class recording_tx final : public e2_message_notifier
{
public:
  explicit recording_tx(std::vector<e2_message>& pdus_) : pdus(pdus_) {}
  void on_new_message(const e2_message& msg) override { pdus.push_back(round_trip(msg)); }

private:
  std::vector<e2_message>& pdus;
};

/// One Near-RT RIC: its first association and the ones that E2 Connection Update adds.
class recording_ric_client final : public e2_connection_client
{
public:
  struct additional_association {
    std::string                          address;
    std::optional<uint16_t>              port;
    std::unique_ptr<e2_message_notifier> rx;
    std::vector<e2_message>              pdus;
  };

  std::unique_ptr<e2_message_notifier>
  handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier) override
  {
    rx = std::move(e2_rx_pdu_notifier);
    return std::make_unique<recording_tx>(tx_pdus);
  }

  std::unique_ptr<e2_message_notifier>
  handle_e2_additional_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier,
                                          const std::string&                   address,
                                          std::optional<uint16_t>              port) override
  {
    if (refuse_additional) {
      return nullptr;
    }
    additional.push_back({address, port, std::move(e2_rx_pdu_notifier), {}});
    return std::make_unique<recording_tx>(additional.back().pdus);
  }

  std::optional<std::string> local_address() const override { return local; }

  std::vector<e2_message>              tx_pdus;
  std::unique_ptr<e2_message_notifier> rx;
  std::optional<std::string>           local = std::string("192.0.2.200");
  std::deque<additional_association>   additional;
  bool                                 refuse_additional = false;
};

/// Connection of a node to several scripted RICs.
class multi_ric_client final : public e2_connection_client
{
public:
  explicit multi_ric_client(std::vector<recording_ric_client*> rics_) : rics(std::move(rics_)) {}

  std::unique_ptr<e2_message_notifier>
  handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier) override
  {
    return rics.front()->handle_e2_connection_request(std::move(e2_rx_pdu_notifier));
  }
  unsigned              nof_rics() const override { return static_cast<unsigned>(rics.size()); }
  e2_connection_client& ric_client(unsigned index) override { return *rics.at(index); }

private:
  std::vector<recording_ric_client*> rics;
};

/// E3 side of E2SM-DAPP whose set of dApps a test changes.
class scripted_dapp_bridge final : public e2sm_dapp_e3_bridge
{
public:
  void add_observer(e2sm_dapp_e3_observer& observer) override { observers.push_back(&observer); }
  void remove_observer(e2sm_dapp_e3_observer& observer) override
  {
    observers.erase(std::remove(observers.begin(), observers.end(), &observer), observers.end());
  }
  std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() override { return subscriptions; }
  void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) override {}

  void set_subscriptions(std::vector<e2sm_dapp_e3_subscription> subs)
  {
    subscriptions = std::move(subs);
    for (auto* observer : observers) {
      observer->on_dapp_set_changed();
    }
  }

  std::vector<e2sm_dapp_e3_observer*>    observers;
  std::vector<e2sm_dapp_e3_subscription> subscriptions;
};

/// Returns the RAN function IDs that an E2 Setup Request announces, in their order.
std::vector<uint16_t> announced_ids(const e2_message& setup_request)
{
  std::vector<uint16_t> ids;
  for (const auto& item : setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added) {
    ids.push_back(item.value().ran_function_item().ran_function_id);
  }
  return ids;
}

/// Returns the RAN Function Definition of a function that an E2 Setup Request announces, or nothing.
std::optional<std::vector<uint8_t>> announced_definition(const e2_message& setup_request, uint16_t id)
{
  for (const auto& item : setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added) {
    const ran_function_item_s& function = item.value().ran_function_item();
    if (function.ran_function_id == id) {
      return std::vector<uint8_t>(function.ran_function_definition.begin(), function.ran_function_definition.end());
    }
  }
  return std::nullopt;
}

/// TNL information of an IPv4 endpoint.
tnl_info_s make_tnl(std::array<uint8_t, 4> address, std::optional<uint16_t> port)
{
  tnl_info_s tnl;
  tnl.tnl_address.resize(32);
  // The bit string holds its octets in the reverse of the network order.
  std::reverse_copy(address.begin(), address.end(), tnl.tnl_address.data());
  if (port.has_value()) {
    tnl.tnl_port_present = true;
    tnl.tnl_port.from_number(*port);
  }
  return tnl;
}

} // namespace

class e2_multi_ric_test : public ::testing::Test
{
protected:
  static constexpr uint16_t ran_function_id = 77;
  static constexpr unsigned nof_rics        = 2;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::debug);
    ocudulog::init();
    function_counter_table::instance().clear_controls();
    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.gnb_id           = {411, 22};
    cfg.plmn             = "00101";
    cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled = false;
    cfg.e2sm_rc_enabled  = false;
    cfg.e2sm_ccc_enabled = false;
    for (unsigned i = 0; i != nof_rics; ++i) {
      peer_identity identity;
      identity.interface = control_interface::e2;
      identity.kind      = identity_kind::address;
      identity.address   = "192.0.2." + std::to_string(10 + i);
      cfg.ric_identities.push_back(identity);
    }
  }

  void create(std::optional<authority_policy> policy = std::nullopt)
  {
    cfg.authority = std::move(policy);
    factory       = timer_factory{timers, task_worker};
    std::vector<recording_ric_client*> clients;
    for (auto& ric : rics) {
      clients.push_back(&ric);
    }
    client               = std::make_unique<multi_ric_client>(clients);
    auto owned_collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector            = owned_collector.get();
    collector->deliver(e2_node_component_interface_type::f1,
                       byte_buffer::create({0x01, 0x02}).value(),
                       byte_buffer::create({0x03}).value(),
                       static_cast<gnb_du_id_t>(5));
    agent = create_e2_du_agent(cfg,
                               e2ap_dependencies{.e2_client                      = *client,
                                                 .e2_metrics_var                 = &du_metrics,
                                                 .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                 .du_configurator                = &du_configurator,
                                                 .timers                         = factory,
                                                 .e2_exec                        = task_worker,
                                                 .node_component_config_provider = std::move(owned_collector),
                                                 .logger                         = ocudulog::fetch_basic_logger("TEST"),
                                                 .dapp_e3_bridge                 = dapp_bridge,
                                                 .kpm_core                       = kpm_core,
                                                 .function_cores                 = {{ran_function_id, core}}});
    task_worker.run_pending_tasks();
    agent->start();
    task_worker.run_pending_tasks();
    for (unsigned i = 0; i != nof_rics; ++i) {
      ASSERT_EQ(rics[i].tx_pdus.size(), 1U) << "RIC " << i;
      connect(i);
    }
  }

  void TearDown() override
  {
    agent.reset();
    ocudulog::flush();
  }

  void connect(unsigned ric)
  {
    const e2_message request = rics[ric].tx_pdus.back();
    ASSERT_EQ(request.pdu.type().value, e2ap_pdu_c::types_opts::init_msg);
    setups[ric] = request;
    e2_message setup_response;
    setup_response.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2SETUP);
    e2setup_resp_s& resp = setup_response.pdu.successful_outcome().value.e2setup_resp();
    resp->transaction_id = get_transaction_id(request.pdu).value();
    resp->global_ric_id.plmn_id.from_number(0x00f110);
    resp->global_ric_id.ric_id.from_number(699598 + ric);
    // The RIC accepts every RAN function that the node announces.
    const auto& added                    = request.pdu.init_msg().value.e2setup_request()->ran_functions_added;
    resp->ran_functions_accepted_present = added.size() != 0;
    resp->ran_functions_accepted.resize(added.size());
    for (unsigned i = 0; i != added.size(); ++i) {
      const ran_function_item_s& function = added[i].value().ran_function_item();
      resp->ran_functions_accepted[i].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
      resp->ran_functions_accepted[i]->ran_function_id_item().ran_function_id       = function.ran_function_id;
      resp->ran_functions_accepted[i]->ran_function_id_item().ran_function_revision = function.ran_function_revision;
    }
    resp->e2node_component_cfg_addition_ack.resize(1);
    resp->e2node_component_cfg_addition_ack[0].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_ADDITION_ACK_ITEM);
    auto& ack_item = resp->e2node_component_cfg_addition_ack[0]->e2node_component_cfg_addition_ack_item();
    ack_item.e2node_component_interface_type.value = e2node_component_interface_type_opts::f1;
    ack_item.e2node_component_id.set_e2node_component_interface_type_f1().gnb_du_id = 5;
    ack_item.e2node_component_cfg_ack.upd_outcome.value = e2node_component_cfg_ack_s::upd_outcome_opts::success;
    rx(ric, setup_response);
    ASSERT_TRUE(agent->ric_agent(ric).is_ric_connected());
    rics[ric].tx_pdus.clear();
  }

  void rx(unsigned ric, const e2_message& msg)
  {
    agent->ric_agent(ric).get_e2_interface().handle_message(round_trip(msg));
    task_worker.run_pending_tasks();
  }

  e2_message rx_answer(unsigned ric, const e2_message& msg)
  {
    rics[ric].tx_pdus.clear();
    rx(ric, msg);
    EXPECT_EQ(1U, rics[ric].tx_pdus.size());
    e2_message answer = rics[ric].tx_pdus.empty() ? e2_message{} : rics[ric].tx_pdus.back();
    rics[ric].tx_pdus.clear();
    return answer;
  }

  e2_message subscribe(unsigned ric, uint32_t requestor_id, const std::vector<std::vector<uint8_t>>& actions = {{0x22}})
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = to_buffer({0x11});
    for (unsigned i = 0; i != actions.size(); ++i) {
      auto& list = req->ric_sub_details.ric_action_to_be_setup_list;
      list.resize(list.size() + 1);
      list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_SETUP_ITEM);
      auto& item                 = list.back()->ric_action_to_be_setup_item();
      item.ric_action_id         = i + 1;
      item.ric_action_type       = ric_action_type_e::report;
      item.ric_action_definition = to_buffer(actions[i]);
    }
    return rx_answer(ric, msg);
  }

  e2_message make_delete(uint32_t requestor_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE);
    ric_sub_delete_request_s& req        = msg.pdu.init_msg().value.ric_sub_delete_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    return msg;
  }

  e2_message make_control(uint32_t requestor_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
    ric_ctrl_request_s& req              = msg.pdu.init_msg().value.ric_ctrl_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 1;
    req->ric_ctrl_hdr                    = to_buffer({0x09, 0x01});
    req->ric_ctrl_msg                    = to_buffer({0x02});
    return msg;
  }

  /// Returns the RIC Indications among the PDUs of an association.
  static std::vector<const ric_ind_s*> indications(const std::vector<e2_message>& pdus)
  {
    std::vector<const ric_ind_s*> out;
    for (const e2_message& pdu : pdus) {
      if (pdu.pdu.type().value == e2ap_pdu_c::types_opts::init_msg and
          pdu.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
        out.push_back(&pdu.pdu.init_msg().value.ric_ind());
      }
    }
    return out;
  }

  void emit()
  {
    core->emit({0xaa}, {0xbb, 0xcc});
    task_worker.run_pending_tasks();
  }

  e2ap_config                                cfg;
  timer_manager                              timers;
  manual_task_worker                         task_worker{64};
  timer_factory                              factory;
  dummy_e2_du_metrics                        du_metrics;
  dummy_f1ap_ue_id_translator                f1ap_ue_id_mapper;
  dummy_du_configurator                      du_configurator;
  std::shared_ptr<scripted_function_core>    core = std::make_shared<scripted_function_core>();
  std::array<recording_ric_client, nof_rics> rics;
  /// E2 Setup Request of each RIC.
  std::array<e2_message, nof_rics> setups;
  /// E3 side of E2SM-DAPP, if the test gives one.
  std::shared_ptr<scripted_dapp_bridge> dapp_bridge;
  /// KPM core of the DU, if the test gives one; otherwise a DU agent that serves E2SM-KPM creates its own.
  std::shared_ptr<du_kpm_function_core> kpm_core;
  std::unique_ptr<multi_ric_client>     client;
  e2_node_component_config_collector*   collector = nullptr;
  std::unique_ptr<e2_agent>             agent;
};

// Each RIC has its own association, E2 Setup and subscriptions; the reports of the shared core fan out to the
// subscribers of every RIC.
TEST_F(e2_multi_ric_test, each_ric_has_its_own_setup_and_subscriptions_and_the_core_reports_to_both)
{
  create();
  ASSERT_EQ(agent->nof_rics(), nof_rics);
  // The same RIC request identifier in both RICs names two subscriptions.
  ASSERT_EQ(subscribe(0, 1).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(subscribe(1, 1).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 2U);

  emit();
  for (unsigned i = 0; i != nof_rics; ++i) {
    auto received = indications(rics[i].tx_pdus);
    ASSERT_EQ(received.size(), 1U) << "RIC " << i;
    EXPECT_EQ((*received[0])->ric_request_id.ric_requestor_id, 1U);
    rics[i].tx_pdus.clear();
  }

  // The deletion of the subscription of RIC 0 leaves the one of RIC 1.
  const e2_message answer = rx_answer(0, make_delete(1));
  EXPECT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 1U);
  emit();
  EXPECT_TRUE(indications(rics[0].tx_pdus).empty());
  EXPECT_EQ(indications(rics[1].tx_pdus).size(), 1U);
  // RIC 1 knows nothing of the deletion.
  for (const e2_message& pdu : rics[1].tx_pdus) {
    EXPECT_NE(pdu.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  }
}

TEST_F(e2_multi_ric_test, a_reset_of_one_ric_spares_the_subscriptions_of_the_other)
{
  create();
  ASSERT_EQ(subscribe(0, 3).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(subscribe(1, 4).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message reset;
  reset.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RESET);
  reset.pdu.init_msg().value.reset_request()->transaction_id         = 2;
  reset.pdu.init_msg().value.reset_request()->cause.set_misc().value = cause_misc_e::om_intervention;
  const e2_message answer                                            = rx_answer(0, reset);
  EXPECT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 1U);
  emit();
  EXPECT_TRUE(indications(rics[0].tx_pdus).empty());
  ASSERT_EQ(indications(rics[1].tx_pdus).size(), 1U);
  EXPECT_EQ((*indications(rics[1].tx_pdus)[0])->ric_request_id.ric_requestor_id, 4U);
}

// Each RIC is resolved against the roles on its own.
TEST_F(e2_multi_ric_test, each_ric_has_its_own_role_and_audit_identity)
{
  authority_config authority;
  role_config      full;
  full.name          = "full";
  full.all_functions = true;
  role_config reader;
  reader.name = "reader";
  function_scope scope;
  scope.ran_function  = ran_function_id;
  scope.all_telemetry = true;
  reader.functions.push_back(scope);
  authority.roles = {full, reader};
  role_binding to_full;
  to_full.role    = "full";
  to_full.address = "192.0.2.10";
  role_binding to_reader;
  to_reader.role     = "reader";
  to_reader.address  = "192.0.2.11";
  authority.bindings = {to_full, to_reader};
  auto policy        = authority_policy::create(authority);
  ASSERT_TRUE(policy.has_value());
  create(std::move(*policy));

  // RIC 1 subscribes and may not control.
  EXPECT_EQ(subscribe(1, 6).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message refusal = rx_answer(1, make_control(6));
  ASSERT_EQ(refusal.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(refusal.pdu.unsuccessful_outcome().value.ric_ctrl_fail()->cause.misc().value,
            cause_misc_e::om_intervention);
  EXPECT_TRUE(core->controls.empty());

  // RIC 0 controls, and the core knows the control as one of RIC 0.
  core->answer_inline.emplace();
  core->answer_inline->status = control_status::applied;
  e2_message ack              = rx_answer(0, make_control(6));
  EXPECT_EQ(ack.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(core->controls.size(), 1U);
  EXPECT_EQ(core->controls[0].origin.interface, control_interface::e2);
  EXPECT_EQ(core->controls[0].origin.peer, 0U);

  // The audit names the RIC by its index and its identity.
  bool found_refusal = false;
  audit_log::instance().flush();
  for (const audit_record& record : audit_log::instance().recent()) {
    const std::string peer(record.peer.data());
    if (record.event == audit_event::control_refused and peer.find("ric1 addr=192.0.2.11") != std::string::npos) {
      found_refusal = true;
    }
  }
  EXPECT_TRUE(found_refusal);
}

// The controls of each RIC reach the core with its index, and are counted apart.
TEST_F(e2_multi_ric_test, the_controls_of_each_ric_carry_its_index_to_the_core_and_its_counters)
{
  create();
  core->answer_inline.emplace();
  core->answer_inline->status = control_status::applied;
  EXPECT_EQ(rx_answer(0, make_control(21)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(rx_answer(1, make_control(21)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(core->controls.size(), 2U);
  EXPECT_EQ(core->controls[0].origin.peer, 0U);
  EXPECT_EQ(core->controls[1].origin.peer, 1U);

  unsigned rows = 0;
  for (const counter_record& row : function_counter_table::instance().snapshot()) {
    if (row.key.interface == counted_interface::e2 and row.key.ran_function_id == ran_function_id and
        not row.key.subscription.has_value()) {
      EXPECT_TRUE(row.key.peer == e2_counter_peer(0, 21) or row.key.peer == e2_counter_peer(1, 21));
      EXPECT_EQ(row.controls_executed, 1U);
      ++rows;
    }
  }
  EXPECT_EQ(rows, 2U);
}

// An addition and a removal of a node component after the E2 Setup reach every RIC, as per O-RAN.WG3.TS.E2AP,
// Section 8.3.5.
TEST_F(e2_multi_ric_test, node_component_additions_and_removals_reach_every_ric)
{
  create();
  collector->deliver(e2_node_component_interface_type::f1,
                     byte_buffer::create({0x05}).value(),
                     byte_buffer::create({0x06}).value(),
                     static_cast<gnb_du_id_t>(9));
  task_worker.run_pending_tasks();
  for (unsigned i = 0; i != nof_rics; ++i) {
    ASSERT_EQ(rics[i].tx_pdus.size(), 1U) << "RIC " << i;
    const e2_message& update = rics[i].tx_pdus.back();
    ASSERT_EQ(update.pdu.init_msg().value.type().value, e2ap_elem_procs_o::init_msg_c::types_opts::e2node_cfg_upd);
    const auto& request = update.pdu.init_msg().value.e2node_cfg_upd();
    EXPECT_TRUE(request->e2node_component_cfg_addition_present);
    EXPECT_FALSE(request->e2node_component_cfg_removal_present);
    e2_message ack;
    ack.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
    ack.pdu.successful_outcome().value.e2node_cfg_upd_ack()->transaction_id = request->transaction_id;
    rics[i].tx_pdus.clear();
    rx(i, ack);
  }

  // The F1 of DU 9 goes, as the DU manager reports a loss of F1-C: each RIC is told with the removal list of an E2
  // Node Configuration Update.
  odu::f1_setup_e2_adapter f1_adapter(*collector);
  f1_adapter.on_f1_connection_lost(static_cast<gnb_du_id_t>(9));
  task_worker.run_pending_tasks();
  for (unsigned i = 0; i != nof_rics; ++i) {
    ASSERT_EQ(rics[i].tx_pdus.size(), 1U) << "RIC " << i;
    const auto& request = rics[i].tx_pdus.back().pdu.init_msg().value.e2node_cfg_upd();
    EXPECT_FALSE(request->e2node_component_cfg_addition_present);
    ASSERT_TRUE(request->e2node_component_cfg_removal_present);
    ASSERT_EQ(request->e2node_component_cfg_removal.size(), 1U);
    const auto& item = request->e2node_component_cfg_removal[0].value().e2node_component_cfg_removal_item();
    EXPECT_EQ(item.e2node_component_interface_type.value, e2node_component_interface_type_opts::f1);
    EXPECT_EQ(item.e2node_component_id.e2node_component_interface_type_f1().gnb_du_id, 9U);
  }

  // A component that the node does not know is not reported.
  for (auto& ric : rics) {
    ric.tx_pdus.clear();
  }
  collector->remove(e2_node_component_interface_type::f1, static_cast<gnb_du_id_t>(9));
  task_worker.run_pending_tasks();
  for (auto& ric : rics) {
    EXPECT_TRUE(ric.tx_pdus.empty());
  }
}

/// Builds a RIC SUBSCRIPTION AUDIT REQUEST that lists the given RIC requestor identifiers.
static e2_message make_audit(const std::vector<uint32_t>& requestor_ids, bool listed_only, uint16_t ran_function)
{
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_AUDIT);
  ric_sub_audit_request_s& req         = msg.pdu.init_msg().value.ric_sub_audit_request();
  req->ric_request_id.ric_requestor_id = 99;
  req->ric_request_id.ric_instance_id  = 1;
  if (listed_only) {
    req->ric_sub_audit_flag_present                     = true;
    req->ric_sub_audit_flag.listed_records_only_present = true;
    req->ric_sub_audit_flag.listed_records_only.value   = listed_records_only_opts::true_value;
  }
  for (uint32_t id : requestor_ids) {
    req->ric_sub_audit_list_present = true;
    req->ric_sub_audit_list.resize(req->ric_sub_audit_list.size() + 1);
    req->ric_sub_audit_list.back().load_info_obj(ASN1_E2AP_ID_RIC_SUB_AUDIT_ITEM);
    auto& item                           = req->ric_sub_audit_list.back().value().ric_sub_audit_item();
    item.ric_request_id.ric_requestor_id = id;
    item.ric_request_id.ric_instance_id  = 0;
    item.ran_function_id                 = ran_function;
  }
  return msg;
}

// E2AP RIC Subscription Audit: the node answers with what it holds for the RIC that asks, and changes nothing.
TEST_F(e2_multi_ric_test, a_subscription_audit_lists_the_confirmed_unknown_and_missing_subscriptions_of_its_ric)
{
  create();
  ASSERT_EQ(subscribe(0, 1, {{0x22}, {0x23}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(subscribe(0, 2).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  // A subscription of the other RIC is not one of RIC 0.
  ASSERT_EQ(subscribe(1, 5).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);

  e2_message answer = rx_answer(0, make_audit({1, 3}, false, ran_function_id));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const ric_sub_audit_resp_s& resp = answer.pdu.successful_outcome().value.ric_sub_audit_resp();
  EXPECT_EQ(resp->ric_request_id.ric_requestor_id, 99U);
  ASSERT_EQ(resp->ric_sub_audit_confirmed_list.size(), 1U);
  const auto& confirmed = resp->ric_sub_audit_confirmed_list[0].value().ric_sub_audit_action_item();
  EXPECT_EQ(confirmed.ric_request_id.ric_requestor_id, 1U);
  EXPECT_EQ(confirmed.ran_function_id, ran_function_id);
  EXPECT_EQ(confirmed.ric_action_admitted_list.size(), 2U);
  ASSERT_TRUE(resp->ric_sub_audit_unkown_list_present);
  ASSERT_EQ(resp->ric_sub_audit_unkown_list.size(), 1U);
  EXPECT_EQ(resp->ric_sub_audit_unkown_list[0].value().ric_sub_audit_item().ric_request_id.ric_requestor_id, 3U);
  ASSERT_TRUE(resp->ric_sub_audit_missing_list_present);
  ASSERT_EQ(resp->ric_sub_audit_missing_list.size(), 1U);
  EXPECT_EQ(resp->ric_sub_audit_missing_list[0].value().ric_sub_audit_action_item().ric_request_id.ric_requestor_id,
            2U);

  // With the listed records only, the missing list is left out.
  answer = rx_answer(0, make_audit({1, 2}, true, ran_function_id));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(answer.pdu.successful_outcome().value.ric_sub_audit_resp()->ric_sub_audit_confirmed_list.size(), 2U);
  EXPECT_FALSE(answer.pdu.successful_outcome().value.ric_sub_audit_resp()->ric_sub_audit_missing_list_present);

  // A subscription listed with another RAN function is not the one that the node holds.
  answer = rx_answer(0, make_audit({1}, false, ran_function_id + 1));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);

  // Nothing listed is held: the confirmed list cannot be empty, so the node answers with a failure.
  answer = rx_answer(1, make_audit({1, 2}, false, ran_function_id));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const ric_sub_audit_fail_s& fail = answer.pdu.unsuccessful_outcome().value.ric_sub_audit_fail();
  EXPECT_EQ(fail->ric_request_id.ric_requestor_id, 99U);
  EXPECT_EQ(fail->cause.ric_request().value, cause_ric_request_e::request_id_unknown);

  // The audit changed nothing.
  EXPECT_EQ(core->nof_live(), 4U);
}

/// Builds an E2 CONNECTION UPDATE.
static e2_message make_connection_update(uint16_t                                               transaction_id,
                                         const std::vector<std::pair<tnl_info_s, tnl_usage_e>>& add,
                                         const std::vector<std::pair<tnl_info_s, tnl_usage_e>>& modify,
                                         const std::vector<tnl_info_s>&                         remove)
{
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
  e2conn_upd_s& req   = msg.pdu.init_msg().value.e2conn_upd();
  req->transaction_id = transaction_id;
  const auto fill     = [](e2conn_upd_list_l& list, const std::vector<std::pair<tnl_info_s, tnl_usage_e>>& items) {
    for (const auto& [tnl, usage] : items) {
      list.resize(list.size() + 1);
      list.back().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
      list.back().value().e2conn_upd_item().tnl_info  = tnl;
      list.back().value().e2conn_upd_item().tnl_usage = usage;
    }
  };
  req->e2conn_upd_add_present = not add.empty();
  fill(req->e2conn_upd_add, add);
  req->e2conn_upd_modify_present = not modify.empty();
  fill(req->e2conn_upd_modify, modify);
  req->e2conn_upd_rem_present = not remove.empty();
  for (const tnl_info_s& tnl : remove) {
    req->e2conn_upd_rem.resize(req->e2conn_upd_rem.size() + 1);
    req->e2conn_upd_rem.back().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_REM_ITEM);
    req->e2conn_upd_rem.back().value().e2conn_upd_rem_item().tnl_info = tnl;
  }
  return msg;
}

// E2AP 8.3.6: an association that E2 Connection Update adds for the RIC services carries them; the support functions
// stay on the first one.
TEST_F(e2_multi_ric_test, a_connection_update_adds_an_association_for_the_ric_services)
{
  create();
  ASSERT_EQ(subscribe(0, 1).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const tnl_info_s second = make_tnl({10, 0, 0, 2}, 36422);
  e2_message       answer = rx_answer(0, make_connection_update(1, {{second, tnl_usage_e::ric_service}}, {}, {}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const e2conn_upd_ack_s& ack = answer.pdu.successful_outcome().value.e2conn_upd_ack();
  ASSERT_TRUE(ack->e2conn_setup_present);
  ASSERT_EQ(ack->e2conn_setup.size(), 1U);
  EXPECT_FALSE(ack->e2conn_setup_failed_present);
  ASSERT_EQ(rics[0].additional.size(), 1U);
  EXPECT_EQ(rics[0].additional[0].address, "10.0.0.2");
  EXPECT_EQ(rics[0].additional[0].port, 36422);
  EXPECT_EQ(ocudu::tnl_address_to_string(second), std::optional<std::string>("10.0.0.2"));

  // The indications go over the new association; an answer to a support function over the first one.
  emit();
  EXPECT_TRUE(indications(rics[0].tx_pdus).empty());
  EXPECT_EQ(indications(rics[0].additional[0].pdus).size(), 1U);
  e2_message query;
  query.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_QUERY);
  query.pdu.init_msg().value.ric_query_request()->ran_function_id = ran_function_id;
  rics[0].additional[0].pdus.clear();
  rx(0, query);
  // RIC Query is a RIC service: its answer goes over the new association.
  EXPECT_EQ(rics[0].additional[0].pdus.size(), 1U);

  // A message that the RIC sends over the new association is served as any other.
  rics[0].additional[0].pdus.clear();
  rics[0].additional[0].rx->on_new_message(round_trip(make_delete(1)));
  task_worker.run_pending_tasks();
  ASSERT_EQ(rics[0].additional[0].pdus.size(), 1U);
  EXPECT_EQ(rics[0].additional[0].pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 0U);
}

TEST_F(e2_multi_ric_test, a_connection_update_keeps_every_class_of_procedures_on_an_association)
{
  create();
  const tnl_info_s first  = make_tnl({192, 0, 2, 10}, 36421);
  const tnl_info_s second = make_tnl({10, 0, 0, 2}, std::nullopt);
  ASSERT_EQ(rx_answer(0, make_connection_update(1, {{second, tnl_usage_e::ric_service}}, {}, {})).pdu.type().value,
            e2ap_pdu_c::types_opts::successful_outcome);

  // The first association may keep the support functions alone, since the second carries the RIC services.
  e2_message answer = rx_answer(0, make_connection_update(2, {}, {{first, tnl_usage_e::support_function}}, {}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_TRUE(answer.pdu.successful_outcome().value.e2conn_upd_ack()->e2conn_setup_present);
  EXPECT_FALSE(answer.pdu.successful_outcome().value.e2conn_upd_ack()->e2conn_setup_failed_present);

  // The second may not take the support functions alone: no association would carry the RIC services.
  answer = rx_answer(0, make_connection_update(3, {}, {{second, tnl_usage_e::support_function}}, {}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_TRUE(answer.pdu.successful_outcome().value.e2conn_upd_ack()->e2conn_setup_failed_present);

  // The removal of the second gives the first both usages again.
  answer = rx_answer(0, make_connection_update(4, {}, {}, {second}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(subscribe(0, 1).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  emit();
  EXPECT_EQ(indications(rics[0].tx_pdus).size(), 1U);

  // The first association is not removed by E2 Connection Update; the request changes nothing.
  answer = rx_answer(0, make_connection_update(5, {}, {}, {first}));
  EXPECT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
}

TEST_F(e2_multi_ric_test, an_association_that_cannot_be_set_up_is_listed_as_failed_and_a_lost_one_is_left)
{
  create();
  rics[0].refuse_additional = true;
  e2_message answer =
      rx_answer(0, make_connection_update(1, {{make_tnl({10, 0, 0, 3}, 36421), tnl_usage_e::both}}, {}, {}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_FALSE(answer.pdu.successful_outcome().value.e2conn_upd_ack()->e2conn_setup_present);
  ASSERT_TRUE(answer.pdu.successful_outcome().value.e2conn_upd_ack()->e2conn_setup_failed_present);

  ASSERT_EQ(subscribe(0, 1).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  rics[0].refuse_additional = false;
  answer =
      rx_answer(0, make_connection_update(2, {{make_tnl({10, 0, 0, 3}, 36421), tnl_usage_e::ric_service}}, {}, {}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(rics[0].additional.size(), 1U);
  emit();
  EXPECT_EQ(indications(rics[0].additional[0].pdus).size(), 1U);
  rics[0].additional[0].pdus.clear();

  // The RIC side of the association goes: the node sends over the first association again, and tells the RIC with the
  // TNL association removal list of an E2 Node Configuration Update.
  rics[0].tx_pdus.clear();
  rics[0].additional[0].rx.reset();
  task_worker.run_pending_tasks();
  ASSERT_EQ(rics[0].tx_pdus.size(), 1U);
  const auto& update = rics[0].tx_pdus[0].pdu.init_msg().value.e2node_cfg_upd();
  ASSERT_TRUE(update->e2node_tnl_assoc_removal_present);
  ASSERT_EQ(update->e2node_tnl_assoc_removal.size(), 1U);
  const auto& removal = update->e2node_tnl_assoc_removal[0].value().e2node_tnl_assoc_removal_item();
  EXPECT_EQ(ocudu::tnl_address_to_string(removal.tnl_info), std::optional<std::string>("192.0.2.200"));
  EXPECT_EQ(ocudu::tnl_address_to_string(removal.tnl_info_ric), std::optional<std::string>("10.0.0.3"));
  EXPECT_FALSE(update->e2node_component_cfg_removal_present);
  rics[0].tx_pdus.clear();
  emit();
  EXPECT_EQ(indications(rics[0].tx_pdus).size(), 1U);
  EXPECT_TRUE(indications(rics[0].additional[0].pdus).empty());
}

/// Returns what the node offers to a RIC: the RAN functions of the given tokens.
static e2ap_ric_offer offer_of(std::vector<std::string> functions)
{
  e2ap_ric_offer offer;
  offer.functions = std::move(functions);
  return offer;
}

// The E2 Setup Request of each RIC announces the RAN functions that the node offers to it, by short name or by
// RAN function ID.
TEST_F(e2_multi_ric_test, the_setup_of_each_ric_announces_the_functions_offered_to_it)
{
  cfg.e2sm_kpm_enabled = true;
  cfg.ric_offers       = {offer_of({"kpm"}), offer_of({std::to_string(ran_function_id)})};
  create();
  EXPECT_EQ(announced_ids(setups[0]), std::vector<uint16_t>{2});
  EXPECT_EQ(announced_ids(setups[1]), std::vector<uint16_t>{ran_function_id});
}

// A RIC without a list is offered every function of the node; a list names functions by E2SM short name too.
TEST_F(e2_multi_ric_test, a_ric_without_a_list_is_offered_every_function)
{
  cfg.e2sm_kpm_enabled = true;
  cfg.ric_offers       = {offer_of({"ORAN-E2SM-KPM", std::to_string(ran_function_id)}), e2ap_ric_offer{}};
  create();
  EXPECT_EQ(announced_ids(setups[0]), (std::vector<uint16_t>{2, ran_function_id}));
  EXPECT_EQ(announced_ids(setups[1]), (std::vector<uint16_t>{2, ran_function_id}));
}

// A subscription or a control of a RAN function that the node does not offer to the RIC is refused with cause
// ricRequest ran-function-id-invalid, while the RIC that is offered it is served.
TEST_F(e2_multi_ric_test, a_subscription_or_control_of_a_function_not_offered_to_the_ric_is_refused)
{
  cfg.e2sm_kpm_enabled = true;
  cfg.ric_offers       = {offer_of({"kpm"}), e2ap_ric_offer{}};
  create();

  const e2_message refused = subscribe(0, 1);
  ASSERT_EQ(refused.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const auto& failure = refused.pdu.unsuccessful_outcome().value.ric_sub_fail();
  ASSERT_EQ(failure->cause.type().value, cause_c::types_opts::ric_request);
  EXPECT_EQ(failure->cause.ric_request().value, cause_ric_request_e::ran_function_id_invalid);
  EXPECT_EQ(core->nof_live(), 0U);
  ASSERT_EQ(subscribe(1, 1).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 1U);

  core->answer_inline.emplace();
  core->answer_inline->status = control_status::applied;
  const e2_message control    = rx_answer(0, make_control(5));
  ASSERT_EQ(control.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const auto& control_failure = control.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(control_failure->cause.type().value, cause_c::types_opts::ric_request);
  EXPECT_EQ(control_failure->cause.ric_request().value, cause_ric_request_e::ran_function_id_invalid);
  EXPECT_TRUE(core->controls.empty());
  EXPECT_EQ(rx_answer(1, make_control(5)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->controls.size(), 1U);
}

// A change of the definition of a RAN function reaches, as a RIC Service Update, only the RICs that are offered
// the function.
TEST_F(e2_multi_ric_test, a_ric_service_update_reaches_only_the_rics_offered_the_function)
{
  cfg.e2sm_dapp_enabled = true;
  dapp_bridge           = std::make_shared<scripted_dapp_bridge>();
  cfg.ric_offers = {offer_of({"dapp", std::to_string(ran_function_id)}), offer_of({std::to_string(ran_function_id)})};
  create();
  EXPECT_EQ(announced_ids(setups[0]), (std::vector<uint16_t>{255, ran_function_id}));
  EXPECT_EQ(announced_ids(setups[1]), std::vector<uint16_t>{ran_function_id});
  // The agent of the RIC that is not offered E2SM-DAPP does not observe the E3 side.
  EXPECT_EQ(dapp_bridge->observers.size(), 1U);

  dapp_bridge->set_subscriptions({{1, {1}}});
  task_worker.run_pending_tasks();
  ASSERT_EQ(rics[0].tx_pdus.size(), 1U);
  const auto& update = rics[0].tx_pdus[0].pdu.init_msg().value.ric_service_upd();
  ASSERT_EQ(update->ran_functions_modified.size(), 1U);
  EXPECT_EQ(update->ran_functions_modified[0].value().ran_function_item().ran_function_id, 255);
  EXPECT_TRUE(rics[1].tx_pdus.empty());
}

// The answer to a RIC Service Query names only the functions offered to the RIC: a function that the RIC holds
// and is not offered to it is deleted.
TEST_F(e2_multi_ric_test, a_ric_service_query_is_answered_with_the_functions_offered_to_the_ric)
{
  cfg.e2sm_kpm_enabled = true;
  cfg.ric_offers       = {offer_of({"kpm"}), e2ap_ric_offer{}};
  create();

  e2_message query;
  query.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_QUERY);
  ric_service_query_s& req            = query.pdu.init_msg().value.ric_service_query();
  req->transaction_id                 = 7;
  req->ran_functions_accepted_present = true;
  for (uint16_t id : {uint16_t{2}, ran_function_id}) {
    auto& list = req->ran_functions_accepted;
    list.resize(list.size() + 1);
    list.back().load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
    list.back()->ran_function_id_item().ran_function_id       = id;
    list.back()->ran_function_id_item().ran_function_revision = 0;
  }
  rx(0, query);
  ASSERT_EQ(rics[0].tx_pdus.size(), 1U);
  const auto& update = rics[0].tx_pdus[0].pdu.init_msg().value.ric_service_upd();
  EXPECT_FALSE(update->ran_functions_added_present);
  ASSERT_EQ(update->ran_functions_deleted.size(), 1U);
  EXPECT_EQ(update->ran_functions_deleted[0].value().ran_function_id_item().ran_function_id, ran_function_id);
}

/// Returns whether an encoded E2SM-KPM RAN Function Definition states the bins of a distribution, and the number of
/// measurements of its REPORT styles.
static std::pair<bool, unsigned> kpm_bins_and_measurements(const std::vector<uint8_t>& definition)
{
  asn1::e2sm::e2sm_kpm_ra_nfunction_description_s description;
  byte_buffer                                     buffer = byte_buffer::create(definition).value();
  asn1::cbit_ref                                  bref(buffer);
  EXPECT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  bool     bins         = false;
  unsigned measurements = 0;
  for (const auto& style : description.ric_report_style_list) {
    for (const auto& item : style.meas_info_action_list) {
      bins |= item.bin_range_def.is_present();
      ++measurements;
    }
  }
  return {bins, measurements};
}

// F-2: the E2SM-KPM definition states the bins of the distributions to the RIC that is offered them, and leaves them
// out for the other; the measurements are the same.
TEST_F(e2_multi_ric_test, each_ric_is_offered_the_kpm_bins_of_its_configuration)
{
  cfg.e2sm_kpm_enabled              = true;
  cfg.e2sm_kpm_advertise_bin_ranges = true;
  e2ap_ric_offer without_bins;
  without_bins.e2sm_kpm_advertise_bin_ranges = false;
  cfg.ric_offers                             = {e2ap_ric_offer{}, without_bins};
  // A DU that serves the PDCP measurements of its CU-UP offers the distribution of the PDCP SDU delay.
  factory = timer_factory{timers, task_worker};
  kpm_function_core_config kpm_cfg{factory, nullptr};
  kpm_cfg.pdcp_seams = std::make_shared<seams::seam_drain_worker>();
  kpm_core           = create_du_kpm_function_core(std::move(kpm_cfg));
  create();
  const auto with    = announced_definition(setups[0], 2);
  const auto without = announced_definition(setups[1], 2);
  ASSERT_TRUE(with.has_value());
  ASSERT_TRUE(without.has_value());
  const auto [bins_0, measurements_0] = kpm_bins_and_measurements(*with);
  const auto [bins_1, measurements_1] = kpm_bins_and_measurements(*without);
  EXPECT_TRUE(bins_0);
  EXPECT_FALSE(bins_1);
  EXPECT_EQ(measurements_0, measurements_1);
  EXPECT_LT(without->size(), with->size());
}
