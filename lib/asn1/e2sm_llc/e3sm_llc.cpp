// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include "ocudu/asn1/asn1_per.h"
#include <vector>

using namespace asn1;
using namespace asn1::e3sm_llc;

namespace {

/// Largest number of extension additions that is skipped in one SEQUENCE.
constexpr uint32_t max_nof_ext_additions = 1024;

/// Packs a SEQUENCE of two OCTET STRINGs with an extension marker and no addition.
OCUDUASN_CODE
pack_pair(bit_ref& bref, const unbounded_octstring<true>& first, const unbounded_octstring<true>& second)
{
  HANDLE_CODE(bref.pack(0, 1));
  HANDLE_CODE(first.pack(bref));
  return second.pack(bref);
}

/// Unpacks a SEQUENCE of two OCTET STRINGs and skips its extension additions, as per X.691 - Section 19.7 to 19.9.
OCUDUASN_CODE unpack_pair(unbounded_octstring<true>& first, unbounded_octstring<true>& second, cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(first.unpack(bref));
  HANDLE_CODE(second.unpack(bref));
  if (not ext) {
    return OCUDUASN_SUCCESS;
  }
  bool long_count = false;
  HANDLE_CODE(bref.unpack(long_count, 1));
  uint32_t nof_additions = 0;
  if (not long_count) {
    HANDLE_CODE(bref.unpack(nof_additions, 6));
    nof_additions += 1;
  } else {
    HANDLE_CODE(unpack_length(nof_additions, bref, true));
  }
  if (nof_additions == 0 or nof_additions > max_nof_ext_additions) {
    log_error("Invalid number of extension additions ({})", nof_additions);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  std::vector<bool> present(nof_additions);
  for (uint32_t i = 0; i != nof_additions; ++i) {
    bool bit = false;
    HANDLE_CODE(bref.unpack(bit, 1));
    present[i] = bit;
  }
  for (uint32_t i = 0; i != nof_additions; ++i) {
    if (present[i]) {
      // Each addition is an open type.
      HANDLE_CODE(skip_unconstrained_octets(bref, true));
    }
  }
  return OCUDUASN_SUCCESS;
}

} // namespace

OCUDUASN_CODE e3_llc_subscription_data_s::pack(bit_ref& bref) const
{
  return pack_pair(bref, event_trigger, action_definition);
}

OCUDUASN_CODE e3_llc_subscription_data_s::unpack(cbit_ref& bref)
{
  return unpack_pair(event_trigger, action_definition, bref);
}

OCUDUASN_CODE e3_llc_ind_data_s::pack(bit_ref& bref) const
{
  return pack_pair(bref, ind_hdr, ind_msg);
}

OCUDUASN_CODE e3_llc_ind_data_s::unpack(cbit_ref& bref)
{
  return unpack_pair(ind_hdr, ind_msg, bref);
}

OCUDUASN_CODE e3_llc_ctrl_data_s::pack(bit_ref& bref) const
{
  return pack_pair(bref, ctrl_hdr, ctrl_msg);
}

OCUDUASN_CODE e3_llc_ctrl_data_s::unpack(cbit_ref& bref)
{
  return unpack_pair(ctrl_hdr, ctrl_msg, bref);
}
