// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include <array>
#include <chrono>
#include <optional>

namespace ocudu {

// Mobility Management metrics, see TS 28.552 section 5.1.1.6.
struct mobility_management_metrics {
  // Section 5.1.1.6.1: Inter-gNB handovers.
  unsigned nof_handover_preparations_requested                    = 0;
  unsigned nof_successful_handover_preparations                   = 0;
  /// HANDOVER PREPARATION FAILURE messages received from the AMF or from the target gNB over Xn.
  unsigned nof_failed_handover_preparations                       = 0;
  unsigned nof_inter_gnb_handover_resource_allocations_requested  = 0;
  unsigned nof_successful_inter_gnb_handover_resource_allocations = 0;
  /// HANDOVER FAILURE messages sent to the AMF and HANDOVER PREPARATION FAILURE messages sent over Xn.
  unsigned nof_failed_inter_gnb_handover_resource_allocations     = 0;
  unsigned nof_inter_gnb_handover_executions_requested            = 0;
  unsigned nof_successful_inter_gnb_handover_executions           = 0;

  // Section 5.1.1.6.2: Intra-gNB handovers.
  unsigned nof_handover_executions_requested  = 0;
  unsigned nof_successful_handover_executions = 0;

  /// \brief Intra-gNB handover execution time, from the transmission of the RRC Reconfiguration to the source DU to the
  /// reception of the RRC Reconfiguration Complete from the target DU. TS 28.552 does not define this metric. The
  /// values are empty when no intra-gNB handover finished in the reporting period.
  std::optional<std::chrono::milliseconds> mean_intra_gnb_handover_execution_time;
  std::optional<std::chrono::milliseconds> max_intra_gnb_handover_execution_time;

  // Section 5.1.1.6.5: Intra-frequency and inter-frequency handovers, intra-gNB and inter-gNB. A handover counts as
  // intra-frequency when the SSB ARFCNs of its source and target cells are the same; one whose target cell has no
  // known SSB ARFCN counts in neither.
  unsigned nof_intra_freq_handover_executions_requested  = 0;
  unsigned nof_successful_intra_freq_handover_executions = 0;
  unsigned nof_inter_freq_handover_executions_requested  = 0;
  unsigned nof_successful_inter_freq_handover_executions = 0;

  // Section 5.1.1.6.6: Inter-gNB conditional handovers.
  unsigned nof_ues_configured_with_inter_gnb_cho = 0;

  // Section 5.1.1.6.7: Intra-gNB conditional handovers.
  unsigned nof_ues_configured_with_intra_gnb_cho   = 0;
  unsigned nof_successful_intra_gnb_cho_executions = 0;

  // Section 5.1.3.7.1: Intra-gNB handovers in a split gNB deployment.
  unsigned nof_intra_gnb_handover_preparations_requested  = 0;
  unsigned nof_successful_intra_gnb_handover_preparations = 0;

  /// Number of bins of \c serving_cell_ss_rsrq_bins and \c serving_cell_ss_sinr_bins.
  static constexpr unsigned nof_meas_report_bins = 16;
  /// [Implementation-defined] Reported values of a bin of \c serving_cell_ss_rsrq_bins and of
  /// \c serving_cell_ss_sinr_bins. The reported values range from 0 to 127, in steps of 0.5 dB.
  static constexpr unsigned meas_report_bin_width = 8;
  /// \brief Sections 5.1.1.31.1 and 5.1.1.32.1: SS-RSRQ and SS-SINR of the serving cells, in the SSB results of the
  /// cells of the measurement reports of the UEs, by bin of the reported value.
  ///
  /// Bin \c i holds the reported values [8 i, 8 (i + 1)), that is 4 dB of the measured quantity, as per TS 38.133,
  /// Tables 10.1.11.1-1 and 10.1.16.1-1.
  std::array<unsigned, nof_meas_report_bins> serving_cell_ss_rsrq_bins{};
  std::array<unsigned, nof_meas_report_bins> serving_cell_ss_sinr_bins{};
};

} // namespace ocudu
