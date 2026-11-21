// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "mobility_manager_metrics_aggregator.h"
#include <algorithm>

using namespace ocudu;
using namespace ocucp;

void mobility_manager_metrics_aggregator::aggregate_requested_handover_preparation()
{
  ++aggregated_mobility_manager_metrics.nof_handover_preparations_requested;
}

void mobility_manager_metrics_aggregator::aggregate_successful_handover_preparation()
{
  ++aggregated_mobility_manager_metrics.nof_successful_handover_preparations;
}

void mobility_manager_metrics_aggregator::aggregate_failed_handover_preparation()
{
  ++aggregated_mobility_manager_metrics.nof_failed_handover_preparations;
}

void mobility_manager_metrics_aggregator::aggregate_failed_inter_gnb_handover_resource_allocation()
{
  ++aggregated_mobility_manager_metrics.nof_failed_inter_gnb_handover_resource_allocations;
}

void mobility_manager_metrics_aggregator::aggregate_requested_handover_execution_frequency(bool intra_freq)
{
  ++(intra_freq ? aggregated_mobility_manager_metrics.nof_intra_freq_handover_executions_requested
                : aggregated_mobility_manager_metrics.nof_inter_freq_handover_executions_requested);
}

void mobility_manager_metrics_aggregator::aggregate_successful_handover_execution_frequency(bool intra_freq)
{
  ++(intra_freq ? aggregated_mobility_manager_metrics.nof_successful_intra_freq_handover_executions
                : aggregated_mobility_manager_metrics.nof_successful_inter_freq_handover_executions);
}

void mobility_manager_metrics_aggregator::aggregate_measurement_report(const rrc_meas_results& meas_results)
{
  static constexpr unsigned bin_width = mobility_management_metrics::meas_report_bin_width;
  static constexpr unsigned last_bin  = mobility_management_metrics::nof_meas_report_bins - 1;
  auto&                     metrics   = aggregated_mobility_manager_metrics;
  for (const rrc_meas_result_serv_mo& serving_mo : meas_results.meas_result_serving_mo_list) {
    const auto& ssb_cell = serving_mo.meas_result_serving_cell.cell_results.results_ssb_cell;
    if (not ssb_cell.has_value()) {
      continue;
    }
    if (ssb_cell->rsrq.has_value()) {
      ++metrics.serving_cell_ss_rsrq_bins[std::min(*ssb_cell->rsrq / bin_width, last_bin)];
    }
    if (ssb_cell->sinr.has_value()) {
      ++metrics.serving_cell_ss_sinr_bins[std::min(*ssb_cell->sinr / bin_width, last_bin)];
    }
  }
}

void mobility_manager_metrics_aggregator::aggregate_requested_inter_gnb_handover_resource_allocation()
{
  ++aggregated_mobility_manager_metrics.nof_inter_gnb_handover_resource_allocations_requested;
}

void mobility_manager_metrics_aggregator::aggregate_successful_inter_gnb_handover_resource_allocation()
{
  ++aggregated_mobility_manager_metrics.nof_successful_inter_gnb_handover_resource_allocations;
}

void mobility_manager_metrics_aggregator::aggregate_requested_inter_gnb_handover_execution()
{
  ++aggregated_mobility_manager_metrics.nof_inter_gnb_handover_executions_requested;
}

void mobility_manager_metrics_aggregator::aggregate_successful_inter_gnb_handover_execution()
{
  ++aggregated_mobility_manager_metrics.nof_successful_inter_gnb_handover_executions;
}

void mobility_manager_metrics_aggregator::aggregate_requested_intra_gnb_handover_preparation()
{
  ++aggregated_mobility_manager_metrics.nof_intra_gnb_handover_preparations_requested;
}

void mobility_manager_metrics_aggregator::aggregate_successful_intra_gnb_handover_preparation()
{
  ++aggregated_mobility_manager_metrics.nof_successful_intra_gnb_handover_preparations;
}

/// \brief Aggregates the metrics for the requested handover execution.
void mobility_manager_metrics_aggregator::aggregate_requested_handover_execution()
{
  ++aggregated_mobility_manager_metrics.nof_handover_executions_requested;
}

/// \brief Aggregates the metrics for the successful handover execution.
void mobility_manager_metrics_aggregator::aggregate_successful_handover_execution()
{
  ++aggregated_mobility_manager_metrics.nof_successful_handover_executions;
}

void mobility_manager_metrics_aggregator::aggregate_intra_gnb_handover_execution_time(
    std::chrono::milliseconds execution_time)
{
  intra_gnb_handover_execution_time_ms.update(execution_time.count());
}

void mobility_manager_metrics_aggregator::aggregate_ue_configured_with_cho(bool has_intra_gnb_candidate,
                                                                           bool has_inter_gnb_candidate)
{
  if (has_intra_gnb_candidate) {
    ++aggregated_mobility_manager_metrics.nof_ues_configured_with_intra_gnb_cho;
  }
  if (has_inter_gnb_candidate) {
    ++aggregated_mobility_manager_metrics.nof_ues_configured_with_inter_gnb_cho;
  }
}

void mobility_manager_metrics_aggregator::aggregate_successful_intra_gnb_cho_execution()
{
  ++aggregated_mobility_manager_metrics.nof_successful_intra_gnb_cho_executions;
}

mobility_management_metrics mobility_manager_metrics_aggregator::request_metrics_report()
{
  mobility_management_metrics metrics = aggregated_mobility_manager_metrics;
  if (intra_gnb_handover_execution_time_ms.get_nof_observations() != 0) {
    metrics.mean_intra_gnb_handover_execution_time = std::chrono::milliseconds{
        static_cast<std::chrono::milliseconds::rep>(std::round(intra_gnb_handover_execution_time_ms.get_mean()))};
    metrics.max_intra_gnb_handover_execution_time =
        std::chrono::milliseconds{intra_gnb_handover_execution_time_ms.get_max()};
  }
  intra_gnb_handover_execution_time_ms.reset();
  return metrics;
}
