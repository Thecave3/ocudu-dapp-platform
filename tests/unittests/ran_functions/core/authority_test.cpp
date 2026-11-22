// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/authority.h"
#include <atomic>
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

/// Functions of an E3 agent: telemetry, management (operator only), ISAC with its tasks, RC with message copy as
/// REPORT style 1, RAN events with msg.copy.
std::vector<served_function> agent_functions()
{
  return {{10, "E3SM-OCUDU-PHY-DATA", false, {}, {}},
          {11, "E3SM-OCUDU-DAPP-MGMT", true, {}, {}},
          {12, "E3SM-ISAC", false, {}, {}},
          {13, "E3SM-LLC", false, {}, {}},
          {15, "E3SM-RC", false, {1}, {}},
          {17, "E3SM-OCUDU-RAN-EVENTS", false, {9}, {}}};
}

peer_identity certificate_peer(const std::string& cn)
{
  peer_identity peer;
  peer.interface   = control_interface::e3;
  peer.kind        = identity_kind::certificate;
  peer.common_name = cn;
  peer.subject     = "CN=" + cn + ",O=lab";
  peer.alt_names   = {"dns:" + cn + ".lab"};
  peer.address     = "10.0.0.7";
  return peer;
}

authority_config lab_config()
{
  authority_config config;
  role_config      observer;
  observer.name = "observer";
  observer.functions.push_back({10, {}, true, {}, false, {}});
  observer.functions.push_back({0, "E3SM-OCUDU-RAN-EVENTS", true, {}, false, {}});
  observer.by_reference = false;
  role_config scheduler;
  scheduler.name = "scheduler";
  scheduler.functions.push_back({13, {}, true, {}, false, {1}});
  scheduler.functions.push_back({15, {}, false, {1}, true, {}});
  role_config operator_role;
  operator_role.name          = "operator";
  operator_role.operator_role = true;
  operator_role.all_functions = true;
  config.roles                = {observer, scheduler, operator_role};

  role_binding a;
  a.role        = "scheduler";
  a.common_name = "dapp-llc";
  role_binding b;
  b.role             = "operator";
  b.uid              = 0;
  b.data_channel_uid = 0;
  role_binding c;
  c.role          = "observer";
  c.alt_name      = "dns:viewer.lab";
  config.bindings = {a, b, c};
  return config;
}

} // namespace

TEST(authority_policy, refuses_an_invalid_configuration)
{
  authority_config twice;
  twice.roles = {role_config{"a"}, role_config{"a"}};
  EXPECT_FALSE(authority_policy::create(twice).has_value());

  authority_config unknown_role;
  unknown_role.roles    = {role_config{"a"}};
  unknown_role.bindings = {role_binding{"b", control_interface::e3}};
  EXPECT_FALSE(authority_policy::create(unknown_role).has_value());

  authority_config no_criterion;
  no_criterion.roles    = {role_config{"a"}};
  no_criterion.bindings = {role_binding{"a"}};
  EXPECT_FALSE(authority_policy::create(no_criterion).has_value());

  authority_config bad_default;
  bad_default.roles        = {role_config{"a"}};
  bad_default.default_role = "b";
  EXPECT_FALSE(authority_policy::create(bad_default).has_value());

  EXPECT_TRUE(authority_policy::create(lab_config()).has_value());
}

TEST(authority_policy, an_unknown_peer_without_default_role_is_refused)
{
  auto        policy    = authority_policy::create(lab_config());
  const auto  functions = agent_functions();
  std::string detail;
  EXPECT_FALSE(policy->resolve(certificate_peer("stranger"), functions, &detail).has_value());
  EXPECT_NE(detail.find("no role"), std::string::npos);
  // An address does not stand in for a certificate.
  peer_identity by_address;
  by_address.interface   = control_interface::e3;
  by_address.kind        = identity_kind::address;
  by_address.address     = "10.0.0.7";
  by_address.common_name = "dapp-llc";
  EXPECT_FALSE(policy->resolve(by_address, functions).has_value());
}

TEST(authority_policy, roles_grant_per_function_telemetry_and_control)
{
  auto       policy    = authority_policy::create(lab_config());
  const auto functions = agent_functions();

  auto scheduler = policy->resolve(certificate_peer("dapp-llc"), functions);
  ASSERT_TRUE(scheduler.has_value());
  EXPECT_EQ(scheduler->role(), "scheduler");
  EXPECT_TRUE(scheduler->may_control(13, 1));
  EXPECT_FALSE(scheduler->may_control(13, 2));
  EXPECT_TRUE(scheduler->may_subscribe(13, 2));
  EXPECT_FALSE(scheduler->may_control_all(13));
  // Function 15: every control, and REPORT style 1 (message copy) because it is listed.
  EXPECT_TRUE(scheduler->may_control(15, 1));
  EXPECT_TRUE(scheduler->may_control_all(15));
  EXPECT_TRUE(scheduler->may_subscribe(15, 1));
  EXPECT_FALSE(scheduler->may_subscribe(15, 2));
  EXPECT_FALSE(scheduler->may_use(10));
  EXPECT_FALSE(scheduler->may_use(11));
  EXPECT_FALSE(scheduler->operator_role());

  auto observer = policy->resolve(certificate_peer("viewer"), functions);
  ASSERT_TRUE(observer.has_value());
  EXPECT_EQ(observer->role(), "observer");
  EXPECT_TRUE(observer->may_subscribe(10, 3));
  EXPECT_TRUE(observer->may_subscribe(17, 1));
  // A wildcard leaves message copy out.
  EXPECT_FALSE(observer->may_subscribe(17, 9));
  EXPECT_FALSE(observer->may_control(10, 1));
  EXPECT_FALSE(observer->by_reference());
}

TEST(authority_policy, only_the_operator_role_uses_the_management_function)
{
  auto       policy    = authority_policy::create(lab_config());
  const auto functions = agent_functions();

  peer_identity local;
  local.interface = control_interface::e3;
  local.kind      = identity_kind::unix_credentials;
  local.uid       = 0;
  auto grant      = policy->resolve(local, functions);
  ASSERT_TRUE(grant.has_value());
  EXPECT_TRUE(grant->operator_role());
  EXPECT_TRUE(grant->may_control(11, 1));
  EXPECT_EQ(grant->data_channel_uid(), std::optional<uint32_t>(0));
  // Even the operator's wildcard does not include message copy.
  EXPECT_FALSE(grant->may_subscribe(17, 9));
  EXPECT_FALSE(grant->may_subscribe(15, 1));
  EXPECT_TRUE(grant->may_subscribe(15, 2));

  auto fallback = authority_policy::default_policy().resolve(certificate_peer("anyone"), functions);
  ASSERT_TRUE(fallback.has_value());
  EXPECT_EQ(fallback->role(), "default");
  EXPECT_FALSE(fallback->may_use(11));
  EXPECT_TRUE(fallback->may_control(13, 1));
  EXPECT_TRUE(fallback->may_control(12, 2));
  EXPECT_FALSE(fallback->may_subscribe(17, 9));
  EXPECT_TRUE(fallback->may_subscribe(17, 1));
}

TEST(authority_policy, an_unrestricted_grant_permits_everything)
{
  const auto grant = authority_grant::unrestricted();
  EXPECT_TRUE(grant.is_unrestricted());
  EXPECT_TRUE(grant.may_use(11));
  EXPECT_TRUE(grant.may_subscribe(17, 9));
  EXPECT_TRUE(grant.may_control_all(13));
}

TEST(authority_policy, the_e2_interface_is_bound_separately)
{
  authority_config config;
  role_config      ric;
  ric.name = "ric";
  ric.functions.push_back({0, "ORAN-E2SM-RC", false, {}, false, {2}});
  config.roles = {ric};
  role_binding binding;
  binding.role      = "ric";
  binding.interface = control_interface::e2;
  binding.address   = "192.0.2.1";
  config.bindings   = {binding};
  auto policy       = authority_policy::create(config);
  ASSERT_TRUE(policy.has_value());

  const std::vector<served_function> e2_functions = {{1, "ORAN-E2SM-KPM", false, {}, {}},
                                                     {2, "ORAN-E2SM-RC", false, {1}, {}}};
  peer_identity                      ric_peer;
  ric_peer.interface = control_interface::e2;
  ric_peer.kind      = identity_kind::address;
  ric_peer.address   = "192.0.2.1";
  auto grant         = policy->resolve(ric_peer, e2_functions);
  ASSERT_TRUE(grant.has_value());
  EXPECT_TRUE(grant->may_control(2, 2));
  EXPECT_FALSE(grant->may_control(2, 3));
  EXPECT_FALSE(grant->may_use(1));

  ric_peer.interface = control_interface::e3;
  EXPECT_FALSE(policy->resolve(ric_peer, e2_functions).has_value());
}

// The first record starts the writer, which sets the logger, while a flush on another thread may already write the
// record with it. Each test runs in its own process under ctest, so this record is the first one of the log;
// ThreadSanitizer reports the race of an unguarded logger.
TEST(audit_log, a_flush_while_the_first_record_starts_the_writer_shares_the_logger_safely)
{
  auto&             log = audit_log::instance();
  std::atomic<bool> running{true};
  std::atomic<bool> flushing{false};
  std::thread       flusher([&]() {
    flushing = true;
    while (running) {
      log.flush();
    }
  });
  while (not flushing) {
    std::this_thread::yield();
  }
  audit_record item;
  item.event       = audit_event::association_up;
  const auto first = log.counters();
  EXPECT_TRUE(log.record(item));
  EXPECT_TRUE(log.record(item));
  running = false;
  flusher.join();
  log.flush();
  EXPECT_EQ(log.counters().written - first.written, 2U);
}

TEST(audit_log, records_are_written_and_kept)
{
  auto&        log = audit_log::instance();
  audit_record item;
  item.event        = audit_event::control;
  item.interface    = control_interface::e3;
  item.association  = 42;
  item.peer_id      = 7;
  item.ran_function = 13;
  item.item         = 1;
  item.positive     = true;
  item.target_slot  = slot_time{0, 12, 3, 1};
  audit_record::set_text(item.peer, "cn=dapp-llc role=scheduler" + std::string(200, 'x'));
  audit_record::set_text(item.detail, "applied");
  const auto before = log.counters();
  EXPECT_TRUE(log.record(item));
  log.flush();
  const auto after = log.counters();
  EXPECT_EQ(after.recorded, before.recorded + 1);
  EXPECT_GE(after.written, before.written + 1);
  const auto recent = log.recent();
  ASSERT_FALSE(recent.empty());
  const auto& last = recent.back();
  EXPECT_EQ(last.association, 42U);
  EXPECT_NE(last.utc_ns, 0U);
  EXPECT_EQ(std::string(last.peer.data()).size(), audit_record::text_length);
  const std::string line = audit_log::format(last);
  EXPECT_NE(line.find("event=control if=e3 assoc=42 peer_id=7"), std::string::npos) << line;
  EXPECT_NE(line.find("target=0.12.3"), std::string::npos) << line;
  EXPECT_NE(line.find("applied=-"), std::string::npos) << line;
}

TEST(audit_log, a_full_queue_drops_and_counts)
{
  auto& log = audit_log::instance();
  log.flush();
  const auto   before = log.counters();
  audit_record item;
  item.event      = audit_event::association_up;
  unsigned failed = 0;
  // More than the queue holds, faster than the writer polls.
  for (size_t i = 0; i != audit_log::queue_size * 2; ++i) {
    failed += log.record(item) ? 0 : 1;
  }
  const auto after = log.counters();
  EXPECT_EQ(after.dropped - before.dropped, failed);
  EXPECT_EQ(after.recorded - before.recorded + failed, audit_log::queue_size * 2);
  log.flush();
  EXPECT_LE(log.recent().size(), audit_log::recent_size);
}
