// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/scheduler/slot_control/slot_cell_control_impl.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include <cstring>
#include <gtest/gtest.h>
#include <map>
#include <thread>
#include <vector>

using namespace ocudu;

namespace {

/// Handler that keeps one number as the state of the cell: the minimum RBs of the first slice of an actuation.
struct recording_handler final : slot_actuation_handler {
  slot_actuation_result apply(const slot_actuation& actuation) noexcept override
  {
    state = actuation.slice_allocation.slices[0].min_rbs;
    applied.push_back(actuation);
    return next_result;
  }

  void capture(slot_actuation_kind kind, slot_actuation& baseline) noexcept override
  {
    baseline                                    = slot_actuation{};
    baseline.kind                               = kind;
    baseline.slice_allocation.nof_slices        = 1;
    baseline.slice_allocation.slices[0].min_rbs = state;
    baseline.slice_allocation.slices[0].max_rbs = 270;
    ++nof_captures;
  }

  uint16_t                    state = 7;
  std::vector<slot_actuation> applied;
  unsigned                    nof_captures = 0;
  slot_actuation_result       next_result  = slot_actuation_result::applied;
};

slot_actuation make_actuation(uint64_t request_id, uint16_t min_rbs, slot_target target, uint32_t validity = 0)
{
  slot_actuation actuation;
  actuation.request_id                         = request_id;
  actuation.target                             = target;
  actuation.validity_slots                     = validity;
  actuation.kind                               = slot_actuation_kind::slice_allocation;
  actuation.slice_allocation.nof_slices        = 1;
  actuation.slice_allocation.slices[0].sst     = 1;
  actuation.slice_allocation.slices[0].sd      = 1;
  actuation.slice_allocation.slices[0].min_rbs = min_rbs;
  actuation.slice_allocation.slices[0].max_rbs = 270;
  return actuation;
}

class slot_mailbox_test : public ::testing::Test
{
protected:
  slot_mailbox_test() : owner(std::make_unique<slot_cell_control_impl>(to_du_cell_index(1))), control(*owner)
  {
    client = control.open_mailbox_client();
  }

  /// Runs the start of the next slot, as the scheduler does.
  void run_slot(unsigned advance = 1)
  {
    if (started) {
      slot += advance;
    }
    started = true;
    control.on_slot_start(slot, std::chrono::steady_clock::now(), handler);
  }

  std::vector<slot_actuation_outcome> poll(slot_mailbox_client_id id)
  {
    std::vector<slot_actuation_outcome> out(64);
    out.resize(control.poll_outcomes(id, out));
    return out;
  }
  std::vector<slot_actuation_outcome> poll() { return poll(client); }

  uint64_t now_count()
  {
    slot_clock_reading reading;
    EXPECT_TRUE(control.read_clock(reading));
    return reading.slot_count;
  }

  std::unique_ptr<slot_cell_control_impl> owner;
  slot_cell_control_impl&                 control;
  recording_handler                       handler;
  slot_mailbox_client_id                  client = no_slot_mailbox_client;
  /// Close to the end of a hyper frame so that targets cross the SFN wrap.
  slot_point_extended slot{slot_point{1, 1023, 10}, 3};
  bool                started = false;
};

TEST_F(slot_mailbox_test, next_slot_target_applies_at_the_first_slot_and_reports_it)
{
  ASSERT_NE(client, no_slot_mailbox_client);
  // A next-slot target needs no slot clock.
  const slot_submit_result result = control.submit(client, make_actuation(11, 30, slot_target::next()));
  EXPECT_EQ(result.status, slot_submit_status::queued);
  EXPECT_FALSE(result.slot_seen.valid());
  EXPECT_TRUE(poll().empty());

  run_slot();
  ASSERT_EQ(handler.applied.size(), 1U);
  EXPECT_EQ(handler.state, 30U);
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].request_id, 11U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  EXPECT_EQ(outcomes[0].kind, slot_actuation_kind::slice_allocation);
  EXPECT_EQ(outcomes[0].slot, to_slot_time(slot));
  EXPECT_EQ(outcomes[0].slot_count, 0U);
  EXPECT_EQ(outcomes[0].target_slot_count, 0U);
  EXPECT_NE(outcomes[0].monotonic_ns, 0U);

  // Nothing is left to do in the following slots.
  run_slot();
  run_slot();
  EXPECT_EQ(handler.applied.size(), 1U);
  EXPECT_TRUE(poll().empty());
}

TEST_F(slot_mailbox_test, targets_apply_exactly_at_their_slot_in_target_order)
{
  run_slot();
  const uint64_t base = now_count();

  // Submitted out of order: relative, absolute across the SFN wrap, absolute with the hyper SFN.
  slot_point_extended at5 = slot + 5;
  slot_point_extended at3 = slot + 3;
  ASSERT_EQ(at3.sfn(), 1023U);
  ASSERT_EQ(at5.sfn(), 1023U);
  slot_point_extended at12 = slot + 12;
  ASSERT_EQ(at12.sfn(), 0U) << "The target lies in the next hyper frame";

  auto r1 = control.submit(client, make_actuation(1, 41, slot_target::after(8)));
  auto r2 = control.submit(client, make_actuation(2, 42, slot_target::at(at12.sfn(), at12.slot_index())));
  auto r3 =
      control.submit(client, make_actuation(3, 43, slot_target::at(at5.hyper_sfn(), at5.sfn(), at5.slot_index())));
  auto r4 = control.submit(client, make_actuation(4, 44, slot_target::at(at3.sfn(), at3.slot_index())));
  // Two actuations for the same slot apply in the order of their submission.
  auto r5 = control.submit(client, make_actuation(5, 45, slot_target::after(3)));
  for (const auto& r : {r1, r2, r3, r4, r5}) {
    ASSERT_EQ(r.status, slot_submit_status::queued);
    EXPECT_EQ(r.slot_seen, to_slot_time(slot));
    EXPECT_EQ(r.slot_seen_count, base);
  }
  EXPECT_EQ(r1.target_slot_count, base + 8);
  EXPECT_EQ(r2.target_slot_count, base + 12);
  EXPECT_EQ(r3.target_slot_count, base + 5);
  EXPECT_EQ(r4.target_slot_count, base + 3);

  std::map<uint64_t, uint64_t> applied_at;
  std::vector<uint64_t>        order;
  for (unsigned i = 0; i != 14; ++i) {
    run_slot();
    for (const auto& outcome : poll()) {
      EXPECT_EQ(outcome.result, slot_actuation_result::applied);
      EXPECT_EQ(outcome.slot_count, outcome.target_slot_count);
      EXPECT_EQ(outcome.slot_count, now_count());
      EXPECT_EQ(outcome.slot, to_slot_time(slot));
      applied_at[outcome.request_id] = outcome.slot_count - base;
      order.push_back(outcome.request_id);
    }
  }
  EXPECT_EQ(applied_at[1], 8U);
  EXPECT_EQ(applied_at[2], 12U);
  EXPECT_EQ(applied_at[3], 5U);
  EXPECT_EQ(applied_at[4], 3U);
  EXPECT_EQ(applied_at[5], 3U);
  EXPECT_EQ(order, (std::vector<uint64_t>{4, 5, 3, 1, 2}));
  EXPECT_EQ(handler.applied.size(), 5U);
  EXPECT_EQ(handler.state, 42U);
}

TEST_F(slot_mailbox_test, submission_rejects_malformed_and_late_actuations_without_reaching_the_scheduler)
{
  // No slot clock yet.
  EXPECT_EQ(control.submit(client, make_actuation(1, 10, slot_target::after(4))).status,
            slot_submit_status::no_slot_clock);
  run_slot();

  slot_actuation bad              = make_actuation(2, 10, slot_target::next());
  bad.slice_allocation.nof_slices = 0;
  EXPECT_EQ(control.submit(client, bad).status, slot_submit_status::invalid);
  bad                                    = make_actuation(2, 10, slot_target::next());
  bad.slice_allocation.slices[0].max_rbs = 5;
  EXPECT_EQ(control.submit(client, bad).status, slot_submit_status::invalid) << "min > max";
  bad                                    = make_actuation(2, 10, slot_target::next());
  bad.slice_allocation.slices[0].ded_rbs = 11;
  EXPECT_EQ(control.submit(client, bad).status, slot_submit_status::invalid) << "dedicated > min";
  bad                                    = make_actuation(2, 10, slot_target::next());
  bad.slice_allocation.slices[0].max_rbs = 276;
  EXPECT_EQ(control.submit(client, bad).status, slot_submit_status::invalid) << "max > 275";
  bad      = make_actuation(2, 10, slot_target::next());
  bad.kind = static_cast<slot_actuation_kind>(99);
  EXPECT_EQ(control.submit(client, bad).status, slot_submit_status::invalid);
  EXPECT_EQ(control.submit(client, make_actuation(2, 10, slot_target::after(0))).status, slot_submit_status::invalid);
  EXPECT_EQ(control.submit(client, make_actuation(2, 10, slot_target::after(20481))).status,
            slot_submit_status::invalid);
  EXPECT_EQ(control.submit(client, make_actuation(2, 10, slot_target::at(1024, 0))).status,
            slot_submit_status::invalid);
  EXPECT_EQ(control.submit(client, make_actuation(2, 10, slot_target::at(5, 20))).status, slot_submit_status::invalid)
      << "Slot index beyond the frame of the numerology";
  EXPECT_EQ(control.submit(static_cast<slot_mailbox_client_id>(5), make_actuation(2, 10, slot_target::next())).status,
            slot_submit_status::invalid)
      << "Unknown client";

  // Minimum lead.
  EXPECT_EQ(control.minimum_lead_slots(), 1U);
  control.set_minimum_lead_slots(4);
  EXPECT_EQ(control.minimum_lead_slots(), 4U);
  slot_submit_result late = control.submit(client, make_actuation(3, 10, slot_target::after(3)));
  EXPECT_EQ(late.status, slot_submit_status::target_slot_missed);
  EXPECT_EQ(late.slot_seen, to_slot_time(slot));
  EXPECT_EQ(control.submit(client, make_actuation(3, 10, slot_target::after(4))).status, slot_submit_status::queued);
  // The slot that the scheduler is deciding and the slots before it have passed.
  EXPECT_EQ(control.submit(client, make_actuation(4, 10, slot_target::at(slot.sfn(), slot.slot_index()))).status,
            slot_submit_status::target_slot_missed);
  const slot_point_extended past = slot - 2;
  EXPECT_EQ(
      control.submit(client, make_actuation(4, 10, slot_target::at(past.hyper_sfn(), past.sfn(), past.slot_index())))
          .status,
      slot_submit_status::target_slot_missed);

  EXPECT_TRUE(handler.applied.empty());
  EXPECT_TRUE(poll().empty());
}

TEST_F(slot_mailbox_test, target_that_falls_in_a_skipped_slot_is_missed_and_reports_the_slot_seen)
{
  run_slot();
  const uint64_t base = now_count();
  ASSERT_EQ(control.submit(client, make_actuation(1, 50, slot_target::after(2))).status, slot_submit_status::queued);
  ASSERT_EQ(control.submit(client, make_actuation(2, 51, slot_target::after(4))).status, slot_submit_status::queued);

  // The scheduler jumps over the first target.
  run_slot(4);
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 2U);
  EXPECT_EQ(outcomes[0].request_id, 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::target_slot_missed);
  EXPECT_EQ(outcomes[0].target_slot_count, base + 2);
  EXPECT_EQ(outcomes[0].slot_count, base + 4);
  EXPECT_EQ(outcomes[0].slot, to_slot_time(slot));
  EXPECT_EQ(outcomes[1].request_id, 2U);
  EXPECT_EQ(outcomes[1].result, slot_actuation_result::applied);
  ASSERT_EQ(handler.applied.size(), 1U);
  EXPECT_EQ(handler.state, 51U);
}

TEST_F(slot_mailbox_test, actuation_that_arrives_after_its_target_is_missed)
{
  run_slot();
  const uint64_t base = now_count();
  // The scheduler does not see the submission before it has run past the target: it skips two slots at once.
  ASSERT_EQ(control.submit(client, make_actuation(1, 50, slot_target::after(1))).status, slot_submit_status::queued);
  run_slot(2);
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::target_slot_missed);
  EXPECT_EQ(outcomes[0].target_slot_count, base + 1);
  EXPECT_EQ(outcomes[0].slot_count, base + 2);
  EXPECT_TRUE(handler.applied.empty());
}

TEST_F(slot_mailbox_test, validity_restores_the_previous_state_after_the_given_number_of_slots)
{
  run_slot();
  const uint64_t base = now_count();
  ASSERT_EQ(handler.state, 7U);
  ASSERT_EQ(control.submit(client, make_actuation(1, 60, slot_target::after(2), 5)).status, slot_submit_status::queued);

  for (unsigned i = 1; i != 12; ++i) {
    run_slot();
    const uint16_t expected = (i >= 2 and i < 7) ? 60 : 7;
    EXPECT_EQ(handler.state, expected) << "slot " << i;
    const auto outcomes = poll();
    if (i == 2) {
      ASSERT_EQ(outcomes.size(), 1U);
      EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
    } else if (i == 7) {
      ASSERT_EQ(outcomes.size(), 1U);
      EXPECT_EQ(outcomes[0].request_id, 1U);
      EXPECT_EQ(outcomes[0].result, slot_actuation_result::reverted);
      EXPECT_EQ(outcomes[0].slot_count, base + 7);
      EXPECT_EQ(outcomes[0].target_slot_count, base + 2);
    } else {
      EXPECT_TRUE(outcomes.empty());
    }
  }
  EXPECT_EQ(handler.nof_captures, 1U);
}

TEST_F(slot_mailbox_test, later_actuation_supersedes_a_timed_one)
{
  run_slot();
  // Timed, then timed again before the first expires: the state to restore stays the original one.
  ASSERT_EQ(control.submit(client, make_actuation(1, 60, slot_target::after(1), 10)).status,
            slot_submit_status::queued);
  ASSERT_EQ(control.submit(client, make_actuation(2, 61, slot_target::after(3), 4)).status, slot_submit_status::queued);
  std::vector<std::pair<uint64_t, slot_actuation_result>> seen;
  for (unsigned i = 1; i != 10; ++i) {
    run_slot();
    for (const auto& outcome : poll()) {
      seen.emplace_back(outcome.request_id, outcome.result);
    }
    const uint16_t expected = i < 1 ? 7 : i < 3 ? 60 : i < 7 ? 61 : 7;
    EXPECT_EQ(handler.state, expected) << "slot " << i;
  }
  using r = slot_actuation_result;
  EXPECT_EQ(
      seen,
      (std::vector<std::pair<uint64_t, r>>{{1, r::applied}, {1, r::superseded}, {2, r::applied}, {2, r::reverted}}));
  EXPECT_EQ(handler.nof_captures, 1U);

  // Timed, then a persistent one: the timed one ends at that slot. The state that it replaced is restored first, for
  // the slices that the persistent one does not name, and nothing is restored later.
  seen.clear();
  handler.applied.clear();
  ASSERT_EQ(control.submit(client, make_actuation(3, 70, slot_target::after(1), 3)).status, slot_submit_status::queued);
  ASSERT_EQ(control.submit(client, make_actuation(4, 71, slot_target::after(2))).status, slot_submit_status::queued);
  for (unsigned i = 0; i != 8; ++i) {
    run_slot();
    for (const auto& outcome : poll()) {
      seen.emplace_back(outcome.request_id, outcome.result);
    }
  }
  EXPECT_EQ(seen, (std::vector<std::pair<uint64_t, r>>{{3, r::applied}, {3, r::superseded}, {4, r::applied}}));
  EXPECT_EQ(handler.state, 71U);
  ASSERT_EQ(handler.applied.size(), 3U);
  EXPECT_EQ(handler.applied[0].request_id, 3U);
  EXPECT_EQ(handler.applied[1].slice_allocation.slices[0].min_rbs, 7U) << "the baseline of the timed actuation";
  EXPECT_EQ(handler.applied[2].request_id, 4U);
}

TEST_F(slot_mailbox_test, partial_application_is_reported)
{
  handler.next_result = slot_actuation_result::applied_partially;
  ASSERT_EQ(control.submit(client, make_actuation(1, 20, slot_target::next())).status, slot_submit_status::queued);
  run_slot();
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied_partially);
}

TEST_F(slot_mailbox_test, full_mailbox_rejects_and_full_pending_list_discards)
{
  run_slot();
  // The ring between the submitters and the scheduler holds 64 actuations.
  for (unsigned i = 0; i != 64; ++i) {
    ASSERT_EQ(control.submit(client, make_actuation(i, 20, slot_target::after(100))).status,
              slot_submit_status::queued);
  }
  EXPECT_EQ(control.submit(client, make_actuation(64, 20, slot_target::after(100))).status,
            slot_submit_status::mailbox_full);

  // Once the scheduler took them, the ring accepts again but the pending list is full.
  run_slot();
  EXPECT_TRUE(poll().empty());
  ASSERT_EQ(control.submit(client, make_actuation(65, 20, slot_target::after(50))).status, slot_submit_status::queued);
  run_slot();
  auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].request_id, 65U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::discarded);

  // A stopped cell discards what waits.
  control.on_cell_stop();
  outcomes = poll();
  ASSERT_EQ(outcomes.size(), 64U);
  for (const auto& outcome : outcomes) {
    EXPECT_EQ(outcome.result, slot_actuation_result::discarded);
  }
  for (unsigned i = 0; i != 120; ++i) {
    run_slot();
  }
  EXPECT_TRUE(handler.applied.empty());
  EXPECT_TRUE(poll().empty());
}

TEST_F(slot_mailbox_test, outcomes_go_to_the_client_that_submitted_and_overflow_is_counted)
{
  const slot_mailbox_client_id other = control.open_mailbox_client();
  ASSERT_NE(other, no_slot_mailbox_client);
  ASSERT_NE(other, client);
  ASSERT_EQ(control.submit(client, make_actuation(1, 20, slot_target::next())).status, slot_submit_status::queued);
  ASSERT_EQ(control.submit(other, make_actuation(2, 21, slot_target::next())).status, slot_submit_status::queued);
  ASSERT_EQ(control.submit(no_slot_mailbox_client, make_actuation(3, 22, slot_target::next())).status,
            slot_submit_status::queued);
  run_slot();
  EXPECT_EQ(handler.applied.size(), 3U);
  auto mine   = poll(client);
  auto theirs = poll(other);
  ASSERT_EQ(mine.size(), 1U);
  ASSERT_EQ(theirs.size(), 1U);
  EXPECT_EQ(mine[0].request_id, 1U);
  EXPECT_EQ(theirs[0].request_id, 2U);

  // A client that does not poll loses the outcomes beyond the 128 that its ring holds.
  for (unsigned round = 0; round != 3; ++round) {
    for (unsigned i = 0; i != 50; ++i) {
      ASSERT_EQ(control.submit(client, make_actuation(100 + i, 20, slot_target::next())).status,
                slot_submit_status::queued);
    }
    run_slot();
  }
  EXPECT_EQ(control.nof_lost_outcomes(client), 22U);
  EXPECT_EQ(control.nof_lost_outcomes(other), 0U);

  // Handles are limited.
  unsigned nof_opened = 2;
  while (control.open_mailbox_client() != no_slot_mailbox_client) {
    ++nof_opened;
    ASSERT_LE(nof_opened, 64U);
  }
  EXPECT_EQ(nof_opened, 8U);
}

TEST_F(slot_mailbox_test, control_applied_seam_carries_every_outcome)
{
  struct collector final : seams::seam_record_visitor {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      seams::slot_control_applied_record record;
      ASSERT_EQ(payload.size(), sizeof(record));
      std::memcpy(&record, payload.data(), sizeof(record));
      headers.push_back(header);
      records.push_back(record);
    }
    std::vector<seams::seam_record_header>          headers;
    std::vector<seams::slot_control_applied_record> records;
  } records;
  seams::seam_registry& registry = seams::seam_registry::instance();
  registry.drain(seams::seam_id::slot_control_applied, records);
  records.headers.clear();
  records.records.clear();
  ASSERT_TRUE(registry.arm(seams::seam_id::slot_control_applied));

  run_slot();
  const uint64_t base = now_count();
  ASSERT_EQ(control.submit(client, make_actuation(21, 20, slot_target::after(2), 1)).status,
            slot_submit_status::queued);
  for (unsigned i = 0; i != 4; ++i) {
    run_slot();
  }
  registry.disarm(seams::seam_id::slot_control_applied);
  registry.drain(seams::seam_id::slot_control_applied, records);

  ASSERT_EQ(records.records.size(), 2U);
  EXPECT_EQ(records.records[0].request_id, 21U);
  EXPECT_EQ(records.records[0].result, static_cast<uint8_t>(slot_actuation_result::applied));
  EXPECT_EQ(records.records[0].kind, static_cast<uint8_t>(slot_actuation_kind::slice_allocation));
  EXPECT_EQ(records.records[0].client, client);
  EXPECT_EQ(records.records[0].slot_count, base + 2);
  EXPECT_EQ(records.records[0].target_slot_count, base + 2);
  EXPECT_EQ(records.headers[0].cell, 1U);
  const slot_point_extended applied_slot = slot - 2;
  EXPECT_EQ(records.headers[0].sfn, applied_slot.sfn());
  EXPECT_EQ(records.headers[0].slot, applied_slot.slot_index());
  EXPECT_EQ(records.records[0].hyper_sfn, applied_slot.hyper_sfn());
  EXPECT_EQ(records.records[1].result, static_cast<uint8_t>(slot_actuation_result::reverted));
  EXPECT_EQ(records.records[1].slot_count, base + 3);
}

/// Actor that issues a scripted actuation at given slot counts.
struct scripted_actor final : slot_actor {
  void
  on_slot(const slot_clock_reading& now, const slot_snapshot* completed, slot_actuation_sink& sink) noexcept override
  {
    slots.push_back(now.slot_count);
    snapshot_counts.push_back(completed != nullptr ? static_cast<int64_t>(completed->clock.slot_count) : -1);
    auto it = script.find(now.slot_count);
    if (it != script.end()) {
      push_results.push_back(sink.push(it->second));
    }
    if (spin.count() != 0) {
      const auto until = std::chrono::steady_clock::now() + spin;
      while (std::chrono::steady_clock::now() < until) {
      }
    }
  }

  std::map<uint64_t, slot_actuation> script;
  std::vector<uint64_t>              slots;
  std::vector<int64_t>               snapshot_counts;
  std::vector<bool>                  push_results;
  std::chrono::nanoseconds           spin{0};
};

TEST_F(slot_mailbox_test, slot_actor_runs_every_slot_and_its_actuations_apply_in_the_same_slot)
{
  scripted_actor actor;
  actor.script.emplace(2, make_actuation(1, 80, slot_target::next()));
  actor.script.emplace(3, make_actuation(2, 81, slot_target::after(2)));
  // A target in the past and a malformed actuation are refused during the call.
  const slot_point_extended past = slot + 1;
  actor.script.emplace(5, make_actuation(3, 82, slot_target::at(past.hyper_sfn(), past.sfn(), past.slot_index())));
  slot_actuation malformed              = make_actuation(4, 83, slot_target::next());
  malformed.slice_allocation.nof_slices = 17;
  actor.script.emplace(6, malformed);

  slot_actor_config config;
  config.budget = std::chrono::milliseconds(100);
  config.client = client;
  ASSERT_TRUE(control.set_actor(actor, config));
  EXPECT_FALSE(control.set_actor(actor, config)) << "A cell has one actor";
  EXPECT_TRUE(control.snapshot_armed()) << "The actor reads the snapshots";

  for (unsigned i = 0; i != 8; ++i) {
    run_slot();
    // The scheduler would write the snapshot of the slot at its end.
    slot_snapshot& snapshot   = control.begin_snapshot();
    snapshot.clock.slot_count = now_count();
    control.commit_snapshot();
    if (i == 2) {
      EXPECT_EQ(handler.state, 80U) << "A next-slot actuation of the actor applies in the slot of the call";
    }
    if (i == 4) {
      EXPECT_EQ(handler.state, 80U);
    }
    if (i == 5) {
      EXPECT_EQ(handler.state, 81U);
    }
  }
  EXPECT_EQ(actor.slots, (std::vector<uint64_t>{0, 1, 2, 3, 4, 5, 6, 7}));
  EXPECT_EQ(actor.snapshot_counts, (std::vector<int64_t>{-1, 0, 1, 2, 3, 4, 5, 6}))
      << "The actor sees the snapshot of the slot that precedes the one it is called for";
  EXPECT_EQ(actor.push_results, (std::vector<bool>{true, true, false, false}));

  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 3U);
  EXPECT_EQ(outcomes[0].request_id, 1U);
  EXPECT_EQ(outcomes[0].slot_count, 2U);
  // The refusal of the call of slot 5 precedes the application of that slot.
  EXPECT_EQ(outcomes[1].request_id, 3U);
  EXPECT_EQ(outcomes[1].result, slot_actuation_result::target_slot_missed);
  EXPECT_EQ(outcomes[2].request_id, 2U);
  EXPECT_EQ(outcomes[2].slot_count, 5U);
  EXPECT_EQ(outcomes[2].result, slot_actuation_result::applied);

  const slot_actor_stats stats = control.actor_stats();
  EXPECT_EQ(stats.nof_calls, 8U);
  EXPECT_EQ(stats.nof_overruns, 0U);
  EXPECT_FALSE(stats.tripped);
  EXPECT_GT(stats.max_call_ns, 0U);

  control.clear_actor();
  EXPECT_FALSE(control.snapshot_armed());
  run_slot();
  EXPECT_EQ(actor.slots.size(), 8U);
}

TEST_F(slot_mailbox_test, slot_actor_that_exceeds_its_budget_is_stopped)
{
  scripted_actor actor;
  actor.spin = std::chrono::microseconds(200);
  slot_actor_config config;
  config.budget                   = std::chrono::microseconds(20);
  config.max_consecutive_overruns = 3;
  config.needs_snapshot           = false;
  ASSERT_TRUE(control.set_actor(actor, config));
  EXPECT_FALSE(control.snapshot_armed());

  for (unsigned i = 0; i != 10; ++i) {
    run_slot();
  }
  slot_actor_stats stats = control.actor_stats();
  EXPECT_EQ(stats.nof_calls, 3U);
  EXPECT_EQ(stats.nof_overruns, 3U);
  EXPECT_TRUE(stats.tripped);
  EXPECT_GE(stats.max_call_ns, 200000U);
  EXPECT_EQ(actor.slots.size(), 3U);

  // The mailbox keeps working without the actor.
  ASSERT_EQ(control.submit(client, make_actuation(1, 33, slot_target::next())).status, slot_submit_status::queued);
  run_slot();
  EXPECT_EQ(handler.state, 33U);

  // Installing the actor again resets the breaker.
  control.clear_actor();
  actor.spin    = std::chrono::nanoseconds(0);
  config.budget = std::chrono::milliseconds(100);
  ASSERT_TRUE(control.set_actor(actor, config));
  run_slot();
  stats = control.actor_stats();
  EXPECT_EQ(stats.nof_calls, 1U);
  EXPECT_FALSE(stats.tripped);
  control.clear_actor();
}

TEST_F(slot_mailbox_test, concurrent_submitters_get_exactly_one_outcome_per_queued_actuation)
{
  static constexpr unsigned nof_submitters = 3;
  static constexpr unsigned per_submitter  = 3000;
  run_slot();

  struct submitter_state {
    slot_mailbox_client_id id;
    std::atomic<uint64_t>  nof_queued{0};
    uint64_t               nof_outcomes = 0;
    uint64_t               last_request = 0;
    bool                   ordered      = true;
  };
  std::vector<std::unique_ptr<submitter_state>> states;
  for (unsigned s = 0; s != nof_submitters; ++s) {
    states.push_back(std::make_unique<submitter_state>());
    states.back()->id = control.open_mailbox_client();
    ASSERT_NE(states.back()->id, no_slot_mailbox_client);
  }

  std::atomic<unsigned>    running{nof_submitters};
  std::vector<std::thread> threads;
  for (unsigned s = 0; s != nof_submitters; ++s) {
    threads.emplace_back([this, s, &states, &running]() {
      submitter_state& state = *states[s];
      // Each submitter polls its own outcomes, as a client of the mailbox does.
      std::vector<slot_actuation_outcome> outcomes(32);
      auto                                drain = [&]() {
        const size_t n = control.poll_outcomes(state.id, outcomes);
        for (size_t i = 0; i != n; ++i) {
          state.ordered = state.ordered and outcomes[i].request_id > state.last_request and
                          outcomes[i].result == slot_actuation_result::applied;
          state.last_request = outcomes[i].request_id;
        }
        state.nof_outcomes += n;
      };
      for (uint64_t i = 1; i <= per_submitter;) {
        const auto result = control.submit(state.id, make_actuation(i, static_cast<uint16_t>(s), slot_target::next()));
        if (result.status == slot_submit_status::queued) {
          state.nof_queued.fetch_add(1);
          ++i;
        } else {
          ASSERT_EQ(result.status, slot_submit_status::mailbox_full);
          std::this_thread::yield();
        }
        drain();
      }
      running.fetch_sub(1);
      while (state.nof_outcomes != per_submitter) {
        drain();
        std::this_thread::yield();
      }
    });
  }

  // The scheduler thread.
  uint64_t total = 0;
  while (total != nof_submitters * per_submitter) {
    run_slot();
    total = handler.applied.size();
    if (running.load() == 0 and total != nof_submitters * per_submitter) {
      std::this_thread::yield();
    }
  }
  for (auto& thread : threads) {
    thread.join();
  }
  for (const auto& state : states) {
    EXPECT_EQ(state->nof_queued.load(), per_submitter);
    EXPECT_EQ(state->nof_outcomes, per_submitter);
    EXPECT_TRUE(state->ordered);
    EXPECT_EQ(control.nof_lost_outcomes(state->id), 0U);
  }
}

} // namespace

namespace {

slot_actuation make_quiet_window(uint64_t    request_id,
                                 uint16_t    first_prb,
                                 uint16_t    nof_prbs,
                                 slot_target target,
                                 uint32_t    validity   = 0,
                                 uint16_t    air_offset = 4)
{
  slot_actuation actuation;
  actuation.request_id                    = request_id;
  actuation.target                        = target;
  actuation.validity_slots                = validity;
  actuation.kind                          = slot_actuation_kind::quiet_window;
  actuation.quiet_window                  = {};
  actuation.quiet_window.nof_ranges       = nof_prbs != 0 ? 1 : 0;
  actuation.quiet_window.ranges[0]        = {first_prb, nof_prbs};
  actuation.quiet_window.air_offset_slots = air_offset;
  actuation.quiet_window.owner            = 9;
  return actuation;
}

} // namespace

TEST_F(slot_mailbox_test,
       quiet_window_holds_from_its_air_offset_until_its_validity_and_then_the_previous_window_returns)
{
  const dapp::sensing_slot_schedule none;
  std::vector<uint8_t>              mask(52);
  const auto                        quiet = [&](unsigned slots_ahead) {
    std::fill(mask.begin(), mask.end(), uint8_t{0});
    const bool marked = control.mark_quiet_prbs(slot.without_hyper_sfn() + slots_ahead, none, false, mask);
    EXPECT_EQ(marked, std::any_of(mask.begin(), mask.end(), [](uint8_t value) { return value != 0; }));
    return std::vector<unsigned>{static_cast<unsigned>(std::count(mask.begin(), mask.end(), 1)),
                                 static_cast<unsigned>(std::find(mask.begin(), mask.end(), 1) - mask.begin())};
  };
  run_slot();
  EXPECT_FALSE(control.mark_quiet_prbs(slot.without_hyper_sfn() + 4, none, false, mask));

  // A window without an end on RBs 30..33, then a window of 10 slots on RBs 10..15.
  ASSERT_EQ(control.submit(client, make_quiet_window(1, 30, 4, slot_target::next())).status,
            slot_submit_status::queued);
  run_slot();
  auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].kind, slot_actuation_kind::quiet_window);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  // The scheduler handler is not involved: the slot control keeps the sensing state.
  EXPECT_TRUE(handler.applied.empty());
  EXPECT_EQ(quiet(3)[0], 0U) << "an uplink slot before the offset was granted before the window existed";
  EXPECT_EQ(quiet(4), (std::vector<unsigned>{4, 30}));
  EXPECT_EQ(quiet(400), (std::vector<unsigned>{4, 30}));

  // Validity 14 with an offset of 4: ten slots on the air.
  ASSERT_EQ(control.submit(client, make_quiet_window(2, 10, 6, slot_target::after(2), 14)).status,
            slot_submit_status::queued);
  run_slot();
  run_slot();
  outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].request_id, 2U);
  const uint64_t applied = now_count();
  // Until the new window begins on the air, the one that it replaces holds.
  EXPECT_EQ(quiet(3), (std::vector<unsigned>{4, 30}));
  EXPECT_EQ(quiet(4), (std::vector<unsigned>{6, 10}));
  EXPECT_EQ(quiet(13), (std::vector<unsigned>{6, 10}));
  // The slots after the window are allocated before the scheduler restores the previous window: it holds in them.
  EXPECT_EQ(quiet(14), (std::vector<unsigned>{4, 30}));
  EXPECT_EQ(quiet(17), (std::vector<unsigned>{4, 30}));

  slot_sensing_state state;
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.generation, 2U);
  EXPECT_EQ(state.quiet[0].first_slot_count, applied + 4);
  EXPECT_EQ(state.quiet[0].end_slot_count, applied + 14);
  EXPECT_EQ(state.quiet[0].owner, 9);
  EXPECT_EQ(state.quiet[1].end_slot_count, applied + 4);

  // At the end of the validity the first window is in force again.
  for (unsigned i = 0; i != 14; ++i) {
    run_slot();
  }
  outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::reverted);
  EXPECT_EQ(outcomes[0].kind, slot_actuation_kind::quiet_window);
  EXPECT_EQ(quiet(0), (std::vector<unsigned>{4, 30}));

  // An actuation without ranges closes the window.
  ASSERT_EQ(control.submit(client, make_quiet_window(3, 0, 0, slot_target::next(), 0, 0)).status,
            slot_submit_status::queued);
  run_slot();
  EXPECT_EQ(quiet(0)[0], 0U);
  EXPECT_EQ(quiet(100)[0], 0U);
}

TEST_F(slot_mailbox_test, each_of_several_quiet_windows_that_wait_for_their_first_slot_holds_in_its_own_slots)
{
  // The scheduler allocates an uplink slot up to four slots ahead. Five windows of one slot each, for five slots in a
  // row, are applied in five slots in a row: when the scheduler allocates the first of those slots, four later
  // windows have been applied already.
  const dapp::sensing_slot_schedule none;
  std::vector<uint8_t>              mask(52);
  const auto                        first_quiet = [&](uint64_t tx_count) -> int {
    std::fill(mask.begin(), mask.end(), uint8_t{0});
    const int ahead = static_cast<int>(tx_count - now_count());
    if (!control.mark_quiet_prbs(slot.without_hyper_sfn() + ahead, none, false, mask)) {
      return -1;
    }
    EXPECT_EQ(std::count(mask.begin(), mask.end(), 1), 2);
    return static_cast<int>(std::find(mask.begin(), mask.end(), 1) - mask.begin());
  };
  run_slot();
  constexpr unsigned air_offset = 8;
  const uint64_t     start      = now_count() + 1 + air_offset;
  for (unsigned i = 0; i != 5; ++i) {
    // Window i: RBs 10 * i and the next one, in the transmission slot start + i only.
    ASSERT_EQ(
        control
            .submit(client,
                    make_quiet_window(
                        i, static_cast<uint16_t>(10 * i), 2, slot_target::after(1 + i), air_offset + 1, air_offset))
            .status,
        slot_submit_status::queued);
  }
  // Every transmission slot is looked up at each of the slots from which the scheduler may allocate it.
  for (unsigned step = 0; step != 20; ++step) {
    run_slot();
    for (unsigned ahead = 0; ahead != 5; ++ahead) {
      const uint64_t tx = now_count() + ahead;
      // A window is known to the scheduler from the slot at which it is applied, eight slots before its own slot.
      const bool applied = tx >= start && tx < start + 5 && now_count() + air_offset >= tx;
      EXPECT_EQ(first_quiet(tx), applied ? static_cast<int>(10 * (tx - start)) : -1)
          << "transmission slot " << static_cast<int64_t>(tx - start) << " seen from " << ahead << " slots before";
    }
  }

  // The windows that are over stay on record: a reader on another thread asks what held in a past slot.
  slot_sensing_state state;
  ASSERT_TRUE(control.read_sensing_state(state));
  for (unsigned i = 0; i != 5; ++i) {
    const slot_quiet_window* window = state.quiet_at(start + i);
    ASSERT_NE(window, nullptr) << "slot " << i;
    EXPECT_EQ(window->ranges[0].first_prb, 10 * i);
  }
  EXPECT_EQ(state.quiet_at(start - 1), nullptr);
  EXPECT_EQ(state.quiet_at(start + 5), nullptr);
}

TEST_F(slot_mailbox_test, a_past_slot_reads_the_window_that_held_in_it_after_that_window_ended_or_was_replaced)
{
  run_slot();
  // A window without an end on RBs 30..33, a timed window on RBs 10..15 inside it, then a window without an end on
  // RBs 40..41 that replaces everything.
  ASSERT_EQ(control.submit(client, make_quiet_window(1, 30, 4, slot_target::next())).status,
            slot_submit_status::queued);
  run_slot();
  const uint64_t first = now_count() + 4;
  ASSERT_EQ(control.submit(client, make_quiet_window(2, 10, 6, slot_target::after(10), 14)).status,
            slot_submit_status::queued);
  for (unsigned i = 0; i != 10; ++i) {
    run_slot();
  }
  const uint64_t     timed = now_count() + 4;
  slot_sensing_state state;
  const auto         first_prb = [&state](uint64_t count) -> int {
    const slot_quiet_window* window = state.quiet_at(count);
    return window != nullptr ? window->ranges[0].first_prb : -1;
  };
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(first_prb(first - 1), -1);
  EXPECT_EQ(first_prb(first), 30);
  EXPECT_EQ(first_prb(timed - 1), 30);
  EXPECT_EQ(first_prb(timed), 10);
  EXPECT_EQ(first_prb(timed + 9), 10);
  EXPECT_EQ(first_prb(timed + 10), 30) << "the first window is in force again when the timed one ends";

  // After the end of the timed window, the same answers.
  for (unsigned i = 0; i != 20; ++i) {
    run_slot();
  }
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(first_prb(first), 30);
  EXPECT_EQ(first_prb(timed - 1), 30);
  EXPECT_EQ(first_prb(timed), 10);
  EXPECT_EQ(first_prb(timed + 9), 10);
  EXPECT_EQ(first_prb(timed + 10), 30);

  // After the third window, the same answers for the slots before it.
  ASSERT_EQ(control.submit(client, make_quiet_window(3, 40, 2, slot_target::next())).status,
            slot_submit_status::queued);
  run_slot();
  const uint64_t third = now_count() + 4;
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(first_prb(first), 30);
  EXPECT_EQ(first_prb(timed), 10);
  EXPECT_EQ(first_prb(timed + 9), 10);
  EXPECT_EQ(first_prb(timed + 10), 30);
  EXPECT_EQ(first_prb(third - 1), 30);
  EXPECT_EQ(first_prb(third), 40);

  // A window without RBs closes it from the sixth slot of the third window on; the slots before keep theirs.
  for (unsigned i = 0; i != 5; ++i) {
    run_slot();
  }
  ASSERT_EQ(control.submit(client, make_quiet_window(4, 0, 0, slot_target::next(), 0, 4)).status,
            slot_submit_status::queued);
  run_slot();
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(now_count() + 4, third + 6);
  EXPECT_EQ(first_prb(third + 5), 40);
  EXPECT_EQ(first_prb(third + 6), -1);
  EXPECT_EQ(first_prb(third + 600), -1);
  EXPECT_EQ(first_prb(third - 1), 30);
  EXPECT_EQ(first_prb(timed), 10);
}

TEST_F(slot_mailbox_test, the_scheduler_stops_looking_at_the_sensing_state_once_nothing_of_it_holds)
{
  run_slot();
  slot_sensing_state state;
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.busy_until(), 0U);

  // A timed window over nothing: the state holds until the end of the window and no longer.
  ASSERT_EQ(control.submit(client, make_quiet_window(1, 10, 6, slot_target::next(), 14)).status,
            slot_submit_status::queued);
  run_slot();
  const uint64_t end = now_count() + 14;
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.busy_until(), end);
  for (unsigned i = 0; i != 20; ++i) {
    run_slot();
  }
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.busy_until(), end) << "the window that ended stays on record for the readers";
  EXPECT_LT(end, now_count());

  // A window without an end holds for good, and closing it ends that at the slot from which it is closed.
  ASSERT_EQ(control.submit(client, make_quiet_window(2, 30, 4, slot_target::next())).status,
            slot_submit_status::queued);
  run_slot();
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.busy_until(), slot_sensing_no_end);
  ASSERT_EQ(control.submit(client, make_quiet_window(3, 0, 0, slot_target::next(), 0, 4)).status,
            slot_submit_status::queued);
  run_slot();
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.busy_until(), now_count() + 4);
}

TEST_F(slot_mailbox_test, sensing_schedule_actuation_replaces_the_configured_schedule_for_its_validity)
{
  const dapp::sensing_slot_schedule configured{20, 9, 1};
  std::vector<uint8_t>              mask(52);
  // Slots ahead of the current one that are sensing slots, among the next 40.
  const auto sensing_slots = [&]() {
    std::vector<unsigned> out;
    for (unsigned ahead = 0; ahead != 40; ++ahead) {
      std::fill(mask.begin(), mask.end(), uint8_t{0});
      if (control.mark_quiet_prbs(slot.without_hyper_sfn() + ahead, configured, false, mask)) {
        EXPECT_EQ(std::count(mask.begin(), mask.end(), 1), 52);
        out.push_back((slot.without_hyper_sfn() + ahead).count() % 20);
      }
    }
    return out;
  };
  run_slot();
  EXPECT_EQ(sensing_slots(), (std::vector<unsigned>{9, 9}));

  slot_actuation actuation;
  actuation.request_id       = 5;
  actuation.kind             = slot_actuation_kind::sensing_schedule;
  actuation.sensing_schedule = {10, 3, 1, 0, 7};
  actuation.validity_slots   = 20;
  ASSERT_EQ(control.submit(client, actuation).status, slot_submit_status::queued);
  run_slot();
  ASSERT_EQ(poll().size(), 1U);
  // Twenty slots of the new schedule, then the configured one.
  const auto slots = sensing_slots();
  ASSERT_EQ(slots.size(), 3U);
  EXPECT_EQ(slots[0] % 10, 3U);
  EXPECT_EQ(slots[1] % 10, 3U);
  EXPECT_EQ(slots[2], 9U);

  // A schedule without sensing slots replaces the configured one as well.
  actuation.request_id       = 6;
  actuation.sensing_schedule = {0, 0, 1, 0, 7};
  actuation.validity_slots   = 0;
  ASSERT_EQ(control.submit(client, actuation).status, slot_submit_status::queued);
  run_slot();
  EXPECT_TRUE(sensing_slots().empty());
}

TEST_F(slot_mailbox_test, malformed_sensing_actuations_do_not_reach_the_scheduler)
{
  run_slot();
  // More RBs than a carrier has.
  EXPECT_EQ(control.submit(client, make_quiet_window(1, 270, 10, slot_target::next())).status,
            slot_submit_status::invalid);
  // A validity that ends before the window begins on the air.
  EXPECT_EQ(control.submit(client, make_quiet_window(2, 0, 4, slot_target::next(), 4, 4)).status,
            slot_submit_status::invalid);
  auto window                    = make_quiet_window(3, 0, 4, slot_target::next());
  window.quiet_window.nof_ranges = MAX_QUIET_WINDOW_RANGES + 1;
  EXPECT_EQ(control.submit(client, window).status, slot_submit_status::invalid);
  slot_actuation schedule;
  schedule.kind             = slot_actuation_kind::sensing_schedule;
  schedule.sensing_schedule = {20, 20, 1, 0, 0};
  EXPECT_EQ(control.submit(client, schedule).status, slot_submit_status::invalid);
  schedule.sensing_schedule = {20, 15, 6, 0, 0};
  EXPECT_EQ(control.submit(client, schedule).status, slot_submit_status::invalid);
  run_slot();
  EXPECT_TRUE(poll().empty());
}

// Every kind of actuation reaches seam slot.control_applied with its kind, the slot of its application and its target:
// a sensing task of E3SM-ISAC (a quiet window) as much as a slice allocation.
TEST_F(slot_mailbox_test, control_applied_seam_states_the_kind_of_a_sensing_actuation)
{
  struct collector final : seams::seam_record_visitor {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      seams::slot_control_applied_record record;
      ASSERT_EQ(payload.size(), sizeof(record));
      std::memcpy(&record, payload.data(), sizeof(record));
      headers.push_back(header);
      records.push_back(record);
    }
    std::vector<seams::seam_record_header>          headers;
    std::vector<seams::slot_control_applied_record> records;
  } records;
  seams::seam_registry& registry = seams::seam_registry::instance();
  registry.drain(seams::seam_id::slot_control_applied, records);
  records.headers.clear();
  records.records.clear();
  ASSERT_TRUE(registry.arm(seams::seam_id::slot_control_applied));

  run_slot();
  const uint64_t base = now_count();
  ASSERT_EQ(control.submit(client, make_quiet_window(31, 10, 6, slot_target::after(3), 2, 0)).status,
            slot_submit_status::queued);
  for (unsigned i = 0; i != 6; ++i) {
    run_slot();
  }
  registry.disarm(seams::seam_id::slot_control_applied);
  registry.drain(seams::seam_id::slot_control_applied, records);

  ASSERT_EQ(records.records.size(), 2U);
  EXPECT_EQ(records.records[0].request_id, 31U);
  EXPECT_EQ(records.records[0].kind, static_cast<uint8_t>(slot_actuation_kind::quiet_window));
  EXPECT_EQ(records.records[0].result, static_cast<uint8_t>(slot_actuation_result::applied));
  EXPECT_EQ(records.records[0].slot_count, base + 3);
  EXPECT_EQ(records.records[0].target_slot_count, base + 3);
  EXPECT_EQ(records.headers[0].cell, 1U);
  // The validity of two slots ends with a revert of the same kind.
  EXPECT_EQ(records.records[1].kind, static_cast<uint8_t>(slot_actuation_kind::quiet_window));
  EXPECT_EQ(records.records[1].result, static_cast<uint8_t>(slot_actuation_result::reverted));
  EXPECT_EQ(records.records[1].slot_count, base + 5);
}

// The scheduler thread changes the sensing state while a reader on another thread copies it: every copy that the
// reader accepts is one state, never a mix of two.
TEST_F(slot_mailbox_test, sensing_state_reader_on_another_thread_never_sees_a_torn_state)
{
  // Every field of window g derives from g, the generation that applies it.
  const auto ranges_of = [](uint64_t generation) { return 1U + static_cast<unsigned>(generation % 16); };
  const auto range_of  = [](uint64_t generation, unsigned i) {
    return quiet_prb_range{static_cast<uint16_t>((generation + i) % 200), static_cast<uint16_t>(1 + generation % 50)};
  };

  std::atomic<bool>     stop{false};
  std::atomic<uint64_t> nof_reads{0};
  std::atomic<uint64_t> nof_torn{0};
  std::thread           reader([&]() {
    slot_sensing_state state;
    while (not stop.load(std::memory_order_relaxed)) {
      if (not control.read_sensing_state(state) or state.generation == 0) {
        continue;
      }
      const slot_quiet_window& window = state.quiet[0];
      bool torn = window.applied != state.generation or window.nof_ranges != ranges_of(state.generation) or
                  window.owner != static_cast<uint16_t>(state.generation);
      for (unsigned i = 0; i < window.nof_ranges and i < MAX_QUIET_WINDOW_RANGES and not torn; ++i) {
        const quiet_prb_range expected = range_of(state.generation, i);
        torn = window.ranges[i].first_prb != expected.first_prb or window.ranges[i].nof_prbs != expected.nof_prbs;
      }
      if (torn) {
        nof_torn.fetch_add(1, std::memory_order_relaxed);
      }
      nof_reads.fetch_add(1, std::memory_order_relaxed);
    }
  });

  run_slot();
  const auto deadline   = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  uint64_t   generation = 0;
  while (std::chrono::steady_clock::now() < deadline or nof_reads.load() < 100) {
    ++generation;
    slot_actuation actuation;
    actuation.request_id                    = generation;
    actuation.target                        = slot_target::next();
    actuation.kind                          = slot_actuation_kind::quiet_window;
    actuation.quiet_window                  = {};
    actuation.quiet_window.nof_ranges       = ranges_of(generation);
    actuation.quiet_window.air_offset_slots = 4;
    actuation.quiet_window.owner            = static_cast<uint16_t>(generation);
    for (unsigned i = 0; i != actuation.quiet_window.nof_ranges; ++i) {
      actuation.quiet_window.ranges[i] = range_of(generation, i);
    }
    const slot_submit_status status = control.submit(client, actuation).status;
    EXPECT_EQ(status, slot_submit_status::queued);
    if (status != slot_submit_status::queued) {
      break;
    }
    run_slot();
    poll();
  }
  stop.store(true);
  reader.join();

  slot_sensing_state state;
  ASSERT_TRUE(control.read_sensing_state(state));
  EXPECT_EQ(state.generation, generation);
  EXPECT_GE(nof_reads.load(), 100U);
  EXPECT_EQ(nof_torn.load(), 0U);
}

// A client that polls while the scheduler applies a replacing actuation (another controller of the same core, on its
// own thread) must not learn that the actuation in force was superseded before the replacement is applied: it would
// then report the state that the timed actuation replaced, which is not in force.
TEST(slot_mailbox_order_test, superseded_is_reported_once_the_replacement_is_applied)
{
  /// Handler that polls the outcomes of the client while it applies an actuation, as a poll on another thread can.
  struct polling_handler final : slot_actuation_handler {
    slot_actuation_result apply(const slot_actuation& actuation) noexcept override
    {
      slot_actuation_outcome outcomes[8];
      const size_t           count = control->poll_outcomes(client, outcomes);
      for (size_t i = 0; i != count; ++i) {
        seen_during_apply.push_back({actuation.request_id, outcomes[i].request_id, outcomes[i].result});
      }
      return slot_actuation_result::applied;
    }
    void capture(slot_actuation_kind kind, slot_actuation& baseline) noexcept override
    {
      baseline                             = slot_actuation{};
      baseline.kind                        = kind;
      baseline.slice_allocation.nof_slices = 1;
    }

    struct seen_outcome {
      uint64_t              applying;
      uint64_t              request_id;
      slot_actuation_result result;
    };
    slot_cell_control_impl*   control = nullptr;
    slot_mailbox_client_id    client  = no_slot_mailbox_client;
    std::vector<seen_outcome> seen_during_apply;
  };

  auto                   control = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  polling_handler        handler;
  slot_point_extended    slot{slot_point{1, 0, 0}, 0};
  slot_mailbox_client_id client = control->open_mailbox_client();
  handler.control               = control.get();
  handler.client                = client;
  control->on_slot_start(slot, std::chrono::steady_clock::now(), handler);

  // A timed actuation, another timed one before it expires (2 supersedes 1), then a persistent one (3 supersedes 2).
  ASSERT_EQ(control->submit(client, make_actuation(1, 60, slot_target::after(1), 10)).status,
            slot_submit_status::queued);
  ASSERT_EQ(control->submit(client, make_actuation(2, 61, slot_target::after(2), 10)).status,
            slot_submit_status::queued);
  ASSERT_EQ(control->submit(client, make_actuation(3, 62, slot_target::after(3))).status, slot_submit_status::queued);
  for (unsigned i = 0; i != 4; ++i) {
    slot += 1;
    control->on_slot_start(slot, std::chrono::steady_clock::now(), handler);
  }

  using r = slot_actuation_result;
  std::vector<std::pair<uint64_t, r>> seen;
  for (const auto& outcome : handler.seen_during_apply) {
    EXPECT_FALSE(outcome.result == r::superseded and outcome.request_id + 1 == outcome.applying)
        << "request " << outcome.request_id << " reported superseded while request " << outcome.applying
        << " was being applied";
    seen.emplace_back(outcome.request_id, outcome.result);
  }
  slot_actuation_outcome outcomes[8];
  const size_t           count = control->poll_outcomes(client, outcomes);
  for (size_t i = 0; i != count; ++i) {
    seen.emplace_back(outcomes[i].request_id, outcomes[i].result);
  }
  EXPECT_EQ(seen,
            (std::vector<std::pair<uint64_t, r>>{
                {1, r::applied}, {1, r::superseded}, {2, r::applied}, {2, r::superseded}, {3, r::applied}}));
}
