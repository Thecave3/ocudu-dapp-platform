// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Tests of the common interface of the RAN function cores: the E3 adapter over a scripted core, the codec of
/// its containers, and the Lower Layers Control core behind the interface.

#include "lib/ran_functions/core/octet_pair.h"
#include "scripted_function_core.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "ocudu/adt/complex.h"
#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include "ocudu/ran_functions/llc/e3sm_llc_function.h"
#include "ocudu/ran_functions/llc_function_core.h"
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace ocudu::dapp::e3;

namespace {

/// Destination of indications that keeps them.
class collecting_e3_sink final : public e3_indication_sink
{
public:
  struct item {
    uint16_t                              telemetry_id;
    std::vector<uint8_t>                  payload;
    std::optional<e3ap_radio_time>        radio_time;
    std::optional<e3ap_tensor_descriptor> by_reference;
  };

  bool ready() const noexcept override { return room != 0; }
  bool send(const e3_indication& indication) noexcept override
  {
    items.push_back({indication.telemetry_id,
                     {indication.payload.begin(), indication.payload.end()},
                     indication.radio_time,
                     indication.by_reference});
    --room;
    return true;
  }
  void count_filtered() noexcept override {}
  void count_dropped() noexcept override { ++dropped; }

  std::vector<item> items;
  unsigned          dropped = 0;
  unsigned          room    = 1000;
};

class collecting_completer final : public e3_control_completer
{
public:
  void complete(uint64_t token, e3_control_outcome outcome) noexcept override
  {
    done.emplace_back(token, std::move(outcome));
  }

  std::vector<std::pair<uint64_t, e3_control_outcome>> done;
};

std::vector<uint8_t> pair_of(const std::vector<uint8_t>& first, const std::vector<uint8_t>& second)
{
  std::vector<uint8_t> out;
  EXPECT_TRUE(pack_octet_pair(out, first, second));
  return out;
}

class e3_core_function_test : public ::testing::Test
{
protected:
  e3_core_function_test()
  {
    function = create_e3_core_function({.ran_function_id   = 40,
                                        .ran_function_name = "E3SM-TEST",
                                        .core              = core,
                                        .queue_indications = 4,
                                        .outcome_grace     = std::chrono::milliseconds(20)});
  }

  e3ap_subscription_request request_of(const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    e3ap_subscription_request request;
    request.ran_function_identifier = 40;
    request.telemetry_identifiers   = {7};
    request.subscription_data       = pair_of(trigger, action);
    return request;
  }

  e3_control_request control_of(uint64_t token, std::vector<uint8_t> data)
  {
    control_data = std::move(data);
    e3_control_request request;
    request.peer.dapp_id = 3;
    request.token        = token;
    request.control_id   = 9;
    request.data         = control_data;
    return request;
  }

  /// Body of the control last made, which the request refers to.
  std::vector<uint8_t> control_data;

  std::shared_ptr<scripted_function_core> core = std::make_shared<scripted_function_core>();
  std::shared_ptr<e3_ran_function>        function;
  e3_subscription_context                 context;
};

} // namespace

TEST(octet_pair_test, the_encoding_is_the_one_of_the_e3sm_llc_containers)
{
  const std::vector<uint8_t> first  = {0x01, 0x02, 0x03};
  const std::vector<uint8_t> second = std::vector<uint8_t>(300, 0x5a);

  asn1::e3sm_llc::e3_llc_ind_data_s reference;
  ASSERT_TRUE(reference.ind_hdr.append(first));
  ASSERT_TRUE(reference.ind_msg.append(second));
  const std::vector<uint8_t> expected = llc::pack_llc(reference);

  EXPECT_EQ(pair_of(first, second), expected);

  std::vector<uint8_t> a;
  std::vector<uint8_t> b;
  ASSERT_TRUE(unpack_octet_pair(a, b, expected));
  EXPECT_EQ(a, first);
  EXPECT_EQ(b, second);
}

TEST(octet_pair_test, empty_strings_truncations_and_extension_additions)
{
  std::vector<uint8_t> a;
  std::vector<uint8_t> b;
  const auto           empty = pair_of({}, {});
  ASSERT_TRUE(unpack_octet_pair(a, b, empty));
  EXPECT_TRUE(a.empty());
  EXPECT_TRUE(b.empty());

  const auto whole = pair_of({0xaa, 0xbb}, {0xcc});
  for (size_t length = 0; length != whole.size(); ++length) {
    EXPECT_FALSE(unpack_octet_pair(a, b, span<const uint8_t>(whole.data(), length))) << length;
  }

  // Extension bit, the two strings, then one extension addition as an open type of one octet.
  const std::vector<uint8_t> extended = {0x80, 0x01, 0xaa, 0x01, 0xbb, 0x01, 0x01, 0x00};
  ASSERT_TRUE(unpack_octet_pair(a, b, extended));
  EXPECT_EQ(a, std::vector<uint8_t>{0xaa});
  EXPECT_EQ(b, std::vector<uint8_t>{0xbb});
}

TEST_F(e3_core_function_test, the_function_advertises_the_definition_of_the_core)
{
  ASSERT_NE(function, nullptr);
  const e3ap_ran_function_definition& definition = function->definition();
  EXPECT_EQ(definition.ran_function_identifier, 40U);
  EXPECT_EQ(definition.ran_function_name, "E3SM-TEST");
  EXPECT_EQ(definition.ran_function_version, "09.08.07");
  EXPECT_EQ(definition.ran_function_oid, core->definition().oid_arcs);
  EXPECT_EQ(definition.ran_function_data, core->definition().encoded);
  EXPECT_EQ(definition.telemetry_identifiers, std::vector<uint16_t>{7});
  EXPECT_EQ(definition.control_identifiers, std::vector<uint16_t>{9});
  EXPECT_TRUE(function->traits().timed_controls);
}

TEST_F(e3_core_function_test, a_subscription_hands_the_core_its_octets_and_delivers_the_reports)
{
  auto request           = request_of({0x11, 0x12}, {0x21});
  request.time_alignment = e3ap_time_alignment{20, 3, 0};
  auto admitted          = function->admit(context, request);
  ASSERT_NE(admitted.subscription, nullptr) << admitted.detail;
  EXPECT_EQ(admitted.subscription->granted_interval(), std::chrono::microseconds(10000));

  ASSERT_EQ(core->subscriptions.size(), 1U);
  EXPECT_EQ(core->subscriptions[0].event_trigger, (std::vector<uint8_t>{0x11, 0x12}));
  EXPECT_EQ(core->subscriptions[0].action_definition, std::vector<uint8_t>{0x21});
  ASSERT_TRUE(core->subscriptions[0].alignment.has_value());
  EXPECT_EQ(core->subscriptions[0].alignment->every_n_slots, 20U);
  EXPECT_EQ(core->subscriptions[0].alignment->phase, 3U);
  EXPECT_EQ(core->subscriptions[0].cell, to_du_cell_index(0));

  slot_time slot;
  slot.hyper_sfn  = 2;
  slot.sfn        = 77;
  slot.slot       = 13;
  slot.numerology = 1;
  core->emit({0xa1}, {0xb1, 0xb2}, slot);
  core->emit({0xa2}, {0xb3});

  collecting_e3_sink sink;
  EXPECT_TRUE(admitted.subscription->drain(sink));
  ASSERT_EQ(sink.items.size(), 2U);
  EXPECT_EQ(sink.items[0].telemetry_id, 7U);
  EXPECT_EQ(sink.items[0].payload, pair_of({0xa1}, {0xb1, 0xb2}));
  ASSERT_TRUE(sink.items[0].radio_time.has_value());
  EXPECT_EQ(sink.items[0].radio_time->frame, 77U);
  EXPECT_EQ(sink.items[0].radio_time->slot, 13U);
  EXPECT_EQ(sink.items[0].radio_time->slots_per_frame, 20U);
  EXPECT_EQ(sink.items[0].radio_time->hyper_frame, 2U);
  EXPECT_EQ(sink.items[0].radio_time->cell, 0U);
  EXPECT_EQ(sink.items[0].radio_time->utc_ns, 1'700'000'000'000'000'000ULL);
  // A report without a slot carries no radio time.
  EXPECT_FALSE(sink.items[1].radio_time.has_value());

  // Destroying the subscription removes it from the core.
  admitted.subscription.reset();
  EXPECT_EQ(core->nof_live(), 0U);
}

TEST_F(e3_core_function_test, requests_that_cannot_be_served_are_refused_with_a_cause)
{
  auto refused = function->admit(context, request_of({0xee}, {0x21}));
  EXPECT_EQ(refused.subscription, nullptr);
  EXPECT_EQ(refused.cause, e3ap_cause::invalid_request);
  EXPECT_EQ(refused.detail, "scripted refusal of the event trigger");

  refused = function->admit(context, request_of({0x11}, {0xee}));
  EXPECT_EQ(refused.subscription, nullptr);
  EXPECT_EQ(refused.detail, "scripted refusal of the action");

  auto request              = request_of({0x11}, {0x21});
  request.subscription_data = {0x00};
  EXPECT_EQ(function->admit(context, request).subscription, nullptr);

  request                       = request_of({0x11}, {0x21});
  request.telemetry_identifiers = {7, 7};
  EXPECT_EQ(function->admit(context, request).subscription, nullptr);

  request               = request_of({0x11}, {0x21});
  request.delivery_mode = e3ap_delivery_mode::by_reference;
  EXPECT_EQ(function->admit(context, request).subscription, nullptr);

  // The period is the one of the reports: another one is not honoured silently.
  request             = request_of({0x11}, {0x21});
  request.periodicity = std::chrono::microseconds(5000);
  refused             = function->admit(context, request);
  EXPECT_EQ(refused.subscription, nullptr);
  EXPECT_EQ(refused.cause, e3ap_cause::invalid_request);
  request.periodicity = std::chrono::microseconds(10000);
  EXPECT_NE(function->admit(context, request).subscription, nullptr);

  // Nothing of a refused request stays in the core.
  EXPECT_EQ(core->nof_live(), 0U);
}

TEST_F(e3_core_function_test, a_slow_dapp_loses_the_oldest_reports_and_the_agent_counts_them)
{
  auto admitted = function->admit(context, request_of({0x11}, {0x21}));
  ASSERT_NE(admitted.subscription, nullptr);
  for (uint8_t i = 0; i != 6; ++i) {
    core->emit({i}, {i});
  }
  collecting_e3_sink sink;
  EXPECT_TRUE(admitted.subscription->drain(sink));
  EXPECT_EQ(sink.dropped, 2U);
  ASSERT_EQ(sink.items.size(), 4U);
  EXPECT_EQ(sink.items[0].payload, pair_of({2}, {2}));
}

TEST_F(e3_core_function_test, a_modified_subscription_goes_on_after_the_last_report_of_its_predecessor)
{
  auto first = function->admit(context, request_of({0x11}, {0x21}));
  ASSERT_NE(first.subscription, nullptr);
  core->emit({1}, {1});
  // The successor is admitted before the predecessor is drained: both receive the next report.
  auto second = function->admit(context, request_of({0x11}, {0x22}));
  ASSERT_NE(second.subscription, nullptr);
  core->emit({2}, {2});

  collecting_e3_sink sink;
  EXPECT_TRUE(first.subscription->drain(sink));
  ASSERT_EQ(sink.items.size(), 2U);
  second.subscription->succeed(*first.subscription);
  first.subscription.reset();
  core->emit({3}, {3});
  EXPECT_TRUE(second.subscription->drain(sink));
  ASSERT_EQ(sink.items.size(), 3U);
  EXPECT_EQ(sink.items[2].payload, pair_of({3}, {3}));
}

TEST_F(e3_core_function_test, a_control_reaches_the_core_with_its_target_and_is_answered_with_the_applied_slot)
{
  auto request           = control_of(501, pair_of({0xc1}, {0xc2, 0xc3}));
  request.target_time    = e3ap_time_target{e3ap_relative_slots{6}};
  request.validity_slots = 40;
  EXPECT_FALSE(function->execute(request).has_value());
  EXPECT_TRUE(function->has_deferred_controls());

  ASSERT_EQ(core->controls.size(), 1U);
  const auto& seen = core->controls[0];
  EXPECT_EQ(seen.origin.interface, control_interface::e3);
  EXPECT_EQ(seen.origin.peer, 3U);
  EXPECT_EQ(seen.style, 9U);
  EXPECT_EQ(seen.header, std::vector<uint8_t>{0xc1});
  EXPECT_EQ(seen.message, (std::vector<uint8_t>{0xc2, 0xc3}));
  ASSERT_TRUE(seen.target.has_value());
  EXPECT_EQ(seen.target->kind, slot_target::kind_t::relative);
  EXPECT_EQ(seen.target->relative_slots, 6U);
  EXPECT_EQ(seen.validity_slots, 40U);

  collecting_completer completer;
  function->poll(completer);
  EXPECT_TRUE(completer.done.empty());

  // The core answers from another thread.
  control_outcome outcome;
  outcome.status          = control_status::applied;
  outcome.outcome         = {0x0f};
  outcome.cell            = to_du_cell_index(1);
  outcome.slot.sfn        = 9;
  outcome.slot.slot       = 4;
  outcome.slot.numerology = 1;
  outcome.utc_ns          = 123;
  std::thread([&]() { core->controls[0].complete(outcome); }).join();

  function->poll(completer);
  ASSERT_EQ(completer.done.size(), 1U);
  EXPECT_EQ(completer.done[0].first, 501U);
  EXPECT_TRUE(completer.done[0].second.positive);
  EXPECT_EQ(completer.done[0].second.outcome, std::vector<uint8_t>{0x0f});
  ASSERT_TRUE(completer.done[0].second.applied_time.has_value());
  EXPECT_EQ(completer.done[0].second.applied_time->frame, 9U);
  EXPECT_EQ(completer.done[0].second.applied_time->slot, 4U);
  EXPECT_EQ(completer.done[0].second.applied_time->cell, 1U);
  EXPECT_EQ(completer.done[0].second.applied_time->utc_ns, 123U);
  EXPECT_FALSE(function->has_deferred_controls());
}

TEST_F(e3_core_function_test, an_outcome_during_the_call_is_returned_at_once_and_causes_are_mapped)
{
  control_outcome missed;
  missed.status          = control_status::target_slot_missed;
  missed.detail          = "late";
  missed.slot.sfn        = 1;
  missed.slot.numerology = 1;
  core->answer_inline    = missed;
  auto answer            = function->execute(control_of(1, pair_of({1}, {2})));
  ASSERT_TRUE(answer.has_value());
  EXPECT_FALSE(answer->positive);
  EXPECT_EQ(answer->cause, e3ap_cause::target_time_missed);
  EXPECT_EQ(answer->detail, "late");
  EXPECT_TRUE(answer->applied_time.has_value());
  EXPECT_FALSE(function->has_deferred_controls());

  const std::pair<control_status, e3ap_cause> causes[] = {
      {control_status::invalid_request, e3ap_cause::invalid_request},
      {control_status::not_supported, e3ap_cause::unsupported_identifier},
      {control_status::resources_unavailable, e3ap_cause::resource_exhausted},
      {control_status::failed, e3ap_cause::unspecified}};
  for (const auto& [status, cause] : causes) {
    core->answer_inline         = control_outcome{};
    core->answer_inline->status = status;
    answer                      = function->execute(control_of(2, pair_of({1}, {2})));
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ(answer->cause, cause);
  }
}

TEST_F(e3_core_function_test, controls_without_authority_or_without_container_do_not_reach_the_core)
{
  auto request         = control_of(1, pair_of({1}, {2}));
  request.peer.dapp_id = static_cast<uint16_t>(core->forbidden_peer);
  auto answer          = function->execute(request);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->cause, e3ap_cause::authorization_rejected);

  answer = function->execute(control_of(2, {0x00}));
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->cause, e3ap_cause::invalid_request);
  EXPECT_TRUE(answer->malformed);
  EXPECT_TRUE(core->controls.empty());
}

TEST_F(e3_core_function_test, a_control_that_the_core_never_answers_is_answered_after_the_grace)
{
  EXPECT_FALSE(function->execute(control_of(7, pair_of({1}, {2}))).has_value());
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  collecting_completer completer;
  function->poll(completer);
  ASSERT_EQ(completer.done.size(), 1U);
  EXPECT_EQ(completer.done[0].first, 7U);
  EXPECT_FALSE(completer.done[0].second.positive);
  // The late answer of the core finds no control.
  control_outcome late;
  late.status = control_status::applied;
  core->controls[0].complete(late);
  function->poll(completer);
  EXPECT_EQ(completer.done.size(), 1U);
}

/// The Lower Layers Control core fits the common interface: behind the wrapper, the E3 adapter of the cores delivers
/// the octets that the E3SM-LLC function delivers.
TEST(llc_function_core_test, the_llc_core_serves_the_same_octets_through_the_common_interface)
{
  auto                 plane = std::make_shared<llc::scripted_control_plane>();
  llc::scripted_ue_ids ue_ids;
  ue_ids.ids = {{to_du_ue_index(0), 100}, {to_du_ue_index(1), 101}};
  llc::service_config config;
  config.slot_control = plane;
  llc::cell_config cell;
  cell.scs  = subcarrier_spacing::kHz30;
  cell.plmn = {0x00, 0xf1, 0x10};
  cell.nci  = 0x00066c001ULL;
  config.cells.push_back(cell);
  auto service = llc::create_llc_service(std::move(config));
  service->set_ue_id_resolver(&ue_ids);

  auto core = create_llc_function_core(service);
  ASSERT_NE(core, nullptr);
  EXPECT_EQ(core->definition().short_name, "ORAN-E2SM-LLC");
  EXPECT_EQ(core->definition().oid, "1.3.6.1.4.1.53148.1.1.2.5");
  EXPECT_EQ(core->definition().encoded, service->ran_function_definition());
  EXPECT_EQ(core->definition().report_styles, std::vector<uint16_t>{2});
  EXPECT_TRUE(core->definition().control_styles.empty());

  auto native  = llc::create_e3sm_llc_function({.service = service});
  auto generic = create_e3_core_function({.ran_function_id = 13, .ran_function_name = "E3SM-LLC", .core = core});
  ASSERT_NE(native, nullptr);
  ASSERT_NE(generic, nullptr);
  EXPECT_EQ(generic->definition().ran_function_data, native->definition().ran_function_data);
  EXPECT_EQ(generic->definition().ran_function_oid, native->definition().ran_function_oid);
  EXPECT_EQ(generic->definition().ran_function_version, native->definition().ran_function_version);
  EXPECT_EQ(generic->definition().telemetry_identifiers, native->definition().telemetry_identifiers);

  e3ap_subscription_request request;
  request.telemetry_identifiers = {2};
  request.subscription_data =
      pair_of(llc::periodic_trigger(10),
              llc::measurements_action({asn1::e2sm_llc::lower_layers_meas_type_e::dl_rlc_buffer_status,
                                        asn1::e2sm_llc::lower_layers_meas_type_e::slot_time_stamp}));
  e3_subscription_context context;
  auto                    from_native  = native->admit(context, request);
  auto                    from_generic = generic->admit(context, request);
  ASSERT_NE(from_native.subscription, nullptr) << from_native.detail;
  ASSERT_NE(from_generic.subscription, nullptr) << from_generic.detail;
  EXPECT_EQ(from_generic.subscription->granted_interval(), from_native.subscription->granted_interval());

  // A refusal of the core reaches the dApp with the text of the core.
  e3ap_subscription_request bad = request;
  bad.subscription_data =
      pair_of(llc::periodic_trigger(10),
              llc::measurements_action({asn1::e2sm_llc::lower_layers_meas_type_e::dl_pdcp_buffer_status}));
  auto refused_native  = native->admit(context, bad);
  auto refused_generic = generic->admit(context, bad);
  EXPECT_EQ(refused_generic.subscription, nullptr);
  EXPECT_EQ(refused_generic.cause, refused_native.cause);
  EXPECT_EQ(refused_generic.detail, refused_native.detail);

  // Two UEs with one data radio bearer each, and two slots of the grid of 20 slots.
  auto snapshot = std::make_unique<slot_lower_layers_snapshot>();
  std::memset(static_cast<void*>(snapshot.get()), 0, offsetof(slot_lower_layers_snapshot, ues));
  for (unsigned i = 0; i != 2; ++i) {
    auto& ue          = snapshot->ues[snapshot->nof_ues++];
    ue                = {};
    ue.ue_index       = static_cast<uint16_t>(i);
    ue.rnti           = static_cast<uint16_t>(0x4601 + i);
    ue.first_lc       = snapshot->nof_lcs;
    ue.nof_lcs        = 1;
    auto& drb         = snapshot->lcs[snapshot->nof_lcs++];
    drb               = {};
    drb.lcid          = 4;
    drb.pending_bytes = 1000 * (i + 1);
  }
  collecting_e3_sink native_sink;
  collecting_e3_sink generic_sink;
  for (uint64_t index = 4000; index != 4040; ++index) {
    plane->cells[0].start_slot(index);
    if (index % 20 == 0) {
      plane->cells[0].publish(*snapshot);
      const size_t wanted = native_sink.items.size() + 1;
      for (unsigned i = 0; i != 2000 and (native_sink.items.size() < wanted or generic_sink.items.size() < wanted);
           ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        from_native.subscription->drain(native_sink);
        from_generic.subscription->drain(generic_sink);
      }
    }
  }
  ASSERT_EQ(native_sink.items.size(), 2U);
  ASSERT_EQ(generic_sink.items.size(), 2U);
  for (size_t i = 0; i != 2; ++i) {
    EXPECT_EQ(generic_sink.items[i].telemetry_id, native_sink.items[i].telemetry_id);
    EXPECT_EQ(generic_sink.items[i].payload, native_sink.items[i].payload);
    EXPECT_EQ(generic_sink.items[i].radio_time, native_sink.items[i].radio_time);
  }
  EXPECT_EQ(core->counters().nof_collections, 2U);

  from_native.subscription.reset();
  from_generic.subscription.reset();
  service->set_ue_id_resolver(nullptr);
}

namespace {

/// Regions that the agent lends, without a budget.
class test_region_pool final : public e3_region_pool
{
public:
  using e3_region_pool::create_region;
  std::shared_ptr<e3_shared_region> create_region(uint64_t row_payload_bytes, std::string& detail) noexcept override
  {
    e3_shared_region_config config;
    config.name              = "e3r-test-" + std::to_string(++created);
    config.row_payload_bytes = row_payload_bytes;
    config.nof_rows          = 4;
    auto region              = e3_shared_region::create(config);
    detail                   = region.second;
    return std::shared_ptr<e3_shared_region>(std::move(region.first));
  }
  unsigned created = 0;
};

/// Emits an SRS reception of one receive port and symbol over \c nof_prbs PRBs, as the PHY does.
bool emit_srs_copy(uint16_t rnti, unsigned nof_prbs)
{
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  if (area == nullptr or not seams::armed(seams::seam_id::srs_raw)) {
    return false;
  }
  const size_t bytes = static_cast<size_t>(nof_prbs) * 12 * sizeof(cbf16_t);
  auto         held  = area->acquire(bytes);
  if (not held.has_value()) {
    return false;
  }
  auto* out = reinterpret_cast<cbf16_t*>(held->bytes.data());
  for (unsigned re = 0; re != nof_prbs * 12; ++re) {
    out[re] = cbf16_t(cf_t(0.01F * static_cast<float>(re % 50), -0.02F));
  }
  area->publish(*held);
  seams::srs_raw_record record{};
  record.bulk_slot       = held->slot;
  record.bulk_generation = held->generation;
  record.bulk_bytes      = static_cast<uint32_t>(bytes);
  record.nof_prbs        = static_cast<uint16_t>(nof_prbs);
  record.grid_prbs       = 273;
  record.start_symbol    = 13;
  record.nof_symbols     = 1;
  record.nof_rx_ports    = 1;
  if (not seams::try_emit(record, seams::make_seam_point(0, slot_point(1, 7, 3), to_rnti(rnti)))) {
    area->cancel(*held);
    return false;
  }
  return true;
}

} // namespace

// Over E3 an SRS copy travels by reference: the indication carries the E2SM-LLC header and an empty message,
// and names the row of the region of the subscription that holds the octets of the message. A copy below the size
// that the dApp asked for stays in band.
TEST(llc_function_core_test, srs_copies_travel_by_reference_over_e3)
{
  auto drain = std::make_shared<seams::seam_drain_worker>();
  drain->start(std::chrono::microseconds(200));
  auto                 plane = std::make_shared<llc::scripted_control_plane>();
  llc::scripted_ue_ids ue_ids;
  ue_ids.ids = {{to_du_ue_index(3), 103}};
  llc::service_config config;
  config.slot_control = plane;
  config.seams        = drain;
  llc::cell_config cell;
  cell.scs  = subcarrier_spacing::kHz30;
  cell.plmn = {0x00, 0xf1, 0x10};
  cell.nci  = 0x00066c001ULL;
  config.cells.push_back(cell);
  auto service = llc::create_llc_service(std::move(config));
  service->set_ue_id_resolver(&ue_ids);
  auto function = llc::create_e3sm_llc_function({.service = service});
  ASSERT_NE(function, nullptr);

  // The DU UE manager made UE 3 with C-RNTI 0x4604.
  seams::ue_identity_record identity{};
  identity.source = seams::ue_identity_record::source_du;
  identity.valid  = seams::ue_identity_record::valid_du_ue_index | seams::ue_identity_record::valid_crnti |
                   seams::ue_identity_record::valid_pcell_index;
  identity.du_ue_index = 3;
  identity.crnti       = 0x4604;
  seams::emit(identity);

  asn1::e2sm_llc::e2sm_llc_event_trigger_s trigger;
  trigger.ric_event_trigger_formats.emplace<asn1::e2sm_llc::e2sm_llc_event_trigger_format1_s>().msg_list.push_back(
      {5, asn1::e2sm_llc::lower_layers_info_type_e::srs, std::nullopt, std::nullopt});
  e3ap_subscription_request request;
  request.telemetry_identifiers = {1};
  request.delivery_mode         = e3ap_delivery_mode::by_reference;
  request.subscription_data =
      pair_of(llc::pack_llc(trigger), llc::copy_action(asn1::e2sm_llc::lower_layers_info_type_e::srs));
  test_region_pool        pool;
  e3_subscription_context context;
  context.regions                    = &pool;
  context.minimum_by_reference_bytes = 4096;

  // The copies of CSI are small: they travel in band only.
  e3ap_subscription_request csi = request;
  csi.subscription_data         = pair_of(llc::csi_trigger(), llc::copy_action());
  auto refused                  = function->admit(context, csi);
  EXPECT_EQ(refused.subscription, nullptr);
  EXPECT_EQ(refused.cause, e3ap_cause::invalid_request);

  auto admitted = function->admit(context, request);
  ASSERT_NE(admitted.subscription, nullptr) << admitted.detail;
  const auto regions = admitted.subscription->regions();
  ASSERT_EQ(regions.size(), 1U);
  EXPECT_EQ(pool.created, 1U);

  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ASSERT_TRUE(emit_srs_copy(0x4604, 273));
  ASSERT_TRUE(emit_srs_copy(0x4604, 4));
  collecting_e3_sink sink;
  for (unsigned i = 0; i != 200 and sink.items.size() < 2; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    admitted.subscription->drain(sink);
  }
  ASSERT_EQ(sink.items.size(), 2U);

  // The large copy: header in band, message in the row.
  const auto& large = sink.items[0];
  EXPECT_EQ(large.telemetry_id, 1);
  ASSERT_TRUE(large.by_reference.has_value());
  const auto& location = std::get<e3ap_posix_shared_location>(large.by_reference->location);
  EXPECT_EQ(location.region_name, regions[0]->name());
  asn1::e3sm_llc::e3_llc_ind_data_s data;
  {
    auto           buffer = byte_buffer::create(large.payload).value();
    asn1::cbit_ref bref(buffer);
    ASSERT_EQ(data.unpack(bref), asn1::OCUDUASN_SUCCESS);
  }
  EXPECT_EQ(data.ind_msg.length(), 0U);
  asn1::e2sm_llc::e2sm_llc_ind_hdr_s header;
  ASSERT_TRUE(llc::unpack_llc(header, std::vector<uint8_t>(data.ind_hdr.begin(), data.ind_hdr.end())));
  EXPECT_EQ(header.ric_event_trigger_condition_id, 5);
  e3_shared_region_write row;
  row.row_index                    = location.row_index;
  row.byte_offset                  = location.byte_offset;
  row.generation                   = large.by_reference->generation;
  row.byte_length                  = large.by_reference->byte_length;
  const span<const uint8_t> octets = regions[0]->bytes_of(row);
  ASSERT_EQ(octets.size(), large.by_reference->byte_length);
  asn1::e2sm_llc::e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(llc::unpack_llc(message, std::vector<uint8_t>(octets.begin(), octets.end())));
  const auto& srs = std::get<asn1::e2sm_llc::srs_s>(
      std::get<asn1::e2sm_llc::e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats).lower_layers_info_type);
  ASSERT_EQ(srs.srs_receive_ant_list.size(), 1U);
  // 273 PRBs do not fit a section header: numPrbu 0, the carrier.
  EXPECT_EQ(srs.srs_receive_ant_list[0].srs_symbol_list[0].raw_srs.length(), 4U + 273U * 28U);

  // The small copy, in band.
  const auto& small = sink.items[1];
  EXPECT_FALSE(small.by_reference.has_value());
  {
    auto           buffer = byte_buffer::create(small.payload).value();
    asn1::cbit_ref bref(buffer);
    ASSERT_EQ(data.unpack(bref), asn1::OCUDUASN_SUCCESS);
  }
  EXPECT_GT(data.ind_msg.length(), 4U * 28U);

  admitted.subscription.reset();
  EXPECT_FALSE(seams::armed(seams::seam_id::srs_raw));
  service.reset();
  drain->stop();
}

namespace {

/// Core that serves neither REPORT nor CONTROL: it keeps every default of the interface.
class bare_core : public ran_function_core
{
public:
  const function_definition& definition() const noexcept override { return def; }

  function_definition def;
};

/// Subscription that records its destruction in a log shared with the test.
class logged_subscription final : public subscription
{
public:
  logged_subscription(std::vector<std::string>& log_, std::string name_) : log(log_), name(std::move(name_))
  {
    log.push_back("admit " + name);
  }
  ~logged_subscription() override { log.push_back("remove " + name); }
  uint16_t                                 style() const noexcept override { return 1; }
  std::optional<std::chrono::microseconds> period() const noexcept override { return std::chrono::milliseconds(10); }

private:
  std::vector<std::string>& log;
  std::string               name;
};

/// Core that admits a subscription when its action definition is not empty, and keeps the default modify().
class admitting_core final : public bare_core
{
public:
  admission subscribe(const subscription_request& request, report_sink& sink) override
  {
    static_cast<void>(sink);
    admission result;
    if (request.action_definition.empty()) {
      result.cause  = refusal::action_not_supported;
      result.detail = "empty action definition";
      return result;
    }
    result.admitted = std::make_unique<logged_subscription>(log, std::to_string(request.action_definition[0]));
    return result;
  }

  std::vector<std::string> log;
};

struct null_report_sink final : public report_sink {
  void on_report(const report& indication) noexcept override { static_cast<void>(indication); }
};

} // namespace

TEST(ran_function_core_test, a_core_without_report_service_refuses_every_subscription_with_a_detail)
{
  bare_core            core;
  null_report_sink     sink;
  subscription_request request;
  std::string          detail;
  EXPECT_EQ(core.check(request, &detail), refusal::action_not_supported);
  EXPECT_EQ(detail, "the RAN function has no REPORT service");
  EXPECT_EQ(core.check(request), refusal::action_not_supported);

  admission admitted = core.subscribe(request, sink);
  EXPECT_EQ(admitted.admitted, nullptr);
  EXPECT_EQ(admitted.cause, refusal::action_not_supported);
  EXPECT_EQ(admitted.detail, "the RAN function has no REPORT service");

  // A modification is refused and leaves the subscription as it is.
  std::unique_ptr<subscription> current;
  detail.clear();
  EXPECT_EQ(core.modify(current, request, sink, &detail), refusal::action_not_supported);
  EXPECT_EQ(current, nullptr);
  EXPECT_EQ(detail, "the RAN function has no REPORT service");
  EXPECT_EQ(core.counters().nof_subscriptions, 0U);
}

TEST(ran_function_core_test, a_core_without_control_service_authorises_no_one_and_answers_every_control_once)
{
  bare_core core;
  for (control_interface interface : {control_interface::e2, control_interface::e3, control_interface::local}) {
    EXPECT_FALSE(core.authorises({interface, 1}, 0));
    EXPECT_FALSE(core.authorises({interface, 1}, 2));
  }
  unsigned        nof_outcomes = 0;
  control_outcome last;
  core.execute(control_request{}, [&](const control_outcome& outcome) {
    ++nof_outcomes;
    last = outcome;
  });
  EXPECT_EQ(nof_outcomes, 1U);
  EXPECT_EQ(last.status, control_status::not_supported);
  EXPECT_EQ(last.detail, "the RAN function has no CONTROL service");
}

TEST(ran_function_core_test, default_modification_admits_the_new_parameters_before_it_removes_the_previous_ones)
{
  admitting_core   core;
  null_report_sink sink;
  const uint8_t    first_action[]  = {1};
  const uint8_t    second_action[] = {2};

  subscription_request request;
  request.action_definition              = first_action;
  admission                     admitted = core.subscribe(request, sink);
  std::unique_ptr<subscription> current  = std::move(admitted.admitted);
  ASSERT_NE(current, nullptr);

  request.action_definition = second_action;
  std::string detail;
  ASSERT_EQ(core.modify(current, request, sink, &detail), refusal::none);
  ASSERT_NE(current, nullptr);
  // No gap: the subscription with the new parameters exists before the previous one goes.
  EXPECT_EQ(core.log, (std::vector<std::string>{"admit 1", "admit 2", "remove 1"}));

  // A refused modification keeps the subscription and reports why.
  request.action_definition = {};
  EXPECT_EQ(core.modify(current, request, sink, &detail), refusal::action_not_supported);
  EXPECT_EQ(detail, "empty action definition");
  EXPECT_EQ(core.log.size(), 3U);
  current.reset();
  EXPECT_EQ(core.log.back(), "remove 2");
}
