// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_kpm_du_meas_provider_impl.h"
#include <algorithm>
#include <set>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

/// Returns whether a measurement is a distribution of the PRB usage per slot.
static bool is_prb_usage_dist(const std::string& meas_name)
{
  return meas_name == "RRU.PrbTotDlDist" or meas_name == "RRU.PrbTotUlDist";
}

/// Returns whether a measurement is a count of transport blocks.
static bool is_tb_count(const std::string& meas_name)
{
  return meas_name == "TB.TotNbrDlInitial" or meas_name == "TB.TotNbrDl" or meas_name == "TB.TotNbrUlInit" or
         meas_name == "TB.TotNbrUl";
}

/// Returns whether a measurement is a peak of the PRBs used or a number of layers, from the slot snapshots.
static bool is_slot_layer_or_peak(const std::string& meas_name)
{
  return meas_name == "RRU.MaxPrbUsedDl" or meas_name == "RRU.MaxPrbUsedUl" or meas_name == "CARR.AverageLayersDl" or
         meas_name == "CARR.AverageLayersUl" or meas_name == "RRU.MaxLayerDlMimo" or meas_name == "RRU.MaxLayerUlMimo";
}

/// Returns whether a measurement is computed from the counts of the cell metrics of the scheduler.
static bool is_sched_count(const std::string& meas_name)
{
  static constexpr std::array<std::string_view, 11> names = {"TB.ErrTotNbrDl",
                                                             "TB.ErrNbrUlInitial",
                                                             "TB.ErrTotNbrUl",
                                                             "TB.IntialErrNbrDl",
                                                             "TB.ResidualErrNbrDl",
                                                             "TB.ResidualErrNbrUl",
                                                             "RACH.PreambleDedCell",
                                                             "RACH.PreambleACell",
                                                             "RACH.PreambleBCell",
                                                             "L1M.PHR1",
                                                             "L1M.ATADist"};
  return std::find(names.begin(), names.end(), meas_name) != names.end();
}

/// Returns the number of bins of a distribution of the scheduler metrics, or zero.
static unsigned nof_sched_bins(const std::string& meas_name)
{
  if (meas_name == "L1M.PHR1") {
    return scheduler_cell_metrics::nof_phr_bins;
  }
  return meas_name == "L1M.ATADist" ? scheduler_cell_metrics::nof_ta_bins : 0;
}

/// Returns whether a measurement is the distribution of the DL PDCP SDU delay.
static bool is_pdcp_delay_dist(const std::string& meas_name)
{
  return meas_name == "DRB.PdcpSduDelayDlDist";
}

/// Returns whether a measurement is the mean of the PRBs used for data traffic.
static bool is_prb_used(const std::string& meas_name)
{
  return meas_name == "RRU.PrbUsedDl" or meas_name == "RRU.PrbUsedUl";
}

/// Labels that select the DRBs, or the slices, of a measurement.
static constexpr uint32_t selection_labels = PLMN_ID_LABEL | SLICE_ID_LABEL | FIVE_QI_LABEL;

/// Returns the catalogue entry of a measurement, or nullptr.
static const e2sm_kpm_metric_t* find_catalogue_entry(const std::string& meas_name)
{
  for (const auto defs : {get_e2sm_kpm_28_552_metrics(), get_e2sm_kpm_oran_metrics()}) {
    const auto it = std::find_if(
        defs.begin(), defs.end(), [&meas_name](const e2sm_kpm_metric_t& x) { return x.name == meas_name; });
    if (it != defs.end()) {
      return &*it;
    }
  }
  return nullptr;
}

/// Returns the label noLabel.
static meas_label_s make_no_label()
{
  meas_label_s label;
  label.no_label_present = true;
  label.no_label         = meas_label_s::no_label_opts::true_value;
  return label;
}

/// Returns the labels of a list, or noLabel for an empty list.
static std::vector<const meas_label_s*> labels_or_no_label(const label_info_list_l& labels)
{
  static const meas_label_s        no_label = make_no_label();
  std::vector<const meas_label_s*> result;
  for (const label_info_item_s& item : labels) {
    result.push_back(&item.meas_label);
  }
  if (result.empty()) {
    result.push_back(&no_label);
  }
  return result;
}

/// Returns whether a label selects one bin of a one-dimensional distribution and nothing else.
static bool is_dist_bin_x_only(const meas_label_s& label)
{
  return label.dist_bin_x_present and
         not(label.no_label_present or label.plmn_id_present or label.slice_id_present or label.five_qi_present or
             label.qfi_present or label.qci_present or label.qc_imax_present or label.qc_imin_present or
             label.ar_pmax_present or label.ar_pmin_present or label.bitrate_range_present or
             label.layer_mu_mimo_present or label.sum_present or label.dist_bin_y_present or label.dist_bin_z_present or
             label.pre_label_override_present or label.start_end_ind_present or label.min_present or
             label.max_present or label.avg_present or label.ssb_idx_present or label.non_go_b_b_fmode_idx_present or
             label.mimo_mode_idx_present);
}

e2sm_kpm_du_meas_provider_impl::e2sm_kpm_du_meas_provider_impl(odu::f1ap_ue_id_translator& f1ap_ue_id_translator_) :
  logger(ocudulog::fetch_basic_logger("E2SM-KPM")), f1ap_ue_id_provider(f1ap_ue_id_translator_)
{
  // Array of supported metrics. Each name is one of the catalogue, and is admitted at the levels it is listed at.
  // The PRBs available are a count of the cell (TS 28.552, Section 5.1.1.2): they have no value of a UE.
  supported_metrics.emplace(
      "RRU.PrbAvailDl",
      e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_avail_dl});

  supported_metrics.emplace(
      "RRU.PrbAvailUl",
      e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_avail_ul});

  supported_metrics.emplace(
      "RRU.PrbUsedDl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_used_dl});

  supported_metrics.emplace(
      "RRU.PrbUsedUl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_used_ul});

  supported_metrics.emplace(
      "RRU.PrbTotDl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_use_perc_dl});

  supported_metrics.emplace(
      "RRU.PrbTotUl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_use_perc_ul});

  supported_metrics.emplace(
      "DRB.RlcSduDelayDl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, ALL_LEVELS, true, &e2sm_kpm_du_meas_provider_impl::get_drb_dl_rlc_sdu_latency});

  supported_metrics.emplace(
      "DRB.UEThpDl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_drb_dl_mean_throughput});
  supported_metrics.emplace(
      "DRB.UEThpUl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_drb_ul_mean_throughput});
  supported_metrics.emplace(
      "DRB.RlcPacketDropRateDl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, ALL_LEVELS, true, &e2sm_kpm_du_meas_provider_impl::get_drb_rlc_packet_drop_rate_dl});
  supported_metrics.emplace(
      "DRB.RlcSduTransmittedVolumeDL",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, ALL_LEVELS, true, &e2sm_kpm_du_meas_provider_impl::get_drb_rlc_sdu_transmitted_volume_dl});
  supported_metrics.emplace(
      "DRB.RlcSduTransmittedVolumeUL",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, ALL_LEVELS, true, &e2sm_kpm_du_meas_provider_impl::get_drb_rlc_sdu_transmitted_volume_ul});

  supported_metrics.emplace(
      "DRB.AirIfDelayUl",
      e2sm_kpm_supported_metric_t{NO_LABEL, ALL_LEVELS, true, &e2sm_kpm_du_meas_provider_impl::get_delay_ul});

  supported_metrics.emplace(
      "DRB.RlcDelayUl",
      e2sm_kpm_supported_metric_t{
          NO_LABEL, ALL_LEVELS, true, &e2sm_kpm_du_meas_provider_impl::get_drb_ul_rlc_sdu_latency});

  // TS 28.552, Sections 5.1.1.7.4, 5.1.1.7.7 and 5.1.1.7.9: the HARQ feedback and the CRCs that the scheduler metrics
  // count.
  supported_metrics.emplace(
      "TB.ErrTotNbrDl",
      e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_err_total_dl});
  supported_metrics.emplace("TB.ErrNbrUlInitial",
                            e2sm_kpm_supported_metric_t{
                                NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_err_initial_ul});
  supported_metrics.emplace(
      "TB.ErrTotNbrUl",
      e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_err_total_ul});
  // Sections 5.1.1.7.2, 5.1.1.7.5 and 5.1.1.7.10: the faulty transport blocks at the first and at the last HARQ
  // feedback. Section 5.1.1.20.1: the PRACH preambles received per second, by range.
  const std::pair<const char*, metric_meas_getter_func_ptr> sched_counts[] = {
      {"TB.IntialErrNbrDl", &e2sm_kpm_du_meas_provider_impl::get_tb_err_initial_dl},
      {"TB.ResidualErrNbrDl", &e2sm_kpm_du_meas_provider_impl::get_tb_err_residual_dl},
      {"TB.ResidualErrNbrUl", &e2sm_kpm_du_meas_provider_impl::get_tb_err_residual_ul},
      {"RACH.PreambleDedCell", &e2sm_kpm_du_meas_provider_impl::get_preambles_dedicated},
      {"RACH.PreambleACell", &e2sm_kpm_du_meas_provider_impl::get_preambles_group_a},
      {"RACH.PreambleBCell", &e2sm_kpm_du_meas_provider_impl::get_preambles_group_b}};
  for (const auto& [name, getter] : sched_counts) {
    supported_metrics.emplace(name, e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, getter});
  }
  // Sections 5.1.1.26.1 and 5.1.1.33.1: histograms of the power headroom and of the Timing Advance, one record per
  // bin. The bins are those of the scheduler metrics: the power headroom in dB, the Timing Advance Command in its unit.
  supported_metrics.emplace(
      "L1M.PHR1",
      e2sm_kpm_supported_metric_t{
          DIST_BIN_X_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_phr_type1_dist});
  supported_metrics.emplace(
      "L1M.ATADist",
      e2sm_kpm_supported_metric_t{DIST_BIN_X_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_ta_dist});
  for (unsigned bin = 0; bin != scheduler_cell_metrics::nof_phr_bins; ++bin) {
    bin_range_item_s item;
    item.bin_idx = bin + 1;
    item.start_value.set_value_int() =
        scheduler_cell_metrics::phr_bins_start_db + static_cast<int>(bin) * scheduler_cell_metrics::phr_bin_width_db;
    // TS 38.133, Table 10.1.17.1-1: the highest power headroom level is 38 dB.
    item.end_value.set_value_int() = bin + 1 == scheduler_cell_metrics::nof_phr_bins
                                         ? 38
                                         : scheduler_cell_metrics::phr_bins_start_db +
                                               static_cast<int>(bin + 1) * scheduler_cell_metrics::phr_bin_width_db;
    phr_bins.bin_range_list_x.push_back(item);
  }
  for (unsigned bin = 0; bin != scheduler_cell_metrics::nof_ta_bins; ++bin) {
    bin_range_item_s item;
    item.bin_idx                     = bin + 1;
    item.start_value.set_value_int() = bin * scheduler_cell_metrics::ta_bin_width;
    item.end_value.set_value_int()   = (bin + 1) * scheduler_cell_metrics::ta_bin_width;
    ta_bins.bin_range_list_x.push_back(item);
  }

  // Check if the supported metrics are matching e2sm_kpm metrics definitions.
  check_e2sm_kpm_metrics_definitions(get_e2sm_kpm_28_552_metrics());
  check_e2sm_kpm_metrics_definitions(get_e2sm_kpm_oran_metrics());
}

e2sm_kpm_du_meas_provider_impl::e2sm_kpm_du_meas_provider_impl(odu::f1ap_ue_id_translator& f1ap_ue_id_translator_,
                                                               int                         max_rlc_metrics_) :
  e2sm_kpm_du_meas_provider_impl(f1ap_ue_id_translator_)
{
  max_rlc_metrics = max_rlc_metrics_;
}

e2sm_kpm_du_meas_provider_impl::e2sm_kpm_du_meas_provider_impl(
    odu::f1ap_ue_id_translator&               f1ap_ue_id_translator_,
    std::unique_ptr<e2sm_kpm_slot_aggregator> slot_aggregator_) :
  e2sm_kpm_du_meas_provider_impl(f1ap_ue_id_translator_)
{
  slot_aggregator = std::move(slot_aggregator_);
  if (slot_aggregator == nullptr) {
    return;
  }
  // The measurements of a slot source are registered only on a node that has the source.
  if (slot_aggregator->has_prb_source()) {
    supported_metrics.emplace(
        "RRU.PrbTotDlDist",
        e2sm_kpm_supported_metric_t{
            DIST_BIN_X_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_usage_dist_dl});
    supported_metrics.emplace(
        "RRU.PrbTotUlDist",
        e2sm_kpm_supported_metric_t{
            DIST_BIN_X_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_prb_usage_dist_ul});
    // The scheduler states the RBs of each slice of an RRM policy member in the snapshots of the grants level.
    add_labels("RRU.PrbUsedDl", SLICE_ID_LABEL | PLMN_ID_LABEL, 0);
    add_labels("RRU.PrbUsedUl", SLICE_ID_LABEL | PLMN_ID_LABEL, 0);
    for (unsigned bin = 0; bin != kpm_prb_usage_nof_bins; ++bin) {
      bin_range_item_s item;
      item.bin_idx                     = bin + 1;
      item.start_value.set_value_int() = 100 * bin / kpm_prb_usage_nof_bins;
      item.end_value.set_value_int()   = 100 * (bin + 1) / kpm_prb_usage_nof_bins;
      prb_usage_bins.bin_range_list_x.push_back(item);
    }
  }
  if (slot_aggregator->has_tb_source()) {
    supported_metrics.emplace(
        "TB.TotNbrDlInitial",
        e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_initial_dl});
    supported_metrics.emplace(
        "TB.TotNbrDl",
        e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_total_dl});
    supported_metrics.emplace(
        "TB.TotNbrUlInit",
        e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_initial_ul});
    supported_metrics.emplace(
        "TB.TotNbrUl",
        e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, &e2sm_kpm_du_meas_provider_impl::get_tb_total_ul});
  }
  if (slot_aggregator->has_prb_source()) {
    // TS 28.552, Sections 5.1.1.2.9 and 5.1.1.2.10: the largest number of RBs used by UE data in a slot of the period.
    // Sections 5.1.1.30.3 to 5.1.1.30.6: the scheduled layers, from the same summary of the slot snapshots.
    const std::pair<const char*, metric_meas_getter_func_ptr> slot_measurements[] = {
        {"RRU.MaxPrbUsedDl", &e2sm_kpm_du_meas_provider_impl::get_max_prb_used_dl},
        {"RRU.MaxPrbUsedUl", &e2sm_kpm_du_meas_provider_impl::get_max_prb_used_ul},
        {"CARR.AverageLayersDl", &e2sm_kpm_du_meas_provider_impl::get_average_layers_dl},
        {"CARR.AverageLayersUl", &e2sm_kpm_du_meas_provider_impl::get_average_layers_ul},
        {"RRU.MaxLayerDlMimo", &e2sm_kpm_du_meas_provider_impl::get_max_layer_dl},
        {"RRU.MaxLayerUlMimo", &e2sm_kpm_du_meas_provider_impl::get_max_layer_ul}};
    for (const auto& [name, getter] : slot_measurements) {
      supported_metrics.emplace(name, e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL, true, getter});
    }
  }
  check_e2sm_kpm_metrics_definitions(get_e2sm_kpm_28_552_metrics());
}

e2sm_kpm_du_meas_provider_impl::~e2sm_kpm_du_meas_provider_impl() = default;

void e2sm_kpm_du_meas_provider_impl::remove_rlc_measurements()
{
  for (const char* name : {"DRB.RlcSduDelayDl",
                           "DRB.RlcPacketDropRateDl",
                           "DRB.RlcSduTransmittedVolumeDL",
                           "DRB.RlcSduTransmittedVolumeUL",
                           "DRB.RlcDelayUl"}) {
    supported_metrics.erase(name);
  }
}

void e2sm_kpm_du_meas_provider_impl::add_pdcp_source(std::unique_ptr<e2sm_kpm_l2_aggregator> source)
{
  pdcp_source = std::move(source);
  if (pdcp_source == nullptr) {
    return;
  }
  const std::pair<const char*, metric_meas_getter_func_ptr> measurements[] = {
      {"DRB.PdcpSduDelayDl", &e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_delay_dl},
      {"DRB.PdcpSduVolumeDL", &e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_volume_dl},
      {"DRB.PdcpSduVolumeUL", &e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_volume_ul},
      {"DRB.PdcpPacketDropRateDl", &e2sm_kpm_du_meas_provider_impl::get_pdcp_packet_drop_rate_dl},
      {"DRB.PacketLossRateUl", &e2sm_kpm_du_meas_provider_impl::get_packet_loss_rate_ul}};
  for (const auto& [name, getter] : measurements) {
    supported_metrics.emplace(name, e2sm_kpm_supported_metric_t{NO_LABEL, E2_NODE_LEVEL | UE_LEVEL, true, getter});
  }
  // The distribution of the delay has one bin per bucket of the delay histogram of seam pdcp.dl. Its bounds are in
  // microseconds; the last bin has no upper bound and ends at the largest delay that the seam holds.
  supported_metrics.emplace("DRB.PdcpSduDelayDlDist",
                            e2sm_kpm_supported_metric_t{DIST_BIN_X_LABEL,
                                                        E2_NODE_LEVEL | UE_LEVEL,
                                                        true,
                                                        &e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_delay_dl_dist});
  pdcp_delay_bins = {};
  for (unsigned bin = 0; bin != seams::nof_l2_delay_buckets; ++bin) {
    bin_range_item_s item;
    item.bin_idx                     = bin + 1;
    item.start_value.set_value_int() = bin == 0 ? 0 : seams::l2_delay_bucket_bounds_us[bin - 1];
    item.end_value.set_value_int() =
        bin + 1 == seams::nof_l2_delay_buckets ? int64_t{UINT32_MAX} : seams::l2_delay_bucket_bounds_us[bin];
    pdcp_delay_bins.bin_range_list_x.push_back(item);
  }

  // The source states the 5QI and the S-NSSAI of each DRB: the CU-UP side for the PDCP measurements, the DU side for
  // the measurements of the RLC metrics.
  for (const auto& [name, getter] : measurements) {
    add_labels(name, SLICE_ID_LABEL | FIVE_QI_LABEL | PLMN_ID_LABEL, SLICE_ID_LABEL | FIVE_QI_LABEL | PLMN_ID_LABEL);
  }
  add_labels("DRB.PdcpSduDelayDlDist",
             SLICE_ID_LABEL | FIVE_QI_LABEL | PLMN_ID_LABEL,
             SLICE_ID_LABEL | FIVE_QI_LABEL | PLMN_ID_LABEL);
  for (const char* name : {"DRB.UEThpDl",
                           "DRB.UEThpUl",
                           "DRB.RlcSduTransmittedVolumeDL",
                           "DRB.RlcSduTransmittedVolumeUL",
                           "DRB.RlcPacketDropRateDl",
                           "DRB.RlcSduDelayDl",
                           "DRB.RlcDelayUl"}) {
    add_labels(name, SLICE_ID_LABEL | FIVE_QI_LABEL | PLMN_ID_LABEL, SLICE_ID_LABEL | FIVE_QI_LABEL | PLMN_ID_LABEL);
  }
}

void e2sm_kpm_du_meas_provider_impl::add_labels(const char* meas_name, uint32_t node_labels, uint32_t ue_labels)
{
  auto it = supported_metrics.find(meas_name);
  if (it == supported_metrics.end()) {
    return;
  }
  it->second.node_labels |= node_labels;
  it->second.ue_labels |= ue_labels;
}

void e2sm_kpm_du_meas_provider_impl::set_plmn(std::optional<uint32_t> plmn_bcd_)
{
  plmn_bcd = plmn_bcd_;
}

uint32_t e2sm_kpm_du_meas_provider_impl::supported_labels(const std::string&         meas_name,
                                                          e2sm_kpm_metric_level_enum level) const
{
  const auto it = supported_metrics.find(meas_name);
  if (it == supported_metrics.end() or (it->second.supported_levels & level) == 0) {
    return 0;
  }
  uint32_t labels = it->second.supported_labels | (level == E2_NODE_LEVEL ? it->second.node_labels : 0) |
                    (level == UE_LEVEL ? it->second.ue_labels : 0);
  // A label of the measurement is one that the catalogue lists for it. noLabel is always admitted, except for a
  // distribution, whose label names a bin.
  if (const e2sm_kpm_metric_t* entry = find_catalogue_entry(meas_name)) {
    labels &= entry->optional_labels | NO_LABEL;
  }
  if ((labels & DIST_BIN_X_LABEL) != 0) {
    labels &= ~NO_LABEL;
  }
  // The PLMN of a DRB is that of the DU when all of its cells serve one PLMN; a slice of the scheduler states its own.
  if (not plmn_bcd.has_value() and not is_prb_used(meas_name)) {
    labels &= ~PLMN_ID_LABEL;
  }
  return labels;
}

bool e2sm_kpm_du_meas_provider_impl::is_pdcp_measurement(const std::string& meas_name) const
{
  return pdcp_source != nullptr and (meas_name == "DRB.PdcpSduDelayDl" or meas_name == "DRB.PdcpSduVolumeDL" or
                                     meas_name == "DRB.PdcpSduVolumeUL" or meas_name == "DRB.PdcpPacketDropRateDl" or
                                     meas_name == "DRB.PacketLossRateUl" or is_pdcp_delay_dist(meas_name));
}

kpm_slot_source_stats e2sm_kpm_du_meas_provider_impl::slot_source_stats() const noexcept
{
  return slot_aggregator != nullptr ? slot_aggregator->stats() : kpm_slot_source_stats{};
}

e2sm_kpm_du_meas_provider_impl::slot_source
e2sm_kpm_du_meas_provider_impl::slot_source_of(const std::string& meas_name, e2sm_kpm_metric_level_enum level) const
{
  if (slot_aggregator == nullptr or level != E2_NODE_LEVEL) {
    return slot_source::none;
  }
  if (slot_aggregator->has_prb_source() and (meas_name == "RRU.PrbTotDl" or meas_name == "RRU.PrbTotUl" or
                                             is_prb_usage_dist(meas_name) or is_slot_layer_or_peak(meas_name))) {
    return slot_source::prb;
  }
  if (slot_aggregator->has_tb_source() and is_tb_count(meas_name)) {
    return slot_source::tb;
  }
  return slot_source::none;
}

bool e2sm_kpm_du_meas_provider_impl::start_stream(uint64_t                   stream_id,
                                                  e2sm_kpm_metric_level_enum level,
                                                  span<const std::string>    meas_names)
{
  return start_stream(stream_id, level, meas_names, {});
}

bool e2sm_kpm_du_meas_provider_impl::start_stream(uint64_t                   stream_id,
                                                  e2sm_kpm_metric_level_enum level,
                                                  span<const std::string>    meas_names,
                                                  span<const uint32_t>       label_masks)
{
  slot_stream stream;
  for (unsigned i = 0, e = meas_names.size(); i != e; ++i) {
    const std::string& name   = meas_names[i];
    const uint32_t     labels = i < label_masks.size() ? label_masks[i] : NO_LABEL;
    const slot_source  source = slot_source_of(name, level);
    stream.holds_prb          = stream.holds_prb or source == slot_source::prb;
    stream.holds_tb           = stream.holds_tb or source == slot_source::tb;
    stream.holds_pdcp         = stream.holds_pdcp or is_pdcp_measurement(name);
    stream.holds_sched        = stream.holds_sched or (level == E2_NODE_LEVEL and is_sched_count(name)) or
                         name == "DRB.UEThpDl" or name == "DRB.UEThpUl";
    // The RBs per slice come from the slice list of the snapshots, which only a stream with such a label asks for.
    stream.holds_slices =
        stream.holds_slices or (level == E2_NODE_LEVEL and is_prb_used(name) and (labels & selection_labels) != 0 and
                                slot_aggregator != nullptr and slot_aggregator->has_prb_source());
  }
  // The first report of the stream counts the scheduler metrics that arrive from here on.
  stream.sched_baseline = sched_totals;
  if (not stream.holds_prb and not stream.holds_tb and not stream.holds_pdcp and not stream.holds_slices) {
    if (stream.holds_sched) {
      slot_streams.insert_or_assign(stream_id, stream);
    }
    return true;
  }
  if (stream.holds_pdcp) {
    if (not pdcp_source->acquire()) {
      return false;
    }
    // The first report of the stream covers the PDCP windows from here on.
    stream.pdcp_baseline = pdcp_source->read();
  }
  if (not stream.holds_prb and not stream.holds_tb and not stream.holds_slices) {
    slot_streams.insert_or_assign(stream_id, stream);
    return true;
  }
  if (stream.holds_prb and not slot_aggregator->acquire_prb()) {
    if (stream.holds_pdcp) {
      pdcp_source->release();
    }
    return false;
  }
  if (stream.holds_tb and not slot_aggregator->acquire_tb()) {
    if (stream.holds_prb) {
      slot_aggregator->release_prb();
    }
    if (stream.holds_pdcp) {
      pdcp_source->release();
    }
    return false;
  }
  if (stream.holds_slices and not slot_aggregator->acquire_slices()) {
    if (stream.holds_tb) {
      slot_aggregator->release_tb();
    }
    if (stream.holds_prb) {
      slot_aggregator->release_prb();
    }
    if (stream.holds_pdcp) {
      pdcp_source->release();
    }
    return false;
  }
  // The first report of the stream covers the slots from here on.
  stream.baseline = slot_aggregator->read();
  slot_streams.insert_or_assign(stream_id, stream);
  return true;
}

void e2sm_kpm_du_meas_provider_impl::stop_stream(uint64_t stream_id)
{
  auto it = slot_streams.find(stream_id);
  if (it == slot_streams.end()) {
    return;
  }
  if (it->second.holds_prb) {
    slot_aggregator->release_prb();
  }
  if (it->second.holds_tb) {
    slot_aggregator->release_tb();
  }
  if (it->second.holds_slices) {
    slot_aggregator->release_slices();
  }
  if (it->second.holds_pdcp) {
    pdcp_source->release();
  }
  slot_streams.erase(it);
  if (collected_stream == stream_id) {
    collected_stream.reset();
  }
}

void e2sm_kpm_du_meas_provider_impl::begin_collection(uint64_t stream_id)
{
  collected_stream.reset();
  if (slot_streams.count(stream_id) == 0) {
    return;
  }
  // One reading serves every measurement of the report, so that they cover the same slots.
  const slot_stream& stream = slot_streams.at(stream_id);
  if (stream.holds_prb or stream.holds_tb or stream.holds_slices) {
    collected_counters = slot_aggregator->read();
  }
  if (stream.holds_pdcp) {
    collected_pdcp = pdcp_source->read();
  }
  collected_sched  = sched_totals;
  collected_stream = stream_id;
}

void e2sm_kpm_du_meas_provider_impl::end_collection(uint64_t stream_id)
{
  if (collected_stream != stream_id) {
    return;
  }
  slot_stream& stream = slot_streams.at(stream_id);
  if (stream.holds_prb or stream.holds_tb or stream.holds_slices) {
    stream.baseline = collected_counters;
  }
  if (stream.holds_pdcp) {
    stream.pdcp_baseline = collected_pdcp;
  }
  stream.sched_baseline = collected_sched;
  collected_stream.reset();
}

const asn1::e2sm::bin_range_definition_s*
e2sm_kpm_du_meas_provider_impl::get_bin_range_definition(const std::string& meas_name)
{
  if (supported_metrics.count(meas_name) == 0) {
    return nullptr;
  }
  if (is_pdcp_delay_dist(meas_name)) {
    return &pdcp_delay_bins;
  }
  if (meas_name == "L1M.PHR1") {
    return &phr_bins;
  }
  if (meas_name == "L1M.ATADist") {
    return &ta_bins;
  }
  return is_prb_usage_dist(meas_name) ? &prb_usage_bins : nullptr;
}

const e2sm_kpm_du_meas_provider_impl::slot_stream*
e2sm_kpm_du_meas_provider_impl::collected_slot_stream(slot_source source) const
{
  if (not collected_stream.has_value()) {
    return nullptr;
  }
  const slot_stream& stream = slot_streams.at(*collected_stream);
  return (source == slot_source::prb ? stream.holds_prb : stream.holds_tb) ? &stream : nullptr;
}

void e2sm_kpm_du_meas_provider_impl::push_prb_usage(bool is_dl, std::vector<meas_record_item_c>& items) const
{
  meas_record_item_c item;
  item.set_no_value();
  if (const slot_stream* stream = collected_slot_stream(slot_source::prb)) {
    const kpm_slot_source_stats& now    = collected_counters.totals;
    const kpm_slot_source_stats& before = stream->baseline.totals;
    const uint64_t               available =
        is_dl ? now.dl_rbs_available - before.dl_rbs_available : now.ul_rbs_available - before.ul_rbs_available;
    const uint64_t used = is_dl ? now.dl_rbs_used - before.dl_rbs_used : now.ul_rbs_used - before.ul_rbs_used;
    // A window without a slot of the direction has no usage.
    if (available != 0) {
      item.set_integer() = 100 * used / available;
    }
  }
  items.push_back(item);
}

void e2sm_kpm_du_meas_provider_impl::push_prb_usage_bin(bool                             is_dl,
                                                        const label_info_list_l&         label_info_list,
                                                        std::vector<meas_record_item_c>& items) const
{
  // One record per label of the item, each label naming one bin.
  const slot_stream* stream = collected_slot_stream(slot_source::prb);
  for (const label_info_item_s& label : label_info_list) {
    meas_record_item_c item;
    item.set_no_value();
    if (stream != nullptr and is_dist_bin_x_only(label.meas_label)) {
      const uint32_t bin = label.meas_label.dist_bin_x;
      if (bin >= 1 and bin <= kpm_prb_usage_nof_bins) {
        const auto& now    = is_dl ? collected_counters.dl_usage_dist : collected_counters.ul_usage_dist;
        const auto& before = is_dl ? stream->baseline.dl_usage_dist : stream->baseline.ul_usage_dist;
        item.set_integer() = now[bin - 1] - before[bin - 1];
      }
    }
    items.push_back(item);
  }
}

void e2sm_kpm_du_meas_provider_impl::push_tb_count(uint64_t kpm_slot_source_stats::*counter,
                                                   std::vector<meas_record_item_c>& items) const
{
  meas_record_item_c item;
  item.set_no_value();
  if (const slot_stream* stream = collected_slot_stream(slot_source::tb)) {
    item.set_integer() = collected_counters.totals.*counter - stream->baseline.totals.*counter;
  }
  items.push_back(item);
}

e2sm_kpm_du_meas_provider_impl::sched_counters e2sm_kpm_du_meas_provider_impl::sched_window() const
{
  // A collection of a report stream reads the window of the stream; any other read, the totals.
  if (not collected_stream.has_value()) {
    return sched_totals;
  }
  const slot_stream& stream = slot_streams.at(*collected_stream);
  if (not stream.holds_sched) {
    return sched_totals;
  }
  const sched_counters& now    = collected_sched;
  const sched_counters& before = stream.sched_baseline;
  sched_counters        window;
  for (uint64_t sched_counters::*counter : {&sched_counters::dl_nok,
                                            &sched_counters::ul_nok,
                                            &sched_counters::ul_initial_nok,
                                            &sched_counters::dl_initial_nok,
                                            &sched_counters::dl_last_nok,
                                            &sched_counters::ul_last_nok,
                                            &sched_counters::dedicated_preambles,
                                            &sched_counters::group_a_preambles,
                                            &sched_counters::elapsed_us}) {
    window.*counter = now.*counter - before.*counter;
  }
  for (size_t bin = 0; bin != window.phr_bins.size(); ++bin) {
    window.phr_bins[bin] = now.phr_bins[bin] - before.phr_bins[bin];
  }
  for (size_t bin = 0; bin != window.ta_bins.size(); ++bin) {
    window.ta_bins[bin] = now.ta_bins[bin] - before.ta_bins[bin];
  }
  for (const auto& [ue_index, counters] : now.ue_thp) {
    const auto       it   = before.ue_thp.find(ue_index);
    ue_thp_counters& diff = window.ue_thp[ue_index];
    diff                  = counters;
    if (it != before.ue_thp.end()) {
      diff.dl_bits -= it->second.dl_bits;
      diff.dl_us -= it->second.dl_us;
      diff.ul_bits -= it->second.ul_bits;
      diff.ul_us -= it->second.ul_us;
    }
  }
  return window;
}

void e2sm_kpm_du_meas_provider_impl::push_sched_count(uint64_t sched_counters::*       counter,
                                                      std::vector<meas_record_item_c>& items) const
{
  meas_record_item_c item;
  item.set_integer() = sched_window().*counter;
  items.push_back(item);
}

void e2sm_kpm_du_meas_provider_impl::push_preamble_rate(uint64_t sched_counters::*       counter,
                                                        std::vector<meas_record_item_c>& items) const
{
  // TS 28.552, Section 5.1.1.20.1: the mean number of preambles received per second over the period. A period that
  // spans no slot has no rate.
  const sched_counters window = sched_window();
  meas_record_item_c   item;
  item.set_no_value();
  if (window.elapsed_us != 0) {
    const uint64_t count = counter != nullptr ? window.*counter : 0;
    item.set_integer()   = static_cast<int64_t>(std::llround(1e6 * static_cast<double>(count) / window.elapsed_us));
  }
  items.push_back(item);
}

template <size_t N>
void e2sm_kpm_du_meas_provider_impl::push_sched_bins(std::array<uint64_t, N> sched_counters::*bins,
                                                     const label_info_list_l&                 label_info_list,
                                                     std::vector<meas_record_item_c>&         items) const
{
  const sched_counters window = sched_window();
  for (const label_info_item_s& label : label_info_list) {
    meas_record_item_c item;
    item.set_no_value();
    if (is_dist_bin_x_only(label.meas_label)) {
      const uint32_t bin = label.meas_label.dist_bin_x;
      if (bin >= 1 and bin <= N) {
        item.set_integer() = (window.*bins)[bin - 1];
      }
    }
    items.push_back(item);
  }
}

void e2sm_kpm_du_meas_provider_impl::push_peak_prbs(bool is_dl, std::vector<meas_record_item_c>& items) const
{
  meas_record_item_c item;
  item.set_no_value();
  if (const slot_stream* stream = collected_slot_stream(slot_source::prb)) {
    const auto& now    = is_dl ? collected_counters.dl_used_rbs_dist : collected_counters.ul_used_rbs_dist;
    const auto& before = is_dl ? stream->baseline.dl_used_rbs_dist : stream->baseline.ul_used_rbs_dist;
    // The counters hold the slots of each number of RBs used: the peak of the window is the largest number that
    // occurred in it. A window without a slot of the direction has no peak.
    for (size_t rbs = now.size(); rbs-- != 0;) {
      if (now[rbs] != before[rbs]) {
        item.set_integer() = static_cast<int64_t>(rbs);
        break;
      }
    }
  }
  items.push_back(item);
}

void e2sm_kpm_du_meas_provider_impl::push_layers(bool                             is_dl,
                                                 bool                             per_rb,
                                                 std::vector<meas_record_item_c>& items) const
{
  meas_record_item_c item;
  item.set_no_value();
  if (const slot_stream* stream = collected_slot_stream(slot_source::prb)) {
    const kpm_slot_counters& now    = collected_counters;
    const kpm_slot_counters& before = stream->baseline;
    uint64_t                 sum    = 0;
    uint64_t                 count  = 0;
    if (per_rb) {
      sum   = is_dl ? now.dl_layer_rbs - before.dl_layer_rbs : now.ul_layer_rbs - before.ul_layer_rbs;
      count = is_dl ? now.dl_grant_rbs - before.dl_grant_rbs : now.ul_grant_rbs - before.ul_grant_rbs;
    } else {
      sum   = is_dl ? now.dl_max_layers_sum - before.dl_max_layers_sum : now.ul_max_layers_sum - before.ul_max_layers_sum;
      count = is_dl ? now.nof_dl_layer_slots - before.nof_dl_layer_slots
                    : now.nof_ul_layer_slots - before.nof_ul_layer_slots;
    }
    // A window without a grant of the direction has no layer.
    if (count != 0) {
      item.set_real().value = static_cast<double>(sum) / static_cast<double>(count);
    }
  }
  items.push_back(item);
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_err_total_dl(const label_info_list_l          label_info_list,
                                                         const std::vector<ue_id_c>&      ues,
                                                         const std::optional<cgi_c>       cell_global_id,
                                                         std::vector<meas_record_item_c>& items)
{
  push_sched_count(&sched_counters::dl_nok, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_err_initial_ul(const label_info_list_l          label_info_list,
                                                           const std::vector<ue_id_c>&      ues,
                                                           const std::optional<cgi_c>       cell_global_id,
                                                           std::vector<meas_record_item_c>& items)
{
  push_sched_count(&sched_counters::ul_initial_nok, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_err_total_ul(const label_info_list_l          label_info_list,
                                                         const std::vector<ue_id_c>&      ues,
                                                         const std::optional<cgi_c>       cell_global_id,
                                                         std::vector<meas_record_item_c>& items)
{
  push_sched_count(&sched_counters::ul_nok, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_err_initial_dl(const label_info_list_l          label_info_list,
                                                           const std::vector<ue_id_c>&      ues,
                                                           const std::optional<cgi_c>       cell_global_id,
                                                           std::vector<meas_record_item_c>& items)
{
  push_sched_count(&sched_counters::dl_initial_nok, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_err_residual_dl(const label_info_list_l          label_info_list,
                                                            const std::vector<ue_id_c>&      ues,
                                                            const std::optional<cgi_c>       cell_global_id,
                                                            std::vector<meas_record_item_c>& items)
{
  push_sched_count(&sched_counters::dl_last_nok, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_err_residual_ul(const label_info_list_l          label_info_list,
                                                            const std::vector<ue_id_c>&      ues,
                                                            const std::optional<cgi_c>       cell_global_id,
                                                            std::vector<meas_record_item_c>& items)
{
  push_sched_count(&sched_counters::ul_last_nok, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_preambles_dedicated(const label_info_list_l          label_info_list,
                                                             const std::vector<ue_id_c>&      ues,
                                                             const std::optional<cgi_c>       cell_global_id,
                                                             std::vector<meas_record_item_c>& items)
{
  push_preamble_rate(&sched_counters::dedicated_preambles, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_preambles_group_a(const label_info_list_l          label_info_list,
                                                           const std::vector<ue_id_c>&      ues,
                                                           const std::optional<cgi_c>       cell_global_id,
                                                           std::vector<meas_record_item_c>& items)
{
  push_preamble_rate(&sched_counters::group_a_preambles, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_preambles_group_b(const label_info_list_l          label_info_list,
                                                           const std::vector<ue_id_c>&      ues,
                                                           const std::optional<cgi_c>       cell_global_id,
                                                           std::vector<meas_record_item_c>& items)
{
  // The RACH configuration of the cells has no group B (TS 38.331, groupBconfigured): no preamble is of group B.
  push_preamble_rate(nullptr, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_phr_type1_dist(const label_info_list_l          label_info_list,
                                                        const std::vector<ue_id_c>&      ues,
                                                        const std::optional<cgi_c>       cell_global_id,
                                                        std::vector<meas_record_item_c>& items)
{
  push_sched_bins(&sched_counters::phr_bins, label_info_list, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_ta_dist(const label_info_list_l          label_info_list,
                                                 const std::vector<ue_id_c>&      ues,
                                                 const std::optional<cgi_c>       cell_global_id,
                                                 std::vector<meas_record_item_c>& items)
{
  push_sched_bins(&sched_counters::ta_bins, label_info_list, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_max_prb_used_dl(const label_info_list_l          label_info_list,
                                                         const std::vector<ue_id_c>&      ues,
                                                         const std::optional<cgi_c>       cell_global_id,
                                                         std::vector<meas_record_item_c>& items)
{
  push_peak_prbs(true, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_max_prb_used_ul(const label_info_list_l          label_info_list,
                                                         const std::vector<ue_id_c>&      ues,
                                                         const std::optional<cgi_c>       cell_global_id,
                                                         std::vector<meas_record_item_c>& items)
{
  push_peak_prbs(false, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_average_layers_dl(const label_info_list_l          label_info_list,
                                                           const std::vector<ue_id_c>&      ues,
                                                           const std::optional<cgi_c>       cell_global_id,
                                                           std::vector<meas_record_item_c>& items)
{
  push_layers(true, true, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_average_layers_ul(const label_info_list_l          label_info_list,
                                                           const std::vector<ue_id_c>&      ues,
                                                           const std::optional<cgi_c>       cell_global_id,
                                                           std::vector<meas_record_item_c>& items)
{
  push_layers(false, true, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_max_layer_dl(const label_info_list_l          label_info_list,
                                                      const std::vector<ue_id_c>&      ues,
                                                      const std::optional<cgi_c>       cell_global_id,
                                                      std::vector<meas_record_item_c>& items)
{
  push_layers(true, false, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_max_layer_ul(const label_info_list_l          label_info_list,
                                                      const std::vector<ue_id_c>&      ues,
                                                      const std::optional<cgi_c>       cell_global_id,
                                                      std::vector<meas_record_item_c>& items)
{
  push_layers(false, false, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_usage_dist_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                           const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                           const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                           std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_prb_usage_bin(true, label_info_list, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_usage_dist_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                           const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                           const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                           std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_prb_usage_bin(false, label_info_list, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_initial_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                       const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                       const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                       std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_tb_count(&kpm_slot_source_stats::nof_dl_initial_tbs, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_total_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                     const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                     const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                     std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_tb_count(&kpm_slot_source_stats::nof_dl_tbs, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_initial_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                       const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                       const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                       std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_tb_count(&kpm_slot_source_stats::nof_ul_initial_tbs, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_tb_total_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                     const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                     const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                     std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_tb_count(&kpm_slot_source_stats::nof_ul_tbs, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::check_e2sm_kpm_metrics_definitions(span<const e2sm_kpm_metric_t> metric_defs)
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

void e2sm_kpm_du_meas_provider_impl::report_metrics(const scheduler_cell_metrics& cell_metrics)
{
  last_ue_metrics.clear();
  nof_cell_prbs          = cell_metrics.nof_prbs;
  nof_dl_slots           = cell_metrics.nof_dl_slots;
  nof_ul_slots           = cell_metrics.nof_ul_slots;
  for (auto& ue_metric : cell_metrics.ue_metrics) {
    last_ue_metrics.push_back(ue_metric);
    // The counts of a report are those of its period: the totals add them.
    sched_totals.dl_nok += ue_metric.dl_nof_nok;
    sched_totals.ul_nok += ue_metric.ul_nof_nok;
    sched_totals.ul_initial_nok += ue_metric.ul_first_tx_nok;
    ue_thp_counters& thp = sched_totals.ue_thp[ue_metric.ue_index];
    thp.dl_bits += ue_metric.dl_thp_volume_bits;
    thp.dl_us += ue_metric.dl_thp_time.count();
    thp.ul_bits += ue_metric.ul_thp_volume_bits;
    thp.ul_us += ue_metric.ul_thp_time.count();
  }
  sched_totals.dl_initial_nok += cell_metrics.nof_dl_initial_harq_nok;
  sched_totals.dl_last_nok += cell_metrics.nof_dl_last_harq_nok;
  sched_totals.ul_last_nok += cell_metrics.nof_ul_last_crc_nok;
  sched_totals.dedicated_preambles += cell_metrics.nof_dedicated_preambles;
  sched_totals.group_a_preambles += cell_metrics.nof_group_a_preambles;
  if (cell_metrics.slot.valid()) {
    sched_totals.elapsed_us += uint64_t{cell_metrics.nof_slots} * 1000U / cell_metrics.slot.nof_slots_per_subframe();
  }
  for (size_t bin = 0; bin != sched_totals.phr_bins.size(); ++bin) {
    sched_totals.phr_bins[bin] += cell_metrics.phr_type1_histogram[bin];
  }
  for (size_t bin = 0; bin != sched_totals.ta_bins.size(); ++bin) {
    sched_totals.ta_bins[bin] += cell_metrics.rar_ta_histogram[bin];
  }
  // Scheduler metrics are always delivered, RLC only when UEs are present to clear RLC history.
  clear_rlc_metrics();
}

void e2sm_kpm_du_meas_provider_impl::report_metrics(const rlc_metrics& metrics)
{
  // The RLC measurements are those of the DRBs (TS 28.552, Sections 5.1.1.3 and 5.1.3): the report of a signalling
  // radio bearer would replace that of a DRB in the window of the UE.
  if (not metrics.rb_id.is_drb()) {
    return;
  }
  logger.debug("Received RLC metrics: ue={} {}.", metrics.ue_index, metrics.rb_id.get_drb_id());
  // The window is per DRB: the measurements of a UE add up those of its DRBs, and the labels select DRBs.
  auto& reports = drb_rlc_metrics[kpm_du_drb_key(static_cast<uint16_t>(metrics.ue_index),
                                                 static_cast<uint8_t>(metrics.rb_id.get_drb_id()))];
  reports.push_back(metrics);
  if (reports.size() > max_rlc_metrics) {
    reports.pop_front();
  }
}

bool e2sm_kpm_du_meas_provider_impl::has_rlc_reports(uint32_t ue_index) const
{
  const auto it = drb_rlc_metrics.lower_bound(kpm_du_drb_key(static_cast<uint16_t>(ue_index), 0));
  return it != drb_rlc_metrics.end() and (it->first >> 8U) == ue_index;
}

void e2sm_kpm_du_meas_provider_impl::clear_rlc_metrics()
{
  // Check if enough time has passed since last clear (at least 1 second)
  auto current_time = std::chrono::system_clock::now();
  auto time_since_last_clear =
      std::chrono::duration_cast<std::chrono::milliseconds>(current_time - last_rlc_metrics_clear_time);

  if (time_since_last_clear.count() <= 1000) {
    return;
  }

  last_rlc_metrics_clear_time = current_time;
  for (auto drb = drb_rlc_metrics.begin(); drb != drb_rlc_metrics.end();) {
    if (f1ap_ue_id_provider.get_gnb_du_ue_f1ap_id(to_du_ue_index(drb->first >> 8U)) == gnb_du_ue_f1ap_id_t::invalid) {
      drb = drb_rlc_metrics.erase(drb);
    } else {
      ++drb;
    }
  }
}

std::vector<std::string> e2sm_kpm_du_meas_provider_impl::get_supported_metric_names(e2sm_kpm_metric_level_enum level)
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

bool e2sm_kpm_du_meas_provider_impl::is_cell_supported(const asn1::e2sm::cgi_c& cell_global_id)
{
  // TODO: check if CELL is supported
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::is_ue_supported(const asn1::e2sm::ue_id_c& ueid)
{
  // The DU knows its UEs by their gNB-DU UE ID (the gNB-CU UE F1AP ID). A UE of that identity that the DU does not
  // have (yet) is admitted: its reports carry no record of it until it is present.
  return ueid.type().value == asn1::e2sm::ue_id_c::types::gnb_du_ue_id;
}

bool e2sm_kpm_du_meas_provider_impl::is_test_cond_supported(const asn1::e2sm::test_cond_info_s& test_cond_info)
{
  if (not test_cond_info.test_expr_present or not test_cond_info.test_value_present) {
    return false;
  }
  const auto type = test_cond_info.test_type.type();
  // The 5QI and the S-NSSAI of the DRBs of a UE come from seam bearer.identity, which the PDCP source follows.
  if (type == test_cond_type_c::types_opts::five_qi) {
    return pdcp_source != nullptr and test_cond_info.test_value.type() == test_cond_value_c::types_opts::value_int and
           (test_cond_info.test_expr == test_cond_expression_opts::equal or
            test_cond_info.test_expr == test_cond_expression_opts::greaterthan or
            test_cond_info.test_expr == test_cond_expression_opts::lessthan);
  }
  if (type == test_cond_type_c::types_opts::snssai) {
    // The value is the S-NSSAI as TS 38.413 encodes it: the SST, then the SD if the S-NSSAI has one.
    return pdcp_source != nullptr and test_cond_info.test_value.type() == test_cond_value_c::types_opts::value_oct_s and
           test_cond_info.test_expr == test_cond_expression_opts::equal and
           (test_cond_info.test_value.value_oct_s().size() == 1 or test_cond_info.test_value.value_oct_s().size() == 4);
  }
  // CQI is the only other test condition type for which the DU holds a UE-level value in the unit of the condition.
  if (type != test_cond_type_c::types_opts::cqi) {
    return false;
  }
  if (test_cond_info.test_expr != test_cond_expression_opts::equal and
      test_cond_info.test_expr != test_cond_expression_opts::greaterthan and
      test_cond_info.test_expr != test_cond_expression_opts::lessthan) {
    return false;
  }
  return test_cond_info.test_value.type() == test_cond_value_c::types_opts::value_int or
         test_cond_info.test_value.type() == test_cond_value_c::types_opts::value_real;
}

bool e2sm_kpm_du_meas_provider_impl::is_metric_supported(const asn1::e2sm::meas_type_c&   meas_type,
                                                         const asn1::e2sm::meas_label_s&  label,
                                                         const e2sm_kpm_metric_level_enum level,
                                                         const bool&                      cell_scope)
{
  if (meas_type.type() != meas_type_c::types::meas_name) {
    logger.debug("Only measurement names are supported.");
    return false;
  }
  const std::string meas_name = meas_type.meas_name().to_string();
  if ((is_prb_usage_dist(meas_name) or is_tb_count(meas_name) or is_slot_layer_or_peak(meas_name)) and
      slot_source_of(meas_name, level) == slot_source::none) {
    // Measurements of the slot sources: E2 node level, on a node that has the source.
    logger.debug("Measurement {} is not offered: the node has no source of it at the level of the action.", meas_name);
    return false;
  }

  // A measurement is admitted only at a level that the node advertises it at: elsewhere it would yield no record.
  const auto it = supported_metrics.find(meas_name);
  if (it == supported_metrics.end()) {
    logger.debug("Measurement {} is not offered by the node.", meas_name);
    return false;
  }
  if ((it->second.supported_levels & level) == 0) {
    logger.debug("Measurement {} is not offered at the level of the action.", meas_name);
    return false;
  }

  // A label is admitted when each of its fields is one that the node serves for the measurement at the level.
  const uint32_t mask    = kpm_label_mask(label);
  const uint32_t allowed = supported_labels(meas_name, level);
  if (mask == 0 or (mask & ~allowed) != 0 or ((mask & NO_LABEL) != 0 and mask != NO_LABEL)) {
    logger.debug("Measurement {} is not offered with the label of the action.", meas_name);
    return false;
  }
  const std::optional<kpm_label_filter> filter = kpm_make_label_filter(label);
  if (not filter.has_value()) {
    logger.debug("Measurement {} is not offered: the label of the action holds an invalid value.", meas_name);
    return false;
  }
  // A distribution is reported one bin per label: the label names a bin that the node counts.
  if ((allowed & DIST_BIN_X_LABEL) != 0) {
    const unsigned nof_bins = is_pdcp_delay_dist(meas_name)    ? seams::nof_l2_delay_buckets
                              : nof_sched_bins(meas_name) != 0 ? nof_sched_bins(meas_name)
                                                               : kpm_prb_usage_nof_bins;
    if (not filter->dist_bin_x.has_value() or *filter->dist_bin_x < 1 or *filter->dist_bin_x > nof_bins) {
      logger.debug(
          "Measurement {} is not offered: the label of the action names no bin of 1 to {}.", meas_name, nof_bins);
      return false;
    }
  }
  return true;
}

/// Returns whether a value satisfies the expression of a test condition with an integer or real value.
static bool satisfies_expression(double value, const test_cond_info_s& test_cond_info)
{
  double threshold = 0;
  switch (test_cond_info.test_value.type()) {
    case test_cond_value_c::types_opts::value_int:
      threshold = static_cast<double>(test_cond_info.test_value.value_int());
      break;
    case test_cond_value_c::types_opts::value_real:
      threshold = test_cond_info.test_value.value_real().value;
      break;
    default:
      return false;
  }
  switch (test_cond_info.test_expr) {
    case test_cond_expression_opts::equal:
      return value == threshold;
    case test_cond_expression_opts::greaterthan:
      return value > threshold;
    case test_cond_expression_opts::lessthan:
      return value < threshold;
    default:
      return false;
  }
}

bool e2sm_kpm_du_meas_provider_impl::ue_satisfies_test_cond(du_ue_index_t                       ue_index,
                                                            const asn1::e2sm::test_cond_info_s& test_cond_info,
                                                            const kpm_du_drb_classes&           drbs) const
{
  // A condition that is not evaluated matches no UE. The subscription procedure does not admit it.
  if (not test_cond_info.test_expr_present or not test_cond_info.test_value_present) {
    return false;
  }
  const auto type = test_cond_info.test_type.type();
  if (type == test_cond_type_c::types_opts::five_qi or type == test_cond_type_c::types_opts::snssai) {
    if (pdcp_source == nullptr) {
      return false;
    }
    // A UE satisfies the condition when one of its DRBs does.
    const uint32_t first = kpm_du_drb_key(static_cast<uint16_t>(ue_index), 0);
    for (auto it = drbs.lower_bound(first); it != drbs.end() and (it->first >> 8U) == ue_index; ++it) {
      const kpm_drb_class& drb = it->second;
      if (type == test_cond_type_c::types_opts::five_qi) {
        if (satisfies_expression(drb.five_qi, test_cond_info)) {
          return true;
        }
        continue;
      }
      if (test_cond_info.test_value.type() != test_cond_value_c::types_opts::value_oct_s or
          test_cond_info.test_expr != test_cond_expression_opts::equal) {
        return false;
      }
      const auto&    value = test_cond_info.test_value.value_oct_s();
      const uint32_t sd =
          value.size() == 4 ? (uint32_t{value[1]} << 16U) | (uint32_t{value[2]} << 8U) | value[3] : kpm_no_sd;
      if (value.size() >= 1 and value[0] == drb.sst and sd == drb.sd) {
        return true;
      }
    }
    return false;
  }
  if (type != test_cond_type_c::types_opts::cqi) {
    return false;
  }
  auto ue_it = std::find_if(last_ue_metrics.begin(), last_ue_metrics.end(), [ue_index](const scheduler_ue_metrics& m) {
    return m.ue_index == ue_index;
  });
  if (ue_it == last_ue_metrics.end() or ue_it->cqi_stats.get_nof_observations() == 0) {
    return false;
  }
  return satisfies_expression(std::round(ue_it->cqi_stats.get_mean()), test_cond_info);
}

template <typename CondList, typename CondEvaluator>
void e2sm_kpm_du_meas_provider_impl::collect_matching_ues(const CondList&                   cond_list,
                                                          const CondEvaluator&              satisfies,
                                                          std::vector<asn1::e2sm::ue_id_c>& ues) const
{
  // The UEs with DRBs: those that reported RLC metrics, and those whose DRBs the DU stated on seam bearer.identity.
  const kpm_du_drb_classes drbs = pdcp_source != nullptr ? pdcp_source->read_du_drbs() : kpm_du_drb_classes{};
  std::set<uint16_t>       candidates;
  for (const auto& drb : drb_rlc_metrics) {
    candidates.insert(static_cast<uint16_t>(drb.first >> 8U));
  }
  for (const auto& drb : drbs) {
    candidates.insert(static_cast<uint16_t>(drb.first >> 8U));
  }
  for (const uint16_t candidate : candidates) {
    du_ue_index_t ue_index = to_du_ue_index(candidate);

    // The conditions are combined in list order. A condition that carries the logical OR flag is combined by OR with
    // the next one, and by AND otherwise.
    bool matches      = true;
    bool or_with_next = false;
    for (unsigned i = 0, e = cond_list.size(); i != e; ++i) {
      const bool satisfied = satisfies(ue_index, cond_list[i], drbs);
      if (i == 0) {
        matches = satisfied;
      } else {
        matches = or_with_next ? (matches or satisfied) : (matches and satisfied);
      }
      or_with_next = cond_list[i].lc_or_present;
    }
    if (not matches) {
      continue;
    }

    std::optional<gnb_cu_ue_f1ap_id_t> gnb_cu_ue_f1ap_id = f1ap_ue_id_provider.get_gnb_cu_ue_f1ap_id(ue_index);
    if (not gnb_cu_ue_f1ap_id.has_value()) {
      continue;
    }
    ue_id_c        ueid;
    ue_id_gnb_du_s ueid_gnb_du{};
    ueid_gnb_du.gnb_cu_ue_f1ap_id = to_underlying(gnb_cu_ue_f1ap_id.value());
    ueid_gnb_du.ran_ue_id_present = false;
    ueid.set_gnb_du_ue_id()       = ueid_gnb_du;
    ues.push_back(ueid);
  }
}

bool e2sm_kpm_du_meas_provider_impl::get_ues_matching_test_conditions(
    const asn1::e2sm::matching_cond_list_l& matching_cond_list,
    std::vector<asn1::e2sm::ue_id_c>&       ues)
{
  collect_matching_ues(
      matching_cond_list,
      [this](du_ue_index_t ue_index, const matching_cond_item_s& cond, const kpm_du_drb_classes& drbs) {
        // A label condition selects a sub-counter of the measurement and not a UE.
        if (cond.matching_cond_choice.type() != matching_cond_item_choice_c::types_opts::test_cond_info) {
          return true;
        }
        return ue_satisfies_test_cond(ue_index, cond.matching_cond_choice.test_cond_info(), drbs);
      },
      ues);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_ues_matching_test_conditions(
    const asn1::e2sm::matching_ue_cond_per_sub_list_l& matching_ue_cond_list,
    std::vector<asn1::e2sm::ue_id_c>&                  ues)
{
  collect_matching_ues(
      matching_ue_cond_list,
      [this](du_ue_index_t ue_index, const matching_ue_cond_per_sub_item_s& cond, const kpm_du_drb_classes& drbs) {
        return ue_satisfies_test_cond(ue_index, cond.test_cond_info, drbs);
      },
      ues);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_meas_data(const asn1::e2sm::meas_type_c&               meas_type,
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
  metric_meas_getter_func = it->second.func;
  ocudu_assert(metric_meas_getter_func != nullptr, "Metric getter function cannot be empty.");
  return (this->*metric_meas_getter_func)(label_info_list, ues, cell_global_id, items);
}

const scheduler_ue_metrics* e2sm_kpm_du_meas_provider_impl::find_ue_metrics(const asn1::e2sm::ue_id_c& ue)
{
  if (ue.type().value != asn1::e2sm::ue_id_c::types::gnb_du_ue_id) {
    return nullptr;
  }
  const du_ue_index_t ue_index =
      f1ap_ue_id_provider.get_ue_index(int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id));
  if (ue_index == INVALID_DU_UE_INDEX) {
    return nullptr;
  }
  // The scheduler lists the UEs of the cell in an order of its own: a UE is found by its index, never by its position.
  const auto it = std::find_if(last_ue_metrics.begin(),
                               last_ue_metrics.end(),
                               [ue_index](const scheduler_ue_metrics& m) { return m.ue_index == ue_index; });
  return it == last_ue_metrics.end() ? nullptr : &*it;
}

bool e2sm_kpm_du_meas_provider_impl::handle_no_meas_data_available(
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

bool e2sm_kpm_du_meas_provider_impl::get_prb_avail_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                      const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                      const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                      std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  bool meas_collected = false;
  // Cell-level metric: available without UEs.
  if (nof_cell_prbs == 0) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: RRU.PrbAvailDl supports only NO_LABEL label.");
    return meas_collected;
  }
  unsigned sum_dl_prbs_used = std::accumulate(
      last_ue_metrics.begin(), last_ue_metrics.end(), 0u, [](unsigned sum, const scheduler_ue_metrics& metric) {
        return sum + metric.tot_pdsch_prbs_used;
      });
  int mean_dl_prbs_used = nof_dl_slots > 0 ? static_cast<int>(sum_dl_prbs_used / nof_dl_slots) : 0;

  if (not ues.empty()) {
    // A count of the cell is not the measurement of a UE.
    for (size_t i = 0; i != ues.size(); ++i) {
      items.emplace_back().set_no_value();
    }
    return true;
  }
  meas_record_item_c meas_record_item;
  meas_record_item.set_integer() = std::max(static_cast<int>(nof_cell_prbs) - mean_dl_prbs_used, 0);
  items.push_back(meas_record_item);
  meas_collected = true;

  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_avail_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                      const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                      const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                      std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  bool meas_collected = false;
  // Cell-level metric: available without UEs.
  if (nof_cell_prbs == 0) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: RRU.PrbAvailUl supports only NO_LABEL label.");
    return meas_collected;
  }
  unsigned sum_ul_prbs_used = std::accumulate(
      last_ue_metrics.begin(), last_ue_metrics.end(), 0u, [](unsigned sum, const scheduler_ue_metrics& metric) {
        return sum + metric.tot_pusch_prbs_used;
      });
  int mean_ul_prbs_used = nof_ul_slots > 0 ? static_cast<int>(sum_ul_prbs_used / nof_ul_slots) : 0;

  if (not ues.empty()) {
    // A count of the cell is not the measurement of a UE.
    for (size_t i = 0; i != ues.size(); ++i) {
      items.emplace_back().set_no_value();
    }
    return true;
  }
  meas_record_item_c meas_record_item;
  meas_record_item.set_integer() = std::max(static_cast<int>(nof_cell_prbs) - mean_ul_prbs_used, 0);
  items.push_back(meas_record_item);
  meas_collected = true;

  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_used_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                     const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                     const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                     std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_prb_slices(true, label_info_list, ues, items);
    return true;
  }
  bool meas_collected = false;
  if (last_ue_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: RRU.PrbUsedDl supports only NO_LABEL label.");
    return meas_collected;
  }

  if (ues.empty()) {
    unsigned sum_dl_prbs = std::accumulate(
        last_ue_metrics.begin(), last_ue_metrics.end(), 0u, [](unsigned sum, const scheduler_ue_metrics& metric) {
          return sum + metric.tot_pdsch_prbs_used;
        });
    double             dl_prbs_used = nof_dl_slots > 0 ? sum_dl_prbs / nof_dl_slots : 0;
    meas_record_item_c meas_record_item;
    meas_record_item.set_integer() = dl_prbs_used;
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  for (auto& ue : ues) {
    const scheduler_ue_metrics* ue_metrics = find_ue_metrics(ue);
    meas_record_item_c          meas_record_item;
    if (ue_metrics != nullptr) {
      unsigned ue_mean_dl_prbs_used  = nof_dl_slots > 0 ? ue_metrics->tot_pdsch_prbs_used / nof_dl_slots : 0;
      meas_record_item.set_integer() = ue_mean_dl_prbs_used;
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_used_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                     const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                     const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                     std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_prb_slices(false, label_info_list, ues, items);
    return true;
  }
  bool meas_collected = false;
  if (last_ue_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: RRU.PrbUsedUl supports only NO_LABEL label.");
    return meas_collected;
  }

  if (ues.empty()) {
    unsigned sum_ul_prbs = std::accumulate(
        last_ue_metrics.begin(), last_ue_metrics.end(), 0u, [](unsigned sum, const scheduler_ue_metrics& metric) {
          return sum + metric.tot_pusch_prbs_used;
        });
    double             ul_prbs_used = nof_ul_slots > 0 ? sum_ul_prbs / nof_ul_slots : 0;
    meas_record_item_c meas_record_item;
    meas_record_item.set_integer() = ul_prbs_used;
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  for (auto& ue : ues) {
    const scheduler_ue_metrics* ue_metrics = find_ue_metrics(ue);
    meas_record_item_c          meas_record_item;
    if (ue_metrics != nullptr) {
      unsigned ue_mean_ul_prbs_used  = nof_ul_slots > 0 ? ue_metrics->tot_pusch_prbs_used / nof_ul_slots : 0;
      meas_record_item.set_integer() = ue_mean_ul_prbs_used;
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_use_perc_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                         const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                         const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                         std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  bool meas_collected = false;
  if (ues.empty() and collected_slot_stream(slot_source::prb) != nullptr) {
    // The stream measures the usage of the slots of its report from the slot snapshots of the scheduler.
    push_prb_usage(true, items);
    return true;
  }
  if (last_ue_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: RRU.PrbTotDl supports only NO_LABEL label.");
    return meas_collected;
  }

  if (ues.empty()) {
    unsigned sum_dl_prbs_used = std::accumulate(
        last_ue_metrics.begin(), last_ue_metrics.end(), 0u, [](unsigned sum, const scheduler_ue_metrics& metric) {
          return sum + metric.tot_pdsch_prbs_used;
        });
    double             mean_dl_prbs_used = nof_dl_slots > 0 ? sum_dl_prbs_used / nof_dl_slots : 0;
    meas_record_item_c meas_record_item;
    meas_record_item.set_integer() = nof_cell_prbs > 0 ? mean_dl_prbs_used * 100 / nof_cell_prbs : 0;
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  for (auto& ue : ues) {
    const scheduler_ue_metrics* ue_metrics = find_ue_metrics(ue);
    meas_record_item_c          meas_record_item;
    if (ue_metrics != nullptr) {
      unsigned ue_mean_dl_prbs_used  = nof_dl_slots > 0 ? ue_metrics->tot_pdsch_prbs_used / nof_dl_slots : 0;
      meas_record_item.set_integer() = nof_cell_prbs > 0 ? ue_mean_dl_prbs_used * 100 / nof_cell_prbs : 0;
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_prb_use_perc_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                         const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                         const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                         std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  bool meas_collected = false;
  if (ues.empty() and collected_slot_stream(slot_source::prb) != nullptr) {
    // The stream measures the usage of the slots of its report from the slot snapshots of the scheduler.
    push_prb_usage(false, items);
    return true;
  }
  if (last_ue_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }
  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: RRU.PrbTotUl supports only NO_LABEL label.");
    return meas_collected;
  }
  if (ues.empty()) {
    unsigned sum_ul_prbs_used = std::accumulate(
        last_ue_metrics.begin(), last_ue_metrics.end(), 0u, [](unsigned sum, const scheduler_ue_metrics& metric) {
          return sum + metric.tot_pusch_prbs_used;
        });
    double             mean_ul_prbs_used = nof_ul_slots > 0 ? sum_ul_prbs_used / nof_ul_slots : 0;
    meas_record_item_c meas_record_item;
    meas_record_item.set_integer() = nof_cell_prbs > 0 ? mean_ul_prbs_used * 100 / nof_cell_prbs : 0;
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  for (auto& ue : ues) {
    const scheduler_ue_metrics* ue_metrics = find_ue_metrics(ue);
    meas_record_item_c          meas_record_item;
    if (ue_metrics != nullptr) {
      unsigned ue_mean_ul_prbs_used  = nof_ul_slots > 0 ? ue_metrics->tot_pusch_prbs_used / nof_ul_slots : 0;
      meas_record_item.set_integer() = nof_cell_prbs > 0 ? ue_mean_ul_prbs_used * 100 / nof_cell_prbs : 0;
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  return meas_collected;
}
bool e2sm_kpm_du_meas_provider_impl::get_delay_ul(const asn1::e2sm::label_info_list_l          label_info_list,
                                                  const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                  const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                  std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  bool meas_collected = false;
  if (last_ue_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::no_value);
  }

  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.AirIfDelayUl supports only NO_LABEL label.");
    return meas_collected;
  }

  if (ues.empty()) {
    // TS 28.552, Section 5.1.1.1.3: the arithmetic mean over the packets of the cell. The delay of a UE is its mean
    // over its UL CRC indications, so it weighs as many as it has. A UE without CRC indications has no delay.
    double   sum_ul_delay_ms = 0;
    uint64_t nof_crcs        = 0;
    for (const scheduler_ue_metrics& metric : last_ue_metrics) {
      const uint64_t weight = uint64_t(metric.ul_nof_ok) + metric.ul_nof_nok;
      if (not metric.avg_crc_delay_ms.has_value() or weight == 0) {
        continue;
      }
      sum_ul_delay_ms += static_cast<double>(*metric.avg_crc_delay_ms) * weight;
      nof_crcs += weight;
    }
    meas_record_item_c meas_record_item;
    if (nof_crcs != 0) {
      meas_record_item.set_real().value = sum_ul_delay_ms / nof_crcs * 10; // unit is 0.1ms
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  for (auto& ue : ues) {
    const scheduler_ue_metrics* ue_metrics = find_ue_metrics(ue);
    meas_record_item_c          meas_record_item;
    if (ue_metrics != nullptr) {
      if (ue_metrics->avg_crc_delay_ms.has_value()) {
        meas_record_item.set_real().value = (ue_metrics->avg_crc_delay_ms.value() * 10); // unit is 0.1ms
      } else {
        meas_record_item.set_no_value();
      }
    } else {
      meas_record_item.set_no_value();
    }
    items.push_back(meas_record_item);
    meas_collected = true;
  }

  return meas_collected;
}

double e2sm_kpm_du_meas_provider_impl::bytes_to_kbits(double value)
{
  constexpr unsigned nof_bits_per_byte = 8;
  return (nof_bits_per_byte * value / 1e3);
}

bool e2sm_kpm_du_meas_provider_impl::get_drb_dl_mean_throughput(const asn1::e2sm::label_info_list_l     label_info_list,
                                                                const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                                std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_ue_thp(true, label_info_list, ues, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_drb_ul_mean_throughput(const asn1::e2sm::label_info_list_l     label_info_list,
                                                                const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                                std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_ue_thp(false, label_info_list, ues, items);
  return true;
}

void e2sm_kpm_du_meas_provider_impl::push_ue_thp(bool                                    is_dl,
                                                 const label_info_list_l&                labels,
                                                 const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                 std::vector<meas_record_item_c>&        items)
{
  const sched_counters     window = sched_window();
  const kpm_du_drb_classes drbs   = pdcp_source != nullptr ? pdcp_source->read_du_drbs() : kpm_du_drb_classes{};
  const std::vector<const meas_label_s*> label_list = labels_or_no_label(labels);
  // A UE is selected by a label of a 5QI or an S-NSSAI when one of its DRBs is of that class, by a label of a PLMN when
  // the cells of the DU serve it.
  const auto selects = [&](const kpm_label_filter& filter, du_ue_index_t ue_index) {
    if (filter.plmn_bcd.has_value() and filter.plmn_bcd != plmn_bcd) {
      return false;
    }
    if (not filter.sst.has_value() and not filter.five_qi.has_value()) {
      return true;
    }
    for (auto it = drbs.lower_bound(kpm_du_drb_key(ue_index, 0)); it != drbs.end() and (it->first >> 8U) == ue_index;
         ++it) {
      if (filter.selects(it->second, plmn_bcd)) {
        return true;
      }
    }
    return false;
  };
  // TS 28.552, Section 5.1.1.3.1: the sum of the volumes over the sum of the times, times 1000, in kbit/s; 0 when no
  // UE has a burst time.
  const auto make_item = [](uint64_t bits, uint64_t us) {
    meas_record_item_c item;
    item.set_real().value = us == 0 ? 0.0 : static_cast<double>(bits) * 1e3 / static_cast<double>(us);
    return item;
  };
  const auto volume = [is_dl](const ue_thp_counters& c) { return is_dl ? c.dl_bits : c.ul_bits; };
  const auto time   = [is_dl](const ue_thp_counters& c) { return is_dl ? c.dl_us : c.ul_us; };

  if (ues.empty()) {
    for (const meas_label_s* label : label_list) {
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      if (not filter.has_value()) {
        items.emplace_back().set_no_value();
        continue;
      }
      uint64_t bits = 0;
      uint64_t us   = 0;
      for (const auto& [ue_index, counters] : window.ue_thp) {
        if (selects(*filter, ue_index)) {
          bits += volume(counters);
          us += time(counters);
        }
      }
      items.push_back(make_item(bits, us));
    }
    return;
  }
  for (const auto& ue : ues) {
    const du_ue_index_t ue_index = ue_index_of(ue);
    const auto          it       = window.ue_thp.find(ue_index);
    for (const meas_label_s* label : label_list) {
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      if (it == window.ue_thp.end() or not filter.has_value()) {
        // A UE that the scheduler metrics do not hold has no value.
        items.emplace_back().set_no_value();
      } else if (selects(*filter, ue_index)) {
        items.push_back(make_item(volume(it->second), time(it->second)));
      } else {
        items.push_back(make_item(0, 0));
      }
    }
  }
}

namespace {

/// \brief SDUs counted by the DL packet drop rate in gNB-DU (TS 28.552, 5.1.3.2.2).
///
/// The SDUs that entered the RLC are the SDUs it queued plus the SDUs that it dropped because its queue was full; the
/// dropped ones are those plus the SDUs that PDCP had it discard.
struct rlc_drop_count {
  uint64_t nof_dropped = 0;
  uint64_t nof_in      = 0;

  void operator()(const rlc_metrics& metric)
  {
    nof_dropped += uint64_t(metric.tx.tx_high.num_dropped_sdus) + metric.tx.tx_high.num_discarded_sdus;
    nof_in += uint64_t(metric.tx.tx_high.num_sdus) + metric.tx.tx_high.num_dropped_sdus;
  }

  /// The drop rate is the fraction of the SDUs that entered multiplied by 1e6.
  int64_t rate() const
  {
    return nof_in == 0 ? 0 : static_cast<int64_t>(std::min(nof_dropped * 1000000U / nof_in, uint64_t(1000000)));
  }
};

} // namespace

bool e2sm_kpm_du_meas_provider_impl::get_drb_rlc_packet_drop_rate_dl(
    const asn1::e2sm::label_info_list_l          label_info_list,
    const std::vector<asn1::e2sm::ue_id_c>&      ues,
    const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
    std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_rlc_labelled(rlc_meas::drop_rate_dl, label_info_list, ues, items);
    return true;
  }
  if (drb_rlc_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::no_value);
  }

  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.RlcPacketDropRateDl supports only NO_LABEL label.");
    return false;
  }

  if (cell_global_id.has_value()) {
    logger.debug("Metric: DRB.RlcPacketDropRateDl currently does not support cell_global_id filter.");
  }

  if (ues.empty()) {
    // E2 level measurements: the SDUs of every UE.
    rlc_drop_count count;
    for_each_rlc_report(std::nullopt, [&count](const rlc_metrics& metric) { count(metric); });
    meas_record_item_c meas_record_item;
    meas_record_item.set_integer() = count.rate();
    items.push_back(meas_record_item);
    return true;
  }

  // UE level measurements.
  for (const auto& ue : ues) {
    meas_record_item_c  meas_record_item;
    gnb_cu_ue_f1ap_id_t gnb_cu_ue_f1ap_id = int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
    uint32_t            ue_idx            = f1ap_ue_id_provider.get_ue_index(gnb_cu_ue_f1ap_id);
    if (not has_rlc_reports(ue_idx)) {
      meas_record_item.set_no_value();
    } else {
      rlc_drop_count count;
      for_each_rlc_report(ue_idx, [&count](const rlc_metrics& metric) { count(metric); });
      meas_record_item.set_integer() = count.rate();
    }
    items.push_back(meas_record_item);
  }
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_drb_rlc_sdu_transmitted_volume_dl(
    const asn1::e2sm::label_info_list_l          label_info_list,
    const std::vector<asn1::e2sm::ue_id_c>&      ues,
    const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
    std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_rlc_labelled(rlc_meas::volume_dl, label_info_list, ues, items);
    return true;
  }
  bool meas_collected = false;
  if (drb_rlc_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }

  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.RlcSduTransmittedVolumeDL supports only NO_LABEL label.");
    return false;
  }

  if (cell_global_id.has_value()) {
    logger.debug("Metric: DRB.RlcSduTransmittedVolumeDL currently does not support cell_global_id filter.");
  }

  if (ues.empty()) {
    // E2 level measurements.
    meas_record_item_c meas_record_item;
    uint64_t           total_tx_num_sdu_bytes = 0;
    for_each_rlc_report(std::nullopt, [&total_tx_num_sdu_bytes](const rlc_metrics& metric) {
      total_tx_num_sdu_bytes += metric.tx.tx_high.num_sdu_bytes;
    });
    meas_record_item.set_integer() = total_tx_num_sdu_bytes * 8 / 1000; // unit is kbit
    items.push_back(meas_record_item);
    meas_collected = true;
  } else {
    // UE level measurements.
    for (auto& ue : ues) {
      meas_record_item_c  meas_record_item;
      gnb_cu_ue_f1ap_id_t gnb_cu_ue_f1ap_id = int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
      uint32_t            ue_idx            = f1ap_ue_id_provider.get_ue_index(gnb_cu_ue_f1ap_id);
      if (not has_rlc_reports(ue_idx)) {
        meas_record_item.set_no_value();
        items.push_back(meas_record_item);
        meas_collected = true;
        continue;
      }
      // 64-bit: the bits of a report do not fit an int above 268 MB.
      uint64_t num_sdu_bytes = 0;
      for_each_rlc_report(
          ue_idx, [&num_sdu_bytes](const rlc_metrics& metric) { num_sdu_bytes += metric.tx.tx_high.num_sdu_bytes; });
      meas_record_item.set_integer() = num_sdu_bytes * 8 / 1000; // unit is kbit
      items.push_back(meas_record_item);
      meas_collected = true;
    }
  }
  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_drb_rlc_sdu_transmitted_volume_ul(
    const asn1::e2sm::label_info_list_l          label_info_list,
    const std::vector<asn1::e2sm::ue_id_c>&      ues,
    const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
    std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_rlc_labelled(rlc_meas::volume_ul, label_info_list, ues, items);
    return true;
  }
  bool meas_collected = false;
  if (drb_rlc_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::integer);
  }

  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.RlcSduTransmittedVolumeUL supports only NO_LABEL label.");
    return meas_collected;
  }

  if (cell_global_id.has_value()) {
    logger.debug("Metric: DRB.RlcSduTransmittedVolumeUL currently does not support cell_global_id filter.");
  }

  if (ues.empty()) {
    // E2 level measurements.
    meas_record_item_c meas_record_item;
    uint64_t           total_rx_num_sdu_bytes = 0;
    for_each_rlc_report(std::nullopt, [&total_rx_num_sdu_bytes](const rlc_metrics& metric) {
      total_rx_num_sdu_bytes += metric.rx.num_sdu_bytes;
    });
    meas_record_item.set_integer() = total_rx_num_sdu_bytes * 8 / 1000; // unit is kbit
    items.push_back(meas_record_item);
    meas_collected = true;
  } else {
    // UE level measurements.
    for (auto& ue : ues) {
      meas_record_item_c  meas_record_item;
      gnb_cu_ue_f1ap_id_t gnb_cu_ue_f1ap_id = int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
      uint32_t            ue_idx            = f1ap_ue_id_provider.get_ue_index(gnb_cu_ue_f1ap_id);
      if (not has_rlc_reports(ue_idx)) {
        meas_record_item.set_no_value();
        items.push_back(meas_record_item);
        meas_collected = true;
        continue;
      }
      // 64-bit: the bits of a report do not fit an int above 268 MB.
      uint64_t num_sdu_bytes = 0;
      for_each_rlc_report(ue_idx,
                          [&num_sdu_bytes](const rlc_metrics& metric) { num_sdu_bytes += metric.rx.num_sdu_bytes; });
      meas_record_item.set_integer() = num_sdu_bytes * 8 / 1000; // unit is kbit
      items.push_back(meas_record_item);
      meas_collected = true;
    }
  }
  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_drb_dl_rlc_sdu_latency(const asn1::e2sm::label_info_list_l     label_info_list,
                                                                const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                                std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_rlc_labelled(rlc_meas::sdu_delay_dl, label_info_list, ues, items);
    return true;
  }
  bool meas_collected = false;
  if (drb_rlc_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::no_value);
  }

  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.RlcSduDelayDl supports only NO_LABEL label.");
    return meas_collected;
  }

  if (ues.empty()) {
    // TS 28.552, Section 5.1.3.3.3: the sum of the delays of the SDUs over their number, over all the UEs.
    meas_record_item_c meas_record_item;
    uint64_t           tot_num_of_pulled_sdus = 0;
    uint64_t           tot_sum_sdu_latency_us = 0;
    for_each_rlc_report(std::nullopt, [&](const rlc_metrics& metric) {
      tot_num_of_pulled_sdus += metric.tx.tx_low.num_of_pulled_sdus;
      tot_sum_sdu_latency_us += metric.tx.tx_low.sum_sdu_latency_us;
    });
    if (tot_num_of_pulled_sdus != 0 and tot_sum_sdu_latency_us != 0) {
      float av_ue_sdu_latency_ms =
          (static_cast<double>(tot_sum_sdu_latency_us) / tot_num_of_pulled_sdus) / 100; // Unit is 0.1 ms.
      av_ue_sdu_latency_ms       = std::round(av_ue_sdu_latency_ms * 10.0f) / 10.0f;
      meas_record_item.set_real();
      meas_record_item.real().value = av_ue_sdu_latency_ms;
      items.push_back(meas_record_item);
      meas_collected = true;
    } else {
      meas_record_item.set_no_value();
      items.push_back(meas_record_item);
      meas_collected = true;
      return meas_collected;
    }
  } else {
    for (auto& ue : ues) {
      meas_record_item_c  meas_record_item;
      gnb_cu_ue_f1ap_id_t gnb_cu_ue_f1ap_id = int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
      uint32_t            ue_idx            = f1ap_ue_id_provider.get_ue_index(gnb_cu_ue_f1ap_id);
      if (not has_rlc_reports(ue_idx)) {
        meas_record_item.set_no_value();
        items.push_back(meas_record_item);
        meas_collected = true;
        continue;
      }
      // The delays are summed over the SDUs that the MAC pulled, not over those that entered the RLC.
      uint64_t tot_sdu_latency_us = 0;
      uint64_t tot_num_sdus       = 0;
      for_each_rlc_report(ue_idx, [&](const rlc_metrics& metric) {
        tot_sdu_latency_us += metric.tx.tx_low.sum_sdu_latency_us;
        tot_num_sdus += metric.tx.tx_low.num_of_pulled_sdus;
      });
      if (tot_sdu_latency_us && tot_num_sdus) {
        float av_ue_sdu_latency_ms = (static_cast<double>(tot_sdu_latency_us) / tot_num_sdus) / 100; // Unit is 0.1 ms.
        av_ue_sdu_latency_ms       = std::round(av_ue_sdu_latency_ms * 10.0f) / 10.0f;
        meas_record_item.set_real();
        meas_record_item.real().value = av_ue_sdu_latency_ms;
        items.push_back(meas_record_item);
        meas_collected = true;
      } else {
        meas_record_item.set_no_value();
        items.push_back(meas_record_item);
        meas_collected = true;
      }
    }
  }
  return meas_collected;
}

bool e2sm_kpm_du_meas_provider_impl::get_drb_ul_rlc_sdu_latency(const asn1::e2sm::label_info_list_l     label_info_list,
                                                                const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                                std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  if (not kpm_is_no_label_list(label_info_list)) {
    push_rlc_labelled(rlc_meas::delay_ul, label_info_list, ues, items);
    return true;
  }
  bool meas_collected = false;
  if (drb_rlc_metrics.empty()) {
    return handle_no_meas_data_available(ues, items, asn1::e2sm::meas_record_item_c::types::options::no_value);
  }

  if ((label_info_list.size() > 1 or
       (label_info_list.size() == 1 and not label_info_list[0].meas_label.no_label_present))) {
    logger.debug("Metric: DRB.RlcDelayUl supports only NO_LABEL label.");
    return meas_collected;
  }

  if (ues.empty()) {
    // The arithmetic mean over the SDUs of all the UEs, as TS 28.552, Section 5.1.3.3.3, states it for the DL.
    meas_record_item_c meas_record_item;
    uint64_t           tot_num_sdus       = 0;
    uint64_t           tot_sdu_latency_us = 0;
    for_each_rlc_report(std::nullopt, [&](const rlc_metrics& metric) {
      tot_num_sdus += metric.rx.num_sdus;
      tot_sdu_latency_us += metric.rx.sdu_latency_us;
    });
    if (tot_num_sdus != 0 and tot_sdu_latency_us != 0) {
      meas_record_item.set_real();
      meas_record_item.real().value = (static_cast<double>(tot_sdu_latency_us) / tot_num_sdus) / 100; // Unit is 0.1ms.
      items.push_back(meas_record_item);
      meas_collected = true;
    } else {
      meas_record_item.set_no_value();
      items.push_back(meas_record_item);
      meas_collected = true;
      return meas_collected;
    }
  } else {
    for (auto& ue : ues) {
      meas_record_item_c  meas_record_item;
      gnb_cu_ue_f1ap_id_t gnb_cu_ue_f1ap_id = int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
      uint32_t            ue_idx            = f1ap_ue_id_provider.get_ue_index(gnb_cu_ue_f1ap_id);
      if (not has_rlc_reports(ue_idx)) {
        meas_record_item.set_no_value();
        items.push_back(meas_record_item);
        meas_collected = true;
        continue;
      }
      uint64_t tot_sdu_latency_us = 0;
      uint64_t tot_num_sdus       = 0;
      for_each_rlc_report(ue_idx, [&](const rlc_metrics& metric) {
        tot_sdu_latency_us += metric.rx.sdu_latency_us;
        tot_num_sdus += metric.rx.num_sdus;
      });
      if (tot_sdu_latency_us && tot_num_sdus) {
        meas_record_item.set_real();
        meas_record_item.real().value =
            (static_cast<double>(tot_sdu_latency_us) / tot_num_sdus) / 100; // Unit is 0.1ms.
        items.push_back(meas_record_item);
        meas_collected = true;
      } else {
        meas_record_item.set_no_value();
        items.push_back(meas_record_item);
        meas_collected = true;
      }
    }
  }
  return meas_collected;
}

du_ue_index_t e2sm_kpm_du_meas_provider_impl::ue_index_of(const asn1::e2sm::ue_id_c& ue)
{
  if (ue.type().value != asn1::e2sm::ue_id_c::types::gnb_du_ue_id) {
    return INVALID_DU_UE_INDEX;
  }
  return f1ap_ue_id_provider.get_ue_index(int_to_gnb_cu_ue_f1ap_id(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id));
}

void e2sm_kpm_du_meas_provider_impl::push_pdcp(pdcp_meas                               meas,
                                               const label_info_list_l&                labels,
                                               const std::vector<asn1::e2sm::ue_id_c>& ues,
                                               std::vector<meas_record_item_c>&        items)
{
  const slot_stream* stream = nullptr;
  if (collected_stream.has_value() and slot_streams.at(*collected_stream).holds_pdcp) {
    stream = &slot_streams.at(*collected_stream);
  }
  auto make_item = [meas](const kpm_l2_counters& c, std::optional<uint32_t> bin) {
    meas_record_item_c item;
    item.set_no_value();
    switch (meas) {
      case pdcp_meas::sdu_delay_dl:
        // Unit is 0.1 ms, as per TS 28.552, Section 5.1.3.3.1.
        if (c.dl_delay_count != 0) {
          item.set_real().value = static_cast<double>(c.dl_delay_sum_ns) / c.dl_delay_count / 1e5;
        }
        break;
      case pdcp_meas::sdu_delay_dl_dist:
        // SDUs whose delay falls in the bin, as per TS 28.552, Section 5.1.3.3.4.
        if (bin.has_value() and *bin >= 1 and *bin <= c.dl_delay_hist.size()) {
          item.set_integer() = c.dl_delay_hist[*bin - 1];
        }
        break;
      case pdcp_meas::sdu_volume_dl:
        // Unit is kbit: E2SM-KPM, Section 7.9.1, replaces the Mbit of TS 28.552, Section 5.1.2.1.1.1, with kbit.
        item.set_integer() = c.dl_sdu_bytes * 8 / 1000;
        break;
      case pdcp_meas::sdu_volume_ul:
        item.set_integer() = c.ul_sdu_bytes * 8 / 1000;
        break;
      case pdcp_meas::drop_rate_dl:
        // Fraction of the DL SDUs dropped before the F1-U, multiplied by 1e6, as per TS 28.552, Section 5.1.3.2.1.
        if (c.dl_sdus != 0) {
          item.set_integer() = c.dl_dropped_sdus * 1000000 / c.dl_sdus;
        }
        break;
      case pdcp_meas::loss_rate_ul:
        // Fraction of the UL SDUs lost, multiplied by 1e6, as per TS 28.552, Section 5.1.3.1.1.
        if (c.ul_pdus + c.ul_lost_pdus != 0) {
          item.set_integer() = c.ul_lost_pdus * 1000000 / (c.ul_pdus + c.ul_lost_pdus);
        }
        break;
    }
    return item;
  };
  // Counters of the window of the stream, from a cumulative map entry and its baseline.
  auto window_of = [](const auto& now_map, const auto& before_map, const auto& key) -> std::optional<kpm_l2_counters> {
    const auto now = now_map.find(key);
    if (now == now_map.end()) {
      return std::nullopt;
    }
    const auto before = before_map.find(key);
    return before == before_map.end() ? now->second : now->second - before->second;
  };
  const std::vector<const meas_label_s*> label_list     = labels_or_no_label(labels);
  auto                                   push_no_values = [&items, &label_list]() {
    for (size_t i = 0; i != label_list.size(); ++i) {
      items.emplace_back().set_no_value();
    }
  };

  if (ues.empty()) {
    if (stream == nullptr) {
      push_no_values();
      return;
    }
    for (const meas_label_s* label : label_list) {
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      if (not filter.has_value()) {
        items.emplace_back().set_no_value();
        continue;
      }
      if ((kpm_label_mask(*label) & selection_labels) == 0) {
        items.push_back(make_item(collected_pdcp.node - stream->pdcp_baseline.node, filter->dist_bin_x));
        continue;
      }
      // The DRBs of the classes that the label selects.
      kpm_l2_counters window;
      for (const auto& [cls, now] : collected_pdcp.classes) {
        if (filter->selects(cls, plmn_bcd)) {
          window += *window_of(collected_pdcp.classes, stream->pdcp_baseline.classes, cls);
        }
      }
      items.push_back(make_item(window, filter->dist_bin_x));
    }
    return;
  }
  for (const auto& ue : ues) {
    const du_ue_index_t ue_index = stream != nullptr ? ue_index_of(ue) : INVALID_DU_UE_INDEX;
    const auto          key      = static_cast<uint16_t>(ue_index);
    if (ue_index == INVALID_DU_UE_INDEX or collected_pdcp.ues.count(key) == 0) {
      // A UE without PDCP records has no value.
      push_no_values();
      continue;
    }
    for (const meas_label_s* label : label_list) {
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      if (not filter.has_value()) {
        items.emplace_back().set_no_value();
        continue;
      }
      if ((kpm_label_mask(*label) & selection_labels) == 0) {
        items.push_back(make_item(*window_of(collected_pdcp.ues, stream->pdcp_baseline.ues, key), filter->dist_bin_x));
        continue;
      }
      kpm_l2_counters window;
      for (auto it = collected_pdcp.ue_classes.lower_bound({key, kpm_drb_class{0, 0, 0}});
           it != collected_pdcp.ue_classes.end() and it->first.first == key;
           ++it) {
        if (filter->selects(it->first.second, plmn_bcd)) {
          window += *window_of(collected_pdcp.ue_classes, stream->pdcp_baseline.ue_classes, it->first);
        }
      }
      items.push_back(make_item(window, filter->dist_bin_x));
    }
  }
}

namespace {

/// Sums of the RLC metrics of a set of DRBs, over the reports of each DRB that the provider keeps.
struct rlc_drb_sums {
  /// SDU bytes transmitted and received.
  uint64_t dl_sdu_bytes = 0;
  uint64_t ul_sdu_bytes = 0;
  /// SDUs dropped and SDUs that entered the RLC, as TS 28.552 5.1.3.2.2 counts them.
  uint64_t nof_dropped = 0;
  uint64_t nof_in      = 0;
  /// Delays of the DL SDUs pulled by the MAC and of the UL SDUs delivered.
  uint64_t dl_latency_us = 0;
  uint64_t dl_sdus       = 0;
  uint64_t ul_latency_us = 0;
  uint64_t ul_sdus       = 0;

  void add(const std::deque<rlc_metrics>& reports)
  {
    if (reports.empty()) {
      return;
    }
    for (const rlc_metrics& m : reports) {
      dl_sdu_bytes += m.tx.tx_high.num_sdu_bytes;
      ul_sdu_bytes += m.rx.num_sdu_bytes;
      nof_dropped += uint64_t(m.tx.tx_high.num_dropped_sdus) + m.tx.tx_high.num_discarded_sdus;
      nof_in += uint64_t(m.tx.tx_high.num_sdus) + m.tx.tx_high.num_dropped_sdus;
      dl_latency_us += m.tx.tx_low.sum_sdu_latency_us;
      dl_sdus += m.tx.tx_low.num_of_pulled_sdus;
      ul_latency_us += m.rx.sdu_latency_us;
      ul_sdus += m.rx.num_sdus;
    }
  }
};

} // namespace

void e2sm_kpm_du_meas_provider_impl::push_rlc_labelled(rlc_meas                                meas,
                                                       const label_info_list_l&                labels,
                                                       const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                       std::vector<meas_record_item_c>&        items)
{
  const kpm_du_drb_classes drbs = pdcp_source != nullptr ? pdcp_source->read_du_drbs() : kpm_du_drb_classes{};
  const std::vector<const meas_label_s*> label_list = labels_or_no_label(labels);
  auto                                   make_item  = [meas](const rlc_drb_sums& sums) {
    meas_record_item_c item;
    item.set_no_value();
    switch (meas) {
      case rlc_meas::volume_dl:
        // Unit is kbit.
        item.set_integer() = sums.dl_sdu_bytes * 8 / 1000;
        break;
      case rlc_meas::volume_ul:
        item.set_integer() = sums.ul_sdu_bytes * 8 / 1000;
        break;
      case rlc_meas::drop_rate_dl:
        item.set_integer() =
            sums.nof_in == 0 ? 0 : std::min<uint64_t>(sums.nof_dropped * 1000000 / sums.nof_in, 1000000);
        break;
      case rlc_meas::sdu_delay_dl:
        // Unit is 0.1 ms.
        if (sums.dl_sdus != 0) {
          item.set_real().value = static_cast<double>(sums.dl_latency_us) / sums.dl_sdus / 100;
        }
        break;
      case rlc_meas::delay_ul:
        if (sums.ul_sdus != 0) {
          item.set_real().value = static_cast<double>(sums.ul_latency_us) / sums.ul_sdus / 100;
        }
        break;
    }
    return item;
  };
  // Sums the reports of the DRBs of the given UE, or of every UE, whose class the label selects.
  auto sum = [&](const kpm_label_filter& filter, std::optional<uint16_t> ue_index) {
    rlc_drb_sums sums;
    auto         first =
        ue_index.has_value() ? drb_rlc_metrics.lower_bound(kpm_du_drb_key(*ue_index, 0)) : drb_rlc_metrics.begin();
    for (auto it = first; it != drb_rlc_metrics.end(); ++it) {
      if (ue_index.has_value() and (it->first >> 8U) != *ue_index) {
        break;
      }
      // A DRB whose class the DU did not state is selected by no label.
      const auto cls = drbs.find(it->first);
      if (cls != drbs.end() and filter.selects(cls->second, plmn_bcd)) {
        sums.add(it->second);
      }
    }
    return sums;
  };

  if (ues.empty()) {
    for (const meas_label_s* label : label_list) {
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      if (filter.has_value()) {
        items.push_back(make_item(sum(*filter, std::nullopt)));
      } else {
        items.emplace_back().set_no_value();
      }
    }
    return;
  }
  for (const auto& ue : ues) {
    const du_ue_index_t ue_index = ue_index_of(ue);
    const bool          present  = ue_index != INVALID_DU_UE_INDEX and has_rlc_reports(ue_index);
    for (const meas_label_s* label : label_list) {
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      if (present and filter.has_value()) {
        items.push_back(make_item(sum(*filter, static_cast<uint16_t>(ue_index))));
      } else {
        // A UE without RLC metrics has no value.
        items.emplace_back().set_no_value();
      }
    }
  }
}

void e2sm_kpm_du_meas_provider_impl::push_prb_slices(bool                                    is_dl,
                                                     const label_info_list_l&                labels,
                                                     const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                     std::vector<meas_record_item_c>&        items) const
{
  const std::vector<const meas_label_s*> label_list = labels_or_no_label(labels);
  const slot_stream*                     stream     = nullptr;
  if (collected_stream.has_value() and slot_streams.at(*collected_stream).holds_slices) {
    stream = &slot_streams.at(*collected_stream);
  }
  // The RBs of a slice are those of the cell: they are not the measurement of a UE.
  const size_t nof_owners = std::max<size_t>(ues.size(), 1);
  for (size_t owner = 0; owner != nof_owners; ++owner) {
    for (const meas_label_s* label : label_list) {
      meas_record_item_c item;
      item.set_no_value();
      const std::optional<kpm_label_filter> filter = kpm_make_label_filter(*label);
      const uint64_t                        nof_slots =
          stream == nullptr ? 0
                                                   : (is_dl ? collected_counters.nof_dl_slice_slots - stream->baseline.nof_dl_slice_slots
                                                            : collected_counters.nof_ul_slice_slots - stream->baseline.nof_ul_slice_slots);
      if (ues.empty() and filter.has_value() and nof_slots != 0) {
        uint64_t rbs = 0;
        for (const auto& [slice, now] : collected_counters.slices) {
          if (not filter->selects_slice(slice.plmn_bcd, slice.sst, slice.sd)) {
            continue;
          }
          const auto     before  = stream->baseline.slices.find(slice);
          const uint64_t now_rbs = is_dl ? now.dl_rbs : now.ul_rbs;
          const uint64_t before_rbs =
              before == stream->baseline.slices.end() ? 0 : (is_dl ? before->second.dl_rbs : before->second.ul_rbs);
          rbs += now_rbs - before_rbs;
        }
        // Mean RBs per slot, as per TS 28.552, Section 5.1.1.2.5.
        item.set_integer() = rbs / nof_slots;
      }
      items.push_back(item);
    }
  }
}

bool e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_delay_dl(const asn1::e2sm::label_info_list_l          label_info_list,
                                                           const std::vector<asn1::e2sm::ue_id_c>&      ues,
                                                           const std::optional<asn1::e2sm::cgi_c>       cell_global_id,
                                                           std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_pdcp(pdcp_meas::sdu_delay_dl, label_info_list, ues, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_volume_dl(const asn1::e2sm::label_info_list_l     label_info_list,
                                                            const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                            const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                            std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_pdcp(pdcp_meas::sdu_volume_dl, label_info_list, ues, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_volume_ul(const asn1::e2sm::label_info_list_l     label_info_list,
                                                            const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                            const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                            std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_pdcp(pdcp_meas::sdu_volume_ul, label_info_list, ues, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_pdcp_packet_drop_rate_dl(const asn1::e2sm::label_info_list_l label_info_list,
                                                                  const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                  const std::optional<asn1::e2sm::cgi_c> cell_global_id,
                                                                  std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_pdcp(pdcp_meas::drop_rate_dl, label_info_list, ues, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_packet_loss_rate_ul(const asn1::e2sm::label_info_list_l     label_info_list,
                                                             const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                             const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                             std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_pdcp(pdcp_meas::loss_rate_ul, label_info_list, ues, items);
  return true;
}

bool e2sm_kpm_du_meas_provider_impl::get_pdcp_sdu_delay_dl_dist(const asn1::e2sm::label_info_list_l     label_info_list,
                                                                const std::vector<asn1::e2sm::ue_id_c>& ues,
                                                                const std::optional<asn1::e2sm::cgi_c>  cell_global_id,
                                                                std::vector<asn1::e2sm::meas_record_item_c>& items)
{
  push_pdcp(pdcp_meas::sdu_delay_dl_dist, label_info_list, ues, items);
  return true;
}
