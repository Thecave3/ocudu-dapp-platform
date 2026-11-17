// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_utils.h"
#include <algorithm>
#include <cctype>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

bool ocudu::is_same_e2sm_ccc_name(std::string_view lhs, std::string_view rhs)
{
  // The tables of O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.8, and its JSON schema, Section 9.4, spell some names
  // with a different case, as nRPCI and nrPci.
  return lhs.size() == rhs.size() and std::equal(lhs.begin(), lhs.end(), rhs.begin(), [](char l, char r) {
           return std::tolower(static_cast<unsigned char>(l)) == std::tolower(static_cast<unsigned char>(r));
         });
}

const std::string* ocudu::find_e2sm_ccc_name(const std::vector<std::string>& names, std::string_view name)
{
  const auto it = std::find_if(
      names.begin(), names.end(), [name](const std::string& held) { return is_same_e2sm_ccc_name(held, name); });
  return it != names.end() ? &*it : nullptr;
}

bool ocudu::is_same_nr_cell(const cell_global_id_c& lhs, const cell_global_id_c& rhs)
{
  if (lhs.type() != cell_global_id_c::types::nr_cgi or rhs.type() != cell_global_id_c::types::nr_cgi) {
    return false;
  }
  const nr_cgi_s& lhs_cgi = lhs.nr_cgi();
  const nr_cgi_s& rhs_cgi = rhs.nr_cgi();
  return lhs_cgi.plmn_id.mcc.to_string() == rhs_cgi.plmn_id.mcc.to_string() and
         lhs_cgi.plmn_id.mnc.to_string() == rhs_cgi.plmn_id.mnc.to_string() and
         lhs_cgi.nr_cell_id.to_number() == rhs_cgi.nr_cell_id.to_number();
}
