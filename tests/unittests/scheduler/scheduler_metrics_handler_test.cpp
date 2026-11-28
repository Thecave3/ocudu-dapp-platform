// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/scheduler/config/cell_configuration.h"
#include "lib/scheduler/logging/cell_metrics_handler.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/test_doubles/utils/test_rng.h"
#include "tests/unittests/scheduler/test_utils/config_generators.h"
#include "tests/unittests/scheduler/test_utils/indication_generators.h"
#include "ocudu/scheduler/config/scheduler_expert_config_factory.h"
#include "ocudu/scheduler/result/sched_result_grid.h"
#include <gtest/gtest.h>

using namespace ocudu;

class test_scheduler_cell_metrics_notifier : public scheduler_cell_metrics_notifier
{
public:
  unsigned                    period_slots = 1000;
  mutable slot_point_extended next_sl_report;
  scheduler_cell_metrics      last_report;

  scheduler_cell_metrics& get_next() override { return last_report; }

  void commit(scheduler_cell_metrics& ptr) override {}

  bool is_sched_report_required(slot_point_extended sl_tx) const override
  {
    if (not next_sl_report.valid()) {
      next_sl_report = sl_tx + period_slots - (sl_tx.count() % period_slots) - 1;
    }
    if (sl_tx >= next_sl_report) {
      next_sl_report += period_slots;
      return true;
    }
    return false;
  }
};

class test_scheduler_ue_metrics_notifier : public scheduler_metrics_notifier
{
public:
  scheduler_cell_metrics last_report;

  void report_metrics(const scheduler_cell_metrics& metrics) override { last_report = metrics; }
};

class scheduler_metrics_handler_tester : public ::testing::Test
{
protected:
  scheduler_metrics_handler_tester(
      std::chrono::milliseconds period = std::chrono::milliseconds{test_rng::uniform_int<unsigned>(2, 100)}) :
    report_period(period),
    cfg_mng{config_helpers::make_default_scheduler_expert_config()},
    cell_cfg(*cfg_mng.add_cell(sched_config_helper::make_default_sched_cell_configuration_request())),
    metrics(cell_cfg, sched_cell_configuration_request_message::metrics_config{&metrics_notif})
  {
    metrics_notif.period_slots = report_period.count() * get_nof_slots_per_subframe(cell_cfg.scs_common());
    metrics.handle_ue_creation(test_ue_index, to_rnti(0x4601), pci_t{0});
  }

  void run_slot(sched_slot_result_reader sched_res, std::chrono::microseconds latency = std::chrono::microseconds{0})
  {
    metrics.push_result(next_sl_tx, sched_res, latency);
    ++next_sl_tx;
    slot_count++;
  }

  void get_next_metric()
  {
    metrics_notif.last_report = {};
    sched_result sched_res;
    sched_res.dl.nof_dl_symbols = 14;
    sched_res.ul.nof_ul_symbols = 14;
    while (metrics_notif.last_report.ue_metrics.empty()) {
      run_slot(sched_res);
    }
  }

  std::chrono::milliseconds               report_period;
  test_scheduler_cell_metrics_notifier    metrics_notif;
  test_helpers::test_sched_config_manager cfg_mng;
  const cell_configuration&               cell_cfg;
  cell_metrics_handler                    metrics;
  du_ue_index_t test_ue_index = to_du_ue_index(test_rng::uniform_int<unsigned>(0, MAX_NOF_DU_UES - 1));

  slot_point_extended next_sl_tx{
      subcarrier_spacing::kHz15,
      test_rng::uniform_int<unsigned>(0, NOF_HYPER_SFNS * NOF_SFNS * NOF_SUBFRAMES_PER_FRAME - 1)};
  unsigned slot_count = 0;
};

TEST_F(scheduler_metrics_handler_tester, metrics_sent_with_defined_periodicity)
{
  unsigned nof_reports = test_rng::uniform_int<unsigned>(1, 10);
  ASSERT_TRUE(metrics_notif.last_report.ue_metrics.empty());

  // Discard first report, as it may have not enough slots.
  get_next_metric();
  ASSERT_LE(metrics_notif.last_report.nof_slots, report_period.count());
  unsigned last_slot_count = slot_count;

  for (unsigned i = 0; i != nof_reports; ++i) {
    get_next_metric();
    ASSERT_EQ(metrics_notif.last_report.ue_metrics.size(), 1);
    ASSERT_EQ(metrics_notif.last_report.nof_slots, report_period.count());
    ASSERT_EQ(slot_count - last_slot_count, report_period.count() * (i + 1));

    ASSERT_EQ(metrics_notif.last_report.ue_metrics[0].rnti, to_rnti(0x4601));
  }
}

TEST_F(scheduler_metrics_handler_tester, when_ue_metrics_disabled_then_only_cell_metrics_are_reported)
{
  test_scheduler_cell_metrics_notifier cell_only_notif;
  cell_only_notif.period_slots = report_period.count() * get_nof_slots_per_subframe(cell_cfg.scs_common());
  cell_metrics_handler cell_only_metrics(
      cell_cfg, sched_cell_configuration_request_message::metrics_config{&cell_only_notif, 64, false});
  cell_only_metrics.handle_ue_creation(test_ue_index, to_rnti(0x4601), pci_t{0});

  sched_result sched_res;
  sched_res.dl.nof_dl_symbols = 14;
  sched_res.ul.nof_ul_symbols = 14;

  // Drive enough slots to span at least two report periods.
  slot_point_extended sl = next_sl_tx;
  for (unsigned i = 0, e = 2 * cell_only_notif.period_slots; i != e; ++i) {
    cell_only_metrics.push_result(sl, sched_res, std::chrono::microseconds{0});
    ++sl;
  }

  ASSERT_GT(cell_only_notif.last_report.nof_slots, 0) << "Cell metrics must still be reported";
  ASSERT_FALSE(cell_only_notif.last_report.ue_metrics.empty()) << "UE metrics must still be computed";
  ASSERT_FALSE(cell_only_notif.last_report.report_ue_metrics) << "Per-UE reporting flag must be disabled";
}

TEST_F(scheduler_metrics_handler_tester, when_no_events_took_place_then_metrics_are_zero)
{
  this->get_next_metric();
  scheduler_ue_metrics ue_metrics = metrics_notif.last_report.ue_metrics[0];

  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_brate_kbps, 0);
  ASSERT_EQ(ue_metrics.ul_brate_kbps, 0);
  ASSERT_EQ(ue_metrics.dl_mcs, 0);
  ASSERT_EQ(ue_metrics.ul_mcs, 0);
  ASSERT_EQ(ue_metrics.dl_nof_ok, 0);
  ASSERT_EQ(ue_metrics.dl_nof_nok, 0);
  ASSERT_EQ(ue_metrics.ul_nof_ok, 0);
  ASSERT_EQ(ue_metrics.ul_nof_nok, 0);
  ASSERT_EQ(ue_metrics.pusch_snr_db, 0);
  ASSERT_EQ(ue_metrics.pusch_rsrp_db, -std::numeric_limits<float>::infinity());
  ASSERT_EQ(ue_metrics.pucch_snr_db, 0);
  ASSERT_EQ(ue_metrics.bsr, 0);

  // Check that the CQI and RI statistics have no observations.
  ASSERT_EQ(ue_metrics.cqi_stats.get_nof_observations(), 0);
  ASSERT_EQ(ue_metrics.dl_ri_stats.get_nof_observations(), 0);
  ASSERT_EQ(ue_metrics.ul_ri_stats.get_nof_observations(), 0);
}

// The reported PH is the floor of the average of the last reported PH interval, for negative and positive intervals
// alike: [-1, 0) dB is -1, not 0.
TEST_F(scheduler_metrics_handler_tester, last_phr_is_the_floor_of_the_interval_average)
{
  get_next_metric();
  const auto send_phr = [this](interval<int> ph) {
    ul_phr_indication_message phr_ind{};
    phr_ind.ue_index = test_ue_index;
    phr_ind.rnti     = to_rnti(0x4601);
    phr_ind.slot_rx  = next_sl_tx.without_hyper_sfn() - 1;
    phr_ind.phr.set_se_phr({.serv_cell_id = SERVING_PCELL_IDX,
                            .ph_type      = ph_field_type_t::type1,
                            .ph           = ph,
                            .p_cmax       = p_cmax_dbm_range{20, 21}});
    metrics.handle_ul_phr_indication(phr_ind);
  };

  struct test_case {
    interval<int> ph;
    int           expected_last_phr;
  };
  const test_case test_cases[] = {{{4, 5}, 4},
                                  {{0, 1}, 0},
                                  {{-1, 0}, -1},
                                  {{-6, -5}, -6},
                                  {{-32, -31}, -32},
                                  {{-32, -32}, -32},
                                  {{22, 24}, 23},
                                  {{36, 38}, 37},
                                  {{38, 38}, 38}};
  for (const test_case& tc : test_cases) {
    send_phr(tc.ph);
    get_next_metric();
    const auto& result = metrics_notif.last_report.ue_metrics[0];
    ASSERT_TRUE(result.last_phr.has_value());
    EXPECT_EQ(*result.last_phr, tc.expected_last_phr) << "PH interval " << tc.ph.start() << " to " << tc.ph.stop();
  }
}

TEST_F(scheduler_metrics_handler_tester, compute_nof_dl_oks_and_noks)
{
  unsigned nof_acks  = test_rng::uniform_int<unsigned>(1, 100);
  unsigned nof_nacks = test_rng::uniform_int<unsigned>(1, 100);

  for (unsigned i = 0; i != nof_acks; ++i) {
    metrics.handle_dl_harq_ack(test_ue_index, true, units::bytes{1});
  }
  for (unsigned i = 0; i != nof_nacks; ++i) {
    metrics.handle_dl_harq_ack(test_ue_index, false, units::bytes{1});
  }

  this->get_next_metric();
  scheduler_ue_metrics ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_nof_ok, nof_acks);
  ASSERT_EQ(ue_metrics.dl_nof_nok, nof_nacks);

  this->get_next_metric();
  ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_nof_ok, 0) << "Nof DL OKs not reset";
  ASSERT_EQ(ue_metrics.dl_nof_nok, 0) << "Nof DL NOKs not reset";
}

TEST_F(scheduler_metrics_handler_tester, compute_nof_ul_oks_and_noks)
{
  unsigned nof_acks  = test_rng::uniform_int<unsigned>(1, 100);
  unsigned nof_nacks = test_rng::uniform_int<unsigned>(1, 100);

  ul_crc_pdu_indication crc_pdu;
  crc_pdu.rnti           = to_rnti(0x4601);
  crc_pdu.ue_index       = test_ue_index;
  crc_pdu.tb_crc_success = true;
  for (unsigned i = 0; i != nof_acks; ++i) {
    metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1});
  }
  crc_pdu.tb_crc_success = false;
  for (unsigned i = 0; i != nof_nacks; ++i) {
    metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1});
  }

  this->get_next_metric();
  scheduler_ue_metrics ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.pci, pci_t{0});
  ASSERT_EQ(ue_metrics.ul_nof_ok, nof_acks);
  ASSERT_EQ(ue_metrics.ul_nof_nok, nof_nacks);

  this->get_next_metric();
  ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.ul_nof_ok, 0) << "Nof DL OKs not reset";
  ASSERT_EQ(ue_metrics.ul_nof_nok, 0) << "Nof DL NOKs not reset";
}

TEST_F(scheduler_metrics_handler_tester, classified_crc_and_exact_resource_metrics_reset_each_report)
{
  get_next_metric();
  ul_crc_pdu_indication crc{};
  crc.rnti     = to_rnti(0x4601);
  crc.ue_index = test_ue_index;
  const ul_crc_link_adaptation_info first{0, true, true, -6.0F, 6.0F, 0.02F};
  const ul_crc_link_adaptation_info retry{1, true, false, -6.0F, 6.0F, 0.02F};
  crc.tb_crc_success = false;
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc, units::bytes{100}, first);
  crc.tb_crc_success = true;
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc, units::bytes{100}, retry);
  sched_result_grid results{sched_result_grid_config{1}};
  results.reset_slot(0, 14, 14);
  const auto     res       = results.get_reader(0);
  ul_sched_info* grant_ptr = results.get_builder(0).ul().puschs().emplace_back();
  ASSERT_NE(grant_ptr, nullptr);
  ul_sched_info& grant    = *grant_ptr;
  grant.pusch_cfg.rnti    = crc.rnti;
  grant.pusch_cfg.rbs     = vrb_interval{2, 7};
  grant.pusch_cfg.symbols = ofdm_symbol_range{2, 14};
  grant.context.nof_retxs = 1;
  run_slot(res);
  get_next_metric();
  const auto& result = metrics_notif.last_report.ue_metrics[0];
  EXPECT_EQ(result.ul_first_tx_nok, 1U);
  EXPECT_EQ(result.ul_first_tx_ok, 0U);
  EXPECT_EQ(result.ul_retx_ok, 1U);
  EXPECT_EQ(result.ul_retx_nok, 0U);
  EXPECT_EQ(result.ul_mac_delivered_bytes, 100U);
  EXPECT_EQ(result.ul_prb_symbols, 60U);
  EXPECT_EQ(result.ul_retx_prb_symbols, 60U);
  EXPECT_EQ(result.ul_olla_eligible_nok, 1U);
  EXPECT_EQ(result.ul_olla_skipped, 1U);
  ASSERT_TRUE(result.ul_link_adaptation);
  EXPECT_EQ(result.ul_link_adaptation->offset_db, -6.0F);
  EXPECT_EQ(result.report_period, report_period);
  const uint64_t sequence = result.report_sequence;
  get_next_metric();
  const auto& empty = metrics_notif.last_report.ue_metrics[0];
  EXPECT_EQ(empty.ul_first_tx_nok, 0U);
  EXPECT_EQ(empty.ul_retx_ok, 0U);
  EXPECT_EQ(empty.ul_prb_symbols, 0U);
  EXPECT_EQ(empty.ul_olla_skipped, 0U);
  EXPECT_EQ(empty.ul_mac_delivered_bytes, 0U);
  EXPECT_EQ(empty.ul_retx_prb_symbols, 0U);
  EXPECT_EQ(empty.ul_olla_eligible_nok, 0U);
  EXPECT_EQ(empty.report_sequence, sequence + 1);
}

TEST_F(scheduler_metrics_handler_tester, phr_statistics_cover_every_report_and_reset_each_period)
{
  get_next_metric();
  const auto send_phr = [this](interval<int> ph) {
    ul_phr_indication_message phr_ind{};
    phr_ind.ue_index = test_ue_index;
    phr_ind.rnti     = to_rnti(0x4601);
    phr_ind.slot_rx  = next_sl_tx.without_hyper_sfn() - 1;
    phr_ind.phr.set_se_phr({.serv_cell_id = SERVING_PCELL_IDX,
                            .ph_type      = ph_field_type_t::type1,
                            .ph           = ph,
                            .p_cmax       = p_cmax_dbm_range{20, 21}});
    metrics.handle_ul_phr_indication(phr_ind);
  };
  send_phr({4, 5});
  send_phr({-6, -5});
  send_phr({-1, 0});
  get_next_metric();
  const auto& result = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(result.phr_stats.get_nof_observations(), 3U);
  EXPECT_FLOAT_EQ(result.phr_stats.get_mean(), (4.5F - 5.5F - 0.5F) / 3.0F);
  EXPECT_FLOAT_EQ(result.phr_stats.get_min(), -5.5F);
  EXPECT_FLOAT_EQ(result.phr_stats.get_max(), 4.5F);
  // The floor of the last interval's midpoint: [-1, 0) dB is -1, not 0.
  ASSERT_TRUE(result.last_phr.has_value());
  EXPECT_EQ(*result.last_phr, -1);

  // The statistics restart every period; the last PHR persists until the next one.
  get_next_metric();
  const auto& empty = metrics_notif.last_report.ue_metrics[0];
  EXPECT_EQ(empty.phr_stats.get_nof_observations(), 0U);
  ASSERT_TRUE(empty.last_phr.has_value());
  EXPECT_EQ(*empty.last_phr, -1);
}

// TS 28.552, Sections 5.1.1.7.2, 5.1.1.7.5 and 5.1.1.7.10: the faulty transport blocks at the first and at the last
// HARQ feedback are counted for the cell, and restart every report.
TEST_F(scheduler_metrics_handler_tester, faulty_tbs_of_the_first_and_last_transmissions_are_counted_per_cell)
{
  get_next_metric();
  // First transmission: one NACK and one ACK. Last transmission: two NACKs. A retransmission in between: one NACK.
  metrics.handle_dl_harq_ack(test_ue_index, false, units::bytes{1}, true, false);
  metrics.handle_dl_harq_ack(test_ue_index, true, units::bytes{1}, true, false);
  metrics.handle_dl_harq_ack(test_ue_index, false, units::bytes{1}, false, true);
  metrics.handle_dl_harq_ack(test_ue_index, false, units::bytes{1}, false, true);
  metrics.handle_dl_harq_ack(test_ue_index, false, units::bytes{1}, false, false);
  // A HARQ process that allows no retransmission: its first transmission is its last.
  metrics.handle_dl_harq_ack(test_ue_index, false, units::bytes{1}, true, true);

  ul_crc_pdu_indication crc_pdu;
  crc_pdu.rnti           = to_rnti(0x4601);
  crc_pdu.ue_index       = test_ue_index;
  crc_pdu.tb_crc_success = false;
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1}, std::nullopt, true);
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1}, std::nullopt, false);
  crc_pdu.tb_crc_success = true;
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1}, std::nullopt, true);

  get_next_metric();
  EXPECT_EQ(metrics_notif.last_report.nof_dl_initial_harq_nok, 2U);
  EXPECT_EQ(metrics_notif.last_report.nof_dl_last_harq_nok, 3U);
  EXPECT_EQ(metrics_notif.last_report.nof_ul_last_crc_nok, 1U);

  get_next_metric();
  EXPECT_EQ(metrics_notif.last_report.nof_dl_initial_harq_nok, 0U);
  EXPECT_EQ(metrics_notif.last_report.nof_dl_last_harq_nok, 0U);
  EXPECT_EQ(metrics_notif.last_report.nof_ul_last_crc_nok, 0U);
}

// TS 28.552, Section 5.1.1.26.1: each Type 1 power headroom report increments the bin of its level.
TEST_F(scheduler_metrics_handler_tester, type1_power_headroom_reports_fill_the_bins_of_their_level)
{
  get_next_metric();
  const auto send_phr = [this](interval<int> ph) {
    ul_phr_indication_message phr_ind{};
    phr_ind.ue_index = test_ue_index;
    phr_ind.rnti     = to_rnti(0x4601);
    phr_ind.slot_rx  = next_sl_tx.without_hyper_sfn() - 1;
    phr_ind.phr.set_se_phr({.serv_cell_id = SERVING_PCELL_IDX,
                            .ph_type      = ph_field_type_t::type1,
                            .ph           = ph,
                            .p_cmax       = p_cmax_dbm_range{20, 21}});
    metrics.handle_ul_phr_indication(phr_ind);
  };
  send_phr({-32, -32});
  send_phr({-24, -23});
  send_phr({-23, -22});
  send_phr({4, 5});
  send_phr({30, 31});
  send_phr({36, 38});
  send_phr({38, 38});
  get_next_metric();
  const std::array<unsigned, scheduler_cell_metrics::nof_phr_bins> expected = {2, 1, 0, 0, 1, 0, 1, 2};
  EXPECT_EQ(metrics_notif.last_report.phr_type1_histogram, expected);

  get_next_metric();
  EXPECT_EQ(metrics_notif.last_report.phr_type1_histogram,
            (std::array<unsigned, scheduler_cell_metrics::nof_phr_bins>{}));
}

// TS 28.552, Section 5.1.1.33.1: each Timing Advance Command of a RAR increments the bin of its value.
TEST_F(scheduler_metrics_handler_tester, timing_advance_commands_of_the_rars_fill_the_bins_of_their_value)
{
  get_next_metric();
  sched_result_grid grid{sched_result_grid_config{1}};
  grid.slot_storage(0).dl.nof_dl_symbols = 14;
  grid.slot_storage(0).ul.nof_ul_symbols = 14;
  auto            builder                = grid.get_builder(0);
  rar_information rar{};
  for (uint16_t ta : {0, 255, 256, 3846}) {
    rar_ul_grant grant{};
    grant.ta = ta;
    rar.grants.push_back(grant);
  }
  builder.dl().rar_grants().emplace_back(rar);
  run_slot(grid.get_reader(0));
  get_next_metric();
  std::array<unsigned, scheduler_cell_metrics::nof_ta_bins> expected{};
  expected[0]  = 2;
  expected[1]  = 1;
  expected[15] = 1;
  EXPECT_EQ(metrics_notif.last_report.rar_ta_histogram, expected);

  get_next_metric();
  EXPECT_EQ(metrics_notif.last_report.rar_ta_histogram, (std::array<unsigned, scheduler_cell_metrics::nof_ta_bins>{}));
}

TEST_F(scheduler_metrics_handler_tester, compute_mcs)
{
  sch_mcs_index dl_mcs{test_rng::uniform_int<uint8_t>(1, 28)};
  sch_mcs_index ul_mcs{test_rng::uniform_int<uint8_t>(1, 28)};

  // Discard first report, as it may have not enough slots.
  get_next_metric();
  metrics_notif.last_report = {};

  sched_result_grid results{sched_result_grid_config{1}};
  results.reset_slot(0, 14, 14);
  const auto    res    = results.get_reader(0);
  dl_msg_alloc* dl_msg = results.get_builder(0).dl().ue_grants().emplace_back();
  ASSERT_NE(dl_msg, nullptr);
  dl_msg->pdsch_cfg.rnti = to_rnti(0x4601);
  auto&          cw      = dl_msg->pdsch_cfg.codewords.emplace_back();
  ul_sched_info* ul_msg  = results.get_builder(0).ul().puschs().emplace_back();
  ASSERT_NE(ul_msg, nullptr);
  ul_msg->pusch_cfg.rnti = to_rnti(0x4601);

  for (unsigned i = 0; i != report_period.count() and metrics_notif.last_report.nof_slots == 0; ++i) {
    cw.mcs_index                = dl_mcs;
    ul_msg->pusch_cfg.mcs_index = ul_mcs;
    run_slot(res);
  }

  scheduler_ue_metrics ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_mcs, dl_mcs);
  ASSERT_EQ(ue_metrics.ul_mcs, ul_mcs);

  this->get_next_metric();
  ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_mcs, 0) << "DL MCS not reset";
  ASSERT_EQ(ue_metrics.ul_mcs, 0) << "UL MCS not reset";
}

TEST_F(scheduler_metrics_handler_tester, mcs_and_sinr_spread_over_the_period)
{
  get_next_metric();
  sched_result_grid results{sched_result_grid_config{1}};
  results.reset_slot(0, 14, 14);
  const auto    res        = results.get_reader(0);
  dl_msg_alloc* dl_msg_ptr = results.get_builder(0).dl().ue_grants().emplace_back();
  ASSERT_NE(dl_msg_ptr, nullptr);
  dl_msg_alloc& dl_msg      = *dl_msg_ptr;
  dl_msg.pdsch_cfg.rnti     = to_rnti(0x4601);
  auto&          cw         = dl_msg.pdsch_cfg.codewords.emplace_back();
  ul_sched_info* ul_msg_ptr = results.get_builder(0).ul().puschs().emplace_back();
  ASSERT_NE(ul_msg_ptr, nullptr);
  ul_sched_info& ul_msg = *ul_msg_ptr;
  ul_msg.pusch_cfg.rnti = to_rnti(0x4601);
  for (const unsigned mcs : {10U, 14U, 20U}) {
    cw.mcs_index               = sch_mcs_index{static_cast<uint8_t>(mcs)};
    ul_msg.pusch_cfg.mcs_index = sch_mcs_index{static_cast<uint8_t>(mcs + 1)};
    run_slot(res);
  }
  ul_crc_pdu_indication crc{};
  crc.rnti           = to_rnti(0x4601);
  crc.ue_index       = test_ue_index;
  crc.tb_crc_success = true;
  for (const float sinr : {12.5F, 30.0F, 21.0F}) {
    crc.ul_sinr_dB = sinr;
    metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc, units::bytes{10});
  }
  get_next_metric();
  const auto& result = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(result.dl_mcs_stats.get_nof_observations(), 3U);
  EXPECT_EQ(result.dl_mcs_stats.get_min(), 10U);
  EXPECT_EQ(result.dl_mcs_stats.get_max(), 20U);
  EXPECT_FLOAT_EQ(result.dl_mcs_stats.get_mean(), 44.0F / 3.0F);
  ASSERT_EQ(result.ul_mcs_stats.get_nof_observations(), 3U);
  EXPECT_EQ(result.ul_mcs_stats.get_min(), 11U);
  EXPECT_EQ(result.ul_mcs_stats.get_max(), 21U);
  ASSERT_EQ(result.pusch_snr_stats.get_nof_observations(), 3U);
  EXPECT_FLOAT_EQ(result.pusch_snr_stats.get_min(), 12.5F);
  EXPECT_FLOAT_EQ(result.pusch_snr_stats.get_max(), 30.0F);
  EXPECT_FLOAT_EQ(result.pusch_snr_stats.get_mean(), 63.5F / 3.0F);

  get_next_metric();
  const auto& empty = metrics_notif.last_report.ue_metrics[0];
  EXPECT_EQ(empty.dl_mcs_stats.get_nof_observations(), 0U);
  EXPECT_EQ(empty.ul_mcs_stats.get_nof_observations(), 0U);
  EXPECT_EQ(empty.pusch_snr_stats.get_nof_observations(), 0U);
}

class scheduler_metrics_handler_300ms_tester : public scheduler_metrics_handler_tester
{
protected:
  scheduler_metrics_handler_300ms_tester() : scheduler_metrics_handler_tester(std::chrono::milliseconds{300}) {}

  void send_crcs(unsigned ok, unsigned nok)
  {
    ul_crc_pdu_indication crc{};
    crc.rnti     = to_rnti(0x4601);
    crc.ue_index = test_ue_index;
    for (unsigned i = 0; i != ok + nok; ++i) {
      crc.tb_crc_success = i < ok;
      metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc, units::bytes{10});
    }
  }

  void run_slots(unsigned count)
  {
    sched_result res;
    res.dl.nof_dl_symbols = 14;
    res.ul.nof_ul_symbols = 14;
    for (unsigned i = 0; i != count; ++i) {
      run_slot(res);
    }
  }
};

TEST_F(scheduler_metrics_handler_300ms_tester, bler_spread_over_100ms_windows_with_enough_transport_blocks)
{
  // 15 kHz SCS: one slot per millisecond, three 100 ms windows per report.
  get_next_metric();
  send_crcs(5, 5);
  run_slots(100);
  send_crcs(10, 0);
  run_slots(100);
  // Three transport blocks are too few for a window: they do not count.
  send_crcs(1, 2);
  get_next_metric();
  const auto& result = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(result.ul_window_bler_stats.get_nof_observations(), 2U);
  EXPECT_FLOAT_EQ(result.ul_window_bler_stats.get_min(), 0.0F);
  EXPECT_FLOAT_EQ(result.ul_window_bler_stats.get_max(), 0.5F);
  EXPECT_FLOAT_EQ(result.ul_window_bler_stats.get_mean(), 0.25F);
  EXPECT_EQ(result.dl_window_bler_stats.get_nof_observations(), 0U);

  // A sparse window keeps filling until it has enough transport blocks.
  send_crcs(0, 3);
  run_slots(100);
  send_crcs(3, 0);
  get_next_metric();
  const auto& sparse = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(sparse.ul_window_bler_stats.get_nof_observations(), 1U);
  EXPECT_FLOAT_EQ(sparse.ul_window_bler_stats.get_mean(), 0.5F);
}

// TS 28.552, Sections 5.1.1.3.1 and 5.1.1.3.3: the volume and the time of the data bursts of a UE leave out the new
// transmission that empties the buffer; a burst that one transmission empties counts nothing. The report period of
// 300 ms holds every slot of the test.
TEST_F(scheduler_metrics_handler_300ms_tester, data_bursts_count_their_volume_and_time_without_the_last_transmission)
{
  get_next_metric();
  // Runs one slot with a DL new transmission of DRB data and a PUSCH new transmission, if any.
  const auto run = [this](unsigned dl_bytes, unsigned dl_buffer_after, unsigned ul_tbs) {
    sched_result_grid grid{sched_result_grid_config{1}};
    grid.slot_storage(0).dl.nof_dl_symbols = 14;
    grid.slot_storage(0).ul.nof_ul_symbols = 14;
    auto builder                           = grid.get_builder(0);
    if (dl_bytes != 0) {
      dl_msg_alloc grant{};
      grant.pdsch_cfg.rnti           = to_rnti(0x4601);
      grant.context.ue_index         = test_ue_index;
      grant.context.nof_retxs        = 0;
      grant.context.buffer_occupancy = dl_buffer_after;
      dl_msg_lc_info lc{};
      lc.lcid        = lcid_dl_sch_t{LCID_MIN_DRB};
      lc.sched_bytes = dl_bytes;
      grant.tb_list.emplace_back();
      grant.tb_list.back().lc_chs_to_sched.push_back(lc);
      builder.dl().ue_grants().emplace_back(grant);
    }
    if (ul_tbs != 0) {
      ul_sched_info grant{};
      grant.pusch_cfg.rnti          = to_rnti(0x4601);
      grant.pusch_cfg.tb_size_bytes = units::bytes{ul_tbs};
      grant.context.ue_index        = test_ue_index;
      grant.context.nof_retxs       = 0;
      builder.ul().puschs().emplace_back(grant);
    }
    run_slot(grid.get_reader(0));
  };
  ul_bsr_indication_message bsr{};
  bsr.ue_index = test_ue_index;
  bsr.crnti    = to_rnti(0x4601);
  bsr.reported_lcgs.push_back(ul_bsr_lcg_report{uint_to_lcg_id(0), 1000});
  metrics.handle_ul_bsr_indication(bsr);

  // A DL burst of three transmissions over four slots: the first two count, over the three slots they span.
  run(100, 500, 400);
  run(0, 0, 400);
  run(100, 300, 400);
  run(300, 0, 0);
  // A burst that one transmission empties.
  run(50, 0, 0);
  get_next_metric();
  const scheduler_ue_metrics& ue = metrics_notif.last_report.ue_metrics[0];
  EXPECT_EQ(ue.dl_thp_volume_bits, 8U * 200);
  EXPECT_EQ(ue.dl_thp_time, std::chrono::microseconds{3000});
  // The BSR of 1000 bytes: the third PUSCH empties it.
  EXPECT_EQ(ue.ul_thp_volume_bits, 8U * 800);
  EXPECT_EQ(ue.ul_thp_time, std::chrono::microseconds{2000});

  get_next_metric();
  EXPECT_EQ(metrics_notif.last_report.ue_metrics[0].dl_thp_volume_bits, 0U);
  EXPECT_EQ(metrics_notif.last_report.ue_metrics[0].dl_thp_time, std::chrono::microseconds{0});
}

TEST_F(scheduler_metrics_handler_tester, compute_bitrate)
{
  units::bytes dl_tbs{test_rng::uniform_int<unsigned>(1, 1000)};
  units::bytes ul_tbs{test_rng::uniform_int<unsigned>(1, 1000)};

  // Slot with bytes ACKed.
  metrics.handle_dl_harq_ack(test_ue_index, true, dl_tbs);
  ul_crc_pdu_indication crc_pdu;
  crc_pdu.rnti           = to_rnti(0x4601);
  crc_pdu.ue_index       = test_ue_index;
  crc_pdu.tb_crc_success = true;
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, ul_tbs);

  this->get_next_metric();
  unsigned             msec_elapsed = metrics_notif.last_report.nof_slots * next_sl_tx.nof_slots_per_subframe();
  scheduler_ue_metrics ue_metrics   = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.pci, pci_t{0});
  ASSERT_EQ(ue_metrics.dl_brate_kbps, static_cast<double>(dl_tbs.value() * 8) / msec_elapsed);
  ASSERT_EQ(ue_metrics.ul_brate_kbps, static_cast<double>(ul_tbs.value() * 8) / msec_elapsed);

  // Slot with no ACKs.
  this->get_next_metric();
  ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_brate_kbps, 0) << "DL bitrate not reset";
  ASSERT_EQ(ue_metrics.ul_brate_kbps, 0) << "UL bitrate not reset";

  // Slot with bytes NACKed.
  metrics.handle_dl_harq_ack(test_ue_index, false, dl_tbs);
  crc_pdu.rnti           = to_rnti(0x4601);
  crc_pdu.ue_index       = test_ue_index;
  crc_pdu.tb_crc_success = false;
  metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, ul_tbs);

  this->get_next_metric();
  ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.dl_brate_kbps, 0) << "NACKs should not count for bitrate";
  ASSERT_EQ(ue_metrics.ul_brate_kbps, 0) << "NACKs should not count for bitrate";
}

TEST_F(scheduler_metrics_handler_tester, when_report_spans_no_slots_then_bitrates_are_zero)
{
  this->get_next_metric();

  // A report right after another spans no slots, e.g. when the cell is deactivated.
  metrics_notif.last_report = {};
  metrics.handle_dl_harq_ack(test_ue_index, true, units::bytes{100});
  metrics.handle_cell_deactivation();

  ASSERT_EQ(metrics_notif.last_report.nof_slots, 0);
  ASSERT_EQ(metrics_notif.last_report.ue_metrics.size(), 1);
  ASSERT_EQ(metrics_notif.last_report.ue_metrics[0].dl_brate_kbps, 0);
  ASSERT_EQ(metrics_notif.last_report.ue_metrics[0].ul_brate_kbps, 0);
}

TEST_F(scheduler_metrics_handler_tester, when_report_spans_less_than_a_subframe_then_bitrates_use_its_duration)
{
  // One slot of 30 kHz SCS, i.e. half a subframe, with no periodic report in between.
  next_sl_tx                   = slot_point_extended{subcarrier_spacing::kHz30, 0};
  metrics_notif.next_sl_report = next_sl_tx + 1000;
  metrics.handle_dl_harq_ack(test_ue_index, true, units::bytes{100});
  run_slot(sched_result{});
  metrics_notif.last_report = {};
  metrics.handle_cell_deactivation();

  ASSERT_EQ(metrics_notif.last_report.nof_slots, 1);
  ASSERT_EQ(metrics_notif.last_report.ue_metrics.size(), 1);
  ASSERT_EQ(metrics_notif.last_report.ue_metrics[0].dl_brate_kbps, 100 * 8 / 0.5);
}

TEST_F(scheduler_metrics_handler_tester, compute_latency_metric)
{
  using usecs                = std::chrono::microseconds;
  std::vector<usecs> samples = {usecs{10}, usecs{50}, usecs{150}, usecs{300}, usecs{500}};
  samples.resize(report_period.count());

  // Discard first report, as it may have not enough slots.
  get_next_metric();
  metrics_notif.last_report = {};

  sched_result sched_res;
  sched_res.dl.nof_dl_symbols = 14;
  sched_res.ul.nof_ul_symbols = 14;

  for (unsigned i = 0; i != samples.size(); ++i) {
    ASSERT_TRUE(metrics_notif.last_report.ue_metrics.empty());
    this->run_slot(sched_res, samples[i]);
  }
  ASSERT_FALSE(metrics_notif.last_report.ue_metrics.empty());
  scheduler_cell_metrics cell_metrics = metrics_notif.last_report;

  unsigned expected_avg = std::accumulate(samples.begin(), samples.end(), usecs{0}).count() / report_period.count();
  ASSERT_EQ(cell_metrics.average_decision_latency.count(), expected_avg);

  for (unsigned i = 0; i != cell_metrics.latency_histogram.size(); ++i) {
    unsigned expected = std::count_if(samples.begin(), samples.end(), [i](usecs u) {
      unsigned bin = u.count() / scheduler_cell_metrics::nof_usec_per_bin;
      bin          = std::min(bin, scheduler_cell_metrics::latency_hist_bins - 1);
      return bin == i;
    });
    ASSERT_EQ(cell_metrics.latency_histogram[i], expected);
  }
}

TEST_F(scheduler_metrics_handler_tester, when_ue_is_removed_mid_period_then_its_last_metrics_are_still_reported)
{
  unsigned nof_acks  = test_rng::uniform_int<unsigned>(1, 100);
  unsigned nof_nacks = test_rng::uniform_int<unsigned>(1, 100);

  ul_crc_pdu_indication crc_pdu;
  crc_pdu.rnti     = to_rnti(0x4601);
  crc_pdu.ue_index = test_ue_index;

  crc_pdu.tb_crc_success = true;
  for (unsigned i = 0; i != nof_acks; ++i) {
    metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1});
  }
  crc_pdu.tb_crc_success = false;
  for (unsigned i = 0; i != nof_nacks; ++i) {
    metrics.handle_crc_indication(next_sl_tx.without_hyper_sfn() - 1, crc_pdu, units::bytes{1});
  }

  // Remove the UE before the periodic report is generated.
  metrics.handle_ue_deletion(test_ue_index);

  // The next report must still carry the metrics accumulated by the removed UE.
  this->get_next_metric();
  ASSERT_EQ(metrics_notif.last_report.ue_metrics.size(), 1);
  scheduler_ue_metrics ue_metrics = metrics_notif.last_report.ue_metrics[0];
  ASSERT_EQ(ue_metrics.rnti, to_rnti(0x4601));
  ASSERT_EQ(ue_metrics.ul_nof_ok, nof_acks);
  ASSERT_EQ(ue_metrics.ul_nof_nok, nof_nacks);

  // The removed UE must not be reported again on subsequent reports.
  metrics_notif.last_report = {};
  sched_result sched_res;
  sched_res.dl.nof_dl_symbols = 14;
  sched_res.ul.nof_ul_symbols = 14;
  for (unsigned i = 0; i != report_period.count() * next_sl_tx.nof_slots_per_subframe(); ++i) {
    run_slot(sched_res);
  }
  ASSERT_TRUE(metrics_notif.last_report.ue_metrics.empty());
}

TEST_F(scheduler_metrics_handler_tester, compute_error_indications)
{
  metrics.handle_error_indication();
  metrics.handle_error_indication();
  this->get_next_metric();
  ASSERT_EQ(metrics_notif.last_report.nof_error_indications, 2);
  this->get_next_metric();
  ASSERT_EQ(metrics_notif.last_report.nof_error_indications, 0);
}

TEST_F(scheduler_metrics_handler_tester, failed_pdcch_allocs_are_accumulated_per_dl_ul_and_common)
{
  // Discard first report, as it may have not enough slots.
  get_next_metric();
  metrics_notif.last_report = {};

  // Per-slot failures: two DL (one of which in a common SearchSpace) and one common UL.
  sched_result sched_res;
  sched_res.dl.nof_dl_symbols               = 14;
  sched_res.ul.nof_ul_symbols               = 14;
  sched_res.failed_attempts.dl_pdcch        = 2;
  sched_res.failed_attempts.common_dl_pdcch = 1;
  sched_res.failed_attempts.ul_pdcch        = 1;
  sched_res.failed_attempts.common_ul_pdcch = 1;

  for (unsigned i = 0; i != report_period.count() and metrics_notif.last_report.nof_slots == 0; ++i) {
    run_slot(sched_res);
  }

  const scheduler_cell_metrics& report = metrics_notif.last_report;
  ASSERT_GT(report.nof_slots, 0);
  ASSERT_EQ(report.failed_dl_pdcch, report.nof_slots * 2);
  ASSERT_EQ(report.failed_common_dl_pdcch, report.nof_slots * 1);
  ASSERT_EQ(report.failed_ul_pdcch, report.nof_slots * 1);
  ASSERT_EQ(report.failed_common_ul_pdcch, report.nof_slots * 1);

  // Counters reset on the next report.
  this->get_next_metric();
  ASSERT_EQ(metrics_notif.last_report.failed_dl_pdcch, 0);
  ASSERT_EQ(metrics_notif.last_report.failed_common_dl_pdcch, 0);
  ASSERT_EQ(metrics_notif.last_report.failed_ul_pdcch, 0);
  ASSERT_EQ(metrics_notif.last_report.failed_common_ul_pdcch, 0);
}

class scheduler_metrics_handler_two_step_rach_tester : public ::testing::Test
{
protected:
  static constexpr unsigned MSGA_PREAMBLE_OFFSET = 60;

  static sched_cell_configuration_request_message make_two_step_rach_req()
  {
    auto  req  = sched_config_helper::make_default_sched_cell_configuration_request();
    auto& rach = *req.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common;
    // Reserve preamble IDs [60, 64) for 2-step CB RACH.
    rach.nof_cb_preambles_per_ssb = MSGA_PREAMBLE_OFFSET;
    rach.two_step_rach_cfg.emplace();
    return req;
  }

  scheduler_metrics_handler_two_step_rach_tester() :
    cfg_mng{config_helpers::make_default_scheduler_expert_config()},
    cell_cfg(*cfg_mng.add_cell(make_two_step_rach_req())),
    metrics(cell_cfg, sched_cell_configuration_request_message::metrics_config{&metrics_notif})
  {
    // Force the very first push_result() call to trigger a report.
    metrics_notif.period_slots = 1;
  }

  test_scheduler_cell_metrics_notifier    metrics_notif;
  test_helpers::test_sched_config_manager cfg_mng;
  const cell_configuration&               cell_cfg;
  cell_metrics_handler                    metrics;
};

/// Detected PRACH preambles whose ID falls in the 2-step RACH (MsgA) range must be counted separately via
/// \c two_step_prachs_detected, while \c total_prach_preambles keeps counting every detected preamble regardless of
/// RACH type.
TEST_F(scheduler_metrics_handler_two_step_rach_tester, two_step_prach_preambles_are_counted_separately)
{
  const slot_point          sl_tx{to_numerology_value(cell_cfg.scs_common()), 0};
  const slot_point_extended sl_tx_ext{cell_cfg.scs_common(), 0};

  const rach_indication_message::preamble msg1_preamble = test_helper::create_preamble(0, to_rnti(0x4601));
  const rach_indication_message::preamble msga_preamble =
      test_helper::create_preamble(MSGA_PREAMBLE_OFFSET, to_rnti(0x4602));
  metrics.handle_rach_indication(test_helper::create_rach_indication(cell_cfg, sl_tx, {msg1_preamble, msga_preamble}));

  sched_result sched_res;
  sched_res.dl.nof_dl_symbols = 14;
  sched_res.ul.nof_ul_symbols = 14;
  metrics.push_result(sl_tx_ext, sched_res, std::chrono::microseconds{0});

  ASSERT_EQ(metrics_notif.last_report.total_prach_preambles, 2);
  ASSERT_EQ(metrics_notif.last_report.two_step_prachs_detected, 1);
}

class scheduler_metrics_handler_preamble_range_tester : public ::testing::Test
{
protected:
  /// Contention-based preambles of 4-step RA per SSB; the 2-step ones follow, then the contention-free ones.
  static constexpr unsigned NOF_CB_PREAMBLES = 52;

  static sched_cell_configuration_request_message make_req()
  {
    auto  req                     = sched_config_helper::make_default_sched_cell_configuration_request();
    auto& rach                    = *req.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common;
    rach.total_nof_ra_preambles   = 64;
    rach.nof_cb_preambles_per_ssb = NOF_CB_PREAMBLES;
    rach.two_step_rach_cfg.emplace();
    return req;
  }

  scheduler_metrics_handler_preamble_range_tester() :
    cfg_mng{config_helpers::make_default_scheduler_expert_config()},
    cell_cfg(*cfg_mng.add_cell(make_req())),
    metrics(cell_cfg, sched_cell_configuration_request_message::metrics_config{&metrics_notif})
  {
    metrics_notif.period_slots = 1;
  }

  test_scheduler_cell_metrics_notifier    metrics_notif;
  test_helpers::test_sched_config_manager cfg_mng;
  const cell_configuration&               cell_cfg;
  cell_metrics_handler                    metrics;
};

// TS 28.552, Section 5.1.1.20.1: the detected preambles split into dedicated ones and randomly selected ones of group
// A. With 2-step RA, the contention-based preambles of MsgA are randomly selected too.
TEST_F(scheduler_metrics_handler_preamble_range_tester, preambles_are_counted_as_dedicated_or_of_group_a)
{
  const rach_config_common& rach = *cell_cfg.init_bwp.ul.rach_common();
  ASSERT_EQ(ra_helper::get_preambles_per_ssb(rach), 64U);
  const unsigned first_cf = NOF_CB_PREAMBLES + ra_helper::get_msga_cb_preambles_per_ssb(rach);
  ASSERT_LT(first_cf, 64U);

  const slot_point          sl_tx{to_numerology_value(cell_cfg.scs_common()), 0};
  const slot_point_extended sl_tx_ext{cell_cfg.scs_common(), 0};
  metrics.handle_rach_indication(
      test_helper::create_rach_indication(cell_cfg,
                                          sl_tx,
                                          {test_helper::create_preamble(0, to_rnti(0x4601)),
                                           test_helper::create_preamble(NOF_CB_PREAMBLES - 1, to_rnti(0x4602)),
                                           test_helper::create_preamble(NOF_CB_PREAMBLES, to_rnti(0x4603)),
                                           test_helper::create_preamble(first_cf, to_rnti(0x4604)),
                                           test_helper::create_preamble(63, to_rnti(0x4605))}));

  sched_result sched_res;
  sched_res.dl.nof_dl_symbols = 14;
  sched_res.ul.nof_ul_symbols = 14;
  metrics.push_result(sl_tx_ext, sched_res, std::chrono::microseconds{0});

  EXPECT_EQ(metrics_notif.last_report.total_prach_preambles, 5U);
  EXPECT_EQ(metrics_notif.last_report.two_step_prachs_detected, 1U);
  EXPECT_EQ(metrics_notif.last_report.nof_group_a_preambles, 3U);
  EXPECT_EQ(metrics_notif.last_report.nof_dedicated_preambles, 2U);
}
