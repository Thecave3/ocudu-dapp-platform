// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_kpm_metric_defs.h"
#include "e2sm_kpm_utils.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include "ocudu/cu_cp/cu_cp_metrics_notifier.h"
#include "ocudu/e2/e2_cu.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_kpm.h"
#include "ocudu/f1u/cu_up/f1u_bearer.h"
#include "ocudu/pdcp/pdcp_entity.h"
#include <array>
#include <deque>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>

namespace ocudu {

/// Cumulative counters of the CU-CP that E2SM-KPM measurements report over the period of a report.
enum class kpm_cu_cp_counter : unsigned {
  rrc_conn_estab_att,
  rrc_conn_estab_succ,
  rrc_conn_estab_fail,
  rrc_conn_estab_fail_network_reject,
  uecntx_conn_estab_att,
  uecntx_conn_estab_succ,
  rrc_reestab_att,
  rrc_reestab_succ_with_ue_context,
  rrc_reestab_succ_without_ue_context,
  rrc_reestab_fallback_to_setup_att,
  rrc_resume_att,
  rrc_resume_succ,
  rrc_resume_succ_by_fallback,
  rrc_resume_followed_by_network_release,
  rrc_resume_followed_by_suspension,
  rrc_resume_fallback_to_setup_att,
  pdu_session_setup_req,
  pdu_session_setup_succ,
  pdu_session_setup_fail,
  paging_cn_received,
  paging_cn_discarded,
  ho_prep_inter_req,
  ho_prep_inter_succ,
  ho_res_allo_inter_req,
  ho_res_allo_inter_succ,
  ho_exe_inter_req,
  ho_exe_inter_succ,
  ho_exe_intra_req,
  ho_exe_intra_succ,
  ho_prep_intra_req,
  ho_prep_intra_succ,
  cho_config_inter_ues,
  cho_config_intra_ues,
  cho_exe_intra_succ,
  ho_prep_inter_fail,
  ho_res_allo_inter_fail,
  ho_exe_intra_freq_req,
  ho_exe_intra_freq_succ,
  ho_exe_inter_freq_req,
  ho_exe_inter_freq_succ,
  uecntx_rel_req,
  uecntx_rel_cmd,
  /// First of the bins of the SS-RSRQ of the serving cells of the measurement reports, then of the SS-SINR.
  mr_ss_rsrq_bins,
  mr_ss_sinr_bins = mr_ss_rsrq_bins + mobility_management_metrics::nof_meas_report_bins,
  count           = mr_ss_sinr_bins + mobility_management_metrics::nof_meas_report_bins
};

/// Number of counters of \c kpm_cu_cp_counter.
constexpr size_t nof_kpm_cu_cp_counters = static_cast<size_t>(kpm_cu_cp_counter::count);

/// Values of the counters of \c kpm_cu_cp_counter, with the PDU session counters per S-NSSAI.
struct kpm_cu_cp_counters {
  std::array<uint64_t, nof_kpm_cu_cp_counters> values{};
  /// Requested, successful and failed PDU session setups per S-NSSAI.
  std::map<s_nssai_t, std::array<uint64_t, 3>> pdu_sessions;

  uint64_t& operator[](kpm_cu_cp_counter c) { return values[static_cast<size_t>(c)]; }
  uint64_t  operator[](kpm_cu_cp_counter c) const { return values[static_cast<size_t>(c)]; }
};

class e2sm_kpm_cu_meas_provider_impl : public e2sm_kpm_meas_provider, public e2_cu_metrics_notifier
{
public:
  // constructor takes logger as argument
  e2sm_kpm_cu_meas_provider_impl();

  ~e2sm_kpm_cu_meas_provider_impl() = default;

  void report_metrics(const pdcp_metrics_container& metrics) override;

  void report_metrics(const ocuup::f1u_metrics_container& metrics) override;

  void report_metrics(const cu_cp_metrics_report& metrics) override;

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

  using e2sm_kpm_meas_provider::start_stream;
  bool start_stream(uint64_t stream_id, e2sm_kpm_metric_level_enum level, span<const std::string> meas_names) override;
  void stop_stream(uint64_t stream_id) override;
  void begin_collection(uint64_t stream_id) override;
  void end_collection(uint64_t stream_id) override;

  const asn1::e2sm::bin_range_definition_s* get_bin_range_definition(const std::string& meas_name) override;

  /// Returns the cumulative counters of the CU-CP since the provider started, summed over the DUs and the AMFs.
  const kpm_cu_cp_counters& cu_cp_totals() const { return totals; }

protected:
  typedef bool(metric_meas_getter_func_t)(const asn1::e2sm::label_info_list_l          label_info_list,
                                          const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                          const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                          std::vector<asn1::e2sm::meas_record_item_c>& items);

  typedef metric_meas_getter_func_t(e2sm_kpm_cu_meas_provider_impl::* metric_meas_getter_func_ptr);

  struct e2sm_kpm_supported_metric_t {
    uint32_t                    supported_labels;
    uint32_t                    supported_levels;
    bool                        cell_scope_supported;
    metric_meas_getter_func_ptr func;
  };

  bool check_e2sm_kpm_metrics_definitions(span<const e2sm_kpm_metric_t> metrics_defs);

  // Helper functions.
  float bytes_to_kbits(float value);

  bool handle_no_meas_data_available(const std::vector<asn1::e2sm::ue_id_c>&        ues,
                                     std::vector<asn1::e2sm::meas_record_item_c>&   items,
                                     asn1::e2sm::meas_record_item_c::types::options value_type);

  // Measurement getter functions.
  metric_meas_getter_func_t get_pdcp_reordering_delay_ul;
  metric_meas_getter_func_t get_packet_success_rate_ul_gnb_uu;
  metric_meas_getter_func_t get_rrc_conn_mean;
  metric_meas_getter_func_t get_rrc_conn_max;
  metric_meas_getter_func_t get_rrc_inactive_conn_mean;
  metric_meas_getter_func_t get_rrc_inactive_conn_max;

  /// Adds a cumulative counter of the CU-CP as a measurement of the E2 node level.
  void add_counter(const char* meas_name, kpm_cu_cp_counter counter, uint32_t labels = NO_LABEL);

  /// \brief Adds a distribution of the CU-CP as a measurement of the E2 node level, one record per label distBinX.
  ///
  /// \c first_bin is the counter of the first bin; the counters of the other bins follow it.
  void add_distribution(const char* meas_name, kpm_cu_cp_counter first_bin);

  /// Appends the value of a counter over the window of the report collected, one record per label.
  bool get_counter(kpm_cu_cp_counter                            counter,
                   const asn1::e2sm::label_info_list_l&         label_info_list,
                   const std::vector<asn1::e2sm::ue_id_c>&      ues,
                   std::vector<asn1::e2sm::meas_record_item_c>& items);

  /// Appends the bins of a distribution over the window of the report collected, one record per label distBinX.
  bool get_distribution(kpm_cu_cp_counter                            first_bin,
                        const asn1::e2sm::label_info_list_l&         label_info_list,
                        const std::vector<asn1::e2sm::ue_id_c>&      ues,
                        std::vector<asn1::e2sm::meas_record_item_c>& items);

  /// \brief Appends a number of RRC connections of the last metrics report, one record per label.
  ///
  /// A label plmnID selects the DUs whose cells all serve the PLMN.
  bool get_connections(unsigned (*value)(const rrc_du_metrics&),
                       bool                                         maximum,
                       bool                                         real,
                       const asn1::e2sm::label_info_list_l&         label_info_list,
                       const std::vector<asn1::e2sm::ue_id_c>&      ues,
                       std::vector<asn1::e2sm::meas_record_item_c>& items);

  /// Adds the increments of the counters of a metrics report of the CU-CP to the totals.
  void accumulate(const cu_cp_metrics_report& metrics);

  ocudulog::basic_logger& logger;

  std::map<std::string, e2sm_kpm_supported_metric_t> supported_metrics;
  /// Distributions of \c counter_metrics, whose counter is the one of their first bin.
  std::set<std::string> distributions;
  /// Bins of the distributions of the measurement reports, in reported values.
  asn1::e2sm::bin_range_definition_s meas_report_bins;
  /// Counter of each measurement of \c supported_metrics that a cumulative counter of the CU-CP fills.
  std::map<std::string, kpm_cu_cp_counter> counter_metrics;
  std::optional<cu_cp_metrics_report>      cu_cp_metrics;

  /// Report stream of the KPM function core: the totals at its previous report, and the window being collected.
  struct counter_stream {
    kpm_cu_cp_counters baseline;
    kpm_cu_cp_counters collecting_totals;
    kpm_cu_cp_counters window;
  };
  /// Cumulative counters of the CU-CP since the provider started.
  kpm_cu_cp_counters totals;
  /// Last values of the counters of each DU and AMF of the metrics reports, by identifier and occurrence.
  std::map<std::pair<uint64_t, unsigned>, kpm_cu_cp_counters>    last_du_values;
  std::map<std::pair<std::string, unsigned>, kpm_cu_cp_counters> last_amf_values;
  kpm_cu_cp_counters                                             last_mobility_values;
  std::map<uint64_t, counter_stream>                             streams;
  /// Stream whose report is collected, if any.
  std::optional<uint64_t> collected_stream;

  std::map<uint32_t, std::deque<pdcp_metrics_container>>       ue_aggr_pdcp_metrics;
  std::map<uint32_t, std::deque<ocuup::f1u_metrics_container>> ue_aggr_f1u_metrics;
  const uint32_t                                               max_pdcp_metrics = 10;
  const uint32_t                                               max_f1u_metrics  = 10;
};

class e2sm_kpm_cu_cp_meas_provider_impl : public e2sm_kpm_cu_meas_provider_impl
{
public:
  e2sm_kpm_cu_cp_meas_provider_impl();
};

class e2sm_kpm_cu_up_meas_provider_impl : public e2sm_kpm_cu_meas_provider_impl
{
public:
  e2sm_kpm_cu_up_meas_provider_impl();
};

} // namespace ocudu
