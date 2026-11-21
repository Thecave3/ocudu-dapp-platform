// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/complex.h"
#include "ocudu/adt/span.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include <cstdint>
#include <vector>

namespace ocudu {
namespace llc {

/// Octets of the section header of a U-plane message, octets 13 to 16 of O-RAN.WG4.CUS, Table 8.3.2-1.
constexpr unsigned srs_section_header_bytes = 4;

/// Returns the \c udCompHdr of a format, as per O-RAN.WG4.CUS, Section 8.3.3.13.
uint8_t srs_ud_comp_hdr(const srs_copy_format& format) noexcept;

/// Returns the octets of one PRB of a format: the \c udCompParam of the method, then 12 pairs of I and Q samples.
unsigned srs_prb_bytes(const srs_copy_format& format) noexcept;

/// Returns the octets of the Raw SRS of one receive port and symbol of \c nof_prbs PRBs.
size_t srs_raw_octets(const srs_copy_format& format, unsigned nof_prbs) noexcept;

/// Returns true for a format that the packer writes: no compression or block floating point, of 1 to 16 bits.
bool srs_copy_format_valid(const srs_copy_format& format) noexcept;

/// \brief Writes the PRBs of one receive port and symbol as the PRB fields of a U-plane section.
///
/// The samples are quantized as the fronthaul of the DU decompresses them: a value of the grid of 1 is the full scale
/// of the IQ width (no compression), or of 16 bits before the block floating point compression of O-RAN.WG4.CUS,
/// Annex A.1.2. \c out holds <tt>nof_prbs x srs_prb_bytes()</tt> octets.
void srs_pack_prbs(span<uint8_t> out, span<const cbf16_t> res, const srs_copy_format& format) noexcept;

/// \brief Builds the SRS information element of O-RAN.WG3.TS.E2SM-LLC, Section 8.3.19, from a copy of seam
/// \c srs.raw.
///
/// One item per receive port in the order of the copy, one symbol item per SRS symbol from \f$l_0\f$. Each Raw SRS is a
/// U-plane section from octet 13 of O-RAN.WG4.CUS, Table 8.3.2-1: section identifier 0, \c rb and \c symInc 0,
/// \c startPrbu and \c numPrbu of the copy (0 when it covers the carrier), \c udCompHdr and its reserved octet when the
/// format is not static, then the PRB fields.
/// \return False when the copy does not match its record.
bool build_srs_copy(asn1::e2sm_llc::srs_s&       out,
                    const seams::srs_raw_record& record,
                    span<const uint8_t>          resource_elements,
                    const srs_copy_format&       format);

} // namespace llc
} // namespace ocudu
