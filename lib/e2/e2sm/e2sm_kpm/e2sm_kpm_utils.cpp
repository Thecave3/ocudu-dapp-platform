// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_kpm_utils.h"
#include "ocudu/ran/plmn_identity.h"
#include "fmt/format.h"
#include <algorithm>

using namespace ocudu;

std::string ocudu::e2sm_kpm_label_2_str(e2sm_kpm_label_enum label)
{
  switch (label) {
    case NO_LABEL:
      return "NO_LABEL";
    case PLMN_ID_LABEL:
      return "PLMN_ID_LABEL";
    case SLICE_ID_LABEL:
      return "SLICE_ID_LABEL";
    case FIVE_QI_LABEL:
      return "FIVE_QI_LABEL";
    case QFI_LABEL:
      return "QFI_LABEL";
    case QCI_LABEL:
      return "QCI_LABEL";
    case QCI_MAX_LABEL:
      return "QCI_MAX_LABEL";
    case QCI_MIN_LABEL:
      return "QCI_MIN_LABEL";
    case ARP_MAX_LABEL:
      return "ARP_MAX_LABEL";
    case ARP_MIN_LABEL:
      return "ARP_MIN_LABEL";
    case BITRATE_RANGE_LABEL:
      return "BITRATE_RANGE_LABEL";
    case LAYER_MU_MIMO_LABEL:
      return "LAYER_MU_MIMO_LABEL";
    case SUM_LABEL:
      return "SUM_LABEL";
    case DIST_BIN_X_LABEL:
      return "DIST_BIN_X_LABEL";
    case DIST_BIN_Y_LABEL:
      return "DIST_BIN_Y_LABEL";
    case DIST_BIN_Z_LABEL:
      return "DIST_BIN_Z_LABEL";
    case PRE_LABEL_OVERRIDE_LABEL:
      return "PRE_LABEL_OVERRIDE_LABEL";
    case START_END_IND_LABEL:
      return "START_END_IND_LABEL";
    case MIN_LABEL:
      return "MIN_LABEL";
    case MAX_LABEL:
      return "MAX_LABEL";
    case AVG_LABEL:
      return "AVG_LABEL";
    case SSB_IDX_LABEL:
      return "SSB_IDX_LABEL";
    case NON_GO_B_BFMODE_IDX_LABEL:
      return "NON_GO_B_BFMODE_IDX_LABEL";
    case MIMO_MODE_IDX_LABEL:
      return "MIMO_MODE_IDX_LABEL";
    case ALL_VALUE_TYPE_LABELS:
      return "ALL_VALUE_TYPE_LABELS";
    case ALL_SUBCOUNTER_LABELS:
      return "ALL_SUBCOUNTER_LABELS";
    case ALL_LABELS:
      return "ALL_LABELS";
    default:
      return "UNKNOWN_LABEL";
  }
}

std::string ocudu::e2sm_kpm_scope_2_str(e2sm_kpm_metric_level_enum level)
{
  switch (level) {
    case E2_NODE_LEVEL:
      return "E2_NODE_LEVEL";
    case UE_LEVEL:
      return "UE_LEVEL";
    case QOS_FLOW_LEVEL:
      return "QOS_FLOW_LEVEL";
    case ALL_LEVELS:
      return "ALL_LEVELS";
    default:
      return "UNKNOWN_LEVEL";
  }
}

e2sm_kpm_label_enum ocudu::asn1_label_2_enum(const asn1::e2sm::meas_label_s& meas_label)
{
  if (meas_label.no_label_present) {
    return NO_LABEL;
  }
  if (meas_label.sum_present) {
    return SUM_LABEL;
  }
  if (meas_label.min_present) {
    return MIN_LABEL;
  }
  if (meas_label.max_present) {
    return MAX_LABEL;
  }
  if (meas_label.avg_present) {
    return AVG_LABEL;
  }
  if (meas_label.plmn_id_present) {
    return PLMN_ID_LABEL;
  }
  if (meas_label.slice_id_present) {
    return SLICE_ID_LABEL;
  }
  if (meas_label.five_qi_present) {
    return FIVE_QI_LABEL;
  }
  if (meas_label.qfi_present) {
    return QFI_LABEL;
  }
  if (meas_label.qci_present) {
    return QCI_LABEL;
  }
  if (meas_label.qc_imax_present) {
    return QCI_MAX_LABEL;
  }
  if (meas_label.qc_imin_present) {
    return QCI_MIN_LABEL;
  }
  if (meas_label.ar_pmax_present) {
    return ARP_MAX_LABEL;
  }
  if (meas_label.ar_pmin_present) {
    return ARP_MIN_LABEL;
  }
  if (meas_label.bitrate_range_present) {
    return BITRATE_RANGE_LABEL;
  }
  if (meas_label.layer_mu_mimo_present) {
    return LAYER_MU_MIMO_LABEL;
  }
  if (meas_label.dist_bin_x_present) {
    return DIST_BIN_X_LABEL;
  }
  if (meas_label.dist_bin_y_present) {
    return DIST_BIN_Y_LABEL;
  }
  if (meas_label.dist_bin_z_present) {
    return DIST_BIN_Z_LABEL;
  }
  if (meas_label.pre_label_override_present) {
    return PRE_LABEL_OVERRIDE_LABEL;
  }
  if (meas_label.start_end_ind_present) {
    return START_END_IND_LABEL;
  }
  if (meas_label.ssb_idx_present) {
    return SSB_IDX_LABEL;
  }
  if (meas_label.non_go_b_b_fmode_idx_present) {
    return NON_GO_B_BFMODE_IDX_LABEL;
  }
  if (meas_label.mimo_mode_idx_present) {
    return MIMO_MODE_IDX_LABEL;
  }
  return UNKNOWN_LABEL;
}

bool ocudu::operator==(const asn1::e2sm::ue_id_c& lhs, asn1::e2sm::ue_id_c const& rhs)
{
  if (lhs.type() != rhs.type()) {
    return false;
  }

  // TODO: add support for all types
  switch (lhs.type()) {
    case asn1::e2sm::ue_id_c::types_opts::gnb_du_ue_id:
      if (lhs.gnb_du_ue_id() == rhs.gnb_du_ue_id()) {
        return true;
      }
    default:
      return false;
  }
}

bool ocudu::operator!=(const asn1::e2sm::ue_id_c& lhs, asn1::e2sm::ue_id_c const& rhs)
{
  return !(lhs == rhs);
}

bool ocudu::operator<(const asn1::e2sm::ue_id_c& lhs, asn1::e2sm::ue_id_c const& rhs)
{
  ocudu_assert(lhs.type() != rhs.type(), "Cannot compare UEIDs of different types.");
  switch (lhs.type()) {
    case asn1::e2sm::ue_id_c::types_opts::gnb_du_ue_id:
      if (lhs.gnb_du_ue_id() < rhs.gnb_du_ue_id()) {
        return true;
      }
    default:
      return false;
  }
}

bool ocudu::operator==(const asn1::e2sm::ue_id_gnb_du_s& lhs, asn1::e2sm::ue_id_gnb_du_s const& rhs)
{
  return lhs.gnb_cu_ue_f1ap_id == rhs.gnb_cu_ue_f1ap_id;
}

bool ocudu::operator<(const asn1::e2sm::ue_id_gnb_du_s& lhs, asn1::e2sm::ue_id_gnb_du_s const& rhs)
{
  return lhs.gnb_cu_ue_f1ap_id < rhs.gnb_cu_ue_f1ap_id;
}

uint32_t ocudu::kpm_label_mask(const asn1::e2sm::meas_label_s& l)
{
  uint32_t                                   mask     = 0;
  const std::pair<bool, e2sm_kpm_label_enum> fields[] = {{l.no_label_present, NO_LABEL},
                                                         {l.plmn_id_present, PLMN_ID_LABEL},
                                                         {l.slice_id_present, SLICE_ID_LABEL},
                                                         {l.five_qi_present, FIVE_QI_LABEL},
                                                         {l.qfi_present, QFI_LABEL},
                                                         {l.qci_present, QCI_LABEL},
                                                         {l.qc_imax_present, QCI_MAX_LABEL},
                                                         {l.qc_imin_present, QCI_MIN_LABEL},
                                                         {l.ar_pmax_present, ARP_MAX_LABEL},
                                                         {l.ar_pmin_present, ARP_MIN_LABEL},
                                                         {l.bitrate_range_present, BITRATE_RANGE_LABEL},
                                                         {l.layer_mu_mimo_present, LAYER_MU_MIMO_LABEL},
                                                         {l.sum_present, SUM_LABEL},
                                                         {l.dist_bin_x_present, DIST_BIN_X_LABEL},
                                                         {l.dist_bin_y_present, DIST_BIN_Y_LABEL},
                                                         {l.dist_bin_z_present, DIST_BIN_Z_LABEL},
                                                         {l.pre_label_override_present, PRE_LABEL_OVERRIDE_LABEL},
                                                         {l.start_end_ind_present, START_END_IND_LABEL},
                                                         {l.min_present, MIN_LABEL},
                                                         {l.max_present, MAX_LABEL},
                                                         {l.avg_present, AVG_LABEL},
                                                         {l.ssb_idx_present, SSB_IDX_LABEL},
                                                         {l.non_go_b_b_fmode_idx_present, NON_GO_B_BFMODE_IDX_LABEL},
                                                         {l.mimo_mode_idx_present, MIMO_MODE_IDX_LABEL}};
  for (const auto& [present, bit] : fields) {
    if (present) {
      mask |= bit;
    }
  }
  if (l.cell_global_id.is_present() or l.beam_id.is_present()) {
    mask |= UNKNOWN_LABEL;
  }
  return mask;
}

std::string ocudu::kpm_label_mask_to_string(uint32_t mask)
{
  if (mask == 0) {
    return "UNKNOWN_LABEL";
  }
  std::string out;
  for (uint32_t bit = 1; bit != 0 and mask != 0; bit <<= 1U) {
    if ((mask & bit) == 0) {
      continue;
    }
    mask &= ~bit;
    if (not out.empty()) {
      out += '|';
    }
    out += e2sm_kpm_label_2_str(static_cast<e2sm_kpm_label_enum>(bit));
  }
  return out;
}

std::string ocudu::kpm_meas_info_list_to_string(const asn1::e2sm::meas_info_list_l& list)
{
  std::string out;
  for (const asn1::e2sm::meas_info_item_s& item : list) {
    if (not out.empty()) {
      out += ", ";
    }
    out += item.meas_type.type() == asn1::e2sm::meas_type_c::types::meas_name
               ? item.meas_type.meas_name().to_string()
               : fmt::format("measID {}", item.meas_type.meas_id());
    out += " [";
    for (unsigned i = 0, e = item.label_info_list.size(); i != e; ++i) {
      if (i != 0) {
        out += ", ";
      }
      out += kpm_label_mask_to_string(kpm_label_mask(item.label_info_list[i].meas_label));
    }
    out += "]";
  }
  return out;
}

bool ocudu::kpm_is_no_label_list(const asn1::e2sm::label_info_list_l& labels)
{
  return std::all_of(labels.begin(), labels.end(), [](const asn1::e2sm::label_info_item_s& item) {
    return kpm_label_mask(item.meas_label) == NO_LABEL;
  });
}

std::optional<kpm_label_filter> ocudu::kpm_make_label_filter(const asn1::e2sm::meas_label_s& l)
{
  kpm_label_filter filter;
  if (l.plmn_id_present) {
    const std::array<uint8_t, 3> bytes = {l.plmn_id[0], l.plmn_id[1], l.plmn_id[2]};
    const auto                   plmn  = plmn_identity::from_bytes(bytes);
    if (not plmn.has_value()) {
      return std::nullopt;
    }
    filter.plmn_bcd = plmn.value().to_bcd();
  }
  if (l.slice_id_present) {
    filter.sst = l.slice_id.sst[0];
    if (l.slice_id.sd_present) {
      filter.sd = (uint32_t{l.slice_id.sd[0]} << 16U) | (uint32_t{l.slice_id.sd[1]} << 8U) | l.slice_id.sd[2];
    }
  }
  if (l.five_qi_present) {
    filter.five_qi = l.five_qi;
  }
  if (l.dist_bin_x_present) {
    filter.dist_bin_x = l.dist_bin_x;
  }
  return filter;
}
