// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/ran/rnti.h"

namespace ocudu {

class resource_grid_reader;
struct srs_estimator_configuration;
struct srs_resource_configuration;

/// PRBs of the resource grid that the copy of an SRS reception holds.
struct srs_raw_copy_geometry {
  /// First PRB, counted from the first subcarrier of the resource grid.
  unsigned start_prb = 0;
  unsigned nof_prbs  = 0;
  /// First subcarrier of the SRS sequence of transmit port 0 within the resource grid.
  unsigned initial_subcarrier = 0;
  /// True when the sounded PRBs do not fit a U-plane section header (more than 255), so that the copy covers the
  /// carrier.
  bool whole_carrier = false;
};

/// \brief Returns the PRBs of an SRS reception, as per TS 38.211, Section 6.4.1.4.3.
///
/// The SRS of an SRS resource occupies \f$m_{SRS,b}\f$ consecutive PRBs from the PRB that holds
/// \f$k_0^{(p_i)}\f$; a section header of O-RAN.WG4.CUS, Table 8.3.2-1, counts at most 255 PRBs, so a larger
/// allocation is covered by every PRB of the carrier from PRB 0.
/// \return The geometry, with no PRB when the SRS does not fit the grid.
srs_raw_copy_geometry get_srs_raw_copy_geometry(const srs_resource_configuration& resource, unsigned grid_nof_prbs);

/// \brief Copies the resource elements of an SRS reception into the bulk area of seam \c srs.raw and emits its record.
///
/// Called behind <tt>OCUDU_SEAM(srs_raw, ...)</tt> once the SRS of the reception is in the grid. The copy reads the
/// configured receive ports and SRS symbols over the PRBs of the SRS, through the host read path of the grid. Its size
/// is bounded by \c seams::srs_raw_max_bytes.
/// \return True if the record reached the seam.
bool emit_srs_raw_copy(const resource_grid_reader&        grid,
                       const srs_estimator_configuration& config,
                       rnti_t                             rnti) noexcept;

} // namespace ocudu
