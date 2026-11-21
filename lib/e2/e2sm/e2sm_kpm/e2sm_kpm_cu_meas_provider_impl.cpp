// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_kpm_cu_meas_provider_impl.h"
#include "ocudu/adt/format.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

e2sm_kpm_cu_meas_provider_impl::e2sm_kpm_cu_meas_provider_impl() : logger(ocudulog::fetch_basic_logger("E2SM-KPM")) {}

e2sm_kpm_cu_cp_meas_provider_impl::e2sm_kpm_cu_cp_meas_provider_impl() : e2sm_kpm_cu_meas_provider_impl()
{
  using c = kpm_cu_cp_counter;
  // TS 28.552, Section 5.1.1.15: RRC connection establishment. The failures are the sum over the causes.
  add_counter("RRC.ConnEstabAtt", c::rrc_conn_estab_att);
  add_counter("RRC.ConnEstabSucc", c::rrc_conn_estab_succ);
  add_counter("RRC.ConnEstabFailCause", c::rrc_conn_estab_fail);
  add_counter("RRC.ConnEstabFailCause.NetworkReject", c::rrc_conn_estab_fail_network_reject);
  // Section 5.1.1.16: UE-associated logical NG-connection establishment.
  add_counter("UECNTX.ConnEstabAtt", c::uecntx_conn_estab_att);
  add_counter("UECNTX.ConnEstabSucc", c::uecntx_conn_estab_succ);
  // Section 5.1.1.17: RRC connection re-establishment.
  add_counter("RRC.ReEstabAtt", c::rrc_reestab_att);
  add_counter("RRC.ReEstabSuccWithUeContext", c::rrc_reestab_succ_with_ue_context);
  add_counter("RRC.ReEstabSuccWithoutUeContext", c::rrc_reestab_succ_without_ue_context);
  add_counter("RRC.ReEstabFallbackToSetupAtt", c::rrc_reestab_fallback_to_setup_att);
  // Section 5.1.1.18: RRC connection resume, summed over the causes.
  add_counter("RRC.ResumeAtt", c::rrc_resume_att);
  add_counter("RRC.ResumeSucc", c::rrc_resume_succ);
  add_counter("RRC.ResumeSuccByFallback", c::rrc_resume_succ_by_fallback);
  add_counter("RRC.ResumeFollowedbyNetworkRelease", c::rrc_resume_followed_by_network_release);
  add_counter("RRC.ResumeFollowedbySuspension", c::rrc_resume_followed_by_suspension);
  add_counter("RRC.ResumeFallbackToSetupAtt", c::rrc_resume_fallback_to_setup_att);
  // Section 5.1.1.5: PDU sessions, per S-NSSAI with the label sliceID. The failures are the sum over the causes.
  add_counter("SM.PDUSessionSetupReq", c::pdu_session_setup_req, SLICE_ID_LABEL);
  add_counter("SM.PDUSessionSetupSucc", c::pdu_session_setup_succ, SLICE_ID_LABEL);
  add_counter("SM.PDUSessionSetupFail", c::pdu_session_setup_fail);
  // Section 5.1.1.27: paging records of the CN that the CU-CP received and discarded.
  add_counter("PAG.ReceivedNbrCnInitiated", c::paging_cn_received);
  add_counter("PAG.DiscardedNbrCnInitiated", c::paging_cn_discarded);
  // Section 5.1.1.6.1: inter-gNB handovers.
  add_counter("MM.HoPrepInterReq", c::ho_prep_inter_req);
  add_counter("MM.HoPrepInterSucc", c::ho_prep_inter_succ);
  add_counter("MM.HoResAlloInterReq", c::ho_res_allo_inter_req);
  add_counter("MM.HoResAlloInterSucc", c::ho_res_allo_inter_succ);
  add_counter("MM.HoExeInterReq", c::ho_exe_inter_req);
  add_counter("MM.HoExeInterSucc", c::ho_exe_inter_succ);
  // Section 5.1.1.6.2: intra-gNB handovers.
  add_counter("MM.HoExeIntraReq", c::ho_exe_intra_req);
  add_counter("MM.HoExeIntraSucc", c::ho_exe_intra_succ);
  // Section 5.1.3.7.1: intra-gNB handover preparations in a split gNB.
  add_counter("MM.HoPrepIntraReq", c::ho_prep_intra_req);
  add_counter("MM.HoPrepIntraSucc", c::ho_prep_intra_succ);
  // Sections 5.1.1.6.6 and 5.1.1.6.7: UEs configured with a conditional handover, and intra-gNB executions.
  add_counter("MM.ConfigInterReqChoUes", c::cho_config_inter_ues);
  add_counter("MM.ConfigIntraReqChoUes", c::cho_config_intra_ues);
  add_counter("MM.ChoExeIntraSucc", c::cho_exe_intra_succ);
  // Section 5.1.1.6.1: failed inter-gNB handover preparations and resource allocations, summed over the causes.
  add_counter("MM.HoPrepInterFail", c::ho_prep_inter_fail);
  add_counter("MM.HoResAlloInterFail", c::ho_res_allo_inter_fail);
  // Section 5.1.1.6.5: handover executions by frequency of the source and target cells.
  add_counter("MM.HoExeIntraFreqReq", c::ho_exe_intra_freq_req);
  add_counter("MM.HoExeIntraFreqSucc", c::ho_exe_intra_freq_succ);
  add_counter("MM.HoExeInterFreqReq", c::ho_exe_inter_freq_req);
  add_counter("MM.HoExeInterFreqSucc", c::ho_exe_inter_freq_succ);
  // Section 5.1.3.5: UE context releases requested by the DUs and commanded by the CU-CP, summed over the causes.
  add_counter("UECNTX.RelReq", c::uecntx_rel_req);
  add_counter("UECNTX.RelCmd", c::uecntx_rel_cmd);
  // Sections 5.1.1.31.1 and 5.1.1.32.1: SS-RSRQ and SS-SINR of the serving cells in the measurement reports.
  add_distribution("MR.NRScSSRSRQ", c::mr_ss_rsrq_bins);
  add_distribution("MR.NRScSSSINR", c::mr_ss_sinr_bins);
  for (unsigned bin = 0; bin != mobility_management_metrics::nof_meas_report_bins; ++bin) {
    bin_range_item_s item;
    item.bin_idx                     = bin + 1;
    item.start_value.set_value_int() = bin * mobility_management_metrics::meas_report_bin_width;
    item.end_value.set_value_int()   = (bin + 1) * mobility_management_metrics::meas_report_bin_width;
    meas_report_bins.bin_range_list_x.push_back(item);
  }

  // Section 5.1.1.4: numbers of RRC connections, over the metrics period of the CU-CP.
  supported_metrics.emplace("RRC.ConnMean",
                            e2sm_kpm_supported_metric_t{NO_LABEL | PLMN_ID_LABEL,
                                                        E2_NODE_LEVEL,
                                                        false,
                                                        &e2sm_kpm_cu_cp_meas_provider_impl::get_rrc_conn_mean});
  supported_metrics.emplace("RRC.ConnMax",
                            e2sm_kpm_supported_metric_t{NO_LABEL | PLMN_ID_LABEL,
                                                        E2_NODE_LEVEL,
                                                        false,
                                                        &e2sm_kpm_cu_cp_meas_provider_impl::get_rrc_conn_max});
  supported_metrics.emplace(
      "RRC.InactiveConnMean",
      e2sm_kpm_supported_metric_t{NO_LABEL | PLMN_ID_LABEL,
                                  E2_NODE_LEVEL,
                                  false,
                                  &e2sm_kpm_cu_cp_meas_provider_impl::get_rrc_inactive_conn_mean});
  supported_metrics.emplace(
      "RRC.InactiveConnMax",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL, false, &e2sm_kpm_cu_cp_meas_provider_impl::get_rrc_inactive_conn_max});
}

void e2sm_kpm_cu_meas_provider_impl::add_counter(const char* meas_name, kpm_cu_cp_counter counter, uint32_t labels)
{
  // The getter of a counter is selected by its name in get_meas_data().
  supported_metrics.emplace(meas_name, e2sm_kpm_supported_metric_t{NO_LABEL | labels, E2_NODE_LEVEL, false, nullptr});
  counter_metrics.emplace(meas_name, counter);
}

void e2sm_kpm_cu_meas_provider_impl::add_distribution(const char* meas_name, kpm_cu_cp_counter first_bin)
{
  supported_metrics.emplace(meas_name, e2sm_kpm_supported_metric_t{DIST_BIN_X_LABEL, E2_NODE_LEVEL, false, nullptr});
  counter_metrics.emplace(meas_name, first_bin);
  distributions.insert(meas_name);
}

const asn1::e2sm::bin_range_definition_s*
e2sm_kpm_cu_meas_provider_impl::get_bin_range_definition(const std::string& meas_name)
{
  return distributions.count(meas_name) != 0 ? &meas_report_bins : nullptr;
}

bool e2sm_kpm_cu_meas_provider_impl::check_e2sm_kpm_metrics_definitions(span<const e2sm_kpm_metric_t> metric_defs)
{
  std::string metric_name;
  auto        name_matches = [&metric_name](const e2sm_kpm_metric_t& x) {
    return (x.name == metric_name.c_str() or x.name == metric_name);
  };

  for (auto& supported_metric : supported_metrics) {
    metric_name = supported_metric.first;
    auto it     = std::find_if(metric_defs.begin(), metric_defs.end(), name_matches);
    if (it == metric_defs.end()) {
      continue;
    }

    if (supported_metric.second.supported_labels & ~(it->optional_labels | e2sm_kpm_label_enum::NO_LABEL)) {
      logger.debug("Wrong definition of the supported metric: \"{}\", labels cannot be supported.", metric_name);
    }

    if (supported_metric.second.supported_levels & ~it->optional_levels) {
      logger.debug("Wrong definition of the supported metric: \"{}\", level cannot be supported.", metric_name);
    }

    if (is_cell_id_required(*it) and not supported_metric.second.cell_scope_supported) {
      logger.debug("Wrong definition of the supported metric: \"{}\", cell scope has to be supported.",
                   metric_name.c_str());
    }
  }
  return true;
}

std::vector<std::string> e2sm_kpm_cu_meas_provider_impl::get_supported_metric_names(e2sm_kpm_metric_level_enum level)
{
  std::vector<std::string> metrics;
  for (auto& m : supported_metrics) {
    if ((level & E2_NODE_LEVEL) and (m.second.supported_levels & E2_NODE_LEVEL)) {
      metrics.push_back(m.first);
    } else if ((level & UE_LEVEL) and (m.second.supported_levels & UE_LEVEL)) {
      metrics.push_back(m.first);
    }
  }
  return metrics;
}

bool e2sm_kpm_cu_meas_provider_impl::is_cell_supported(const asn1::e2sm::cgi_c& cell_global_id)
{
  // TODO: check if CELL is supported
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::is_ue_supported(const asn1::e2sm::ue_id_c& ueid)
{
  // TODO: check if UE is supported
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::is_test_cond_supported(const asn1::e2sm::test_cond_info_s& test_cond_info)
{
  // The CU providers hold no UE-level value to test a condition against.
  return false;
}

bool e2sm_kpm_cu_meas_provider_impl::is_metric_supported(const asn1::e2sm::meas_type_c&   meas_type,
                                                         const asn1::e2sm::meas_label_s&  label,
                                                         const e2sm_kpm_metric_level_enum level,
                                                         const bool&                      cell_scope)
{
  if (meas_type.type() != meas_type_c::types::meas_name) {
    logger.debug("Only measurement names are supported.");
    return false;
  }
  // A measurement is admitted only at a level that the node advertises it at: elsewhere it would yield no record.
  const auto it = supported_metrics.find(meas_type.meas_name().to_string());
  if (it == supported_metrics.end()) {
    logger.debug("Measurement {} is not offered by the node.", meas_type.meas_name().to_string());
    return false;
  }
  if ((it->second.supported_levels & level) == 0) {
    logger.debug("Measurement {} is not offered at the level of the action.", it->first);
    return false;
  }
  // A label is admitted when each of its fields is one that the node serves for the measurement; noLabel stands alone.
  const uint32_t mask = kpm_label_mask(label);
  if (mask == 0 or (mask & ~it->second.supported_labels) != 0 or ((mask & NO_LABEL) != 0 and mask != NO_LABEL)) {
    logger.debug("Measurement {} is not offered with the label of the action.", it->first);
    return false;
  }
  const std::optional<kpm_label_filter> filter = kpm_make_label_filter(label);
  if (not filter.has_value()) {
    logger.debug("Measurement {} is not offered: the label of the action holds an invalid value.", it->first);
    return false;
  }
  // A distribution is reported one bin per label: the label names a bin that the node counts.
  if (distributions.count(it->first) != 0 and
      (not filter->dist_bin_x.has_value() or *filter->dist_bin_x < 1 or
       *filter->dist_bin_x > mobility_management_metrics::nof_meas_report_bins)) {
    logger.debug("Measurement {} is not offered: the label of the action names no bin of the node.", it->first);
    return false;
  }
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::get_ues_matching_test_conditions(
    const asn1::e2sm::matching_cond_list_l& matching_cond_list,
    std::vector<asn1::e2sm::ue_id_c>&       ues)
{
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::get_ues_matching_test_conditions(
    const asn1::e2sm::matching_ue_cond_per_sub_list_l& matching_ue_cond_list,
    std::vector<asn1::e2sm::ue_id_c>&                  ues)
{
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::get_meas_data(const asn1::e2sm::meas_type_c&               meas_type,
                                                   const asn1::e2sm::label_info_list_l          label_info_list,
                                                   const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                   const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                   std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  metric_meas_getter_func_ptr metric_meas_getter_func;
  auto                        it = supported_metrics.find(meas_type.meas_name().to_string().c_str());
  if (it == supported_metrics.end()) {
    logger.debug("Metric {} not supported.", meas_type.meas_name().to_string());
    return false;
  }
  if (const auto counter = counter_metrics.find(it->first); counter != counter_metrics.end()) {
    if (distributions.count(it->first) != 0) {
      return get_distribution(counter->second, label_info_list, ues, items);
    }
    return get_counter(counter->second, label_info_list, ues, items);
  }
  metric_meas_getter_func = it->second.func;
  ocudu_assert(metric_meas_getter_func != nullptr, "Metric getter function cannot be empty.");
  return (this->*metric_meas_getter_func)(label_info_list, ues, cell_global_id, items);
}

bool e2sm_kpm_cu_meas_provider_impl::handle_no_meas_data_available(
    const std::vector<asn1::e2sm::ue_id_c>&        ues,
    std::vector<asn1::e2sm::meas_record_item_c>&   items,
    asn1::e2sm::meas_record_item_c::types::options value_type)
{
  if (ues.empty()) {
    // Fill with zero if E2 Node Measurement (Report Style 1)
    meas_record_item_c meas_record_item;
    if (value_type == asn1::e2sm::meas_record_item_c::types::options::integer) {
      meas_record_item.set_integer() = 0;
    } else if (value_type == asn1::e2sm::meas_record_item_c::types::options::real) {
      meas_record_item.set_real();
      meas_record_item.real().value = 0;
    } else if (value_type == asn1::e2sm::meas_record_item_c::types::options::not_satisfied) {
      meas_record_item.set_not_satisfied();
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    return true;
  }
  return false;
}

float e2sm_kpm_cu_meas_provider_impl::bytes_to_kbits(float value)
{
  constexpr unsigned nof_bits_per_byte = 8;
  return (nof_bits_per_byte * value / 1e3);
}

void e2sm_kpm_cu_meas_provider_impl::report_metrics(const pdcp_metrics_container& metrics)
{
  ue_aggr_pdcp_metrics[metrics.ue_index].push_back(metrics);
  if (ue_aggr_pdcp_metrics[metrics.ue_index].size() > max_pdcp_metrics) {
    ue_aggr_pdcp_metrics[metrics.ue_index].pop_front();
  }
}

void e2sm_kpm_cu_meas_provider_impl::report_metrics(const ocuup::f1u_metrics_container& metrics)
{
  ue_aggr_f1u_metrics[metrics.ue_index].push_back(metrics);
  if (ue_aggr_f1u_metrics[metrics.ue_index].size() > max_f1u_metrics) {
    ue_aggr_f1u_metrics[metrics.ue_index].pop_front();
  }
}

void e2sm_kpm_cu_meas_provider_impl::report_metrics(const cu_cp_metrics_report& metrics)
{
  cu_cp_metrics = metrics;
  accumulate(metrics);
}

namespace {

/// Returns the sum of the counts of a counter with causes.
template <typename Counter>
uint64_t sum_of(const Counter& counter)
{
  return std::accumulate(counter.begin(), counter.end(), uint64_t{0});
}

/// Returns the increment of a counter between two reports. A counter that went down was restarted: its value counts.
uint64_t increment(uint64_t now, uint64_t before)
{
  return now >= before ? now - before : now;
}

/// Adds the increments from \c before to \c now to \c totals.
void add_increments(kpm_cu_cp_counters& totals, const kpm_cu_cp_counters& now, const kpm_cu_cp_counters& before)
{
  for (size_t i = 0; i != nof_kpm_cu_cp_counters; ++i) {
    totals.values[i] += increment(now.values[i], before.values[i]);
  }
  for (const auto& [snssai, counts] : now.pdu_sessions) {
    const auto previous = before.pdu_sessions.find(snssai);
    auto&      total    = totals.pdu_sessions[snssai];
    for (size_t i = 0; i != counts.size(); ++i) {
      total[i] += increment(counts[i], previous == before.pdu_sessions.end() ? 0 : previous->second[i]);
    }
  }
}

/// Returns \c now minus \c before, counter by counter.
kpm_cu_cp_counters difference(const kpm_cu_cp_counters& now, const kpm_cu_cp_counters& before)
{
  kpm_cu_cp_counters result;
  for (size_t i = 0; i != nof_kpm_cu_cp_counters; ++i) {
    result.values[i] = increment(now.values[i], before.values[i]);
  }
  for (const auto& [snssai, counts] : now.pdu_sessions) {
    const auto previous = before.pdu_sessions.find(snssai);
    auto&      window   = result.pdu_sessions[snssai];
    for (size_t i = 0; i != counts.size(); ++i) {
      window[i] = increment(counts[i], previous == before.pdu_sessions.end() ? 0 : previous->second[i]);
    }
  }
  return result;
}

kpm_cu_cp_counters du_counters(const rrc_du_metrics& rrc)
{
  using c = kpm_cu_cp_counter;
  kpm_cu_cp_counters v;
  v[c::rrc_conn_estab_att]                     = sum_of(rrc.attempted_rrc_connection_establishments);
  v[c::rrc_conn_estab_succ]                    = sum_of(rrc.successful_rrc_connection_establishments);
  v[c::rrc_conn_estab_fail]                    = sum_of(rrc.failed_rrc_connection_establishments);
  v[c::rrc_conn_estab_fail_network_reject]     = rrc.failed_rrc_connection_establishments.get_count(
      establishment_fail_cause_t::network_reject);
  v[c::rrc_reestab_att]                        = rrc.attempted_rrc_connection_reestablishments;
  v[c::rrc_reestab_succ_with_ue_context]       = rrc.successful_rrc_connection_reestablishments_with_ue_context;
  v[c::rrc_reestab_succ_without_ue_context]    = rrc.successful_rrc_connection_reestablishments_without_ue_context;
  v[c::rrc_reestab_fallback_to_setup_att]      = rrc.attempted_rrc_connection_reestablishments_followed_by_rrc_setup;
  v[c::rrc_resume_att]                         = sum_of(rrc.attempted_rrc_connection_resumes);
  v[c::rrc_resume_succ]                        = sum_of(rrc.successful_rrc_connection_resumes);
  v[c::rrc_resume_succ_by_fallback]            = sum_of(rrc.successful_rrc_connection_resumes_with_fallback);
  v[c::rrc_resume_followed_by_network_release] = sum_of(rrc.rrc_connection_resumes_followed_by_network_release);
  v[c::rrc_resume_followed_by_suspension]      = sum_of(rrc.rrc_connection_resumes_followed_by_suspension);
  v[c::rrc_resume_fallback_to_setup_att]       = sum_of(rrc.attempted_rrc_connection_resumes_followed_by_rrc_setup);
  return v;
}

kpm_cu_cp_counters du_counters(const cu_cp_metrics_report::du_info& du)
{
  using c              = kpm_cu_cp_counter;
  kpm_cu_cp_counters v = du_counters(du.rrc_metrics);
  v[c::uecntx_rel_req] = du.nof_ue_context_release_requests;
  v[c::uecntx_rel_cmd] = du.nof_ue_context_release_commands;
  return v;
}

kpm_cu_cp_counters amf_counters(const ngap_metrics& ngap)
{
  using c = kpm_cu_cp_counter;
  kpm_cu_cp_counters v;
  v[c::uecntx_conn_estab_att]  = ngap.nof_ue_associated_logical_ng_connection_establishment_attempts;
  v[c::uecntx_conn_estab_succ] = ngap.nof_ue_associated_logical_ng_connection_establishment_successes;
  v[c::paging_cn_received]     = ngap.nof_cn_initiated_paging_requests;
  v[c::paging_cn_discarded]    = ngap.nof_discarded_cn_initiated_paging_requests;
  for (const auto& [snssai, sessions] : ngap.pdu_session_metrics) {
    const uint64_t failed  = sum_of(sessions.nof_pdu_sessions_failed_to_setup);
    v.pdu_sessions[snssai] = {sessions.nof_pdu_sessions_requested_to_setup,
                              sessions.nof_pdu_sessions_successfully_setup,
                              failed};
    v[c::pdu_session_setup_req] += sessions.nof_pdu_sessions_requested_to_setup;
    v[c::pdu_session_setup_succ] += sessions.nof_pdu_sessions_successfully_setup;
    v[c::pdu_session_setup_fail] += failed;
  }
  return v;
}

kpm_cu_cp_counters mobility_counters(const mobility_management_metrics& m)
{
  using c = kpm_cu_cp_counter;
  kpm_cu_cp_counters v;
  v[c::ho_prep_inter_req]      = m.nof_handover_preparations_requested;
  v[c::ho_prep_inter_succ]     = m.nof_successful_handover_preparations;
  v[c::ho_res_allo_inter_req]  = m.nof_inter_gnb_handover_resource_allocations_requested;
  v[c::ho_res_allo_inter_succ] = m.nof_successful_inter_gnb_handover_resource_allocations;
  v[c::ho_exe_inter_req]       = m.nof_inter_gnb_handover_executions_requested;
  v[c::ho_exe_inter_succ]      = m.nof_successful_inter_gnb_handover_executions;
  v[c::ho_exe_intra_req]       = m.nof_handover_executions_requested;
  v[c::ho_exe_intra_succ]      = m.nof_successful_handover_executions;
  v[c::ho_prep_intra_req]      = m.nof_intra_gnb_handover_preparations_requested;
  v[c::ho_prep_intra_succ]     = m.nof_successful_intra_gnb_handover_preparations;
  v[c::cho_config_inter_ues]   = m.nof_ues_configured_with_inter_gnb_cho;
  v[c::cho_config_intra_ues]   = m.nof_ues_configured_with_intra_gnb_cho;
  v[c::cho_exe_intra_succ]     = m.nof_successful_intra_gnb_cho_executions;
  v[c::ho_prep_inter_fail]     = m.nof_failed_handover_preparations;
  v[c::ho_res_allo_inter_fail] = m.nof_failed_inter_gnb_handover_resource_allocations;
  v[c::ho_exe_intra_freq_req]  = m.nof_intra_freq_handover_executions_requested;
  v[c::ho_exe_intra_freq_succ] = m.nof_successful_intra_freq_handover_executions;
  v[c::ho_exe_inter_freq_req]  = m.nof_inter_freq_handover_executions_requested;
  v[c::ho_exe_inter_freq_succ] = m.nof_successful_inter_freq_handover_executions;
  for (unsigned bin = 0; bin != mobility_management_metrics::nof_meas_report_bins; ++bin) {
    v.values[static_cast<size_t>(c::mr_ss_rsrq_bins) + bin] = m.serving_cell_ss_rsrq_bins[bin];
    v.values[static_cast<size_t>(c::mr_ss_sinr_bins) + bin] = m.serving_cell_ss_sinr_bins[bin];
  }
  return v;
}

} // namespace

void e2sm_kpm_cu_meas_provider_impl::accumulate(const cu_cp_metrics_report& metrics)
{
  // The counters of the CU-CP are cumulative and kept per DU and per AMF: the totals add their increments, so that a
  // DU that leaves takes nothing away and a DU that comes back starts from zero.
  std::map<uint64_t, unsigned> du_occurrences;
  for (const auto& du : metrics.dus) {
    const uint64_t id  = static_cast<uint64_t>(du.id);
    auto&          old = last_du_values[{id, du_occurrences[id]++}];
    kpm_cu_cp_counters now = du_counters(du);
    add_increments(totals, now, old);
    old = std::move(now);
  }
  std::map<std::string, unsigned> amf_occurrences;
  for (const auto& amf : metrics.ngaps) {
    auto& old = last_amf_values[{amf.amf_name, amf_occurrences[amf.amf_name]++}];
    kpm_cu_cp_counters now = amf_counters(amf.metrics);
    add_increments(totals, now, old);
    old = std::move(now);
  }
  kpm_cu_cp_counters mobility = mobility_counters(metrics.mobility);
  add_increments(totals, mobility, last_mobility_values);
  last_mobility_values = std::move(mobility);
}

bool e2sm_kpm_cu_meas_provider_impl::start_stream(uint64_t                   stream_id,
                                                  e2sm_kpm_metric_level_enum level,
                                                  span<const std::string>    meas_names)
{
  // The first report of the stream counts what happens from here on.
  streams[stream_id].baseline = totals;
  return true;
}

void e2sm_kpm_cu_meas_provider_impl::stop_stream(uint64_t stream_id)
{
  streams.erase(stream_id);
  if (collected_stream == stream_id) {
    collected_stream.reset();
  }
}

void e2sm_kpm_cu_meas_provider_impl::begin_collection(uint64_t stream_id)
{
  auto it = streams.find(stream_id);
  if (it == streams.end()) {
    return;
  }
  it->second.collecting_totals = totals;
  it->second.window            = difference(totals, it->second.baseline);
  collected_stream             = stream_id;
}

void e2sm_kpm_cu_meas_provider_impl::end_collection(uint64_t stream_id)
{
  auto it = streams.find(stream_id);
  if (it != streams.end()) {
    it->second.baseline = std::move(it->second.collecting_totals);
  }
  collected_stream.reset();
}

/// Returns the S-NSSAI-based selection of a label, or nothing.
static bool label_selects_snssai(const kpm_label_filter& filter, const s_nssai_t& snssai)
{
  if (not filter.sst.has_value()) {
    return true;
  }
  const uint32_t sd = snssai.sd.is_set() ? snssai.sd.value() : kpm_no_sd;
  return *filter.sst == snssai.sst.value() and filter.sd == sd;
}

bool e2sm_kpm_cu_meas_provider_impl::get_counter(kpm_cu_cp_counter                    counter,
                                                 const label_info_list_l&             label_info_list,
                                                 const std::vector<ue_id_c>&          ues,
                                                 std::vector<meas_record_item_c>&     items)
{
  if (not ues.empty()) {
    // The counters are counts of the node.
    return false;
  }
  // A collection of a report stream reads the window of the stream; any other read, the totals.
  const kpm_cu_cp_counters* values = &totals;
  if (collected_stream.has_value()) {
    if (auto it = streams.find(*collected_stream); it != streams.end()) {
      values = &it->second.window;
    }
  }

  std::vector<const meas_label_s*> labels;
  for (const label_info_item_s& item : label_info_list) {
    labels.push_back(&item.meas_label);
  }
  meas_label_s no_label;
  no_label.no_label_present = true;
  no_label.no_label         = meas_label_s::no_label_opts::true_value;
  if (labels.empty()) {
    labels.push_back(&no_label);
  }
  for (const meas_label_s* label : labels) {
    const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
    if (not filter.has_value()) {
      return false;
    }
    uint64_t value = (*values)[counter];
    if (filter->sst.has_value()) {
      // Only the PDU session counters have the label sliceID.
      const size_t column = counter == kpm_cu_cp_counter::pdu_session_setup_req    ? 0
                            : counter == kpm_cu_cp_counter::pdu_session_setup_succ ? 1
                                                                                   : 2;
      value = 0;
      for (const auto& [snssai, counts] : values->pdu_sessions) {
        if (label_selects_snssai(*filter, snssai)) {
          value += counts[column];
        }
      }
    }
    meas_record_item_c item;
    item.set_integer() = static_cast<int64_t>(value);
    items.push_back(item);
  }
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::get_distribution(kpm_cu_cp_counter                first_bin,
                                                      const label_info_list_l&         label_info_list,
                                                      const std::vector<ue_id_c>&      ues,
                                                      std::vector<meas_record_item_c>& items)
{
  if (not ues.empty()) {
    return false;
  }
  const kpm_cu_cp_counters* values = &totals;
  if (collected_stream.has_value()) {
    if (auto it = streams.find(*collected_stream); it != streams.end()) {
      values = &it->second.window;
    }
  }
  for (const label_info_item_s& label : label_info_list) {
    const std::optional<kpm_label_filter> filter = kpm_make_label_filter(label.meas_label);
    meas_record_item_c                    item;
    item.set_no_value();
    if (filter.has_value() and filter->dist_bin_x.has_value() and *filter->dist_bin_x >= 1 and
        *filter->dist_bin_x <= mobility_management_metrics::nof_meas_report_bins) {
      const auto bin     = static_cast<kpm_cu_cp_counter>(static_cast<unsigned>(first_bin) + *filter->dist_bin_x - 1);
      item.set_integer() = static_cast<int64_t>((*values)[bin]);
    }
    items.push_back(item);
  }
  return true;
}

bool e2sm_kpm_cu_meas_provider_impl::get_connections(unsigned (*value)(const rrc_du_metrics&),
                                                     bool                             maximum,
                                                     bool                             real,
                                                     const label_info_list_l&         label_info_list,
                                                     const std::vector<ue_id_c>&      ues,
                                                     std::vector<meas_record_item_c>& items)
{
  if (not ues.empty()) {
    return false;
  }
  std::vector<const meas_label_s*> labels;
  for (const label_info_item_s& item : label_info_list) {
    labels.push_back(&item.meas_label);
  }
  meas_label_s no_label;
  no_label.no_label_present = true;
  no_label.no_label         = meas_label_s::no_label_opts::true_value;
  if (labels.empty()) {
    labels.push_back(&no_label);
  }
  for (const meas_label_s* label : labels) {
    const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
    if (not filter.has_value()) {
      return false;
    }
    uint64_t result  = 0;
    bool     unknown = false;
    if (cu_cp_metrics.has_value()) {
      for (const auto& du : cu_cp_metrics->dus) {
        if (filter->plmn_bcd.has_value()) {
          // A DU counts when all its cells serve the PLMN; a DU of several PLMNs including it cannot be split.
          const auto serves = [&filter](const cu_cp_metrics_report::cell_info& cell) {
            return cell.cgi.plmn_id.to_bcd() == *filter->plmn_bcd;
          };
          const size_t nof_serving = std::count_if(du.cells.begin(), du.cells.end(), serves);
          if (nof_serving == 0) {
            continue;
          }
          if (nof_serving != du.cells.size()) {
            unknown = true;
            break;
          }
        }
        // The maximum of the node is not known from the maxima of its DUs: their largest is a lower bound, exact for
        // one DU.
        result = maximum ? std::max<uint64_t>(result, value(du.rrc_metrics)) : result + value(du.rrc_metrics);
      }
    }
    meas_record_item_c item;
    if (unknown) {
      item.set_no_value();
    } else if (real) {
      item.set_real().value = static_cast<double>(result);
    } else {
      item.set_integer() = static_cast<int64_t>(result);
    }
    items.push_back(item);
  }
  return true;
}


e2sm_kpm_cu_up_meas_provider_impl::e2sm_kpm_cu_up_meas_provider_impl() : e2sm_kpm_cu_meas_provider_impl()
{
  supported_metrics.emplace(
      "DRB.PdcpReordDelayUl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL, false, &e2sm_kpm_cu_up_meas_provider_impl::get_pdcp_reordering_delay_ul});
  supported_metrics.emplace(
      "DRB.PacketSuccessRateUlgNBUu",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL, false, &e2sm_kpm_cu_up_meas_provider_impl::get_packet_success_rate_ul_gnb_uu});
}

bool e2sm_kpm_cu_meas_provider_impl::get_pdcp_reordering_delay_ul(const asn1::e2sm::label_info_list_l label_info_list,
                                                                  const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                  const std::optional<asn1::e2sm::cgi_c> cell_global_id,
                                                                  std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  bool meas_collected = false;
  if (ue_aggr_pdcp_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::real);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.PDCP supports only NO_LABEL label");
    return meas_collected;
  }
  if (ues.empty()) {
    // E2 level measurements.
    // The arithmetic mean over the reordered PDUs of all the UEs (TS 28.552, Section 5.1.1.1.5), in 64 bits.
    meas_record_item_c meas_record_item;
    uint64_t           num_reordering_records  = 0;
    uint64_t           tot_reordering_delay_us = 0;
    for (auto& pdcp_metric : ue_aggr_pdcp_metrics) {
      for (const pdcp_metrics_container& metric : pdcp_metric.second) {
        num_reordering_records += metric.rx.reordering_counter;
        tot_reordering_delay_us += metric.rx.reordering_delay_us;
      }
    }
    if (num_reordering_records != 0 and tot_reordering_delay_us != 0) {
      meas_record_item.set_real();
      meas_record_item.real().value =
          (static_cast<double>(tot_reordering_delay_us) / num_reordering_records) / 100; // unit is 0.1ms
      items.push_back(meas_record_item);
      meas_collected = true;
    } else {
      logger.warning("Invalid PDCP reordering delay value");
      return meas_collected;
    }
  }
  return meas_collected;
}

bool e2sm_kpm_cu_meas_provider_impl::get_packet_success_rate_ul_gnb_uu(const label_info_list_l          label_info_list,
                                                                       const std::vector<ue_id_c>&      ues,
                                                                       const std::optional<cgi_c>       cell_global_id,
                                                                       std::vector<meas_record_item_c>& items)
{
  bool meas_collected = false;
  if (ue_aggr_pdcp_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, meas_record_item_c::types::options::no_value);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.PacketSuccessRateUlgNBUu supports only NO_LABEL label");
    return meas_collected;
  }
  if (cell_global_id.has_value()) {
    logger.debug("Metric: DRB.PacketSuccessRateUlgNBUu currently does not support cell_global_id filter");
  }
  if (ues.empty()) {
    // E2 level measurements.
    meas_record_item_c meas_record_item;
    float              success_rate = 0;
    uint32_t           total_sdus   = 0;
    uint32_t           total_pdus   = 0;
    for (auto& ue_metric : ue_aggr_pdcp_metrics) {
      total_sdus += std::accumulate(
          ue_metric.second.begin(), ue_metric.second.end(), 0, [](size_t sum, const pdcp_metrics_container& metric) {
            return sum + metric.rx.num_sdus;
          });
      total_pdus += std::accumulate(
          ue_metric.second.begin(), ue_metric.second.end(), 0, [](size_t sum, const pdcp_metrics_container& metric) {
            return sum + metric.rx.num_data_pdus;
          });
    }
    if (total_pdus) {
      success_rate = static_cast<float>(total_sdus) / total_pdus;
    }
    uint32_t success_rate_int      = success_rate * 100;
    meas_record_item.set_integer() = success_rate_int;
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  return meas_collected;
}

bool e2sm_kpm_cu_meas_provider_impl::get_rrc_conn_mean(const label_info_list_l          label_info_list,
                                                       const std::vector<ue_id_c>&      ues,
                                                       const std::optional<cgi_c>       cell_global_id,
                                                       std::vector<meas_record_item_c>& items)
{
  return get_connections(
      [](const rrc_du_metrics& m) { return m.mean_nof_rrc_connections; }, false, false, label_info_list, ues, items);
}

bool e2sm_kpm_cu_meas_provider_impl::get_rrc_conn_max(const label_info_list_l          label_info_list,
                                                      const std::vector<ue_id_c>&      ues,
                                                      const std::optional<cgi_c>       cell_global_id,
                                                      std::vector<meas_record_item_c>& items)
{
  return get_connections(
      [](const rrc_du_metrics& m) { return m.max_nof_rrc_connections; }, true, false, label_info_list, ues, items);
}

bool e2sm_kpm_cu_meas_provider_impl::get_rrc_inactive_conn_mean(const label_info_list_l          label_info_list,
                                                                const std::vector<ue_id_c>&      ues,
                                                                const std::optional<cgi_c>       cell_global_id,
                                                                std::vector<meas_record_item_c>& items)
{
  // The catalogue states a real value for the mean of the inactive connections.
  return get_connections([](const rrc_du_metrics& m) { return m.mean_nof_inactive_rrc_connections; },
                         false,
                         true,
                         label_info_list,
                         ues,
                         items);
}

bool e2sm_kpm_cu_meas_provider_impl::get_rrc_inactive_conn_max(const label_info_list_l          label_info_list,
                                                               const std::vector<ue_id_c>&      ues,
                                                               const std::optional<cgi_c>       cell_global_id,
                                                               std::vector<meas_record_item_c>& items)
{
  return get_connections([](const rrc_du_metrics& m) { return m.max_nof_inactive_rrc_connections; },
                         true,
                         false,
                         label_info_list,
                         ues,
                         items);
}
