// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "scheduler_slot_control_test_bench.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <cstring>

using namespace ocudu;

namespace {

/// Builds the actuation that sets the RB limits of the slice with S-NSSAI {1, 1} of the test bench.
slot_actuation make_slice1_actuation(uint64_t    request_id,
                                     unsigned    min_rbs,
                                     unsigned    max_rbs,
                                     slot_target target,
                                     uint32_t    validity_slots = 0)
{
  slot_actuation actuation;
  actuation.request_id                          = request_id;
  actuation.target                              = target;
  actuation.validity_slots                      = validity_slots;
  actuation.kind                                = slot_actuation_kind::slice_allocation;
  actuation.slice_allocation.nof_slices         = 1;
  actuation.slice_allocation.slices[0].plmn_bcd = plmn_identity::test_value().to_bcd();
  actuation.slice_allocation.slices[0].sst      = 1;
  actuation.slice_allocation.slices[0].sd       = 1;
  actuation.slice_allocation.slices[0].min_rbs  = static_cast<uint16_t>(min_rbs);
  actuation.slice_allocation.slices[0].max_rbs  = static_cast<uint16_t>(max_rbs);
  return actuation;
}

class scheduler_slot_mailbox_test : public scheduler_slot_control_test_bench, public ::testing::Test
{
protected:
  scheduler_slot_mailbox_test()
  {
    client = control->open_mailbox_client();
    control->subscribe_snapshot();
    rnti = add_slice_ue(get_nssai(1, 1));
    run_slot();
  }

  /// Runs one slot with a full buffer for the UE of slice 1 and reads its snapshot.
  void run_loaded_slot()
  {
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 100000});
    run_slot();
    ASSERT_TRUE(control->read_snapshot(*snapshot));
  }

  slot_clock_reading now()
  {
    slot_clock_reading reading;
    EXPECT_TRUE(control->read_clock(reading));
    return reading;
  }

  std::vector<slot_actuation_outcome> poll()
  {
    std::vector<slot_actuation_outcome> out(16);
    out.resize(control->poll_outcomes(client, out));
    return out;
  }

  /// RBs that the PDSCHs of the UE of slice 1 take in the slot of the last snapshot.
  unsigned slice1_pdsch_rbs() const
  {
    unsigned nof_rbs = 0;
    for (unsigned i = 0; i != snapshot->nof_dl_grants; ++i) {
      if (snapshot->dl_grants[i].rnti == static_cast<uint16_t>(rnti)) {
        nof_rbs += snapshot->dl_grants[i].nof_rbs;
      }
    }
    return nof_rbs;
  }

  const slot_snapshot_slice& slice1() const { return snapshot->slices[2]; }

  slot_mailbox_client_id         client   = no_slot_mailbox_client;
  rnti_t                         rnti     = rnti_t::INVALID_RNTI;
  std::unique_ptr<slot_snapshot> snapshot = std::make_unique<slot_snapshot>();
};

TEST_F(scheduler_slot_mailbox_test, slice_allocation_takes_effect_exactly_at_its_target_slot)
{
  static constexpr unsigned lead        = 7;
  static constexpr unsigned new_max_rbs = 6;
  const slot_clock_reading  start       = now();
  const slot_point_extended target      = to_slot_point_extended(start.slot) + lead;

  const slot_submit_result result = control->submit(
      client, make_slice1_actuation(77, 2, new_max_rbs, slot_target::at(target.sfn(), target.slot_index())));
  ASSERT_EQ(result.status, slot_submit_status::queued);
  EXPECT_EQ(result.target_slot_count, start.slot_count + lead);

  unsigned nof_grants_before = 0;
  unsigned nof_grants_after  = 0;
  for (unsigned i = 1; i != 60; ++i) {
    run_loaded_slot();
    const bool after = i >= lead;
    EXPECT_EQ(snapshot->clock.slot_count, start.slot_count + i);
    EXPECT_EQ(slice1().max_rbs, after ? new_max_rbs : slice1_max_rbs) << "slot " << i;
    EXPECT_EQ(slice1().min_rbs, after ? 2U : slice1_min_rbs) << "slot " << i;
    // The decision of the target slot already obeys the new limit.
    const unsigned nof_rbs = slice1_pdsch_rbs();
    if (nof_rbs != 0) {
      EXPECT_LE(nof_rbs, after ? new_max_rbs : slice1_max_rbs) << "slot " << i;
      (after ? nof_grants_after : nof_grants_before) += 1;
      if (not after) {
        EXPECT_GT(nof_rbs, new_max_rbs) << "The load fills the old limit, so the new one is observable";
      }
    }

    const auto outcomes = poll();
    if (i == lead) {
      ASSERT_EQ(outcomes.size(), 1U);
      EXPECT_EQ(outcomes[0].request_id, 77U);
      EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
      EXPECT_EQ(outcomes[0].slot, to_slot_time(target));
      EXPECT_EQ(outcomes[0].slot_count, start.slot_count + lead);
      EXPECT_EQ(outcomes[0].slot, snapshot->clock.slot);
    } else {
      EXPECT_TRUE(outcomes.empty());
    }
  }
  EXPECT_GT(nof_grants_before, 0U);
  EXPECT_GT(nof_grants_after, 0U);
}

TEST_F(scheduler_slot_mailbox_test, timed_slice_allocation_reverts_to_the_configured_limits)
{
  const slot_clock_reading start = now();
  ASSERT_EQ(control->submit(client, make_slice1_actuation(5, 3, 5, slot_target::after(3), 10)).status,
            slot_submit_status::queued);
  std::vector<std::pair<uint64_t, slot_actuation_result>> seen;
  for (unsigned i = 1; i != 30; ++i) {
    run_loaded_slot();
    const bool in_force = i >= 3 and i < 13;
    EXPECT_EQ(slice1().max_rbs, in_force ? 5U : slice1_max_rbs) << "slot " << i;
    EXPECT_EQ(slice1().min_rbs, in_force ? 3U : slice1_min_rbs) << "slot " << i;
    // The other configured slice keeps its limits throughout.
    EXPECT_EQ(snapshot->slices[3].max_rbs, cell_cfg().nof_dl_prbs);
    for (const auto& outcome : poll()) {
      seen.emplace_back(outcome.slot_count - start.slot_count, outcome.result);
    }
  }
  EXPECT_EQ(seen,
            (std::vector<std::pair<uint64_t, slot_actuation_result>>{{3, slot_actuation_result::applied},
                                                                     {13, slot_actuation_result::reverted}}));
}

TEST_F(scheduler_slot_mailbox_test, slice_that_the_cell_does_not_have_is_reported_as_partial)
{
  slot_actuation actuation                = make_slice1_actuation(9, 1, 4, slot_target::next());
  actuation.slice_allocation.nof_slices   = 2;
  actuation.slice_allocation.slices[1]    = actuation.slice_allocation.slices[0];
  actuation.slice_allocation.slices[1].sd = 99;
  ASSERT_EQ(control->submit(client, actuation).status, slot_submit_status::queued);
  run_loaded_slot();
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied_partially);
  EXPECT_EQ(slice1().max_rbs, 4U);
}

TEST_F(scheduler_slot_mailbox_test, slice_reconfiguration_request_without_target_applies_at_the_next_slot)
{
  du_cell_slice_reconfig_request req;
  req.cell_index = to_du_cell_index(0);
  req.policies_to_modify.push_back(
      du_cell_slice_reconfig_request::rrm_policy_config{.rrc_member = get_rrm_policy(1, 1), .rbs = {4, 9}});
  sched->handle_slice_reconfiguration_request(req);
  run_loaded_slot();
  EXPECT_EQ(slice1().min_rbs, 4U);
  EXPECT_EQ(slice1().max_rbs, 9U);
  EXPECT_TRUE(poll().empty()) << "A request without slot control reports no outcome";
}

TEST_F(scheduler_slot_mailbox_test, slice_reconfiguration_request_with_target_applies_at_that_slot_and_reports)
{
  const slot_clock_reading       start = now();
  du_cell_slice_reconfig_request req;
  req.cell_index = to_du_cell_index(0);
  req.policies_to_modify.push_back(
      du_cell_slice_reconfig_request::rrm_policy_config{.rrc_member = get_rrm_policy(1, 1), .rbs = {4, 9}});
  req.slot_control.emplace();
  req.slot_control->target         = slot_target::after(5);
  req.slot_control->request_id     = 1234;
  req.slot_control->mailbox_client = client;
  sched->handle_slice_reconfiguration_request(req);

  for (unsigned i = 1; i != 10; ++i) {
    run_loaded_slot();
    EXPECT_EQ(slice1().max_rbs, i >= 5 ? 9U : slice1_max_rbs) << "slot " << i;
    const auto outcomes = poll();
    if (i == 5) {
      ASSERT_EQ(outcomes.size(), 1U);
      EXPECT_EQ(outcomes[0].request_id, 1234U);
      EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
      EXPECT_EQ(outcomes[0].slot_count, start.slot_count + 5);
    } else {
      EXPECT_TRUE(outcomes.empty());
    }
  }
}

TEST_F(scheduler_slot_mailbox_test, slice_allocation_seam_shows_a_targeted_allocation_at_exactly_its_slot)
{
  static constexpr unsigned                             lead = 4;
  seams::seam_collector<seams::slice_allocation_record> seam;
  const slot_clock_reading                              start = now();
  ASSERT_EQ(control->submit(client, make_slice1_actuation(1, 3, 7, slot_target::after(lead))).status,
            slot_submit_status::queued);

  for (unsigned i = 1; i != 12; ++i) {
    seam.headers.clear();
    seam.records.clear();
    run_loaded_slot();
    // One record per slice per slot: the two default slices and the two configured ones.
    ASSERT_EQ(seam.drain(), 4U);
    for (unsigned slice = 0; slice != 4; ++slice) {
      const seams::slice_allocation_record& record = seam.records[slice];
      EXPECT_EQ(record.slice_id, slice);
      EXPECT_EQ(record.nof_slices, 4U);
      EXPECT_EQ(record.cell_nof_rbs, cell_cfg().nof_dl_prbs);
      EXPECT_EQ(seam.headers[slice].cell, 0U);
      EXPECT_EQ(seam.headers[slice].sfn, snapshot->clock.slot.sfn);
      EXPECT_EQ(seam.headers[slice].slot, snapshot->clock.slot.slot);
      // The seam and the snapshot of the slot agree.
      EXPECT_EQ(record.min_rbs, snapshot->slices[slice].min_rbs);
      EXPECT_EQ(record.max_rbs, snapshot->slices[slice].max_rbs);
      EXPECT_EQ(record.pdsch_rbs, snapshot->slices[slice].pdsch_rbs);
      EXPECT_EQ(record.pusch_rbs, snapshot->slices[slice].pusch_rbs);
      EXPECT_EQ(record.plmn_bcd, snapshot->slices[slice].plmn_bcd);
    }
    EXPECT_EQ(seam.records[2].sst, 1U);
    EXPECT_EQ(seam.records[2].sd, 1U);
    EXPECT_EQ(seam.records[2].max_rbs, i >= lead ? 7U : slice1_max_rbs) << "slot " << i;
    EXPECT_EQ(seam.records[2].min_rbs, i >= lead ? 3U : slice1_min_rbs) << "slot " << i;
    EXPECT_EQ(snapshot->clock.slot_count, start.slot_count + i);
  }
}

TEST_F(scheduler_slot_mailbox_test, slice_reconfiguration_request_with_a_passed_target_reports_the_slot_seen)
{
  const slot_clock_reading       start = now();
  const slot_point_extended      past  = to_slot_point_extended(start.slot) - 3;
  du_cell_slice_reconfig_request req;
  req.cell_index = to_du_cell_index(0);
  req.policies_to_modify.push_back(
      du_cell_slice_reconfig_request::rrm_policy_config{.rrc_member = get_rrm_policy(1, 1), .rbs = {4, 9}});
  req.slot_control.emplace();
  req.slot_control->target         = slot_target::at(past.hyper_sfn(), past.sfn(), past.slot_index());
  req.slot_control->request_id     = 55;
  req.slot_control->mailbox_client = client;
  sched->handle_slice_reconfiguration_request(req);

  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].request_id, 55U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::target_slot_missed);
  EXPECT_EQ(outcomes[0].slot, start.slot);
  EXPECT_EQ(outcomes[0].slot_count, start.slot_count);

  // Nothing is applied later.
  for (unsigned i = 0; i != 5; ++i) {
    run_loaded_slot();
    EXPECT_EQ(slice1().max_rbs, slice1_max_rbs);
  }
  EXPECT_TRUE(poll().empty());
}

/// What a run of the replay scenario produced, without the time stamps.
struct replay_trace {
  struct slot_entry {
    slot_time                        slot;
    uint64_t                         slot_count;
    std::vector<uint16_t>            slice_limits;
    std::vector<slot_snapshot_grant> dl_grants;
    std::vector<slot_snapshot_grant> ul_grants;
  };
  struct outcome_entry {
    uint64_t              request_id;
    slot_actuation_result result;
    slot_time             slot;
    uint64_t              slot_count;
  };
  std::vector<slot_entry>    slots;
  std::vector<outcome_entry> outcomes;
};

bool same_grants(const std::vector<slot_snapshot_grant>& lhs, const std::vector<slot_snapshot_grant>& rhs)
{
  return lhs.size() == rhs.size() and
         (lhs.empty() or std::memcmp(lhs.data(), rhs.data(), lhs.size() * sizeof(slot_snapshot_grant)) == 0);
}

/// Script of the replay scenario: the slot at which each actuation is submitted, and the actuation.
std::vector<std::pair<unsigned, slot_actuation>> make_replay_script()
{
  return {{3, make_slice1_actuation(1, 2, 6, slot_target::after(4))},
          {5, make_slice1_actuation(2, 4, 12, slot_target::after(10), 20)},
          {5, make_slice1_actuation(3, 1, 3, slot_target::after(6))},
          {40, make_slice1_actuation(4, 5, 15, slot_target::next())},
          {41, make_slice1_actuation(5, 8, 18, slot_target::after(2), 5)},
          {60, make_slice1_actuation(6, 0, 25, slot_target::after(1))}};
}

/// Runs the scenario from a fixed slot and returns its trace.
replay_trace run_replay_scenario()
{
  scheduler_slot_control_test_bench bench{slot_point{1, 1020, 3}};
  const slot_mailbox_client_id      client = bench.control->open_mailbox_client();
  bench.control->subscribe_snapshot();
  bench.add_slice_ue(scheduler_slot_control_test_bench::get_nssai(1, 1));
  bench.add_slice_ue(scheduler_slot_control_test_bench::get_nssai(1, 2));

  const auto   script   = make_replay_script();
  auto         snapshot = std::make_unique<slot_snapshot>();
  replay_trace trace;
  for (unsigned n = 0; n != 120; ++n) {
    for (const auto& step : script) {
      if (step.first == n) {
        EXPECT_EQ(bench.control->submit(client, step.second).status, slot_submit_status::queued);
      }
    }
    bench.push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 50000});
    bench.push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), LCID_MIN_DRB, 50000});
    bench.run_slot();

    EXPECT_TRUE(bench.control->read_snapshot(*snapshot));
    replay_trace::slot_entry entry;
    entry.slot       = snapshot->clock.slot;
    entry.slot_count = snapshot->clock.slot_count;
    for (unsigned i = 0; i != snapshot->nof_slices; ++i) {
      entry.slice_limits.push_back(snapshot->slices[i].min_rbs);
      entry.slice_limits.push_back(snapshot->slices[i].max_rbs);
      entry.slice_limits.push_back(snapshot->slices[i].pdsch_rbs);
    }
    entry.dl_grants.assign(snapshot->dl_grants, snapshot->dl_grants + snapshot->nof_dl_grants);
    entry.ul_grants.assign(snapshot->ul_grants, snapshot->ul_grants + snapshot->nof_ul_grants);
    trace.slots.push_back(std::move(entry));

    slot_actuation_outcome outcomes[16];
    const size_t           nof_outcomes = bench.control->poll_outcomes(client, outcomes);
    for (size_t i = 0; i != nof_outcomes; ++i) {
      trace.outcomes.push_back({outcomes[i].request_id, outcomes[i].result, outcomes[i].slot, outcomes[i].slot_count});
    }
  }
  return trace;
}

TEST(scheduler_slot_replay_test, replay_of_a_mailbox_script_reproduces_the_applied_slots_and_the_decisions)
{
  const replay_trace recorded = run_replay_scenario();
  const replay_trace replayed = run_replay_scenario();

  // Applied-slot equality.
  ASSERT_EQ(recorded.outcomes.size(), replayed.outcomes.size());
  for (size_t i = 0; i != recorded.outcomes.size(); ++i) {
    EXPECT_EQ(recorded.outcomes[i].request_id, replayed.outcomes[i].request_id);
    EXPECT_EQ(recorded.outcomes[i].result, replayed.outcomes[i].result);
    EXPECT_EQ(recorded.outcomes[i].slot, replayed.outcomes[i].slot);
    EXPECT_EQ(recorded.outcomes[i].slot_count, replayed.outcomes[i].slot_count);
  }

  // The script yields the expected sequence: slot counts are those of the submission plus the lead.
  using r = slot_actuation_result;
  std::vector<std::pair<uint64_t, r>> sequence;
  for (const auto& outcome : recorded.outcomes) {
    sequence.emplace_back(outcome.request_id, outcome.result);
  }
  EXPECT_EQ(sequence,
            (std::vector<std::pair<uint64_t, r>>{{1, r::applied},
                                                 {3, r::applied},
                                                 {2, r::applied},
                                                 {2, r::reverted},
                                                 {4, r::applied},
                                                 {5, r::applied},
                                                 {5, r::reverted},
                                                 {6, r::applied}}));

  // Snapshot equality, slot by slot.
  ASSERT_EQ(recorded.slots.size(), replayed.slots.size());
  unsigned nof_grants = 0;
  for (size_t i = 0; i != recorded.slots.size(); ++i) {
    EXPECT_EQ(recorded.slots[i].slot, replayed.slots[i].slot) << "slot " << i;
    EXPECT_EQ(recorded.slots[i].slot_count, replayed.slots[i].slot_count) << "slot " << i;
    EXPECT_EQ(recorded.slots[i].slice_limits, replayed.slots[i].slice_limits) << "slot " << i;
    EXPECT_TRUE(same_grants(recorded.slots[i].dl_grants, replayed.slots[i].dl_grants)) << "slot " << i;
    EXPECT_TRUE(same_grants(recorded.slots[i].ul_grants, replayed.slots[i].ul_grants)) << "slot " << i;
    nof_grants += recorded.slots[i].dl_grants.size();
  }
  EXPECT_GT(nof_grants, 0U);
}

} // namespace
