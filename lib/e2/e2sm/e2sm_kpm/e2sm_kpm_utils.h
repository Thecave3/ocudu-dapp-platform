// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include "ocudu/e2/e2sm/e2sm_kpm.h"
#include <optional>

namespace ocudu {

std::string         e2sm_kpm_label_2_str(e2sm_kpm_label_enum label);
std::string         e2sm_kpm_scope_2_str(e2sm_kpm_metric_level_enum level);
e2sm_kpm_label_enum asn1_label_2_enum(const asn1::e2sm::meas_label_s& meas_label);

/// \brief Returns the bits of \c e2sm_kpm_label_enum of the fields that a measurement label holds.
///
/// A label of the extension that the enumeration does not name (cell global ID, beam ID) sets \c UNKNOWN_LABEL.
uint32_t kpm_label_mask(const asn1::e2sm::meas_label_s& meas_label);

/// Returns the names of the label fields of a mask of \c e2sm_kpm_label_enum bits, joined by '|'.
std::string kpm_label_mask_to_string(uint32_t mask);

/// Returns the measurements of a list, each with the label fields of each of its labels, e.g.
/// "DRB.UEThpDl [SLICE_ID_LABEL, FIVE_QI_LABEL]".
std::string kpm_meas_info_list_to_string(const asn1::e2sm::meas_info_list_l& list);

/// Returns whether every label of a list is the label noLabel. An empty list is the label noLabel.
bool kpm_is_no_label_list(const asn1::e2sm::label_info_list_l& labels);

/// Value of the SD of an S-NSSAI that has none, as the seams and the slot snapshots state it.
constexpr uint32_t kpm_no_sd = 0xffffffU;

/// 5QI and S-NSSAI of a DRB: what a label of a DRB measurement selects.
struct kpm_drb_class {
  uint16_t five_qi = 0;
  uint8_t  sst     = 0;
  uint32_t sd      = kpm_no_sd;

  bool operator<(const kpm_drb_class& rhs) const
  {
    return five_qi != rhs.five_qi ? five_qi < rhs.five_qi : (sst != rhs.sst ? sst < rhs.sst : sd < rhs.sd);
  }
  bool operator==(const kpm_drb_class& rhs) const { return five_qi == rhs.five_qi and sst == rhs.sst and sd == rhs.sd; }
};

/// \brief Selection that a measurement label makes: a PLMN, an S-NSSAI, a 5QI and a bin of a distribution.
///
/// A field that the label does not hold selects everything.
struct kpm_label_filter {
  std::optional<uint32_t> plmn_bcd;
  /// SST and SD of the S-NSSAI. An S-NSSAI without SD selects the S-NSSAI without SD only.
  std::optional<uint8_t>  sst;
  uint32_t                sd = kpm_no_sd;
  std::optional<uint16_t> five_qi;
  /// Bin of a one-dimensional distribution, from 1.
  std::optional<uint32_t> dist_bin_x;

  /// Returns whether a DRB of the given class, in a node of the given PLMN, is selected.
  bool selects(const kpm_drb_class& drb, std::optional<uint32_t> node_plmn_bcd) const
  {
    if (plmn_bcd.has_value() and plmn_bcd != node_plmn_bcd) {
      return false;
    }
    if (sst.has_value() and (*sst != drb.sst or sd != drb.sd)) {
      return false;
    }
    return not five_qi.has_value() or *five_qi == drb.five_qi;
  }

  /// Returns whether a slice of a cell is selected. A slice has no 5QI: a label with a 5QI selects none.
  bool selects_slice(uint32_t slice_plmn_bcd, uint8_t slice_sst, uint32_t slice_sd) const
  {
    if (five_qi.has_value()) {
      return false;
    }
    if (plmn_bcd.has_value() and *plmn_bcd != slice_plmn_bcd) {
      return false;
    }
    return not sst.has_value() or (*sst == slice_sst and sd == slice_sd);
  }
};

/// \brief Returns the selection of a measurement label: its PLMN, S-NSSAI, 5QI and bin X.
/// \return Nothing if the PLMN identity of the label is not a valid one.
std::optional<kpm_label_filter> kpm_make_label_filter(const asn1::e2sm::meas_label_s& meas_label);

// comparison operators
bool operator==(const asn1::e2sm::ue_id_c& lhs, const asn1::e2sm::ue_id_c& rhs);
bool operator!=(const asn1::e2sm::ue_id_c& lhs, const asn1::e2sm::ue_id_c& rhs);
bool operator<(const asn1::e2sm::ue_id_c& lhs, const asn1::e2sm::ue_id_c& rhs);
bool operator==(const asn1::e2sm::ue_id_gnb_du_s& lhs, const asn1::e2sm::ue_id_gnb_du_s& rhs);
bool operator<(const asn1::e2sm::ue_id_gnb_du_s& lhs, const asn1::e2sm::ue_id_gnb_du_s& rhs);

} // namespace ocudu
