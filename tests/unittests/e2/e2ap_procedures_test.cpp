// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the E2AP procedures of a DU E2 agent other than E2 Setup, RIC Subscription and RIC Control, between
/// a scripted RIC and a scripted RAN function core.
///
/// Every PDU that the agent sends, and every PDU that the scripted RIC sends, goes through the E2AP codec: it is
/// packed, unpacked and packed again, and both encodings must be equal. The agent receives the decoded copy.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/procedures/e2ap_connection_update_procedure.h"
#include "lib/e2/procedures/e2ap_e2_node_configuration_update_procedure.h"
#include "lib/e2/procedures/e2ap_error_indication.h"
#include "lib/e2/procedures/e2ap_ric_service_update_procedure.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/e2/common/e2ap_asn1_packer.h"
#include "tests/unittests/ran_functions/core/scripted_function_core.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/support/async/async_test_utils.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2ap;

namespace {

/// Packs a PDU. Fails the test if the codec cannot.
std::vector<uint8_t> pack_pdu(const e2_message& msg)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, msg.pdu), asn1::OCUDUASN_SUCCESS)
      << "E2AP codec cannot pack " << msg.pdu.type().to_string() << "." << get_message_type_str(msg.pdu);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Passes a PDU through the E2AP codec and returns the decoded copy. Fails the test if the encodings differ.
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

/// RIC side of the connection that keeps every PDU the E2 agent sends, after a codec round trip.
class recording_e2_connection_client final : public e2_connection_client
{
  class tx_notifier final : public e2_message_notifier
  {
  public:
    explicit tx_notifier(recording_e2_connection_client& parent_) : parent(parent_) {}
    ~tx_notifier() override { parent.connected = false; }
    void on_new_message(const e2_message& msg) override { parent.tx_pdus.push_back(round_trip(msg)); }

  private:
    recording_e2_connection_client& parent;
  };

public:
  std::unique_ptr<e2_message_notifier>
  handle_e2_connection_request(std::unique_ptr<e2_message_notifier> e2_rx_pdu_notifier_) override
  {
    e2_rx_pdu_notifier = std::move(e2_rx_pdu_notifier_);
    connected          = true;
    return std::make_unique<tx_notifier>(*this);
  }

  /// Takes the TNL association down from the side of the RIC.
  void close_association_by_ric() { e2_rx_pdu_notifier.reset(); }

  std::vector<e2_message> tx_pdus;
  bool                    connected = false;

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

/// Sink of the reports of a subscription that another adapter of the core holds, as the E3 agent does.
struct counting_sink final : public report_sink {
  void     on_report(const report& indication) noexcept override { ++nof_reports; }
  unsigned nof_reports = 0;
};

} // namespace

class e2ap_procedures_test : public ::testing::Test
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

    auto owned_collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector            = owned_collector.get();
    collector->deliver(e2_node_component_interface_type::f1,
                       byte_buffer::create({0x01, 0x02}).value(),
                       byte_buffer::create({0x03}).value(),
                       static_cast<gnb_du_id_t>(5));
    e2agent = create_e2_du_agent(cfg,
                                 e2ap_dependencies{.e2_client                      = client,
                                                   .e2_metrics_var                 = &du_metrics,
                                                   .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                   .du_configurator                = &du_configurator,
                                                   .timers                         = factory,
                                                   .e2_exec                        = task_worker,
                                                   .node_component_config_provider = std::move(owned_collector),
                                                   .logger         = ocudulog::fetch_basic_logger("TEST"),
                                                   .function_cores = {{ran_function_id, core}}});
    task_worker.run_pending_tasks();
    e2agent->start();
    task_worker.run_pending_tasks();
    ASSERT_FALSE(client.tx_pdus.empty());
    setup_request = client.tx_pdus.back();
    connect();
  }

  void TearDown() override
  {
    e2agent.reset();
    ocudulog::flush();
  }

  void connect()
  {
    e2_message setup_response;
    setup_response.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2SETUP);
    e2setup_resp_s& resp = setup_response.pdu.successful_outcome().value.e2setup_resp();
    resp->transaction_id = get_transaction_id(setup_request.pdu).value();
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
    ASSERT_TRUE(e2agent->is_ric_connected());
    client.tx_pdus.clear();
  }

  /// Hands the agent a PDU of the RIC, after a codec round trip.
  void rx(const e2_message& msg)
  {
    e2agent->get_e2_interface().handle_message(round_trip(msg));
    task_worker.run_pending_tasks();
  }

  /// Hands the agent a PDU of the RIC and returns the only PDU that the agent answers with.
  e2_message rx_answer(const e2_message& msg)
  {
    client.tx_pdus.clear();
    rx(msg);
    EXPECT_EQ(1U, client.tx_pdus.size());
    e2_message answer = client.tx_pdus.empty() ? e2_message{} : client.tx_pdus.back();
    client.tx_pdus.clear();
    return answer;
  }

  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      task_worker.run_pending_tasks();
    }
  }

  static void add_action(ric_sub_request_s& req, uint16_t action_id, const std::vector<uint8_t>& definition)
  {
    auto& list = req->ric_sub_details.ric_action_to_be_setup_list;
    list.resize(list.size() + 1);
    list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_SETUP_ITEM);
    auto& item                 = list.back()->ric_action_to_be_setup_item();
    item.ric_action_id         = action_id;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = to_buffer(definition);
  }

  /// Subscribes with one REPORT action per definition, with action identifiers 1, 2, ...
  e2_message subscribe(uint32_t                                 requestor_id,
                       const std::vector<uint8_t>&              trigger,
                       const std::vector<std::vector<uint8_t>>& actions)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = to_buffer(trigger);
    for (unsigned i = 0; i != actions.size(); ++i) {
      add_action(req, i + 1, actions[i]);
    }
    return rx_answer(msg);
  }

  e2_message make_modification(uint32_t requestor_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD);
    ric_sub_mod_request_s& req           = msg.pdu.init_msg().value.ric_sub_mod_request();
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    return msg;
  }

  static void remove_action(e2_message& msg, uint16_t action_id)
  {
    ric_sub_mod_request_s& req                       = msg.pdu.init_msg().value.ric_sub_mod_request();
    req->ric_actions_to_be_remd_for_mod_list_present = true;
    auto& list                                       = req->ric_actions_to_be_remd_for_mod_list;
    list.resize(list.size() + 1);
    list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_REMD_FOR_MOD_ITEM);
    list.back()->ric_action_to_be_remd_for_mod_item().ric_action_id = action_id;
  }

  static void modify_action(e2_message& msg, uint16_t action_id, const std::vector<uint8_t>& definition)
  {
    ric_sub_mod_request_s& req                           = msg.pdu.init_msg().value.ric_sub_mod_request();
    req->ric_actions_to_be_modified_for_mod_list_present = true;
    auto& list                                           = req->ric_actions_to_be_modified_for_mod_list;
    list.resize(list.size() + 1);
    list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_MODIFIED_FOR_MOD_ITEM);
    list.back()->ric_action_to_be_modified_for_mod_item().ric_action_id         = action_id;
    list.back()->ric_action_to_be_modified_for_mod_item().ric_action_definition = to_buffer(definition);
  }

  static void add_mod_action(e2_message& msg, uint16_t action_id, const std::vector<uint8_t>& definition)
  {
    ric_sub_mod_request_s& req                        = msg.pdu.init_msg().value.ric_sub_mod_request();
    req->ric_actions_to_be_added_for_mod_list_present = true;
    auto& list                                        = req->ric_actions_to_be_added_for_mod_list;
    list.resize(list.size() + 1);
    list.back().load_info_obj(ASN1_E2AP_ID_RIC_ACTION_TO_BE_ADDED_FOR_MOD_ITEM);
    auto& item                 = list.back()->ric_action_to_be_added_for_mod_item();
    item.ric_action_id         = action_id;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = to_buffer(definition);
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

  static e2_message make_reset_request(uint16_t transaction_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RESET);
    msg.pdu.init_msg().value.reset_request()->transaction_id         = transaction_id;
    msg.pdu.init_msg().value.reset_request()->cause.set_misc().value = cause_misc_e::om_intervention;
    return msg;
  }

  static e2_message make_service_query(const std::vector<std::pair<uint16_t, uint16_t>>& accepted)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_QUERY);
    ric_service_query_s& query = msg.pdu.init_msg().value.ric_service_query();
    query->transaction_id      = 9;
    if (not accepted.empty()) {
      query->ran_functions_accepted_present = true;
      query->ran_functions_accepted.resize(accepted.size());
      for (unsigned i = 0; i != accepted.size(); ++i) {
        query->ran_functions_accepted[i].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
        query->ran_functions_accepted[i]->ran_function_id_item().ran_function_id       = accepted[i].first;
        query->ran_functions_accepted[i]->ran_function_id_item().ran_function_revision = accepted[i].second;
      }
    }
    return msg;
  }

  static e2_message make_service_update_ack(uint16_t transaction_id, const std::vector<uint16_t>& accepted)
  {
    e2_message msg;
    msg.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
    ric_service_upd_ack_s& ack = msg.pdu.successful_outcome().value.ric_service_upd_ack();
    ack->transaction_id        = transaction_id;
    if (not accepted.empty()) {
      ack->ran_functions_accepted_present = true;
      ack->ran_functions_accepted.resize(accepted.size());
      for (unsigned i = 0; i != accepted.size(); ++i) {
        ack->ran_functions_accepted[i].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
        ack->ran_functions_accepted[i]->ran_function_id_item().ran_function_id = accepted[i];
      }
    }
    return msg;
  }

  static const error_ind_s& as_error_indication(const e2_message& msg)
  {
    EXPECT_EQ(msg.pdu.type().value, e2ap_pdu_c::types_opts::init_msg);
    EXPECT_EQ(msg.pdu.init_msg().value.type().value, e2ap_elem_procs_o::init_msg_c::types_opts::error_ind);
    return msg.pdu.init_msg().value.error_ind();
  }

  e2ap_config                             cfg;
  timer_factory                           factory;
  timer_manager                           timers;
  manual_task_worker                      task_worker{128};
  recording_e2_connection_client          client;
  dummy_e2_du_metrics                     du_metrics;
  dummy_f1ap_ue_id_translator             f1ap_ue_id_mapper;
  dummy_du_configurator                   du_configurator;
  std::shared_ptr<scripted_function_core> core      = std::make_shared<scripted_function_core>();
  e2_node_component_config_collector*     collector = nullptr;
  std::unique_ptr<e2_agent>               e2agent;
  e2_message                              setup_request;
};

// Error Indication.

TEST_F(e2ap_procedures_test, an_undecodable_pdu_is_answered_with_an_error_indication_of_transfer_syntax_error)
{
  dummy_sctp_association_sdu_notifier gw;
  dummy_e2ap_pcap                     pcap;
  e2ap_asn1_packer                    packer(gw, e2agent->get_e2_interface(), pcap);
  packer.handle_packed_pdu(byte_buffer::create({0xff, 0xff, 0xff, 0xff}).value());
  task_worker.run_pending_tasks();

  ASSERT_EQ(client.tx_pdus.size(), 1U);
  const error_ind_s& ind = as_error_indication(client.tx_pdus[0]);
  ASSERT_TRUE(ind->cause_present);
  EXPECT_EQ(ind->cause.protocol().value, cause_protocol_e::transfer_syntax_error);
  EXPECT_FALSE(ind->crit_diagnostics_present);
}

TEST_F(e2ap_procedures_test, an_unserved_procedure_is_answered_with_an_error_indication_with_its_diagnostics)
{
  // RIC Assistance Halt is not planned.
  e2_message halt;
  halt.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_ASSIST_HALT);
  halt.pdu.init_msg().crit                                                     = asn1::crit_opts::reject;
  halt.pdu.init_msg().value.ric_assist_halt()->ric_request_id.ric_requestor_id = 4;

  const e2_message   answer = rx_answer(halt);
  const error_ind_s& ind    = as_error_indication(answer);
  ASSERT_TRUE(ind->cause_present);
  EXPECT_EQ(ind->cause.protocol().value, cause_protocol_e::abstract_syntax_error_reject);
  ASSERT_TRUE(ind->crit_diagnostics_present);
  EXPECT_EQ(ind->crit_diagnostics.proc_code, ASN1_E2AP_ID_RIC_ASSIST_HALT);
  EXPECT_EQ(ind->crit_diagnostics.trigger_msg.value, trigger_msg_opts::init_msg);
  EXPECT_EQ(ind->crit_diagnostics.proc_crit.value, asn1::crit_opts::reject);
}

TEST_F(e2ap_procedures_test, an_answer_that_no_procedure_waits_for_is_answered_with_an_error_indication)
{
  e2_message response;
  response.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RESET);
  response.pdu.successful_outcome().value.reset_resp()->transaction_id = 7;

  const e2_message   answer = rx_answer(response);
  const error_ind_s& ind    = as_error_indication(answer);
  ASSERT_TRUE(ind->cause_present);
  EXPECT_EQ(ind->cause.protocol().value, cause_protocol_e::msg_not_compatible_with_receiver_state);
  ASSERT_TRUE(ind->transaction_id_present);
  EXPECT_EQ(ind->transaction_id, 7U);
  EXPECT_EQ(ind->crit_diagnostics.trigger_msg.value, trigger_msg_opts::successful_outcome);
}

TEST_F(e2ap_procedures_test, a_received_error_indication_is_not_answered)
{
  e2ap_error_indication_info info;
  info.cause.emplace().set_misc().value = cause_misc_e::unspecified;
  rx(make_e2ap_error_indication(info));
  EXPECT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2ap_procedures_test, a_ric_query_is_answered_with_a_failure)
{
  e2_message query;
  query.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_QUERY);
  ric_query_request_s& req             = query.pdu.init_msg().value.ric_query_request();
  req->ric_request_id.ric_requestor_id = 3;
  req->ran_function_id                 = ran_function_id;
  req->ric_query_hdr                   = to_buffer({0x01});
  req->ric_query_definition            = to_buffer({0x02});

  e2_message answer = rx_answer(query);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const ric_query_fail_s& fail = answer.pdu.unsuccessful_outcome().value.ric_query_fail();
  EXPECT_EQ(fail->ric_request_id.ric_requestor_id, 3U);
  EXPECT_EQ(fail->cause.ric_service().value, cause_ric_service_e::ran_function_not_supported);
}

// Reset.

TEST_F(e2ap_procedures_test, a_reset_of_the_ric_removes_the_subscriptions_and_spares_the_other_adapters_of_the_core)
{
  counting_sink              e3_sink;
  const std::vector<uint8_t> e3_trigger = {0x11};
  const std::vector<uint8_t> e3_action  = {0x21};
  subscription_request       e3_request;
  e3_request.event_trigger     = e3_trigger;
  e3_request.action_definition = e3_action;
  admission e3_subscription    = core->subscribe(e3_request, e3_sink);
  ASSERT_NE(e3_subscription.admitted, nullptr);

  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(subscribe(12, {0x12}, {{0x22}, {0x23}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(core->nof_live(), 4U);

  e2_message answer = rx_answer(make_reset_request(5));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(answer.pdu.successful_outcome().value.reset_resp()->transaction_id, 5U);
  // Only the subscription of the other adapter is left, and it still reports.
  EXPECT_EQ(core->nof_live(), 1U);
  core->emit({0xa1}, {0xb1});
  task_worker.run_pending_tasks();
  EXPECT_EQ(e3_sink.nof_reports, 1U);
  EXPECT_TRUE(client.tx_pdus.empty());

  // The RIC request identifiers are free again; the old ones are unknown.
  answer = rx_answer(make_delete(11));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_delete_fail()->cause.ric_request().value,
            cause_ric_request_e::request_id_unknown);
  EXPECT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 2U);
}

TEST_F(e2ap_procedures_test, a_reset_of_the_node_removes_the_subscriptions_and_waits_for_the_response)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  cause_c cause;
  cause.set_misc().value     = cause_misc_e::om_intervention;
  async_task<bool>         t = e2agent->get_e2_interface().handle_e2_node_initiated_reset(cause);
  lazy_task_launcher<bool> launcher(t);
  EXPECT_EQ(core->nof_live(), 0U);
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::reset_request);
  const reset_request_s& request = client.tx_pdus[0].pdu.init_msg().value.reset_request();
  EXPECT_EQ(request->cause.misc().value, cause_misc_e::om_intervention);
  ASSERT_FALSE(launcher.ready());

  e2_message response;
  response.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RESET);
  response.pdu.successful_outcome().value.reset_resp()->transaction_id = request->transaction_id;
  client.tx_pdus.clear();
  rx(response);
  ASSERT_TRUE(launcher.ready());
  EXPECT_TRUE(launcher.get());
  EXPECT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2ap_procedures_test, a_reset_of_the_node_without_response_fails_after_its_timeout)
{
  cause_c cause;
  cause.set_misc().value     = cause_misc_e::unspecified;
  async_task<bool>         t = e2agent->get_e2_interface().handle_e2_node_initiated_reset(cause);
  lazy_task_launcher<bool> launcher(t);
  tick(5001);
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
}

// RIC Subscription Modification.

TEST_F(e2ap_procedures_test, a_modification_replaces_removes_and_adds_actions_and_spares_the_other_adapters)
{
  counting_sink              e3_sink;
  const std::vector<uint8_t> e3_trigger = {0x11};
  const std::vector<uint8_t> e3_action  = {0x21};
  subscription_request       e3_request;
  e3_request.event_trigger     = e3_trigger;
  e3_request.action_definition = e3_action;
  admission e3_subscription    = core->subscribe(e3_request, e3_sink);

  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}, {0x22}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(core->nof_live(), 3U);

  e2_message mod = make_modification(11);
  remove_action(mod, 1);
  remove_action(mod, 9);
  modify_action(mod, 2, {0x2a});
  add_mod_action(mod, 3, {0x23});
  add_mod_action(mod, 2, {0x24});
  add_mod_action(mod, 4, {0xee});
  e2_message answer = rx_answer(mod);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const ric_sub_mod_resp_s& resp = answer.pdu.successful_outcome().value.ric_sub_mod_resp();
  EXPECT_EQ(resp->ric_request_id.ric_requestor_id, 11U);
  ASSERT_EQ(resp->ric_actions_remd_for_mod_list.size(), 1U);
  EXPECT_EQ(resp->ric_actions_remd_for_mod_list[0]->ric_action_remd_for_mod_item().ric_action_id, 1U);
  ASSERT_EQ(resp->ric_actions_failed_to_be_remd_for_mod_list.size(), 1U);
  EXPECT_EQ(
      resp->ric_actions_failed_to_be_remd_for_mod_list[0]->ric_action_failed_to_be_remd_for_mod_item().ric_action_id,
      9U);
  ASSERT_EQ(resp->ric_actions_modified_for_mod_list.size(), 1U);
  EXPECT_EQ(resp->ric_actions_modified_for_mod_list[0]->ric_action_modified_for_mod_item().ric_action_id, 2U);
  ASSERT_EQ(resp->ric_actions_added_for_mod_list.size(), 1U);
  EXPECT_EQ(resp->ric_actions_added_for_mod_list[0]->ric_action_added_for_mod_item().ric_action_id, 3U);
  ASSERT_EQ(resp->ric_actions_failed_to_be_added_for_mod_list.size(), 2U);
  EXPECT_EQ(resp->ric_actions_failed_to_be_added_for_mod_list[0]
                ->ric_action_failed_to_be_added_for_mod_item()
                .cause.ric_request()
                .value,
            cause_ric_request_e::duplicate_action);
  EXPECT_EQ(resp->ric_actions_failed_to_be_added_for_mod_list[1]
                ->ric_action_failed_to_be_added_for_mod_item()
                .cause.ric_request()
                .value,
            cause_ric_request_e::action_not_supported);

  // The core serves the modified and the added action, and the subscription of the other adapter.
  EXPECT_EQ(core->nof_live(), 3U);
  std::vector<std::vector<uint8_t>> live_actions;
  for (const auto& item : core->subscriptions) {
    if (item.live) {
      live_actions.push_back(item.action_definition);
    }
  }
  EXPECT_EQ(live_actions, (std::vector<std::vector<uint8_t>>{{0x21}, {0x2a}, {0x23}}));

  core->emit({0xa1}, {0xb1});
  task_worker.run_pending_tasks();
  EXPECT_EQ(e3_sink.nof_reports, 1U);
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  std::vector<uint16_t> actions;
  for (const auto& pdu : client.tx_pdus) {
    actions.push_back(pdu.pdu.init_msg().value.ric_ind()->ric_action_id);
  }
  std::sort(actions.begin(), actions.end());
  EXPECT_EQ(actions, (std::vector<uint16_t>{2, 3}));
  client.tx_pdus.clear();

  // The deletion removes what the modification left, and nothing of the other adapter.
  EXPECT_EQ(rx_answer(make_delete(11)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 1U);
}

TEST_F(e2ap_procedures_test, a_new_event_trigger_restarts_every_action_of_the_subscription)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}, {0x22}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  mod.pdu.init_msg().value.ric_sub_mod_request()->ric_event_trigger_definition_to_be_modified_present = true;
  mod.pdu.init_msg().value.ric_sub_mod_request()->ric_event_trigger_definition_to_be_modified = to_buffer({0x19});
  ASSERT_EQ(rx_answer(mod).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 2U);
  for (const auto& item : core->subscriptions) {
    if (item.live) {
      EXPECT_EQ(item.event_trigger, std::vector<uint8_t>{0x19});
    }
  }
}

TEST_F(e2ap_procedures_test, a_modification_that_cannot_apply_is_refused_and_changes_nothing)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const std::vector<uint8_t> before = core->subscriptions.back().action_definition;

  // Unknown subscription.
  e2_message answer = rx_answer(make_modification(99));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_mod_fail()->cause.ric_request().value,
            cause_ric_request_e::request_id_unknown);

  // An event trigger that the core refuses.
  e2_message mod = make_modification(11);
  mod.pdu.init_msg().value.ric_sub_mod_request()->ric_event_trigger_definition_to_be_modified_present = true;
  mod.pdu.init_msg().value.ric_sub_mod_request()->ric_event_trigger_definition_to_be_modified = to_buffer({0xee});
  modify_action(mod, 1, {0x2b});
  answer = rx_answer(mod);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.ric_sub_mod_fail()->cause.ric_request().value,
            cause_ric_request_e::event_trigger_not_supported);

  // A modification that leaves no action.
  mod = make_modification(11);
  remove_action(mod, 1);
  answer = rx_answer(mod);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);

  EXPECT_EQ(core->nof_live(), 1U);
  EXPECT_EQ(core->subscriptions.back().action_definition, before);
}

// RIC Subscription Modification Required and RIC Subscription Delete Required.

TEST_F(e2ap_procedures_test, an_action_that_the_core_cannot_serve_is_required_to_be_removed)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  add_mod_action(mod, 2, {0x22});
  core->refuse_subscriptions = true;
  rx(mod);
  core->refuse_subscriptions = false;

  // The response lists the action as added; the node then finds that the core does not serve it.
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  EXPECT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(client.tx_pdus[1].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_mod_required);
  const ric_sub_mod_required_s& required = client.tx_pdus[1].pdu.init_msg().value.ric_sub_mod_required();
  EXPECT_EQ(required->ric_request_id.ric_requestor_id, 11U);
  ASSERT_TRUE(required->ric_actions_required_to_be_remd_list_present);
  ASSERT_EQ(required->ric_actions_required_to_be_remd_list.size(), 1U);
  EXPECT_EQ(required->ric_actions_required_to_be_remd_list[0]->ric_action_required_to_be_remd_item().ric_action_id, 2U);
  const ric_request_id_s request_id = required->ric_request_id;
  client.tx_pdus.clear();

  // The RIC confirms; nothing else is sent, and the other action still reports.
  e2_message confirm;
  confirm.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED);
  ric_sub_mod_confirm_s& conf                          = confirm.pdu.successful_outcome().value.ric_sub_mod_confirm();
  conf->ric_request_id                                 = request_id;
  conf->ran_function_id                                = ran_function_id;
  conf->ric_actions_confirmed_for_removal_list_present = true;
  conf->ric_actions_confirmed_for_removal_list.resize(1);
  conf->ric_actions_confirmed_for_removal_list[0].load_info_obj(ASN1_E2AP_ID_RIC_ACTION_CONFIRMED_FOR_REMOVAL_ITEM);
  conf->ric_actions_confirmed_for_removal_list[0]->ric_action_confirmed_for_removal_item().ric_action_id = 2;
  rx(confirm);
  EXPECT_TRUE(client.tx_pdus.empty());
  EXPECT_EQ(core->nof_live(), 1U);
  core->emit({0xa1}, {0xb1});
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  EXPECT_EQ(client.tx_pdus[0].pdu.init_msg().value.ric_ind()->ric_action_id, 1U);
}

TEST_F(e2ap_procedures_test, a_refused_modification_required_becomes_a_delete_required)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  add_mod_action(mod, 2, {0x22});
  core->refuse_subscriptions = true;
  rx(mod);
  core->refuse_subscriptions = false;
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  client.tx_pdus.clear();

  e2_message refuse;
  refuse.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED);
  ric_sub_mod_refuse_s& ref            = refuse.pdu.unsuccessful_outcome().value.ric_sub_mod_refuse();
  ref->ric_request_id.ric_requestor_id = 11;
  ref->ran_function_id                 = ran_function_id;
  ref->cause.set_misc().value          = cause_misc_e::unspecified;
  rx(refuse);
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_delete_required);
  EXPECT_EQ(core->nof_live(), 0U);
  // The subscription is known until the RIC deletes it.
  EXPECT_EQ(rx_answer(make_delete(11)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
}

TEST_F(e2ap_procedures_test, an_answer_to_a_modification_required_that_names_another_ran_function_answers_nothing)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  add_mod_action(mod, 2, {0x22});
  core->refuse_subscriptions = true;
  rx(mod);
  core->refuse_subscriptions = false;
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  client.tx_pdus.clear();

  const auto make_refuse = [](uint32_t function_id) {
    e2_message refuse;
    refuse.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED);
    ric_sub_mod_refuse_s& ref            = refuse.pdu.unsuccessful_outcome().value.ric_sub_mod_refuse();
    ref->ric_request_id.ric_requestor_id = 11;
    ref->ran_function_id                 = function_id;
    ref->cause.set_misc().value          = cause_misc_e::unspecified;
    return refuse;
  };

  // The request ID is that of the subscription, the RAN function is not: no procedure waits for it, and the
  // subscription goes on.
  rx(make_refuse(ran_function_id + 1));
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  EXPECT_EQ(client.tx_pdus[0].pdu.init_msg().value.type().value, e2ap_elem_procs_o::init_msg_c::types_opts::error_ind);
  EXPECT_EQ(core->nof_live(), 1U);
  client.tx_pdus.clear();

  // The answer that names the RAN function of the subscription is the one that the procedure waits for.
  rx(make_refuse(ran_function_id));
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  EXPECT_EQ(client.tx_pdus[0].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_delete_required);
  EXPECT_EQ(core->nof_live(), 0U);
}

TEST_F(e2ap_procedures_test, a_subscription_whose_only_action_the_core_cannot_serve_is_required_to_be_deleted)
{
  core->refuse_subscriptions = true;
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
  ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
  req->ran_function_id                              = ran_function_id;
  req->ric_request_id.ric_requestor_id              = 11;
  req->ric_sub_details.ric_event_trigger_definition = to_buffer({0x11});
  add_action(req, 1, {0x21});
  rx(msg);
  core->refuse_subscriptions = false;

  ASSERT_EQ(client.tx_pdus.size(), 2U);
  EXPECT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(client.tx_pdus[1].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_delete_required);
  const ric_sub_delete_required_s& required = client.tx_pdus[1].pdu.init_msg().value.ric_sub_delete_required();
  ASSERT_EQ(required->ric_sub_to_be_remd.size(), 1U);
  const ric_sub_with_cause_item_s& item = required->ric_sub_to_be_remd[0]->ric_sub_with_cause_item();
  EXPECT_EQ(item.ric_request_id.ric_requestor_id, 11U);
  EXPECT_EQ(item.ran_function_id, ran_function_id);
  EXPECT_EQ(client.tx_pdus[1].pdu.init_msg().crit.value, asn1::crit_opts::ignore);

  EXPECT_EQ(rx_answer(make_delete(11)).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(core->nof_live(), 0U);
}

// RIC Service Query and RIC Service Update.

TEST_F(e2ap_procedures_test, a_service_query_is_answered_with_the_differences_of_the_ran_functions)
{
  // The RIC knows the function at its revision and a function that the node does not have.
  e2_message answer = rx_answer(make_service_query({{ran_function_id, 3}, {99, 1}}));
  ASSERT_EQ(answer.pdu.init_msg().value.type().value, e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd);
  const ric_service_upd_s& update = answer.pdu.init_msg().value.ric_service_upd();
  EXPECT_FALSE(update->ran_functions_added_present);
  EXPECT_FALSE(update->ran_functions_modified_present);
  ASSERT_TRUE(update->ran_functions_deleted_present);
  ASSERT_EQ(update->ran_functions_deleted.size(), 1U);
  EXPECT_EQ(update->ran_functions_deleted[0]->ran_function_id_item().ran_function_id, 99U);
  EXPECT_EQ(update->ran_functions_deleted[0]->ran_function_id_item().ran_function_revision, 1U);
  rx(make_service_update_ack(update->transaction_id, {}));
  EXPECT_TRUE(client.tx_pdus.empty());

  // The RIC knows an older revision.
  answer                            = rx_answer(make_service_query({{ran_function_id, 1}}));
  const ric_service_upd_s& modified = answer.pdu.init_msg().value.ric_service_upd();
  ASSERT_TRUE(modified->ran_functions_modified_present);
  ASSERT_EQ(modified->ran_functions_modified.size(), 1U);
  EXPECT_EQ(modified->ran_functions_modified[0]->ran_function_item().ran_function_revision, 3U);
  EXPECT_EQ(to_octets(modified->ran_functions_modified[0]->ran_function_item().ran_function_definition),
            core->definition().encoded);
  rx(make_service_update_ack(modified->transaction_id, {ran_function_id}));
  EXPECT_TRUE(client.tx_pdus.empty());
}

TEST_F(e2ap_procedures_test, a_function_that_the_ric_does_not_know_is_added_and_serves_once_accepted)
{
  e2_message               answer = rx_answer(make_service_query({}));
  const ric_service_upd_s& update = answer.pdu.init_msg().value.ric_service_upd();
  ASSERT_TRUE(update->ran_functions_added_present);
  ASSERT_EQ(update->ran_functions_added.size(), 1U);
  const ran_function_item_s& item = update->ran_functions_added[0]->ran_function_item();
  EXPECT_EQ(item.ran_function_id, ran_function_id);
  EXPECT_EQ(item.ran_function_o_id.to_string(), core->definition().oid);
  rx(make_service_update_ack(update->transaction_id, {ran_function_id}));
  EXPECT_TRUE(client.tx_pdus.empty());
  EXPECT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
}

// E2 Node Configuration Update.

TEST_F(e2ap_procedures_test, a_component_configuration_after_the_setup_is_sent_in_an_e2_node_configuration_update)
{
  // The F1 setup of the same DU again: an update.
  collector->deliver(e2_node_component_interface_type::f1,
                     byte_buffer::create({0x11}).value(),
                     byte_buffer::create({0x12}).value(),
                     static_cast<gnb_du_id_t>(5));
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::e2node_cfg_upd);
  const e2node_cfg_upd_s& update = client.tx_pdus[0].pdu.init_msg().value.e2node_cfg_upd();
  EXPECT_FALSE(update->e2node_component_cfg_addition_present);
  ASSERT_TRUE(update->e2node_component_cfg_upd_present);
  ASSERT_EQ(update->e2node_component_cfg_upd.size(), 1U);
  const e2node_component_cfg_upd_item_s& item = update->e2node_component_cfg_upd[0]->e2node_component_cfg_upd_item();
  EXPECT_EQ(item.e2node_component_interface_type.value, e2node_component_interface_type_e::f1);
  EXPECT_EQ(item.e2node_component_id.e2node_component_interface_type_f1().gnb_du_id, 5U);
  EXPECT_EQ(to_octets(item.e2node_component_cfg.e2node_component_request_part), std::vector<uint8_t>{0x11});
  EXPECT_EQ(to_octets(item.e2node_component_cfg.e2node_component_resp_part), std::vector<uint8_t>{0x12});

  e2_message ack;
  ack.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
  ack.pdu.successful_outcome().value.e2node_cfg_upd_ack()->transaction_id = update->transaction_id;
  client.tx_pdus.clear();
  rx(ack);
  EXPECT_TRUE(client.tx_pdus.empty());

  // A new component: an addition. The RIC fails it once with a time to wait.
  collector->deliver(e2_node_component_interface_type::ng,
                     byte_buffer::create({0x21}).value(),
                     byte_buffer::create({0x22}).value(),
                     std::string("amf1"));
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  const e2node_cfg_upd_s& addition = client.tx_pdus[0].pdu.init_msg().value.e2node_cfg_upd();
  ASSERT_TRUE(addition->e2node_component_cfg_addition_present);
  EXPECT_EQ(addition->e2node_component_cfg_addition[0]
                ->e2node_component_cfg_addition_item()
                .e2node_component_id.e2node_component_interface_type_ng()
                .amf_name.to_string(),
            "amf1");
  e2_message fail;
  fail.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
  e2node_cfg_upd_fail_s& failure  = fail.pdu.unsuccessful_outcome().value.e2node_cfg_upd_fail();
  failure->transaction_id         = addition->transaction_id;
  failure->cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
  failure->time_to_wait_present   = true;
  failure->time_to_wait.value     = time_to_wait_opts::v1s;
  client.tx_pdus.clear();
  rx(fail);
  EXPECT_TRUE(client.tx_pdus.empty());
  tick(1001);
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  EXPECT_TRUE(client.tx_pdus[0].pdu.init_msg().value.e2node_cfg_upd()->e2node_component_cfg_addition_present);
}

TEST_F(e2ap_procedures_test, a_service_update_that_fails_with_a_time_to_wait_is_sent_again_after_it)
{
  // The RIC does not know the function: the node adds it in a RIC SERVICE UPDATE.
  e2_message update = rx_answer(make_service_query({}));
  ASSERT_EQ(update.pdu.init_msg().value.type().value, e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd);
  const auto fail_with_time_to_wait = [&](const e2_message& sent) {
    e2_message fail;
    fail.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
    ric_service_upd_fail_s& failure = fail.pdu.unsuccessful_outcome().value.ric_service_upd_fail();
    failure->transaction_id         = sent.pdu.init_msg().value.ric_service_upd()->transaction_id;
    failure->cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
    failure->time_to_wait_present   = true;
    failure->time_to_wait.value     = time_to_wait_opts::v1s;
    client.tx_pdus.clear();
    rx(fail);
  };

  // E2AP 8.3.4.3: not before the time to wait, then again as a new transaction with the same functions.
  for (unsigned retry = 0; retry != e2ap_ric_service_update_procedure::max_retries; ++retry) {
    SCOPED_TRACE(retry);
    const uint8_t previous = update.pdu.init_msg().value.ric_service_upd()->transaction_id;
    fail_with_time_to_wait(update);
    tick(999);
    EXPECT_TRUE(client.tx_pdus.empty());
    tick(2);
    ASSERT_EQ(client.tx_pdus.size(), 1U);
    update                         = client.tx_pdus[0];
    const ric_service_upd_s& again = update.pdu.init_msg().value.ric_service_upd();
    EXPECT_EQ(again->transaction_id, static_cast<uint8_t>(previous + 1));
    ASSERT_TRUE(again->ran_functions_added_present);
    EXPECT_EQ(again->ran_functions_added[0]->ran_function_item().ran_function_id, ran_function_id);
  }

  // The retries are bounded.
  fail_with_time_to_wait(update);
  tick(5000);
  EXPECT_TRUE(client.tx_pdus.empty());
}

/// Returns whether the PDU is an initiating message of the given type.
static bool is_init_msg(const e2_message& msg, e2ap_elem_procs_o::init_msg_c::types_opts::options type)
{
  return msg.pdu.type().value == e2ap_pdu_c::types_opts::init_msg and msg.pdu.init_msg().value.type().value == type;
}

TEST_F(e2ap_procedures_test, a_service_update_that_waits_to_be_sent_again_ends_when_the_association_is_lost)
{
  e2_message update = rx_answer(make_service_query({}));
  ASSERT_TRUE(is_init_msg(update, e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd));
  e2_message fail;
  fail.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
  ric_service_upd_fail_s& failure = fail.pdu.unsuccessful_outcome().value.ric_service_upd_fail();
  failure->transaction_id         = update.pdu.init_msg().value.ric_service_upd()->transaction_id;
  failure->cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
  failure->time_to_wait_present   = true;
  failure->time_to_wait.value     = time_to_wait_opts::v10s;
  rx(fail);

  // The RIC closes the association during the time to wait: the node connects again after the reconnection wait.
  tick(500);
  client.close_association_by_ric();
  task_worker.run_pending_tasks();
  EXPECT_FALSE(client.connected);
  EXPECT_FALSE(e2agent->is_ric_connected());
  tick(cfg.ric_reconnection_retry_time.count() + 10);
  EXPECT_TRUE(client.connected);
  ASSERT_FALSE(client.tx_pdus.empty());
  EXPECT_TRUE(is_init_msg(client.tx_pdus.back(), e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request));
  for (const e2_message& sent : client.tx_pdus) {
    EXPECT_FALSE(is_init_msg(sent, e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd));
  }
}

TEST_F(e2ap_procedures_test,
       an_e2_node_configuration_update_that_waits_to_be_sent_again_ends_when_the_association_is_lost)
{
  collector->deliver(e2_node_component_interface_type::ng,
                     byte_buffer::create({0x21}).value(),
                     byte_buffer::create({0x22}).value(),
                     std::string("amf1"));
  task_worker.run_pending_tasks();
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_TRUE(is_init_msg(client.tx_pdus[0], e2ap_elem_procs_o::init_msg_c::types_opts::e2node_cfg_upd));
  e2_message fail;
  fail.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
  e2node_cfg_upd_fail_s& failure  = fail.pdu.unsuccessful_outcome().value.e2node_cfg_upd_fail();
  failure->transaction_id         = client.tx_pdus[0].pdu.init_msg().value.e2node_cfg_upd()->transaction_id;
  failure->cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
  failure->time_to_wait_present   = true;
  failure->time_to_wait.value     = time_to_wait_opts::v10s;
  client.tx_pdus.clear();
  rx(fail);

  tick(500);
  client.close_association_by_ric();
  task_worker.run_pending_tasks();
  EXPECT_FALSE(e2agent->is_ric_connected());
  tick(cfg.ric_reconnection_retry_time.count() + 10);
  EXPECT_TRUE(client.connected);
  ASSERT_FALSE(client.tx_pdus.empty());
  EXPECT_TRUE(is_init_msg(client.tx_pdus.back(), e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request));
  for (const e2_message& sent : client.tx_pdus) {
    EXPECT_FALSE(is_init_msg(sent, e2ap_elem_procs_o::init_msg_c::types_opts::e2node_cfg_upd));
  }
}

TEST_F(e2ap_procedures_test, a_reset_of_the_node_that_waits_for_its_response_ends_when_the_association_is_lost)
{
  cause_c cause;
  cause.set_misc().value     = cause_misc_e::om_intervention;
  async_task<bool>         t = e2agent->get_e2_interface().handle_e2_node_initiated_reset(cause);
  lazy_task_launcher<bool> launcher(t);
  ASSERT_FALSE(launcher.ready());
  client.close_association_by_ric();
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
}

// E2 Removal.

TEST_F(e2ap_procedures_test, a_removal_by_the_ric_is_answered_and_removes_the_subscriptions_and_the_association)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message removal;
  removal.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_E2REMOVAL);
  removal.pdu.init_msg().value.e2_removal_request()->transaction_id = 6;
  e2_message answer                                                 = rx_answer(removal);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(answer.pdu.successful_outcome().value.e2_removal_resp()->transaction_id, 6U);
  EXPECT_EQ(core->nof_live(), 0U);
  EXPECT_FALSE(e2agent->is_ric_connected());
  EXPECT_FALSE(client.connected);
}

// E2 Connection Update.

TEST_F(e2ap_procedures_test, a_connection_update_keeps_the_single_association)
{
  auto tnl = [](uint8_t last_octet) {
    tnl_info_s info;
    info.tnl_address.from_number(0x0a000000U | last_octet, 32);
    return info;
  };
  e2_message upd;
  upd.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
  e2conn_upd_s& req           = upd.pdu.init_msg().value.e2conn_upd();
  req->transaction_id         = 3;
  req->e2conn_upd_add_present = true;
  req->e2conn_upd_add.resize(1);
  req->e2conn_upd_add[0].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
  req->e2conn_upd_add[0]->e2conn_upd_item().tnl_info        = tnl(2);
  req->e2conn_upd_add[0]->e2conn_upd_item().tnl_usage.value = tnl_usage_e::both;
  req->e2conn_upd_modify_present                            = true;
  req->e2conn_upd_modify.resize(2);
  req->e2conn_upd_modify[0].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
  req->e2conn_upd_modify[0]->e2conn_upd_item().tnl_info        = tnl(1);
  req->e2conn_upd_modify[0]->e2conn_upd_item().tnl_usage.value = tnl_usage_e::both;
  req->e2conn_upd_modify[1].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
  req->e2conn_upd_modify[1]->e2conn_upd_item().tnl_info        = tnl(1);
  req->e2conn_upd_modify[1]->e2conn_upd_item().tnl_usage.value = tnl_usage_e::support_function;

  e2_message answer = rx_answer(upd);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const e2conn_upd_ack_s& ack = answer.pdu.successful_outcome().value.e2conn_upd_ack();
  EXPECT_EQ(ack->transaction_id, 3U);
  ASSERT_TRUE(ack->e2conn_setup_present);
  EXPECT_EQ(ack->e2conn_setup.size(), 1U);
  ASSERT_TRUE(ack->e2conn_setup_failed_present);
  ASSERT_EQ(ack->e2conn_setup_failed.size(), 2U);
  EXPECT_EQ(ack->e2conn_setup_failed[0]->e2conn_setup_failed_item().cause.transport().value,
            cause_transport_e::transport_res_unavailable);

  // Removing the association is refused: it is the only one.
  e2_message rem;
  rem.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
  e2conn_upd_s& rem_req           = rem.pdu.init_msg().value.e2conn_upd();
  rem_req->transaction_id         = 4;
  rem_req->e2conn_upd_rem_present = true;
  rem_req->e2conn_upd_rem.resize(1);
  rem_req->e2conn_upd_rem[0].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_REM_ITEM);
  rem_req->e2conn_upd_rem[0]->e2conn_upd_rem_item().tnl_info = tnl(1);
  answer                                                     = rx_answer(rem);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.e2conn_upd_fail()->transaction_id, 4U);
  EXPECT_TRUE(e2agent->is_ric_connected());
}

// RIC Subscription Modification Required: the answers that the procedure does not expect.

TEST_F(e2ap_procedures_test, a_confirm_that_keeps_a_required_action_becomes_a_delete_required_with_its_cause)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  add_mod_action(mod, 2, {0x22});
  core->refuse_subscriptions = true;
  rx(mod);
  core->refuse_subscriptions = false;
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  client.tx_pdus.clear();

  // The RIC keeps the action that the node cannot serve: the node withdraws the subscription with the cause of the RIC.
  e2_message confirm;
  confirm.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED);
  ric_sub_mod_confirm_s& conf                       = confirm.pdu.successful_outcome().value.ric_sub_mod_confirm();
  conf->ric_request_id.ric_requestor_id             = 11;
  conf->ran_function_id                             = ran_function_id;
  conf->ric_actions_refused_to_be_remd_list_present = true;
  conf->ric_actions_refused_to_be_remd_list.resize(1);
  conf->ric_actions_refused_to_be_remd_list[0].load_info_obj(ASN1_E2AP_ID_RIC_ACTION_REFUSED_TO_BE_REMD_ITEM);
  auto& refused         = conf->ric_actions_refused_to_be_remd_list[0]->ric_action_refused_to_be_remd_item();
  refused.ric_action_id = 2;
  refused.cause.set_ric_request().value = cause_ric_request_e::action_not_supported;
  rx(confirm);

  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.init_msg().value.type().value,
            e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_delete_required);
  const ric_sub_delete_required_s& required = client.tx_pdus[0].pdu.init_msg().value.ric_sub_delete_required();
  ASSERT_EQ(required->ric_sub_to_be_remd.size(), 1U);
  const ric_sub_with_cause_item_s& item = required->ric_sub_to_be_remd[0]->ric_sub_with_cause_item();
  EXPECT_EQ(item.ric_request_id.ric_requestor_id, 11U);
  EXPECT_EQ(item.ran_function_id, ran_function_id);
  ASSERT_EQ(item.cause.type().value, cause_c::types_opts::ric_request);
  EXPECT_EQ(item.cause.ric_request().value, cause_ric_request_e::action_not_supported);
  EXPECT_EQ(core->nof_live(), 0U);
}

TEST_F(e2ap_procedures_test, an_unanswered_modification_required_ends_after_its_time_out_and_keeps_the_subscription)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  add_mod_action(mod, 2, {0x22});
  core->refuse_subscriptions = true;
  rx(mod);
  core->refuse_subscriptions = false;
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  client.tx_pdus.clear();

  // The RIC does not answer within five seconds: the node sends nothing more and the first action goes on.
  tick(5001);
  EXPECT_TRUE(client.tx_pdus.empty());
  EXPECT_EQ(core->nof_live(), 1U);

  // A late answer finds no procedure that waits for it.
  e2_message refuse;
  refuse.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB_MOD_REQUIRED);
  ric_sub_mod_refuse_s& ref            = refuse.pdu.unsuccessful_outcome().value.ric_sub_mod_refuse();
  ref->ric_request_id.ric_requestor_id = 11;
  ref->ran_function_id                 = ran_function_id;
  ref->cause.set_misc().value          = cause_misc_e::unspecified;
  const e2_message answer              = rx_answer(refuse);
  EXPECT_EQ(answer.pdu.init_msg().value.type().value, e2ap_elem_procs_o::init_msg_c::types_opts::error_ind);
  EXPECT_EQ(core->nof_live(), 1U);
}

TEST_F(e2ap_procedures_test, a_modification_required_that_waits_for_its_answer_ends_when_the_association_is_lost)
{
  ASSERT_EQ(subscribe(11, {0x11}, {{0x21}}).pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  e2_message mod = make_modification(11);
  add_mod_action(mod, 2, {0x22});
  core->refuse_subscriptions = true;
  rx(mod);
  core->refuse_subscriptions = false;
  ASSERT_EQ(client.tx_pdus.size(), 2U);
  client.tx_pdus.clear();

  // The loss cancels the wait: no Delete Required follows, now or once the answer would have timed out.
  client.close_association_by_ric();
  task_worker.run_pending_tasks();
  EXPECT_FALSE(e2agent->is_ric_connected());
  tick(5001);
  for (const e2_message& sent : client.tx_pdus) {
    EXPECT_FALSE(is_init_msg(sent, e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_delete_required));
    EXPECT_FALSE(is_init_msg(sent, e2ap_elem_procs_o::init_msg_c::types_opts::ric_sub_mod_required));
  }
}

// Procedures of the E2 node, run on their own against the event manager of the agent.

namespace {

/// Notifier that keeps every PDU that a procedure sends.
class recording_notifier final : public e2_message_notifier
{
public:
  void on_new_message(const e2_message& msg) override { sent.push_back(msg); }

  std::vector<e2_message> sent;
};

class e2ap_node_procedure_test : public ::testing::Test
{
protected:
  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      task_worker.run_pending_tasks();
    }
  }

  static e2_node_configuration_update_message one_addition()
  {
    e2_node_configuration_update_message request;
    request.additions.push_back({e2_node_component_interface_type::f1,
                                 byte_buffer::create({0x01}).value(),
                                 byte_buffer::create({0x02}).value(),
                                 static_cast<gnb_du_id_t>(5)});
    return request;
  }

  /// Returns the transaction ID of the last E2 NODE CONFIGURATION UPDATE that the procedure sent.
  uint16_t last_update_transaction_id() const
  {
    EXPECT_FALSE(notifier.sent.empty());
    return notifier.sent.back().pdu.init_msg().value.e2node_cfg_upd()->transaction_id;
  }

  static e2node_cfg_upd_fail_s update_failure(uint16_t transaction_id, bool with_time_to_wait)
  {
    e2node_cfg_upd_fail_s fail;
    fail->transaction_id         = transaction_id;
    fail->cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
    fail->time_to_wait_present   = with_time_to_wait;
    fail->time_to_wait.value     = time_to_wait_opts::v1s;
    return fail;
  }

  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("TEST");
  timer_manager           timers;
  manual_task_worker      task_worker{64};
  timer_factory           factory{timers, task_worker};
  e2_event_manager        events{factory};
  recording_notifier      notifier;
};

} // namespace

TEST_F(e2ap_node_procedure_test, a_configuration_update_acknowledged_with_refused_components_still_completes)
{
  async_task<bool> t =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 4, notifier, events, logger);
  lazy_task_launcher<bool> launcher(t);
  ASSERT_EQ(notifier.sent.size(), 1U);
  EXPECT_EQ(last_update_transaction_id(), 4U);

  // The RIC accepts one component and refuses another, with and without a cause: the update itself succeeded.
  e2node_cfg_upd_ack_s ack;
  ack->transaction_id                            = 4;
  ack->e2node_component_cfg_addition_ack_present = true;
  ack->e2node_component_cfg_addition_ack.resize(3);
  for (unsigned i = 0; i != 3; ++i) {
    ack->e2node_component_cfg_addition_ack[i].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_ADDITION_ACK_ITEM);
    auto& item = ack->e2node_component_cfg_addition_ack[i]->e2node_component_cfg_addition_ack_item();
    item.e2node_component_cfg_ack.upd_outcome.value = i == 0 ? e2node_component_cfg_ack_s::upd_outcome_opts::success
                                                             : e2node_component_cfg_ack_s::upd_outcome_opts::fail;
    if (i == 1) {
      item.e2node_component_cfg_ack.fail_cause_present             = true;
      item.e2node_component_cfg_ack.fail_cause.set_e2_node().value = cause_e2node_e::e2node_component_unknown;
    }
  }
  ack->e2node_component_cfg_upd_ack_present = true;
  ack->e2node_component_cfg_upd_ack.resize(1);
  ack->e2node_component_cfg_upd_ack[0].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_UPD_ACK_ITEM);
  ack->e2node_component_cfg_upd_ack[0]->e2node_component_cfg_upd_ack_item().e2node_component_cfg_ack.upd_outcome.value =
      e2node_component_cfg_ack_s::upd_outcome_opts::success;
  ack->e2node_component_cfg_removal_ack_present = true;
  ack->e2node_component_cfg_removal_ack.resize(1);
  ack->e2node_component_cfg_removal_ack[0].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_REMOVAL_ACK_ITEM);
  ack->e2node_component_cfg_removal_ack[0]
      ->e2node_component_cfg_removal_ack_item()
      .e2node_component_cfg_ack.upd_outcome.value = e2node_component_cfg_ack_s::upd_outcome_opts::fail;
  events.e2node_cfg_upd_outcome.set(ack);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_TRUE(launcher.get());
  EXPECT_EQ(notifier.sent.size(), 1U);
}

TEST_F(e2ap_node_procedure_test, a_configuration_update_without_answer_fails_after_its_time_out)
{
  async_task<bool> t =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 1, notifier, events, logger);
  lazy_task_launcher<bool> launcher(t);
  tick(4999);
  EXPECT_FALSE(launcher.ready());
  tick(2);
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
  // An update without answer is not sent again.
  EXPECT_EQ(notifier.sent.size(), 1U);
}

TEST_F(e2ap_node_procedure_test, a_configuration_update_answered_for_another_transaction_fails)
{
  async_task<bool> t =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 1, notifier, events, logger);
  lazy_task_launcher<bool> launcher(t);
  e2node_cfg_upd_ack_s     ack;
  ack->transaction_id = 2;
  events.e2node_cfg_upd_outcome.set(ack);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
  EXPECT_EQ(notifier.sent.size(), 1U);

  // A failure of another transaction with a time to wait is not one to wait for either.
  async_task<bool> t2 =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 3, notifier, events, logger);
  lazy_task_launcher<bool> launcher2(t2);
  events.e2node_cfg_upd_outcome.set(update_failure(9, true));
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher2.ready());
  EXPECT_FALSE(launcher2.get());
  tick(1500);
  EXPECT_EQ(notifier.sent.size(), 2U);
}

TEST_F(e2ap_node_procedure_test, a_configuration_update_that_fails_without_a_time_to_wait_is_not_sent_again)
{
  async_task<bool> t =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 1, notifier, events, logger);
  lazy_task_launcher<bool> launcher(t);
  events.e2node_cfg_upd_outcome.set(update_failure(1, false));
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
  tick(2000);
  EXPECT_EQ(notifier.sent.size(), 1U);
}

TEST_F(e2ap_node_procedure_test, a_configuration_update_is_sent_again_at_most_max_retries_times_then_fails)
{
  async_task<bool> t =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 1, notifier, events, logger);
  lazy_task_launcher<bool> launcher(t);
  for (unsigned i = 0; i != e2ap_e2_node_configuration_update_procedure::max_retries; ++i) {
    events.e2node_cfg_upd_outcome.set(update_failure(last_update_transaction_id(), true));
    task_worker.run_pending_tasks();
    tick(1001);
    ASSERT_EQ(notifier.sent.size(), i + 2U);
    // Each attempt is a new transaction.
    EXPECT_EQ(last_update_transaction_id(), i + 2U);
    ASSERT_TRUE(notifier.sent.back().pdu.init_msg().value.e2node_cfg_upd()->e2node_component_cfg_addition_present);
  }
  events.e2node_cfg_upd_outcome.set(update_failure(last_update_transaction_id(), true));
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
  tick(2000);
  EXPECT_EQ(notifier.sent.size(), e2ap_e2_node_configuration_update_procedure::max_retries + 1U);
}

TEST_F(e2ap_node_procedure_test, a_cancelled_configuration_update_fails)
{
  async_task<bool> t =
      launch_async<e2ap_e2_node_configuration_update_procedure>(one_addition(), 1, notifier, events, logger);
  lazy_task_launcher<bool> launcher(t);
  events.cancel_node_initiated_procedures();
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
}

TEST_F(e2ap_node_procedure_test, a_service_update_completes_without_the_functions_that_the_ric_rejects)
{
  e2sm_manager       e2sm_mngr(logger);
  dummy_e2sm_handler packer;
  // The manager serves a RAN function only under the OID of a service model it holds.
  for (const char* oid : {"1.3.6.1.4.1.53148.1.1.2.31", "1.3.6.1.4.1.53148.1.1.2.32", "1.3.6.1.4.1.53148.1.1.2.33"}) {
    e2sm_mngr.add_e2sm_service(oid, std::make_unique<e2sm_rc_impl>(logger, packer));
  }
  e2_ric_service_update_message request;
  request.added.push_back({31, 1, "1.3.6.1.4.1.53148.1.1.2.31", byte_buffer::create({0x31}).value()});
  request.added.push_back({32, 1, "1.3.6.1.4.1.53148.1.1.2.32", byte_buffer::create({0x32}).value()});
  request.deleted.push_back({33, 1});
  e2sm_mngr.add_supported_ran_function(33, "1.3.6.1.4.1.53148.1.1.2.33");
  async_task<bool> t = launch_async<e2ap_ric_service_update_procedure>(request, 6, notifier, events, e2sm_mngr, logger);
  lazy_task_launcher<bool> launcher(t);
  ASSERT_EQ(notifier.sent.size(), 1U);
  const ric_service_upd_s& update = notifier.sent[0].pdu.init_msg().value.ric_service_upd();
  EXPECT_EQ(update->transaction_id, 6U);
  ASSERT_TRUE(update->ran_functions_added_present);
  EXPECT_EQ(update->ran_functions_added.size(), 2U);
  ASSERT_TRUE(update->ran_functions_deleted_present);
  EXPECT_EQ(update->ran_functions_deleted[0]->ran_function_id_item().ran_function_id, 33U);

  ric_service_upd_ack_s ack;
  ack->transaction_id                 = 6;
  ack->ran_functions_accepted_present = true;
  ack->ran_functions_accepted.resize(1);
  ack->ran_functions_accepted[0].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
  ack->ran_functions_accepted[0]->ran_function_id_item().ran_function_id = 31;
  ack->ran_functions_rejected_present                                    = true;
  ack->ran_functions_rejected.resize(1);
  ack->ran_functions_rejected[0].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_I_ECAUSE_ITEM);
  ack->ran_functions_rejected[0]->ran_function_i_ecause_item().ran_function_id = 32;
  ack->ran_functions_rejected[0]->ran_function_i_ecause_item().cause.set_ric_service().value =
      cause_ric_service_e::ran_function_not_supported;
  events.ric_service_update_outcome.set(ack);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_TRUE(launcher.get());
  // The accepted function serves, the rejected one does not, and the deleted one serves no more.
  EXPECT_EQ(e2sm_mngr.get_supported_ran_function_id("1.3.6.1.4.1.53148.1.1.2.31"), std::optional<uint16_t>{31});
  EXPECT_FALSE(e2sm_mngr.get_supported_ran_function_id("1.3.6.1.4.1.53148.1.1.2.32").has_value());
  EXPECT_FALSE(e2sm_mngr.get_supported_ran_function_id("1.3.6.1.4.1.53148.1.1.2.33").has_value());
}

TEST_F(e2ap_node_procedure_test, a_service_update_answered_for_another_transaction_fails_and_changes_no_function)
{
  e2sm_manager                  e2sm_mngr(logger);
  e2_ric_service_update_message request;
  request.added.push_back({31, 1, "1.3.6.1.4.1.53148.1.1.2.31", byte_buffer::create({0x31}).value()});
  async_task<bool> t = launch_async<e2ap_ric_service_update_procedure>(request, 6, notifier, events, e2sm_mngr, logger);
  lazy_task_launcher<bool> launcher(t);
  ric_service_upd_ack_s    ack;
  ack->transaction_id                 = 7;
  ack->ran_functions_accepted_present = true;
  ack->ran_functions_accepted.resize(1);
  ack->ran_functions_accepted[0].load_info_obj(ASN1_E2AP_ID_RAN_FUNCTION_ID_ITEM);
  ack->ran_functions_accepted[0]->ran_function_id_item().ran_function_id = 31;
  events.ric_service_update_outcome.set(ack);
  task_worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  EXPECT_FALSE(launcher.get());
  EXPECT_FALSE(e2sm_mngr.get_supported_ran_function_id("1.3.6.1.4.1.53148.1.1.2.31").has_value());
}

TEST_F(e2ap_node_procedure_test, a_connection_update_of_a_node_without_an_association_set_keeps_its_single_association)
{
  auto tnl = [](uint8_t last_octet) {
    tnl_info_s info;
    info.tnl_address.from_number(0x0a000000U | last_octet, 32);
    return info;
  };
  const auto run = [&](const e2conn_upd_s& request) {
    notifier.sent.clear();
    async_task<void>         t = launch_async<e2ap_connection_update_procedure>(request, notifier, factory, logger);
    lazy_task_launcher<void> launcher(t);
    task_worker.run_pending_tasks();
    EXPECT_TRUE(launcher.ready());
    EXPECT_EQ(notifier.sent.size(), 1U);
    return notifier.sent.empty() ? e2_message{} : notifier.sent.back();
  };

  // An addition cannot be set up; a modification that keeps both usages is, one that splits them is not.
  e2conn_upd_s upd;
  upd->transaction_id         = 3;
  upd->e2conn_upd_add_present = true;
  upd->e2conn_upd_add.resize(1);
  upd->e2conn_upd_add[0].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
  upd->e2conn_upd_add[0]->e2conn_upd_item().tnl_info        = tnl(2);
  upd->e2conn_upd_add[0]->e2conn_upd_item().tnl_usage.value = tnl_usage_e::both;
  upd->e2conn_upd_modify_present                            = true;
  upd->e2conn_upd_modify.resize(2);
  upd->e2conn_upd_modify[0].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
  upd->e2conn_upd_modify[0]->e2conn_upd_item().tnl_info        = tnl(1);
  upd->e2conn_upd_modify[0]->e2conn_upd_item().tnl_usage.value = tnl_usage_e::both;
  upd->e2conn_upd_modify[1].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
  upd->e2conn_upd_modify[1]->e2conn_upd_item().tnl_info        = tnl(3);
  upd->e2conn_upd_modify[1]->e2conn_upd_item().tnl_usage.value = tnl_usage_e::ric_service;
  e2_message answer                                            = run(upd);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const e2conn_upd_ack_s& ack = answer.pdu.successful_outcome().value.e2conn_upd_ack();
  EXPECT_EQ(ack->transaction_id, 3U);
  ASSERT_TRUE(ack->e2conn_setup_present);
  ASSERT_EQ(ack->e2conn_setup.size(), 1U);
  EXPECT_EQ(ack->e2conn_setup[0]->e2conn_upd_item().tnl_info.tnl_address.to_number(), 0x0a000001U);
  ASSERT_TRUE(ack->e2conn_setup_failed_present);
  ASSERT_EQ(ack->e2conn_setup_failed.size(), 2U);
  EXPECT_EQ(ack->e2conn_setup_failed[0]->e2conn_setup_failed_item().tnl_info.tnl_address.to_number(), 0x0a000002U);
  EXPECT_EQ(ack->e2conn_setup_failed[1]->e2conn_setup_failed_item().tnl_info.tnl_address.to_number(), 0x0a000003U);

  // A removal is refused: the node has only the one association.
  e2conn_upd_s rem;
  rem->transaction_id         = 4;
  rem->e2conn_upd_rem_present = true;
  rem->e2conn_upd_rem.resize(1);
  rem->e2conn_upd_rem[0].load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_REM_ITEM);
  rem->e2conn_upd_rem[0]->e2conn_upd_rem_item().tnl_info = tnl(1);
  answer                                                 = run(rem);
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(answer.pdu.unsuccessful_outcome().value.e2conn_upd_fail()->transaction_id, 4U);
}

// Transaction IDs and causes of the E2AP PDUs.

TEST(e2ap_asn1_utils_test, the_transaction_id_is_read_from_every_message_that_carries_one)
{
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
    msg.pdu.init_msg().value.ric_service_upd()->transaction_id = 11;
    EXPECT_EQ(get_transaction_id(msg.pdu).value(), 11U);
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
    msg.pdu.init_msg().value.e2node_cfg_upd()->transaction_id = 12;
    EXPECT_EQ(get_transaction_id(msg.pdu).value(), 12U);
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_ERROR_IND);
    // An Error Indication carries a transaction ID only if it names a transaction.
    EXPECT_FALSE(get_transaction_id(msg.pdu).has_value());
    msg.pdu.init_msg().value.error_ind()->transaction_id_present = true;
    msg.pdu.init_msg().value.error_ind()->transaction_id         = 13;
    EXPECT_EQ(get_transaction_id(msg.pdu).value(), 13U);
    // A RIC Subscription Request has a RIC Request ID instead.
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    EXPECT_FALSE(get_transaction_id(msg.pdu).has_value());
  }
  {
    e2_message msg;
    msg.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
    msg.pdu.successful_outcome().value.e2conn_upd_ack()->transaction_id = 21;
    EXPECT_EQ(get_transaction_id(msg.pdu).value(), 21U);
    msg.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    EXPECT_FALSE(get_transaction_id(msg.pdu).has_value());
  }
  {
    e2_message msg;
    msg.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
    msg.pdu.unsuccessful_outcome().value.e2conn_upd_fail()->transaction_id = 31;
    EXPECT_EQ(get_transaction_id(msg.pdu).value(), 31U);
    msg.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
    msg.pdu.unsuccessful_outcome().value.e2node_cfg_upd_fail()->transaction_id = 32;
    EXPECT_EQ(get_transaction_id(msg.pdu).value(), 32U);
    msg.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    EXPECT_FALSE(get_transaction_id(msg.pdu).has_value());
  }
}

TEST(e2ap_asn1_utils_test, every_cause_group_is_named_by_its_value)
{
  cause_c cause;
  cause.set_ric_request().value = cause_ric_request_e::ran_function_id_invalid;
  EXPECT_STREQ(get_cause_str(cause), "ran-function-id-invalid");
  cause.set_ric_service().value = cause_ric_service_e::ran_function_not_supported;
  EXPECT_STREQ(get_cause_str(cause), "ran-function-not-supported");
  cause.set_e2_node().value = cause_e2node_e::e2node_component_unknown;
  EXPECT_STREQ(get_cause_str(cause), "e2node-component-unknown");
  cause.set_transport().value = cause_transport_e::transport_res_unavailable;
  EXPECT_STREQ(get_cause_str(cause), "transport-resource-unavailable");
  cause.set_protocol().value = cause_protocol_e::transfer_syntax_error;
  EXPECT_STREQ(get_cause_str(cause), "transfer-syntax-error");
  cause.set_misc().value = cause_misc_e::om_intervention;
  EXPECT_STREQ(get_cause_str(cause), "om-intervention");
}

TEST(e2ap_error_indication_test, an_error_indication_carries_the_identifiers_that_it_is_given)
{
  e2ap_error_indication_info info;
  info.ric_request_id.emplace();
  info.ric_request_id->ric_requestor_id = 5;
  info.ric_request_id->ric_instance_id  = 6;
  info.ran_function_id                  = 77;
  info.cause                            = make_e2ap_protocol_cause(cause_protocol_e::semantic_error);
  const e2_message   msg                = make_e2ap_error_indication(info);
  const error_ind_s& ind                = msg.pdu.init_msg().value.error_ind();
  EXPECT_EQ(msg.pdu.init_msg().crit.value, asn1::crit_opts::ignore);
  EXPECT_FALSE(ind->transaction_id_present);
  ASSERT_TRUE(ind->ric_request_id_present);
  EXPECT_EQ(ind->ric_request_id.ric_requestor_id, 5U);
  EXPECT_EQ(ind->ric_request_id.ric_instance_id, 6U);
  ASSERT_TRUE(ind->ran_function_id_present);
  EXPECT_EQ(ind->ran_function_id, 77U);
  ASSERT_TRUE(ind->cause_present);
  EXPECT_EQ(ind->cause.protocol().value, cause_protocol_e::semantic_error);
  EXPECT_FALSE(ind->crit_diagnostics_present);

  // The diagnostics of a failure name its procedure, as for the other kinds of message.
  e2_message failure;
  failure.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
  failure.pdu.unsuccessful_outcome().crit = asn1::crit_opts::reject;
  const crit_diagnostics_s diag           = make_e2ap_crit_diagnostics(failure.pdu);
  ASSERT_TRUE(diag.proc_code_present);
  EXPECT_EQ(diag.proc_code, ASN1_E2AP_ID_RIC_SUB);
  ASSERT_TRUE(diag.trigger_msg_present);
  EXPECT_EQ(diag.trigger_msg.value, trigger_msg_opts::unsuccessfull_outcome);
  EXPECT_EQ(diag.proc_crit.value, asn1::crit_opts::reject);
  // A PDU without a message has no diagnostics.
  EXPECT_FALSE(make_e2ap_crit_diagnostics(e2ap_pdu_c{}).proc_code_present);
}
