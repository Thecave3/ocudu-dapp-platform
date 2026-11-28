// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the E2SM-DAPP service model on a DU E2 agent, between a scripted RIC and a scripted E3 side.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/e2sm/e2sm_dapp/e2sm_dapp_asn1_packer.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/e2/e2_cu_cp_factory.h"
#include "ocudu/e2/e2sm/e2sm_dapp_bridge_relay.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace asn1::e2ap;
using namespace asn1::e2sm_dapp;

namespace {

/// E3 side that a test scripts: it holds the dApp map, records the relayed controls and answers them as told.
class scripted_e3_bridge : public e2sm_dapp_e3_bridge
{
public:
  enum class answer { at_once, later, never };

  void add_observer(e2sm_dapp_e3_observer& observer) override { observers.push_back(&observer); }
  void remove_observer(e2sm_dapp_e3_observer& observer) override
  {
    observers.erase(std::remove(observers.begin(), observers.end(), &observer), observers.end());
  }
  std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() override { return subscriptions; }
  void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) override
  {
    controls.push_back(std::move(control));
    if (mode == answer::at_once) {
      on_complete(outcome);
    } else if (mode == answer::later) {
      pending.push_back(std::move(on_complete));
    }
  }

  void report(uint32_t dapp_id, uint32_t ran_function_id, std::optional<uint32_t> seq, span<const uint8_t> data)
  {
    e2sm_dapp_e3_report r;
    r.dapp_id         = dapp_id;
    r.ran_function_id = ran_function_id;
    r.sequence_id     = seq;
    r.data            = data;
    for (auto* o : observers) {
      o->on_dapp_report(r);
    }
  }

  void set_subscriptions(std::vector<e2sm_dapp_e3_subscription> subs)
  {
    subscriptions = std::move(subs);
    for (auto* o : observers) {
      o->on_dapp_set_changed();
    }
  }

  std::vector<e2sm_dapp_e3_observer*>    observers;
  std::vector<e2sm_dapp_e3_subscription> subscriptions;
  std::vector<e2sm_dapp_e3_control>      controls;
  std::vector<control_completion>        pending;
  answer                                 mode = answer::at_once;
  e2sm_dapp_e3_control_outcome           outcome;
};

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

template <class T>
byte_buffer pack_dapp(const T& element)
{
  byte_buffer   buf;
  asn1::bit_ref bref(buf);
  EXPECT_EQ(asn1::OCUDUASN_SUCCESS, element.pack(bref));
  return buf;
}

template <class T>
T unpack_dapp(const byte_buffer& buf)
{
  T              element;
  asn1::cbit_ref bref(buf);
  EXPECT_EQ(asn1::OCUDUASN_SUCCESS, element.unpack(bref));
  return element;
}

int64_t realtime_ns()
{
  return e2sm_dapp_realtime_ns();
}

} // namespace

class e2sm_dapp_test : public ::testing::Test
{
protected:
  static constexpr uint16_t ran_function_id = 255;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::debug);
    ocudulog::fetch_basic_logger("E2SM-DAPP").set_level(ocudulog::basic_levels::debug);
    ocudulog::init();
    cfg                   = config_helpers::make_default_e2ap_config();
    cfg.gnb_id            = {411, 22};
    cfg.plmn              = "00101";
    cfg.gnb_du_id         = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_dapp_enabled = true;
    bridge                = std::make_shared<scripted_e3_bridge>();
    bridge->subscriptions = {{7, {1, 2}}, {9, {10}}};
    factory               = timer_factory{timers, task_worker};
  }

  void TearDown() override
  {
    e2agent.reset();
    ocudulog::flush();
  }

  void create_du_agent()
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
                                                   .logger         = ocudulog::fetch_basic_logger("TEST"),
                                                   .dapp_e3_bridge = bridge});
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

  /// Creates and starts a DU agent, and has the RIC accept the E2SM-DAPP RAN function.
  void connect()
  {
    create_du_agent();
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

  void tick(unsigned nof_ms = 1)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      task_worker.run_pending_tasks();
    }
  }

  /// Finds the RAN function item of E2SM-DAPP in an E2 Setup Request.
  static const ran_function_item_s* find_dapp_function(const e2_message& setup_request)
  {
    for (const auto& item : setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added) {
      if (item.value().ran_function_item().ran_function_id == ran_function_id) {
        return &item.value().ran_function_item();
      }
    }
    return nullptr;
  }

  static ric_action_to_be_setup_item_s make_action(uint16_t action_id, int64_t style, ric_action_type_e::options type)
  {
    ric_action_to_be_setup_item_s action;
    action.ric_action_id   = action_id;
    action.ric_action_type = type;
    e2sm_dapp_action_definition_s def;
    def.ric_style_type           = style;
    action.ric_action_definition = pack_dapp(def);
    return action;
  }

  static e2_message make_subscription_request(uint32_t                                          requestor_id,
                                              const std::vector<ric_action_to_be_setup_item_s>& actions)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = pack_dapp(e2sm_dapp_event_trigger_s{});
    req->ric_sub_details.ric_action_to_be_setup_list.resize(actions.size());
    for (unsigned i = 0; i != actions.size(); ++i) {
      req->ric_sub_details.ric_action_to_be_setup_list[i]->ric_action_to_be_setup_item() = actions[i];
    }
    return msg;
  }

  /// Subscribes one report action of the given style and expects the response that admits it.
  void subscribe(uint32_t requestor_id, int64_t style)
  {
    rx(make_subscription_request(requestor_id, {make_action(1, style, ric_action_type_e::report)}));
    ASSERT_EQ(1U, client.tx_pdus.size());
    ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, client.tx_pdus[0].pdu.type().value);
    client.tx_pdus.clear();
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

  struct control_params {
    uint64_t                dapp_id         = 7;
    uint64_t                e3_function     = 1;
    std::optional<int64_t>  sequence_id     = 42;
    std::optional<int64_t>  timestamp       = 1700000000123456789LL;
    std::vector<uint8_t>    data            = {0x01, 0x02, 0x03};
    std::optional<uint16_t> data_size       = std::nullopt;
    std::optional<bool>     ack_request     = true;
    bool                    call_process_id = false;
  };

  static e2_message make_control_request(const control_params& p)
  {
    e2sm_dapp_ctrl_hdr_s hdr;
    auto&                h = hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1();
    h.ran_function_id      = p.e3_function;
    h.dapp_id              = p.dapp_id;
    if (p.timestamp.has_value()) {
      h.timestamp_present = true;
      h.timestamp         = *p.timestamp;
    }
    if (p.sequence_id.has_value()) {
      h.sequence_id_present = true;
      h.sequence_id         = *p.sequence_id;
    }
    e2sm_dapp_ctrl_msg_s ctrl_msg;
    auto&                m = ctrl_msg.ric_ctrl_msg_formats.ctrl_msg_format1();
    m.data.assign(p.data.begin(), p.data.end());
    m.data_size = p.data_size.value_or(static_cast<uint16_t>(p.data.size()));

    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
    ric_ctrl_request_s& req              = msg.pdu.init_msg().value.ric_ctrl_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = 3;
    req->ric_request_id.ric_instance_id  = 4;
    req->ric_ctrl_hdr                    = pack_dapp(hdr);
    req->ric_ctrl_msg                    = pack_dapp(ctrl_msg);
    if (p.ack_request.has_value()) {
      req->ric_ctrl_ack_request_present = true;
      req->ric_ctrl_ack_request.value   = *p.ack_request ? ric_ctrl_ack_request_e::ack : ric_ctrl_ack_request_e::no_ack;
    }
    if (p.call_process_id) {
      req->ric_call_process_id_present = true;
      req->ric_call_process_id.from_number(1);
    }
    return msg;
  }

  /// Checks that the only PDU sent is a RIC Indication, and returns it.
  const ric_ind_s& only_indication()
  {
    EXPECT_EQ(1U, client.tx_pdus.size());
    EXPECT_EQ(e2ap_pdu_c::types_opts::init_msg, client.tx_pdus.at(0).pdu.type().value);
    EXPECT_EQ(e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind,
              client.tx_pdus.at(0).pdu.init_msg().value.type().value);
    return client.tx_pdus.at(0).pdu.init_msg().value.ric_ind();
  }

  const ric_ctrl_ack_s& only_control_ack()
  {
    EXPECT_EQ(1U, client.tx_pdus.size());
    EXPECT_EQ(e2ap_pdu_c::types_opts::successful_outcome, client.tx_pdus.at(0).pdu.type().value);
    return client.tx_pdus.at(0).pdu.successful_outcome().value.ric_ctrl_ack();
  }

  const ric_ctrl_fail_s& only_control_failure()
  {
    EXPECT_EQ(1U, client.tx_pdus.size());
    EXPECT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, client.tx_pdus.at(0).pdu.type().value);
    return client.tx_pdus.at(0).pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  }

  e2ap_config                         cfg;
  timer_manager                       timers;
  manual_task_worker                  task_worker{128};
  timer_factory                       factory;
  recording_e2_connection_client      client;
  dummy_e2_du_metrics                 du_metrics;
  dummy_f1ap_ue_id_translator         f1ap_ue_id_mapper;
  dummy_du_configurator               du_configurator;
  std::shared_ptr<scripted_e3_bridge> bridge;
  std::unique_ptr<e2_agent>           e2agent;
};

// Registration.

TEST_F(e2sm_dapp_test, e2_setup_announces_revision_1_with_the_reference_names_and_the_dapp_map)
{
  create_du_agent();
  e2_message                 setup = start_agent();
  const ran_function_item_s* item  = find_dapp_function(setup);
  ASSERT_NE(nullptr, item);
  // The revision of the service model, not zero.
  ASSERT_EQ(1, item->ran_function_revision);
  ASSERT_EQ("1.3.6.1.4.1.53148.1.1.255.3", item->ran_function_o_id.to_string());

  auto def = unpack_dapp<e2sm_dapp_ran_function_definition_s>(item->ran_function_definition);
  ASSERT_EQ("E2SM-DAPP", def.ran_function_name.ran_function_short_name.to_string());
  ASSERT_EQ("1.3.6.1.4.1.53148.1.1.255.3", def.ran_function_name.ran_function_e2sm_o_id.to_string());
  ASSERT_FALSE(def.ran_function_name.ran_function_instance_present);
  // The event trigger section is present.
  ASSERT_TRUE(def.ran_function_definition_event_trigger_present);

  // The style names that the xApp frameworks select by.
  ASSERT_TRUE(def.ran_function_definition_report_present);
  const auto& reports = def.ran_function_definition_report.ric_report_style_list;
  ASSERT_EQ(2U, reports.size());
  ASSERT_EQ(1, reports[0].ric_report_style_type);
  ASSERT_EQ("DAPP-E3-DATA-REPORT", reports[0].ric_report_style_name.to_string());
  ASSERT_EQ(1, reports[0].ric_ind_hdr_format_type);
  ASSERT_EQ(1, reports[0].ric_ind_msg_format_type);
  ASSERT_EQ(2, reports[1].ric_report_style_type);
  ASSERT_EQ("DAPP-E3-SUBSCRIPTION-MAP", reports[1].ric_report_style_name.to_string());
  ASSERT_EQ(2, reports[1].ric_ind_hdr_format_type);
  ASSERT_EQ(2, reports[1].ric_ind_msg_format_type);
  ASSERT_FALSE(reports[1].dapp_e3_subscriptions_present);
  ASSERT_TRUE(def.ran_function_definition_ctrl_present);
  const auto& ctrls = def.ran_function_definition_ctrl.ric_ctrl_style_list;
  ASSERT_EQ(1U, ctrls.size());
  ASSERT_EQ(1, ctrls[0].ric_ctrl_style_type);
  ASSERT_EQ("DAPP-CONTROL-STYLE-1", ctrls[0].ric_ctrl_style_name.to_string());
  ASSERT_EQ(1, ctrls[0].ric_ctrl_outcome_format_type);

  // The dApp E3 subscription map, in report style 1 and in control style 1.
  for (const dapp_e3_subscription_list_l* map : {&reports[0].dapp_e3_subscriptions, &ctrls[0].dapp_e3_subscriptions}) {
    ASSERT_EQ(2U, map->size());
    ASSERT_EQ(7U, (*map)[0].dapp_id);
    ASSERT_EQ(2U, (*map)[0].subscribed_e3_ran_functions.size());
    ASSERT_EQ(1U, (*map)[0].subscribed_e3_ran_functions[0]);
    ASSERT_EQ(2U, (*map)[0].subscribed_e3_ran_functions[1]);
    ASSERT_EQ(9U, (*map)[1].dapp_id);
    ASSERT_EQ(10U, (*map)[1].subscribed_e3_ran_functions[0]);
  }
  ASSERT_TRUE(reports[0].dapp_e3_subscriptions_present);
  ASSERT_TRUE(ctrls[0].dapp_e3_subscriptions_present);
}

TEST_F(e2sm_dapp_test, every_name_of_the_definition_is_a_printable_string)
{
  create_du_agent();
  e2_message                 setup = start_agent();
  const ran_function_item_s* item  = find_dapp_function(setup);
  ASSERT_NE(nullptr, item);
  auto                     def   = unpack_dapp<e2sm_dapp_ran_function_definition_s>(item->ran_function_definition);
  std::vector<std::string> names = {item->ran_function_o_id.to_string(),
                                    def.ran_function_name.ran_function_short_name.to_string(),
                                    def.ran_function_name.ran_function_e2sm_o_id.to_string(),
                                    def.ran_function_name.ran_function_description.to_string()};
  for (const auto& style : def.ran_function_definition_report.ric_report_style_list) {
    names.push_back(style.ric_report_style_name.to_string());
  }
  for (const auto& style : def.ran_function_definition_ctrl.ric_ctrl_style_list) {
    names.push_back(style.ric_ctrl_style_name.to_string());
  }
  for (const auto& name : names) {
    EXPECT_TRUE(is_printable_string(name)) << name;
  }
}

TEST_F(e2sm_dapp_test, definition_leaves_the_map_out_when_no_dapp_has_a_function)
{
  // A dApp without subscribed functions has no item, and an empty list is not sent.
  bridge->subscriptions = {{7, {}}};
  create_du_agent();
  e2_message                 setup = start_agent();
  const ran_function_item_s* item  = find_dapp_function(setup);
  ASSERT_NE(nullptr, item);
  auto def = unpack_dapp<e2sm_dapp_ran_function_definition_s>(item->ran_function_definition);
  ASSERT_FALSE(def.ran_function_definition_report.ric_report_style_list[0].dapp_e3_subscriptions_present);
  ASSERT_FALSE(def.ran_function_definition_ctrl.ric_ctrl_style_list[0].dapp_e3_subscriptions_present);
}

TEST_F(e2sm_dapp_test, function_is_not_announced_when_disabled_or_without_an_e3_agent)
{
  cfg.e2sm_dapp_enabled = false;
  create_du_agent();
  ASSERT_EQ(nullptr, find_dapp_function(start_agent()));
  ASSERT_TRUE(bridge->observers.empty());

  e2agent.reset();
  client.tx_pdus.clear();
  cfg.e2sm_dapp_enabled = true;
  bridge.reset();
  create_du_agent();
  ASSERT_EQ(nullptr, find_dapp_function(start_agent()));
}

TEST_F(e2sm_dapp_test, co_located_gnb_node_announces_the_function_as_a_gnb)
{
  // The E2 node of the gNB, which has no gNB-DU identifier, serves the function too.
  cfg.gnb_du_id.reset();
  auto collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
  collector->deliver(e2_node_component_interface_type::ng, byte_buffer{}, byte_buffer{});
  dummy_e2_cu_metrics   cu_metrics;
  dummy_cu_configurator cu_configurator;
  e2agent = create_e2_cu_cp_agent(
      cfg, client, &cu_metrics, cu_configurator, factory, task_worker, std::move(collector), bridge);
  task_worker.run_pending_tasks();
  e2_message setup = start_agent();
  ASSERT_NE(nullptr, find_dapp_function(setup));
  e2_message setup_response = generate_e2_setup_response(get_transaction_id(setup.pdu).value());
  setup_response.pdu.successful_outcome()
      .value.e2setup_resp()
      ->ran_functions_accepted[0]
      ->ran_function_id_item()
      .ran_function_id = ran_function_id;
  rx(setup_response);
  client.tx_pdus.clear();

  subscribe(1, 1);
  std::vector<uint8_t> data = {0xaa};
  bridge->report(7, 1, 5, data);
  task_worker.run_pending_tasks();
  auto hdr = unpack_dapp<e2sm_dapp_ind_hdr_s>(only_indication()->ric_ind_hdr);
  ASSERT_EQ(2, hdr.ric_ind_hdr_formats.ind_hdr_format1().node_type);
  ASSERT_FALSE(hdr.ric_ind_hdr_formats.ind_hdr_format1().node_cu_du_id_present);
}

// Subscription.

TEST_F(e2sm_dapp_test, known_report_styles_are_admitted)
{
  connect();
  rx(make_subscription_request(1, {make_action(4, 1, ric_action_type_e::report)}));
  ASSERT_EQ(1U, client.tx_pdus.size());
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, client.tx_pdus[0].pdu.type().value);
  const ric_sub_resp_s& resp = client.tx_pdus[0].pdu.successful_outcome().value.ric_sub_resp();
  ASSERT_EQ(ran_function_id, resp->ran_function_id);
  ASSERT_EQ(1U, resp->ric_actions_admitted.size());
  ASSERT_EQ(4, resp->ric_actions_admitted[0]->ric_action_admitted_item().ric_action_id);
  ASSERT_FALSE(resp->ric_actions_not_admitted_present);
  client.tx_pdus.clear();
  subscribe(2, 2);
}

TEST_F(e2sm_dapp_test, unknown_report_style_is_not_admitted)
{
  connect();
  // Alone, it fails the subscription.
  rx(make_subscription_request(1, {make_action(1, 3, ric_action_type_e::report)}));
  ASSERT_EQ(1U, client.tx_pdus.size());
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, client.tx_pdus[0].pdu.type().value);
  client.tx_pdus.clear();

  // Next to a known style, the response lists it as not admitted. Insert and policy actions are not admitted either.
  rx(make_subscription_request(2,
                               {make_action(1, 1, ric_action_type_e::report),
                                make_action(2, 77, ric_action_type_e::report),
                                make_action(3, 1, ric_action_type_e::insert),
                                make_action(4, 1, ric_action_type_e::policy)}));
  ASSERT_EQ(1U, client.tx_pdus.size());
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, client.tx_pdus[0].pdu.type().value);
  const ric_sub_resp_s& resp = client.tx_pdus[0].pdu.successful_outcome().value.ric_sub_resp();
  ASSERT_EQ(1U, resp->ric_actions_admitted.size());
  ASSERT_EQ(1, resp->ric_actions_admitted[0]->ric_action_admitted_item().ric_action_id);
  ASSERT_TRUE(resp->ric_actions_not_admitted_present);
  ASSERT_EQ(3U, resp->ric_actions_not_admitted.size());
  ASSERT_EQ(2, resp->ric_actions_not_admitted[0]->ric_action_not_admitted_item().ric_action_id);
  ASSERT_EQ(cause_ric_request_e::action_not_supported,
            resp->ric_actions_not_admitted[0]->ric_action_not_admitted_item().cause.ric_request().value);
  client.tx_pdus.clear();

  // Only the admitted action reports.
  std::vector<uint8_t> data = {0x01};
  bridge->report(7, 1, 1, data);
  task_worker.run_pending_tasks();
  ASSERT_EQ(1, only_indication()->ric_action_id);
}

TEST_F(e2sm_dapp_test, action_definition_that_does_not_decode_is_not_admitted)
{
  connect();
  ric_action_to_be_setup_item_s action = make_action(1, 1, ric_action_type_e::report);
  action.ric_action_definition.from_string("ff");
  rx(make_subscription_request(1, {action}));
  ASSERT_EQ(1U, client.tx_pdus.size());
  ASSERT_EQ(e2ap_pdu_c::types_opts::unsuccessful_outcome, client.tx_pdus[0].pdu.type().value);
}

// REPORT service.

TEST_F(e2sm_dapp_test, dapp_report_becomes_one_indication_per_subscriber_without_waiting_for_a_period)
{
  connect();
  subscribe(1, 1);
  subscribe(2, 1);
  subscribe(3, 2);

  std::vector<uint8_t> data   = {0xde, 0xad, 0xbe, 0xef};
  int64_t              before = realtime_ns();
  bridge->report(7, 1, 4242, data);
  // No timer tick is needed, only the hop to the E2 executor.
  task_worker.run_pending_tasks();
  int64_t after = realtime_ns();

  ASSERT_EQ(2U, client.tx_pdus.size());
  for (unsigned i = 0; i != 2; ++i) {
    const ric_ind_s& ind = client.tx_pdus[i].pdu.init_msg().value.ric_ind();
    ASSERT_EQ(i + 1, ind->ric_request_id.ric_requestor_id);
    ASSERT_EQ(ran_function_id, ind->ran_function_id);
    ASSERT_EQ(1, ind->ric_action_id);
    ASSERT_EQ(ric_ind_type_opts::report, ind->ric_ind_type.value);
    ASSERT_FALSE(ind->ric_ind_sn_present);
    ASSERT_FALSE(ind->ric_call_process_id_present);

    auto hdr = unpack_dapp<e2sm_dapp_ind_hdr_s>(ind->ric_ind_hdr);
    ASSERT_EQ(e2sm_dapp_ind_hdr_s::ric_ind_hdr_formats_c_::types_opts::ind_hdr_format1,
              hdr.ric_ind_hdr_formats.type().value);
    const auto& h = hdr.ric_ind_hdr_formats.ind_hdr_format1();
    ASSERT_EQ(1U, h.ran_function_id);
    ASSERT_EQ(7U, h.dapp_id);
    ASSERT_EQ(7, h.node_type);
    ASSERT_EQ((std::array<uint8_t, 3>{0x00, 0xf1, 0x10}), h.node_plmn_id.to_bytes());
    ASSERT_EQ(411U, h.node_nb_id);
    ASSERT_TRUE(h.node_cu_du_id_present);
    ASSERT_EQ(5U, h.node_cu_du_id);
    ASSERT_TRUE(h.timestamp_present);
    ASSERT_GE(h.timestamp, before);
    ASSERT_LE(h.timestamp, after);
    ASSERT_TRUE(h.sequence_id_present);
    ASSERT_EQ(4242, h.sequence_id);

    auto        msg = unpack_dapp<e2sm_dapp_ind_msg_s>(ind->ric_ind_msg);
    const auto& m   = msg.ric_ind_msg_formats.ind_msg_format1();
    ASSERT_EQ(data, static_cast<const std::vector<uint8_t>&>(m.data));
    // Data-size repeats the octet count.
    ASSERT_EQ(data.size(), m.data_size);
  }

  // The period of a subscription sends nothing more.
  client.tx_pdus.clear();
  tick(3000);
  ASSERT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_dapp_test, report_without_sequence_id_leaves_it_absent)
{
  connect();
  subscribe(1, 1);
  std::vector<uint8_t> data = {0x00};
  bridge->report(65535, 65535, std::nullopt, data);
  task_worker.run_pending_tasks();
  auto hdr = unpack_dapp<e2sm_dapp_ind_hdr_s>(only_indication()->ric_ind_hdr);
  ASSERT_FALSE(hdr.ric_ind_hdr_formats.ind_hdr_format1().sequence_id_present);
  ASSERT_EQ(65535U, hdr.ric_ind_hdr_formats.ind_hdr_format1().dapp_id);
}

TEST_F(e2sm_dapp_test, report_reaches_no_one_without_a_subscriber_and_after_the_subscription_is_deleted)
{
  connect();
  std::vector<uint8_t> data = {0x01, 0x02};
  bridge->report(7, 1, 1, data);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());

  subscribe(1, 1);
  bridge->report(7, 1, 2, data);
  task_worker.run_pending_tasks();
  ASSERT_EQ(1U, client.tx_pdus.size());
  client.tx_pdus.clear();

  unsubscribe(1);
  bridge->report(7, 1, 3, data);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_dapp_test, report_outside_the_payload_bounds_is_dropped)
{
  connect();
  subscribe(1, 1);
  bridge->report(7, 1, 1, {});
  std::vector<uint8_t> too_long(32769, 0x55);
  bridge->report(7, 1, 2, too_long);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_dapp_test, report_of_32768_octets_is_carried_whole_in_a_packed_e2ap_pdu)
{
  connect();
  subscribe(1, 1);
  std::vector<uint8_t> data(32768);
  for (unsigned i = 0; i != data.size(); ++i) {
    data[i] = static_cast<uint8_t>(i * 7 + 3);
  }
  bridge->report(7, 1, 1, data);
  task_worker.run_pending_tasks();
  ASSERT_EQ(1U, client.tx_pdus.size());

  // The indication exceeds 16383 octets, which the E2AP codec fragments.
  byte_buffer   packed;
  asn1::bit_ref bref(packed);
  ASSERT_EQ(asn1::OCUDUASN_SUCCESS, asn1::pack(bref, client.tx_pdus[0].pdu));
  ASSERT_GT(packed.length(), 32768U);
  e2ap_pdu_c     pdu;
  asn1::cbit_ref cbref(packed);
  ASSERT_EQ(asn1::OCUDUASN_SUCCESS, asn1::unpack(pdu, cbref));
  auto msg = unpack_dapp<e2sm_dapp_ind_msg_s>(pdu.init_msg().value.ric_ind()->ric_ind_msg);
  ASSERT_EQ(data, static_cast<const std::vector<uint8_t>&>(msg.ric_ind_msg_formats.ind_msg_format1().data));
}

// dApp set changes.

TEST_F(e2sm_dapp_test, dapp_set_change_sends_a_ric_service_update_and_the_map_to_style_2_subscribers)
{
  connect();
  subscribe(1, 1);
  subscribe(2, 2);

  int64_t before = realtime_ns();
  bridge->set_subscriptions({{7, {1, 2}}, {9, {10}}, {12, {3}}});
  task_worker.run_pending_tasks();

  const ric_service_upd_s* update = nullptr;
  const ric_ind_s*         ind    = nullptr;
  for (const e2_message& msg : client.tx_pdus) {
    ASSERT_EQ(e2ap_pdu_c::types_opts::init_msg, msg.pdu.type().value);
    if (msg.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd) {
      update = &msg.pdu.init_msg().value.ric_service_upd();
    } else if (msg.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
      ind = &msg.pdu.init_msg().value.ric_ind();
    }
  }
  ASSERT_EQ(2U, client.tx_pdus.size());

  // The function is listed as modified, with a new revision and the definition that holds the new map.
  ASSERT_NE(nullptr, update);
  ASSERT_FALSE((*update)->ran_functions_added_present);
  ASSERT_FALSE((*update)->ran_functions_deleted_present);
  ASSERT_TRUE((*update)->ran_functions_modified_present);
  ASSERT_EQ(1U, (*update)->ran_functions_modified.size());
  const ran_function_item_s& item = (*update)->ran_functions_modified[0].value().ran_function_item();
  ASSERT_EQ(ran_function_id, item.ran_function_id);
  ASSERT_EQ(2, item.ran_function_revision);
  ASSERT_EQ("1.3.6.1.4.1.53148.1.1.255.3", item.ran_function_o_id.to_string());
  auto def = unpack_dapp<e2sm_dapp_ran_function_definition_s>(item.ran_function_definition);
  ASSERT_EQ(3U, def.ran_function_definition_ctrl.ric_ctrl_style_list[0].dapp_e3_subscriptions.size());
  ASSERT_EQ(12U, def.ran_function_definition_report.ric_report_style_list[0].dapp_e3_subscriptions[2].dapp_id);

  // The style 2 subscriber gets the map in header and message of format 2.
  ASSERT_NE(nullptr, ind);
  ASSERT_EQ(2U, (*ind)->ric_request_id.ric_requestor_id);
  auto hdr = unpack_dapp<e2sm_dapp_ind_hdr_s>((*ind)->ric_ind_hdr);
  ASSERT_EQ(e2sm_dapp_ind_hdr_s::ric_ind_hdr_formats_c_::types_opts::ind_hdr_format2,
            hdr.ric_ind_hdr_formats.type().value);
  ASSERT_EQ(7, hdr.ric_ind_hdr_formats.ind_hdr_format2().node_type);
  ASSERT_GE(hdr.ric_ind_hdr_formats.ind_hdr_format2().timestamp, before);
  ASSERT_FALSE(hdr.ric_ind_hdr_formats.ind_hdr_format2().sequence_id_present);
  auto        msg = unpack_dapp<e2sm_dapp_ind_msg_s>((*ind)->ric_ind_msg);
  const auto& map = msg.ric_ind_msg_formats.ind_msg_format2().dapp_e3_subscriptions;
  ASSERT_EQ(3U, map.size());
  ASSERT_EQ(12U, map[2].dapp_id);
  ASSERT_EQ(3U, map[2].subscribed_e3_ran_functions[0]);

  // The RIC acknowledges, and the next change is announced under the next revision.
  e2_message ack;
  ack.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
  ack.pdu.successful_outcome().value.ric_service_upd_ack()->transaction_id = (*update)->transaction_id;
  client.tx_pdus.clear();
  rx(ack);
  ASSERT_TRUE(client.tx_pdus.empty());

  // All dApps left: the map of the indication is empty, and the definition has none.
  bridge->set_subscriptions({});
  task_worker.run_pending_tasks();
  ASSERT_EQ(2U, client.tx_pdus.size());
  for (const e2_message& msg2 : client.tx_pdus) {
    if (msg2.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd) {
      const ran_function_item_s& item2 =
          msg2.pdu.init_msg().value.ric_service_upd()->ran_functions_modified[0].value().ran_function_item();
      ASSERT_EQ(3, item2.ran_function_revision);
      auto def2 = unpack_dapp<e2sm_dapp_ran_function_definition_s>(item2.ran_function_definition);
      ASSERT_FALSE(def2.ran_function_definition_ctrl.ric_ctrl_style_list[0].dapp_e3_subscriptions_present);
    } else {
      auto msg3 = unpack_dapp<e2sm_dapp_ind_msg_s>(msg2.pdu.init_msg().value.ric_ind()->ric_ind_msg);
      ASSERT_EQ(0U, msg3.ric_ind_msg_formats.ind_msg_format2().dapp_e3_subscriptions.size());
    }
  }
}

TEST_F(e2sm_dapp_test, change_that_leaves_the_map_as_it_is_announces_nothing)
{
  connect();
  subscribe(2, 2);
  bridge->set_subscriptions({{7, {1, 2}}, {9, {10}}});
  // A dApp that connected without subscribing to a function is not in the map.
  bridge->set_subscriptions({{7, {1, 2}}, {9, {10}}, {30, {}}});
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_dapp_test, dapp_set_change_before_the_ric_accepted_the_function_sends_no_service_update)
{
  create_du_agent();
  e2_message setup = start_agent();
  client.tx_pdus.clear();
  bridge->set_subscriptions({{1, {1}}});
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());

  // The E2 Setup of the next connection carries the revision in force.
  ASSERT_EQ(1, find_dapp_function(setup)->ran_function_revision);
}

TEST_F(e2sm_dapp_test, ric_service_update_failure_and_timeout_leave_the_agent_serving)
{
  connect();
  bridge->set_subscriptions({{1, {1}}});
  task_worker.run_pending_tasks();
  ASSERT_EQ(1U, client.tx_pdus.size());
  uint16_t transaction_id = client.tx_pdus[0].pdu.init_msg().value.ric_service_upd()->transaction_id;

  e2_message fail;
  fail.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
  fail.pdu.unsuccessful_outcome().value.ric_service_upd_fail()->transaction_id = transaction_id;
  fail.pdu.unsuccessful_outcome().value.ric_service_upd_fail()->cause.set_misc();
  client.tx_pdus.clear();
  rx(fail);

  // The next update goes out, and no answer to it does not block the one after.
  bridge->set_subscriptions({{1, {1}}, {2, {1}}});
  task_worker.run_pending_tasks();
  ASSERT_EQ(1U, client.tx_pdus.size());
  client.tx_pdus.clear();
  bridge->set_subscriptions({{1, {1}}});
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());
  tick(5001);
  ASSERT_EQ(1U, client.tx_pdus.size());
  ASSERT_EQ(4,
            client.tx_pdus[0]
                .pdu.init_msg()
                .value.ric_service_upd()
                ->ran_functions_modified[0]
                ->ran_function_item()
                .ran_function_revision);
}

// CONTROL service.

TEST_F(e2sm_dapp_test, control_is_relayed_to_the_dapp_and_acknowledged_with_the_outcome_of_the_e3_side)
{
  connect();
  bridge->outcome.result       = e2sm_dapp_e3_control_result::applied;
  bridge->outcome.outcome_data = {0x10, 0x20, 0x30};

  control_params p;
  int64_t        before = realtime_ns();
  rx(make_control_request(p));
  int64_t after = realtime_ns();

  // The E3-XAppControlAction carries the dApp, the E3 RAN function, the sequence identifier and the unchanged data.
  ASSERT_EQ(1U, bridge->controls.size());
  ASSERT_EQ(7, bridge->controls[0].dapp_id);
  ASSERT_EQ(1, bridge->controls[0].ran_function_id);
  ASSERT_EQ(42U, bridge->controls[0].sequence_id);
  ASSERT_EQ(p.data, bridge->controls[0].data);
  // The xApp asked for the acknowledge, so the dApp is asked for its answer, of use for as long as the wait.
  ASSERT_TRUE(bridge->controls[0].ack_requested);
  ASSERT_EQ(std::chrono::milliseconds(150), bridge->controls[0].answer_wait);

  const ric_ctrl_ack_s& ack = only_control_ack();
  ASSERT_EQ(ran_function_id, ack->ran_function_id);
  ASSERT_EQ(3U, ack->ric_request_id.ric_requestor_id);
  ASSERT_EQ(4U, ack->ric_request_id.ric_instance_id);
  ASSERT_FALSE(ack->ric_call_process_id_present);
  ASSERT_TRUE(ack->ric_ctrl_outcome_present);
  auto        outcome = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(ack->ric_ctrl_outcome);
  const auto& o       = outcome.ric_ctrl_outcome_formats.ctrl_outcome_format1();
  // The time the outcome is built, not the timestamp of the control header.
  ASSERT_TRUE(o.timestamp_present);
  ASSERT_NE(*p.timestamp, o.timestamp);
  ASSERT_GE(o.timestamp, before);
  ASSERT_LE(o.timestamp, after);
  ASSERT_TRUE(o.sequence_id_present);
  ASSERT_EQ(42, o.sequence_id);
  ASSERT_TRUE(o.e3_ctrl_outcome_present);
  ASSERT_EQ(byte_buffer::create({0x10, 0x20, 0x30}).value(), o.e3_ctrl_outcome);
}

// E2SM-DAPP serves no INSERT: a control with a RIC Call Process ID is refused before it reaches a dApp, and the failure
// echoes the identifier.
TEST_F(e2sm_dapp_test, control_with_a_call_process_id_is_refused_and_not_relayed)
{
  connect();
  control_params p;
  p.call_process_id = true;
  rx(make_control_request(p));
  EXPECT_TRUE(bridge->controls.empty());
  const ric_ctrl_fail_s& fail = only_control_failure();
  ASSERT_EQ(cause_c::types_opts::ric_request, fail->cause.type().value);
  EXPECT_EQ(cause_ric_request_e::ric_call_process_id_invalid, fail->cause.ric_request().value);
  ASSERT_TRUE(fail->ric_call_process_id_present);
  EXPECT_EQ(1U, fail->ric_call_process_id.to_number());
  EXPECT_FALSE(fail->ric_ctrl_outcome_present);
}

TEST_F(e2sm_dapp_test, acknowledge_waits_for_the_outcome_of_the_dapp)
{
  connect();
  bridge->mode = scripted_e3_bridge::answer::later;
  rx(make_control_request({}));
  ASSERT_EQ(1U, bridge->controls.size());
  tick(100);
  ASSERT_TRUE(client.tx_pdus.empty());

  // The outcome arrives from the thread of the E3 agent.
  std::thread e3_thread([this]() { bridge->pending[0]({e2sm_dapp_e3_control_result::applied, {0x77}}); });
  e3_thread.join();
  task_worker.run_pending_tasks();
  const ric_ctrl_ack_s& ack = only_control_ack();
  auto                  out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(ack->ric_ctrl_outcome);
  ASSERT_EQ(byte_buffer::create({0x77}).value(), out.ric_ctrl_outcome_formats.ctrl_outcome_format1().e3_ctrl_outcome);

  // A second completion of the same control, and one after the wait ended, change nothing.
  client.tx_pdus.clear();
  bridge->pending[0]({e2sm_dapp_e3_control_result::rejected, {}});
  task_worker.run_pending_tasks();
  ASSERT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_dapp_test, control_without_outcome_in_time_ends_in_a_ric_control_failure_with_cause_and_outcome)
{
  connect();
  bridge->mode = scripted_e3_bridge::answer::never;
  rx(make_control_request({}));
  tick(149);
  ASSERT_TRUE(client.tx_pdus.empty());
  tick(2);

  // A failure, with a cause and with the outcome that names the procedure.
  const ric_ctrl_fail_s& fail = only_control_failure();
  ASSERT_EQ(ran_function_id, fail->ran_function_id);
  ASSERT_EQ(cause_c::types_opts::ric_request, fail->cause.type().value);
  ASSERT_EQ(cause_ric_request_e::ctrl_timer_expired, fail->cause.ric_request().value);
  ASSERT_TRUE(fail->ric_ctrl_outcome_present);
  auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(fail->ric_ctrl_outcome);
  ASSERT_TRUE(out.ric_ctrl_outcome_formats.ctrl_outcome_format1().timestamp_present);
  ASSERT_EQ(42, out.ric_ctrl_outcome_formats.ctrl_outcome_format1().sequence_id);
  ASSERT_FALSE(out.ric_ctrl_outcome_formats.ctrl_outcome_format1().e3_ctrl_outcome_present);

  // The next control is served.
  client.tx_pdus.clear();
  bridge->mode = scripted_e3_bridge::answer::at_once;
  rx(make_control_request({}));
  only_control_ack();
}

TEST_F(e2sm_dapp_test, control_is_answered_once_whichever_of_outcome_and_timer_comes_first)
{
  connect();
  bridge->mode = scripted_e3_bridge::answer::later;

  // The timer first: the failure is the answer, and the outcome that follows it is dropped.
  rx(make_control_request({}));
  tick(151);
  ASSERT_EQ(cause_ric_request_e::ctrl_timer_expired, only_control_failure()->cause.ric_request().value);
  client.tx_pdus.clear();
  std::thread late([this]() { bridge->pending[0]({e2sm_dapp_e3_control_result::applied, {0x01}, {}}); });
  late.join();
  task_worker.run_pending_tasks();
  tick(200);
  ASSERT_TRUE(client.tx_pdus.empty());

  // The outcome first, one tick before the timer: the acknowledge is the answer, and the timer finds nothing.
  rx(make_control_request({}));
  tick(149);
  ASSERT_TRUE(client.tx_pdus.empty());
  bridge->pending[1]({e2sm_dapp_e3_control_result::applied, {0x02}, {}});
  task_worker.run_pending_tasks();
  auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(only_control_ack()->ric_ctrl_outcome);
  ASSERT_EQ(byte_buffer::create({0x02}).value(), out.ric_ctrl_outcome_formats.ctrl_outcome_format1().e3_ctrl_outcome);
  client.tx_pdus.clear();
  tick(200);
  ASSERT_TRUE(client.tx_pdus.empty());

  // The dApp leaves while the control waits: the failure is the answer, and neither a late answer nor the timer
  // adds one.
  rx(make_control_request({}));
  tick(10);
  bridge->pending[2]({e2sm_dapp_e3_control_result::dapp_not_connected, {}, {}});
  task_worker.run_pending_tasks();
  ASSERT_EQ(cause_ric_request_e::sys_not_ready, only_control_failure()->cause.ric_request().value);
  client.tx_pdus.clear();
  bridge->pending[2]({e2sm_dapp_e3_control_result::applied, {0x03}, {}});
  task_worker.run_pending_tasks();
  tick(200);
  ASSERT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_dapp_test, refusal_of_the_dapp_is_a_ric_control_failure_with_its_account_after_the_wait)
{
  connect();
  bridge->mode = scripted_e3_bridge::answer::later;
  rx(make_control_request({}));
  tick(20);
  ASSERT_TRUE(client.tx_pdus.empty());
  bridge->pending[0]({e2sm_dapp_e3_control_result::rejected, {0xde, 0xad}, "invalidRequest: no such knob"});
  task_worker.run_pending_tasks();
  const ric_ctrl_fail_s& fail = only_control_failure();
  ASSERT_EQ(cause_ric_request_e::ctrl_failed_to_execute, fail->cause.ric_request().value);
  auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(fail->ric_ctrl_outcome);
  ASSERT_EQ(42, out.ric_ctrl_outcome_formats.ctrl_outcome_format1().sequence_id);
  ASSERT_EQ(byte_buffer::create({0xde, 0xad}).value(),
            out.ric_ctrl_outcome_formats.ctrl_outcome_format1().e3_ctrl_outcome);
}

TEST_F(e2sm_dapp_test, control_that_the_e3_side_fails_ends_in_a_ric_control_failure_with_its_cause)
{
  connect();
  struct expectation {
    e2sm_dapp_e3_control_result  result;
    cause_ric_request_e::options cause;
  };
  for (expectation e :
       {expectation{e2sm_dapp_e3_control_result::rejected, cause_ric_request_e::ctrl_failed_to_execute},
        expectation{e2sm_dapp_e3_control_result::dapp_not_connected, cause_ric_request_e::sys_not_ready},
        expectation{e2sm_dapp_e3_control_result::overloaded, cause_ric_request_e::function_res_limit}}) {
    client.tx_pdus.clear();
    bridge->outcome.result       = e.result;
    bridge->outcome.outcome_data = {0x0f};
    rx(make_control_request({}));
    const ric_ctrl_fail_s& fail = only_control_failure();
    ASSERT_EQ(e.cause, fail->cause.ric_request().value);
    ASSERT_TRUE(fail->ric_ctrl_outcome_present);
    auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(fail->ric_ctrl_outcome);
    // The account of the service model goes with the failure.
    ASSERT_EQ(byte_buffer::create({0x0f}).value(), out.ric_ctrl_outcome_formats.ctrl_outcome_format1().e3_ctrl_outcome);
  }
}

TEST_F(e2sm_dapp_test, control_without_ack_request_is_applied_and_not_answered)
{
  connect();
  // "no ack" is relayed and answered by nothing.
  control_params p;
  p.ack_request = false;
  rx(make_control_request(p));
  ASSERT_EQ(1U, bridge->controls.size());
  ASSERT_TRUE(client.tx_pdus.empty());
  // The dApp is not asked for an answer that nobody waits for.
  ASSERT_FALSE(bridge->controls[0].ack_requested);

  // A failure is answered whatever the request asked.
  bridge->outcome.result = e2sm_dapp_e3_control_result::rejected;
  rx(make_control_request(p));
  ASSERT_EQ(2U, bridge->controls.size());
  only_control_failure();

  // An absent IE counts as a request for the acknowledge.
  client.tx_pdus.clear();
  bridge->outcome.result = e2sm_dapp_e3_control_result::applied;
  p.ack_request          = std::nullopt;
  rx(make_control_request(p));
  only_control_ack();
  ASSERT_TRUE(bridge->controls[2].ack_requested);
}

TEST_F(e2sm_dapp_test, control_with_data_size_unlike_the_octet_count_is_refused_and_not_relayed)
{
  connect();
  // The data-size of the control differs from the octet count of the message.
  control_params p;
  p.data_size = 2;
  rx(make_control_request(p));
  ASSERT_TRUE(bridge->controls.empty());
  const ric_ctrl_fail_s& fail = only_control_failure();
  ASSERT_EQ(cause_ric_request_e::ctrl_msg_invalid, fail->cause.ric_request().value);
}

TEST_F(e2sm_dapp_test, control_that_does_not_decode_or_that_e3_cannot_carry_is_refused)
{
  connect();
  auto expect_invalid = [this](const e2_message& msg) {
    client.tx_pdus.clear();
    rx(msg);
    ASSERT_TRUE(bridge->controls.empty());
    ASSERT_EQ(cause_ric_request_e::ctrl_msg_invalid, only_control_failure()->cause.ric_request().value);
  };

  e2_message bad_hdr = make_control_request({});
  bad_hdr.pdu.init_msg().value.ric_ctrl_request()->ric_ctrl_hdr.from_string("ff");
  expect_invalid(bad_hdr);
  e2_message bad_msg = make_control_request({});
  bad_msg.pdu.init_msg().value.ric_ctrl_request()->ric_ctrl_msg.from_string("0000");
  expect_invalid(bad_msg);

  // E3AP carries dApp and RAN function identifiers in 1..65535 and sequence identifiers in 1..4294967295.
  control_params p;
  p.dapp_id = 65536;
  expect_invalid(make_control_request(p));
  p         = {};
  p.dapp_id = 0;
  expect_invalid(make_control_request(p));
  p             = {};
  p.e3_function = 4294967295ULL;
  expect_invalid(make_control_request(p));
  p             = {};
  p.sequence_id = 4294967296LL;
  expect_invalid(make_control_request(p));
  p             = {};
  p.sequence_id = -1;
  expect_invalid(make_control_request(p));
}

TEST_F(e2sm_dapp_test, control_without_sequence_id_is_relayed_without_one)
{
  connect();
  for (std::optional<int64_t> seq : {std::optional<int64_t>{}, std::optional<int64_t>{0}}) {
    client.tx_pdus.clear();
    bridge->controls.clear();
    control_params p;
    p.sequence_id = seq;
    p.timestamp   = std::nullopt;
    rx(make_control_request(p));
    ASSERT_EQ(1U, bridge->controls.size());
    ASSERT_FALSE(bridge->controls[0].sequence_id.has_value());
    auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(only_control_ack()->ric_ctrl_outcome);
    ASSERT_TRUE(out.ric_ctrl_outcome_formats.ctrl_outcome_format1().timestamp_present);
    ASSERT_FALSE(out.ric_ctrl_outcome_formats.ctrl_outcome_format1().sequence_id_present);
  }

  // Such a control waits for the answer of its dApp like any other, and its outcome carries the account of the dApp
  // and still no sequence identifier.
  client.tx_pdus.clear();
  bridge->controls.clear();
  bridge->mode = scripted_e3_bridge::answer::later;
  control_params p;
  p.sequence_id = std::nullopt;
  rx(make_control_request(p));
  ASSERT_TRUE(bridge->controls[0].ack_requested);
  ASSERT_TRUE(client.tx_pdus.empty());
  bridge->pending[0]({e2sm_dapp_e3_control_result::applied, {0x44}, {}});
  task_worker.run_pending_tasks();
  auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(only_control_ack()->ric_ctrl_outcome);
  ASSERT_FALSE(out.ric_ctrl_outcome_formats.ctrl_outcome_format1().sequence_id_present);
  ASSERT_EQ(byte_buffer::create({0x44}).value(), out.ric_ctrl_outcome_formats.ctrl_outcome_format1().e3_ctrl_outcome);
}

TEST_F(e2sm_dapp_test, control_for_another_ran_function_is_refused)
{
  connect();
  e2_message msg                                               = make_control_request({});
  msg.pdu.init_msg().value.ric_ctrl_request()->ran_function_id = 254;
  rx(msg);
  ASSERT_TRUE(bridge->controls.empty());
  ASSERT_EQ(cause_ric_request_e::ran_function_id_invalid, only_control_failure()->cause.ric_request().value);
}

// The loop: report up, control down, outcome back.

TEST_F(e2sm_dapp_test, report_control_and_outcome_keep_one_sequence_id)
{
  connect();
  subscribe(1, 1);

  std::vector<uint8_t> report = {0x0a, 0x0b};
  bridge->report(9, 10, 777, report);
  task_worker.run_pending_tasks();
  auto hdr = unpack_dapp<e2sm_dapp_ind_hdr_s>(only_indication()->ric_ind_hdr);
  client.tx_pdus.clear();

  // The xApp echoes the dApp, the E3 RAN function and the sequence identifier of the report.
  control_params p;
  p.dapp_id     = hdr.ric_ind_hdr_formats.ind_hdr_format1().dapp_id;
  p.e3_function = hdr.ric_ind_hdr_formats.ind_hdr_format1().ran_function_id;
  p.sequence_id = hdr.ric_ind_hdr_formats.ind_hdr_format1().sequence_id;
  bridge->mode  = scripted_e3_bridge::answer::later;
  rx(make_control_request(p));
  ASSERT_EQ(9, bridge->controls[0].dapp_id);
  ASSERT_EQ(10, bridge->controls[0].ran_function_id);
  ASSERT_EQ(777U, bridge->controls[0].sequence_id);

  tick(20);
  bridge->pending[0]({e2sm_dapp_e3_control_result::applied, {0x01}});
  task_worker.run_pending_tasks();
  auto out = unpack_dapp<e2sm_dapp_ctrl_outcome_s>(only_control_ack()->ric_ctrl_outcome);
  ASSERT_EQ(777, out.ric_ctrl_outcome_formats.ctrl_outcome_format1().sequence_id);
  ASSERT_GE(out.ric_ctrl_outcome_formats.ctrl_outcome_format1().timestamp,
            hdr.ric_ind_hdr_formats.ind_hdr_format1().timestamp);
}

TEST_F(e2sm_dapp_test, agent_is_destroyed_with_a_control_pending_and_reports_in_flight)
{
  connect();
  subscribe(1, 1);
  bridge->mode = scripted_e3_bridge::answer::later;
  rx(make_control_request({}));
  std::vector<uint8_t> data = {0x01};
  bridge->report(7, 1, 1, data);
  e2agent.reset();
  ASSERT_TRUE(bridge->observers.empty());
  // The late completion and the queued report find nothing to act on.
  bridge->pending[0]({e2sm_dapp_e3_control_result::applied, {}});
  task_worker.run_pending_tasks();
}

namespace {

/// Observer that counts the E3 events it receives.
struct counting_e3_observer final : public e2sm_dapp_e3_observer {
  void on_dapp_report(const e2sm_dapp_e3_report& report) override
  {
    ++nof_reports;
    last_dapp_id = report.dapp_id;
  }
  void on_dapp_set_changed() override { ++nof_set_changes; }

  unsigned nof_reports     = 0;
  unsigned nof_set_changes = 0;
  uint32_t last_dapp_id    = 0;
};

} // namespace

TEST(e2sm_dapp_e3_bridge_relay_test, relay_without_e3_side_answers_as_a_node_without_dapps)
{
  e2sm_dapp_e3_bridge_relay relay;
  counting_e3_observer      observer;
  relay.add_observer(observer);

  EXPECT_TRUE(relay.get_dapp_subscriptions().empty());
  std::optional<e2sm_dapp_e3_control_outcome> outcome;
  relay.send_xapp_control({}, [&outcome](e2sm_dapp_e3_control_outcome o) { outcome = std::move(o); });
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(outcome->result, e2sm_dapp_e3_control_result::dapp_not_connected);
  // A control without completion is dropped.
  relay.send_xapp_control({}, {});
  EXPECT_EQ(observer.nof_set_changes, 0U);
}

TEST(e2sm_dapp_e3_bridge_relay_test, attach_registers_the_observers_with_the_e3_side_and_tells_them_the_set_changed)
{
  e2sm_dapp_e3_bridge_relay relay;
  counting_e3_observer      first;
  counting_e3_observer      second;
  relay.add_observer(first);
  relay.add_observer(second);

  auto e3 = std::make_shared<scripted_e3_bridge>();
  e3->subscriptions.push_back({7, {1, 2}});
  relay.attach(e3);
  ASSERT_EQ(e3->observers.size(), 2U);
  EXPECT_EQ(first.nof_set_changes, 1U);
  EXPECT_EQ(second.nof_set_changes, 1U);
  ASSERT_EQ(relay.get_dapp_subscriptions().size(), 1U);
  EXPECT_EQ(relay.get_dapp_subscriptions()[0], (e2sm_dapp_e3_subscription{7, {1, 2}}));

  // The reports of the E3 side reach the observers directly.
  std::vector<uint8_t> data = {0x01};
  e3->report(7, 1, std::nullopt, data);
  EXPECT_EQ(first.nof_reports, 1U);
  EXPECT_EQ(second.last_dapp_id, 7U);

  // An observer added after the attach is registered with the E3 side at once.
  counting_e3_observer late;
  relay.add_observer(late);
  EXPECT_EQ(e3->observers.size(), 3U);
  EXPECT_EQ(late.nof_set_changes, 0U);
}

TEST(e2sm_dapp_e3_bridge_relay_test, controls_are_forwarded_to_the_attached_e3_side)
{
  e2sm_dapp_e3_bridge_relay relay;
  auto                      e3 = std::make_shared<scripted_e3_bridge>();
  e3->outcome                  = {e2sm_dapp_e3_control_result::applied, {0x0a}, {}};
  relay.attach(e3);

  e2sm_dapp_e3_control control;
  control.dapp_id         = 3;
  control.ran_function_id = 4;
  control.data            = {0x05, 0x06};
  std::optional<e2sm_dapp_e3_control_outcome> outcome;
  relay.send_xapp_control(control, [&outcome](e2sm_dapp_e3_control_outcome o) { outcome = std::move(o); });
  ASSERT_EQ(e3->controls.size(), 1U);
  EXPECT_EQ(e3->controls[0].dapp_id, 3U);
  EXPECT_EQ(e3->controls[0].data, control.data);
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(outcome->result, e2sm_dapp_e3_control_result::applied);
  EXPECT_EQ(outcome->outcome_data, std::vector<uint8_t>{0x0a});
}

TEST(e2sm_dapp_e3_bridge_relay_test, replacing_or_detaching_the_e3_side_moves_the_observers_off_the_previous_one)
{
  e2sm_dapp_e3_bridge_relay relay;
  counting_e3_observer      observer;
  relay.add_observer(observer);
  auto old_e3 = std::make_shared<scripted_e3_bridge>();
  auto new_e3 = std::make_shared<scripted_e3_bridge>();
  new_e3->subscriptions.push_back({9, {5}});

  relay.attach(old_e3);
  relay.attach(new_e3);
  EXPECT_TRUE(old_e3->observers.empty());
  ASSERT_EQ(new_e3->observers.size(), 1U);
  EXPECT_EQ(observer.nof_set_changes, 2U);
  EXPECT_EQ(relay.get_dapp_subscriptions()[0].dapp_id, 9U);

  relay.detach();
  EXPECT_TRUE(new_e3->observers.empty());
  EXPECT_EQ(observer.nof_set_changes, 3U);
  EXPECT_TRUE(relay.get_dapp_subscriptions().empty());
  std::optional<e2sm_dapp_e3_control_outcome> outcome;
  relay.send_xapp_control({}, [&outcome](e2sm_dapp_e3_control_outcome o) { outcome = std::move(o); });
  ASSERT_TRUE(outcome.has_value());
  EXPECT_EQ(outcome->result, e2sm_dapp_e3_control_result::dapp_not_connected);
  EXPECT_TRUE(new_e3->controls.empty());
}

TEST(e2sm_dapp_e3_bridge_relay_test, removed_observer_is_removed_from_the_e3_side_and_hears_no_more_changes)
{
  e2sm_dapp_e3_bridge_relay relay;
  counting_e3_observer      kept;
  counting_e3_observer      removed;
  relay.add_observer(kept);
  relay.add_observer(removed);
  auto e3 = std::make_shared<scripted_e3_bridge>();
  relay.attach(e3);

  relay.remove_observer(removed);
  ASSERT_EQ(e3->observers.size(), 1U);
  EXPECT_EQ(e3->observers[0], &kept);
  relay.detach();
  EXPECT_EQ(kept.nof_set_changes, 2U);
  EXPECT_EQ(removed.nof_set_changes, 1U);

  // An observer removed while the relay is detached is not registered by a later attach.
  relay.remove_observer(kept);
  relay.attach(e3);
  EXPECT_TRUE(e3->observers.empty());
  EXPECT_EQ(kept.nof_set_changes, 2U);
}
