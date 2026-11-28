// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

namespace ocudu {
namespace fapi {

struct crc_indication;
struct uci_indication;
struct srs_indication;
struct rach_indication;
struct rx_data_indication;

} // namespace fapi

namespace fapi_adaptor {

/// \brief Builders of the records of the seams of the FAPI indications.
///
/// Call them behind \c OCUDU_SEAM only.
void emit_crc_seam(unsigned sector_id, const fapi::crc_indication& msg) noexcept;
void emit_uci_seam(unsigned sector_id, const fapi::uci_indication& msg) noexcept;
void emit_srs_seam(unsigned sector_id, const fapi::srs_indication& msg) noexcept;
/// Emits one record per detected preamble.
void emit_rach_seam(unsigned sector_id, const fapi::rach_indication& msg) noexcept;
void emit_rx_data_seam(unsigned sector_id, const fapi::rx_data_indication& msg) noexcept;

} // namespace fapi_adaptor
} // namespace ocudu
