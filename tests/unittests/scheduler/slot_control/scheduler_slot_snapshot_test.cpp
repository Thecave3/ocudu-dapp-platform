// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "scheduler_slot_control_test_bench.h"

using namespace ocudu;

namespace {

class scheduler_slot_snapshot_test : public scheduler_slot_control_test_bench, public ::testing::Test
{
protected:
  std::unique_ptr<slot_snapshot> snapshot = std::make_unique<slot_snapshot>();
};

TEST_F(scheduler_slot_snapshot_test, slot_clock_follows_the_slots_that_the_scheduler_runs)
{
  ASSERT_NE(control, nullptr);
  run_slot();
  slot_clock_reading first;
  ASSERT_TRUE(control->read_clock(first));
  EXPECT_EQ(to_slot_point_extended(first.slot).without_hyper_sfn(), last_result_slot());

  for (unsigned i = 1; i != 50; ++i) {
    run_slot();
    slot_clock_reading reading;
    ASSERT_TRUE(control->read_clock(reading));
    EXPECT_EQ(reading.slot_count, first.slot_count + i);
    EXPECT_EQ(to_slot_point_extended(reading.slot).without_hyper_sfn(), last_result_slot());
    EXPECT_GE(reading.monotonic_ns, first.monotonic_ns);
  }
}

TEST_F(scheduler_slot_snapshot_test, no_snapshot_is_written_without_a_reader)
{
  for (unsigned i = 0; i != 20; ++i) {
    run_slot();
  }
  EXPECT_FALSE(control->read_snapshot(*snapshot));

  control->subscribe_snapshot();
  run_slot();
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  const uint64_t count = snapshot->clock.slot_count;

  // The last snapshot stays readable and is not refreshed once the reader leaves.
  control->unsubscribe_snapshot();
  run_slot();
  run_slot();
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  EXPECT_EQ(snapshot->clock.slot_count, count);
}

TEST_F(scheduler_slot_snapshot_test, snapshot_matches_the_decision_of_every_slot)
{
  const rnti_t rnti1 = add_slice_ue(get_nssai(1, 1));
  const rnti_t rnti2 = add_slice_ue(get_nssai(1, 2));
  control->subscribe_snapshot();

  unsigned nof_dl_grants_seen = 0;
  unsigned nof_ul_grants_seen = 0;
  uint64_t last_count         = 0;
  for (unsigned n = 0; n != 200; ++n) {
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 20000});
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), LCID_MIN_DRB, 20000});
    if (n % 10 == 0) {
      ul_bsr_indication_message bsr{to_du_cell_index(0), to_du_ue_index(1), rnti2, bsr_format::SHORT_BSR, {}};
      bsr.reported_lcgs.push_back(ul_bsr_lcg_report{uint_to_lcg_id(2), 4000});
      push_bsr(bsr);
    }
    run_slot();
    ASSERT_TRUE(control->read_snapshot(*snapshot));

    // Header.
    EXPECT_EQ(to_slot_point_extended(snapshot->clock.slot).without_hyper_sfn(), last_result_slot());
    if (n != 0) {
      EXPECT_EQ(snapshot->clock.slot_count, last_count + 1);
    }
    last_count = snapshot->clock.slot_count;
    EXPECT_EQ(snapshot->cell_index, 0U);
    EXPECT_EQ(snapshot->cell_nof_dl_rbs, cell_cfg().nof_dl_prbs);
    EXPECT_EQ(snapshot->cell_nof_ul_rbs, cell_cfg().nof_ul_prbs);
    EXPECT_GT(snapshot->decision_ns, 0U);
    EXPECT_EQ(snapshot->flags, 0U);

    // Grants.
    const sched_result_copy& result = *last_sched_result();
    ASSERT_EQ(snapshot->nof_dl_grants, result.dl.ue_grants.size());
    unsigned dl_rbs = 0;
    for (unsigned i = 0; i != snapshot->nof_dl_grants; ++i) {
      const slot_snapshot_grant& got      = snapshot->dl_grants[i];
      const dl_msg_alloc&        expected = result.dl.ue_grants[i];
      EXPECT_EQ(got.rnti, static_cast<uint16_t>(expected.pdsch_cfg.rnti));
      EXPECT_EQ(got.ue_index, static_cast<uint16_t>(expected.context.ue_index));
      EXPECT_EQ(got.rb_start, expected.pdsch_cfg.rbs.type1().start());
      EXPECT_EQ(got.nof_rbs, expected.pdsch_cfg.rbs.type1().length());
      EXPECT_EQ(got.symbol_start, expected.pdsch_cfg.symbols.start());
      EXPECT_EQ(got.nof_symbols, expected.pdsch_cfg.symbols.length());
      EXPECT_EQ(got.mcs, expected.pdsch_cfg.codewords[0].mcs_index.value());
      EXPECT_EQ(got.tbs_bytes, expected.pdsch_cfg.codewords[0].tb_size_bytes.value());
      EXPECT_EQ(got.harq_id, static_cast<uint8_t>(expected.pdsch_cfg.harq_id));
      EXPECT_EQ(got.nof_layers, expected.pdsch_cfg.nof_layers);
      EXPECT_EQ(got.k, expected.context.k1);
      EXPECT_EQ((got.flags & slot_snapshot_grant::flag_new_data) != 0, expected.pdsch_cfg.codewords[0].new_data);
      dl_rbs += got.nof_rbs;
    }
    EXPECT_EQ(snapshot->dl_rbs_used, dl_rbs);
    nof_dl_grants_seen += snapshot->nof_dl_grants;

    ASSERT_EQ(snapshot->nof_ul_grants, result.ul.puschs.size());
    for (unsigned i = 0; i != snapshot->nof_ul_grants; ++i) {
      const slot_snapshot_grant& got      = snapshot->ul_grants[i];
      const ul_sched_info&       expected = result.ul.puschs[i];
      EXPECT_EQ(got.rnti, static_cast<uint16_t>(expected.pusch_cfg.rnti));
      EXPECT_EQ(got.nof_rbs, expected.pusch_cfg.rbs.type1().length());
      EXPECT_EQ(got.mcs, expected.pusch_cfg.mcs_index.value());
      EXPECT_EQ(got.tbs_bytes, expected.pusch_cfg.tb_size_bytes.value());
      EXPECT_EQ(got.k, expected.context.k2);
    }
    nof_ul_grants_seen += snapshot->nof_ul_grants;

    // Slices: the two default ones followed by the configured ones.
    ASSERT_EQ(snapshot->nof_slices, 4U);
    const slot_snapshot_slice& slice1 = snapshot->slices[2];
    EXPECT_EQ(slice1.slice_id, 2U);
    EXPECT_EQ(slice1.plmn_bcd, plmn_identity::test_value().to_bcd());
    EXPECT_EQ(slice1.sst, 1U);
    EXPECT_EQ(slice1.sd, 1U);
    EXPECT_EQ(slice1.min_rbs, slice1_min_rbs);
    EXPECT_EQ(slice1.max_rbs, slice1_max_rbs);
    EXPECT_EQ(slice1.ded_rbs, 0U);
    EXPECT_EQ(snapshot->slices[3].sd, 2U);
    // The RBs that a slice holds in the slot are those of the PDSCHs of its UE.
    unsigned ue1_rbs = 0;
    for (unsigned i = 0; i != snapshot->nof_dl_grants; ++i) {
      if (snapshot->dl_grants[i].rnti == static_cast<uint16_t>(rnti1) and snapshot->dl_grants[i].k != 0) {
        ue1_rbs += snapshot->dl_grants[i].nof_rbs;
      }
    }
    EXPECT_GE(slice1.pdsch_rbs, ue1_rbs);
    EXPECT_LE(slice1.pdsch_rbs, slice1_max_rbs);

    // UEs.
    ASSERT_EQ(snapshot->nof_ues, 2U);
    EXPECT_EQ(snapshot->ues[0].rnti, static_cast<uint16_t>(rnti1));
    EXPECT_EQ(snapshot->ues[0].ue_index, 0U);
    EXPECT_EQ(snapshot->ues[1].rnti, static_cast<uint16_t>(rnti2));
    EXPECT_EQ(snapshot->ues[0].wideband_cqi, 15U);
    EXPECT_GE(snapshot->ues[0].dl_nof_layers, 1U);
    EXPECT_NE(snapshot->ues[0].flags & slot_snapshot_ue::flag_dl_mcs_valid, 0U);
    EXPECT_NE(snapshot->ues[0].flags & slot_snapshot_ue::flag_ul_mcs_valid, 0U);
  }
  EXPECT_GT(nof_dl_grants_seen, 0U);
  EXPECT_GT(nof_ul_grants_seen, 0U);
}

TEST_F(scheduler_slot_snapshot_test, the_snapshot_holds_the_level_that_its_readers_need)
{
  add_slice_ue(get_nssai(1, 1));
  const rnti_t ul_rnti = add_slice_ue(get_nssai(1, 2));

  const auto run_loaded_slot = [this, ul_rnti](unsigned n) {
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 20000});
    if (n % 5 == 0) {
      ul_bsr_indication_message bsr{to_du_cell_index(0), to_du_ue_index(1), ul_rnti, bsr_format::SHORT_BSR, {}};
      bsr.reported_lcgs.push_back(ul_bsr_lcg_report{uint_to_lcg_id(2), 8000});
      push_bsr(bsr);
    }
    run_slot();
  };
  const auto rbs_of_results = [this](unsigned& dl, unsigned& ul) {
    const sched_result_copy& result = *last_sched_result();
    dl                              = 0;
    ul                              = 0;
    for (const dl_msg_alloc& grant : result.dl.ue_grants) {
      dl += grant.pdsch_cfg.rbs.type1().length();
    }
    for (const ul_sched_info& grant : result.ul.puschs) {
      ul += grant.pusch_cfg.rbs.type1().length();
    }
  };

  // Summary: the header with the RBs in use, and no list.
  control->subscribe_snapshot(slot_snapshot_detail::summary);
  unsigned slots_with_dl = 0;
  unsigned slots_with_ul = 0;
  for (unsigned n = 0; n != 60; ++n) {
    run_loaded_slot(n);
    ASSERT_TRUE(control->read_snapshot(*snapshot));
    unsigned dl = 0;
    unsigned ul = 0;
    rbs_of_results(dl, ul);
    EXPECT_EQ(snapshot->detail, slot_snapshot_detail::summary);
    EXPECT_EQ(to_slot_point_extended(snapshot->clock.slot).without_hyper_sfn(), last_result_slot());
    EXPECT_EQ(snapshot->cell_nof_dl_rbs, cell_cfg().nof_dl_prbs);
    EXPECT_EQ(snapshot->dl_rbs_used, dl) << "slot " << n;
    EXPECT_EQ(snapshot->ul_rbs_used, ul) << "slot " << n;
    EXPECT_EQ(snapshot->nof_dl_grants, 0U);
    EXPECT_EQ(snapshot->nof_ul_grants, 0U);
    EXPECT_EQ(snapshot->nof_slices, 0U);
    EXPECT_EQ(snapshot->nof_ues, 0U);
    slots_with_dl += dl != 0 ? 1 : 0;
    slots_with_ul += ul != 0 ? 1 : 0;
  }
  EXPECT_GT(slots_with_dl, 10U);
  EXPECT_GT(slots_with_ul, 0U);

  // Grants: the slice and grant lists, and still no UE row.
  control->subscribe_snapshot(slot_snapshot_detail::grants);
  for (unsigned n = 0; n != 20; ++n) {
    run_loaded_slot(n);
    ASSERT_TRUE(control->read_snapshot(*snapshot));
    EXPECT_EQ(snapshot->detail, slot_snapshot_detail::grants);
    EXPECT_EQ(snapshot->nof_dl_grants, last_sched_result()->dl.ue_grants.size());
    EXPECT_EQ(snapshot->nof_slices, 4U);
    EXPECT_EQ(snapshot->nof_ues, 0U);
  }

  // A reader of the full snapshot adds the UE rows; when it leaves they go again.
  control->subscribe_snapshot();
  run_loaded_slot(1);
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  EXPECT_EQ(snapshot->detail, slot_snapshot_detail::full);
  EXPECT_EQ(snapshot->nof_ues, 2U);
  control->unsubscribe_snapshot();
  run_loaded_slot(1);
  ASSERT_TRUE(control->read_snapshot(*snapshot));
  EXPECT_EQ(snapshot->detail, slot_snapshot_detail::grants);
  EXPECT_EQ(snapshot->nof_ues, 0U);

  control->unsubscribe_snapshot(slot_snapshot_detail::grants);
  control->unsubscribe_snapshot(slot_snapshot_detail::summary);
}

} // namespace
