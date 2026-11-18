// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Delegation of DL logical channels to an external scheduler through the slot mailbox (O-RAN E2SM-LLC,
/// clause 8.3.25): the scheduler of the DU gives a delegated channel no new DL bytes from the target slot on, and
/// serves it again after the release or the expiry of the validity.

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

  static constexpr uint64_t held_mask = uint64_t{1} << 5U;

  slot_mailbox_client_id client           = no_slot_mailbox_client;
  unsigned               held_bytes       = 0;
  unsigned               other_bytes      = 0;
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
      client,
      make_delegation(31, 0, held_mask, slot_target::at(target.hyper_sfn(), target.sfn(), target.slot_index())));
  ASSERT_EQ(result.status, slot_submit_status::queued);
  EXPECT_EQ(result.target_slot_count, start.slot_count + lead);
  ASSERT_EQ(
      control
          ->submit(
              client,
              make_delegation(
                  32, 0, held_mask, slot_target::at(release.hyper_sfn(), release.sfn(), release.slot_index()), 0, true))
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
  const slot_clock_reading start = now();
  ASSERT_EQ(control->submit(client, make_delegation(8, 0, held_mask, slot_target::after(3), 12)).status,
            slot_submit_status::queued);

  std::vector<std::pair<unsigned, slot_actuation_result>> seen;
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
  }
  ASSERT_EQ(seen.size(), 2U);
  EXPECT_EQ(seen[0], std::make_pair(3U, slot_actuation_result::applied));
  EXPECT_EQ(seen[1], std::make_pair(15U, slot_actuation_result::reverted));
  EXPECT_GT(held_after, 0U);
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
  slot_actuation both                           = make_delegation(1, 0, held_mask, slot_target::after(2));
  both.lc_delegation.ues[0].dl_lcids_to_release = held_mask;
  EXPECT_EQ(control->submit(client, both).status, slot_submit_status::invalid);
  EXPECT_EQ(control->submit(client, make_delegation(1, 0, 0, slot_target::after(2))).status,
            slot_submit_status::invalid);
}

TEST_F(scheduler_lc_delegation_test, unknown_ue_or_channel_is_reported_as_a_partial_application)
{
  // UE 9 does not exist; LCID 7 of UE 0 is not configured.
  ASSERT_EQ(control->submit(client, make_delegation(1, 9, held_mask, slot_target::after(1))).status,
            slot_submit_status::queued);
  ASSERT_EQ(
      control->submit(client, make_delegation(2, 0, held_mask | (uint64_t{1} << 7U), slot_target::after(1))).status,
      slot_submit_status::queued);
  run_loaded_slot();
  const auto outcomes = poll();
  ASSERT_EQ(outcomes.size(), 2U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied_partially);
  EXPECT_EQ(outcomes[1].result, slot_actuation_result::applied_partially);

  // The configured channel of the second request is delegated all the same.
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
    EXPECT_EQ(held_bytes, 0U);
  }
}

TEST_F(scheduler_lc_delegation_test, removal_of_a_ue_with_a_delegated_channel_leaves_the_cell_running)
{
  ASSERT_EQ(control->submit(client, make_delegation(1, 0, held_mask, slot_target::after(1), 6)).status,
            slot_submit_status::queued);
  run_loaded_slot();
  ASSERT_EQ(poll().size(), 1U);
  rem_ue(to_du_ue_index(0));

  // The validity expires for a UE that is gone: the outcome is reported all the same.
  std::vector<slot_actuation_result> seen;
  for (unsigned i = 0; i != 12; ++i) {
    run_slot();
    for (const auto& outcome : poll()) {
      seen.push_back(outcome.result);
    }
  }
  ASSERT_EQ(seen.size(), 1U);
  EXPECT_EQ(seen[0], slot_actuation_result::reverted);
}

} // namespace
