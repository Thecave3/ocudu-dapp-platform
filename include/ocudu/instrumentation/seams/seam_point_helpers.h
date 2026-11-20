// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/ran/rnti.h"
#include "ocudu/ran/slot_point.h"

namespace ocudu {
namespace seams {

/// Builds the origin of a record from a cell or sector index, a slot and optionally an RNTI.
inline seam_point make_seam_point(unsigned cell, slot_point slot, rnti_t rnti = rnti_t::INVALID_RNTI)
{
  seam_point where;
  where.cell = static_cast<uint16_t>(cell);
  if (rnti != rnti_t::INVALID_RNTI) {
    where.rnti = static_cast<uint16_t>(rnti);
  }
  if (slot.valid()) {
    where.sfn        = static_cast<uint16_t>(slot.sfn());
    where.slot       = static_cast<uint16_t>(slot.slot_index());
    where.numerology = static_cast<uint8_t>(slot.numerology());
  }
  return where;
}

} // namespace seams
} // namespace ocudu
