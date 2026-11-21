// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ran/du_types.h"
#include "ocudu/ran/pci.h"
#include "ocudu/ran/rnti.h"
#include "ocudu/ran/sch/sch_mcs.h"
#include "ocudu/ran/slot_point.h"
#include "ocudu/ran/slot_point_extended.h"
#include "ocudu/support/math/stats.h"
#include "ocudu/support/zero_copy_notifier.h"
#include <array>
#include <chrono>
#include <optional>
#include <vector>

namespace ocudu {

/// Scheduler-thread snapshot taken after a HARQ-matched CRC. No inference from RV:
/// retransmission round and OLLA eligibility come from the actual HARQ/controller.
struct ul_crc_link_adaptation_info {
  unsigned nof_retxs     = 0;
  bool     olla_enabled  = false;
  bool     olla_eligible = false;
  float    offset_db     = 0;
  float    max_offset_db = 0;
  float    target_bler   = 0;
};

/// \brief Snapshot of the metrics for a UE.
struct scheduler_ue_metrics {
  /// UE index in the DU for this UE.
  du_ue_index_t ue_index;
  /// PCI of the UE's PCell.
  pci_t pci;
  /// Currently used C-RNTI for this UE.
  rnti_t rnti;
  /// Average MCS index used for DL grants.
  sch_mcs_index dl_mcs;
  /// Number of RBs used for PDSCH.
  unsigned tot_pdsch_prbs_used;
  /// \brief Experienced MAC DL bit rate in kbps, considering the size of the allocated MAC DL PDUs for which a positive
  /// HARQ-ACK was received.
  double dl_brate_kbps;
  /// Number of positive HARQ-ACKs received.
  unsigned dl_nof_ok;
  /// Number of detected HARQ NACKs or HARQ-ACK misdetections.
  unsigned dl_nof_nok;
  /// SNR in dB estimated for the PUSCH.
  float pusch_snr_db;
  /// RSRP in dB estimated for the PUSCH.
  float pusch_rsrp_db;
  /// SNR in dB estimated for the PUCCH.
  float pucch_snr_db;
  /// Average MCS index used for UL grants.
  sch_mcs_index ul_mcs;
  /// Number of RBs used for PUSCH.
  unsigned tot_pusch_prbs_used;
  /// \brief Experienced MAC UL bit rate in kbps, considering the size of the allocated MAC UL PDUs for which the
  /// respective CRC was decoded.
  double ul_brate_kbps;
  /// Number of positive CRC PDU indications received.
  unsigned ul_nof_ok;
  /// Number of negative CRC PDU indications received.
  unsigned ul_nof_nok;
  /// Exact report-window counters (MAC TB bytes include padding, not application goodput).
  uint64_t ul_mac_delivered_bytes = 0;
  uint64_t ul_prb_symbols         = 0;
  uint64_t ul_retx_prb_symbols    = 0;
  unsigned ul_first_tx_ok         = 0;
  unsigned ul_first_tx_nok        = 0;
  unsigned ul_retx_ok             = 0;
  unsigned ul_retx_nok            = 0;
  unsigned ul_olla_eligible_ok    = 0;
  unsigned ul_olla_eligible_nok   = 0;
  unsigned ul_olla_skipped        = 0;
  /// \brief Volume and time of the data bursts of the UE in the report period, as per TS 28.552, Sections 5.1.1.3.1 and
  /// 5.1.1.3.3 (ThpVolDl, ThpTimeDl, ThpVolUl, ThpTimeUl).
  ///
  /// A burst starts with the first new transmission of UE data after the buffer of the UE was empty, and ends with the
  /// new transmission that empties it. The volume and the time exclude that last transmission: the time runs from the
  /// slot of the first transmission to the end of the slot of the last one that leaves data in the buffer. A burst
  /// that one transmission empties counts nothing. The DL volume is that of the DRBs scheduled; the UL volume, the
  /// TBS of the PUSCHs, whose buffer is the one that the UE reported in its last BSR minus the TBS scheduled since. A
  /// burst still running at the end of the report period counts its part so far.
  uint64_t                  dl_thp_volume_bits = 0;
  std::chrono::microseconds dl_thp_time{0};
  uint64_t                  ul_thp_volume_bits = 0;
  std::chrono::microseconds ul_thp_time{0};
  /// Last classified CRC state; absent until a matched feedback was observed.
  std::optional<ul_crc_link_adaptation_info> ul_link_adaptation;
  std::chrono::milliseconds                  report_period{0};
  /// Per-cell monotonic report ID, reset on host restart; consumers can detect gaps/duplicates.
  uint64_t report_sequence = 0;
  /// Sum of the last UL buffer status reports (BSRs) of all logical channel groups.
  unsigned bsr;
  /// Number of scheduling requests detected.
  unsigned sr_count;
  /// Sum of the last DL buffer occupancy reports of all logical channels.
  unsigned dl_bs;
  /// Invalid UCI reception metrics.
  /// @{
  unsigned nof_pucch_f0f1_invalid_harqs;
  unsigned nof_pucch_f2f3f4_invalid_harqs;
  unsigned nof_pucch_f2f3f4_invalid_csis;
  unsigned nof_pusch_invalid_harqs;
  unsigned nof_pusch_invalid_csis;
  /// @}
  /// Delay metrics.
  /// @{
  std::optional<float> avg_ce_delay_ms;
  std::optional<float> max_ce_delay_ms;
  std::optional<float> avg_crc_delay_ms;
  std::optional<float> max_crc_delay_ms;
  std::optional<float> avg_pusch_harq_delay_ms;
  std::optional<float> max_pusch_harq_delay_ms;
  std::optional<float> avg_pucch_harq_delay_ms;
  std::optional<float> max_pucch_harq_delay_ms;
  std::optional<float> avg_sr_to_pusch_delay_ms;
  std::optional<float> max_sr_to_pusch_delay_ms;
  std::optional<float> max_dl_lcid0_flush_delay_ms;
  std::optional<float> max_dl_lcid1_flush_delay_ms;
  /// @}
  std::optional<float>    last_dl_olla;
  std::optional<float>    last_ul_olla;
  std::optional<int>      last_phr;
  /// PH (dB, midpoint of the reported interval) of the PHRs received over the metrics report interval.
  sample_statistics<float> phr_stats;
  /// MCS of every DL codeword and UL PUSCH grant scheduled over the metrics report interval.
  sample_statistics<unsigned> dl_mcs_stats;
  sample_statistics<unsigned> ul_mcs_stats;
  /// SINR (dB) of every PUSCH CRC and PUCCH report over the metrics report interval.
  sample_statistics<float> pusch_snr_stats;
  sample_statistics<float> pucch_snr_stats;
  /// BLER of each 100 ms window with at least 5 transport blocks over the metrics report interval.
  sample_statistics<float> dl_window_bler_stats;
  sample_statistics<float> ul_window_bler_stats;
  std::optional<unsigned> max_pdsch_distance_ms;
  std::optional<unsigned> max_pusch_distance_ms;
  /// Time advance statistics in seconds.
  sample_statistics<float> ta_stats;
  sample_statistics<float> pusch_ta_stats;
  sample_statistics<float> pucch_ta_stats;
  sample_statistics<float> srs_ta_stats;
  /// CQI statistics over the metrics report interval.
  sample_statistics<unsigned> cqi_stats;
  /// DL RI statistics over the metrics report interval.
  sample_statistics<unsigned> dl_ri_stats;
  /// UL RI statistics over the metrics report interval.
  sample_statistics<unsigned> ul_ri_stats;
};

/// \brief Event that occurred in the cell of the scheduler.
struct scheduler_cell_event {
  enum class event_type { ue_add, ue_reconf, ue_rem };

  slot_point slot;
  rnti_t     rnti = rnti_t::INVALID_RNTI;
  event_type type;
};

inline const char* sched_event_to_string(scheduler_cell_event::event_type ev)
{
  static constexpr std::array<const char*, 3> names = {"ue_add", "ue_reconf", "ue_rem"};
  return names[std::min(static_cast<size_t>(ev), names.size() - 1)];
}

/// \brief Snapshot of the metrics for a cell and its UEs.
struct scheduler_cell_metrics {
  /// Latency histogram number of bins.
  static constexpr unsigned latency_hist_bins = 10;
  /// Distance between histogram bins.
  static constexpr unsigned nof_usec_per_bin = 50;

  /// Cell PCI for which the metrics are reported.
  pci_t pci;
  /// Slot at which the metrics started being tracked for this report.
  slot_point slot;
  /// Number of slots accounted for in this report.
  unsigned nof_slots = 0;
  /// Number of cell PRBs.
  unsigned nof_prbs = 0;
  /// Number of downlink slots.
  unsigned nof_dl_slots = 0;
  /// Number of uplink slots (only full uplink slots counted for now).
  unsigned nof_ul_slots = 0;
  /// Total number of PRACH preambles detected.
  unsigned total_prach_preambles = 0;
  /// Number of detected PRACH preambles for 2-step RACH (MsgA). Subset of \c total_prach_preambles.
  unsigned two_step_prachs_detected = 0;
  /// \brief Detected PRACH preambles by the range they belong to, as per TS 38.321, Section 5.1.2. Each is a subset of
  /// \c total_prach_preambles, and the two add up to it.
  ///
  /// The dedicated preambles are the contention-free ones. The randomly selected preambles, of 4-step and of 2-step RA,
  /// are all of group A, since the RACH configuration of the cell has no group B.
  unsigned nof_dedicated_preambles = 0;
  unsigned nof_group_a_preambles   = 0;
  /// DL HARQ-ACK reports of NACK or DTX for the first transmission of a transport block.
  unsigned nof_dl_initial_harq_nok = 0;
  /// DL HARQ-ACK reports of NACK or DTX for the last transmission that the HARQ process allows.
  unsigned nof_dl_last_harq_nok = 0;
  /// CRCs that failed for the last PUSCH transmission that the HARQ process allows.
  unsigned nof_ul_last_crc_nok = 0;
  /// Number of bins of \c phr_type1_histogram.
  static constexpr unsigned nof_phr_bins = 8;
  /// Lowest power headroom of \c phr_type1_histogram, in dB, as per TS 38.133, Table 10.1.17.1-1.
  static constexpr int phr_bins_start_db = -32;
  /// [Implementation-defined] Width of a bin of \c phr_type1_histogram, in dB.
  static constexpr int phr_bin_width_db = 9;
  /// \brief Type 1 power headroom reports of the UEs of the cell, by bin of the lowest power headroom of the reported
  /// level. Bin \c i holds [-32 + 9 i, -32 + 9 (i + 1)) dB; the last bin holds the rest up to 38 dB.
  std::array<unsigned, nof_phr_bins> phr_type1_histogram{};
  /// Number of bins of \c rar_ta_histogram.
  static constexpr unsigned nof_ta_bins = 16;
  /// [Implementation-defined] Width of a bin of \c rar_ta_histogram, in units of the Timing Advance Command.
  static constexpr unsigned ta_bin_width = 256;
  /// \brief Timing Advance Commands of the RARs of the cell, as per TS 38.321, Section 6.2.3, by bin of value. Bin \c i
  /// holds [256 i, 256 (i + 1)).
  std::array<unsigned, nof_ta_bins> rar_ta_histogram{};
  /// Counter of UE PDSCH grants (RARs, SIBs and Paging are not considered).
  unsigned dl_grants_count = 0;
  /// Counter of UE PUSCH grants.
  unsigned ul_grants_count = 0;
  /// Number of failed DL PDCCH allocation attempts (common and UE-dedicated SearchSpaces).
  unsigned failed_dl_pdcch = 0;
  /// Number of failed UL PDCCH allocation attempts (common and UE-dedicated SearchSpaces).
  unsigned failed_ul_pdcch = 0;
  /// Number of failed DL PDCCH allocation attempts in common SearchSpaces. Subset of \c failed_dl_pdcch.
  unsigned failed_common_dl_pdcch = 0;
  /// Number of failed UL PDCCH allocation attempts in common SearchSpaces. Subset of \c failed_ul_pdcch.
  unsigned failed_common_ul_pdcch = 0;
  /// Number of failed UCI allocation attempts.
  unsigned nof_failed_uci_allocs = 0;
  /// Number of fallback DL grants dropped because the common HARQ-ACK PUCCH collided on every candidate k1.
  unsigned failed_fallback_uci_allocs = 0;
  /// Number of MSG3s.
  unsigned nof_msg3_ok = 0;
  /// Number of MSG3 KOs.
  unsigned nof_msg3_nok = 0;
  /// Number of MSG3 KOs considered DTX, whose retransmissions were dropped.
  unsigned nof_msg3_dtx = 0;
  /// Number of ra-ContentionResolutionTimer expiries that occurred before the ConRes CE could be scheduled.
  unsigned nof_conres_timer_expired = 0;
  /// Number of ra-ContentionResolutionTimer expiries where the ConRes CE was scheduled but never positively ACKed.
  unsigned nof_conres_ce_never_acked = 0;
  /// Average PRACH delay in slots.
  std::optional<float> avg_prach_delay_slots;
  /// Number of failed PDSCH allocations due to late HARQs.
  unsigned nof_failed_pdsch_allocs_late_harqs = 0;
  /// Number of failed PUSCH allocations due to late HARQs.
  unsigned nof_failed_pusch_allocs_late_harqs = 0;
  /// Number of UE events not reported because the maximum number of events was reached.
  unsigned nof_filtered_events = 0;
  /// Average number of RBs used for PUCCH per UL slot.
  float pucch_tot_rb_usage_avg = 0.0f;

  unsigned                                nof_error_indications = 0;
  std::chrono::microseconds               average_decision_latency{0};
  std::chrono::microseconds               max_decision_latency{0};
  slot_point                              max_decision_latency_slot;
  std::array<unsigned, latency_hist_bins> latency_histogram{0};
  /// Average number of RBs used for PUSCH per slot index in the TDD pattern.
  std::vector<unsigned>             pusch_prbs_used_per_tdd_slot_idx;
  std::vector<unsigned>             pdsch_prbs_used_per_tdd_slot_idx;
  std::vector<scheduler_cell_event> events;
  std::vector<scheduler_ue_metrics> ue_metrics;
  /// Whether the per-UE metrics in this report should be consumed/printed by consumers.
  bool report_ue_metrics = true;
};

/// Scheduler metrics report for all active cells of the DU.
struct scheduler_metrics_report {
  std::vector<scheduler_cell_metrics> cells;
};

/// \brief Notifier interface used by scheduler to report metrics.
class scheduler_metrics_notifier
{
public:
  virtual ~scheduler_metrics_notifier() = default;

  /// \brief This method will be called periodically by the scheduler to report the latest UE metrics statistics.
  virtual void report_metrics(const scheduler_cell_metrics& report) = 0;
};

/// Interface used by the scheduler to determine whether a new metric report is required.
class scheduler_cell_metrics_notifier : public zero_copy_notifier<scheduler_cell_metrics>
{
public:
  /// Check whether a new metric report is required given the current slot.
  virtual bool is_sched_report_required(slot_point_extended sl_tx) const = 0;
};

} // namespace ocudu
