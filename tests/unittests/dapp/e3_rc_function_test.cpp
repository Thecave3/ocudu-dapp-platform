// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/e3_test_peer.h"
#include "fixtures/sctp_support.h"
#include "fixtures/synthetic_slot_cell.h"
#include "lib/ran_functions/core/octet_pair.h"
#include "tests/unittests/ran_functions/core/scripted_function_core.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/e3sm_rc.h"
#include "ocudu/ran_functions/e3_core_function.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

e3ap_capabilities with_radio_time()
{
  return {e3ap_capability::fragmentation, e3ap_capability::radio_time};
}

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

/// E3 agent with RAN function 15 over a synthetic cell of 51 RBs with two slices.
struct rc_bench {
  explicit rc_bench(slot_point first_slot = slot_point{1, 200, 0}) :
    plane(create_slot_control_plane()), cell(*plane, to_du_cell_index(0), first_slot)
  {
    e3ap_sctp_server_config config;
    config.transport.port         = 0;
    config.transport.idle_timeout = std::chrono::seconds(5);
    config.transport.timer_period = std::chrono::milliseconds(1);
    config.slot_control           = plane;
    config.cell_ids               = {0};
    config.rc_control.enabled     = true;
    config.rc_control.cells       = {{0, synthetic_slot_cell::cell_nof_rbs}};
    created                       = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    // The scheduler is running before any dApp connects.
    cell.run_slot();
  }

  /// Quota of the slice {001/01, SST 1, SD \c sd} in percent of the cell.
  static e3rc_control_message quota(uint32_t sd, uint8_t minimum, uint8_t maximum, uint8_t dedicated = 0)
  {
    e3rc_policy_member member;
    member.plmn_identity = plmn_identity::test_value().to_bytes();
    member.sst           = 1;
    member.sd            = sd;
    e3rc_control_message message;
    message.rrm_policy_ratio_list.push_back({{member}, minimum, maximum, dedicated});
    return message;
  }

  e3ap_dapp_control_action action(uint16_t dapp_id, const e3rc_control_message& message, bool ask = true) const
  {
    auto encoded = e3rc_codec::encode(message);
    EXPECT_TRUE(encoded) << encoded.detail;
    e3ap_dapp_control_action result;
    result.dapp_identifier         = dapp_id;
    result.ran_function_identifier = e3ap_ran_function_rc;
    result.control_identifier      = e3rc_control_slice_prb_quota;
    result.action_data             = encoded ? *encoded.value : std::vector<uint8_t>{0};
    result.request_ack             = ask;
    return result;
  }

  /// Posts a control and returns once the agent handed it to its function.
  uint32_t post(e3_test_peer& peer, const e3ap_dapp_control_action& control)
  {
    const uint64_t before = created.server->metrics().control_requests;
    const uint32_t id     = peer.post(control);
    EXPECT_NE(id, 0U);
    EXPECT_TRUE(wait_until([&]() { return created.server->metrics().control_requests > before; }));
    return id;
  }

  slot_clock_reading now() const
  {
    slot_clock_reading reading;
    EXPECT_TRUE(plane->cell(to_du_cell_index(0))->read_clock(reading));
    return reading;
  }

  std::shared_ptr<slot_control_plane> plane;
  synthetic_slot_cell                 cell;
  e3ap_sctp_server_create_result      created{nullptr, {}};
};

bool same_slot(const e3ap_radio_time& time, slot_point_extended slot)
{
  return time.frame == slot.sfn() && time.slot == slot.slot_index() && time.slots_per_frame == 20 &&
         time.hyper_frame == std::optional<uint16_t>(static_cast<uint16_t>(slot.hyper_sfn())) &&
         time.cell == std::optional<uint16_t>(0);
}

} // namespace

TEST(dapp_e3_rc_function, the_function_is_served_only_when_it_is_enabled_and_has_a_slot_control_plane)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // Off by default.
  {
    auto                    plane = create_slot_control_plane();
    e3ap_sctp_server_config config;
    config.transport.port = 0;
    config.slot_control   = plane;
    auto created          = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    ASSERT_TRUE(created) << created.detail;
    e3_test_peer peer(created.server->port(), with_radio_time());
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    for (const auto& function : setup->ran_functions) {
      EXPECT_NE(function.ran_function_identifier, e3ap_ran_function_rc);
    }
    // A control for it is refused as for any function the agent does not serve.
    rc_bench other;
    auto     refused = peer.request_as<e3ap_control_response>(other.action(peer.dapp_id, rc_bench::quota(1, 10, 20)));
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->cause, e3ap_cause::unsupported_ran_function);
  }
  // Enabled without a plane, or without cells: the agent does not start.
  {
    e3ap_sctp_server_config config;
    config.transport.port     = 0;
    config.rc_control.enabled = true;
    config.rc_control.cells   = {{0, 51}};
    auto created              = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    EXPECT_FALSE(created);
    EXPECT_NE(created.detail.find("slot control plane"), std::string::npos) << created.detail;
    config.slot_control = create_slot_control_plane();
    config.rc_control.cells.clear();
    EXPECT_FALSE(e3ap_sctp_server::create(nullptr, make_test_store(), config));
  }

  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  const e3ap_ran_function_definition* rc = nullptr;
  for (const auto& function : setup->ran_functions) {
    if (function.ran_function_identifier == e3ap_ran_function_rc) {
      rc = &function;
    }
  }
  ASSERT_NE(rc, nullptr);
  EXPECT_EQ(rc->ran_function_name, "E3SM-RC");
  EXPECT_EQ(rc->ran_function_version, "1.0.0");
  EXPECT_TRUE(rc->telemetry_identifiers.empty());
  EXPECT_EQ(rc->control_identifiers, (std::vector<uint16_t>{e3rc_control_slice_prb_quota}));
  auto data = e3rc_codec::decode_function(rc->ran_function_data);
  ASSERT_TRUE(data) << data.detail;
  ASSERT_EQ(data.value->actions.size(), 1U);
  EXPECT_EQ(data.value->actions[0].ric_style_type, 2U);
  EXPECT_EQ(data.value->actions[0].ric_control_action_id, 6U);
  EXPECT_TRUE(data.value->actions[0].slot_targeted);
  ASSERT_EQ(data.value->cells.size(), 1U);
  EXPECT_EQ(data.value->cells[0].nof_prbs, 51U);
  EXPECT_EQ(data.value->cells[0].minimum_lead_slots, 2U);
  EXPECT_EQ(b.plane->cell(to_du_cell_index(0))->minimum_lead_slots(), 2U);
}

TEST(dapp_e3_rc_function, a_quota_targeted_n_slots_ahead_is_applied_at_exactly_that_slot_and_reported)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());

  static constexpr unsigned lead   = 8;
  const slot_point_extended start  = to_slot_point_extended(b.now().slot);
  const slot_point_extended target = start + lead;
  auto                      action = b.action(peer.dapp_id, rc_bench::quota(1, 40, 60, 20));
  action.target_time               = e3ap_time_target{e3ap_relative_slots{lead}};
  const uint32_t id                = b.post(peer, action);

  for (unsigned i = 1; i != lead + 4; ++i) {
    const slot_point_extended slot = b.cell.run_slot();
    ASSERT_EQ(slot, start + i);
    // 20, 40 and 60 percent of 51 RBs, from the target slot on and not one slot earlier.
    const bool after = i >= lead;
    EXPECT_EQ(b.cell.slices[0].ded_rbs, after ? 10U : 0U) << "slot " << i;
    EXPECT_EQ(b.cell.slices[0].min_rbs, after ? 20U : 10U) << "slot " << i;
    EXPECT_EQ(b.cell.slices[0].max_rbs, after ? 30U : 20U) << "slot " << i;
    EXPECT_EQ(b.cell.slices[1].max_rbs, 51U) << "a slice that the control does not name keeps its limits";
    if (i == lead - 1) {
      // Nothing is answered before the scheduler acted.
      peer.set_timeout(std::chrono::milliseconds(50));
      EXPECT_FALSE(peer.receive_as<e3ap_control_response>());
      peer.set_timeout(std::chrono::seconds(5));
    }
  }
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->request_id, id);
  EXPECT_EQ(response->ran_function_identifier, e3ap_ran_function_rc);
  EXPECT_EQ(response->control_identifier, e3rc_control_slice_prb_quota);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->applied_time);
  EXPECT_TRUE(same_slot(*response->applied_time, target))
      << response->applied_time->frame << "." << response->applied_time->slot;
  EXPECT_TRUE(response->applied_time->utc_ns);
  auto outcome = e3rc_codec::decode_outcome(response->control_outcome);
  ASSERT_TRUE(outcome) << outcome.detail;
  EXPECT_FALSE(outcome.value->applied_partially);
  EXPECT_EQ(outcome.value->slot_count, lead);
}

TEST(dapp_e3_rc_function, absolute_and_next_slot_targets_are_applied_at_their_slot)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // The absolute target lies across a frame and hyper frame boundary.
  rc_bench b(slot_point{1, 1023, 14});
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());

  const slot_point_extended start  = to_slot_point_extended(b.now().slot);
  const slot_point_extended target = start + 9;
  ASSERT_EQ(target.sfn(), 0U);
  e3ap_radio_time time;
  time.frame           = static_cast<uint16_t>(target.sfn());
  time.slot            = static_cast<uint16_t>(target.slot_index());
  time.slots_per_frame = 20;
  time.cell            = 0;
  auto action          = b.action(peer.dapp_id, rc_bench::quota(1, 0, 10));
  action.target_time   = e3ap_time_target{time};
  b.post(peer, action);
  for (unsigned i = 1; i != 10; ++i) {
    b.cell.run_slot();
    EXPECT_EQ(b.cell.slices[0].max_rbs, i >= 9 ? 5U : 20U) << "slot " << i;
  }
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->applied_time);
  EXPECT_TRUE(same_slot(*response->applied_time, target));
  EXPECT_EQ(response->applied_time->hyper_frame, std::optional<uint16_t>(1));

  // No target, and the explicit next-slot target: the first slot that the scheduler decides after the control.
  for (const bool explicit_next : {false, true}) {
    auto next = b.action(peer.dapp_id, rc_bench::quota(1, 0, explicit_next ? 100 : 50));
    if (explicit_next) {
      next.target_time = e3ap_time_target{e3ap_next_slot{}};
    }
    b.post(peer, next);
    const slot_point_extended slot = b.cell.run_slot();
    EXPECT_EQ(b.cell.slices[0].max_rbs, explicit_next ? 51U : 25U);
    response = peer.receive_as<e3ap_control_response>();
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    ASSERT_TRUE(response->applied_time);
    EXPECT_TRUE(same_slot(*response->applied_time, slot));
  }

  // A control that does not ask is applied and not answered.
  b.post(peer, b.action(peer.dapp_id, rc_bench::quota(2, 0, 50), false));
  b.cell.run_slot();
  EXPECT_EQ(b.cell.slices[1].max_rbs, 25U);
  peer.set_timeout(std::chrono::milliseconds(50));
  EXPECT_FALSE(peer.receive_as<e3ap_control_response>());
}

TEST(dapp_e3_rc_function, a_late_control_is_refused_with_target_time_missed_and_the_slot_seen)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  const slot_point_extended start = to_slot_point_extended(b.now().slot);

  // Closer than the minimum lead of two slots: refused at once.
  auto action        = b.action(peer.dapp_id, rc_bench::quota(1, 0, 10), false);
  action.target_time = e3ap_time_target{e3ap_relative_slots{1}};
  uint32_t id        = peer.post(action);
  auto     missed    = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(missed);
  EXPECT_EQ(missed->request_id, id) << "a refused control is answered whether or not it asked";
  EXPECT_EQ(missed->response_code, e3ap_response_code::negative);
  EXPECT_EQ(missed->cause, e3ap_cause::target_time_missed);
  EXPECT_NE(missed->detail.find("minimum lead"), std::string::npos) << missed->detail;
  ASSERT_TRUE(missed->applied_time);
  EXPECT_TRUE(same_slot(*missed->applied_time, start));

  // An absolute slot that has passed: refused at once, with the slot the RAN is in.
  const slot_point_extended past = start - 3;
  e3ap_radio_time           time;
  time.frame           = static_cast<uint16_t>(past.sfn());
  time.slot            = static_cast<uint16_t>(past.slot_index());
  time.slots_per_frame = 20;
  time.hyper_frame     = static_cast<uint16_t>(past.hyper_sfn());
  action.target_time   = e3ap_time_target{time};
  id                   = peer.post(action);
  missed               = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(missed);
  EXPECT_EQ(missed->request_id, id);
  EXPECT_EQ(missed->cause, e3ap_cause::target_time_missed);
  ASSERT_TRUE(missed->applied_time);
  EXPECT_TRUE(same_slot(*missed->applied_time, start));

  // Queued in time, but the scheduler skips the target slot: the scheduler reports the miss and applies nothing.
  action.target_time = e3ap_time_target{e3ap_relative_slots{4}};
  id                 = b.post(peer, action);
  b.cell.run_slot();
  b.cell.skip_slots(5);
  const slot_point_extended seen = b.cell.run_slot();
  missed                         = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(missed);
  EXPECT_EQ(missed->request_id, id);
  EXPECT_EQ(missed->response_code, e3ap_response_code::negative);
  EXPECT_EQ(missed->cause, e3ap_cause::target_time_missed);
  ASSERT_TRUE(missed->applied_time);
  EXPECT_TRUE(same_slot(*missed->applied_time, seen));
  EXPECT_EQ(b.cell.slices[0].max_rbs, 20U) << "a late control is never applied";
  EXPECT_EQ(b.created.server->metrics().control_failures, 3U);
}

TEST(dapp_e3_rc_function, a_quota_with_a_validity_reverts_to_the_configured_limits)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  auto action           = b.action(peer.dapp_id, rc_bench::quota(1, 0, 10));
  action.target_time    = e3ap_time_target{e3ap_relative_slots{3}};
  action.validity_slots = 6;
  b.post(peer, action);
  for (unsigned i = 1; i != 16; ++i) {
    b.cell.run_slot();
    const bool in_force = i >= 3 && i < 9;
    EXPECT_EQ(b.cell.slices[0].max_rbs, in_force ? 5U : 20U) << "slot " << i;
    EXPECT_EQ(b.cell.slices[0].min_rbs, in_force ? 0U : 10U) << "slot " << i;
  }
  // One answer, at the application. The revert is seen in the slice streams.
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->response_code, e3ap_response_code::positive);
  peer.set_timeout(std::chrono::milliseconds(50));
  EXPECT_FALSE(peer.receive_as<e3ap_control_response>());
  EXPECT_EQ(b.created.server->metrics().control_responses_sent, 1U);
}

TEST(dapp_e3_rc_function, e3_and_other_submitters_share_the_one_mailbox_of_the_cell)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  // The DU submits the slice reconfigurations of E2SM-RC, E2SM-CCC and the remote commands to the same mailbox,
  // as a client of its own.
  auto*                        control = b.plane->cell(to_du_cell_index(0));
  const slot_mailbox_client_id du      = control->open_mailbox_client();
  ASSERT_NE(du, no_slot_mailbox_client);

  // E3: 10 percent from slot 4, for 20 slots.
  auto action           = b.action(peer.dapp_id, rc_bench::quota(1, 0, 10));
  action.target_time    = e3ap_time_target{e3ap_relative_slots{4}};
  action.validity_slots = 20;
  b.post(peer, action);
  for (unsigned i = 1; i != 8; ++i) {
    b.cell.run_slot();
    EXPECT_EQ(b.cell.slices[0].max_rbs, i >= 4 ? 5U : 20U) << "slot " << i;
  }
  // E2, without a target: 15 RBs for good, from the next slot.
  slot_actuation reconfiguration;
  reconfiguration.request_id                         = 1;
  reconfiguration.kind                               = slot_actuation_kind::slice_allocation;
  reconfiguration.slice_allocation.nof_slices        = 1;
  reconfiguration.slice_allocation.slices[0]         = b.cell.slices[0];
  reconfiguration.slice_allocation.slices[0].max_rbs = 15;
  ASSERT_EQ(control->submit(du, reconfiguration).status, slot_submit_status::queued);
  for (unsigned i = 8; i != 40; ++i) {
    b.cell.run_slot();
    // The later control wins, and the validity of the E3 control no longer restores anything.
    EXPECT_EQ(b.cell.slices[0].max_rbs, 15U) << "slot " << i;
  }
  // Each submitter is told about its own control only.
  slot_actuation_outcome outcomes[8];
  const size_t           count = control->poll_outcomes(du, outcomes);
  ASSERT_EQ(count, 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->response_code, e3ap_response_code::positive);
}

TEST(dapp_e3_rc_function, controls_that_the_function_cannot_apply_are_refused_with_a_cause)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), with_radio_time());
  ASSERT_TRUE(peer.setup());
  const auto refused = [&](const e3ap_dapp_control_action& action, e3ap_cause cause, const char* text) {
    auto response = peer.request_as<e3ap_control_response>(action);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->response_code, e3ap_response_code::negative);
    EXPECT_EQ(response->cause, cause) << response->detail;
    EXPECT_NE(response->detail.find(text), std::string::npos) << response->detail;
  };

  auto message                  = rc_bench::quota(1, 10, 20);
  message.ric_control_action_id = 1;
  refused(b.action(peer.dapp_id, message), e3ap_cause::unsupported_identifier, "style 2, action 6");
  message      = rc_bench::quota(1, 10, 20);
  message.cell = 3;
  refused(b.action(peer.dapp_id, message),
          e3ap_cause::invalid_request,
          "names cell 3, which the function does not control (cells: 0)");
  refused(b.action(peer.dapp_id, rc_bench::quota(1, 30, 20)), e3ap_cause::invalid_request, "dedicated <= minimum");
  refused(b.action(peer.dapp_id, rc_bench::quota(1, 10, 20, 15)), e3ap_cause::invalid_request, "dedicated <= minimum");
  auto junk        = b.action(peer.dapp_id, rc_bench::quota(1, 10, 20));
  junk.action_data = {0xff, 0xff, 0xff, 0xff};
  refused(junk, e3ap_cause::invalid_request, "E3RC-ControlMessage");
  auto unknown               = b.action(peer.dapp_id, rc_bench::quota(1, 10, 20));
  unknown.control_identifier = 2;
  refused(unknown, e3ap_cause::unsupported_identifier, "control");
  // A target off the slot grid of the cell (30 kHz: 20 slots per frame).
  e3ap_radio_time time;
  time.frame           = 300;
  time.slot            = 3;
  time.slots_per_frame = 10;
  auto off_grid        = b.action(peer.dapp_id, rc_bench::quota(1, 10, 20));
  off_grid.target_time = e3ap_time_target{time};
  refused(off_grid, e3ap_cause::invalid_request, "slot grid");
  for (unsigned i = 0; i != 4; ++i) {
    b.cell.run_slot();
  }
  EXPECT_EQ(b.cell.slices[0].max_rbs, 20U) << "nothing was applied";

  // A member that the cell has no slice for: the rest is applied and the outcome says so.
  auto partial = rc_bench::quota(1, 0, 50);
  partial.rrm_policy_ratio_list[0].members.push_back(partial.rrm_policy_ratio_list[0].members[0]);
  partial.rrm_policy_ratio_list[0].members[1].sd = 99;
  b.post(peer, b.action(peer.dapp_id, partial));
  b.cell.run_slot();
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  auto outcome = e3rc_codec::decode_outcome(response->control_outcome);
  ASSERT_TRUE(outcome) << outcome.detail;
  EXPECT_TRUE(outcome.value->applied_partially);
  EXPECT_EQ(b.cell.slices[0].max_rbs, 25U);
}

TEST(dapp_e3_rc_function, a_peer_without_radio_time_controls_at_the_next_slot_and_is_told_no_slot)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  rc_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), e3ap_capabilities{e3ap_capability::fragmentation});
  ASSERT_TRUE(peer.setup());
  auto action        = b.action(peer.dapp_id, rc_bench::quota(1, 0, 10));
  action.target_time = e3ap_time_target{e3ap_relative_slots{4}};
  auto refused       = peer.request_as<e3ap_control_response>(action);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->cause, e3ap_cause::invalid_request);
  EXPECT_NE(refused->detail.find("radioTime"), std::string::npos);

  b.post(peer, b.action(peer.dapp_id, rc_bench::quota(1, 0, 10)));
  b.cell.run_slot();
  EXPECT_EQ(b.cell.slices[0].max_rbs, 5U);
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->response_code, e3ap_response_code::positive);
  EXPECT_FALSE(response->applied_time);
}

// python/tests/test_ran_events.py writes and reads the same octets.
TEST(dapp_e3_rc_function, the_codec_matches_the_golden_vectors_that_python_shares)
{
  auto message = rc_bench::quota(1, 40, 60, 20);
  message.cell = 0;
  message.rrm_policy_ratio_list[0].members.push_back(message.rrm_policy_ratio_list[0].members[0]);
  message.rrm_policy_ratio_list[0].members[1].sd.reset();
  auto encoded = e3rc_codec::encode(message);
  ASSERT_TRUE(encoded) << encoded.detail;
  std::string hex;
  for (const uint8_t byte : *encoded.value) {
    char text[3];
    std::snprintf(text, sizeof(text), "%02x", byte);
    hex += text;
  }
  EXPECT_EQ(hex, "20000200060000004000f11080800000010000f11000a87850");
  auto decoded = e3rc_codec::decode_control(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(decoded.value->cell, std::optional<uint16_t>(0));
  ASSERT_EQ(decoded.value->rrm_policy_ratio_list.size(), 1U);
  const auto& group = decoded.value->rrm_policy_ratio_list[0];
  EXPECT_EQ(group.min_prb_policy_ratio, 40U);
  EXPECT_EQ(group.max_prb_policy_ratio, 60U);
  EXPECT_EQ(group.dedicated_prb_policy_ratio, 20U);
  ASSERT_EQ(group.members.size(), 2U);
  EXPECT_EQ(group.members[0].plmn_identity, plmn_identity::test_value().to_bytes());
  EXPECT_EQ(group.members[0].sd, std::optional<uint32_t>(1));
  EXPECT_FALSE(group.members[1].sd);

  auto outcome = e3rc_codec::encode(e3rc_control_outcome{true, 123456});
  ASSERT_TRUE(outcome) << outcome.detail;
  hex.clear();
  for (const uint8_t byte : *outcome.value) {
    char text[3];
    std::snprintf(text, sizeof(text), "%02x", byte);
    hex += text;
  }
  EXPECT_EQ(hex, "20000000000001e240");
}

// The REPORT services of E2SM-RC join RAN function 15 through the E3 adapter of their core: the RIC Style Types are
// telemetry identifiers, the E2SM-RC definition of the core is reportDefinition, and a subscription is admitted with
// the octets of E2. Without rc_control the function exists for its reports, and its control is refused for want of
// authority.
TEST(dapp_e3_rc_function, the_report_services_of_a_core_are_telemetry_of_the_function_also_without_its_control)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  auto core    = std::make_shared<ran_functions::scripted_function_core>();
  auto plane   = create_slot_control_plane();
  auto reports = ran_functions::create_e3_core_function(
      {.ran_function_id = e3ap_ran_function_rc, .ran_function_name = "E3SM-RC", .core = core});
  ASSERT_NE(reports, nullptr);
  synthetic_slot_cell     cell(*plane, to_du_cell_index(0), slot_point{1, 200, 0});
  e3ap_sctp_server_config config;
  config.transport.port         = 0;
  config.transport.idle_timeout = std::chrono::seconds(5);
  config.transport.timer_period = std::chrono::milliseconds(1);
  config.slot_control           = plane;
  config.cell_ids               = {0};
  config.rc_control.cells       = {{0, synthetic_slot_cell::cell_nof_rbs}};
  config.rc_control.reports     = reports;
  auto created                  = e3ap_sctp_server::create(nullptr, make_test_store(), config);
  ASSERT_TRUE(created) << created.detail;
  cell.run_slot();

  e3_test_peer peer(created.server->port(), with_radio_time());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  const e3ap_ran_function_definition* rc = nullptr;
  for (const auto& function : setup->ran_functions) {
    if (function.ran_function_identifier == e3ap_ran_function_rc) {
      rc = &function;
    }
  }
  ASSERT_NE(rc, nullptr);
  EXPECT_EQ(rc->telemetry_identifiers, (std::vector<uint16_t>{7}));
  EXPECT_EQ(rc->control_identifiers, (std::vector<uint16_t>{e3rc_control_slice_prb_quota}));
  auto data = e3rc_codec::decode_function(rc->ran_function_data);
  ASSERT_TRUE(data) << data.detail;
  EXPECT_EQ(data.value->report_definition, core->definition().encoded);
  EXPECT_EQ(data.value->actions.size(), 1U);

  e3ap_subscription_request request;
  request.dapp_identifier         = peer.dapp_id;
  request.ran_function_identifier = e3ap_ran_function_rc;
  request.telemetry_identifiers   = {7};
  const std::vector<uint8_t> trigger{0x01, 0x02};
  const std::vector<uint8_t> action{0x03};
  ASSERT_TRUE(ran_functions::pack_octet_pair(request.subscription_data, trigger, action));
  auto admitted = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(admitted);
  EXPECT_EQ(admitted->response_code, e3ap_response_code::positive) << admitted->detail;
  ASSERT_TRUE(wait_until([&core]() { return core->nof_live() == 1; }));

  // The control of the function needs rc_control.
  rc_bench other;
  auto     refused = peer.request_as<e3ap_control_response>(other.action(peer.dapp_id, rc_bench::quota(1, 10, 20)));
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->cause, e3ap_cause::authorization_rejected);

  // Without a core the function has no telemetry, and a subscription to it is refused.
  auto data_without = e3rc_codec::encode(e3rc_function_data{{{1, 2, 6, "Slice-level PRB quota", true}}, {}, {}});
  ASSERT_TRUE(data_without);
  auto decoded_without = e3rc_codec::decode_function(*data_without.value);
  ASSERT_TRUE(decoded_without);
  EXPECT_TRUE(decoded_without.value->report_definition.empty());
}
