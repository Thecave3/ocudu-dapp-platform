// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the E2 adapter of the RAN function cores on a DU E2 agent, between a scripted RIC and a scripted
/// core.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/core/scripted_function_core.h"
#include "ocudu/e2/e2_du_factory.h"
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2ap;

namespace {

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

template <class Octets>
std::vector<uint8_t> to_octets(const Octets& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

} // namespace

class e2sm_core_adapter_test : public ::testing::Test
{
protected:
  static constexpr uint16_t ran_function_id = 77;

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
    factory              = timer_factory{timers, task_worker};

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
                                                   .function_cores = {{ran_function_id, core}}});
    task_worker.run_pending_tasks();
    e2agent->start();
    task_worker.run_pending_tasks();
    ASSERT_FALSE(client.tx_pdus.empty());
    setup_request = client.tx_pdus.back();
  }

  void TearDown() override
  {
    e2agent.reset();
    ocudulog::flush();
  }

  void connect()
  {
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

  e2_message subscribe(uint32_t                    requestor_id,
                       const std::vector<uint8_t>& trigger,
                       const std::vector<uint8_t>& action,
                       ric_action_type_e::options  type = ric_action_type_e::report)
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
    item.ric_action_id         = 3;
    item.ric_action_type       = type;
    item.ric_action_definition = to_buffer(action);
    client.tx_pdus.clear();
    rx(msg);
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

  e2_message make_control(const std::vector<uint8_t>& header, const std::vector<uint8_t>& message)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
    ric_ctrl_request_s& req              = msg.pdu.init_msg().value.ric_ctrl_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = 21;
    req->ric_request_id.ric_instance_id  = 0;
    req->ric_ctrl_ack_request_present    = true;
    req->ric_ctrl_ack_request.value      = ric_ctrl_ack_request_e::ack;
    req->ric_ctrl_hdr                    = to_buffer(header);
    req->ric_ctrl_msg                    = to_buffer(message);
    return msg;
  }

  e2ap_config                             cfg;
  timer_factory                           factory;
  timer_manager                           timers;
  manual_task_worker                      task_worker{64};
  recording_e2_connection_client          client;
  dummy_e2_du_metrics                     du_metrics;
  dummy_f1ap_ue_id_translator             f1ap_ue_id_mapper;
  dummy_du_configurator                   du_configurator;
  std::shared_ptr<scripted_function_core> core = std::make_shared<scripted_function_core>();
  std::unique_ptr<e2_agent>               e2agent;
  e2_message                              setup_request;
};

TEST_F(e2sm_core_adapter_test, e2_setup_announces_the_function_with_the_definition_of_the_core)
{
  const auto& functions = setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added;
  ASSERT_EQ(functions.size(), 1U);
  const ran_function_item_s& item = functions[0].value().ran_function_item();
  EXPECT_EQ(item.ran_function_id, ran_function_id);
  EXPECT_EQ(item.ran_function_o_id.to_string(), core->definition().oid);
  EXPECT_EQ(item.ran_function_revision, 3U);
  EXPECT_EQ(to_octets(item.ran_function_definition), core->definition().encoded);
}

TEST_F(e2sm_core_adapter_test, a_subscription_hands_the_core_its_octets_and_reports_become_indications)
{
  connect();
  e2_message answer = subscribe(11, {0x11, 0x12}, {0x21, 0x22, 0x23});
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(core->nof_live(), 1U);
  EXPECT_EQ(core->subscriptions.back().event_trigger, (std::vector<uint8_t>{0x11, 0x12}));
  EXPECT_EQ(core->subscriptions.back().action_definition, (std::vector<uint8_t>{0x21, 0x22, 0x23}));

  // The core reports from a thread of its own. The indication leaves from the E2 executor.
  std::thread([&]() { core->emit({0xa1, 0xa2}, {0xb1}); }).join();
  EXPECT_TRUE(client.tx_pdus.empty());
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  const ric_ind_s& indication = client.tx_pdus[0].pdu.init_msg().value.ric_ind();
  EXPECT_EQ(indication->ran_function_id, ran_function_id);
  EXPECT_EQ(indication->ric_request_id.ric_requestor_id, 11U);
  EXPECT_EQ(indication->ric_action_id, 3U);
  EXPECT_EQ(indication->ric_ind_type.value, ric_ind_type_e::report);
  EXPECT_EQ(to_octets(indication->ric_ind_hdr), (std::vector<uint8_t>{0xa1, 0xa2}));
  EXPECT_EQ(to_octets(indication->ric_ind_msg), std::vector<uint8_t>{0xb1});

  // After the deletion the core has no subscription and a late report finds no sender.
  unsubscribe(11);
  EXPECT_EQ(core->nof_live(), 0U);
  core->emit({0xa3}, {0xb3});
  task_worker.run_pending_tasks();
  EXPECT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2sm_core_adapter_test, refusals_of_the_core_become_subscription_failures_with_the_cause)
{
  connect();
  e2_message answer = subscribe(12, {0xee}, {0x21});
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::event_trigger_not_supported);

  answer = subscribe(13, {0x11}, {0xee});
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::action_not_supported);

  answer = subscribe(14, {0x11}, {0x21}, ric_action_type_e::insert);
  EXPECT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(core->nof_live(), 0U);
}

TEST_F(e2sm_core_adapter_test, a_control_is_acknowledged_with_the_outcome_when_the_core_answers)
{
  connect();
  rx(make_control({0xc1}, {0xc2, 0xc3}));
  // The core has the control and has not answered: nothing is sent.
  ASSERT_EQ(core->controls.size(), 1U);
  EXPECT_TRUE(client.tx_pdus.empty());
  EXPECT_EQ(core->controls[0].origin.interface, control_interface::e2);
  EXPECT_EQ(core->controls[0].header, std::vector<uint8_t>{0xc1});
  EXPECT_EQ(core->controls[0].message, (std::vector<uint8_t>{0xc2, 0xc3}));

  control_outcome outcome;
  outcome.status  = control_status::applied;
  outcome.outcome = {0x0a, 0x0b};
  std::thread([&]() { core->controls[0].complete(outcome); }).join();
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const ric_ctrl_ack_s& ack = client.tx_pdus[0].pdu.successful_outcome().value.ric_ctrl_ack();
  EXPECT_EQ(ack->ric_request_id.ric_requestor_id, 21U);
  ASSERT_TRUE(ack->ric_ctrl_outcome_present);
  EXPECT_EQ(to_octets(ack->ric_ctrl_outcome), (std::vector<uint8_t>{0x0a, 0x0b}));
}

TEST_F(e2sm_core_adapter_test, a_refused_control_is_a_failure_with_the_mapped_cause)
{
  connect();
  const std::pair<control_status, cause_ric_request_e::options> causes[] = {
      {control_status::invalid_request, cause_ric_request_e::ctrl_msg_invalid},
      {control_status::not_supported, cause_ric_request_e::action_not_supported},
      {control_status::target_slot_missed, cause_ric_request_e::ctrl_failed_to_execute},
      {control_status::failed, cause_ric_request_e::ctrl_failed_to_execute}};
  for (const auto& [status, cause] : causes) {
    client.tx_pdus.clear();
    core->answer_inline          = control_outcome{};
    core->answer_inline->status  = status;
    core->answer_inline->outcome = {0x77};
    rx(make_control({0xc1}, {0xc2}));
    ASSERT_EQ(client.tx_pdus.size(), 1U);
    ASSERT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
    const ric_ctrl_fail_s& failure = client.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail();
    EXPECT_EQ(failure->cause.ric_request().value, cause);
    // The outcome of the service model accompanies a failure too: it states the slot seen when a target was missed.
    ASSERT_TRUE(failure->ric_ctrl_outcome_present);
    EXPECT_EQ(to_octets(failure->ric_ctrl_outcome), std::vector<uint8_t>{0x77});
  }
}

TEST_F(e2sm_core_adapter_test, a_control_with_a_call_process_id_is_failed_without_reaching_the_core)
{
  // A core serves no INSERT: the RIC Control procedure refuses the control before the adapter decodes it.
  connect();
  e2_message          msg          = make_control({0xc1}, {0xc2});
  ric_ctrl_request_s& req          = msg.pdu.init_msg().value.ric_ctrl_request();
  req->ric_call_process_id_present = true;
  req->ric_call_process_id.from_number(1);
  rx(msg);
  EXPECT_TRUE(core->controls.empty());
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const ric_ctrl_fail_s& failure = client.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  EXPECT_EQ(failure->cause.ric_request().value, cause_ric_request_e::ric_call_process_id_invalid);
  ASSERT_TRUE(failure->ric_call_process_id_present);
  EXPECT_EQ(failure->ric_call_process_id.to_number(), 1U);
}

// A core without CONTROL style, as the one of E2SM-KPM: a control with a RIC Call Process ID gets the answer of any
// control that the function does not serve.
TEST_F(e2sm_core_adapter_test, a_core_without_controls_answers_a_control_with_a_call_process_id_as_any_control)
{
  core->clear_control_styles();
  connect();
  for (bool with_call_process_id : {false, true}) {
    client.tx_pdus.clear();
    e2_message          msg = make_control({0xc1}, {0xc2});
    ric_ctrl_request_s& req = msg.pdu.init_msg().value.ric_ctrl_request();
    if (with_call_process_id) {
      req->ric_call_process_id_present = true;
      req->ric_call_process_id.from_number(1);
    }
    rx(msg);
    EXPECT_TRUE(core->controls.empty());
    ASSERT_EQ(client.tx_pdus.size(), 1U);
    ASSERT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
    const ric_ctrl_fail_s& failure = client.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail();
    EXPECT_EQ(failure->cause.ric_request().value, cause_ric_request_e::action_not_supported) << with_call_process_id;
    EXPECT_EQ(failure->ric_call_process_id_present, with_call_process_id);
  }
}

TEST_F(e2sm_core_adapter_test, an_agent_that_stops_before_the_outcome_is_not_resumed_by_it)
{
  connect();
  rx(make_control({0xc1}, {0xc2}));
  ASSERT_EQ(core->controls.size(), 1U);
  e2agent.reset();
  control_outcome outcome;
  outcome.status = control_status::applied;
  core->controls[0].complete(outcome);
  task_worker.run_pending_tasks();
}
