// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Delegation of DL logical channels to an external scheduler through the slot mailbox (O-RAN E2SM-LLC,
/// clause 8.3.25): the scheduler of the DU gives a delegated channel no new DL bytes from the target slot on, and
/// serves it again after the release, the expiry of the validity of the channel or the watchdog time of its UE.

#include "scheduler_slot_control_test_bench.h"

using namespace ocudu;

namespace {

constexpr lcid_t held_lcid  = uint_to_lcid(5);
constexpr lcid_t other_lcid = LCID_MIN_DRB;

/// Builds the actuation that delegates the given DL logical channels of a UE, or releases them.
slot_actuation make_delegation(uint64_t    request_id,
                               unsigned    ue_index,
                               uint64_t    dl_lcids,
                               slot_target target,
                               uint32_t    validity = 0,
                               bool        release  = false)
{
  slot_actuation actuation;
  actuation.request_id                    = request_id;
  actuation.target                        = target;
  actuation.validity_slots                = validity;
  actuation.kind                          = slot_actuation_kind::lc_delegation;
  actuation.lc_delegation                 = {};
  actuation.lc_delegation.nof_ues         = 1;
  actuation.lc_delegation.ues[0].ue_index = static_cast<uint16_t>(ue_index);
  (release ? actuation.lc_delegation.ues[0].dl_lcids_to_release : actuation.lc_delegation.ues[0].dl_lcids_to_add) =
      dl_lcids;
  return actuation;
}

class scheduler_lc_delegation_test : public scheduler_slot_control_test_bench, public ::testing::Test
{
protected:
  scheduler_lc_delegation_test()
  {
    client = control->open_mailbox_client();

    // One UE with two data radio bearers, and a high CQI.
    auto ue_cfg =
        sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, {other_lcid, held_lcid});
    ue_cfg.crnti    = to_rnti(0x4601);
    ue_cfg.ue_index = to_du_ue_index(0);
    add_ue(ue_cfg);
    uci_indication uci;
    uci.slot_rx    = next_slot_rx();
    uci.cell_index = to_du_cell_index(0);
    uci.ucis.resize(1);
    uci.ucis[0].crnti    = ue_cfg.crnti;
    uci.ucis[0].ue_index = ue_cfg.ue_index;
    uci.ucis[0].pdu      = uci_indication::uci_pdu::uci_pucch_f2_or_f3_or_f4_pdu{
             .csi = csi_report_data{.first_tb_wideband_cqi = 15, .valid = true}};
    sched->handle_uci_indication(uci);
    run_slot();
  }

  /// Runs one slot in which the RLC reports a little data for one bearer and a full buffer for the other, and
  /// counts the bytes of new transmissions that the decision of the slot gives to each of the two.
  void run_loaded_slot()
  {
    // The bench acknowledges no HARQ process: the second bearer is loaded now and then, so that its grants do not
    // take all the processes of the UE while the first one is held.
    if (nof_loaded_slots++ % 8 == 0) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), other_lcid, 300});
    }
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), held_lcid, 100000});
    run_slot();
    held_bytes  = 0;
    other_bytes = 0;
    for (const auto& grant : last_sched_result()->dl.ue_grants) {
      if (not grant.pdsch_cfg.codewords[0].new_data) {
        continue;
      }
      for (const auto& lc : grant.tb_list[0].lc_chs_to_sched) {
        if (lc.lcid == held_lcid) {
          held_bytes += lc.sched_bytes;
        } else if (lc.lcid == other_lcid) {
          other_bytes += lc.sched_bytes;
        }
      }
    }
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

  std::vector<slot_lc_control_record> poll_records()
  {
    std::vector<slot_lc_control_record> out(16);
    out.resize(control->poll_lc_control_records(out));
    return out;
  }

  /// Adds a second UE with the two data radio bearers of the first.
  void add_second_ue()
  {
    auto ue_cfg =
        sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, {other_lcid, held_lcid});
    ue_cfg.crnti    = to_rnti(0x4602);
    ue_cfg.ue_index = to_du_ue_index(1);
    add_ue(ue_cfg);
    run_slot();
  }

  /// Runs one slot in which the RLC reports a full buffer for the held bearer of the two UEs, and returns the bytes
  /// of new transmissions that the decision gives to that bearer of each.
  std::array<unsigned, 2> run_two_ue_slot()
  {
    for (unsigned ue = 0; ue != 2; ++ue) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(ue), held_lcid, 100000});
    }
    run_slot();
    std::array<unsigned, 2> bytes{};
    for (const auto& grant : last_sched_result()->dl.ue_grants) {
      if (not grant.pdsch_cfg.codewords[0].new_data) {
        continue;
      }
      for (const auto& lc : grant.tb_list[0].lc_chs_to_sched) {
        if (lc.lcid == held_lcid) {
          bytes[grant.context.ue_index] += lc.sched_bytes;
        }
      }
    }
    return bytes;
  }

  static constexpr uint64_t held_mask = uint64_t{1} << 5U;

  slot_mailbox_client_id client      = no_slot_mailbox_client;
  unsigned               held_bytes  = 0;
  unsigned               other_bytes = 0;
  unsigned               nof_loaded_slots = 0;
};

TEST_F(scheduler_lc_delegation_test, delegated_channel_gets_no_dl_bytes_from_its_target_slot_until_it_is_released)
{
  static constexpr unsigned lead         = 7;
  static constexpr unsigned release_lead = 30;
  const slot_clock_reading  start        = now();
  const slot_point_extended target       = to_slot_point_extended(start.slot) + lead;
  const slot_point_extended release      = to_slot_point_extended(start.slot) + release_lead;

  const slot_submit_result result = control->submit(
      client, make_delegation(31, 0, held_mask, slot_target::at(target.hyper_sfn(), target.sfn(), target.slot_index())));
  ASSERT_EQ(result.status, slot_submit_status::queued);
  EXPECT_EQ(result.target_slot_count, start.slot_count + lead);
  ASSERT_EQ(control
                ->submit(client,
                         make_delegation(32,
                                         0,
                                         held_mask,
                                         slot_target::at(release.hyper_sfn(), release.sfn(), release.slot_index()),
                                         0,
                                         true))
                .status,
            slot_submit_status::queued);

  unsigned held_before = 0, held_during = 0, held_after = 0, other_during = 0;
  for (unsigned i = 1; i != 60; ++i) {
    run_loaded_slot();
    const bool delegated = i >= lead and i < release_lead;
    if (delegated) {
      // The decision of the target slot already leaves the channel alone, and so does every slot up to the release.
      EXPECT_EQ(held_bytes, 0U) << "slot " << i;
      held_during += held_bytes;
      other_during += other_bytes;
    } else {
      (i < lead ? held_before : held_after) += held_bytes;
    }

    const auto outcomes = poll();
    if (i == lead or i == release_lead) {
      ASSERT_EQ(outcomes.size(), 1U) << "slot " << i;
      EXPECT_EQ(outcomes[0].request_id, i == lead ? 31U : 32U);
      EXPECT_EQ(outcomes[0].kind, slot_actuation_kind::lc_delegation);
      EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
      EXPECT_EQ(outcomes[0].slot, to_slot_time(i == lead ? target : release));
      EXPECT_EQ(outcomes[0].slot_count, start.slot_count + i);
    } else {
      EXPECT_TRUE(outcomes.empty()) << "slot " << i;
    }
  }
  EXPECT_GT(held_before, 0U) << "The channel is served before the delegation, so that the hold is observable";
  EXPECT_EQ(held_during, 0U);
  EXPECT_GT(other_during, 0U) << "The bearer that is not delegated keeps its service";
  EXPECT_GT(held_after, 0U) << "The channel is served again after the release, with the buffer reported meanwhile";
}

TEST_F(scheduler_lc_delegation_test, timed_delegation_ends_with_its_validity)
{
  ASSERT_TRUE(control->open_lc_control_records());
  const slot_clock_reading start = now();
  ASSERT_EQ(control->submit(client, make_delegation(8, 0, held_mask, slot_target::after(3), 12)).status,
            slot_submit_status::queued);

  std::vector<std::pair<unsigned, slot_actuation_result>> seen;
  std::vector<std::pair<unsigned, slot_delegation_end>>   ends;
  unsigned                                                held_after = 0;
  for (unsigned i = 1; i != 50; ++i) {
    run_loaded_slot();
    if (i >= 3 and i < 15) {
      EXPECT_EQ(held_bytes, 0U) << "slot " << i;
    } else if (i >= 15) {
      held_after += held_bytes;
    }
    for (const auto& outcome : poll()) {
      EXPECT_EQ(outcome.request_id, 8U);
      EXPECT_EQ(outcome.slot_count, start.slot_count + i);
      seen.emplace_back(i, outcome.result);
    }
    for (const auto& record : poll_records()) {
      EXPECT_EQ(record.kind, slot_lc_control_record_kind::delegation_end);
      EXPECT_EQ(record.slot_count, start.slot_count + i);
      ends.emplace_back(i, record.delegation_end);
    }
  }
  // The scheduler keeps the validity with the channel and tells the end in a record, not as a mailbox revert.
  ASSERT_EQ(seen.size(), 1U);
  EXPECT_EQ(seen[0], std::make_pair(3U, slot_actuation_result::applied));
  ASSERT_EQ(ends.size(), 1U);
  EXPECT_EQ(ends[0].first, 15U);
  EXPECT_EQ(ends[0].second.ue_index, 0U);
  EXPECT_EQ(ends[0].second.dl_lcids, held_mask);
  EXPECT_EQ(ends[0].second.reason, slot_delegation_end_reason::validity_expired);
  EXPECT_GT(held_after, 0U);
}

TEST_F(scheduler_lc_delegation_test, validities_of_two_ues_do_not_touch_each_other)
{
  add_second_ue();
  ASSERT_TRUE(control->open_lc_control_records());
  // UE 0 from slot 2 for 10 slots, UE 1 from slot 5 for 20 slots.
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(2), 10)).status,
            slot_submit_status::queued);
  ASSERT_EQ(control->submit(client, make_delegation(2, 1, held_mask, slot_target::after(5), 20)).status,
            slot_submit_status::queued);

  std::array<unsigned, 2>                    served_after{};
  std::vector<std::pair<unsigned, unsigned>> ends;
  for (unsigned i = 1; i != 60; ++i) {
    const std::array<unsigned, 2> bytes = run_two_ue_slot();
    if (i >= 2 and i < 12) {
      EXPECT_EQ(bytes[0], 0U) << "slot " << i;
    }
    if (i >= 5 and i < 25) {
      EXPECT_EQ(bytes[1], 0U) << "slot " << i;
    }
    if (i >= 12 and i < 25) {
      // The channel of UE 0 is back while that of UE 1 is still held.
      served_after[0] += bytes[0];
    }
    if (i >= 25) {
      served_after[1] += bytes[1];
    }
    for (const auto& record : poll_records()) {
      ends.emplace_back(i, record.delegation_end.ue_index);
    }
  }
  EXPECT_GT(served_after[0], 0U);
  EXPECT_GT(served_after[1], 0U);
  ASSERT_EQ(ends.size(), 2U);
  EXPECT_EQ(ends[0], std::make_pair(12U, 0U));
  EXPECT_EQ(ends[1], std::make_pair(25U, 1U));
  for (const auto& outcome : poll()) {
    EXPECT_EQ(outcome.result, slot_actuation_result::applied);
  }
}

TEST_F(scheduler_lc_delegation_test, persistent_delegation_of_one_ue_keeps_the_validity_of_another)
{
  add_second_ue();
  ASSERT_TRUE(control->open_lc_control_records());
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(2), 10)).status,
            slot_submit_status::queued);
  ASSERT_EQ(control->submit(client, make_delegation(2, 1, held_mask, slot_target::after(4))).status,
            slot_submit_status::queued);
  unsigned served_ue0 = 0;
  for (unsigned i = 1; i != 60; ++i) {
    const std::array<unsigned, 2> bytes = run_two_ue_slot();
    if (i >= 4) {
      EXPECT_EQ(bytes[1], 0U) << "slot " << i;
    }
    if (i >= 12) {
      served_ue0 += bytes[0];
    }
  }
  EXPECT_GT(served_ue0, 0U) << "The channel of UE 0 returned at the end of its validity";
  const auto ends = poll_records();
  ASSERT_EQ(ends.size(), 1U);
  EXPECT_EQ(ends[0].delegation_end.ue_index, 0U);
}

TEST_F(scheduler_lc_delegation_test, a_channel_added_anew_takes_the_new_validity)
{
  ASSERT_TRUE(control->open_lc_control_records());
  const slot_clock_reading start = now();
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(2), 10)).status,
            slot_submit_status::queued);
  // Before the first validity ends, the channel is added again without one.
  ASSERT_EQ(control->submit(client, make_delegation(2, 0, held_mask, slot_target::after(6))).status,
            slot_submit_status::queued);
  for (unsigned i = 1; i != 40; ++i) {
    run_loaded_slot();
    if (i >= 2) {
      EXPECT_EQ(held_bytes, 0U) << "slot " << i;
    }
  }
  EXPECT_TRUE(poll_records().empty());
  static_cast<void>(start);
}

TEST_F(scheduler_lc_delegation_test, watchdog_returns_the_channels_of_a_ue_without_grants)
{
  ASSERT_TRUE(control->open_lc_control_records());
  const slot_clock_reading start          = now();
  slot_actuation           delegation     = make_delegation(1, 0, held_mask, slot_target::after(2));
  delegation.lc_delegation.watchdog_slots = 20;
  ASSERT_EQ(control->submit(client, delegation).status, slot_submit_status::queued);

  unsigned held_after = 0;
  for (unsigned i = 1; i != 60; ++i) {
    run_loaded_slot();
    if (i >= 2 and i < 22) {
      EXPECT_EQ(held_bytes, 0U) << "slot " << i;
    } else if (i >= 22) {
      held_after += held_bytes;
    }
  }
  EXPECT_GT(held_after, 0U);
  const auto ends = poll_records();
  ASSERT_EQ(ends.size(), 1U);
  EXPECT_EQ(ends[0].slot_count, start.slot_count + 22);
  EXPECT_EQ(ends[0].delegation_end.reason, slot_delegation_end_reason::watchdog);
  EXPECT_EQ(ends[0].delegation_end.dl_lcids, held_mask);
}

TEST_F(scheduler_lc_delegation_test, no_record_is_written_without_a_reader)
{
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(1), 4)).status,
            slot_submit_status::queued);
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
  }
  EXPECT_TRUE(poll_records().empty());
  EXPECT_EQ(control->nof_lost_lc_control_records(), 0U);
}

TEST_F(scheduler_lc_delegation_test, late_target_is_refused_with_the_slot_seen)
{
  const slot_clock_reading  start = now();
  const slot_point_extended past  = to_slot_point_extended(start.slot) - 2;

  const slot_submit_result result = control->submit(
      client, make_delegation(4, 0, held_mask, slot_target::at(past.hyper_sfn(), past.sfn(), past.slot_index())));
  EXPECT_EQ(result.status, slot_submit_status::target_slot_missed);
  EXPECT_EQ(result.slot_seen, start.slot);
  EXPECT_EQ(result.slot_seen_count, start.slot_count);

  // Nothing is delegated later.
  unsigned held = 0;
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
    held += held_bytes;
  }
  EXPECT_GT(held, 0U);
  EXPECT_TRUE(poll().empty());
}

TEST_F(scheduler_lc_delegation_test, signalling_bearers_are_never_delegated)
{
  for (unsigned lcid = 0; lcid != 4; ++lcid) {
    EXPECT_EQ(control->submit(client, make_delegation(1, 0, uint64_t{1} << lcid, slot_target::after(2))).status,
              slot_submit_status::invalid)
        << "LCID " << lcid;
  }
  // LCID 32 is the last one of a data radio bearer.
  EXPECT_EQ(control->submit(client, make_delegation(1, 0, uint64_t{1} << 33U, slot_target::after(2))).status,
            slot_submit_status::invalid);
  EXPECT_EQ(control->submit(client, make_delegation(1, MAX_NOF_DU_UES, held_mask, slot_target::after(2))).status,
            slot_submit_status::invalid);
  // Nor is an SRB "released", a channel both added and released, or nothing asked for.
  EXPECT_EQ(control->submit(client, make_delegation(1, 0, 2, slot_target::after(2), 0, true)).status,
            slot_submit_status::invalid);
  slot_actuation both                         = make_delegation(1, 0, held_mask, slot_target::after(2));
  both.lc_delegation.ues[0].dl_lcids_to_release = held_mask;
  EXPECT_EQ(control->submit(client, both).status, slot_submit_status::invalid);
  EXPECT_EQ(control->submit(client, make_delegation(1, 0, 0, slot_target::after(2))).status,
            slot_submit_status::invalid);
}

TEST_F(scheduler_lc_delegation_test, unknown_ue_or_channel_discards_the_whole_delegation)
{
  // UE 9 does not exist; LCID 7 of UE 0 is not configured.
  ASSERT_EQ(control->submit(client, make_delegation(1, 9, held_mask, slot_target::after(1))).status,
            slot_submit_status::queued);
  ASSERT_EQ(control->submit(client, make_delegation(2, 0, held_mask | (uint64_t{1} << 7U), slot_target::after(1)))
                .status,
            slot_submit_status::queued);
  run_loaded_slot();
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 2U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::discarded);
  EXPECT_EQ(outcomes[1].result, slot_actuation_result::discarded);

  // Nothing of the second request is applied: its configured channel keeps its service.
  unsigned held = 0;
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
    held += held_bytes;
  }
  EXPECT_GT(held, 0U);
}

TEST_F(scheduler_lc_delegation_test, release_of_a_channel_that_is_not_delegated_changes_nothing)
{
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(1), 0, true)).status,
            slot_submit_status::queued);
  run_loaded_slot();
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  unsigned held = 0;
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
    held += held_bytes;
  }
  EXPECT_GT(held, 0U);
}

TEST_F(scheduler_lc_delegation_test, removal_of_a_ue_ends_its_delegation)
{
  ASSERT_TRUE(control->open_lc_control_records());
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(1), 6)).status,
            slot_submit_status::queued);
  run_loaded_slot();
  ASSERT_EQ(poll().size(), 1U);
  rem_ue(to_du_ue_index(0));

  std::vector<slot_delegation_end> ends;
  for (unsigned i = 0; i != 100; ++i) {
    run_slot();
    for (const auto& record : poll_records()) {
      ends.push_back(record.delegation_end);
    }
  }
  // One end, for the removal; the validity of a UE that is gone ends nothing more. The scheduler takes the bearers of
  // a UE away before it removes the UE.
  ASSERT_EQ(ends.size(), 1U);
  EXPECT_TRUE(ends[0].reason == slot_delegation_end_reason::reconfigured or
              ends[0].reason == slot_delegation_end_reason::ue_removed);
  EXPECT_EQ(ends[0].dl_lcids, held_mask);
  EXPECT_TRUE(poll().empty());
}

} // namespace
