// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_kpm_l2_aggregator.h"
#include "e2sm_kpm_metric_defs.h"
#include "e2sm_kpm_slot_aggregator.h"
#include "e2sm_kpm_utils.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include "ocudu/e2/e2_du.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_kpm.h"
#include "ocudu/f1ap/du/f1ap_du.h"
#include <deque>
#include <map>
#include <numeric>

namespace ocudu {

class e2sm_kpm_du_meas_provider_impl : public e2sm_kpm_meas_provider, public e2_du_metrics_notifier
{
public:
  // constructor takes logger as argument
  e2sm_kpm_du_meas_provider_impl(odu::f1ap_ue_id_translator& f1ap_ue_id_translator);

  e2sm_kpm_du_meas_provider_impl(odu::f1ap_ue_id_translator& f1ap_ue_id_translator, int max_rlc_metrics_);

  /// Creates a provider that also serves the measurements of the slot sources that the aggregator has.
  e2sm_kpm_du_meas_provider_impl(odu::f1ap_ue_id_translator&               f1ap_ue_id_translator,
                                 std::unique_ptr<e2sm_kpm_slot_aggregator> slot_aggregator_);

  ~e2sm_kpm_du_meas_provider_impl() override;

  /// Stops offering the measurements computed from the RLC metrics, for a DU that does not report them.
  void remove_rlc_measurements();

  /// \brief Offers the PDCP measurements of the node and of its UEs from the PDCP seams of a co-located CU-UP.
  ///
  /// The source also states the 5QI and the S-NSSAI of each DRB (seam bearer.identity): with it the DRB measurements
  /// are offered with the labels sliceID and fiveQI, and the test conditions 5QI and S-NSSAI are evaluated.
  void add_pdcp_source(std::unique_ptr<e2sm_kpm_l2_aggregator> source);

  /// \brief Sets the PLMN identity, in BCD form, that every cell of the DU serves, or none for a DU whose cells serve
  /// different PLMNs.
  ///
  /// With a single PLMN, the label plmnID of a DRB measurement selects all of its DRBs or none.
  void set_plmn(std::optional<uint32_t> plmn_bcd);

  /// \brief Returns the labels, as bits of \c e2sm_kpm_label_enum, with which a measurement is admitted at a level.
  ///
  /// A label is admitted when each of its fields is one of these. noLabel goes alone.
  uint32_t supported_labels(const std::string& meas_name, e2sm_kpm_metric_level_enum level) const;

  /// Returns the state and the counters of the slot sources.
  kpm_slot_source_stats slot_source_stats() const noexcept;

  /// scheduler_ue_metrics_notifier functions.
  void report_metrics(const scheduler_cell_metrics& ue_metrics) override;
  void report_metrics(const rlc_metrics& metrics) override;

  /// Clear entries of the UEs that disconnected.
  void clear_rlc_metrics();

  /// e2sm_kpm_meas_provider functions.
  std::vector<std::string> get_supported_metric_names(e2sm_kpm_metric_level_enum level) override;

  bool is_cell_supported(const asn1::e2sm::cgi_c& cell_global_id) override;

  bool is_ue_supported(const asn1::e2sm::ue_id_c& ueid) override;

  bool is_test_cond_supported(const asn1::e2sm::test_cond_info_s& test_cond_info) override;

  bool is_metric_supported(const asn1::e2sm::meas_type_c&   meas_type,
                           const asn1::e2sm::meas_label_s&  label,
                           const e2sm_kpm_metric_level_enum level,
                           const bool&                      cell_scope) override;

  bool get_ues_matching_test_conditions(const asn1::e2sm::matching_cond_list_l& matching_cond_list,
                                        std::vector<asn1::e2sm::ue_id_c>&       ues) override;

  bool get_ues_matching_test_conditions(const asn1::e2sm::matching_ue_cond_per_sub_list_l& matching_ue_cond_list,
                                        std::vector<asn1::e2sm::ue_id_c>&                  ues) override;

  bool get_meas_data(const asn1::e2sm::meas_type_c&               meas_type,
                     const asn1::e2sm::label_info_list_l          label_info_list,
                     const std::vector<asn1::e2sm::ue_id_c>&      ues,
                     const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                     std::vector<asn1::e2sm::meas_record_item_c>& items) override;

  bool start_stream(uint64_t stream_id, e2sm_kpm_metric_level_enum level, span<const std::string> meas_names) override;

  bool start_stream(uint64_t                   stream_id,
                    e2sm_kpm_metric_level_enum level,
                    span<const std::string>    meas_names,
                    span<const uint32_t>       label_masks) override;

  void stop_stream(uint64_t stream_id) override;

  void begin_collection(uint64_t stream_id) override;

  void end_collection(uint64_t stream_id) override;

  const asn1::e2sm::bin_range_definition_s* get_bin_range_definition(const std::string& meas_name) override;

private:
  typedef bool(metric_meas_getter_func_t)(const asn1::e2sm::label_info_list_l          label_info_list,
                                          const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                          const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                          std::vector<asn1::e2sm::meas_record_item_c>& items);

  typedef metric_meas_getter_func_t(e2sm_kpm_du_meas_provider_impl::* metric_meas_getter_func_ptr);

  /// Whether a DRB of the UE reported RLC metrics.
  bool has_rlc_reports(uint32_t ue_index) const;
  /// Calls \c f with every RLC report of the DRBs of the UE, or of every UE when none is given.
  template <typename F>
  void for_each_rlc_report(std::optional<uint32_t> ue_index, const F& f) const
  {
    auto it = ue_index.has_value() ? drb_rlc_metrics.lower_bound(kpm_du_drb_key(static_cast<uint16_t>(*ue_index), 0))
                                   : drb_rlc_metrics.begin();
    for (; it != drb_rlc_metrics.end() and (not ue_index.has_value() or (it->first >> 8U) == *ue_index); ++it) {
      for (const rlc_metrics& report : it->second) {
        f(report);
      }
    }
  }

  struct e2sm_kpm_supported_metric_t {
    /// Labels admitted at every level of the measurement.
    uint32_t                    supported_labels;
    uint32_t                    supported_levels;
    bool                        cell_scope_supported;
    metric_meas_getter_func_ptr func;
    /// Labels admitted at the E2 node level and at the UE level besides \c supported_labels.
    uint32_t node_labels = 0;
    uint32_t ue_labels   = 0;
  };

  /// Adds labels to a measurement at a level, if the node offers it.
  void add_labels(const char* meas_name, uint32_t node_labels, uint32_t ue_labels);

  bool check_e2sm_kpm_metrics_definitions(span<const e2sm_kpm_metric_t> metrics_defs);

  /// Returns whether a UE satisfies a test condition, given the classes of the DRBs of the DU.
  bool ue_satisfies_test_cond(du_ue_index_t                       ue_index,
                              const asn1::e2sm::test_cond_info_s& test_cond_info,
                              const kpm_du_drb_classes&           drbs) const;

  /// Collects the UEs that satisfy a list of conditions.
  template <typename CondList, typename CondEvaluator>
  void collect_matching_ues(const CondList&                   cond_list,
                            const CondEvaluator&              satisfies,
                            std::vector<asn1::e2sm::ue_id_c>& ues) const;

  /// Slot source of a measurement.
  enum class slot_source { none, prb, tb };

  /// Volume and time of the data bursts of a UE, as per TS 28.552, Sections 5.1.1.3.1 and 5.1.1.3.3.
  struct ue_thp_counters {
    uint64_t dl_bits = 0;
    uint64_t dl_us   = 0;
    uint64_t ul_bits = 0;
    uint64_t ul_us   = 0;
  };

  /// Counts of the cell metrics of the scheduler, summed over the reports since the provider started.
  struct sched_counters {
    /// DL transport blocks with a negative or missing HARQ-ACK.
    uint64_t dl_nok = 0;
    /// UL transport blocks whose CRC failed, and those of them on their first transmission.
    uint64_t ul_nok         = 0;
    uint64_t ul_initial_nok = 0;
    /// DL HARQ-ACK reports of NACK or DTX for the first and for the last transmission of a transport block.
    uint64_t dl_initial_nok = 0;
    uint64_t dl_last_nok    = 0;
    /// CRC KOs of the last PUSCH transmission of a transport block.
    uint64_t ul_last_nok = 0;
    /// Detected PRACH preambles, dedicated and randomly selected of group A.
    uint64_t dedicated_preambles = 0;
    uint64_t group_a_preambles   = 0;
    /// Time that the reports span, in microseconds.
    uint64_t elapsed_us = 0;
    /// Type 1 power headroom reports and Timing Advance Commands of the RARs, by bin.
    std::array<uint64_t, scheduler_cell_metrics::nof_phr_bins> phr_bins{};
    std::array<uint64_t, scheduler_cell_metrics::nof_ta_bins>  ta_bins{};
    /// Data bursts of each UE, by DU UE index.
    std::map<du_ue_index_t, ue_thp_counters> ue_thp;
  };

  /// Stream that holds a slot source, the PDCP source or the counts of the scheduler metrics.
  struct slot_stream {
    bool holds_prb    = false;
    bool holds_tb     = false;
    bool holds_pdcp   = false;
    bool holds_slices = false;
    bool holds_sched  = false;
    /// Counters at the previous report of the stream, or at its start.
    kpm_slot_counters baseline;
    kpm_l2_snapshot   pdcp_baseline;
    sched_counters    sched_baseline;
  };

  /// PDCP measurement that the PDCP source fills.
  enum class pdcp_meas { sdu_delay_dl, sdu_volume_dl, sdu_volume_ul, drop_rate_dl, loss_rate_ul, sdu_delay_dl_dist };

  /// DRB measurement computed from the RLC metrics.
  enum class rlc_meas { volume_dl, volume_ul, drop_rate_dl, sdu_delay_dl, delay_ul };

  /// Returns whether the PDCP source fills a measurement.
  bool is_pdcp_measurement(const std::string& meas_name) const;

  /// \brief Appends the records of a PDCP measurement over the window of the stream collected.
  ///
  /// One record per label, for each UE in turn, or for the node.
  void push_pdcp(pdcp_meas                                    meas,
                 const asn1::e2sm::label_info_list_l&         labels,
                 const std::vector<asn1::e2sm::ue_id_c>&      ues,
                 std::vector<asn1::e2sm::meas_record_item_c>& items);

  /// \brief Appends the records of a DRB measurement of the RLC metrics with labels: one record per label, for each
  /// UE in turn, or for the node. Each label selects the DRBs of its 5QI and S-NSSAI.
  void push_rlc_labelled(rlc_meas                                     meas,
                         const asn1::e2sm::label_info_list_l&         labels,
                         const std::vector<asn1::e2sm::ue_id_c>&      ues,
                         std::vector<asn1::e2sm::meas_record_item_c>& items);

  /// Appends one record per label of the mean RBs per slot of the slices that each label selects.
  void push_prb_slices(bool                                         is_dl,
                       const asn1::e2sm::label_info_list_l&         labels,
                       const std::vector<asn1::e2sm::ue_id_c>&      ues,
                       std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// Returns the DU UE index of a UE of a report, or \c INVALID_DU_UE_INDEX.
  du_ue_index_t ue_index_of(const asn1::e2sm::ue_id_c& ue);

  /// Returns the slot source that fills a measurement at a level, if the node has it.
  slot_source slot_source_of(const std::string& meas_name, e2sm_kpm_metric_level_enum level) const;

  /// Returns the stream whose report is collected if it holds the slot source, or nullptr.
  const slot_stream* collected_slot_stream(slot_source source) const;

  /// Appends the usage of the window of the stream that is collected, in percent.
  void push_prb_usage(bool is_dl, std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// Appends one bin of the usage distribution of the window of the stream that is collected.
  void push_prb_usage_bin(bool                                         is_dl,
                          const asn1::e2sm::label_info_list_l&         label_info_list,
                          std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// Appends a transport block count of the window of the stream that is collected.
  void push_tb_count(uint64_t kpm_slot_source_stats::*            counter,
                     std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// Returns the counts of the scheduler metrics over the window of the stream that is collected, or the totals.
  sched_counters sched_window() const;

  /// Appends a count of the scheduler metrics over the window of the stream that is collected.
  void push_sched_count(uint64_t sched_counters::* counter, std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// \brief Appends a number of PRACH preambles per second over the window of the stream that is collected.
  ///
  /// \c counter nullptr is the preambles of group B, which the cells do not configure.
  void push_preamble_rate(uint64_t sched_counters::* counter, std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// \brief Appends the average UE throughput of TS 28.552, Sections 5.1.1.3.1 and 5.1.1.3.3, over the window of the
  /// stream that is collected: one record per label, for each UE in turn, or for the node.
  ///
  /// The volume of the data bursts of the UEs that a label selects over their time, in kbit/s.
  void push_ue_thp(bool                                         is_dl,
                   const asn1::e2sm::label_info_list_l&         labels,
                   const std::vector<asn1::e2sm::ue_id_c>&      ues,
                   std::vector<asn1::e2sm::meas_record_item_c>& items);

  /// Appends one record per label of a histogram of the scheduler metrics, each label naming one bin.
  template <size_t N>
  void push_sched_bins(std::array<uint64_t, N> sched_counters::*    bins,
                       const asn1::e2sm::label_info_list_l&         label_info_list,
                       std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// Appends the largest number of RBs used by UE data in a slot of the window of the stream that is collected.
  void push_peak_prbs(bool is_dl, std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  /// Appends the mean of the layers per RB, or of the largest layers per slot, of the window that is collected.
  void push_layers(bool is_dl, bool per_rb, std::vector<asn1::e2sm::meas_record_item_c>& items) const;

  // Helper functions.
  double bytes_to_kbits(double value);
  /// The last scheduler metrics of a UE of the DU, or nullptr if the DU has no UE of that identity.
  const scheduler_ue_metrics* find_ue_metrics(const asn1::e2sm::ue_id_c& ue);
  bool                        handle_no_meas_data_available(const std::vector<asn1::e2sm::ue_id_c>&        ues,
                                                            std::vector<asn1::e2sm::meas_record_item_c>&   items,
                                                            asn1::e2sm::meas_record_item_c::types::options value_type);

  // Measurement getter functions.
  metric_meas_getter_func_t get_prb_avail_dl;
  metric_meas_getter_func_t get_prb_avail_ul;
  metric_meas_getter_func_t get_prb_used_dl;
  metric_meas_getter_func_t get_prb_used_ul;
  metric_meas_getter_func_t get_prb_use_perc_dl;
  metric_meas_getter_func_t get_prb_use_perc_ul;
  metric_meas_getter_func_t get_delay_ul;
  metric_meas_getter_func_t get_drb_rlc_packet_drop_rate_dl;
  metric_meas_getter_func_t get_drb_rlc_sdu_transmitted_volume_dl;
  metric_meas_getter_func_t get_drb_rlc_sdu_transmitted_volume_ul;
  metric_meas_getter_func_t get_drb_dl_mean_throughput;
  metric_meas_getter_func_t get_drb_ul_mean_throughput;
  metric_meas_getter_func_t get_drb_dl_rlc_sdu_latency;
  metric_meas_getter_func_t get_drb_ul_rlc_sdu_latency;
  metric_meas_getter_func_t get_prb_usage_dist_dl;
  metric_meas_getter_func_t get_prb_usage_dist_ul;
  metric_meas_getter_func_t get_tb_initial_dl;
  metric_meas_getter_func_t get_tb_total_dl;
  metric_meas_getter_func_t get_tb_initial_ul;
  metric_meas_getter_func_t get_tb_total_ul;
  metric_meas_getter_func_t get_tb_err_total_dl;
  metric_meas_getter_func_t get_tb_err_initial_ul;
  metric_meas_getter_func_t get_tb_err_total_ul;
  metric_meas_getter_func_t get_max_prb_used_dl;
  metric_meas_getter_func_t get_max_prb_used_ul;
  metric_meas_getter_func_t get_average_layers_dl;
  metric_meas_getter_func_t get_average_layers_ul;
  metric_meas_getter_func_t get_max_layer_dl;
  metric_meas_getter_func_t get_max_layer_ul;
  metric_meas_getter_func_t get_pdcp_sdu_delay_dl;
  metric_meas_getter_func_t get_pdcp_sdu_volume_dl;
  metric_meas_getter_func_t get_pdcp_sdu_volume_ul;
  metric_meas_getter_func_t get_pdcp_packet_drop_rate_dl;
  metric_meas_getter_func_t get_packet_loss_rate_ul;
  metric_meas_getter_func_t get_pdcp_sdu_delay_dl_dist;
  metric_meas_getter_func_t get_preambles_dedicated;
  metric_meas_getter_func_t get_preambles_group_a;
  metric_meas_getter_func_t get_preambles_group_b;
  metric_meas_getter_func_t get_tb_err_initial_dl;
  metric_meas_getter_func_t get_tb_err_residual_dl;
  metric_meas_getter_func_t get_tb_err_residual_ul;
  metric_meas_getter_func_t get_phr_type1_dist;
  metric_meas_getter_func_t get_ta_dist;

  ocudulog::basic_logger&                            logger;
  odu::f1ap_ue_id_translator&                        f1ap_ue_id_provider;
  unsigned                                           nof_cell_prbs = 0;
  unsigned                                           nof_dl_slots  = 0;
  unsigned                                           nof_ul_slots  = 0;
  std::vector<scheduler_ue_metrics>                  last_ue_metrics;
  std::chrono::system_clock::time_point              last_rlc_metrics_clear_time = std::chrono::system_clock::now();
  size_t                                             max_rlc_metrics             = 1;
  std::map<std::string, e2sm_kpm_supported_metric_t> supported_metrics;
  /// Slot sources of the node, or nullptr.
  std::unique_ptr<e2sm_kpm_slot_aggregator> slot_aggregator;
  /// Bins of the distributions of the PRB usage.
  asn1::e2sm::bin_range_definition_s prb_usage_bins;
  /// Streams that hold a slot source, by identifier.
  std::map<uint64_t, slot_stream> slot_streams;
  /// Stream whose report is collected, and the counters of that report.
  std::optional<uint64_t> collected_stream;
  kpm_slot_counters       collected_counters;
  /// Counts of the scheduler metrics since the provider started, and their value for the report collected.
  sched_counters sched_totals;
  sched_counters collected_sched;
  /// Bins of the distributions of the power headroom and of the Timing Advance.
  asn1::e2sm::bin_range_definition_s phr_bins;
  asn1::e2sm::bin_range_definition_s ta_bins;
  /// PDCP source of a DU that runs with its CU-UP, or nullptr, and its counters for the report collected.
  std::unique_ptr<e2sm_kpm_l2_aggregator> pdcp_source;
  kpm_l2_snapshot                         collected_pdcp;
  /// Bins of the distribution of the PDCP SDU delay.
  asn1::e2sm::bin_range_definition_s pdcp_delay_bins;
  /// PLMN that every cell of the DU serves, in BCD form.
  std::optional<uint32_t> plmn_bcd;
  /// Last RLC metrics of each DRB, by <tt>(DU UE index << 8) | DRB ID</tt>. The measurements of a UE add up those of
  /// its DRBs: a window per UE would let the report of one DRB replace that of another.
  std::map<uint32_t, std::deque<rlc_metrics>> drb_rlc_metrics;
};

} // namespace ocudu
