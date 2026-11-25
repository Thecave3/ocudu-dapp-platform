// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Tests of the E3 side of E2SM-DAPP on the E3AP endpoint: alone, and between a dApp on SCTP and a scripted RIC
/// on a DU E2 agent.

#include "apps/services/dapp/dapp_e2sm_bridge.h"
#include "fixtures/sanitized_build.h"
#include "fixtures/sctp_support.h"
#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/asn1/e2sm/e2sm_dapp.h"
#include "ocudu/dapp/e3/e3_connection_registry.h"
#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/embedded_agent.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/dapp/e3/portable_data_store.h"
#include "ocudu/dapp/runtime/instance_manager.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cstdio>
#include <gtest/gtest.h>
#include <map>
#include <netinet/in.h>
#include <netinet/sctp.h>
#include <numeric>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace ocudu;
using namespace ocudu::app_services;
using namespace asn1::e2ap;
using namespace asn1::e2sm_dapp;

namespace {

template <typename Predicate>
bool wait_until(Predicate&& ready, std::chrono::milliseconds limit = std::chrono::seconds(5))
{
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (ready()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return ready();
}

dapp::e3::e3_connection_record make_record(uint64_t                association_id,
                                           std::optional<uint16_t> dapp_id,
                                           std::vector<uint16_t>   ran_functions,
                                           bool                    setup_complete = true)
{
  dapp::e3::e3_connection_record record;
  record.association_id    = association_id;
  record.setup_complete    = setup_complete;
  record.dapp_id           = dapp_id;
  uint16_t subscription_id = 1;
  for (uint16_t ran_function : ran_functions) {
    dapp::e3::e3_subscription_record subscription;
    subscription.subscription_id = subscription_id++;
    subscription.ran_function_id = ran_function;
    record.subscriptions.push_back(subscription);
  }
  return record;
}

/// Observer that counts what the bridge tells it.
class counting_observer : public e2sm_dapp_e3_observer
{
public:
  void on_dapp_report(const e2sm_dapp_e3_report& report) override
  {
    std::lock_guard<std::mutex> lock(mutex);
    reports.push_back({report.dapp_id, report.ran_function_id, report.sequence_id, {}});
    report_data.emplace_back(report.data.begin(), report.data.end());
  }
  void on_dapp_set_changed() override
  {
    last_change_ns.store(std::chrono::steady_clock::now().time_since_epoch().count());
    ++nof_changes;
  }

  std::mutex                        mutex;
  std::vector<e2sm_dapp_e3_report>  reports;
  std::vector<std::vector<uint8_t>> report_data;
  std::atomic<unsigned>             nof_changes{0};
  std::atomic<int64_t>              last_change_ns{0};
};

/// E3 agent that a test scripts through the functions the bridge uses of it.
struct scripted_e3_agent {
  using control_end_handler_t = std::function<void(const dapp::e3::e3ap_xapp_control_response_event&)>;

  dapp_e2sm_bridge_ports ports()
  {
    dapp_e2sm_bridge_ports p;
    p.set_report_handler = [this](std::function<void(const dapp::e3::e3ap_dapp_report_event&)> handler) {
      std::lock_guard<std::mutex> lock(mutex);
      report_handler = std::move(handler);
    };
    p.set_control_end_handler = [this](control_end_handler_t handler) {
      std::lock_guard<std::mutex> lock(mutex);
      control_end_handler = std::move(handler);
    };
    p.submit_xapp_control = [this](dapp::e3::e3ap_xapp_control_request request) {
      std::lock_guard<std::mutex> lock(mutex);
      if (admission == dapp::e3::e3ap_xapp_control_admission::queued) {
        requests.push_back(std::move(request));
      }
      return admission;
    };
    p.connections                    = [this]() { return registry.snapshot(); };
    p.set_connections_change_handler = [this](std::function<void()> handler) {
      change_handler_set = static_cast<bool>(handler);
      registry.set_change_handler(std::move(handler));
    };
    return p;
  }

  /// Ends the control of the given request as the E3 agent would.
  void end(const dapp::e3::e3ap_xapp_control_request& request,
           dapp::e3::e3ap_xapp_control_status         status,
           dapp::e3::e3ap_control_response            response = {})
  {
    dapp::e3::e3ap_xapp_control_response_event event;
    event.dapp_identifier     = request.dapp_identifier;
    event.status              = status;
    event.token               = request.token;
    event.sequence_identifier = request.sequence_identifier.value_or(1);
    event.response            = std::move(response);
    control_end_handler(event);
  }

  static dapp::e3::e3ap_control_response positive(std::vector<uint8_t> outcome)
  {
    dapp::e3::e3ap_control_response response;
    response.response_code   = dapp::e3::e3ap_response_code::positive;
    response.control_outcome = std::move(outcome);
    return response;
  }

  std::mutex                                                   mutex;
  std::function<void(const dapp::e3::e3ap_dapp_report_event&)> report_handler;
  control_end_handler_t                                        control_end_handler;
  bool                                                         change_handler_set = false;
  dapp::e3::e3_connection_registry                             registry;
  std::vector<dapp::e3::e3ap_xapp_control_request>             requests;
  dapp::e3::e3ap_xapp_control_admission admission = dapp::e3::e3ap_xapp_control_admission::queued;
};

/// Outcomes that a test collects from the completions of its controls.
struct outcome_log {
  e2sm_dapp_e3_bridge::control_completion completion(unsigned index)
  {
    return [this, index](e2sm_dapp_e3_control_outcome outcome) {
      std::lock_guard<std::mutex> lock(mutex);
      order.push_back(index);
      outcomes[index].push_back(std::move(outcome));
    };
  }

  /// Returns the only outcome of a control. A control that completed twice, or not at all, fails the test.
  e2sm_dapp_e3_control_outcome only(unsigned index)
  {
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(1U, outcomes[index].size()) << "control " << index;
    return outcomes[index].empty() ? e2sm_dapp_e3_control_outcome{} : outcomes[index][0];
  }

  size_t count(unsigned index)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return outcomes[index].size();
  }

  std::mutex                                                    mutex;
  std::map<unsigned, std::vector<e2sm_dapp_e3_control_outcome>> outcomes;
  std::vector<unsigned>                                         order;
};

e2sm_dapp_e3_control make_bridge_control(uint16_t                  dapp_id,
                                         std::optional<uint32_t>   sequence_id,
                                         bool                      ack_requested = true,
                                         std::chrono::milliseconds answer_wait   = std::chrono::milliseconds(150))
{
  e2sm_dapp_e3_control control;
  control.dapp_id         = dapp_id;
  control.ran_function_id = 1;
  control.sequence_id     = sequence_id;
  control.data            = {0x01, 0x02};
  control.ack_requested   = ack_requested;
  control.answer_wait     = answer_wait;
  return control;
}

} // namespace

TEST(dapp_e3_connection_registry, change_handler_hears_of_the_dapps_and_their_functions_only)
{
  dapp::e3::e3_connection_registry registry;
  unsigned                         changes        = 0;
  size_t                           seen_in_call   = 0;
  auto                             count_and_read = [&]() {
    ++changes;
    // The handler may read the registry: no lock of it is held.
    seen_in_call = registry.snapshot().size();
  };
  registry.set_change_handler(count_and_read);

  // An association that has not completed setup is not a dApp yet.
  registry.upsert(make_record(1, std::nullopt, {}, false));
  ASSERT_EQ(0U, changes);
  // Setup complete: a dApp appears.
  registry.upsert(make_record(1, 7, {}));
  ASSERT_EQ(1U, changes);
  ASSERT_EQ(1U, seen_in_call);
  // A first function, then a second subscription to the same function, then another function.
  registry.upsert(make_record(1, 7, {10}));
  ASSERT_EQ(2U, changes);
  registry.upsert(make_record(1, 7, {10, 10}));
  ASSERT_EQ(2U, changes);
  registry.upsert(make_record(1, 7, {11, 10}));
  ASSERT_EQ(3U, changes);
  // The order of the subscriptions, a counter, the telemetry of a subscription and the name are not part of it.
  auto same                                   = make_record(1, 7, {10, 11});
  same.control_requests                       = 9;
  same.dapp_name                              = "renamed";
  same.subscriptions[0].telemetry_identifiers = {1, 2, 3};
  registry.upsert(same);
  ASSERT_EQ(3U, changes);
  // A function less.
  registry.upsert(make_record(1, 7, {11}));
  ASSERT_EQ(4U, changes);

  // An association that never became a dApp leaves silently. A dApp that leaves is a change.
  registry.upsert(make_record(2, std::nullopt, {}, false));
  registry.erase(2);
  registry.erase(99);
  ASSERT_EQ(4U, changes);
  registry.erase(1);
  ASSERT_EQ(5U, changes);
  ASSERT_EQ(0U, seen_in_call);

  // A cleared handler hears no more.
  registry.set_change_handler({});
  registry.upsert(make_record(3, 8, {10}));
  ASSERT_EQ(5U, changes);
}

// The registry has one receiver of the changes: a second one is refused, and the first one keeps hearing of them.
TEST(dapp_e3_connection_registry, a_second_change_handler_is_refused_and_the_first_keeps_hearing)
{
  dapp::e3::e3_connection_registry registry;
  unsigned                         first  = 0;
  unsigned                         second = 0;
  ASSERT_TRUE(registry.set_change_handler([&]() { ++first; }));
  EXPECT_FALSE(registry.set_change_handler([&]() { ++second; }));
  registry.upsert(make_record(1, 7, {10}));
  EXPECT_EQ(1U, first);
  EXPECT_EQ(0U, second);

  // Once the first one cleared its own, another one is taken.
  EXPECT_TRUE(registry.set_change_handler({}));
  EXPECT_TRUE(registry.set_change_handler([&]() { ++second; }));
  registry.erase(1);
  EXPECT_EQ(1U, first);
  EXPECT_EQ(1U, second);
}

TEST(dapp_e2sm_bridge, map_lists_the_dapps_that_completed_setup_and_subscribed_to_a_function)
{
  std::vector<dapp::e3::e3_connection_record> connections = {make_record(1, 9, {10, 3, 10}),
                                                             make_record(2, 4, {10}),
                                                             // No subscription, setup pending, no identifier.
                                                             make_record(3, 5, {}),
                                                             make_record(4, 6, {10}, false),
                                                             make_record(5, std::nullopt, {10})};
  std::vector<e2sm_dapp_e3_subscription>      map         = dapp_e2sm_bridge::make_subscription_map(connections);
  ASSERT_EQ(2U, map.size());
  ASSERT_EQ(4U, map[0].dapp_id);
  ASSERT_EQ((std::vector<uint32_t>{10}), map[0].ran_function_ids);
  ASSERT_EQ(9U, map[1].dapp_id);
  ASSERT_EQ((std::vector<uint32_t>{3, 10}), map[1].ran_function_ids);
}

TEST(dapp_e2sm_bridge, change_of_the_map_reaches_the_observers_within_the_update_and_other_changes_do_not)
{
  scripted_e3_agent agent;
  agent.registry.upsert(make_record(1, 7, {10}));
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());
  counting_observer observer;
  bridge->add_observer(observer);
  ASSERT_EQ(1U, bridge->get_dapp_subscriptions().size());

  // A dApp that connects without subscribing, and a counter of an association, leave the map as it is.
  agent.registry.upsert(make_record(2, 8, {}));
  auto same             = make_record(1, 7, {10});
  same.control_requests = 5;
  agent.registry.upsert(same);
  ASSERT_EQ(0U, observer.nof_changes.load());

  // The observers hear of a change before the update of the registry returns: nothing polls.
  agent.registry.upsert(make_record(2, 8, {10}));
  ASSERT_EQ(1U, observer.nof_changes.load());
  agent.registry.erase(1);
  ASSERT_EQ(2U, observer.nof_changes.load());
  ASSERT_EQ(1U, bridge->get_dapp_subscriptions().size());
  ASSERT_EQ(8U, bridge->get_dapp_subscriptions()[0].dapp_id);
  ASSERT_EQ(2U, bridge->get_metrics().map_changes);

  // A removed observer hears no more.
  bridge->remove_observer(observer);
  agent.registry.erase(2);
  ASSERT_EQ(2U, observer.nof_changes.load());
}

TEST(dapp_e2sm_bridge, report_of_the_e3_agent_reaches_the_observers_with_its_sequence_id)
{
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());
  counting_observer first;
  counting_observer second;
  bridge->add_observer(first);
  bridge->add_observer(second);

  dapp::e3::e3ap_dapp_report_event event;
  event.dapp_identifier         = 7;
  event.ran_function_identifier = 1;
  event.report_data             = {0xaa, 0xbb};
  event.sequence_identifier     = 31;
  agent.report_handler(event);
  event.sequence_identifier.reset();
  agent.report_handler(event);

  for (counting_observer* observer : {&first, &second}) {
    ASSERT_EQ(2U, observer->reports.size());
    ASSERT_EQ(7U, observer->reports[0].dapp_id);
    ASSERT_EQ(1U, observer->reports[0].ran_function_id);
    ASSERT_EQ(31U, observer->reports[0].sequence_id);
    ASSERT_EQ((std::vector<uint8_t>{0xaa, 0xbb}), observer->report_data[0]);
    ASSERT_FALSE(observer->reports[1].sequence_id.has_value());
  }
}

TEST(dapp_e2sm_bridge, control_that_asks_completes_with_the_answer_of_its_dapp)
{
  using dapp::e3::e3ap_xapp_control_status;
  // Declared first: the bridge completes the controls that still wait when it is destroyed.
  outcome_log       log;
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());

  // The control travels with requestAck and a token, and waits.
  bridge->send_xapp_control(make_bridge_control(7, 42), log.completion(0));
  ASSERT_EQ(1U, agent.requests.size());
  ASSERT_EQ(7, agent.requests[0].dapp_identifier);
  ASSERT_EQ(1, agent.requests[0].ran_function_identifier);
  ASSERT_EQ(42U, agent.requests[0].sequence_identifier);
  ASSERT_EQ((std::vector<uint8_t>{0x01, 0x02}), agent.requests[0].data);
  ASSERT_TRUE(agent.requests[0].request_ack);
  ASSERT_NE(0U, agent.requests[0].token);
  ASSERT_EQ(0U, log.count(0));
  ASSERT_EQ(1U, bridge->get_metrics().controls_pending);

  // Applied, with the account of the dApp.
  agent.end(agent.requests[0], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0xa5, 0x5a}));
  ASSERT_EQ(e2sm_dapp_e3_control_result::applied, log.only(0).result);
  ASSERT_EQ((std::vector<uint8_t>{0xa5, 0x5a}), log.only(0).outcome_data);
  ASSERT_EQ(0U, bridge->get_metrics().controls_pending);

  // A second answer to the same control completes nothing and is counted.
  agent.end(agent.requests[0], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0x00}));
  ASSERT_EQ(1U, log.count(0));
  ASSERT_EQ(1U, bridge->get_metrics().late_answers);

  // Refused by the dApp, with its cause, its text and its account.
  bridge->send_xapp_control(make_bridge_control(7, std::nullopt), log.completion(1));
  ASSERT_FALSE(agent.requests[1].sequence_identifier.has_value());
  ASSERT_NE(agent.requests[0].token, agent.requests[1].token);
  dapp::e3::e3ap_control_response refusal;
  refusal.response_code   = dapp::e3::e3ap_response_code::negative;
  refusal.cause           = dapp::e3::e3ap_cause::invalid_request;
  refusal.detail          = "no such knob";
  refusal.control_outcome = {0x0f};
  agent.end(agent.requests[1], e3ap_xapp_control_status::answered, refusal);
  ASSERT_EQ(e2sm_dapp_e3_control_result::rejected, log.only(1).result);
  ASSERT_EQ((std::vector<uint8_t>{0x0f}), log.only(1).outcome_data);
  ASSERT_NE(std::string::npos, log.only(1).detail.find("no such knob"));
  ASSERT_NE(std::string::npos, log.only(1).detail.find(dapp::e3::to_string(dapp::e3::e3ap_cause::invalid_request)));

  // The dApp was gone when the agent came to send the control, or left before it answered.
  bridge->send_xapp_control(make_bridge_control(7, 44), log.completion(2));
  agent.end(agent.requests[2], e3ap_xapp_control_status::not_delivered);
  ASSERT_EQ(e2sm_dapp_e3_control_result::dapp_not_connected, log.only(2).result);
  bridge->send_xapp_control(make_bridge_control(7, 45), log.completion(3));
  agent.end(agent.requests[3], e3ap_xapp_control_status::dapp_disconnected);
  ASSERT_EQ(e2sm_dapp_e3_control_result::dapp_not_connected, log.only(3).result);

  // The agent gave up on the answer.
  bridge->send_xapp_control(make_bridge_control(7, 46), log.completion(4));
  agent.end(agent.requests[4], e3ap_xapp_control_status::unanswered);
  ASSERT_EQ(e2sm_dapp_e3_control_result::timeout, log.only(4).result);

  // An account that the E2AP PDU cannot hold is left out of the outcome. The dApp still applied the control.
  bridge->send_xapp_control(make_bridge_control(7, 47), log.completion(5));
  agent.end(agent.requests[5],
            e3ap_xapp_control_status::answered,
            scripted_e3_agent::positive(std::vector<uint8_t>(dapp_e2sm_bridge::maximum_outcome_bytes + 1, 0x11)));
  ASSERT_EQ(e2sm_dapp_e3_control_result::applied, log.only(5).result);
  ASSERT_TRUE(log.only(5).outcome_data.empty());

  dapp_e2sm_bridge_metrics metrics = bridge->get_metrics();
  ASSERT_EQ(2U, metrics.controls_applied);
  ASSERT_EQ(1U, metrics.controls_rejected);
  ASSERT_EQ(2U, metrics.controls_lost);
  ASSERT_EQ(1U, metrics.controls_expired);
  ASSERT_EQ(0U, metrics.controls_pending);
}

TEST(dapp_e2sm_bridge, control_that_does_not_ask_is_relayed_without_request_ack_and_completes_at_once)
{
  // Declared first: the bridge completes the controls that still wait when it is destroyed.
  outcome_log       log;
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());

  bridge->send_xapp_control(make_bridge_control(7, 42, false), log.completion(0));
  ASSERT_EQ(1U, agent.requests.size());
  ASSERT_FALSE(agent.requests[0].request_ack);
  ASSERT_EQ(e2sm_dapp_e3_control_result::relayed, log.only(0).result);
  ASSERT_EQ(0U, bridge->get_metrics().controls_pending);
  ASSERT_EQ(1U, bridge->get_metrics().controls_relayed);

  // The agent could not deliver it after all: the control was answered already, so this is only counted.
  agent.end(agent.requests[0], dapp::e3::e3ap_xapp_control_status::not_delivered);
  ASSERT_EQ(1U, log.count(0));
  ASSERT_EQ(1U, bridge->get_metrics().controls_lost);
}

TEST(dapp_e2sm_bridge, control_that_the_e3_agent_does_not_take_completes_at_once_with_the_reason)
{
  using dapp::e3::e3ap_xapp_control_admission;
  // Declared first: the bridge completes the controls that still wait when it is destroyed.
  outcome_log       log;
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());
  unsigned          index  = 0;
  for (bool ack_requested : {true, false}) {
    agent.admission = e3ap_xapp_control_admission::dapp_not_connected;
    bridge->send_xapp_control(make_bridge_control(8, 43, ack_requested), log.completion(index));
    ASSERT_EQ(e2sm_dapp_e3_control_result::dapp_not_connected, log.only(index++).result);
    agent.admission = e3ap_xapp_control_admission::overloaded;
    bridge->send_xapp_control(make_bridge_control(7, 44, ack_requested), log.completion(index));
    ASSERT_EQ(e2sm_dapp_e3_control_result::overloaded, log.only(index++).result);
    agent.admission = e3ap_xapp_control_admission::invalid;
    bridge->send_xapp_control(make_bridge_control(7, 45, ack_requested), log.completion(index));
    ASSERT_EQ(e2sm_dapp_e3_control_result::rejected, log.only(index++).result);
  }
  ASSERT_TRUE(agent.requests.empty());
  ASSERT_EQ(0U, bridge->get_metrics().controls_pending);
  ASSERT_EQ(6U, bridge->get_metrics().controls_refused);
}

TEST(dapp_e2sm_bridge, two_controls_in_flight_complete_with_their_own_answers_in_the_order_of_the_answers)
{
  using dapp::e3::e3ap_xapp_control_status;
  // Declared first: the bridge completes the controls that still wait when it is destroyed.
  outcome_log       log;
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());

  // The same sequence identifier on both: the token tells them apart, not the sequence.
  bridge->send_xapp_control(make_bridge_control(7, 42), log.completion(0));
  bridge->send_xapp_control(make_bridge_control(8, 42), log.completion(1));
  ASSERT_EQ(2U, bridge->get_metrics().controls_pending);
  agent.end(agent.requests[1], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0x08}));
  ASSERT_EQ(0U, log.count(0));
  ASSERT_EQ((std::vector<uint8_t>{0x08}), log.only(1).outcome_data);
  agent.end(agent.requests[0], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0x07}));
  ASSERT_EQ((std::vector<uint8_t>{0x07}), log.only(0).outcome_data);
  ASSERT_EQ((std::vector<unsigned>{1, 0}), log.order);
}

TEST(dapp_e2sm_bridge, answer_after_the_wait_of_its_control_is_dropped_and_counted)
{
  using dapp::e3::e3ap_xapp_control_status;
  // Declared first: the bridge completes the controls that still wait when it is destroyed.
  outcome_log       log;
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());

  // The answer comes after the wait, while the control is still in the table: it does not say "applied".
  bridge->send_xapp_control(make_bridge_control(7, 1, true, std::chrono::milliseconds(5)), log.completion(0));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  agent.end(agent.requests[0], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0x01}));
  ASSERT_EQ(e2sm_dapp_e3_control_result::timeout, log.only(0).result);
  ASSERT_TRUE(log.only(0).outcome_data.empty());
  ASSERT_EQ(1U, bridge->get_metrics().late_answers);
  ASSERT_EQ(0U, bridge->get_metrics().controls_applied);

  // The next control clears the table of the controls whose wait is over. Their answers find nothing.
  bridge->send_xapp_control(make_bridge_control(7, 2, true, std::chrono::milliseconds(5)), log.completion(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  bridge->send_xapp_control(make_bridge_control(7, 3), log.completion(2));
  ASSERT_EQ(e2sm_dapp_e3_control_result::timeout, log.only(1).result);
  ASSERT_EQ(1U, bridge->get_metrics().controls_expired);
  ASSERT_EQ(1U, bridge->get_metrics().controls_pending);
  agent.end(agent.requests[1], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0x02}));
  ASSERT_EQ(1U, log.count(1));
  ASSERT_EQ(2U, bridge->get_metrics().late_answers);

  // The control that is in time is not disturbed by any of it.
  agent.end(agent.requests[2], e3ap_xapp_control_status::answered, scripted_e3_agent::positive({0x03}));
  ASSERT_EQ(e2sm_dapp_e3_control_result::applied, log.only(2).result);
}

TEST(dapp_e2sm_bridge, table_of_waiting_controls_is_bounded)
{
  // Declared first: the bridge completes the controls that still wait when it is destroyed.
  outcome_log       log;
  scripted_e3_agent agent;
  auto              bridge = dapp_e2sm_bridge::create(agent.ports());
  for (unsigned index = 0; index != dapp_e2sm_bridge::maximum_pending_controls; ++index) {
    bridge->send_xapp_control(make_bridge_control(7, index + 1, true, std::chrono::seconds(60)), log.completion(index));
  }
  ASSERT_EQ(dapp_e2sm_bridge::maximum_pending_controls, bridge->get_metrics().controls_pending);
  const unsigned extra = dapp_e2sm_bridge::maximum_pending_controls;
  bridge->send_xapp_control(make_bridge_control(7, 9999), log.completion(extra));
  ASSERT_EQ(e2sm_dapp_e3_control_result::overloaded, log.only(extra).result);
  ASSERT_EQ(dapp_e2sm_bridge::maximum_pending_controls, agent.requests.size());

  // An answer frees a place.
  agent.end(agent.requests[0], dapp::e3::e3ap_xapp_control_status::answered, scripted_e3_agent::positive({}));
  bridge->send_xapp_control(make_bridge_control(7, 10000), log.completion(extra + 1));
  ASSERT_EQ(0U, log.count(extra + 1));
  ASSERT_EQ(dapp_e2sm_bridge::maximum_pending_controls, bridge->get_metrics().controls_pending);
}

TEST(dapp_e2sm_bridge, detached_bridge_answers_as_a_node_without_dapps_and_leaves_the_e3_agent_alone)
{
  scripted_e3_agent agent;
  agent.registry.upsert(make_record(1, 7, {10}));
  outcome_log log;
  auto        bridge = dapp_e2sm_bridge::create(agent.ports());
  ASSERT_TRUE(static_cast<bool>(agent.report_handler));
  ASSERT_TRUE(static_cast<bool>(agent.control_end_handler));
  ASSERT_TRUE(agent.change_handler_set);

  // A control that waits is completed by the detach, once.
  bridge->send_xapp_control(make_bridge_control(7, 1), log.completion(0));
  auto late_end = agent.control_end_handler;
  bridge->detach();
  ASSERT_EQ(e2sm_dapp_e3_control_result::dapp_not_connected, log.only(0).result);
  ASSERT_FALSE(static_cast<bool>(agent.report_handler));
  ASSERT_FALSE(static_cast<bool>(agent.control_end_handler));
  ASSERT_FALSE(agent.change_handler_set);
  ASSERT_TRUE(bridge->get_dapp_subscriptions().empty());

  // An answer that was on its way when the bridge detached finds nothing.
  dapp::e3::e3ap_xapp_control_response_event event;
  event.token    = agent.requests[0].token;
  event.response = scripted_e3_agent::positive({0x01});
  late_end(event);
  ASSERT_EQ(1U, log.count(0));

  for (bool ack_requested : {true, false}) {
    e2sm_dapp_e3_control_result result = e2sm_dapp_e3_control_result::relayed;
    bridge->send_xapp_control(make_bridge_control(7, 1, ack_requested),
                              [&result](e2sm_dapp_e3_control_outcome outcome) { result = outcome.result; });
    ASSERT_EQ(e2sm_dapp_e3_control_result::dapp_not_connected, result);
  }
  ASSERT_EQ(1U, agent.requests.size());
  bridge->detach();

  // An event that outlives the bridge finds it gone.
  bridge.reset();
  late_end(event);
}

#ifdef DAPP_TEST_CATALOG

namespace {

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

/// dApp that speaks E3AP over a one-to-one SCTP association.
class sctp_dapp
{
public:
  explicit sctp_dapp(uint16_t port)
  {
    descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_SCTP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port   = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    connected = descriptor >= 0 and ::connect(descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    // Longer than the initial retransmission timeout of SCTP, after which a first message may arrive.
    timeval timeout{5, 0};
    ::setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  }
  ~sctp_dapp() { close(); }

  void close()
  {
    if (descriptor >= 0) {
      ::close(descriptor);
      descriptor = -1;
    }
  }

  bool ok() const { return connected; }

  bool send(const e3ap_pdu& pdu)
  {
    auto encoded = e3ap_asn1_codec::encode(pdu);
    return encoded and ::send(descriptor, encoded.value->data(), encoded.value->size(), MSG_NOSIGNAL) ==
                           static_cast<ssize_t>(encoded.value->size());
  }

  /// Returns the next PDU, whatever it is.
  std::optional<e3ap_pdu> receive()
  {
    std::vector<uint8_t> chunk(64 * 1024);
    std::vector<uint8_t> message;
    while (true) {
      iovec  vector{chunk.data(), chunk.size()};
      msghdr header{};
      header.msg_iov         = &vector;
      header.msg_iovlen      = 1;
      const ssize_t received = ::recvmsg(descriptor, &header, 0);
      if (received <= 0) {
        return std::nullopt;
      }
      if ((header.msg_flags & MSG_NOTIFICATION) != 0) {
        continue;
      }
      message.insert(message.end(), chunk.begin(), chunk.begin() + received);
      if ((header.msg_flags & MSG_EOR) != 0) {
        break;
      }
    }
    auto decoded = e3ap_asn1_codec::decode(message);
    if (not decoded) {
      ADD_FAILURE() << decoded.detail;
      return std::nullopt;
    }
    return std::move(*decoded.value);
  }

  /// Returns the next E3-XAppControlAction with the PDU that carried it.
  std::optional<std::pair<uint32_t, e3ap_xapp_control_action>> receive_control()
  {
    while (true) {
      std::optional<e3ap_pdu> pdu = receive();
      if (not pdu) {
        return std::nullopt;
      }
      if (auto* action = std::get_if<e3ap_xapp_control_action>(&pdu->message)) {
        return std::make_pair(pdu->id, *action);
      }
    }
  }

  /// Answers the xApp control that the PDU with the given identifier carried.
  bool answer(uint32_t                        control_pdu_id,
              const e3ap_xapp_control_action& action,
              std::vector<uint8_t>            outcome,
              std::optional<e3ap_cause>       refusal = std::nullopt,
              std::string                     detail  = {})
  {
    e3ap_control_response response;
    response.request_id              = control_pdu_id;
    response.dapp_identifier         = action.dapp_identifier;
    response.ran_function_identifier = action.ran_function_identifier;
    response.control_identifier      = 1;
    response.response_code           = refusal ? e3ap_response_code::negative : e3ap_response_code::positive;
    response.cause                   = refusal;
    response.detail                  = std::move(detail);
    response.control_outcome         = std::move(outcome);
    e3ap_pdu pdu;
    pdu.id      = control_pdu_id;
    pdu.message = response;
    return send(pdu);
  }

  /// Subscribes to the telemetry function, which puts the dApp on the map.
  std::optional<uint16_t> subscribe(uint16_t dapp_id)
  {
    e3ap_subscription_request request;
    request.dapp_identifier         = dapp_id;
    request.ran_function_identifier = e3ap_ran_function_telemetry;
    request.telemetry_identifiers   = {telemetry_id_pusch_crc};
    e3ap_pdu pdu;
    pdu.id      = next_pdu_id++;
    pdu.message = request;
    if (not send(pdu)) {
      return std::nullopt;
    }
    auto response = receive_as<e3ap_subscription_response>();
    if (not response or response->response_code != e3ap_response_code::positive) {
      return std::nullopt;
    }
    return response->subscription_id;
  }

  /// Sends the request that removes a subscription. The response is left to the caller.
  bool send_unsubscribe(uint16_t dapp_id, uint16_t subscription_id)
  {
    e3ap_subscription_delete request;
    request.dapp_identifier = dapp_id;
    request.subscription_id = subscription_id;
    e3ap_pdu pdu;
    pdu.id      = next_pdu_id++;
    pdu.message = request;
    return send(pdu);
  }

  template <typename T>
  std::optional<T> receive_as()
  {
    std::vector<uint8_t> chunk(64 * 1024);
    while (true) {
      std::vector<uint8_t> message;
      while (true) {
        iovec  vector{chunk.data(), chunk.size()};
        msghdr header{};
        header.msg_iov         = &vector;
        header.msg_iovlen      = 1;
        const ssize_t received = ::recvmsg(descriptor, &header, 0);
        if (received <= 0) {
          return std::nullopt;
        }
        if ((header.msg_flags & MSG_NOTIFICATION) != 0) {
          continue;
        }
        message.insert(message.end(), chunk.begin(), chunk.begin() + received);
        if ((header.msg_flags & MSG_EOR) != 0) {
          break;
        }
      }
      auto decoded = e3ap_asn1_codec::decode(message);
      if (not decoded) {
        ADD_FAILURE() << decoded.detail;
        return std::nullopt;
      }
      if (auto* body = std::get_if<T>(&decoded.value->message)) {
        return *body;
      }
    }
  }

  std::optional<uint16_t> setup()
  {
    e3ap_pdu pdu;
    pdu.id = 1;
    e3ap_setup_request request;
    request.dapp_name    = "e2sm-dapp-test";
    request.dapp_version = "0.0.1";
    request.vendor       = "OCUDU";
    request.capabilities = e3ap_capabilities{};
    pdu.message          = request;
    if (not send(pdu)) {
      return std::nullopt;
    }
    auto response = receive_as<e3ap_setup_response>();
    if (not response or response->response_code != e3ap_response_code::positive) {
      return std::nullopt;
    }
    return response->dapp_identifier;
  }

private:
  int      descriptor  = -1;
  bool     connected   = false;
  uint32_t next_pdu_id = 100;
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

std::unique_ptr<instance_manager> make_manager()
{
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  return std::make_unique<instance_manager>(DAPP_TEST_CATALOG, host, api, 32);
}

std::shared_ptr<portable_data_store> make_store()
{
  portable_data_store_config config;
  config.maximum_subscriptions  = 16;
  config.maximum_retained_bytes = 64 * 1024 * 1024;
  config.maximum_object_bytes   = 4 * 1024 * 1024;
  config.maximum_metadata_bytes = 64 * 1024;
  config.minimum_chunk_bytes    = 4 * 1024;
  config.maximum_chunk_bytes    = 64 * 1024;
  config.minimum_lease_us       = 100'000;
  config.maximum_lease_us       = 10'000'000;
  auto created                  = portable_data_store::create(config);
  EXPECT_TRUE(created.first) << created.second;
  return created.first;
}

/// DU E2 agent with a scripted RIC, on the bridge of an E3AP endpoint.
struct e2_node {
  static constexpr uint16_t ran_function_id = 255;

  void start(std::shared_ptr<e2sm_dapp_e3_bridge> bridge, unsigned du_id)
  {
    e2ap_config cfg       = config_helpers::make_default_e2ap_config();
    cfg.gnb_du_id         = static_cast<gnb_du_id_t>(du_id);
    cfg.e2sm_dapp_enabled = true;
    factory               = timer_factory{timers, task_worker};
    auto collector        = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
    e2agent = create_e2_du_agent(cfg,
                                 e2ap_dependencies{.e2_client                      = ric,
                                                   .e2_metrics_var                 = &du_metrics,
                                                   .f1ap_ue_id_translator          = &f1ap_ue_id_mapper,
                                                   .du_configurator                = &du_configurator,
                                                   .timers                         = factory,
                                                   .e2_exec                        = task_worker,
                                                   .node_component_config_provider = std::move(collector),
                                                   .logger         = ocudulog::fetch_basic_logger("TEST"),
                                                   .dapp_e3_bridge = std::move(bridge)});
    task_worker.run_pending_tasks();
    e2agent->start();
    task_worker.run_pending_tasks();
    ASSERT_FALSE(ric.tx_pdus.empty());
    e2_message setup_response = generate_e2_setup_response(get_transaction_id(ric.tx_pdus.back().pdu).value());
    setup_response.pdu.successful_outcome()
        .value.e2setup_resp()
        ->ran_functions_accepted[0]
        ->ran_function_id_item()
        .ran_function_id = ran_function_id;
    from_ric(setup_response);
    ASSERT_TRUE(e2agent->is_ric_connected());
    ric.tx_pdus.clear();
  }

  void from_ric(const e2_message& msg)
  {
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
  }

  /// Runs the E2 executor until the RIC has received the given number of PDUs.
  bool ric_received(size_t nof_pdus, std::chrono::milliseconds limit = std::chrono::seconds(5))
  {
    return wait_until(
        [&]() {
          task_worker.run_pending_tasks();
          return ric.tx_pdus.size() >= nof_pdus;
        },
        limit);
  }

  /// Runs the E2 executor without sleeping until the RIC has received a PDU, and returns when it did.
  std::optional<std::chrono::steady_clock::time_point> spin_until_ric_received()
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ric.tx_pdus.empty()) {
      task_worker.run_pending_tasks();
      if (std::chrono::steady_clock::now() > deadline) {
        return std::nullopt;
      }
    }
    return std::chrono::steady_clock::now();
  }

  /// Advances the timers of the E2 agent, which include the wait of a control for its outcome.
  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      task_worker.run_pending_tasks();
    }
  }

  /// Acknowledges the given RIC Service Update, so that the next change is announced at once.
  void acknowledge_service_update(const e2_message& update)
  {
    e2_message ack;
    ack.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_RIC_SERVICE_UPD);
    ack.pdu.successful_outcome().value.ric_service_upd_ack()->transaction_id =
        update.pdu.init_msg().value.ric_service_upd()->transaction_id;
    from_ric(ack);
  }

  bool only_pdu_is(e2ap_pdu_c::types_opts::options type) const
  {
    return ric.tx_pdus.size() == 1 and ric.tx_pdus[0].pdu.type().value == type;
  }

  timer_manager                  timers;
  manual_task_worker             task_worker{256};
  timer_factory                  factory;
  recording_e2_connection_client ric;
  dummy_e2_du_metrics            du_metrics;
  dummy_f1ap_ue_id_translator    f1ap_ue_id_mapper;
  dummy_du_configurator          du_configurator;
  std::unique_ptr<e2_agent>      e2agent;
};

struct control_params {
  uint64_t               dapp_id     = 0;
  uint64_t               e3_function = 1;
  std::optional<int64_t> sequence_id = 31;
  std::vector<uint8_t>   data        = {0x01, 0x02, 0x03};
  std::optional<bool>    ack_request = true;
  uint32_t               requestor   = 3;
};

e2_message make_control(const control_params& p)
{
  e2sm_dapp_ctrl_hdr_s hdr;
  auto&                h = hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1();
  h.ran_function_id      = p.e3_function;
  h.dapp_id              = p.dapp_id;
  if (p.sequence_id.has_value()) {
    h.sequence_id_present = true;
    h.sequence_id         = *p.sequence_id;
  }
  e2sm_dapp_ctrl_msg_s ctrl_msg;
  auto&                m = ctrl_msg.ric_ctrl_msg_formats.ctrl_msg_format1();
  m.data.assign(p.data.begin(), p.data.end());
  m.data_size = static_cast<uint16_t>(p.data.size());

  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  ric_ctrl_request_s& req              = msg.pdu.init_msg().value.ric_ctrl_request();
  req->ran_function_id                 = e2_node::ran_function_id;
  req->ric_request_id.ric_requestor_id = p.requestor;
  req->ric_ctrl_hdr                    = pack_dapp(hdr);
  req->ric_ctrl_msg                    = pack_dapp(ctrl_msg);
  if (p.ack_request.has_value()) {
    req->ric_ctrl_ack_request_present = true;
    req->ric_ctrl_ack_request.value   = *p.ack_request ? ric_ctrl_ack_request_e::ack : ric_ctrl_ack_request_e::no_ack;
  }
  return msg;
}

e2sm_dapp_ctrl_outcome_format1_s outcome_of(const e2_message& msg)
{
  const byte_buffer& packed = msg.pdu.type().value == e2ap_pdu_c::types_opts::successful_outcome
                                  ? msg.pdu.successful_outcome().value.ric_ctrl_ack()->ric_ctrl_outcome
                                  : msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail()->ric_ctrl_outcome;
  return unpack_dapp<e2sm_dapp_ctrl_outcome_s>(packed).ric_ctrl_outcome_formats.ctrl_outcome_format1();
}

std::vector<uint8_t> bytes_of(const asn1::unbounded_octstring<true>& octets)
{
  return std::vector<uint8_t>(octets.begin(), octets.end());
}

/// Prints a distribution of durations in microseconds and returns its median.
double report_distribution(const char* name, std::vector<double> us)
{
  std::sort(us.begin(), us.end());
  auto         at   = [&us](double q) { return us[std::min(us.size() - 1, static_cast<size_t>(q * us.size()))]; };
  const double mean = std::accumulate(us.begin(), us.end(), 0.0) / us.size();
  std::printf("[ LATENCY  ] %-44s n=%zu min=%.0f p50=%.0f mean=%.0f p90=%.0f p99=%.0f max=%.0f us\n",
              name,
              us.size(),
              us.front(),
              at(0.50),
              mean,
              at(0.90),
              at(0.99),
              us.back());
  std::fflush(stdout);
  return at(0.50);
}

} // namespace

/// E3AP endpoint with dApps on SCTP on one side, and a DU E2 agent with a scripted RIC on the other.
class e2sm_dapp_e3_loop_test : public ::testing::Test
{
protected:
  void SetUp() override
  {
    OCUDU_SKIP_WITHOUT_SCTP();
    ocudulog::init();
    manager     = make_manager();
    agent       = std::make_unique<embedded_agent>(*manager, 8, 32);
    store       = make_store();
    connections = std::make_shared<e3_connection_registry>();
    management  = std::make_unique<management_service>(*agent, store, connections);

    e3ap_sctp_server_config e3_config;
    e3_config.transport.port         = 0;
    e3_config.transport.idle_timeout = std::chrono::seconds(5);
    // Longer than any bound that a test sets on a change or on a control: nothing here waits for a tick.
    e3_config.transport.timer_period = std::chrono::milliseconds(500);
    e3_config.setup_timeout          = std::chrono::milliseconds(5000);
    auto created                     = e3ap_sctp_server::create(management.get(), store, e3_config, connections);
    ASSERT_TRUE(created) << created.detail;
    e3_server = std::move(created.server);
    bridge    = dapp_e2sm_bridge::create(*e3_server, connections);
    node.start(bridge, 1);
  }

  void TearDown() override
  {
    if (!e3_server) {
      return;
    }
    node.e2agent.reset();
    bridge->detach();
    e3_server->stop();
    ocudulog::flush();
  }

  void subscribe(uint32_t requestor_id, int64_t style)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
    ric_sub_request_s& req                            = msg.pdu.init_msg().value.ric_sub_request();
    req->ran_function_id                              = e2_node::ran_function_id;
    req->ric_request_id.ric_requestor_id              = requestor_id;
    req->ric_sub_details.ric_event_trigger_definition = pack_dapp(e2sm_dapp_event_trigger_s{});
    req->ric_sub_details.ric_action_to_be_setup_list.resize(1);
    ric_action_to_be_setup_item_s& action =
        req->ric_sub_details.ric_action_to_be_setup_list[0]->ric_action_to_be_setup_item();
    action.ric_action_id   = 1;
    action.ric_action_type = ric_action_type_e::report;
    e2sm_dapp_action_definition_s def;
    def.ric_style_type           = style;
    action.ric_action_definition = pack_dapp(def);
    node.from_ric(msg);
    ASSERT_EQ(1U, node.ric.tx_pdus.size());
    ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, node.ric.tx_pdus[0].pdu.type().value);
    node.ric.tx_pdus.clear();
  }

  /// Connects a dApp and returns its identifier.
  uint16_t connect(sctp_dapp& dapp)
  {
    EXPECT_TRUE(dapp.ok());
    std::optional<uint16_t> dapp_id = dapp.setup();
    EXPECT_TRUE(dapp_id.has_value());
    return dapp_id.value_or(0);
  }

  std::unique_ptr<instance_manager>       manager;
  std::unique_ptr<embedded_agent>         agent;
  std::shared_ptr<portable_data_store>    store;
  std::shared_ptr<e3_connection_registry> connections;
  std::unique_ptr<management_service>     management;
  std::unique_ptr<e3ap_sctp_server>       e3_server;
  std::shared_ptr<dapp_e2sm_bridge>       bridge;
  e2_node                                 node;
};

TEST_F(e2sm_dapp_e3_loop_test, dapp_report_reaches_the_ric_and_its_control_is_acknowledged_with_what_the_dapp_did)
{
  subscribe(1, 1);
  subscribe(2, 2);
  auto& ric = node.ric;

  // A dApp connects. Its setup alone leaves the map as it is.
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);
  ASSERT_NE(0, dapp_id);

  // Its E3 subscription puts it on the map: a RIC Service Update, and the map to the style 2 subscriber.
  ASSERT_TRUE(dapp.subscribe(dapp_id).has_value());
  ASSERT_TRUE(node.ric_received(2));
  bool update_seen = false;
  bool map_seen    = false;
  for (const e2_message& msg : ric.tx_pdus) {
    if (msg.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd) {
      const ran_function_item_s& item =
          msg.pdu.init_msg().value.ric_service_upd()->ran_functions_modified[0].value().ran_function_item();
      ASSERT_EQ(2, item.ran_function_revision);
      auto        def = unpack_dapp<e2sm_dapp_ran_function_definition_s>(item.ran_function_definition);
      const auto& map = def.ran_function_definition_ctrl.ric_ctrl_style_list[0].dapp_e3_subscriptions;
      ASSERT_EQ(1U, map.size());
      ASSERT_EQ(dapp_id, map[0].dapp_id);
      ASSERT_EQ(e3ap_ran_function_telemetry, map[0].subscribed_e3_ran_functions[0]);
      update_seen = true;
    } else {
      const ric_ind_s& ind = msg.pdu.init_msg().value.ric_ind();
      ASSERT_EQ(2U, ind->ric_request_id.ric_requestor_id);
      auto ind_msg = unpack_dapp<e2sm_dapp_ind_msg_s>(ind->ric_ind_msg);
      ASSERT_EQ(dapp_id, ind_msg.ric_ind_msg_formats.ind_msg_format2().dapp_e3_subscriptions[0].dapp_id);
      map_seen = true;
    }
  }
  ASSERT_TRUE(update_seen);
  ASSERT_TRUE(map_seen);
  const e2_message first_update = *std::find_if(ric.tx_pdus.begin(), ric.tx_pdus.end(), [](const e2_message& msg) {
    return msg.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd;
  });
  ric.tx_pdus.clear();

  // The dApp reports. The report is a RIC Indication to the style 1 subscriber, with its data and sequence identifier.
  e3ap_dapp_report report;
  report.dapp_identifier         = dapp_id;
  report.ran_function_identifier = 1;
  report.report_data             = {0xde, 0xad, 0xbe, 0xef};
  report.sequence_identifier     = 31;
  e3ap_pdu pdu;
  pdu.id      = 11;
  pdu.message = report;
  ASSERT_TRUE(dapp.send(pdu));
  ASSERT_TRUE(node.ric_received(1));
  ASSERT_EQ(1U, ric.tx_pdus.size());
  const ric_ind_s& ind = ric.tx_pdus[0].pdu.init_msg().value.ric_ind();
  ASSERT_EQ(1U, ind->ric_request_id.ric_requestor_id);
  auto ind_hdr = unpack_dapp<e2sm_dapp_ind_hdr_s>(ind->ric_ind_hdr);
  ASSERT_EQ(dapp_id, ind_hdr.ric_ind_hdr_formats.ind_hdr_format1().dapp_id);
  ASSERT_EQ(1U, ind_hdr.ric_ind_hdr_formats.ind_hdr_format1().ran_function_id);
  ASSERT_EQ(31, ind_hdr.ric_ind_hdr_formats.ind_hdr_format1().sequence_id);
  auto ind_msg = unpack_dapp<e2sm_dapp_ind_msg_s>(ind->ric_ind_msg);
  ASSERT_EQ((std::vector<uint8_t>{0xde, 0xad, 0xbe, 0xef}),
            static_cast<const std::vector<uint8_t>&>(ind_msg.ric_ind_msg_formats.ind_msg_format1().data));
  ric.tx_pdus.clear();

  // The xApp answers with a control that echoes the report. The dApp receives it as an E3-XAppControlAction that
  // asks for its answer.
  node.from_ric(make_control({.dapp_id = dapp_id}));
  auto control = dapp.receive_control();
  ASSERT_TRUE(control.has_value());
  ASSERT_EQ(dapp_id, control->second.dapp_identifier);
  ASSERT_EQ(1U, control->second.ran_function_identifier);
  ASSERT_EQ((std::vector<uint8_t>{0x01, 0x02, 0x03}), control->second.xapp_control_data);
  ASSERT_EQ(31U, control->second.sequence_identifier);
  ASSERT_TRUE(control->second.request_ack);

  // The RIC hears nothing until the dApp has answered.
  ASSERT_FALSE(node.ric_received(1, std::chrono::milliseconds(30)));
  ASSERT_EQ(1U, bridge->get_metrics().controls_pending);
  ASSERT_TRUE(dapp.answer(control->first, control->second, {0xa5, 0x5a}));

  // The acknowledge carries what the dApp did, and the sequence identifier of the procedure.
  ASSERT_TRUE(node.ric_received(1));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::successful_outcome));
  auto outcome = outcome_of(ric.tx_pdus[0]);
  ASSERT_EQ(31, outcome.sequence_id);
  ASSERT_TRUE(outcome.e3_ctrl_outcome_present);
  ASSERT_EQ((std::vector<uint8_t>{0xa5, 0x5a}), bytes_of(outcome.e3_ctrl_outcome));
  ASSERT_EQ(1U, bridge->get_metrics().controls_applied);
  ric.tx_pdus.clear();

  // A control for a dApp that is not connected fails at once.
  node.from_ric(make_control({.dapp_id = static_cast<uint16_t>(dapp_id + 1U), .sequence_id = 32}));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::unsuccessful_outcome));
  ASSERT_EQ(cause_ric_request_e::sys_not_ready,
            ric.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail()->cause.ric_request().value);
  ric.tx_pdus.clear();

  // The RIC acknowledges the first update, and the dApp leaves: the next update and an empty map follow.
  node.acknowledge_service_update(first_update);
  dapp.close();
  ASSERT_TRUE(node.ric_received(2));
  for (const e2_message& msg : ric.tx_pdus) {
    if (msg.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
      auto last_map = unpack_dapp<e2sm_dapp_ind_msg_s>(msg.pdu.init_msg().value.ric_ind()->ric_ind_msg);
      ASSERT_EQ(0U, last_map.ric_ind_msg_formats.ind_msg_format2().dapp_e3_subscriptions.size());
    } else {
      ASSERT_EQ(3,
                msg.pdu.init_msg()
                    .value.ric_service_upd()
                    ->ran_functions_modified[0]
                    .value()
                    .ran_function_item()
                    .ran_function_revision);
    }
  }
}

TEST_F(e2sm_dapp_e3_loop_test, control_that_the_dapp_refuses_is_a_ric_control_failure_with_its_account)
{
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);

  node.from_ric(make_control({.dapp_id = dapp_id, .sequence_id = 77}));
  auto control = dapp.receive_control();
  ASSERT_TRUE(control.has_value());
  ASSERT_TRUE(dapp.answer(control->first, control->second, {0x0b, 0xad}, e3ap_cause::invalid_request, "no such knob"));

  ASSERT_TRUE(node.ric_received(1));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::unsuccessful_outcome));
  const ric_ctrl_fail_s& fail = node.ric.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(cause_c::types_opts::ric_request, fail->cause.type().value);
  ASSERT_EQ(cause_ric_request_e::ctrl_failed_to_execute, fail->cause.ric_request().value);
  auto outcome = outcome_of(node.ric.tx_pdus[0]);
  ASSERT_EQ(77, outcome.sequence_id);
  ASSERT_EQ((std::vector<uint8_t>{0x0b, 0xad}), bytes_of(outcome.e3_ctrl_outcome));
  ASSERT_EQ(1U, bridge->get_metrics().controls_rejected);
}

TEST_F(e2sm_dapp_e3_loop_test, control_without_ack_request_reaches_the_dapp_without_request_ack_and_is_not_answered)
{
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);

  // Relayed, and answered by nothing.
  node.from_ric(make_control({.dapp_id = dapp_id, .ack_request = false}));
  auto control = dapp.receive_control();
  ASSERT_TRUE(control.has_value());
  ASSERT_FALSE(control->second.request_ack);
  ASSERT_EQ(31U, control->second.sequence_identifier);
  ASSERT_FALSE(node.ric_received(1, std::chrono::milliseconds(50)));
  ASSERT_EQ(0U, bridge->get_metrics().controls_pending);
  ASSERT_EQ(1U, bridge->get_metrics().controls_relayed);

  // An answer that the dApp sends all the same reaches nobody.
  ASSERT_TRUE(dapp.answer(control->first, control->second, {0x01}));
  ASSERT_TRUE(wait_until([&]() { return e3_server->metrics().xapp_control_responses_unmatched == 1; }));
  ASSERT_FALSE(node.ric_received(1, std::chrono::milliseconds(20)));

  // A control that cannot be relayed fails whatever the request asked.
  node.from_ric(make_control({.dapp_id = static_cast<uint16_t>(dapp_id + 1U), .ack_request = false}));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::unsuccessful_outcome));
}

TEST_F(e2sm_dapp_e3_loop_test, control_without_sequence_id_travels_with_an_assigned_one_and_is_answered_without_one)
{
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);

  for (std::optional<int64_t> sequence_id : {std::optional<int64_t>{}, std::optional<int64_t>{0}}) {
    node.ric.tx_pdus.clear();
    node.from_ric(make_control({.dapp_id = dapp_id, .sequence_id = sequence_id}));
    auto control = dapp.receive_control();
    ASSERT_TRUE(control.has_value());
    // E3AP requires a sequence identifier, so the E3 agent assigns one. The answer is matched without it.
    ASSERT_TRUE(control->second.sequence_identifier.has_value());
    ASSERT_NE(0U, *control->second.sequence_identifier);
    ASSERT_TRUE(control->second.request_ack);
    ASSERT_TRUE(dapp.answer(control->first, control->second, {0x5e}));
    ASSERT_TRUE(node.ric_received(1));
    ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::successful_outcome));
    auto outcome = outcome_of(node.ric.tx_pdus[0]);
    // The xApp gave no sequence identifier, so its outcome names none.
    ASSERT_FALSE(outcome.sequence_id_present);
    ASSERT_EQ((std::vector<uint8_t>{0x5e}), bytes_of(outcome.e3_ctrl_outcome));
  }
}

TEST_F(e2sm_dapp_e3_loop_test, dapp_that_disconnects_before_it_answers_fails_the_control_without_waiting_for_the_timer)
{
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);

  node.from_ric(make_control({.dapp_id = dapp_id}));
  ASSERT_TRUE(dapp.receive_control().has_value());
  ASSERT_TRUE(node.ric.tx_pdus.empty());
  dapp.close();

  // No timer of the E2 agent runs here: the failure is the news of the disconnect.
  ASSERT_TRUE(node.ric_received(1));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::unsuccessful_outcome));
  ASSERT_EQ(cause_ric_request_e::sys_not_ready,
            node.ric.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail()->cause.ric_request().value);
  ASSERT_EQ(31, outcome_of(node.ric.tx_pdus[0]).sequence_id);
  ASSERT_EQ(1U, bridge->get_metrics().controls_lost);
  ASSERT_EQ(1U, e3_server->metrics().xapp_controls_unanswered);

  // The timer of the control finds it answered.
  node.ric.tx_pdus.clear();
  node.tick(200);
  ASSERT_TRUE(node.ric.tx_pdus.empty());
}

TEST_F(e2sm_dapp_e3_loop_test, answer_after_the_timeout_is_dropped_and_counted_and_the_control_is_answered_once)
{
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);

  // The dApp is slow twice. Each control ends in one RIC Control Failure when its timer expires.
  std::vector<std::pair<uint32_t, e3ap_xapp_control_action>> controls;
  for (int64_t sequence_id : {41, 42}) {
    node.ric.tx_pdus.clear();
    node.from_ric(make_control({.dapp_id = dapp_id, .sequence_id = sequence_id}));
    auto control = dapp.receive_control();
    ASSERT_TRUE(control.has_value());
    controls.push_back(*control);
    node.tick(149);
    ASSERT_TRUE(node.ric.tx_pdus.empty());
    node.tick(2);
    ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::unsuccessful_outcome));
    ASSERT_EQ(cause_ric_request_e::ctrl_timer_expired,
              node.ric.tx_pdus[0].pdu.unsuccessful_outcome().value.ric_ctrl_fail()->cause.ric_request().value);
    ASSERT_EQ(sequence_id, outcome_of(node.ric.tx_pdus[0]).sequence_id);
  }
  node.ric.tx_pdus.clear();

  // The answer to the first comes while the bridge still holds the control (the timers of this test run ahead of
  // the clock): the E2 agent finds the control answered and drops it.
  ASSERT_TRUE(dapp.answer(controls[0].first, controls[0].second, {0x01}));
  ASSERT_TRUE(wait_until([&]() { return e3_server->metrics().xapp_control_responses_received == 1; }));
  ASSERT_FALSE(node.ric_received(1, std::chrono::milliseconds(20)));

  // The answer to the second comes after the wait by the clock too: the bridge drops and counts it.
  std::this_thread::sleep_for(std::chrono::milliseconds(170));
  ASSERT_TRUE(dapp.answer(controls[1].first, controls[1].second, {0x02}));
  ASSERT_TRUE(wait_until([&]() { return bridge->get_metrics().late_answers == 1; }));
  ASSERT_FALSE(node.ric_received(1, std::chrono::milliseconds(20)));
  ASSERT_EQ(0U, bridge->get_metrics().controls_pending);

  // The dApp is served as before.
  node.from_ric(make_control({.dapp_id = dapp_id, .sequence_id = 43}));
  auto control = dapp.receive_control();
  ASSERT_TRUE(control.has_value());
  ASSERT_TRUE(dapp.answer(control->first, control->second, {0x03}));
  ASSERT_TRUE(node.ric_received(1));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::successful_outcome));
  ASSERT_EQ((std::vector<uint8_t>{0x03}), bytes_of(outcome_of(node.ric.tx_pdus[0]).e3_ctrl_outcome));
}

TEST_F(e2sm_dapp_e3_loop_test, two_controls_in_flight_to_two_dapps_are_acknowledged_in_the_order_of_the_answers)
{
  // An E2 agent runs its RIC controls one after the other, so two controls are in flight only from two E2 nodes:
  // here the two nodes of a co-located gNB that serve the function on the same E3 agent.
  e2_node second;
  second.start(bridge, 2);

  sctp_dapp dapp_a(e3_server->port());
  sctp_dapp dapp_b(e3_server->port());
  uint16_t  id_a = connect(dapp_a);
  uint16_t  id_b = connect(dapp_b);
  ASSERT_NE(id_a, id_b);

  // Both xApps use the same sequence identifier and the same RIC request.
  node.from_ric(make_control({.dapp_id = id_a, .sequence_id = 9, .data = {0xaa}}));
  second.from_ric(make_control({.dapp_id = id_b, .sequence_id = 9, .data = {0xbb}}));
  auto control_a = dapp_a.receive_control();
  auto control_b = dapp_b.receive_control();
  ASSERT_TRUE(control_a.has_value());
  ASSERT_TRUE(control_b.has_value());
  ASSERT_EQ((std::vector<uint8_t>{0xaa}), control_a->second.xapp_control_data);
  ASSERT_EQ((std::vector<uint8_t>{0xbb}), control_b->second.xapp_control_data);
  ASSERT_EQ(2U, bridge->get_metrics().controls_pending);

  // The second dApp answers first: its node is acknowledged, and the first node still waits.
  ASSERT_TRUE(dapp_b.answer(control_b->first, control_b->second, {0x0b}));
  ASSERT_TRUE(second.ric_received(1));
  ASSERT_TRUE(second.only_pdu_is(e2ap_pdu_c::types_opts::successful_outcome));
  ASSERT_EQ((std::vector<uint8_t>{0x0b}), bytes_of(outcome_of(second.ric.tx_pdus[0]).e3_ctrl_outcome));
  ASSERT_FALSE(node.ric_received(1, std::chrono::milliseconds(20)));

  // The first dApp refuses: its node gets the failure with its own account.
  ASSERT_TRUE(dapp_a.answer(control_a->first, control_a->second, {0x0a}, e3ap_cause::invalid_request, "no"));
  ASSERT_TRUE(node.ric_received(1));
  ASSERT_TRUE(node.only_pdu_is(e2ap_pdu_c::types_opts::unsuccessful_outcome));
  ASSERT_EQ((std::vector<uint8_t>{0x0a}), bytes_of(outcome_of(node.ric.tx_pdus[0]).e3_ctrl_outcome));
  ASSERT_EQ(1U, second.ric.tx_pdus.size());
  second.e2agent.reset();
}

TEST_F(e2sm_dapp_e3_loop_test, change_of_the_dapp_map_reaches_the_ric_without_a_polling_delay)
{
  // The E3 agent of this test ticks every 500 ms, and nothing polls the registry: a change that reaches the RIC
  // sooner than that is carried by the events alone.
  sctp_dapp dapp(e3_server->port());
  uint16_t  dapp_id = connect(dapp);
  // The observer leaves the bridge however the test ends.
  struct attached_observer : counting_observer {
    explicit attached_observer(dapp_e2sm_bridge& bridge_) : bridge(bridge_) { bridge.add_observer(*this); }
    ~attached_observer() override { bridge.remove_observer(*this); }
    dapp_e2sm_bridge& bridge;
  } observer(*bridge);

  std::vector<double> to_observer_us;
  std::vector<double> to_ric_us;
  uint16_t            last_subscription_id = 0;
  for (unsigned round = 0; round != 10; ++round) {
    // On the map, then off it: each is a change, a RIC Service Update with the next revision.
    for (bool on : {true, false}) {
      node.ric.tx_pdus.clear();
      const unsigned changes_before = observer.nof_changes.load();
      const auto     sent           = std::chrono::steady_clock::now();
      if (on) {
        e3ap_subscription_request request;
        request.dapp_identifier         = dapp_id;
        request.ran_function_identifier = e3ap_ran_function_telemetry;
        request.telemetry_identifiers   = {telemetry_id_pusch_crc};
        e3ap_pdu pdu;
        pdu.id      = 1000 + round;
        pdu.message = request;
        ASSERT_TRUE(dapp.send(pdu));
      } else {
        ASSERT_TRUE(dapp.send_unsubscribe(dapp_id, last_subscription_id));
      }
      auto received = node.spin_until_ric_received();
      ASSERT_TRUE(received.has_value());
      ASSERT_EQ(e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd,
                node.ric.tx_pdus[0].pdu.init_msg().value.type().value);
      // The E2 agent is told before this observer, and may have sent the update before this observer is told.
      ASSERT_TRUE(wait_until([&]() { return observer.nof_changes.load() == changes_before + 1; }));
      to_ric_us.push_back(std::chrono::duration<double, std::micro>(*received - sent).count());
      to_observer_us.push_back((observer.last_change_ns.load() - sent.time_since_epoch().count()) / 1000.0);

      auto response = dapp.receive_as<e3ap_subscription_response>();
      ASSERT_TRUE(response and response->response_code == e3ap_response_code::positive);
      if (on) {
        last_subscription_id = response->subscription_id.value_or(0);
      }
      auto        definition = unpack_dapp<e2sm_dapp_ran_function_definition_s>(node.ric.tx_pdus[0]
                                                                             .pdu.init_msg()
                                                                             .value.ric_service_upd()
                                                                             ->ran_functions_modified[0]
                                                                             .value()
                                                                             .ran_function_item()
                                                                             .ran_function_definition);
      const auto& map        = definition.ran_function_definition_ctrl.ric_ctrl_style_list[0].dapp_e3_subscriptions;
      ASSERT_EQ(on ? 1U : 0U, map.size());
      node.acknowledge_service_update(node.ric.tx_pdus[0]);
    }
  }
  report_distribution("E3 request -> bridge observer", to_observer_us);
  const double median_us = report_distribution("E3 request -> RIC Service Update", to_ric_us);
  // The polling bridge announced a change after 50 ms on average and 100 ms at worst. An instrumented build is slower,
  // and still far below the 500 ms tick of the agent.
  ASSERT_LT(median_us, ocudu::dapp::test::sanitized_build ? 100000.0 : 10000.0);
  ASSERT_LT(*std::max_element(to_ric_us.begin(), to_ric_us.end()), 250000.0);
}

TEST_F(e2sm_dapp_e3_loop_test, control_to_acknowledge_latency_through_the_dapp)
{
  constexpr unsigned nof_controls = 400;
  sctp_dapp          dapp(e3_server->port());
  uint16_t           dapp_id = connect(dapp);

  // The dApp answers each control as soon as it has it.
  std::vector<std::chrono::steady_clock::time_point> at_dapp(nof_controls);
  std::atomic<unsigned>                              nof_at_dapp{0};
  std::thread                                        dapp_thread([&]() {
    for (unsigned index = 0; index != nof_controls; ++index) {
      auto control = dapp.receive_control();
      if (not control) {
        return;
      }
      at_dapp[index] = std::chrono::steady_clock::now();
      if (not dapp.answer(control->first, control->second, {0xa5, 0x5a})) {
        return;
      }
      nof_at_dapp.fetch_add(1);
    }
  });

  std::vector<double> to_dapp_us;
  std::vector<double> to_ack_us;
  bool                all_acknowledged = true;
  for (unsigned index = 0; index != nof_controls; ++index) {
    node.ric.tx_pdus.clear();
    const auto sent = std::chrono::steady_clock::now();
    node.from_ric(make_control({.dapp_id = dapp_id, .sequence_id = index + 1}));
    auto received = node.spin_until_ric_received();
    if (not received or not node.only_pdu_is(e2ap_pdu_c::types_opts::successful_outcome) or
        outcome_of(node.ric.tx_pdus[0]).sequence_id != index + 1 or
        not outcome_of(node.ric.tx_pdus[0]).e3_ctrl_outcome_present) {
      all_acknowledged = false;
      break;
    }
    to_ack_us.push_back(std::chrono::duration<double, std::micro>(*received - sent).count());
    to_dapp_us.push_back(std::chrono::duration<double, std::micro>(at_dapp[index] - sent).count());
  }
  if (not all_acknowledged) {
    dapp.close();
  }
  dapp_thread.join();
  ASSERT_TRUE(all_acknowledged);
  ASSERT_EQ(nof_controls, nof_at_dapp.load());
  ASSERT_EQ(nof_controls, bridge->get_metrics().controls_applied);

  report_distribution("RIC control -> dApp has the control", to_dapp_us);
  const double median_us = report_distribution("RIC control -> dApp -> RIC control ack", to_ack_us);
  // Far below the 2 ms tick of a default E3 agent and the 500 ms tick of this one: no step waits for a timer. An
  // instrumented build is slower, and still far below the 500 ms tick.
  ASSERT_LT(median_us, ocudu::dapp::test::sanitized_build ? 100000.0 : 5000.0);
}

#ifdef DAPP_TEST_LIBE3_DAPP

/// The loop with a dApp built on libe3: its report goes up to the RIC, the control of the xApp comes down to it, and
/// its E3-ControlResponse is the RIC Control Acknowledge.
class e2sm_dapp_libe3_loop_test : public e2sm_dapp_e3_loop_test, public ::testing::WithParamInterface<const char*>
{};

TEST_P(e2sm_dapp_libe3_loop_test, libe3_dapp_report_goes_up_and_its_answer_to_the_xapp_control_comes_back)
{
  subscribe(1, 1);

  // The dApp sets up, subscribes, sends one report with sequence 4242 and waits for one xApp control. It answers a
  // control that asks with the outcome a5 5a.
  const std::string command = std::string(GetParam()) + " --transport sctp --encoding asn1 --port " +
                              std::to_string(e3_server->port()) +
                              " --indications 0 --expect-xapp 1 --reissue 1 --report-sequence 4242 2>/dev/null";
  FILE* dapp = ::popen(command.c_str(), "r");
  ASSERT_NE(nullptr, dapp);

  // The report is the RIC Indication that names the dApp, its E3 RAN function and the sequence of the procedure.
  std::optional<e2sm_dapp_ind_hdr_format1_s> report;
  ASSERT_TRUE(wait_until(
      [&]() {
        node.task_worker.run_pending_tasks();
        for (const e2_message& msg : node.ric.tx_pdus) {
          if (msg.pdu.type().value == e2ap_pdu_c::types_opts::init_msg and
              msg.pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
            report = unpack_dapp<e2sm_dapp_ind_hdr_s>(msg.pdu.init_msg().value.ric_ind()->ric_ind_hdr)
                         .ric_ind_hdr_formats.ind_hdr_format1();
            return true;
          }
        }
        return false;
      },
      std::chrono::seconds(20)));
  ASSERT_EQ(4242, report->sequence_id);
  node.ric.tx_pdus.clear();

  // The xApp echoes them in its control, to the management function of the dApp's choice of example.
  const auto sent = std::chrono::steady_clock::now();
  node.from_ric(make_control(
      {.dapp_id = report->dapp_id, .e3_function = 11, .sequence_id = report->sequence_id, .data = {0xc0, 0xde}}));
  auto is_answer = [](const e2_message& msg) { return msg.pdu.type().value != e2ap_pdu_c::types_opts::init_msg; };
  // Without sleeping, so that the time is that of the loop.
  const auto deadline = sent + std::chrono::seconds(10);
  while (std::none_of(node.ric.tx_pdus.begin(), node.ric.tx_pdus.end(), is_answer) and
         std::chrono::steady_clock::now() < deadline) {
    node.task_worker.run_pending_tasks();
  }
  const double loop_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - sent).count();
  auto         answer  = std::find_if(node.ric.tx_pdus.begin(), node.ric.tx_pdus.end(), is_answer);
  ASSERT_NE(node.ric.tx_pdus.end(), answer);
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, answer->pdu.type().value);
  auto outcome = outcome_of(*answer);
  ASSERT_EQ(4242, outcome.sequence_id);
  ASSERT_TRUE(outcome.e3_ctrl_outcome_present);
  ASSERT_EQ((std::vector<uint8_t>{0xa5, 0x5a}), bytes_of(outcome.e3_ctrl_outcome));
  ASSERT_EQ(1U, bridge->get_metrics().controls_applied);
  std::printf("[ LATENCY  ] RIC control -> libe3 dApp -> RIC control ack (one control): %.0f us\n", loop_us);

  // The dApp saw the request for its answer, and ends its session in order.
  std::string summary;
  char        line[4096];
  while (std::fgets(line, sizeof(line), dapp) != nullptr) {
    summary += line;
  }
  const int status = ::pclose(dapp);
  ASSERT_TRUE(WIFEXITED(status)) << summary;
  ASSERT_EQ(0, WEXITSTATUS(status)) << summary;
  ASSERT_NE(std::string::npos, summary.find("\"xapp_asked\": true")) << summary;
  ASSERT_NE(std::string::npos, summary.find("\"xapp_control_hex\": \"c0de\"")) << summary;
  ASSERT_NE(std::string::npos, summary.find("\"xapp_sequence\": 4242")) << summary;
  ASSERT_NE(std::string::npos, summary.find("\"xapp_ran_function\": 11")) << summary;
}

INSTANTIATE_TEST_SUITE_P(libe3,
                         e2sm_dapp_libe3_loop_test,
                         ::testing::Values(DAPP_TEST_LIBE3_DAPP
#ifdef DAPP_TEST_LIBE3_DAPP_SHARED
                                           ,
                                           DAPP_TEST_LIBE3_DAPP_SHARED
#endif
                                           ),
                         [](const ::testing::TestParamInfo<const char*>& variant) {
                           return std::string(variant.index == 0 ? "upstream_grammar" : "shared_grammar");
                         });

#endif // DAPP_TEST_LIBE3_DAPP

#endif // DAPP_TEST_CATALOG
