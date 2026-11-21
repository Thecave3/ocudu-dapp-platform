// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

namespace ocudu {
namespace odu {

/// Administrative state of a DU cell, as per ITU-T X.731 and TS 28.625.
enum class du_cell_admin_state {
  /// The cell serves no UE: the DU stops it.
  locked,
  /// The cell serves the UEs that it has and admits no new one. It becomes locked once the last UE is gone.
  shutting_down,
  /// The cell serves UEs: the DU starts it.
  unlocked
};

} // namespace odu
} // namespace ocudu
