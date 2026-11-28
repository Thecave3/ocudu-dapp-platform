// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "scheduler_slot_control_test_bench.h"
#include "tests/unittests/dapp/fixtures/e3_test_peer.h"
#include "tests/unittests/dapp/fixtures/sctp_support.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/e3sm_rc.h"
#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp::e3;

namespace {

/// \brief Scheduler of the test bench behind an E3 agent, and a dApp on SCTP.
///
/// The dApp subscribes to the slot snapshot of every slot and to \c slice.allocation, and controls the PRB quota of
/// slice {1, 1} through RAN function 15. The test runs the scheduler one slot at a time and waits for the snapshot of
/// each slot to reach the dApp before it runs the next one, so that every slot is observed.
class dapp_e3_scheduler_slot_control : public scheduler_slot_control_test_bench, public ::testing::Test
{
protected:
  dapp_e3_scheduler_slot_control()
  {
    nof_prbs = static_cast<uint16_t>(cell_cfg().nof_dl_prbs);
    worker   = std::make_shared<seams::seam_drain_worker>();
    worker->start(std::chrono::milliseconds(1));

    e3ap_sctp_server_config config;
    config.transport.port         = 0;
    config.transport.idle_timeout = std::chrono::seconds(5);
    config.transport.timer_period = std::chrono::milliseconds(1);
    config.slot_control           = plane;
    config.seams                  = worker;
    config.cell_ids               = {0};
    config.rc_control.enabled     = true;
    config.rc_control.cells       = {{0, nof_prbs}};
    // Without kernel SCTP there is no E3 agent and SetUp() skips the test.
    if (!ocudu::dapp::test::sctp_sockets_available()) {
      return;
    }
    agent = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    EXPECT_TRUE(agent) << agent.detail;

    rnti = add_slice_ue(get_nssai(1, 1));
    run_slot();

    dapp = std::make_unique<e3_test_peer>(
        agent.server->port(), e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time});
    EXPECT_TRUE(dapp->setup());

    e3ap_subscription_request snapshots;
    snapshots.dapp_identifier         = dapp->dapp_id;
    snapshots.ran_function_identifier = e3ap_ran_function_ran_events;
    snapshots.telemetry_identifiers   = {static_cast<uint16_t>(ran_events_stream::slot_snapshot)};
    snapshots.time_alignment          = e3ap_time_alignment{1, 0, uint16_t{0}};
    auto first                        = dapp->request_as<e3ap_subscription_response>(snapshots);
    EXPECT_TRUE(first && first->response_code == e3ap_response_code::positive);

    e3ap_subscription_request slices;
    slices.dapp_identifier         = dapp->dapp_id;
    slices.ran_function_identifier = e3ap_ran_function_ran_events;
    slices.telemetry_identifiers   = {static_cast<uint16_t>(ran_events_stream::slice_allocation)};
    auto second                    = dapp->request_as<e3ap_subscription_response>(slices);
    EXPECT_TRUE(second && second->response_code == e3ap_response_code::positive);
  }

  void SetUp() override { OCUDU_SKIP_WITHOUT_SCTP(); }

  ~dapp_e3_scheduler_slot_control() override
  {
    dapp.reset();
    agent.server.reset();
    worker->stop();
  }

  /// What the dApp saw of one slot.
  struct observed_slot {
    e3ap_radio_time                      time;
    std::shared_ptr<const slot_snapshot> snapshot;
  };

  /// Runs one slot with a full downlink buffer for the UE and returns what the dApp received of it.
  observed_slot run_observed_slot()
  {
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 100000});
    run_slot();
    observed_slot observed;
    while (true) {
      auto indication = dapp->next_indication();
      if (!indication) {
        ADD_FAILURE() << "the snapshot of a slot did not reach the dApp";
        return observed;
      }
      auto records = ran_events_codec::decode_indication(indication->payload);
      if (!records) {
        ADD_FAILURE() << records.detail;
        return observed;
      }
      if (indication->head.telemetry_identifier ==
          std::optional<uint16_t>(static_cast<uint16_t>(ran_events_stream::slice_allocation))) {
        for (auto& record : *records.value) {
          slice_records.push_back(std::move(record));
        }
        continue;
      }
      EXPECT_TRUE(indication->head.radio_time.has_value());
      EXPECT_EQ(records.value->front().header.dropped, 0U) << "no slot is missing";
      observed.time     = indication->head.radio_time.value_or(e3ap_radio_time{});
      observed.snapshot = std::get<ran_events_snapshot>(records.value->front().body).snapshot;
      return observed;
    }
  }

  /// Sends the PRB quota of slice {1, 1} in percent of the cell and returns once the agent queued it.
  uint32_t send_quota(uint8_t                         minimum,
                      uint8_t                         maximum,
                      std::optional<e3ap_time_target> target,
                      std::optional<uint32_t>         validity = std::nullopt)
  {
    e3rc_policy_member member;
    member.plmn_identity = plmn_identity::test_value().to_bytes();
    member.sst           = 1;
    member.sd            = 1;
    e3rc_control_message message;
    message.rrm_policy_ratio_list.push_back({{member}, minimum, maximum, 0});
    auto encoded = e3rc_codec::encode(message);
    EXPECT_TRUE(encoded) << encoded.detail;

    e3ap_dapp_control_action action;
    action.dapp_identifier         = dapp->dapp_id;
    action.ran_function_identifier = e3ap_ran_function_rc;
    action.control_identifier      = e3rc_control_slice_prb_quota;
    action.action_data             = *encoded.value;
    action.request_ack             = true;
    action.target_time             = target;
    action.validity_slots          = validity;
    const uint64_t before = agent.server->metrics().control_requests + agent.server->metrics().control_failures;
    const uint32_t id     = dapp->post(action);
    // The control reaches the mailbox before the scheduler runs another slot.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (agent.server->metrics().control_requests + agent.server->metrics().control_failures == before &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return id;
  }

  unsigned rbs_of(uint8_t ratio) const { return static_cast<unsigned>(ratio) * nof_prbs / 100; }

  static const slot_snapshot_slice& slice1(const slot_snapshot& snapshot) { return snapshot.slices[2]; }

  unsigned ue_pdsch_rbs(const slot_snapshot& snapshot) const
  {
    unsigned total = 0;
    for (unsigned i = 0; i != snapshot.nof_dl_grants; ++i) {
      if (snapshot.dl_grants[i].rnti == static_cast<uint16_t>(rnti)) {
        total += snapshot.dl_grants[i].nof_rbs;
      }
    }
    return total;
  }

  static uint64_t radio_index(const e3ap_radio_time& time)
  {
    return (static_cast<uint64_t>(time.hyper_frame.value_or(0)) * 1024U + time.frame) * time.slots_per_frame +
           time.slot;
  }

  static bool same_slot(const e3ap_radio_time& left, const e3ap_radio_time& right)
  {
    return left.frame == right.frame && left.slot == right.slot && left.slots_per_frame == right.slots_per_frame &&
           left.hyper_frame == right.hyper_frame;
  }

  uint16_t                                  nof_prbs = 0;
  rnti_t                                    rnti     = rnti_t::INVALID_RNTI;
  std::shared_ptr<seams::seam_drain_worker> worker;
  e3ap_sctp_server_create_result            agent{nullptr, {}};
  std::unique_ptr<e3_test_peer>             dapp;
  std::vector<ran_events_record>            slice_records;
};

TEST_F(dapp_e3_scheduler_slot_control, a_dapp_sees_its_slice_quota_in_the_snapshot_of_exactly_the_target_slot)
{
  static constexpr unsigned lead        = 9;
  static constexpr uint8_t  new_maximum = 12;
  ASSERT_LT(rbs_of(new_maximum), slice1_max_rbs) << "the new limit is observable under load";

  const observed_slot start = run_observed_slot();
  ASSERT_NE(start.snapshot, nullptr);
  EXPECT_EQ(slice1(*start.snapshot).max_rbs, slice1_max_rbs);
  const uint32_t id = send_quota(4, new_maximum, e3ap_time_target{e3ap_relative_slots{lead}});

  std::optional<e3ap_radio_time> target;
  unsigned                       nof_grants_before = 0;
  unsigned                       nof_grants_after  = 0;
  for (unsigned i = 1; i != lead + 30; ++i) {
    const observed_slot now = run_observed_slot();
    ASSERT_NE(now.snapshot, nullptr);
    ASSERT_EQ(now.snapshot->clock.slot_count, start.snapshot->clock.slot_count + i) << "every slot is observed";
    const bool after = i >= lead;
    EXPECT_EQ(slice1(*now.snapshot).max_rbs, after ? rbs_of(new_maximum) : slice1_max_rbs) << "slot " << i;
    EXPECT_EQ(slice1(*now.snapshot).min_rbs, after ? rbs_of(4) : slice1_min_rbs) << "slot " << i;
    // The decision of the target slot already obeys the quota.
    const unsigned rbs = ue_pdsch_rbs(*now.snapshot);
    if (rbs != 0) {
      EXPECT_LE(rbs, after ? rbs_of(new_maximum) : slice1_max_rbs) << "slot " << i;
      (after ? nof_grants_after : nof_grants_before) += 1;
    }
    if (i == lead) {
      target = now.time;
    }
  }
  EXPECT_GT(nof_grants_before, 0U);
  EXPECT_GT(nof_grants_after, 0U);

  // The answer names the slot whose snapshot first showed the quota.
  auto response = dapp->receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->request_id, id);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->applied_time);
  ASSERT_TRUE(target);
  EXPECT_TRUE(same_slot(*response->applied_time, *target))
      << "applied " << response->applied_time->frame << "." << response->applied_time->slot << ", snapshot "
      << target->frame << "." << target->slot;
  auto outcome = e3rc_codec::decode_outcome(response->control_outcome);
  ASSERT_TRUE(outcome) << outcome.detail;
  EXPECT_EQ(outcome.value->slot_count, start.snapshot->clock.slot_count + lead);

  // The slice.allocation stream tells the same story, one record per slice and slot.
  unsigned nof_before = 0;
  unsigned nof_after  = 0;
  for (const auto& record : slice_records) {
    const auto& slice = std::get<seams::slice_allocation_record>(record.body);
    if (slice.sst != 1 || slice.sd != 1) {
      continue;
    }
    ASSERT_TRUE(record.header.radio_time);
    const bool before = radio_index(*record.header.radio_time) < radio_index(*target);
    EXPECT_EQ(slice.max_rbs, before ? slice1_max_rbs : rbs_of(new_maximum));
    (before ? nof_before : nof_after) += 1;
  }
  EXPECT_GT(nof_before, 0U);
  EXPECT_GT(nof_after, 0U);
}

TEST_F(dapp_e3_scheduler_slot_control, a_missed_target_is_refused_and_changes_nothing)
{
  const observed_slot start = run_observed_slot();
  ASSERT_NE(start.snapshot, nullptr);

  // One slot ahead is closer than the minimum lead of the function.
  uint32_t id     = send_quota(0, 5, e3ap_time_target{e3ap_relative_slots{1}});
  auto     missed = dapp->receive_as<e3ap_control_response>();
  ASSERT_TRUE(missed);
  EXPECT_EQ(missed->request_id, id);
  EXPECT_EQ(missed->response_code, e3ap_response_code::negative);
  EXPECT_EQ(missed->cause, e3ap_cause::target_time_missed);
  ASSERT_TRUE(missed->applied_time);
  EXPECT_TRUE(same_slot(*missed->applied_time, start.time)) << "the slot the RAN was in";

  // The slot of the last snapshot has passed.
  e3ap_radio_time past = start.time;
  past.utc_ns.reset();
  id     = send_quota(0, 5, e3ap_time_target{past});
  missed = dapp->receive_as<e3ap_control_response>();
  ASSERT_TRUE(missed);
  EXPECT_EQ(missed->request_id, id);
  EXPECT_EQ(missed->cause, e3ap_cause::target_time_missed);

  for (unsigned i = 0; i != 10; ++i) {
    const observed_slot now = run_observed_slot();
    ASSERT_NE(now.snapshot, nullptr);
    EXPECT_EQ(slice1(*now.snapshot).max_rbs, slice1_max_rbs) << "a late control is never applied";
  }
}

TEST_F(dapp_e3_scheduler_slot_control, a_quota_with_a_validity_reverts_in_the_snapshot_of_the_slot_it_ends_at)
{
  static constexpr unsigned lead     = 4;
  static constexpr unsigned validity = 12;
  const observed_slot       start    = run_observed_slot();
  ASSERT_NE(start.snapshot, nullptr);
  send_quota(0, 8, e3ap_time_target{e3ap_relative_slots{lead}}, validity);
  for (unsigned i = 1; i != lead + validity + 10; ++i) {
    const observed_slot now = run_observed_slot();
    ASSERT_NE(now.snapshot, nullptr);
    const bool in_force = i >= lead && i < lead + validity;
    EXPECT_EQ(slice1(*now.snapshot).max_rbs, in_force ? rbs_of(8) : slice1_max_rbs) << "slot " << i;
    EXPECT_EQ(slice1(*now.snapshot).min_rbs, in_force ? 0U : slice1_min_rbs) << "slot " << i;
    const unsigned rbs = ue_pdsch_rbs(*now.snapshot);
    if (rbs != 0) {
      EXPECT_LE(rbs, in_force ? rbs_of(8) : slice1_max_rbs) << "slot " << i;
    }
  }
  auto response = dapp->receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
}

} // namespace
