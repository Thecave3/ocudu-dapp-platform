// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief DL grants of an external scheduler through the slot mailbox (O-RAN E2SM-LLC, clause 8.3.26): the scheduler
/// of the DU places a valid grant at its slot as stated, before its own allocations, skips an invalid one with its
/// cause, serves a delegated logical channel from such grants only, and never leaves a HARQ process behind.

#include "scheduler_dl_grant_test_bench.h"

using namespace ocudu;

namespace {

class scheduler_dl_grant_test : public scheduler_dl_grant_test_bench, public ::testing::Test
{};

TEST_F(scheduler_dl_grant_test, grant_is_executed_at_exactly_its_slot_with_the_stated_rbs_mcs_and_bytes)
{
  delegate(0);
  const unsigned   lead   = lead_to_full_dl_slot(3);
  const slot_point target = next_slot.without_hyper_sfn() + (lead - 1);
  slot_dl_grant    grant  = make_grant(7, 0, 10, 12, 9, 400);
  ASSERT_EQ(submit(41, lead, {grant}).status, slot_submit_status::queued);

  unsigned nof_pdschs = 0;
  for (unsigned i = 1; i != lead + 6; ++i) {
    run_loaded_slot();
    const dl_msg_alloc* pdsch = find_ue_pdsch(rnti(0), *last_sched_result());
    if (pdsch == nullptr) {
      continue;
    }
    ++nof_pdschs;
    // The UE has nothing but its delegated channel: its one PDSCH is that of the grant, in the slot of the grant.
    EXPECT_EQ(i, lead);
    EXPECT_EQ(last_result_slot(), target);
    ASSERT_TRUE(pdsch->pdsch_cfg.rbs.is_type1());
    EXPECT_EQ(pdsch->pdsch_cfg.rbs.type1(), (vrb_interval{10, 22}));
    EXPECT_EQ(pdsch->pdsch_cfg.codewords[0].mcs_index, 9U);
    EXPECT_EQ(pdsch->pdsch_cfg.codewords[0].rv_index, 0U);
    EXPECT_TRUE(pdsch->pdsch_cfg.codewords[0].new_data);
    ASSERT_EQ(pdsch->tb_list.size(), 1U);
    ASSERT_EQ(pdsch->tb_list[0].lc_chs_to_sched.size(), 1U);
    EXPECT_EQ(pdsch->tb_list[0].lc_chs_to_sched[0].lcid, held_lcid);
    EXPECT_EQ(pdsch->tb_list[0].lc_chs_to_sched[0].sched_bytes, 400U);
    // The DCI states what the grant stated; the DU chose the HARQ process, k1 and the PUCCH resource.
    const pdcch_dl_information* pdcch = find_ue_dl_pdcch(rnti(0));
    ASSERT_NE(pdcch, nullptr);
    const dci_1_1_configuration& dci = pdcch->dci.as_c_rnti_f1_1();
    EXPECT_EQ(dci.time_resource, grant.time_resource);
    EXPECT_EQ(dci.antenna_ports, grant.antenna_ports);
    EXPECT_EQ(dci.tb1_modulation_coding_scheme, 9U);
    EXPECT_EQ(dci.tb1_redundancy_version, 0U);
    EXPECT_EQ(dci.harq_process_number, pdsch->pdsch_cfg.harq_id);
  }
  EXPECT_EQ(nof_pdschs, 1U);

  const auto outcomes = poll_outcomes();
  ASSERT_EQ(outcomes.size(), 1U);
  EXPECT_EQ(outcomes[0].request_id, 41U);
  EXPECT_EQ(outcomes[0].result, slot_actuation_result::applied);
  EXPECT_EQ(outcomes[0].kind, slot_actuation_kind::dl_grant_set);
  EXPECT_EQ(to_slot_point_extended(outcomes[0].slot).without_hyper_sfn(), target);

  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(to_slot_point_extended(records[0].slot).without_hyper_sfn(), target);
  const slot_dl_grant_outcome& outcome = records[0].dl_grants;
  EXPECT_EQ(outcome.request_id, 41U);
  ASSERT_EQ(outcome.nof_grants, 1U);
  EXPECT_EQ(outcome.grants[0].grant_id, 7U);
  EXPECT_EQ(outcome.grants[0].status, slot_dl_grant_status::executed);
  EXPECT_EQ(outcome.grants[0].ue_index, 0U);
  EXPECT_EQ(outcome.grants[0].retransmission, 0U);
  EXPECT_GE(outcome.grants[0].tbs_bytes, 402U);
  ASSERT_EQ(outcome.grants[0].nof_lcs, 1U);
  EXPECT_EQ(outcome.grants[0].lcs[0].lcid, 5U);
  EXPECT_EQ(outcome.grants[0].lcs[0].nof_bytes, 400U);
}

TEST_F(scheduler_dl_grant_test, delegated_channel_is_served_by_grants_only_and_the_du_serves_the_rest)
{
  delegate(0);
  // No grant: the delegated channel waits, the other UE is served.
  unsigned held  = 0;
  unsigned other = 0;
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
    held += new_bytes(0, held_lcid);
    other += new_bytes(1, held_lcid);
  }
  EXPECT_EQ(held, 0U);
  EXPECT_GT(other, 0U);

  // A grant for UE 0 in a slot: the DU allocates for UE 1 in the same slot, in the RBs that the grant left.
  const unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 30, 10, 15, 300)}).status, slot_submit_status::queued);
  for (unsigned i = 1; i != lead; ++i) {
    run_loaded_slot();
  }
  run_loaded_slot();
  const dl_msg_alloc* granted = find_ue_pdsch(rnti(0), *last_sched_result());
  const dl_msg_alloc* du_own  = find_ue_pdsch(rnti(1), *last_sched_result());
  ASSERT_NE(granted, nullptr);
  ASSERT_NE(du_own, nullptr) << "The DU fills what the grant left";
  EXPECT_EQ(granted->pdsch_cfg.rbs.type1(), (vrb_interval{30, 40}));
  EXPECT_EQ(new_bytes(0, held_lcid), 300U);
  EXPECT_GT(new_bytes(1, held_lcid), 0U);
  const vrb_interval du_rbs = du_own->pdsch_cfg.rbs.type1();
  EXPECT_TRUE(du_rbs.stop() <= 30 or du_rbs.start() >= 40) << "The DU does not allocate the RBs of the grant";

  // The outcome lists the allocation of the DU as an additional one.
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  bool found = false;
  for (unsigned i = 0; i != records[0].dl_grants.nof_additional; ++i) {
    const slot_dl_additional_alloc& additional = records[0].dl_grants.additional[i];
    if (additional.ue_index == 1 and additional.lcid == 5) {
      found = true;
      EXPECT_EQ(additional.nof_bytes, new_bytes(1, held_lcid));
    }
  }
  EXPECT_TRUE(found);
}

TEST_F(scheduler_dl_grant_test, invalid_grants_are_skipped_with_their_cause_and_the_slot_stays_consistent)
{
  delegate(0);
  const unsigned lead = lead_to_full_dl_slot(3);

  // One valid grant and the ways in which a grant is not valid, for one slot. Each is answered with its cause.
  std::vector<slot_dl_grant>        grants;
  std::vector<slot_dl_grant_status> expected;
  const auto                        add = [&](slot_dl_grant grant, slot_dl_grant_status status) {
    grant.grant_id = static_cast<uint8_t>(grants.size() + 1);
    grants.push_back(grant);
    expected.push_back(status);
  };
  slot_dl_grant grant = make_grant(0, 9, 10, 4, 5, 100);
  add(grant, slot_dl_grant_status::ue_unavailable);
  // UE 1 holds no delegated channel.
  add(make_grant(0, 1, 10, 4, 5, 100), slot_dl_grant_status::not_delegated);
  // A channel of UE 0 that is not delegated.
  grant             = make_grant(0, 0, 10, 4, 5, 100);
  grant.lcs[0].lcid = 4;
  add(grant, slot_dl_grant_status::not_delegated);
  // A time domain resource that the UE does not have, a resource indication beyond the BWP, the other DCI format, a
  // reserved MCS, antenna ports that are no single-user port set of the UE, an interleaved mapping that the UE is not
  // configured for.
  grant               = make_grant(0, 0, 10, 4, 5, 100);
  grant.time_resource = 15;
  add(grant, slot_dl_grant_status::invalid_allocation);
  grant               = make_grant(0, 0, 10, 4, 5, 100);
  grant.freq_resource = nof_bwp_rbs() * (nof_bwp_rbs() + 1) / 2;
  add(grant, slot_dl_grant_status::invalid_allocation);
  grant            = make_grant(0, 0, 10, 4, 5, 100);
  grant.dci_format = slot_dl_grant::format_1_0;
  add(grant, slot_dl_grant_status::invalid_allocation);
  grant     = make_grant(0, 0, 10, 4, 5, 100);
  grant.mcs = 29;
  add(grant, slot_dl_grant_status::invalid_allocation);
  grant               = make_grant(0, 0, 10, 4, 5, 100);
  grant.antenna_ports = 15;
  add(grant, slot_dl_grant_status::invalid_allocation);
  if (not ue_has_interleaving) {
    grant             = make_grant(0, 0, 10, 4, 5, 100);
    grant.interleaved = 1;
    add(grant, slot_dl_grant_status::invalid_allocation);
  }
  // A retransmission while no transport block of the external scheduler waits for one.
  grant    = make_grant(0, 0, 10, 4, 5, 100);
  grant.rv = 2;
  add(grant, slot_dl_grant_status::no_retransmission);
  // No bytes asked for.
  add(make_grant(0, 0, 10, 4, 5, 0), slot_dl_grant_status::no_data);
  // The valid grant.
  add(make_grant(0, 0, 40, 8, 15, 200), slot_dl_grant_status::executed);
  // A second grant for the UE in the slot: a UE has one PDSCH per slot.
  add(make_grant(0, 0, 20, 4, 5, 100), slot_dl_grant_status::ue_unavailable);
  ASSERT_LE(grants.size(), MAX_SLOT_DL_GRANTS);

  ASSERT_EQ(submit(5, lead, grants).status, slot_submit_status::queued);
  for (unsigned i = 1; i != lead; ++i) {
    run_loaded_slot();
  }
  run_loaded_slot();
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].dl_grants.nof_grants, grants.size());
  for (unsigned i = 0; i != grants.size(); ++i) {
    EXPECT_EQ(records[0].dl_grants.grants[i].grant_id, i + 1);
    EXPECT_EQ(records[0].dl_grants.grants[i].status, expected[i]) << "grant " << i + 1;
  }
  // The slot holds the one valid grant, as stated, and the allocation of the DU for the other UE.
  const dl_msg_alloc* granted = find_ue_pdsch(rnti(0), *last_sched_result());
  ASSERT_NE(granted, nullptr);
  EXPECT_EQ(granted->pdsch_cfg.rbs.type1(), (vrb_interval{40, 48}));
  EXPECT_EQ(new_bytes(0, held_lcid), 200U);
  EXPECT_NE(find_ue_pdsch(rnti(1), *last_sched_result()), nullptr) << "The DU's own allocation still runs";
  unsigned nof_pdschs_ue0 = 0;
  for (const auto& pdsch : last_sched_result()->dl.ue_grants) {
    nof_pdschs_ue0 += pdsch.pdsch_cfg.rnti == rnti(0) ? 1 : 0;
  }
  EXPECT_EQ(nof_pdschs_ue0, 1U);
  // The scheduler test bench checks every slot result for consistency: PDCCH, PDSCH, PUCCH and HARQ.
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
  }
}

TEST_F(scheduler_dl_grant_test, rbs_that_are_taken_refuse_a_grant)
{
  delegate(0);
  delegate(1);
  // Two grants on the same RBs: the first takes them.
  unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 10, 5, 100), make_grant(2, 1, 25, 10, 5, 100)}).status,
            slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::executed);
  EXPECT_EQ(records[0].dl_grants.grants[1].status, slot_dl_grant_status::resources_occupied);
  EXPECT_EQ(find_ue_pdsch(rnti(1), *last_sched_result()), nullptr);

  // RBs of the SSB in a slot that carries it.
  lead = lead_to_ssb_slot(3);
  ASSERT_EQ(submit(2, lead, {make_grant(1, 0, 0, 10, 5, 100)}).status, slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  ASSERT_FALSE(last_sched_result()->dl.bc.ssb_info.empty());
  records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::resources_occupied);

  // A slot that is not a DL slot.
  lead = lead_to_ul_slot(3);
  ASSERT_EQ(submit(3, lead, {make_grant(1, 0, 40, 10, 5, 100)}).status, slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::ue_unavailable);
}

TEST_F(scheduler_dl_grant_test, signalling_of_the_ue_goes_first)
{
  delegate(0);
  const unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 10, 5, 100)}).status, slot_submit_status::queued);
  for (unsigned i = 1; i != lead; ++i) {
    run_loaded_slot();
  }
  // RRC signalling arrives for the UE before the slot of the grant.
  push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_SRB1, 60});
  run_loaded_slot();
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::signalling_first);
  // The DU serves the signalling itself.
  unsigned srb_bytes = new_bytes(0, LCID_SRB1);
  for (unsigned i = 0; i != 10 and srb_bytes == 0; ++i) {
    run_loaded_slot();
    srb_bytes += new_bytes(0, LCID_SRB1);
  }
  EXPECT_GT(srb_bytes, 0U);
}

TEST_F(scheduler_dl_grant_test, transport_block_room_that_the_grant_leaves_goes_to_other_bearers_of_the_ue)
{
  delegate(0);
  const unsigned lead = lead_to_full_dl_slot(3);
  // 20 RBs at MCS 10 hold far more than the 100 bytes that the grant gives its channel.
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 20, 10, 100)}).status, slot_submit_status::queued);
  for (unsigned i = 1; i != lead; ++i) {
    run_loaded_slot();
  }
  push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), other_lcid, 5000});
  run_loaded_slot();
  EXPECT_EQ(new_bytes(0, held_lcid), 100U);
  EXPECT_GT(new_bytes(0, other_lcid), 0U);
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::executed);
  EXPECT_EQ(records[0].dl_grants.grants[0].lcs[0].nof_bytes, 100U);
  bool found = false;
  for (unsigned i = 0; i != records[0].dl_grants.nof_additional; ++i) {
    const slot_dl_additional_alloc& additional = records[0].dl_grants.additional[i];
    found = found or (additional.ue_index == 0 and additional.lcid == other_lcid and
                      additional.nof_bytes == new_bytes(0, other_lcid));
  }
  EXPECT_TRUE(found) << "The bytes of the other bearer are an additional allocation of the DU";
}

TEST_F(scheduler_dl_grant_test, a_grant_gives_a_channel_no_more_than_the_rlc_entity_has)
{
  delegate(0);
  // Drain what the RLC entity reported, then let it report 150 bytes.
  hold_backlog        = 150;
  const unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 20, 10, 1000)}).status, slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::executed);
  EXPECT_EQ(records[0].dl_grants.grants[0].lcs[0].nof_bytes, 150U);
  EXPECT_EQ(new_bytes(0, held_lcid), 150U);
}

TEST_F(scheduler_dl_grant_test, late_and_far_grant_sets_are_refused_and_never_executed)
{
  delegate(0);
  const slot_clock_reading  clock = now();
  const slot_point_extended past  = to_slot_point_extended(clock.slot) - 1;
  slot_actuation            set   = make_set(9, {make_grant(1, 0, 20, 10, 5, 100)});
  set.target                      = slot_target::at(past.hyper_sfn(), past.sfn(), past.slot_index());
  slot_submit_result result       = control->submit(client, set);
  EXPECT_EQ(result.status, slot_submit_status::target_slot_missed);
  EXPECT_EQ(result.slot_seen, clock.slot);
  // The slot that the scheduler is in is closer than the minimum lead of one slot.
  const slot_point_extended current = to_slot_point_extended(clock.slot);
  set.target                        = slot_target::at(current.hyper_sfn(), current.sfn(), current.slot_index());
  EXPECT_EQ(control->submit(client, set).status, slot_submit_status::target_slot_missed);
  // Beyond the horizon of the cell, and a target that does not state its slot without a doubt.
  set.target = slot_target::after(SLOT_DL_GRANT_HORIZON);
  EXPECT_EQ(control->submit(client, set).status, slot_submit_status::invalid);
  set.target = slot_target::at(current.sfn(), current.slot_index());
  EXPECT_EQ(control->submit(client, set).status, slot_submit_status::invalid);
  set.target         = slot_target::after(4);
  set.validity_slots = 3;
  EXPECT_EQ(control->submit(client, set).status, slot_submit_status::invalid);

  unsigned held = 0;
  for (unsigned i = 0; i != 2 * SLOT_DL_GRANT_HORIZON; ++i) {
    run_loaded_slot();
    held += new_bytes(0, held_lcid);
  }
  EXPECT_EQ(held, 0U);
  EXPECT_TRUE(poll_grant_records().empty());
  EXPECT_TRUE(poll_outcomes().empty());
}

TEST_F(scheduler_dl_grant_test, a_slot_takes_the_sets_that_fit_and_refuses_the_one_that_does_not)
{
  delegate(0);
  const unsigned             lead = lead_to_full_dl_slot(4);
  std::vector<slot_dl_grant> ten;
  for (unsigned i = 0; i != 10; ++i) {
    ten.push_back(make_grant(static_cast<uint8_t>(i + 1), 9, 0, 4, 5, 10));
  }
  // 10 grants, then 10 more that do not fit the 16 of a slot, then 6 that do.
  ASSERT_EQ(submit(1, lead, ten).status, slot_submit_status::queued);
  ASSERT_EQ(submit(2, lead, ten).status, slot_submit_status::queued);
  ten.resize(6);
  ASSERT_EQ(submit(3, lead, ten).status, slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  std::map<uint64_t, slot_actuation_result> results;
  for (const auto& outcome : poll_outcomes()) {
    results[outcome.request_id] = outcome.result;
  }
  ASSERT_EQ(results.size(), 3U);
  EXPECT_EQ(results[1], slot_actuation_result::applied);
  EXPECT_EQ(results[2], slot_actuation_result::discarded);
  EXPECT_EQ(results[3], slot_actuation_result::applied);
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].dl_grants.request_id, 1U);
  EXPECT_EQ(records[0].dl_grants.nof_grants, 10U);
  EXPECT_EQ(records[1].dl_grants.request_id, 3U);
  EXPECT_EQ(records[1].dl_grants.nof_grants, 6U);
}

// A scripted external scheduler that grants the delegated bearer in every slot what the scheduler of the DU grants a
// bearer of its own carries the same bytes.
TEST_F(scheduler_dl_grant_test, throughput_of_a_bearer_under_per_slot_grants_equals_that_of_the_host_scheduler)
{
  // The slots of the cell repeat with the frame, the SSB, the CSI-RS and SIB1: 320 slots hold every period of the
  // bench.
  static constexpr unsigned period    = 320;
  static constexpr unsigned nof_slots = 3 * period;
  struct host_grant {
    vrb_interval rbs;
    uint8_t      mcs           = 0;
    uint8_t      time_resource = 0;
  };

  // The host scheduler serves the bearer of UE 0 with a full buffer: bytes, RBs and MCS of its grants by slot.
  std::map<unsigned, host_grant> host_grants;
  unsigned                       host_bytes = 0;
  unsigned                       host_slots = 0;
  only_ue0                                  = true;
  for (unsigned i = 0; i != nof_slots; ++i) {
    run_loaded_slot();
    const dl_msg_alloc* pdsch = find_ue_pdsch(rnti(0), *last_sched_result());
    if (pdsch == nullptr or not pdsch->pdsch_cfg.codewords[0].new_data or not pdsch->pdsch_cfg.rbs.is_type1()) {
      continue;
    }
    // The time domain resource of a special slot is not that of a full DL slot.
    host_grants[last_result_slot().count() % period] = {
        pdsch->pdsch_cfg.rbs.type1(),
        static_cast<uint8_t>(pdsch->pdsch_cfg.codewords[0].mcs_index.value()),
        static_cast<uint8_t>(find_ue_dl_pdcch(rnti(0))->dci.as_c_rnti_f1_1().time_resource)};
    if (i >= period) {
      host_bytes += new_bytes(0, held_lcid);
      ++host_slots;
    }
  }
  ASSERT_GT(host_slots, nof_slots / 4);

  // The external scheduler grants, two slots ahead, the RBs and the MCS that the host used in that slot of the period.
  delegate(0);
  for (unsigned i = 0; i != 40; ++i) {
    run_loaded_slot();
  }
  poll_grant_records();
  unsigned                                 grant_bytes = 0;
  unsigned                                 grant_slots = 0;
  std::map<slot_dl_grant_status, unsigned> refused;
  uint64_t                                 request = 100;
  for (unsigned i = 0; i != 2 * period; ++i) {
    const slot_point target = next_slot.without_hyper_sfn() + 1;
    const auto       it     = host_grants.find(target.count() % period);
    if (it != host_grants.end()) {
      std::vector<slot_dl_grant> grants = {
          make_grant(1, 0, it->second.rbs.start(), it->second.rbs.length(), it->second.mcs, 1U << 20U)};
      grants[0].time_resource = it->second.time_resource;
      ASSERT_EQ(submit(request++, 2, grants).status, slot_submit_status::queued);
    }
    run_loaded_slot();
    for (const auto& record : poll_grant_records()) {
      if (record.dl_grants.grants[0].status == slot_dl_grant_status::executed) {
        grant_bytes += record.dl_grants.grants[0].lcs[0].nof_bytes;
        ++grant_slots;
      } else {
        ++refused[record.dl_grants.grants[0].status];
      }
    }
  }
  for (const auto& [status, count] : refused) {
    ADD_FAILURE() << count << " grants refused with status " << static_cast<unsigned>(status);
  }
  // The same slots carry the bearer, with the same bytes within the RLC overhead that the host sets aside.
  // The two windows of slots may differ by the slot at their edge.
  EXPECT_NEAR(static_cast<double>(grant_slots), static_cast<double>(host_slots), 1.0);
  EXPECT_NEAR(
      (static_cast<double>(grant_bytes) / grant_slots) / (static_cast<double>(host_bytes) / host_slots), 1.0, 0.01)
      << "host " << host_bytes << " bytes in " << host_slots << " slots, grants " << grant_bytes << " in "
      << grant_slots;
  RecordProperty("host_bytes", std::to_string(host_bytes));
  RecordProperty("grant_bytes", std::to_string(grant_bytes));
  RecordProperty("slots_with_pdsch", std::to_string(grant_slots));
}

TEST_F(scheduler_dl_grant_test, negative_acknowledgement_is_followed_by_a_granted_retransmission)
{
  retx_grace_slots = 40;
  delegate(0);
  unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 10, 15, 300)}).status, slot_submit_status::queued);
  nack_ue0 = true;
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  const dl_msg_alloc* first = find_ue_pdsch(rnti(0), *last_sched_result());
  ASSERT_NE(first, nullptr);
  const unsigned harq_id = first->pdsch_cfg.harq_id;
  const unsigned tbs     = first->pdsch_cfg.codewords[0].tb_size_bytes.value();
  // The HARQ-ACK is negative. The DU leaves the retransmission to the external scheduler for the grace time.
  for (unsigned i = 0; i != 20; ++i) {
    run_loaded_slot();
    EXPECT_EQ(find_ue_pdsch(rnti(0), *last_sched_result()), nullptr) << "slot " << i;
  }
  nack_ue0 = false;
  poll_grant_records();

  // The external scheduler retransmits with redundancy version 2 on other RBs of the same number.
  lead               = lead_to_full_dl_slot(3);
  slot_dl_grant retx = make_grant(2, 0, 35, 10, 15, 300);
  retx.rv            = 2;
  ASSERT_EQ(submit(2, lead, {retx}).status, slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::executed)
      << "status " << static_cast<unsigned>(records[0].dl_grants.grants[0].status);
  const dl_msg_alloc* second = find_ue_pdsch(rnti(0), *last_sched_result());
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(second->pdsch_cfg.harq_id, harq_id);
  EXPECT_FALSE(second->pdsch_cfg.codewords[0].new_data);
  EXPECT_EQ(second->pdsch_cfg.codewords[0].rv_index, 2U);
  EXPECT_EQ(second->pdsch_cfg.codewords[0].tb_size_bytes.value(), tbs);
  EXPECT_EQ(second->pdsch_cfg.rbs.type1(), (vrb_interval{35, 45}));
  EXPECT_EQ(records[0].dl_grants.grants[0].retransmission, 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].harq_id, harq_id);
  EXPECT_EQ(records[0].dl_grants.grants[0].lcs[0].nof_bytes, 300U);

  // It is acknowledged: the process is free, and the DU retransmits nothing.
  for (unsigned i = 0; i != 40; ++i) {
    run_loaded_slot();
    EXPECT_EQ(find_ue_pdsch(rnti(0), *last_sched_result()), nullptr);
  }
  EXPECT_EQ(nof_busy_dl_harqs(0), 0U);
}

TEST_F(scheduler_dl_grant_test, a_retransmission_that_does_not_keep_the_transport_block_size_is_refused)
{
  retx_grace_slots = 40;
  delegate(0);
  unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 10, 15, 300)}).status, slot_submit_status::queued);
  nack_ue0 = true;
  for (unsigned i = 0; i != lead + 20; ++i) {
    run_loaded_slot();
  }
  nack_ue0 = false;
  poll_grant_records();
  lead               = lead_to_full_dl_slot(3);
  slot_dl_grant retx = make_grant(2, 0, 35, 14, 15, 300);
  retx.rv            = 2;
  ASSERT_EQ(submit(2, lead, {retx}).status, slot_submit_status::queued);
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  const auto records = poll_grant_records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].dl_grants.grants[0].status, slot_dl_grant_status::no_retransmission);
  EXPECT_EQ(find_ue_pdsch(rnti(0), *last_sched_result()), nullptr);
}

// The safe fallback: a transport block whose retransmission the external scheduler does not grant is retransmitted
// by the DU after the grace time, and its HARQ process is not left behind.
TEST_F(scheduler_dl_grant_test, without_a_grant_the_du_retransmits_after_the_grace_time)
{
  delegate(0);
  const unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 10, 5, 300)}).status, slot_submit_status::queued);
  nack_ue0 = true;
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  const dl_msg_alloc* first = find_ue_pdsch(rnti(0), *last_sched_result());
  ASSERT_NE(first, nullptr);
  const unsigned   first_bytes = new_bytes(0, held_lcid);
  const unsigned   harq_id     = first->pdsch_cfg.harq_id;
  const unsigned   k1          = first->context.k1;
  const slot_point ack         = last_result_slot() + k1;

  // No grant follows. The DU retransmits no earlier than the grace time after the HARQ-ACK, and soon after it.
  std::optional<slot_point> retx_slot;
  for (unsigned i = 0; i != 80 and not retx_slot.has_value(); ++i) {
    if (last_result_slot() > ack + 1) {
      // The negative HARQ-ACK of the grant has been handed over: what follows is acknowledged.
      nack_ue0 = false;
    }
    run_loaded_slot();
    if (const dl_msg_alloc* pdsch = find_ue_pdsch(rnti(0), *last_sched_result())) {
      EXPECT_EQ(pdsch->pdsch_cfg.harq_id, harq_id);
      EXPECT_FALSE(pdsch->pdsch_cfg.codewords[0].new_data);
      retx_slot = last_result_slot();
    }
  }
  ASSERT_TRUE(retx_slot.has_value()) << "The DU retransmits the block";
  EXPECT_GE(*retx_slot - ack, static_cast<int>(retx_grace_slots));
  EXPECT_LE(*retx_slot - ack, static_cast<int>(retx_grace_slots) + 12);
  for (unsigned i = 0; i != 40; ++i) {
    run_loaded_slot();
  }
  EXPECT_EQ(nof_busy_dl_harqs(0), 0U) << "No HARQ process is left behind";
  EXPECT_EQ(new_bytes_total(0, held_lcid), first_bytes) << "The DU serves the delegated channel with no new bytes";
}

TEST_F(scheduler_dl_grant_test, release_in_the_middle_of_a_harq_process_returns_the_channel_to_the_du_cleanly)
{
  // A grace time far longer than the DU needs to retransmit.
  retx_grace_slots = 60;
  delegate(0);
  const unsigned lead = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(1, lead, {make_grant(1, 0, 20, 10, 5, 300)}).status, slot_submit_status::queued);
  nack_ue0 = true;
  for (unsigned i = 0; i != lead; ++i) {
    run_loaded_slot();
  }
  const dl_msg_alloc* first = find_ue_pdsch(rnti(0), *last_sched_result());
  ASSERT_NE(first, nullptr);
  const unsigned   harq_id = first->pdsch_cfg.harq_id;
  const slot_point ack     = last_result_slot() + first->context.k1;
  // The channel is released while the transport block waits for its HARQ-ACK.
  release(0);

  // The DU retransmits the block without waiting for the grace time, and serves the channel with new data.
  std::optional<slot_point> retx_slot;
  unsigned                  new_data = 0;
  for (unsigned i = 0; i != 60; ++i) {
    if (last_result_slot() > ack + 1) {
      nack_ue0 = false;
    }
    run_loaded_slot();
    for (const auto& pdsch : last_sched_result()->dl.ue_grants) {
      if (pdsch.pdsch_cfg.rnti == rnti(0) and pdsch.pdsch_cfg.harq_id == harq_id and
          not pdsch.pdsch_cfg.codewords[0].new_data and not retx_slot.has_value()) {
        retx_slot = last_result_slot();
      }
    }
    new_data += new_bytes(0, held_lcid);
  }
  ASSERT_TRUE(retx_slot.has_value());
  EXPECT_LT(*retx_slot - ack, 30);
  EXPECT_GT(new_data, 0U);
  // A grant for the released channel is refused.
  const unsigned again = lead_to_full_dl_slot(3);
  ASSERT_EQ(submit(2, again, {make_grant(1, 0, 20, 10, 5, 300)}).status, slot_submit_status::queued);
  for (unsigned i = 0; i != again; ++i) {
    run_loaded_slot();
  }
  const auto records = poll_grant_records();
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.back().dl_grants.grants[0].status, slot_dl_grant_status::not_delegated);
}

TEST_F(scheduler_dl_grant_test, grants_keep_the_watchdog_of_the_delegation_from_firing)
{
  delegate(0, 30);
  // A grant every tenth slot: the delegation stays. Then none: the watchdog returns the channel.
  unsigned du_bytes = 0;
  for (unsigned i = 0; i != 100; ++i) {
    if (i % 10 == 0) {
      const unsigned lead = lead_to_full_dl_slot(2);
      ASSERT_EQ(submit(i, lead, {make_grant(1, 0, 20, 10, 5, 100)}).status, slot_submit_status::queued);
    }
    run_loaded_slot();
  }
  for (const auto& record : poll_all_records()) {
    EXPECT_NE(record.kind, slot_lc_control_record_kind::delegation_end);
  }
  for (unsigned i = 0; i != 60; ++i) {
    run_loaded_slot();
    du_bytes += i >= 40 ? new_bytes(0, held_lcid) : 0;
  }
  EXPECT_GT(du_bytes, 0U);
  bool ended = false;
  for (const auto& record : poll_all_records()) {
    ended = ended or (record.kind == slot_lc_control_record_kind::delegation_end and
                      record.delegation_end.reason == slot_delegation_end_reason::watchdog);
  }
  EXPECT_TRUE(ended);
}

TEST_F(scheduler_dl_grant_test, no_record_and_no_work_without_grants)
{
  // Nothing is delegated and nothing granted: the scheduler writes no record of the logical channel control.
  for (unsigned i = 0; i != 50; ++i) {
    run_loaded_slot();
  }
  EXPECT_TRUE(poll_all_records().empty());
  EXPECT_EQ(control->nof_lost_lc_control_records(), 0U);
}

} // namespace
