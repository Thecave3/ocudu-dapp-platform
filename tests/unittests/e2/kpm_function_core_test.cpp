// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Tests of the KPM core: E2SM-KPM served to a scripted RIC over E2 and to a dApp over E3 from one collection.

#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_impl.h"
#include "lib/ran_functions/core/octet_pair.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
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

    for (const char* name : {"DRB.UEThpDl",
                             "DRB.UEThpUl",
                             "DRB.RlcSduDelayDl",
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
