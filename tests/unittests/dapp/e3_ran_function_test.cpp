// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/e3_test_peer.h"
#include "fixtures/sctp_support.h"
#include "fixtures/synthetic_slot_cell.h"
#include "ocudu/dapp/e3/e3_ran_function.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/telemetry_publisher.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <gtest/gtest.h>
#include <map>
#include <mutex>
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

constexpr uint16_t probe_function_id = 200;

/// RAN function with one telemetry and two controls, scripted by the test.
class probe_function final : public e3_ran_function
{
public:
  explicit probe_function(bool timed_) : timed(timed_)
  {
    function.ran_function_identifier = probe_function_id;
    function.telemetry_identifiers   = {1};
    function.control_identifiers     = {1, 2};
    function.ran_function_data       = {0x00};
    function.ran_function_name       = "E3SM-TEST-PROBE";
    function.ran_function_version    = "1.0.0";
    function.ran_function_oid        = {1, 3, 6, 1, 4, 1, 99999, 1};
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.timed_controls = timed;
    return result;
  }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    admitted_alignment = request.time_alignment;
    admitted_peer      = context.peer;
    struct subscription final : e3_subscription {
      explicit subscription(probe_function& owner_) : owner(owner_) {}
      std::optional<std::chrono::microseconds> granted_interval() const noexcept override
      {
        return std::chrono::microseconds(0);
      }
      bool drain(e3_indication_sink& sink) noexcept override
      {
        std::lock_guard<std::mutex> lock(owner.mutex);
        while (owner.pending_indications != 0) {
          --owner.pending_indications;
          const std::vector<uint8_t> payload(owner.payload_bytes, 0xa5);
          e3_indication              indication;
          e3ap_radio_time            time;
          time.frame              = 7;
          time.slot               = 3;
          time.slots_per_frame    = 20;
          time.hyper_frame        = 2;
          time.cell               = 1;
          indication.telemetry_id = 1;
          indication.payload      = payload;
          indication.radio_time   = time;
          sink.send(indication);
        }
        return true;
      }
      probe_function& owner;
    };
    return {std::make_unique<subscription>(*this), e3ap_cause::unspecified, {}};
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    seen_target   = request.target_time;
    seen_validity = request.validity_slots;
    if (request.control_id == 1) {
      // Answered at once.
      e3_control_outcome outcome;
      outcome.positive = true;
      outcome.outcome  = {0x01};
      return outcome;
    }
    // Answered from a later poll.
    waiting.push_back(request.token);
    return std::nullopt;
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!release || waiting.empty()) {
      return;
    }
    e3_control_outcome outcome = next_outcome;
    completer.complete(waiting.front(), std::move(outcome));
    waiting.erase(waiting.begin());
    release = false;
  }

  /// Waits until the agent handed the function a control that it holds back.
  bool wait_for_control()
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (!waiting.empty()) {
          return true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }

  std::mutex                         mutex;
  bool                               timed;
  e3ap_ran_function_definition       function;
  std::optional<e3ap_time_alignment> admitted_alignment;
  e3_peer                            admitted_peer;
  std::optional<e3ap_time_target>    seen_target;
  std::optional<uint32_t>            seen_validity;
  std::vector<uint64_t>              waiting;
  bool                               release = false;
  e3_control_outcome                 next_outcome;
  unsigned                           pending_indications = 0;
  /// Size of the payload of the next indications.
  size_t payload_bytes = 1;
};

template <typename Predicate>
bool wait_until(Predicate&& ready)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    if (ready()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return ready();
}

e3ap_capabilities with_radio_time()
{
  return {e3ap_capability::fragmentation,
          e3ap_capability::by_reference,
          e3ap_capability::subscription_modification,
          e3ap_capability::radio_time};
}

e3ap_capabilities without_radio_time()
{
  return {e3ap_capability::fragmentation, e3ap_capability::subscription_modification};
}

e3ap_sctp_server_config server_config()
{
  e3ap_sctp_server_config config;
  config.transport.port         = 0;
  config.transport.idle_timeout = std::chrono::seconds(5);
  config.transport.timer_period = std::chrono::milliseconds(2);
  return config;
}

struct bench {
  explicit bench(bool with_plane, bool timed_probe = true) : probe(std::make_shared<probe_function>(timed_probe))
  {
    auto config          = server_config();
    config.ran_functions = {probe};
    if (with_plane) {
      plane               = create_slot_control_plane();
      config.slot_control = plane;
    }
    store   = make_test_store();
    created = e3ap_sctp_server::create(nullptr, store, config);
  }

  e3ap_subscription_request probe_subscription(uint16_t dapp_id) const
  {
    e3ap_subscription_request request;
    request.dapp_identifier         = dapp_id;
    request.ran_function_identifier = probe_function_id;
    request.telemetry_identifiers   = {1};
    return request;
  }

  e3ap_dapp_control_action probe_control(uint16_t dapp_id, uint16_t control_id) const
  {
    e3ap_dapp_control_action action;
    action.dapp_identifier         = dapp_id;
    action.ran_function_identifier = probe_function_id;
    action.control_identifier      = control_id;
    action.action_data             = {0x55};
    action.request_ack             = true;
    return action;
  }

  std::shared_ptr<probe_function>      probe;
  std::shared_ptr<slot_control_plane>  plane;
  std::shared_ptr<portable_data_store> store;
  e3ap_sctp_server_create_result       created{nullptr, {}};
};

} // namespace

TEST(dapp_e3_ran_function, the_setup_response_lists_what_each_function_advertises)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(false);
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), without_radio_time());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  ASSERT_EQ(setup->response_code, e3ap_response_code::positive);
  // Function 10 is always served; the management function needs a management service.
  ASSERT_EQ(setup->ran_functions.size(), 2U);
  EXPECT_EQ(setup->ran_functions[0].ran_function_identifier, e3ap_ran_function_telemetry);
  EXPECT_EQ(setup->ran_functions[0].ran_function_name, "E3SM-OCUDU-PHY-DATA");
  const auto& probe = setup->ran_functions[1];
  EXPECT_EQ(probe.ran_function_identifier, probe_function_id);
  EXPECT_EQ(probe.ran_function_name, "E3SM-TEST-PROBE");
  EXPECT_EQ(probe.ran_function_version, "1.0.0");
  EXPECT_EQ(probe.ran_function_oid, (std::vector<uint32_t>{1, 3, 6, 1, 4, 1, 99999, 1}));
  EXPECT_EQ(probe.telemetry_identifiers, (std::vector<uint16_t>{1}));
  EXPECT_EQ(probe.control_identifiers, (std::vector<uint16_t>{1, 2}));
  EXPECT_EQ(probe.ran_function_data, (std::vector<uint8_t>{0x00}));
}

TEST(dapp_e3_ran_function, a_function_that_repeats_an_identifier_is_refused_at_creation)
{
  auto config          = server_config();
  config.ran_functions = {std::make_shared<probe_function>(true), std::make_shared<probe_function>(true)};
  auto created         = e3ap_sctp_server::create(nullptr, make_test_store(), config);
  EXPECT_FALSE(created);
  EXPECT_FALSE(created.detail.empty());
}

TEST(dapp_e3_ran_function, the_built_in_functions_are_served_under_the_identifiers_of_the_configuration)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  auto config                        = server_config();
  config.slot_control                = create_slot_control_plane();
  config.rc_control.enabled          = true;
  config.rc_control.cells            = {{0, 51}};
  config.ran_function_ids.telemetry  = 40;
  config.ran_function_ids.rc         = 45;
  config.ran_function_ids.ran_events = 47;
  auto created                       = e3ap_sctp_server::create(nullptr, make_test_store(), config);
  ASSERT_TRUE(created) << created.detail;
  e3_test_peer peer(created.server->port(), with_radio_time());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  // The name says which service model a function serves; the identifier is the choice of this RAN.
  std::map<std::string, uint16_t> served;
  for (const auto& function : setup->ran_functions) {
    served[function.ran_function_name] = function.ran_function_identifier;
  }
  EXPECT_EQ(
      served,
      (std::map<std::string, uint16_t>{{"E3SM-OCUDU-PHY-DATA", 40}, {"E3SM-RC", 45}, {"E3SM-OCUDU-RAN-EVENTS", 47}}));

  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = 40;
  request.telemetry_identifiers   = {telemetry_id_pusch_crc};
  auto admitted                   = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(admitted);
  EXPECT_EQ(admitted->response_code, e3ap_response_code::positive);
  EXPECT_EQ(admitted->ran_function_identifier, 40);
  // The default identifier names no function of this agent.
  request.ran_function_identifier = e3ap_ran_function_telemetry;
  auto refused                    = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::unsupported_ran_function);

  // Two functions cannot share an identifier, and zero is none.
  for (const uint16_t clash : {uint16_t{47}, uint16_t{0}}) {
    config.ran_function_ids.telemetry = clash;
    auto again                        = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    EXPECT_FALSE(again);
    EXPECT_NE(again.detail.find("identifier"), std::string::npos) << again.detail;
  }
}

TEST(dapp_e3_ran_function, radio_time_is_granted_only_by_an_agent_with_a_slot_control_plane)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  for (const bool with_plane : {false, true}) {
    SCOPED_TRACE(with_plane);
    bench b(with_plane);
    ASSERT_TRUE(b.created) << b.created.detail;
    e3_test_peer peer(b.created.server->port(), with_radio_time());
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    ASSERT_TRUE(setup->capabilities);
    EXPECT_EQ(setup->capabilities->has(e3ap_capability::radio_time), with_plane);
    EXPECT_TRUE(setup->capabilities->has(e3ap_capability::fragmentation));
  }
}

TEST(dapp_e3_ran_function, a_function_sees_the_peer_and_the_time_alignment_only_with_the_capability)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(true);
  ASSERT_TRUE(b.created) << b.created.detail;

  // Without the capability the agent refuses before the function is asked.
  {
    e3_test_peer peer(b.created.server->port(), without_radio_time());
    ASSERT_TRUE(peer.setup());
    auto request           = b.probe_subscription(peer.dapp_id);
    request.time_alignment = e3ap_time_alignment{10, 3, std::nullopt};
    auto refused           = peer.request_as<e3ap_subscription_response>(request);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
    EXPECT_NE(refused->detail.find("radioTime"), std::string::npos) << refused->detail;
    std::lock_guard<std::mutex> lock(b.probe->mutex);
    EXPECT_FALSE(b.probe->admitted_alignment);
  }

  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  auto request           = b.probe_subscription(peer.dapp_id);
  request.time_alignment = e3ap_time_alignment{10, 3, uint16_t{1}};
  auto granted           = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(granted);
  ASSERT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
  {
    std::lock_guard<std::mutex> lock(b.probe->mutex);
    ASSERT_TRUE(b.probe->admitted_alignment);
    EXPECT_EQ(b.probe->admitted_alignment->every_n_slots, 10U);
    EXPECT_EQ(b.probe->admitted_alignment->phase, 3U);
    EXPECT_EQ(b.probe->admitted_alignment->cell, std::optional<uint16_t>(1));
    EXPECT_EQ(b.probe->admitted_peer.dapp_id, peer.dapp_id);
    EXPECT_TRUE(b.probe->admitted_peer.capabilities.has(e3ap_capability::radio_time));
  }

  // A modification hands the function the new alignment through the same admission.
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *granted->subscription_id;
  modification.time_alignment  = e3ap_time_alignment{20, 5, uint16_t{1}};
  auto modified                = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  std::lock_guard<std::mutex> lock(b.probe->mutex);
  EXPECT_EQ(b.probe->admitted_alignment->every_n_slots, 20U);
  EXPECT_EQ(b.probe->admitted_alignment->phase, 5U);
}

TEST(dapp_e3_ran_function, streams_that_cannot_be_slot_aligned_refuse_a_time_alignment_with_a_cause)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(true);
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = e3ap_ran_function_telemetry;
  request.telemetry_identifiers   = {telemetry_id_pusch_crc};
  request.time_alignment          = e3ap_time_alignment{10, 0, std::nullopt};
  auto refused                    = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  EXPECT_NE(refused->detail.find("slot aligned"), std::string::npos) << refused->detail;

  // The same subscription without the alignment is admitted, and a modification that adds it is refused and
  // leaves the subscription as it was.
  request.time_alignment.reset();
  auto granted = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(granted);
  ASSERT_EQ(granted->response_code, e3ap_response_code::positive) << granted->detail;
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *granted->subscription_id;
  modification.time_alignment  = e3ap_time_alignment{10, 0, std::nullopt};
  auto modified                = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  EXPECT_EQ(modified->response_code, e3ap_response_code::negative);
  EXPECT_EQ(modified->cause, e3ap_cause::invalid_request);
  EXPECT_EQ(b.created.server->metrics().live_subscriptions, 1U);
}

TEST(dapp_e3_ran_function, indications_state_their_radio_time_to_peers_that_were_granted_it)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(true);
  ASSERT_TRUE(b.created) << b.created.detail;
  for (const bool granted : {true, false}) {
    SCOPED_TRACE(granted);
    e3_test_peer peer(b.created.server->port(), granted ? with_radio_time() : without_radio_time());
    ASSERT_TRUE(peer.setup());
    auto response = peer.request_as<e3ap_subscription_response>(b.probe_subscription(peer.dapp_id));
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    {
      std::lock_guard<std::mutex> lock(b.probe->mutex);
      b.probe->pending_indications = 1;
    }
    auto indication = peer.next_indication();
    ASSERT_TRUE(indication);
    EXPECT_EQ(indication->head.ran_function_identifier, probe_function_id);
    EXPECT_EQ(indication->head.telemetry_identifier, std::optional<uint16_t>(1));
    EXPECT_EQ(indication->payload, (std::vector<uint8_t>{0xa5}));
    if (granted) {
      ASSERT_TRUE(indication->head.radio_time);
      EXPECT_EQ(indication->head.radio_time->frame, 7U);
      EXPECT_EQ(indication->head.radio_time->slot, 3U);
      EXPECT_EQ(indication->head.radio_time->slots_per_frame, 20U);
      EXPECT_EQ(indication->head.radio_time->hyper_frame, std::optional<uint16_t>(2));
      EXPECT_EQ(indication->head.radio_time->cell, std::optional<uint16_t>(1));
    } else {
      EXPECT_FALSE(indication->head.radio_time);
    }
    e3ap_subscription_delete remove{peer.dapp_id, *response->subscription_id};
    ASSERT_TRUE(peer.request_as<e3ap_subscription_response>(remove));
  }
}

TEST(dapp_e3_ran_function, the_agent_numbers_the_indications_of_a_stream_through_modifications_and_a_loss_is_a_gap)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(false);
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), without_radio_time());
  ASSERT_TRUE(peer.setup());
  auto response = peer.request_as<e3ap_subscription_response>(b.probe_subscription(peer.dapp_id));
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  const auto produce = [&b](unsigned count, size_t payload_bytes = 1) {
    std::lock_guard<std::mutex> lock(b.probe->mutex);
    b.probe->payload_bytes       = payload_bytes;
    b.probe->pending_indications = count;
  };
  const auto next_sequence = [&peer]() {
    auto indication = peer.next_indication();
    EXPECT_TRUE(indication);
    return indication ? indication->head.sequence.value_or(0) : 0;
  };

  // The function states no number: the agent counts the indications of the stream from one.
  produce(3);
  EXPECT_EQ(next_sequence(), 1U);
  EXPECT_EQ(next_sequence(), 2U);
  EXPECT_EQ(next_sequence(), 3U);

  // A modification replaces the subscription object of the function; the stream goes on under the same numbers.
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *response->subscription_id;
  modification.periodicity     = std::chrono::microseconds(1000);
  auto modified                = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  produce(2);
  EXPECT_EQ(next_sequence(), 4U);
  EXPECT_EQ(next_sequence(), 5U);

  // An indication that the agent cannot send (here: larger than the largest payload) uses its number, so the dApp
  // sees that one is missing.
  produce(1, server_config().maximum_payload_bytes + 1);
  ASSERT_TRUE(wait_until([&]() { return b.created.server->metrics().indications_dropped == 1; }));
  produce(1);
  EXPECT_EQ(next_sequence(), 7U);

  // A new subscription is a new stream.
  ASSERT_TRUE(
      peer.request_as<e3ap_subscription_response>(e3ap_subscription_delete{peer.dapp_id, *response->subscription_id}));
  response = peer.request_as<e3ap_subscription_response>(b.probe_subscription(peer.dapp_id));
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  produce(1);
  EXPECT_EQ(next_sequence(), 1U);
}

TEST(dapp_e3_ran_function, phy_data_indications_carry_the_slot_of_the_record_and_its_utc_once_the_clock_runs)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  auto plane          = create_slot_control_plane();
  auto store          = make_test_store();
  auto config         = server_config();
  config.slot_control = plane;
  config.cell_ids     = {0};
  config.streams      = default_telemetry_streams();
  for (auto& stream : config.streams) {
    stream.minimum_interval_us.reset();
    stream.hard_floor_interval_us.reset();
  }
  auto created = e3ap_sctp_server::create(nullptr, store, config);
  ASSERT_TRUE(created) << created.detail;
  telemetry_publisher_config publisher_config;
  publisher_config.store                      = store;
  publisher_config.pusch_crc_minimum_interval = std::chrono::microseconds(0);
  auto publisher                              = telemetry_publisher::create(publisher_config).first;
  ASSERT_NE(publisher, nullptr);

  e3_test_peer peer(created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = e3ap_ran_function_telemetry;
  request.telemetry_identifiers   = {telemetry_id_pusch_crc};
  request.periodicity             = std::chrono::microseconds(0);
  auto response                   = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  const auto publish = [&](slot_point slot) {
    const uint64_t before = publisher->metrics().published;
    for (int attempt = 0; attempt != 500 && publisher->metrics().published == before; ++attempt) {
      publisher->on_pusch_crc({0x4601, slot, true});
      if (publisher->metrics().published == before) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    ASSERT_GT(publisher->metrics().published, before);
  };

  // No scheduler has run a slot yet: the slot is stated, its time is not.
  publish(slot_point{1, 20, 3});
  auto first = peer.next_indication();
  ASSERT_TRUE(first);
  ASSERT_TRUE(first->head.radio_time);
  EXPECT_EQ(first->head.radio_time->frame, 20U);
  EXPECT_EQ(first->head.radio_time->slot, 3U);
  EXPECT_EQ(first->head.radio_time->slots_per_frame, 20U);
  EXPECT_EQ(first->head.radio_time->cell, std::optional<uint16_t>(0));
  EXPECT_FALSE(first->head.radio_time->utc_ns);
  EXPECT_FALSE(first->head.radio_time->hyper_frame);

  // The scheduler is at frame 20 slot 7: the record of slot 3 lies four slots, 2 ms, before its clock.
  synthetic_slot_cell cell(*plane, to_du_cell_index(0), slot_point{1, 20, 7});
  cell.run_slot();
  slot_clock_reading now;
  ASSERT_TRUE(plane->cell(to_du_cell_index(0))->read_clock(now));
  publish(slot_point{1, 20, 3});
  auto second = peer.next_indication();
  ASSERT_TRUE(second);
  ASSERT_TRUE(second->head.radio_time);
  ASSERT_TRUE(second->head.radio_time->utc_ns);
  EXPECT_EQ(second->head.radio_time->hyper_frame, std::optional<uint16_t>(0));
  const int64_t difference =
      static_cast<int64_t>(now.realtime_ns) - static_cast<int64_t>(*second->head.radio_time->utc_ns);
  // The reader derives the wall clock from the monotonic stamp at every reading, hence the tolerance.
  EXPECT_NEAR(static_cast<double>(difference), 2e6, 2e5);
}

TEST(dapp_e3_ran_function, a_target_slot_needs_the_capability_and_a_function_that_accepts_it)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // An agent without a plane grants no radioTime.
  {
    bench b(false);
    ASSERT_TRUE(b.created) << b.created.detail;
    e3_test_peer peer(b.created.server->port(), with_radio_time());
    ASSERT_TRUE(peer.setup());
    auto action        = b.probe_control(peer.dapp_id, 1);
    action.target_time = e3ap_time_target{e3ap_relative_slots{4}};
    auto refused       = peer.request_as<e3ap_control_response>(action);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
    EXPECT_NE(refused->detail.find("radioTime"), std::string::npos) << refused->detail;
  }
  // A function whose controls are not timed refuses a target and a validity.
  {
    bench b(true, false);
    ASSERT_TRUE(b.created) << b.created.detail;
    e3_test_peer peer(b.created.server->port(), with_radio_time());
    ASSERT_TRUE(peer.setup());
    auto action           = b.probe_control(peer.dapp_id, 1);
    action.validity_slots = 10;
    auto refused          = peer.request_as<e3ap_control_response>(action);
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
    EXPECT_NE(refused->detail.find("target slot"), std::string::npos) << refused->detail;
    // Without them the control runs.
    auto accepted = peer.request_as<e3ap_control_response>(b.probe_control(peer.dapp_id, 1));
    ASSERT_TRUE(accepted);
    EXPECT_EQ(accepted->response_code, e3ap_response_code::positive);
  }
}

TEST(dapp_e3_ran_function, a_control_completed_later_is_answered_once_with_its_applied_time)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(true);
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());

  e3ap_radio_time target;
  target.frame           = 100;
  target.slot            = 4;
  target.slots_per_frame = 20;
  auto action            = b.probe_control(peer.dapp_id, 2);
  action.target_time     = e3ap_time_target{target};
  action.validity_slots  = 50;
  const uint32_t id      = peer.post(action);
  ASSERT_NE(id, 0U);

  // The function holds the control: a control answered at once overtakes it, and nothing else arrives.
  auto immediate = peer.request_as<e3ap_control_response>(b.probe_control(peer.dapp_id, 1));
  ASSERT_TRUE(immediate);
  EXPECT_EQ(immediate->request_id, peer.last_request_id);
  EXPECT_EQ(immediate->control_identifier, 1U);
  EXPECT_EQ(immediate->control_outcome, (std::vector<uint8_t>{0x01}));
  EXPECT_FALSE(immediate->applied_time);
  {
    std::lock_guard<std::mutex> lock(b.probe->mutex);
    ASSERT_EQ(b.probe->waiting.size(), 1U);
    // The function received the timing of the first control.
    b.probe->next_outcome.positive     = true;
    b.probe->next_outcome.outcome      = {0x02, 0x03};
    b.probe->next_outcome.applied_time = target;
    b.probe->release                   = true;
  }
  auto completed = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->request_id, id);
  EXPECT_EQ(completed->control_identifier, 2U);
  EXPECT_EQ(completed->response_code, e3ap_response_code::positive);
  EXPECT_EQ(completed->control_outcome, (std::vector<uint8_t>{0x02, 0x03}));
  ASSERT_TRUE(completed->applied_time);
  EXPECT_EQ(*completed->applied_time, target);
  EXPECT_EQ(b.created.server->metrics().control_responses_sent, 2U);

  // A missed target: negative, cause targetTimeMissed, with the slot seen.
  action.request_ack  = false;
  const uint32_t late = peer.post(action);
  ASSERT_NE(late, 0U);
  e3ap_radio_time seen = target;
  seen.slot            = 9;
  ASSERT_TRUE(b.probe->wait_for_control());
  {
    std::lock_guard<std::mutex> lock(b.probe->mutex);
    b.probe->next_outcome              = e3_control_outcome::refuse(e3ap_cause::target_time_missed, "too late");
    b.probe->next_outcome.applied_time = seen;
    b.probe->release                   = true;
  }
  auto missed = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(missed);
  EXPECT_EQ(missed->request_id, late) << "a failed control is answered whether or not it asked";
  EXPECT_EQ(missed->response_code, e3ap_response_code::negative);
  EXPECT_EQ(missed->cause, e3ap_cause::target_time_missed);
  ASSERT_TRUE(missed->applied_time);
  EXPECT_EQ(*missed->applied_time, seen);
  std::lock_guard<std::mutex> lock(b.probe->mutex);
  ASSERT_TRUE(b.probe->seen_target);
  EXPECT_TRUE(std::holds_alternative<e3ap_radio_time>(*b.probe->seen_target));
  EXPECT_EQ(b.probe->seen_validity, std::optional<uint32_t>(50));
}

TEST(dapp_e3_ran_function, applied_time_is_not_sent_to_a_peer_without_the_capability)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  bench b(true);
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), without_radio_time());
  ASSERT_TRUE(peer.setup());
  const uint32_t id = peer.post(b.probe_control(peer.dapp_id, 2));
  ASSERT_NE(id, 0U);
  ASSERT_TRUE(b.probe->wait_for_control());
  {
    std::lock_guard<std::mutex> lock(b.probe->mutex);
    b.probe->next_outcome.positive     = true;
    b.probe->next_outcome.applied_time = e3ap_radio_time{};
    b.probe->release                   = true;
  }
  auto completed = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(completed);
  EXPECT_EQ(completed->request_id, id);
  EXPECT_FALSE(completed->applied_time);
}
