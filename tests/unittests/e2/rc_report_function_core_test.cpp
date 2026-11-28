// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the core of the REPORT services of E2SM-RC: styles 1, 2, 4 and 5 served from the seams of the CU-CP
/// to a scripted RIC over E2 and to a dApp over E3, with the same octets.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/ran_functions/core/octet_pair.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/e2/e2_cu_cp_factory.h"
#include "ocudu/e2/e2sm/rc_report_function_core.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_msg_copy.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include <chrono>
#include <gtest/gtest.h>
#include <set>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace ocudu::dapp::e3;
using namespace asn1::e2ap;
using namespace asn1::e2sm;

namespace {

namespace param = e2sm_rc_report_param;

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

/// Destination of E3 indications that keeps them.
class collecting_e3_sink final : public e3_indication_sink
{
public:
  bool ready() const noexcept override { return true; }
  bool send(const e3_indication& indication) noexcept override
  {
    items.emplace_back(indication.telemetry_id,
                       std::vector<uint8_t>(indication.payload.begin(), indication.payload.end()));
    return true;
  }
  void count_filtered() noexcept override {}
  void count_dropped() noexcept override {}

  std::vector<std::pair<uint16_t, std::vector<uint8_t>>> items;
};

template <class T>
std::vector<uint8_t> pack_e2sm(const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, value), asn1::OCUDUASN_SUCCESS);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

template <class T>
T unpack_e2sm(const std::vector<uint8_t>& octets)
{
  T              value;
  auto           buffer = byte_buffer::create(octets).value();
  asn1::cbit_ref bref(buffer);
  EXPECT_EQ(asn1::unpack(value, bref), asn1::OCUDUASN_SUCCESS);
  return value;
}

template <class Octets>
std::vector<uint8_t> to_octets(const Octets& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

std::vector<uint8_t> action_of(int64_t style, std::initializer_list<uint64_t> params)
{
  e2sm_rc_action_definition_s action;
  action.ric_style_type = style;
  auto& format          = action.ric_action_definition_formats.set_action_definition_format1();
  for (const uint64_t id : params) {
    e2sm_rc_action_definition_format1_item_s item;
    item.ran_param_id = id;
    format.ran_p_to_be_reported_list.push_back(item);
  }
  return pack_e2sm(action);
}

/// Message event: RRC Setup Request on UL-CCCH (condition 7), and the Initial Context Setup of NGAP (condition 8).
std::vector<uint8_t> message_trigger()
{
  e2sm_rc_event_trigger_s trigger;
  auto&                   format = trigger.ric_event_trigger_formats.set_event_trigger_format1();
  {
    e2sm_rc_event_trigger_format1_item_s item;
    item.ric_event_trigger_condition_id = 7;
    auto& rrc                           = item.msg_type.set_msg_type_choice_rrc().rrc_msg;
    rrc.rrc_type.set_nr().value         = rrc_class_nr_opts::ul_ccch;
    rrc.msg_id                          = 0;
    format.msg_list.push_back(item);
  }
  {
    e2sm_rc_event_trigger_format1_item_s item;
    item.ric_event_trigger_condition_id = 8;
    auto& ni                            = item.msg_type.set_msg_type_choice_ni();
    ni.ni_type.value                    = interface_type_opts::ng;
    ni.ni_msg_present                   = true;
    ni.ni_msg.interface_proc_id         = 14;
    ni.ni_msg.msg_type.value            = interface_msg_id_s::msg_type_opts::init_msg;
    item.msg_direction_present          = true;
    item.msg_direction.value            = e2sm_rc_event_trigger_format1_item_s::msg_direction_opts::incoming;
    format.msg_list.push_back(item);
  }
  return pack_e2sm(trigger);
}

std::vector<uint8_t> call_process_trigger(e2sm_rc_call_process process, uint32_t breakpoint)
{
  e2sm_rc_event_trigger_s trigger;
  auto&                   format        = trigger.ric_event_trigger_formats.set_event_trigger_format2();
  format.ric_call_process_type_id       = static_cast<uint32_t>(process);
  format.ric_call_process_breakpoint_id = breakpoint;
  return pack_e2sm(trigger);
}

std::vector<uint8_t> rrc_state_trigger(rrc_state_opts::options state)
{
  e2sm_rc_event_trigger_s              trigger;
  auto&                                format = trigger.ric_event_trigger_formats.set_event_trigger_format4();
  e2sm_rc_event_trigger_format4_item_s item;
  item.ric_event_trigger_condition_id = 3;
  trigger_type_choice_rrc_state_item_s state_item;
  state_item.state_changed_to.value = state;
  item.trigger_type.set_trigger_type_choice_rrc_state().rrc_state_list.push_back(state_item);
  format.ue_info_change_list.push_back(item);
  return pack_e2sm(trigger);
}

std::vector<uint8_t> on_demand_trigger()
{
  e2sm_rc_event_trigger_s trigger;
  trigger.ric_event_trigger_formats.set_event_trigger_format5();
  return pack_e2sm(trigger);
}

/// RRC Setup Request of UE 7 on UL-CCCH, as the RRC copies it.
std::unique_ptr<seams::msg_copy_record> rrc_setup_request_copy()
{
  using rec   = seams::msg_copy_record;
  auto record = std::make_unique<rec>();
  seams::reset_msg_copy(*record, rec::interface_rrc, rec::direction_incoming);
  record->message_type   = rec::rrc_ul_ccch;
  record->procedure_code = 0;
  record->valid          = rec::valid_cu_cp_ue_index | rec::valid_crnti | rec::valid_srb;
  record->cu_cp_ue_index = 7;
  record->crnti          = 0x4601;
  const uint8_t octets[] = {0x1d, 0xec, 0x89, 0xd0, 0x57, 0x66};
  std::memcpy(record->message, octets, sizeof(octets));
  record->message_bytes = sizeof(octets);
  record->copied_bytes  = sizeof(octets);
  return record;
}

} // namespace

/// \brief The core of the REPORT services of E2SM-RC, served by a CU-CP E2 agent and by the E3 adapter of the cores.
///
/// The seam drain worker is driven by the test. The core encodes on its own thread, so the test waits for its reports.
class rc_report_function_core_test : public ::testing::Test
{
protected:
  static constexpr uint16_t rc_function_id = 3;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::warning);
    ocudulog::init();
    factory = timer_factory{timers, task_worker};
    worker  = std::make_shared<seams::seam_drain_worker>();
    rc_report_function_core_config config;
    config.seams        = worker;
    config.message_copy = true;
    config.guami_plmn   = {0x00, 0xf1, 0x10};
    config.amf_set_id   = 1;
    core                = create_rc_report_function_core(config);
    ASSERT_NE(core, nullptr);
    e3 = create_e3_core_function({.ran_function_id = 15, .ran_function_name = "E3SM-RC", .core = core});
    ASSERT_NE(e3, nullptr);

    cfg                 = config_helpers::make_default_e2ap_config();
    cfg.gnb_id          = {411, 22};
    cfg.plmn            = "00101";
    cfg.e2sm_rc_enabled = true;
    auto collector      = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector->deliver(e2_node_component_interface_type::ng, byte_buffer{}, byte_buffer{});
    e2agent = create_e2_cu_cp_agent(
        cfg, client, &cu_metrics, cu_configurator, factory, task_worker, std::move(collector), nullptr, core);
    task_worker.run_pending_tasks();
    e2agent->start();
    task_worker.run_pending_tasks();
    ASSERT_FALSE(client.tx_pdus.empty());
    setup_request             = client.tx_pdus.back();
    e2_message setup_response = generate_e2_setup_response(get_transaction_id(setup_request.pdu).value());
    setup_response.pdu.successful_outcome()
        .value.e2setup_resp()
        ->ran_functions_accepted[0]
        ->ran_function_id_item()
        .ran_function_id = rc_function_id;
    rx(setup_response);
    ASSERT_TRUE(e2agent->is_ric_connected());
    client.tx_pdus.clear();
  }

  void TearDown() override
  {
    e3_subscriptions.clear();
    e2agent.reset();
    e3.reset();
    core.reset();
    worker.reset();
    ocudulog::flush();
  }

  void rx(const e2_message& msg)
  {
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
  }

  /// Returns the E2SM-RC RAN function definition of the E2 Setup Request.
  e2sm_rc_ran_function_definition_s e2_definition() const
  {
    const auto& functions = setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added;
    for (const auto& item : functions) {
      const auto& function = item->ran_function_item();
      if (function.ran_function_id == rc_function_id) {
        return unpack_e2sm<e2sm_rc_ran_function_definition_s>(to_octets(function.ran_function_definition));
      }
    }
    ADD_FAILURE() << "the E2 Setup Request has no E2SM-RC function";
    return {};
  }

  /// Subscribes over E2 and returns true if the RIC got a RIC Subscription Response.
  bool subscribe_e2(uint32_t requestor_id, const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = rc_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_request_id.ric_instance_id               = 0;
    req->ric_sub_details.ric_event_trigger_definition = byte_buffer::create(trigger).value();
    req->ric_sub_details.ric_action_to_be_setup_list.resize(1);
    auto& item                 = req->ric_sub_details.ric_action_to_be_setup_list[0]->ric_action_to_be_setup_item();
    item.ric_action_id         = 3;
    item.ric_action_type       = ric_action_type_e::report;
    item.ric_action_definition = byte_buffer::create(action).value();
    client.tx_pdus.clear();
    rx(msg);
    EXPECT_EQ(client.tx_pdus.size(), 1U);
    const bool admitted =
        not client.tx_pdus.empty() and client.tx_pdus[0].pdu.type().value == e2ap_pdu_c::types_opts::successful_outcome;
    client.tx_pdus.clear();
    return admitted;
  }

  void unsubscribe_e2(uint32_t requestor_id)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB_DELETE);
    ric_sub_delete_request_s& req        = msg.pdu.init_msg().value.ric_sub_delete_request();
    req->ran_function_id                 = rc_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    rx(msg);
  }

  e3_subscription* subscribe_e3(uint16_t style, const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e3ap_subscription_request request;
    request.ran_function_identifier = 15;
    request.telemetry_identifiers   = {style};
    EXPECT_TRUE(pack_octet_pair(request.subscription_data, trigger, action));
    auto admission = e3->admit(e3_context, request);
    EXPECT_NE(admission.subscription, nullptr) << admission.detail;
    if (admission.subscription == nullptr) {
      return nullptr;
    }
    e3_subscriptions.push_back(std::move(admission.subscription));
    return e3_subscriptions.back().get();
  }

  /// Drains the seams, runs the E2 executor and the E3 subscriptions until the condition holds or two seconds pass.
  template <typename Condition>
  bool wait_for(Condition&& done)
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      worker->run_once();
      task_worker.run_pending_tasks();
      for (auto& subscription : e3_subscriptions) {
        subscription->drain(e3_sink);
      }
      if (done()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }

  /// Lets the core process what the seams hold, without waiting for a report.
  void settle()
  {
    for (unsigned i = 0; i != 20; ++i) {
      worker->run_once();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    task_worker.run_pending_tasks();
  }

  /// Indications that the RIC holds, as pairs of header and message octets.
  std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> e2_indications() const
  {
    std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> result;
    for (const e2_message& msg : client.tx_pdus) {
      if (msg.pdu.type().value != e2ap_pdu_c::types_opts::init_msg or
          msg.pdu.init_msg().value.type().value != e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
        continue;
      }
      const ric_ind_s& indication = msg.pdu.init_msg().value.ric_ind();
      result.emplace_back(to_octets(indication->ric_ind_hdr), to_octets(indication->ric_ind_msg));
    }
    return result;
  }

  /// The header and message octets of an E3 indication.
  static std::pair<std::vector<uint8_t>, std::vector<uint8_t>> e3_octets(const std::vector<uint8_t>& payload)
  {
    std::pair<std::vector<uint8_t>, std::vector<uint8_t>> result;
    EXPECT_TRUE(unpack_octet_pair(result.first, result.second, payload));
    return result;
  }

  timer_manager                                 timers;
  manual_task_worker                            task_worker{256};
  timer_factory                                 factory;
  std::shared_ptr<seams::seam_drain_worker>     worker;
  std::shared_ptr<ran_function_core>            core;
  std::shared_ptr<e3_ran_function>              e3;
  e3_subscription_context                       e3_context;
  std::vector<std::unique_ptr<e3_subscription>> e3_subscriptions;
  collecting_e3_sink                            e3_sink;
  e2ap_config                                   cfg;
  recording_e2_connection_client                client;
  dummy_e2_cu_metrics                           cu_metrics;
  dummy_cu_configurator                         cu_configurator;
  std::unique_ptr<e2_agent>                     e2agent;
  e2_message                                    setup_request;
};

// Advertised: the E2SM-RC function of the CU-CP lists the REPORT styles of the core with their event trigger styles,
// call process types and RAN parameters, besides its CONTROL style; the E3 function advertises the same REPORT part.
TEST_F(rc_report_function_core_test, e2_and_e3_advertise_the_report_services_of_the_core)
{
  EXPECT_EQ(core->definition().report_styles, (std::vector<uint16_t>{1, 2, 4, 5}));
  const auto from_core = unpack_e2sm<e2sm_rc_ran_function_definition_s>(core->definition().encoded);
  const auto from_e2   = e2_definition();
  ASSERT_TRUE(from_e2.ran_function_definition_report_present);
  ASSERT_TRUE(from_e2.ran_function_definition_event_trigger_present);
  EXPECT_TRUE(from_e2.ran_function_definition_ctrl_present) << "the CONTROL style of the CU-CP stays";
  EXPECT_EQ(pack_e2sm(from_e2.ran_function_definition_report), pack_e2sm(from_core.ran_function_definition_report));
  EXPECT_EQ(pack_e2sm(from_e2.ran_function_definition_event_trigger),
            pack_e2sm(from_core.ran_function_definition_event_trigger));

  const auto& styles = from_core.ran_function_definition_report.ric_report_style_list;
  ASSERT_EQ(styles.size(), 4U);
  const std::vector<std::pair<int64_t, int64_t>> formats = {{1, 1}, {2, 2}, {4, 2}, {5, 5}};
  for (size_t i = 0; i != styles.size(); ++i) {
    EXPECT_EQ(styles[i].ric_report_style_type, formats[i].first);
    EXPECT_EQ(styles[i].ric_supported_event_trigger_style_type, formats[i].first);
    EXPECT_EQ(styles[i].ric_report_action_format_type, 1);
    EXPECT_EQ(styles[i].ric_ind_hdr_format_type, 1);
    EXPECT_EQ(styles[i].ric_ind_msg_format_type, formats[i].second);
  }
  EXPECT_EQ(styles[0].ran_report_params_list.size(), 3U);
  EXPECT_EQ(styles[0].ran_report_params_list[1].ran_param_id, param::rrc_message);
  EXPECT_EQ(styles[2].ran_report_params_list[0].ran_param_id, param::rrc_state_changed_to);
  EXPECT_EQ(from_core.ran_function_definition_event_trigger.ran_call_process_types_list.size(), 12U);

  EXPECT_EQ(e3->definition().ran_function_data, core->definition().encoded);
  EXPECT_EQ(e3->definition().telemetry_identifiers, (std::vector<uint16_t>{1, 2, 4, 5}));
}

// REPORT style 1: an RRC message that a condition names reaches the xApp and the dApp with the same octets, which are
// the message copy and the UE ID, after the condition that matched.
TEST_F(rc_report_function_core_test, a_copied_message_reaches_e2_and_e3_with_the_same_octets)
{
  const auto trigger = message_trigger();
  const auto action  = action_of(1, {param::rrc_message, param::ue_id, param::ni_message});
  ASSERT_FALSE(seams::armed(seams::seam_id::msg_copy));
  ASSERT_TRUE(subscribe_e2(21, trigger, action));
  ASSERT_NE(subscribe_e3(1, trigger, action), nullptr);
  EXPECT_TRUE(seams::armed(seams::seam_id::msg_copy));

  auto copy = rrc_setup_request_copy();
  OCUDU_SEAM(msg_copy, seams::emit(*copy));
  // A message that no condition names, and an NGAP message in the other direction, are not reported.
  copy->message_type = seams::msg_copy_record::rrc_ul_dcch;
  OCUDU_SEAM(msg_copy, seams::emit(*copy));
  ASSERT_TRUE(wait_for([this]() { return e2_indications().size() == 1 and e3_sink.items.size() == 1; }));
  settle();
  const auto from_e2 = e2_indications();
  ASSERT_EQ(from_e2.size(), 1U);
  ASSERT_EQ(e3_sink.items.size(), 1U);
  EXPECT_EQ(e3_sink.items[0].first, 1U);
  EXPECT_EQ(e3_octets(e3_sink.items[0].second), from_e2[0]);

  const auto header = unpack_e2sm<e2sm_rc_ind_hdr_s>(from_e2[0].first);
  ASSERT_TRUE(header.ric_ind_hdr_formats.ind_hdr_format1().ric_event_trigger_condition_id_present);
  EXPECT_EQ(header.ric_ind_hdr_formats.ind_hdr_format1().ric_event_trigger_condition_id, 7U);
  const auto  message = unpack_e2sm<e2sm_rc_ind_msg_s>(from_e2[0].second);
  const auto& params  = message.ric_ind_msg_formats.ind_msg_format1().ran_p_reported_list;
  ASSERT_EQ(params.size(), 2U) << "an RRC message has no NI message";
  EXPECT_EQ(params[0].ran_param_id, param::rrc_message);
  EXPECT_EQ(to_octets(params[0].ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_oct_s()),
            (std::vector<uint8_t>{0x1d, 0xec, 0x89, 0xd0, 0x57, 0x66}));
  EXPECT_EQ(params[1].ran_param_id, param::ue_id);
  const auto ue_id = unpack_e2sm<ue_id_c>(
      to_octets(params[1].ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_oct_s()));
  ASSERT_EQ(ue_id.type().value, ue_id_c::types_opts::gnb_ue_id);
  EXPECT_TRUE(ue_id.gnb_ue_id().ran_ue_id_present);
  EXPECT_EQ(ue_id.gnb_ue_id().ran_ue_id.to_number(), 7U);
  EXPECT_EQ(ue_id.gnb_ue_id().guami.plmn_id.to_number(), 0x00f110U);

  // An NGAP Initial Context Setup Request from the AMF is the other condition; the response of the CU-CP is not.
  using rec = seams::msg_copy_record;
  auto ngap = std::make_unique<rec>();
  seams::reset_msg_copy(*ngap, rec::interface_ngap, rec::direction_incoming);
  ngap->message_type   = rec::message_initiating;
  ngap->procedure_code = 14;
  ngap->valid          = rec::valid_cu_cp_ue_index | rec::valid_amf_ue_ngap_id;
  ngap->cu_cp_ue_index = 7;
  ngap->amf_ue_ngap_id = 99;
  ngap->message[0]     = 0x00;
  ngap->message[1]     = 0x0e;
  ngap->message_bytes  = 2;
  ngap->copied_bytes   = 2;
  OCUDU_SEAM(msg_copy, seams::emit(*ngap));
  ngap->direction    = rec::direction_outgoing;
  ngap->message_type = rec::message_successful;
  OCUDU_SEAM(msg_copy, seams::emit(*ngap));
  ASSERT_TRUE(wait_for([this]() { return e2_indications().size() == 2; }));
  settle();
  ASSERT_EQ(e2_indications().size(), 2U);
  const auto  ni_message = unpack_e2sm<e2sm_rc_ind_msg_s>(e2_indications()[1].second);
  const auto& ni_params  = ni_message.ric_ind_msg_formats.ind_msg_format1().ran_p_reported_list;
  ASSERT_EQ(ni_params.size(), 2U);
  EXPECT_EQ(ni_params[0].ran_param_id, param::ue_id);
  EXPECT_EQ(ni_params[1].ran_param_id, param::ni_message);
  const auto ngap_ue = unpack_e2sm<ue_id_c>(
      to_octets(ni_params[0].ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_oct_s()));
  EXPECT_EQ(ngap_ue.gnb_ue_id().amf_ue_ngap_id, 99U);

  // A truncated copy is not a message: it is not reported.
  copy->message_type = rec::rrc_ul_ccch;
  copy->flags        = rec::flag_truncated;
  OCUDU_SEAM(msg_copy, seams::emit(*copy));
  settle();
  EXPECT_EQ(e2_indications().size(), 2U);

  // The seam stays armed while a subscription to the style exists.
  e3_subscriptions.clear();
  EXPECT_TRUE(seams::armed(seams::seam_id::msg_copy));
}

// REPORT style 4: a UE that completes an RRC setup changed to RRC connected, and a released UE to RRC idle.
TEST_F(rc_report_function_core_test, rrc_state_changes_are_reported_with_the_condition_that_names_them)
{
  ASSERT_NE(
      subscribe_e3(4, rrc_state_trigger(rrc_state_opts::rrc_connected), action_of(4, {param::rrc_state_changed_to})),
      nullptr);
  ASSERT_NE(subscribe_e3(4, rrc_state_trigger(rrc_state_opts::any), action_of(4, {param::rrc_state_changed_to})),
            nullptr);

  seams::rrc_procedure_record record{};
  record.cu_cp_ue_index = 11;
  record.crnti          = 0x4602;
  record.procedure      = seams::rrc_procedure_record::procedure_setup;
  record.event          = seams::rrc_procedure_record::event_completed;
  record.outcome        = seams::rrc_procedure_record::outcome_success;
  OCUDU_SEAM(rrc_procedure, seams::emit(record));
  ASSERT_TRUE(wait_for([this]() { return e3_sink.items.size() == 2; }));

  record.procedure = seams::rrc_procedure_record::procedure_release;
  OCUDU_SEAM(rrc_procedure, seams::emit(record));
  ASSERT_TRUE(wait_for([this]() { return e3_sink.items.size() == 3; }));
  settle();
  ASSERT_EQ(e3_sink.items.size(), 3U) << "idle reaches the subscription to any state only";

  const std::vector<int64_t> states = {
      rrc_state_opts::rrc_connected, rrc_state_opts::rrc_connected, rrc_state_opts::rrc_idle};
  for (size_t i = 0; i != 3; ++i) {
    const auto [header_octets, message_octets] = e3_octets(e3_sink.items[i].second);
    const auto header                          = unpack_e2sm<e2sm_rc_ind_hdr_s>(header_octets);
    EXPECT_EQ(header.ric_ind_hdr_formats.ind_hdr_format1().ric_event_trigger_condition_id, 3U);
    const auto  message = unpack_e2sm<e2sm_rc_ind_msg_s>(message_octets);
    const auto& ues     = message.ric_ind_msg_formats.ind_msg_format2().ue_param_list;
    ASSERT_EQ(ues.size(), 1U);
    EXPECT_EQ(ues[0].ue_id.gnb_ue_id().ran_ue_id.to_number(), 11U);
    ASSERT_EQ(ues[0].ran_p_list.size(), 1U);
    EXPECT_EQ(ues[0].ran_p_list[0].ran_param_id, param::rrc_state_changed_to);
    EXPECT_EQ(ues[0].ran_p_list[0].ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_int(),
              states[i]);
  }
}

// REPORT style 2: the outcome of an NGAP Initial Context Setup reaches the subscription to its breakpoint, with the UE
// ID that names the AMF UE NGAP ID and the E1AP identifier that the seams reported.
TEST_F(rc_report_function_core_test, a_call_process_outcome_is_reported_at_its_breakpoint)
{
  ASSERT_TRUE(
      subscribe_e2(31,
                   call_process_trigger(e2sm_rc_call_process::ng_initial_context_setup, e2sm_rc_breakpoint_success),
                   action_of(2, {param::current_ue_id})));
  ASSERT_NE(
      subscribe_e3(2,
                   call_process_trigger(e2sm_rc_call_process::ng_initial_context_setup, e2sm_rc_breakpoint_failure),
                   action_of(2, {param::current_ue_id})),
      nullptr);

  seams::e1ap_bearer_record bearer{};
  bearer.cu_cp_ue_index       = 12;
  bearer.gnb_cu_cp_ue_e1ap_id = 41;
  bearer.event                = seams::e1ap_bearer_record::event_started;
  bearer.outcome              = seams::e1ap_bearer_record::outcome_none;
  OCUDU_SEAM(e1ap_bearer, seams::emit(bearer));
  // The drain worker visits the seams in their order: the bearer record is taken before the NGAP one follows.
  settle();
  seams::ngap_procedure_record ngap{};
  ngap.cu_cp_ue_index = 12;
  ngap.amf_ue_ngap_id = 0x123456789;
  ngap.ran_ue_ngap_id = 12;
  ngap.procedure      = seams::ngap_procedure_record::procedure_initial_context_setup;
  ngap.event          = seams::ngap_procedure_record::event_completed;
  ngap.outcome        = seams::ngap_procedure_record::outcome_success;
  OCUDU_SEAM(ngap_procedure, seams::emit(ngap));
  ASSERT_TRUE(wait_for([this]() { return e2_indications().size() == 1; }));
  settle();
  EXPECT_TRUE(e3_sink.items.empty()) << "the failure breakpoint was not reached";

  const auto  message = unpack_e2sm<e2sm_rc_ind_msg_s>(e2_indications()[0].second);
  const auto& ues     = message.ric_ind_msg_formats.ind_msg_format2().ue_param_list;
  ASSERT_EQ(ues.size(), 1U);
  const auto& gnb = ues[0].ue_id.gnb_ue_id();
  EXPECT_EQ(gnb.amf_ue_ngap_id, 0x123456789U);
  ASSERT_EQ(gnb.gnb_cu_cp_ue_e1ap_id_list.size(), 1U);
  EXPECT_EQ(gnb.gnb_cu_cp_ue_e1ap_id_list[0].gnb_cu_cp_ue_e1ap_id, 41U);
  ASSERT_EQ(ues[0].ran_p_list.size(), 1U);
  EXPECT_EQ(ues[0].ran_p_list[0].ran_param_id, param::current_ue_id);
}

// REPORT style 5: a subscription receives one report at its start, with the UEs that the CU-CP has.
TEST_F(rc_report_function_core_test, an_on_demand_report_lists_the_ues_of_the_cu_cp_once)
{
  seams::ue_identity_record identity{};
  identity.source = seams::ue_identity_record::source_cu_cp;
  identity.event  = seams::ue_identity_record::event_add;
  identity.valid  = seams::ue_identity_record::valid_cu_cp_ue_index | seams::ue_identity_record::valid_crnti |
                   seams::ue_identity_record::valid_plmn | seams::ue_identity_record::valid_nci;
  identity.cu_cp_ue_index = 13;
  identity.crnti          = 0x4603;
  identity.plmn_bcd       = 0x00f110;
  identity.nci            = 0x19b0;
  OCUDU_SEAM(ue_identity, seams::emit(identity));
  settle();

  ASSERT_NE(subscribe_e3(5, on_demand_trigger(), action_of(5, {param::ue_context_information})), nullptr);
  ASSERT_TRUE(wait_for([this]() { return e3_sink.items.size() == 1; }));
  settle();
  ASSERT_EQ(e3_sink.items.size(), 1U) << "one report per subscription";
  const auto [header_octets, message_octets] = e3_octets(e3_sink.items[0].second);
  const auto  message                        = unpack_e2sm<e2sm_rc_ind_msg_s>(message_octets);
  const auto& requested                      = message.ric_ind_msg_formats.ind_msg_format5().ran_p_requested_list;
  ASSERT_EQ(requested.size(), 1U);
  EXPECT_EQ(requested[0].ran_param_id, param::ue_context_information);
  const auto& list  = requested[0].ran_param_value_type.ran_p_choice_list().ran_param_list.list_of_ran_param;
  bool        found = false;
  for (const auto& ue : list) {
    for (const auto& member : ue.seq_of_ran_params) {
      if (member.ran_param_id == param::ue_context_c_rnti and
          member.ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_int() == 0x4603) {
        found = true;
      }
    }
  }
  EXPECT_TRUE(found);
}

// What the core does not serve is refused over both interfaces, with a cause.
TEST_F(rc_report_function_core_test, requests_that_cannot_be_served_are_refused)
{
  std::string detail;
  // A REPORT style that the event trigger format does not belong to.
  subscription_request request;
  const auto           message = message_trigger();
  const auto           wrong   = action_of(2, {param::current_ue_id});
  request.event_trigger        = message;
  request.action_definition    = wrong;
  EXPECT_EQ(core->check(request, &detail), refusal::action_not_supported);
  EXPECT_FALSE(subscribe_e2(41, message, wrong));
  // A RAN parameter that the style does not serve.
  const auto unknown        = action_of(1, {param::ue_context_information + 100});
  request.action_definition = unknown;
  EXPECT_EQ(core->check(request, &detail), refusal::action_not_supported);
  // Event trigger format 3 (style 3) is not served by the core.
  e2sm_rc_event_trigger_s              format3;
  e2sm_rc_event_trigger_format3_item_s node_item;
  node_item.ric_event_trigger_condition_id = 1;
  node_item.e2_node_info_change_id         = 1;
  format3.ric_event_trigger_formats.set_event_trigger_format3().e2_node_info_change_list.push_back(node_item);
  const auto format3_octets = pack_e2sm(format3);
  request.event_trigger     = format3_octets;
  request.action_definition = {};
  EXPECT_EQ(core->check(request, &detail), refusal::event_trigger_not_supported);
  // A breakpoint that the definition does not list.
  const auto breakpoint = call_process_trigger(e2sm_rc_call_process::rrc_setup, 3);
  request.event_trigger = breakpoint;
  EXPECT_EQ(core->check(request, &detail), refusal::event_trigger_not_supported);
  // A slot grid.
  request.event_trigger = on_demand_trigger();
  request.alignment     = slot_alignment{};
  EXPECT_EQ(core->check(request, &detail), refusal::invalid_request);

  // Without the configuration of message copies, style 1 is neither advertised nor admitted.
  rc_report_function_core_config config;
  config.seams          = worker;
  auto       plain      = create_rc_report_function_core(config);
  const auto definition = unpack_e2sm<e2sm_rc_ran_function_definition_s>(plain->definition().encoded);
  for (const auto& style : definition.ran_function_definition_report.ric_report_style_list) {
    EXPECT_NE(style.ric_report_style_type, 1);
  }
  EXPECT_EQ(plain->definition().report_styles, (std::vector<uint16_t>{2, 4, 5}));
  subscription_request copy_request;
  const auto           copy_action = action_of(1, {param::rrc_message});
  copy_request.event_trigger       = message;
  copy_request.action_definition   = copy_action;
  EXPECT_EQ(plain->check(copy_request, &detail), refusal::event_trigger_not_supported);
}

// Teardown: removing the E2 subscription of the only Message Copy action removes its subscription from the core, which
// disarms seam msg.copy; a copy made afterwards reaches no RIC. The REPORT styles of the core are those that the
// E2SM-RC packer registered, with the event trigger styles that they support.
TEST_F(rc_report_function_core_test, removing_the_e2_subscription_ends_the_reports_and_disarms_the_copies)
{
  const auto        from_e2 = e2_definition();
  std::set<int64_t> triggers;
  for (const auto& style : from_e2.ran_function_definition_event_trigger.ric_event_trigger_style_list) {
    triggers.insert(style.ric_event_trigger_style_type);
  }
  for (const auto& style : from_e2.ran_function_definition_report.ric_report_style_list) {
    EXPECT_EQ(triggers.count(style.ric_supported_event_trigger_style_type), 1U) << style.ric_report_style_type;
  }
  EXPECT_EQ(from_e2.ran_function_definition_event_trigger.ran_call_process_types_list.size(), 12U);

  ASSERT_TRUE(subscribe_e2(51, message_trigger(), action_of(1, {param::rrc_message})));
  ASSERT_TRUE(seams::armed(seams::seam_id::msg_copy));
  EXPECT_EQ(core->counters().nof_subscriptions, 1U);

  unsubscribe_e2(51);
  EXPECT_EQ(core->counters().nof_subscriptions, 0U);
  EXPECT_FALSE(seams::armed(seams::seam_id::msg_copy));
  client.tx_pdus.clear();
  auto copy = rrc_setup_request_copy();
  seams::emit(*copy);
  settle();
  EXPECT_TRUE(e2_indications().empty());
}

// QUERY style 2, UE Information.

namespace {

/// Query header format 1 of a style, naming the UEs of the given RAN UE IDs with filter IDs 1, 2 and on.
std::vector<uint8_t> query_header_of(int64_t style, std::initializer_list<uint64_t> ran_ue_ids = {})
{
  e2sm_rc_query_hdr_s header;
  auto&               format1 = header.ric_query_hdr_formats.query_hdr_format1();
  format1.ric_style_type      = style;
  uint32_t filter             = 1;
  for (const uint64_t id : ran_ue_ids) {
    format1.associated_ue_info_present = true;
    associated_ue_info_item_s item;
    item.ue_filt_id = filter++;
    auto& gnb       = item.ue_type.set_ue_type_choice_individual().ue_id.set_gnb_ue_id();
    gnb.guami.amf_region_id.from_number(0);
    gnb.ran_ue_id_present = true;
    gnb.ran_ue_id.from_number(id);
    format1.associated_ue_info.associated_ue_info_list.push_back(item);
  }
  return pack_e2sm(header);
}

/// Query definition format 1 that asks for the given RAN parameters.
std::vector<uint8_t> query_definition_of(std::initializer_list<uint64_t> params)
{
  e2sm_rc_query_definition_s definition;
  for (const uint64_t id : params) {
    e2sm_rc_query_definition_format1_item_s item;
    item.ran_param_id = id;
    definition.ric_query_definition_formats.query_request_format1().ran_p_list.push_back(item);
  }
  return pack_e2sm(definition);
}

/// Announces a UE of the CU-CP through seam ue.identity.
void announce_ue(uint64_t index, uint16_t crnti)
{
  seams::ue_identity_record identity{};
  identity.source = seams::ue_identity_record::source_cu_cp;
  identity.event  = seams::ue_identity_record::event_add;
  identity.valid  = seams::ue_identity_record::valid_cu_cp_ue_index | seams::ue_identity_record::valid_crnti |
                   seams::ue_identity_record::valid_plmn | seams::ue_identity_record::valid_nci;
  identity.cu_cp_ue_index = index;
  identity.crnti          = crnti;
  identity.plmn_bcd       = 0x00f110;
  identity.nci            = 0x19b0;
  OCUDU_SEAM(ue_identity, seams::emit(identity));
}

} // namespace

TEST_F(rc_report_function_core_test, the_core_advertises_the_ue_information_query)
{
  EXPECT_EQ(core->definition().query_styles, (std::vector<uint16_t>{2}));
  const auto from_e2 = e2_definition();
  ASSERT_TRUE(from_e2.ran_function_definition_query.is_present());
  const auto& styles = from_e2.ran_function_definition_query->ric_query_style_list;
  ASSERT_EQ(styles.size(), 1U);
  EXPECT_EQ(styles[0].ric_query_style_type, 2);
  EXPECT_EQ(styles[0].ric_query_style_name.to_string(), "UE Information");
  EXPECT_EQ(styles[0].ric_query_hdr_format_type, 1);
  EXPECT_EQ(styles[0].ric_query_definition_format_type, 1);
  EXPECT_EQ(styles[0].ric_query_outcome_format_type, 2);
  std::vector<uint64_t> params;
  for (const auto& item : styles[0].ran_query_params_list) {
    params.push_back(item.ran_param_id);
  }
  EXPECT_EQ(params, (std::vector<uint64_t>{1, 3, 6}));
}

TEST_F(rc_report_function_core_test, a_ue_information_query_answers_with_the_ues_of_the_cu_cp)
{
  announce_ue(21, 0x4611);
  announce_ue(22, 0x4612);
  settle();

  const auto ask = [this](const std::vector<uint8_t>& header, const std::vector<uint8_t>& definition) {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_QUERY);
    ric_query_request_s& req             = msg.pdu.init_msg().value.ric_query_request();
    req->ric_request_id.ric_requestor_id = 9;
    req->ran_function_id                 = rc_function_id;
    req->ric_query_hdr                   = byte_buffer::create(header).value();
    req->ric_query_definition            = byte_buffer::create(definition).value();
    client.tx_pdus.clear();
    rx(msg);
    EXPECT_TRUE(wait_for([this]() { return not client.tx_pdus.empty(); }));
    return client.tx_pdus.empty() ? e2_message{} : client.tx_pdus.back();
  };

  // Every UE, with the RAN parameters that the definition names.
  e2_message answer = ask(query_header_of(2), query_definition_of({1, 3, 6}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  const ric_query_resp_s& resp = answer.pdu.successful_outcome().value.ric_query_resp();
  EXPECT_EQ(resp->ric_request_id.ric_requestor_id, 9U);
  EXPECT_EQ(resp->ran_function_id, rc_function_id);
  auto outcome = unpack_e2sm<e2sm_rc_query_outcome_s>(to_octets(resp->ric_query_outcome));
  ASSERT_EQ(outcome.ric_query_outcome_formats.type().value,
            e2sm_rc_query_outcome_s::ric_query_outcome_formats_c_::types_opts::query_outcome_format2);
  const auto& ues = outcome.ric_query_outcome_formats.query_outcome_format2().ue_info_list;
  ASSERT_EQ(ues.size(), 2U);
  for (unsigned i = 0; i != 2; ++i) {
    EXPECT_EQ(ues[i].ue_id.gnb_ue_id().ran_ue_id.to_number(), 21U + i);
    EXPECT_FALSE(ues[i].ue_filt_id_present);
    std::set<uint64_t> params;
    for (const auto& item : ues[i].ran_p_list) {
      params.insert(item.ran_param_id);
      if (item.ran_param_id == 1) {
        // The current UE ID is the UE ID of the item.
        EXPECT_EQ(to_octets(item.ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_oct_s()),
                  pack_e2sm(ues[i].ue_id));
      }
      if (item.ran_param_id == 6) {
        const auto cgi = unpack_e2sm<cgi_c>(
            to_octets(item.ran_param_value_type.ran_p_choice_elem_false().ran_param_value.value_oct_s()));
        EXPECT_EQ(cgi.nr_cgi().nr_cell_id.to_number(), 0x19b0U);
      }
    }
    // No procedure told the RRC state of the UEs: the parameter is left out.
    EXPECT_EQ(params, (std::set<uint64_t>{1, 6}));
  }

  // One UE, named by its RAN UE ID: the item carries the UE filter ID of the header.
  answer = ask(query_header_of(2, {22}), query_definition_of({1}));
  ASSERT_EQ(answer.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);
  outcome = unpack_e2sm<e2sm_rc_query_outcome_s>(
      to_octets(answer.pdu.successful_outcome().value.ric_query_resp()->ric_query_outcome));
  const auto& one = outcome.ric_query_outcome_formats.query_outcome_format2().ue_info_list;
  ASSERT_EQ(one.size(), 1U);
  EXPECT_EQ(one[0].ue_id.gnb_ue_id().ran_ue_id.to_number(), 22U);
  ASSERT_TRUE(one[0].ue_filt_id_present);
  EXPECT_EQ(one[0].ue_filt_id, 1U);
}

TEST_F(rc_report_function_core_test, ue_information_queries_that_cannot_be_answered_are_refused)
{
  announce_ue(31, 0x4621);
  settle();

  const auto refused_with = [this](const std::vector<uint8_t>& header, const std::vector<uint8_t>& definition) {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_QUERY);
    ric_query_request_s& req             = msg.pdu.init_msg().value.ric_query_request();
    req->ric_request_id.ric_requestor_id = 10;
    req->ran_function_id                 = rc_function_id;
    req->ric_query_hdr                   = byte_buffer::create(header).value();
    req->ric_query_definition            = byte_buffer::create(definition).value();
    client.tx_pdus.clear();
    rx(msg);
    EXPECT_TRUE(wait_for([this]() { return not client.tx_pdus.empty(); }));
    if (client.tx_pdus.empty() or
        client.tx_pdus.back().pdu.type().value != e2ap_pdu_c::types_opts::unsuccessful_outcome) {
      ADD_FAILURE() << "the query is not refused";
      return cause_ric_request_e::nulltype;
    }
    const ric_query_fail_s& fail = client.tx_pdus.back().pdu.unsuccessful_outcome().value.ric_query_fail();
    EXPECT_EQ(fail->ric_request_id.ric_requestor_id, 10U);
    EXPECT_EQ(fail->cause.type().value, cause_c::types_opts::ric_request);
    return fail->cause.ric_request().value;
  };

  // A UE that the CU-CP does not know.
  EXPECT_EQ(refused_with(query_header_of(2, {31, 77}), query_definition_of({1})),
            cause_ric_request_e::requested_info_unavailable);
  // A style that the CU-CP does not serve: style 1, E2 Node Information, is served by the DU.
  EXPECT_EQ(refused_with(query_header_of(1), query_definition_of({1})), cause_ric_request_e::action_not_supported);
  // A RAN parameter that the style does not serve.
  EXPECT_EQ(refused_with(query_header_of(2), query_definition_of({202})), cause_ric_request_e::invalid_info_request);
  // A header or a definition that does not decode.
  EXPECT_EQ(refused_with({0xff}, query_definition_of({1})), cause_ric_request_e::invalid_info_request);
  EXPECT_EQ(refused_with(query_header_of(2), {}), cause_ric_request_e::invalid_info_request);
}
