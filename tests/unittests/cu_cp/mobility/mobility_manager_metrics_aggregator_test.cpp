// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/cu_cp/mobility_manager/metrics/mobility_manager_metrics_aggregator.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocucp;

namespace {

/// Returns a measurement report with one serving cell and the given SSB results of the cell.
rrc_meas_results make_report(std::optional<uint8_t> rsrq, std::optional<uint8_t> sinr, uint8_t serv_cell_id = 0)
{
  rrc_meas_results        report;
  rrc_meas_result_serv_mo serving_mo;
  serving_mo.serv_cell_id = serv_cell_id;
  rrc_meas_quant_results results;
  results.rsrp                                                      = 50;
  results.rsrq                                                      = rsrq;
  results.sinr                                                      = sinr;
  serving_mo.meas_result_serving_cell.cell_results.results_ssb_cell = results;
  report.meas_result_serving_mo_list.emplace(serv_cell_id, serving_mo);
  return report;
}

} // namespace

// TS 28.552, Sections 5.1.1.31.1 and 5.1.1.32.1: a reported SS-RSRQ or SS-SINR of a serving cell increments the bin of
// its reported value; the bins are cumulative.
TEST(mobility_manager_metrics_aggregator_test, serving_cell_rsrq_and_sinr_fill_the_bins_of_their_reported_value)
{
  mobility_manager_metrics_aggregator aggregator;
  aggregator.aggregate_measurement_report(make_report(0, 7));
  aggregator.aggregate_measurement_report(make_report(8, std::nullopt));
  aggregator.aggregate_measurement_report(make_report(127, 127));
  // A serving cell without SSB results counts in no bin.
  rrc_meas_results csi_rs_only = make_report(std::nullopt, std::nullopt);
  csi_rs_only.meas_result_serving_mo_list[0].meas_result_serving_cell.cell_results.results_ssb_cell.reset();
  aggregator.aggregate_measurement_report(csi_rs_only);

  mobility_management_metrics                                             metrics = aggregator.request_metrics_report();
  std::array<unsigned, mobility_management_metrics::nof_meas_report_bins> rsrq{};
  rsrq[0]  = 1;
  rsrq[1]  = 1;
  rsrq[15] = 1;
  std::array<unsigned, mobility_management_metrics::nof_meas_report_bins> sinr{};
  sinr[0]  = 1;
  sinr[15] = 1;
  EXPECT_EQ(metrics.serving_cell_ss_rsrq_bins, rsrq);
  EXPECT_EQ(metrics.serving_cell_ss_sinr_bins, sinr);

  // The counters are cumulative, as the other mobility counters.
  aggregator.aggregate_measurement_report(make_report(8, 8));
  metrics = aggregator.request_metrics_report();
  EXPECT_EQ(metrics.serving_cell_ss_rsrq_bins[1], 2U);
  EXPECT_EQ(metrics.serving_cell_ss_sinr_bins[1], 1U);
}

// TS 28.552, Sections 5.1.1.6.1.3, 5.1.1.6.1.6 and 5.1.1.6.5: failures and handover executions by frequency.
TEST(mobility_manager_metrics_aggregator_test, failures_and_executions_by_frequency_are_counted)
{
  mobility_manager_metrics_aggregator aggregator;
  aggregator.aggregate_failed_handover_preparation();
  aggregator.aggregate_failed_inter_gnb_handover_resource_allocation();
  aggregator.aggregate_failed_inter_gnb_handover_resource_allocation();
  aggregator.aggregate_requested_handover_execution_frequency(true);
  aggregator.aggregate_requested_handover_execution_frequency(true);
  aggregator.aggregate_requested_handover_execution_frequency(false);
  aggregator.aggregate_successful_handover_execution_frequency(true);
  aggregator.aggregate_successful_handover_execution_frequency(false);

  const mobility_management_metrics metrics = aggregator.request_metrics_report();
  EXPECT_EQ(metrics.nof_failed_handover_preparations, 1U);
  EXPECT_EQ(metrics.nof_failed_inter_gnb_handover_resource_allocations, 2U);
  EXPECT_EQ(metrics.nof_intra_freq_handover_executions_requested, 2U);
  EXPECT_EQ(metrics.nof_inter_freq_handover_executions_requested, 1U);
  EXPECT_EQ(metrics.nof_successful_intra_freq_handover_executions, 1U);
  EXPECT_EQ(metrics.nof_successful_inter_freq_handover_executions, 1U);
}
