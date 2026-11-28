// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "scheduler_slot_control_test_bench.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"

using namespace ocudu;

namespace {

class scheduler_seams_test : public scheduler_slot_control_test_bench, public ::testing::Test
{
protected:
  scheduler_seams_test()
  {
    rnti = add_slice_ue(get_nssai(1, 1));
    run_slot();
  }

  ul_bsr_indication_message make_bsr() const
  {
    ul_bsr_indication_message bsr{};
    bsr.cell_index = to_du_cell_index(0);
    bsr.ue_index   = to_du_ue_index(0);
    bsr.crnti      = rnti;
    bsr.type       = bsr_format::LONG_BSR;
    bsr.reported_lcgs.push_back(ul_bsr_lcg_report{uint_to_lcg_id(0), 120});
    bsr.reported_lcgs.push_back(ul_bsr_lcg_report{uint_to_lcg_id(2), 150000});
    return bsr;
  }

  ul_phr_indication_message make_phr() const
  {
    ul_phr_indication_message phr{};
    phr.cell_index = to_du_cell_index(0);
    phr.ue_index   = to_du_ue_index(0);
    phr.rnti       = rnti;
    phr.slot_rx    = next_slot_rx();
    phr.phr.set_se_phr(cell_ph_report{.serv_cell_id = to_serv_cell_index(0),
                                      .ph_type      = ph_field_type_t::type1,
                                      .ph           = ph_db_range(-5, -4),
                                      .p_cmax       = p_cmax_dbm_range(22, 23)});
    return phr;
  }

  rnti_t rnti = rnti_t::INVALID_RNTI;
};

} // namespace

// Seam sched.input: every indication that the MAC hands to the scheduler leaves one record while the seam is armed,
// and none while it is not.
TEST_F(scheduler_seams_test, the_inputs_of_the_scheduler_reach_the_seam_only_while_it_is_armed)
{
  using rec = seams::sched_input_record;
  const dl_buffer_state_indication_message dl_bs{to_du_ue_index(0), LCID_MIN_DRB, 4321};

  // Unarmed: the scheduler takes the indications and nothing is emitted.
  sched->handle_ul_bsr_indication(make_bsr());
  sched->handle_ul_phr_indication(make_phr());
  sched->handle_dl_buffer_state_indication(dl_bs);

  seams::seam_collector<rec> collector;
  EXPECT_EQ(collector.drain(), 0U);

  const ul_phr_indication_message phr = make_phr();
  sched->handle_ul_bsr_indication(make_bsr());
  sched->handle_ul_phr_indication(phr);
  sched->handle_dl_buffer_state_indication(dl_bs);
  sched->handle_dl_mac_ce_indication(dl_mac_ce_indication{to_du_ue_index(0), lcid_dl_sch_t::TA_CMD});
  sched->handle_ul_ta_report_indication(ul_ta_report_indication_message{
      to_du_cell_index(0), to_du_ue_index(0), rnti, phr.slot_rx, std::chrono::microseconds{1000}});
  sched->handle_crnti_ce_received(to_du_ue_index(0));
  // The buffer state of a UE that the scheduler does not know is discarded before the seam.
  sched->handle_dl_buffer_state_indication(dl_buffer_state_indication_message{to_du_ue_index(9), LCID_MIN_DRB, 1});
  ASSERT_EQ(collector.drain(), 6U);

  const rec& bsr = collector.records[0];
  EXPECT_EQ(bsr.kind, rec::kind_ul_bsr);
  EXPECT_EQ(bsr.du_ue_index, 0U);
  EXPECT_EQ(bsr.rnti, static_cast<uint16_t>(rnti));
  EXPECT_EQ(bsr.bsr_format, 1U);
  EXPECT_EQ(bsr.lcg_bitmap, 0x05U);
  EXPECT_EQ(bsr.lcg_buffer_bytes[0], 120U);
  EXPECT_EQ(bsr.lcg_buffer_bytes[2], 150000U);
  EXPECT_EQ(bsr.lcg_buffer_bytes[1], 0U);
  EXPECT_EQ(collector.headers[0].cell, 0U);
  EXPECT_EQ(collector.headers[0].rnti, static_cast<uint16_t>(rnti));
  EXPECT_EQ(collector.headers[0].flags & seams::seam_record_header::flag_has_slot, 0);

  const rec& ph = collector.records[1];
  EXPECT_EQ(ph.kind, rec::kind_ul_phr);
  EXPECT_EQ(ph.flags, rec::flag_p_cmax_valid);
  EXPECT_EQ(ph.nof_ph_entries, 1U);
  EXPECT_EQ(ph.ph_type, 0U);
  EXPECT_EQ(ph.ph_db_min, -5);
  EXPECT_EQ(ph.ph_db_max, -4);
  EXPECT_EQ(ph.p_cmax_dbm_min, 22);
  EXPECT_EQ(ph.p_cmax_dbm_max, 23);
  EXPECT_NE(collector.headers[1].flags & seams::seam_record_header::flag_has_slot, 0);
  EXPECT_EQ(collector.headers[1].sfn, phr.slot_rx.sfn());
  EXPECT_EQ(collector.headers[1].slot, phr.slot_rx.slot_index());

  const rec& bs = collector.records[2];
  EXPECT_EQ(bs.kind, rec::kind_dl_buffer_state);
  EXPECT_EQ(bs.rnti, rec::no_rnti);
  EXPECT_EQ(bs.lcid, static_cast<uint8_t>(LCID_MIN_DRB));
  EXPECT_EQ(bs.dl_buffer_bytes, 4321U);
  EXPECT_EQ(collector.headers[2].cell, 0U);
  EXPECT_EQ(collector.headers[2].rnti, seams::seam_point::none);

  EXPECT_EQ(collector.records[3].kind, rec::kind_dl_mac_ce);
  EXPECT_EQ(collector.records[3].lcid, static_cast<uint8_t>(lcid_dl_sch_t::TA_CMD));
  EXPECT_EQ(collector.records[4].kind, rec::kind_ul_ta_report);
  EXPECT_EQ(collector.records[4].ul_ta_us, 1000U);
  EXPECT_EQ(collector.records[5].kind, rec::kind_crnti_ce);
  EXPECT_EQ(collector.records[5].du_ue_index, 0U);
}

// Seam ue.lifecycle: the requests that create, reconfigure and remove a UE, and the notice that the UE applied its
// configuration, leave one record each while the seam is armed.
TEST_F(scheduler_seams_test, the_lifecycle_of_a_ue_reaches_the_seam_only_while_it_is_armed)
{
  using rec = seams::ue_lifecycle_record;

  // The UE of the fixture was created while the seam was not armed.
  seams::seam_collector<rec> collector;
  EXPECT_EQ(collector.drain(), 0U);

  auto request     = sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, {LCID_MIN_DRB});
  request.ue_index = to_du_ue_index(1);
  request.crnti    = to_rnti(0x4602);
  request.starts_in_fallback = false;
  sched->handle_ue_creation_request(request);
  run_slot();
  sched->handle_ue_reconfiguration_request(
      sched_ue_reconfiguration_message{request.ue_index, request.crnti, request.cfg});
  run_slot();
  sched->handle_ue_config_applied(request.ue_index);
  run_slot();
  sched->handle_ue_removal_request(request.ue_index);
  run_slot();
  // A notice for a UE that the scheduler does not know is discarded before the seam.
  sched->handle_ue_config_applied(to_du_ue_index(7));
  ASSERT_EQ(collector.drain(), 4U);

  const uint8_t events[] = {
      rec::event_creation, rec::event_reconfiguration, rec::event_config_applied, rec::event_removal};
  for (unsigned i = 0; i != 4; ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(collector.records[i].event, events[i]);
    EXPECT_EQ(collector.records[i].du_ue_index, 1U);
    EXPECT_EQ(collector.records[i].pcell_index, 0U);
    EXPECT_EQ(collector.records[i].crnti, i < 2 ? 0x4602U : rec::no_rnti);
    EXPECT_EQ(collector.records[i].flags, 0U);
    EXPECT_EQ(collector.headers[i].cell, 0U);
    EXPECT_EQ(collector.headers[i].rnti, i < 2 ? 0x4602U : seams::seam_point::none);
  }
}
