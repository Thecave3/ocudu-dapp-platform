// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

namespace ocudu {
namespace fapi {

struct dl_tti_request;
struct ul_tti_request;
struct ul_dci_request;
struct tx_data_request;

} // namespace fapi

namespace fapi_adaptor {

/// \brief Builders of the records of the seams of the FAPI requests.
///
/// Each emits one record per PDU of the message. Call them behind \c OCUDU_SEAM only.
void emit_dl_tti_seam(unsigned sector_id, const fapi::dl_tti_request& msg) noexcept;
void emit_ul_tti_seam(unsigned sector_id, const fapi::ul_tti_request& msg) noexcept;
void emit_ul_dci_seam(unsigned sector_id, const fapi::ul_dci_request& msg) noexcept;
void emit_tx_data_seam(unsigned sector_id, const fapi::tx_data_request& msg) noexcept;

} // namespace fapi_adaptor
} // namespace ocudu
