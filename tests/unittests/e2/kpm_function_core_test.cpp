// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of the KPM core: E2SM-KPM served to a scripted RIC over E2 and to a dApp over E3 from one collection.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "lib/ran_functions/core/octet_pair.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "ocudu/cu_cp/cu_cp_metrics_notifier.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/f1u/cu_up/f1u_bearer.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include "fmt/format.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace ocudu::dapp::e3;
using namespace asn1::e2ap;
using namespace asn1::e2sm;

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

/// Destination of E3 indications that keeps them.
class collecting_e3_sink final : public e3_indication_sink
{
public:
  struct item {
    uint16_t                       telemetry_id;
    std::vector<uint8_t>           payload;
    std::optional<e3ap_radio_time> radio_time;
  };

  bool ready() const noexcept override { return true; }
  bool send(const e3_indication& indication) noexcept override
  {
    items.push_back(
        {indication.telemetry_id, {indication.payload.begin(), indication.payload.end()}, indication.radio_time});
    return true;
  }
  void count_filtered() noexcept override {}
  void count_dropped() noexcept override { ++dropped; }

  std::vector<item> items;
  unsigned          dropped = 0;
};

template <class T>
std::vector<uint8_t> pack_e2sm(const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  EXPECT_EQ(asn1::pack(bref, value), asn1::OCUDUASN_SUCCESS);
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

template <class Octets>
std::vector<uint8_t> to_octets(const Octets& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Encoded event trigger definition of format 1 with the given report period.
std::vector<uint8_t> trigger_of(uint32_t period_ms)
{
  e2sm_kpm_event_trigger_definition_s trigger;
  trigger.event_definition_formats.set_event_definition_format1().report_period = period_ms;
  return pack_e2sm(trigger);
}

/// Encoded action definition of REPORT style 1 for the given node-level measurements.
std::vector<uint8_t> style1_action(const std::vector<std::string>& names, uint32_t granularity_ms = 100)
{
  e2sm_kpm_action_definition_s action;
  action.ric_style_type          = 1;
  auto& format1                  = action.action_definition_formats.set_action_definition_format1();
  format1.cell_global_id_present = false;
  format1.granul_period          = granularity_ms;
  for (const std::string& name : names) {
    meas_info_item_s item;
    item.meas_type.set_meas_name().from_string(name);
    label_info_item_s label{};
    label.meas_label.no_label_present = true;
    label.meas_label.no_label         = meas_label_s::no_label_opts::true_value;
    item.label_info_list.push_back(label);
    format1.meas_info_list.push_back(item);
  }
  return pack_e2sm(action);
}

} // namespace

/// \brief The KPM core over a scripted measurement provider, served by a DU E2 agent and by the E3 adapter.
///
/// The core, the E2 agent and the timers share one manual executor, so that a tick of the test is a millisecond of
/// the core.
class kpm_function_core_test : public ::testing::Test
{
protected:
  static constexpr uint16_t ran_function_id = 2;

  void SetUp() override
  {
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::warning);
    ocudulog::init();
    factory = timer_factory{timers, task_worker};
    core    = create_kpm_function_core(provider, kpm_function_core_config{factory, plane});
    e3      = create_e3_core_function(
        {.ran_function_id = e3sm_kpm_ran_function_id, .ran_function_name = e3sm_kpm_ran_function_name, .core = core});

    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.gnb_id           = {411, 22};
    cfg.plmn             = "00101";
    cfg.gnb_du_id        = static_cast<gnb_du_id_t>(5);
    cfg.e2sm_kpm_enabled = false;
    auto collector       = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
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
    setup_request             = client.tx_pdus.back();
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

  void TearDown() override
  {
    e2agent.reset();
    ocudulog::flush();
  }

  void rx(const e2_message& msg)
  {
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
  }

  /// Advances the time by the given number of milliseconds.
  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      task_worker.run_pending_tasks();
    }
  }

  /// Subscribes over E2 and returns true if the RIC got a RIC Subscription Response.
  bool subscribe_e2(uint32_t                    requestor_id,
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
    req->ric_sub_details.ric_event_trigger_definition = byte_buffer::create(trigger).value();
    req->ric_sub_details.ric_action_to_be_setup_list.resize(1);
    auto& item                 = req->ric_sub_details.ric_action_to_be_setup_list[0]->ric_action_to_be_setup_item();
    item.ric_action_id         = 3;
    item.ric_action_type       = type;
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
    req->ran_function_id                 = ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    rx(msg);
    client.tx_pdus.clear();
  }

  e3_subscription_admission subscribe_e3(const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e3ap_subscription_request request;
    request.ran_function_identifier = e3sm_kpm_ran_function_id;
    request.telemetry_identifiers   = {1};
    EXPECT_TRUE(pack_octet_pair(request.subscription_data, trigger, action));
    return e3->admit(e3_context, request);
  }

  /// Indications that the RIC holds, as pairs of header and message octets.
  std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> e2_indications() const
  {
    std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> result;
    for (const e2_message& msg : client.tx_pdus) {
      const ric_ind_s& indication = msg.pdu.init_msg().value.ric_ind();
      result.emplace_back(to_octets(indication->ric_ind_hdr), to_octets(indication->ric_ind_msg));
    }
    return result;
  }

  timer_manager                                timers;
  manual_task_worker                           task_worker{256};
  timer_factory                                factory;
  dummy_e2sm_kpm_du_meas_provider              provider;
  std::shared_ptr<llc::scripted_control_plane> plane = std::make_shared<llc::scripted_control_plane>();
  std::shared_ptr<kpm_function_core>           core;
  std::shared_ptr<e3_ran_function>             e3;
  e3_subscription_context                      e3_context;
  e2ap_config                                  cfg;
  recording_e2_connection_client               client;
  dummy_e2_du_metrics                          du_metrics;
  dummy_f1ap_ue_id_translator                  f1ap_ue_id_mapper;
  dummy_du_configurator                        du_configurator;
  std::unique_ptr<e2_agent>                    e2agent;
  e2_message                                   setup_request;
};

TEST_F(kpm_function_core_test, e2_and_e3_advertise_the_same_function)
{
  const function_definition& definition = core->definition();
  EXPECT_EQ(definition.short_name, "ORAN-E2SM-KPM");
  EXPECT_EQ(definition.oid, "1.3.6.1.4.1.53148.1.2.2.2");
  EXPECT_EQ(definition.report_styles, (std::vector<uint16_t>{1, 2, 3, 4, 5}));
  EXPECT_TRUE(definition.control_styles.empty());

  // E2: the RAN function item of the E2 Setup Request.
  const auto& functions = setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added;
  ASSERT_EQ(functions.size(), 1U);
  const ran_function_item_s& item = functions[0].value().ran_function_item();
  EXPECT_EQ(item.ran_function_id, ran_function_id);
  EXPECT_EQ(item.ran_function_o_id.to_string(), definition.oid);
  EXPECT_EQ(to_octets(item.ran_function_definition), definition.encoded);
  // The definition is an E2SM-KPM RAN function description with the name of the service model.
  e2sm_kpm_ra_nfunction_description_s description;
  asn1::cbit_ref                      bref(item.ran_function_definition);
  ASSERT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  EXPECT_EQ(description.ran_function_name.ran_function_short_name.to_string(), "ORAN-E2SM-KPM");
  EXPECT_EQ(description.ric_report_style_list.size(), 5U);

  // E3: the function entry of the setup response carries the same octets, the O-RAN object identifier and version.
  const e3ap_ran_function_definition& entry = e3->definition();
  EXPECT_EQ(entry.ran_function_identifier, 14U);
  EXPECT_EQ(entry.ran_function_name, "E3SM-KPM");
  EXPECT_EQ(entry.ran_function_version, "07.00");
  EXPECT_EQ(entry.ran_function_oid, (std::vector<uint32_t>{1, 3, 6, 1, 4, 1, 53148, 1, 2, 2, 2}));
  EXPECT_EQ(entry.ran_function_data, definition.encoded);
  EXPECT_EQ(entry.telemetry_identifiers, (std::vector<uint16_t>{1, 2, 3, 4, 5}));
  EXPECT_TRUE(entry.control_identifiers.empty());
}

/// The parity of the two interfaces: one collection per report period, and the octets that the xApp receives in the
/// RIC Indication are the octets that the dApp receives in protocolData.
TEST_F(kpm_function_core_test, the_same_subscription_over_e2_and_e3_is_one_collection_and_the_same_octets)
{
  const std::vector<uint8_t> trigger = trigger_of(20);
  const std::vector<uint8_t> action  = style1_action({"DRB.UEThpUl", "DRB.RlcSduDelayDl"});
  plane->cells[0].start_slot(4000);

  ASSERT_TRUE(subscribe_e2(11, trigger, action));
  auto dapp = subscribe_e3(trigger, action);
  ASSERT_NE(dapp.subscription, nullptr) << dapp.detail;
  EXPECT_EQ(dapp.subscription->granted_interval(), std::chrono::microseconds(20000));
  EXPECT_EQ(core->stats().nof_streams, 1U);
  EXPECT_EQ(core->stats().nof_subscriptions, 2U);

  collecting_e3_sink sink;
  for (unsigned period = 0; period != 5; ++period) {
    provider.push_measurements_int({1}, {1}, {100 + period});
    provider.push_measurements_float({1}, {1}, {0.5f * static_cast<float>(period + 1)});
    plane->cells[0].start_slot(4000 + 40 * (period + 1));
    tick(20);
    dapp.subscription->drain(sink);
  }
  const auto from_e2 = e2_indications();
  ASSERT_EQ(from_e2.size(), 5U);
  ASSERT_EQ(sink.items.size(), 5U);
  EXPECT_EQ(sink.dropped, 0U);
  // One collection per report period served both subscribers.
  EXPECT_EQ(core->stats().nof_collections, 5U);
  EXPECT_EQ(core->stats().nof_indications, 10U);

  for (unsigned period = 0; period != 5; ++period) {
    std::vector<uint8_t> header;
    std::vector<uint8_t> message;
    ASSERT_TRUE(unpack_octet_pair(header, message, sink.items[period].payload));
    EXPECT_EQ(header, from_e2[period].first) << "report " << period;
    EXPECT_EQ(message, from_e2[period].second) << "report " << period;
    EXPECT_EQ(sink.items[period].telemetry_id, 1U);

    // The octets are an E2SM-KPM indication message of format 1 with the measurements of the period.
    e2sm_kpm_ind_msg_s decoded;
    auto               buffer = byte_buffer::create(message).value();
    asn1::cbit_ref     bref(buffer);
    ASSERT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
    const auto& format1 = decoded.ind_msg_formats.ind_msg_format1();
    ASSERT_EQ(format1.meas_data.size(), 1U);
    ASSERT_EQ(format1.meas_data[0].meas_record.size(), 2U);
    EXPECT_EQ(format1.meas_data[0].meas_record[0].integer(), 100 + period);
    EXPECT_EQ(format1.meas_data[0].meas_record[1].real().value, 0.5f * static_cast<float>(period + 1));
    EXPECT_EQ(format1.granul_period, 100U);

    e2sm_kpm_ind_hdr_s decoded_header;
    auto               header_buffer = byte_buffer::create(header).value();
    asn1::cbit_ref     header_bref(header_buffer);
    ASSERT_EQ(asn1::unpack(decoded_header, header_bref), asn1::OCUDUASN_SUCCESS);

    // The E3 indication states the slot that the scheduler was at when the report was made.
    ASSERT_TRUE(sink.items[period].radio_time.has_value());
    const uint64_t index = 4000 + 40 * (period + 1);
    EXPECT_EQ(sink.items[period].radio_time->frame, (index / 20) % 1024);
    EXPECT_EQ(sink.items[period].radio_time->slot, index % 20);
    EXPECT_EQ(sink.items[period].radio_time->slots_per_frame, 20U);
    EXPECT_TRUE(sink.items[period].radio_time->utc_ns.has_value());
  }

  // The octets are those that the collector of the E2 agent yields for the same action and the same measurements.
  e2sm_kpm_asn1_packer reference_packer(provider);
  e2sm_kpm_impl        reference(ocudulog::fetch_basic_logger("TEST"), reference_packer, provider);
  auto                 collector = reference.get_e2sm_report_service(byte_buffer::create(action).value());
  ASSERT_NE(collector, nullptr);
  provider.push_measurements_int({1}, {1}, {104});
  provider.push_measurements_float({1}, {1}, {2.5f});
  collector->collect_measurements();
  ASSERT_TRUE(collector->is_ind_msg_ready());
  EXPECT_EQ(to_octets(collector->get_indication_message()), from_e2[4].second);

  // The E3 subscriber leaves: the stream goes on for the xApp. Then the xApp leaves and the stream goes.
  dapp.subscription.reset();
  EXPECT_EQ(core->stats().nof_streams, 1U);
  client.tx_pdus.clear();
  tick(20);
  EXPECT_EQ(client.tx_pdus.size(), 1U);
  unsubscribe_e2(11);
  EXPECT_EQ(core->stats().nof_streams, 0U);
  const uint64_t collections = core->stats().nof_collections;
  tick(60);
  EXPECT_TRUE(client.tx_pdus.empty());
  EXPECT_EQ(core->stats().nof_collections, collections);
}

TEST_F(kpm_function_core_test, subscriptions_that_differ_are_separate_streams)
{
  auto first  = subscribe_e3(trigger_of(20), style1_action({"DRB.UEThpUl"}));
  auto same   = subscribe_e3(trigger_of(20), style1_action({"DRB.UEThpUl"}));
  auto slower = subscribe_e3(trigger_of(40), style1_action({"DRB.UEThpUl"}));
  auto other  = subscribe_e3(trigger_of(20), style1_action({"DRB.RlcSduDelayDl"}));
  ASSERT_NE(first.subscription, nullptr);
  ASSERT_NE(same.subscription, nullptr);
  ASSERT_NE(slower.subscription, nullptr);
  ASSERT_NE(other.subscription, nullptr);
  EXPECT_EQ(core->stats().nof_streams, 3U);
  EXPECT_EQ(core->stats().nof_subscriptions, 4U);

  tick(40);
  // Streams of 20 ms: two reports each. Stream of 40 ms: one.
  EXPECT_EQ(core->stats().nof_collections, 5U);
  collecting_e3_sink a;
  collecting_e3_sink b;
  collecting_e3_sink c;
  first.subscription->drain(a);
  same.subscription->drain(b);
  slower.subscription->drain(c);
  ASSERT_EQ(a.items.size(), 2U);
  ASSERT_EQ(b.items.size(), 2U);
  EXPECT_EQ(c.items.size(), 1U);
  EXPECT_EQ(a.items[0].payload, b.items[0].payload);
  EXPECT_EQ(a.items[1].payload, b.items[1].payload);
}

TEST_F(kpm_function_core_test, requests_that_cannot_be_served_are_refused_on_both_interfaces)
{
  const std::vector<uint8_t> trigger = trigger_of(20);
  // A measurement that the provider does not serve.
  EXPECT_FALSE(subscribe_e2(21, trigger, style1_action({"test"})));
  auto refused = subscribe_e3(trigger, style1_action({"test"}));
  EXPECT_EQ(refused.subscription, nullptr);
  EXPECT_EQ(refused.cause, e3ap_cause::invalid_request);
  EXPECT_FALSE(refused.detail.empty());

  // Octets that are no action definition, and octets that are no event trigger definition.
  EXPECT_FALSE(subscribe_e2(22, trigger, {0xff, 0xff, 0xff}));
  EXPECT_EQ(subscribe_e3(trigger, {0xff, 0xff, 0xff}).subscription, nullptr);
  EXPECT_FALSE(subscribe_e2(23, {0xff}, style1_action({"DRB.UEThpUl"})));
  EXPECT_EQ(subscribe_e3({0xff}, style1_action({"DRB.UEThpUl"})).subscription, nullptr);

  // E2SM-KPM has REPORT services only.
  EXPECT_FALSE(subscribe_e2(24, trigger, style1_action({"DRB.UEThpUl"}), ric_action_type_e::insert));
  EXPECT_FALSE(subscribe_e2(25, trigger, style1_action({"DRB.UEThpUl"}), ric_action_type_e::policy));

  // Over E3: the telemetry identifier is the style of the action, the period is that of the event trigger, and
  // there is no slot grid.
  e3ap_subscription_request request;
  request.telemetry_identifiers = {2};
  ASSERT_TRUE(pack_octet_pair(request.subscription_data, trigger, style1_action({"DRB.UEThpUl"})));
  EXPECT_EQ(e3->admit(e3_context, request).subscription, nullptr);
  request.telemetry_identifiers = {1};
  request.periodicity           = std::chrono::microseconds(5000);
  EXPECT_EQ(e3->admit(e3_context, request).subscription, nullptr);
  request.periodicity.reset();
  request.time_alignment = e3ap_time_alignment{20, 0, std::nullopt};
  EXPECT_EQ(e3->admit(e3_context, request).subscription, nullptr);
  request.time_alignment.reset();
  EXPECT_NE(e3->admit(e3_context, request).subscription, nullptr);

  EXPECT_EQ(core->stats().nof_streams, 0U);
  EXPECT_EQ(core->stats().nof_subscriptions, 0U);
}

TEST_F(kpm_function_core_test, the_core_of_a_du_serves_its_provider_and_states_no_slot_without_a_slot_clock)
{
  auto du_core = create_du_kpm_function_core(kpm_function_core_config{factory, nullptr});
  du_core->set_ue_id_translator(&f1ap_ue_id_mapper);
  auto function = create_e3_core_function({.ran_function_id = 14, .ran_function_name = "E3SM-KPM", .core = du_core});
  ASSERT_NE(function, nullptr);
  EXPECT_EQ(function->definition().telemetry_identifiers, (std::vector<uint16_t>{1, 2, 3, 4, 5}));

  // The metrics of the scheduler reach the provider through the entry of the core.
  scheduler_cell_metrics metrics;
  metrics.nof_prbs     = 52;
  metrics.nof_dl_slots = 10;
  metrics.nof_ul_slots = 10;
  du_core->metrics_notifier().report_metrics(metrics);

  e3ap_subscription_request request;
  request.telemetry_identifiers = {1};
  ASSERT_TRUE(pack_octet_pair(request.subscription_data, trigger_of(10), style1_action({"RRU.PrbAvailDl"})));
  auto admitted = function->admit(e3_context, request);
  ASSERT_NE(admitted.subscription, nullptr) << admitted.detail;
  tick(30);
  collecting_e3_sink sink;
  admitted.subscription->drain(sink);
  EXPECT_EQ(du_core->stats().nof_collections, 3U);
  ASSERT_EQ(sink.items.size() + du_core->stats().nof_empty_collections, 3U);
  for (const auto& item : sink.items) {
    // Without a slot control plane a report has no slot.
    EXPECT_FALSE(item.radio_time.has_value());
    std::vector<uint8_t> header;
    std::vector<uint8_t> message;
    ASSERT_TRUE(unpack_octet_pair(header, message, item.payload));
    e2sm_kpm_ind_msg_s decoded;
    auto               buffer = byte_buffer::create(message).value();
    asn1::cbit_ref     bref(buffer);
    ASSERT_EQ(asn1::unpack(decoded, bref), asn1::OCUDUASN_SUCCESS);
  }
  admitted.subscription.reset();
  du_core->set_ue_id_translator(nullptr);
}

TEST_F(kpm_function_core_test, a_du_without_rlc_metrics_does_not_offer_the_drb_measurements_made_from_them)
{
  for (bool rlc_metrics : {false, true}) {
    kpm_function_core_config config{factory, nullptr};
    config.rlc_metrics = rlc_metrics;
    auto du_core       = create_du_kpm_function_core(std::move(config));
    du_core->set_ue_id_translator(&f1ap_ue_id_mapper);
    auto function = create_e3_core_function({.ran_function_id = 14, .ran_function_name = "E3SM-KPM", .core = du_core});
    ASSERT_NE(function, nullptr);

    for (const char* name : {"DRB.RlcSduDelayDl",
                             "DRB.RlcDelayUl",
                             "DRB.RlcPacketDropRateDl",
                             "DRB.RlcSduTransmittedVolumeDL",
                             "DRB.RlcSduTransmittedVolumeUL"}) {
      SCOPED_TRACE(fmt::format("{} with RLC metrics {}", name, rlc_metrics ? "on" : "off"));
      e3ap_subscription_request request;
      request.telemetry_identifiers = {1};
      ASSERT_TRUE(pack_octet_pair(request.subscription_data, trigger_of(10), style1_action({name})));
      // Without the RLC metrics the measurement is refused instead of reported as zero.
      EXPECT_EQ(function->admit(e3_context, request).subscription != nullptr, rlc_metrics);
    }
    // The measurements of the scheduler do not depend on the RLC metrics.
    e3ap_subscription_request request;
    request.telemetry_identifiers = {1};
    ASSERT_TRUE(pack_octet_pair(request.subscription_data, trigger_of(10), style1_action({"RRU.PrbAvailDl"})));
    EXPECT_NE(function->admit(e3_context, request).subscription, nullptr);
    du_core->set_ue_id_translator(nullptr);
  }
}

// A DU that runs with its CU-UP offers the PDCP measurements. The PDCP seams are armed while a stream measures
// them; every way a subscription ends (removal by the E2 agent on Delete, Modification, Delete Required or Reset, or
// by E3) and the end of the core release them.
TEST_F(kpm_function_core_test, the_pdcp_seams_are_armed_while_a_stream_measures_them)
{
  auto worker = std::make_shared<seams::seam_drain_worker>();
  for (bool core_ends_first : {false, true}) {
    kpm_function_core_config config{factory, nullptr};
    config.pdcp_seams = worker;
    auto du_core      = create_du_kpm_function_core(std::move(config));
    du_core->set_ue_id_translator(&f1ap_ue_id_mapper);
    auto function = create_e3_core_function({.ran_function_id = 14, .ran_function_name = "E3SM-KPM", .core = du_core});
    ASSERT_NE(function, nullptr);
    EXPECT_TRUE(seams::armed(seams::seam_id::bearer_identity));
    EXPECT_FALSE(seams::armed(seams::seam_id::pdcp_dl));

    e3ap_subscription_request request;
    request.telemetry_identifiers = {1};
    ASSERT_TRUE(pack_octet_pair(request.subscription_data, trigger_of(10), style1_action({"DRB.PdcpSduVolumeDL"})));
    auto admitted = function->admit(e3_context, request);
    ASSERT_NE(admitted.subscription, nullptr) << admitted.detail;
    EXPECT_TRUE(seams::armed(seams::seam_id::pdcp_dl));
    EXPECT_TRUE(seams::armed(seams::seam_id::pdcp_ul));
    tick(30);
    EXPECT_EQ(du_core->stats().nof_collections, 3U);

    if (core_ends_first) {
      function.reset();
      du_core->set_ue_id_translator(nullptr);
      du_core.reset();
      EXPECT_FALSE(seams::armed(seams::seam_id::pdcp_dl));
      EXPECT_FALSE(seams::armed(seams::seam_id::bearer_identity));
      admitted.subscription.reset();
    } else {
      admitted.subscription.reset();
      EXPECT_FALSE(seams::armed(seams::seam_id::pdcp_dl));
      EXPECT_FALSE(seams::armed(seams::seam_id::pdcp_ul));
      du_core->set_ue_id_translator(nullptr);
    }
  }
}

TEST_F(kpm_function_core_test, a_report_period_beyond_an_hour_is_served_as_an_hour)
{
  struct null_sink final : public report_sink {
    void on_report(const report& indication) noexcept override { static_cast<void>(indication); }
  } sink;
  const std::vector<uint8_t> trigger = trigger_of(4'000'000);
  const std::vector<uint8_t> action  = style1_action({"DRB.UEThpUl"});
  subscription_request       request;
  request.event_trigger     = trigger;
  request.action_definition = action;
  admission admitted        = core->subscribe(request, sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  ASSERT_TRUE(admitted.admitted->period().has_value());
  EXPECT_EQ(*admitted.admitted->period(), std::chrono::hours(1));
  EXPECT_EQ(admitted.admitted->style(), 1U);
}

TEST_F(kpm_function_core_test, the_core_checks_a_trigger_alone_and_refuses_a_slot_grid_or_a_missing_action)
{
  struct null_sink final : public report_sink {
    void on_report(const report& indication) noexcept override { static_cast<void>(indication); }
  } sink;
  const std::vector<uint8_t> trigger = trigger_of(20);
  subscription_request       request;
  request.event_trigger = trigger;
  std::string detail;
  // A trigger without action is checked alone.
  EXPECT_EQ(core->check(request, &detail), refusal::none) << detail;
  // It cannot be subscribed to.
  admission admitted = core->subscribe(request, sink);
  EXPECT_EQ(admitted.admitted, nullptr);
  EXPECT_EQ(admitted.cause, refusal::action_not_supported);
  EXPECT_EQ(admitted.detail, "the subscription has no action definition");

  // E2SM-KPM reports at its report period: a slot grid is refused.
  const std::vector<uint8_t> action = style1_action({"DRB.UEThpUl"});
  request.action_definition         = action;
  request.alignment                 = slot_alignment{};
  EXPECT_EQ(core->check(request, &detail), refusal::invalid_request);
  EXPECT_NE(detail.find("slot grid"), std::string::npos) << detail;
  EXPECT_EQ(core->stats().nof_streams, 0U);
}

TEST_F(kpm_function_core_test, the_cores_of_a_cu_cp_and_a_cu_up_serve_the_measurements_of_their_node)
{
  auto cu_cp = create_cu_cp_kpm_function_core(kpm_function_core_config{factory, nullptr});
  auto cu_up = create_cu_up_kpm_function_core(kpm_function_core_config{factory, nullptr});
  ASSERT_NE(cu_cp, nullptr);
  ASSERT_NE(cu_up, nullptr);
  EXPECT_EQ(cu_cp->definition().short_name, core->definition().short_name);

  const auto admits = [this](const std::shared_ptr<cu_kpm_function_core>& cu, const char* name) {
    auto function = create_e3_core_function({.ran_function_id = 14, .ran_function_name = "E3SM-KPM", .core = cu});
    e3ap_subscription_request request;
    request.telemetry_identifiers = {1};
    EXPECT_TRUE(pack_octet_pair(request.subscription_data, trigger_of(10), style1_action({name})));
    return function->admit(e3_context, request).subscription != nullptr;
  };
  EXPECT_TRUE(admits(cu_cp, "RRC.ConnEstabAtt"));
  EXPECT_FALSE(admits(cu_cp, "DRB.PdcpReordDelayUl"));
  EXPECT_TRUE(admits(cu_up, "DRB.PdcpReordDelayUl"));
  EXPECT_FALSE(admits(cu_up, "RRC.ConnEstabAtt"));

  // The metrics of the node reach the provider through the entry of the core, and the reports follow.
  struct counting_sink final : public report_sink {
    void on_report(const report& indication) noexcept override
    {
      static_cast<void>(indication);
      ++nof_reports;
    }
    unsigned nof_reports = 0;
  } sink;
  const std::vector<uint8_t> trigger = trigger_of(10);
  const std::vector<uint8_t> action  = style1_action({"RRC.ConnEstabAtt"});
  subscription_request       request;
  request.event_trigger     = trigger;
  request.action_definition = action;
  admission admitted        = cu_cp->subscribe(request, sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  cu_cp->metrics_notifier().report_metrics(cu_cp_metrics_report{});
  cu_up->metrics_notifier().report_metrics(pdcp_metrics_container{});
  cu_up->metrics_notifier().report_metrics(ocuup::f1u_metrics_container{});
  tick(30);
  EXPECT_EQ(cu_cp->stats().nof_collections, 3U);
  EXPECT_EQ(sink.nof_reports + cu_cp->stats().nof_empty_collections, 3U);
  EXPECT_EQ(cu_cp->counters().nof_subscriptions, 1U);
  admitted.admitted.reset();
  EXPECT_EQ(cu_cp->counters().nof_subscriptions, 0U);
}

/// Octets of a string of hexadecimal digits.
static std::vector<uint8_t> from_hex(std::string_view hex)
{
  std::vector<uint8_t> octets;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    octets.push_back(static_cast<uint8_t>(std::stoul(std::string(hex.substr(i, 2)), nullptr, 16)));
  }
  return octets;
}

/// A REPORT style 1 action that names every measurement that the CU-CP advertises is admitted. The octets are those
/// of the action that an xApp sent in the second interoperability round (1033 octets, 38 measurements without label,
/// granularity period 1000 ms, event trigger with a report period of 1000 ms), before the RIC truncated them.
TEST_F(kpm_function_core_test, the_cu_cp_admits_an_action_with_every_measurement_it_advertises)
{
  auto cu_cp = create_cu_cp_kpm_function_core(kpm_function_core_config{factory, nullptr});
  ASSERT_NE(cu_cp, nullptr);

  const std::vector<uint8_t> trigger = from_hex("0803e7");
  const std::vector<uint8_t> action =
      from_hex("00010100002501104d4d2e43686f457865496e747261537563630120000001604d4d2e436f6e666967496e74657252657143"
               "686f5565730120000001604d4d2e436f6e666967496e74726152657143686f5565730120000000f04d4d2e486f457865496e"
               "7465725265710120000001004d4d2e486f457865496e746572537563630120000000f04d4d2e486f457865496e7472615265"
               "710120000001004d4d2e486f457865496e747261537563630120000001004d4d2e486f50726570496e746572526571012000"
               "0001104d4d2e486f50726570496e746572537563630120000001004d4d2e486f50726570496e747261526571012000000110"
               "4d4d2e486f50726570496e747261537563630120000001304d4d2e486f526573416c6c6f496e746572526571012000000140"
               "4d4d2e486f526573416c6c6f496e746572537563630120000001a05041472e4469736361726465644e6272436e496e697469"
               "617465640120000001905041472e52656365697665644e6272436e496e697469617465640120000000f05252432e436f6e6e"
               "45737461624174740120000001505252432e436f6e6e45737461624661696c43617573650120000002305252432e436f6e6e"
               "45737461624661696c43617573652e4e6574776f726b52656a6563740120000001005252432e436f6e6e4573746162537563"
               "630120000000a05252432e436f6e6e4d61780120000000b05252432e436f6e6e4d65616e0120000001205252432e496e6163"
               "74697665436f6e6e4d61780120000001305252432e496e616374697665436f6e6e4d65616e0120000000d05252432e526545"
               "737461624174740120000001c05252432e5265457374616246616c6c6261636b546f53657475704174740120000001b05252"
               "432e5265457374616253756363576974685565436f6e746578740120000001e05252432e5265457374616253756363576974"
               "686f75745565436f6e746578740120000000c05252432e526573756d654174740120000001b05252432e526573756d654661"
               "6c6c6261636b546f53657475704174740120000002105252432e526573756d65466f6c6c6f77656462794e6574776f726b52"
               "656c656173650120000001d05252432e526573756d65466f6c6c6f776564627953757370656e73696f6e0120000000d05252"
               "432e526573756d65537563630120000001705252432e526573756d6553756363427946616c6c6261636b012000000150534d"
               "2e50445553657373696f6e53657475704661696c012000000140534d2e50445553657373696f6e5365747570526571012000"
               "000150534d2e50445553657373696f6e5365747570537563630120000001205545434e54582e436f6e6e4573746162417474"
               "0120000001305545434e54582e436f6e6e457374616253756363012000004003e7");
  ASSERT_EQ(action.size(), 1033U);

  subscription_request request;
  request.event_trigger     = trigger;
  request.action_definition = action;
  std::string detail;
  EXPECT_EQ(cu_cp->check(request, &detail), refusal::none) << detail;

  // The same measurements, as the node encodes them.
  e2sm_kpm_ra_nfunction_description_s description;
  const std::vector<uint8_t>          encoded = cu_cp->definition().encoded;
  ASSERT_FALSE(encoded.empty());
  {
    auto           buffer = byte_buffer::create(encoded).value();
    asn1::cbit_ref bref(buffer);
    ASSERT_EQ(asn1::unpack(description, bref), asn1::OCUDUASN_SUCCESS);
  }
  // A measurement advertised with bins is a distribution: its label names its first bin.
  e2sm_kpm_action_definition_s own;
  own.ric_style_type                                                          = 1;
  own.action_definition_formats.set_action_definition_format1().granul_period = 1000;
  for (const auto& style : description.ric_report_style_list) {
    if (style.ric_report_style_type != 1) {
      continue;
    }
    for (const auto& item : style.meas_info_action_list) {
      meas_info_item_s meas;
      meas.meas_type.set_meas_name().from_string(item.meas_name.to_string());
      label_info_item_s label{};
      if (item.bin_range_def.is_present()) {
        label.meas_label.dist_bin_x_present = true;
        label.meas_label.dist_bin_x         = 1;
      } else {
        label.meas_label.no_label_present = true;
        label.meas_label.no_label         = meas_label_s::no_label_opts::true_value;
      }
      meas.label_info_list.push_back(label);
      own.action_definition_formats.action_definition_format1().meas_info_list.push_back(meas);
    }
  }
  ASSERT_EQ(own.action_definition_formats.action_definition_format1().meas_info_list.size(), 48U);
  const std::vector<uint8_t> own_action = pack_e2sm(own);
  request.action_definition             = own_action;
  EXPECT_EQ(cu_cp->check(request, &detail), refusal::none) << detail;

  // The action is subscribed to as well.
  struct null_sink final : public report_sink {
    void on_report(const report& indication) noexcept override { static_cast<void>(indication); }
  } sink;
  request.action_definition = action;
  admission admitted        = cu_cp->subscribe(request, sink);
  EXPECT_NE(admitted.admitted, nullptr) << admitted.detail;
}

/// The RIC Subscription Request of the second interoperability round, as the CU-CP received it (1079 octets). The
/// subscription manager of the RIC copies an action definition into a buffer of 1024 octets: the octets of the 1033
/// that follow are not those that the xApp sent (octet 1024 reads 0x01, octets 1032 on read 0), so the last
/// measurement is named "UECNTX.ConnEstabSuc" and the granularity period is lost. The CU-CP refuses the action, as it
/// refuses any measurement that it does not offer, and logs the name at the debug level.
TEST_F(kpm_function_core_test, the_cu_cp_agent_refuses_the_action_definition_that_the_ric_truncated)
{
  constexpr uint16_t cu_cp_function_id = 2;
  e2agent.reset();
  auto cu_cp     = create_cu_cp_kpm_function_core(kpm_function_core_config{factory, nullptr});
  auto collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
  collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
  client.tx_pdus.clear();
  e2agent = create_e2_du_agent(cfg,
                               e2ap_dependencies{.e2_client                      = client,
                                                 .e2_metrics_var                 = &du_metrics,
                                                 .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                 .du_configurator                = &du_configurator,
                                                 .timers                         = factory,
                                                 .e2_exec                        = task_worker,
                                                 .node_component_config_provider = std::move(collector),
                                                 .logger                         = ocudulog::fetch_basic_logger("TEST"),
                                                 .function_cores                 = {{cu_cp_function_id, cu_cp}}});
  task_worker.run_pending_tasks();
  e2agent->start();
  task_worker.run_pending_tasks();
  ASSERT_FALSE(client.tx_pdus.empty());
  e2_message setup_response = generate_e2_setup_response(get_transaction_id(client.tx_pdus.back().pdu).value());
  setup_response.pdu.successful_outcome()
      .value.e2setup_resp()
      ->ran_functions_accepted[0]
      ->ran_function_id_item()
      .ran_function_id = cu_cp_function_id;
  rx(setup_response);
  ASSERT_TRUE(e2agent->is_ric_connected());
  client.tx_pdus.clear();

  const std::vector<uint8_t> octets =
      from_hex("0008408432000003001d000500007b000c000500020002001e00841b00030803e70000134084106001008409000101000025"
               "01104d4d2e43686f457865496e747261537563630120000001604d4d2e436f6e666967496e74657252657143686f55657301"
               "20000001604d4d2e436f6e666967496e74726152657143686f5565730120000000f04d4d2e486f457865496e746572526571"
               "0120000001004d4d2e486f457865496e746572537563630120000000f04d4d2e486f457865496e7472615265710120000001"
               "004d4d2e486f457865496e747261537563630120000001004d4d2e486f50726570496e7465725265710120000001104d4d2e"
               "486f50726570496e746572537563630120000001004d4d2e486f50726570496e7472615265710120000001104d4d2e486f50"
               "726570496e747261537563630120000001304d4d2e486f526573416c6c6f496e7465725265710120000001404d4d2e486f52"
               "6573416c6c6f496e746572537563630120000001a05041472e4469736361726465644e6272436e496e697469617465640120"
               "000001905041472e52656365697665644e6272436e496e697469617465640120000000f05252432e436f6e6e457374616241"
               "74740120000001505252432e436f6e6e45737461624661696c43617573650120000002305252432e436f6e6e457374616246"
               "61696c43617573652e4e6574776f726b52656a6563740120000001005252432e436f6e6e4573746162537563630120000000"
               "a05252432e436f6e6e4d61780120000000b05252432e436f6e6e4d65616e0120000001205252432e496e616374697665436f"
               "6e6e4d61780120000001305252432e496e616374697665436f6e6e4d65616e0120000000d05252432e526545737461624174"
               "740120000001c05252432e5265457374616246616c6c6261636b546f53657475704174740120000001b05252432e52654573"
               "74616253756363576974685565436f6e746578740120000001e05252432e5265457374616253756363576974686f75745565"
               "436f6e746578740120000000c05252432e526573756d654174740120000001b05252432e526573756d6546616c6c6261636b"
               "546f53657475704174740120000002105252432e526573756d65466f6c6c6f77656462794e6574776f726b52656c65617365"
               "0120000001d05252432e526573756d65466f6c6c6f776564627953757370656e73696f6e0120000000d05252432e52657375"
               "6d65537563630120000001705252432e526573756d6553756363427946616c6c6261636b012000000150534d2e5044555365"
               "7373696f6e53657475704661696c012000000140534d2e50445553657373696f6e5365747570526571012000000150534d2e"
               "50445553657373696f6e5365747570537563630120000001205545434e54582e436f6e6e4573746162417474012000000130"
               "5545434e54582e436f6e6e457374616253750163012000004003000000");
  ASSERT_EQ(octets.size(), 1079U);
  byte_buffer    buffer = byte_buffer::create(octets).value();
  asn1::cbit_ref bref(buffer);
  e2_message     request;
  ASSERT_EQ(asn1::unpack(request.pdu, bref), asn1::OCUDUASN_SUCCESS);
  ASSERT_EQ(request.pdu.init_msg().value.ric_sub_request()->ran_function_id, cu_cp_function_id);
  const auto& definition = request.pdu.init_msg()
                               .value.ric_sub_request()
                               ->ric_sub_details.ric_action_to_be_setup_list[0]
                               ->ric_action_to_be_setup_item()
                               .ric_action_definition;
  const std::vector<uint8_t> received(definition.begin(), definition.end());
  ASSERT_EQ(received.size(), 1033U);
  EXPECT_EQ(received[1024], 0x01);
  EXPECT_EQ(received[1032], 0x00);
  rx(request);
  ASSERT_EQ(client.tx_pdus.size(), 1U);
  ASSERT_EQ(client.tx_pdus[0].pdu.type().value, e2ap_pdu_c::types_opts::unsuccessful_outcome);
  EXPECT_EQ(client.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_sub_fail()->cause.ric_request().value,
            cause_ric_request_e::action_not_supported);
}

TEST_F(kpm_function_core_test, a_metrics_forwarder_keeps_its_core_alive_and_hands_it_the_metrics)
{
  auto                                du_core = create_du_kpm_function_core(kpm_function_core_config{factory, nullptr});
  std::weak_ptr<du_kpm_function_core> du_alive         = du_core;
  std::unique_ptr<e2_du_metrics_notifier> du_forwarder = make_kpm_metrics_forwarder(du_core);
  du_core.reset();
  EXPECT_FALSE(du_alive.expired());
  scheduler_cell_metrics metrics;
  metrics.nof_prbs = 52;
  du_forwarder->report_metrics(metrics);
  du_forwarder->report_metrics(rlc_metrics{});
  du_forwarder.reset();
  EXPECT_TRUE(du_alive.expired());

  auto cu_core = create_cu_up_kpm_function_core(kpm_function_core_config{factory, nullptr});
  std::weak_ptr<cu_kpm_function_core>     cu_alive     = cu_core;
  std::unique_ptr<e2_cu_metrics_notifier> cu_forwarder = make_kpm_metrics_forwarder(cu_core);
  cu_core.reset();
  EXPECT_FALSE(cu_alive.expired());
  cu_forwarder->report_metrics(cu_cp_metrics_report{});
  cu_forwarder->report_metrics(pdcp_metrics_container{});
  cu_forwarder->report_metrics(ocuup::f1u_metrics_container{});
  cu_forwarder.reset();
  EXPECT_TRUE(cu_alive.expired());
}

/// Measurement, not a check: the time of a report period of the core with a subscriber on E2, on E3 and on both.
/// Run with --gtest_also_run_disabled_tests --gtest_filter=*cost_of_a_report*.
TEST_F(kpm_function_core_test, DISABLED_cost_of_a_report_period_with_one_and_with_two_interfaces)
{
  static constexpr unsigned  nof_periods = 20000;
  const std::vector<uint8_t> trigger     = trigger_of(1);
  const std::vector<uint8_t> action      = style1_action({"DRB.UEThpUl", "DRB.RlcSduDelayDl"});
  const auto                 run         = [this](e3_subscription* dapp) {
    collecting_e3_sink sink;
    const uint64_t     before = core->stats().nof_collections;
    const auto         start  = std::chrono::steady_clock::now();
    for (unsigned i = 0; i != nof_periods; ++i) {
      tick(1);
      client.tx_pdus.clear();
      if (dapp != nullptr) {
        dapp->drain(sink);
        sink.items.clear();
      }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start);
    return std::make_pair(static_cast<double>(elapsed.count()) / nof_periods, core->stats().nof_collections - before);
  };

  const auto idle = run(nullptr);
  ASSERT_TRUE(subscribe_e2(11, trigger, action));
  const auto e2_only = run(nullptr);
  unsubscribe_e2(11);
  auto       dapp    = subscribe_e3(trigger, action);
  const auto e3_only = run(dapp.subscription.get());
  ASSERT_TRUE(subscribe_e2(12, trigger, action));
  const auto both = run(dapp.subscription.get());
  fmt::print("KPM_COST ns_per_period idle={:.0f} e2={:.0f} e3={:.0f} both={:.0f} collections e2={} e3={} both={}\n",
             idle.first,
             e2_only.first,
             e3_only.first,
             both.first,
             e2_only.second,
             e3_only.second,
             both.second);
  // One collection per period, however many interfaces are subscribed.
  EXPECT_EQ(e2_only.second, nof_periods);
  EXPECT_EQ(e3_only.second, nof_periods);
  EXPECT_EQ(both.second, nof_periods);
}
