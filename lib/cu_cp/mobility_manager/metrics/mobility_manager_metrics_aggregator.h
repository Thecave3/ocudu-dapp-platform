// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ngap/mobility_management_metrics.h"
#include "ocudu/ran/meas_types.h"
#include "ocudu/support/math/stats.h"

namespace ocudu::ocucp {

class mobility_manager_metrics_aggregator
{
public:
  /// \brief Aggregates the metrics for the requested handover preparation.
  void aggregate_requested_handover_preparation();

  /// \brief Aggregates the metrics for the successful handover preparation.
  void aggregate_successful_handover_preparation();

  /// Aggregates a HANDOVER PREPARATION FAILURE received for a handover preparation.
  void aggregate_failed_handover_preparation();

  /// \brief Aggregates the metrics for the requested inter-gNB handover resource allocation.
  void aggregate_requested_inter_gnb_handover_resource_allocation();

  /// \brief Aggregates the metrics for the successful inter-gNB handover resource allocation.
  void aggregate_successful_inter_gnb_handover_resource_allocation();

  /// Aggregates an inter-gNB handover resource allocation that failed.
  void aggregate_failed_inter_gnb_handover_resource_allocation();

  /// \brief Aggregates a handover execution requested, intra-gNB or inter-gNB.
  /// \param[in] intra_freq Whether the source and the target cells have the same SSB ARFCN.
  void aggregate_requested_handover_execution_frequency(bool intra_freq);

  /// \brief Aggregates a successful handover execution, intra-gNB or inter-gNB.
  /// \param[in] intra_freq Whether the source and the target cells have the same SSB ARFCN.
  void aggregate_successful_handover_execution_frequency(bool intra_freq);

  /// Aggregates the SS-RSRQ and the SS-SINR of the serving cells of a measurement report.
  void aggregate_measurement_report(const rrc_meas_results& meas_results);

  /// \brief Aggregates the metrics for the requested inter-gNB handover execution.
  void aggregate_requested_inter_gnb_handover_execution();

  /// \brief Aggregates the metrics for the successful inter-gNB handover execution.
  void aggregate_successful_inter_gnb_handover_execution();

  /// \brief Aggregates the metrics for the requested intra-gNB handover preparation.
  void aggregate_requested_intra_gnb_handover_preparation();

  /// \brief Aggregates the metrics for the successful intra-gNB handover preparation.
  void aggregate_successful_intra_gnb_handover_preparation();

  /// \brief Aggregates the metrics for the requested handover execution.
  void aggregate_requested_handover_execution();

  /// \brief Aggregates the metrics for the successful handover execution.
  void aggregate_successful_handover_execution();

  /// \brief Aggregates the execution time of a successful intra-gNB handover.
  void aggregate_intra_gnb_handover_execution_time(std::chrono::milliseconds execution_time);

  /// \brief Aggregates the metrics for a UE configured with conditional handover.
  /// \param[in] has_intra_gnb_candidate True if the UE has at least one candidate cell in this gNB.
  /// \param[in] has_inter_gnb_candidate True if the UE has at least one candidate cell in another gNB.
  void aggregate_ue_configured_with_cho(bool has_intra_gnb_candidate, bool has_inter_gnb_candidate);

  /// \brief Aggregates the metrics for the successful intra-gNB conditional handover execution.
  void aggregate_successful_intra_gnb_cho_execution();

  /// \brief Returns the mobility manager metrics and starts a new reporting period for the execution times.
  mobility_management_metrics request_metrics_report();

private:
  mobility_management_metrics aggregated_mobility_manager_metrics;
  /// Intra-gNB handover execution times in milliseconds of the current reporting period.
  sample_statistics<unsigned> intra_gnb_handover_execution_time_ms;
};

} // namespace ocudu::ocucp
