// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include <string>
#include <string_view>
#include <vector>

namespace ocudu {

/// Checks if two names of a RAN Configuration Structure or of an attribute are the same, regardless of case.
bool is_same_e2sm_ccc_name(std::string_view lhs, std::string_view rhs);

/// Returns the name of a list that is the same as a given name, or nullptr.
const std::string* find_e2sm_ccc_name(const std::vector<std::string>& names, std::string_view name);

/// Checks if two global IDs name the same NR cell.
bool is_same_nr_cell(const asn1::e2sm_ccc::cell_global_id_c& lhs, const asn1::e2sm_ccc::cell_global_id_c& rhs);

} // namespace ocudu
