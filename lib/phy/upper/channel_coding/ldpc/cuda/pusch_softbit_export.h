// SPDX-FileCopyrightText: Copyright (C) 2021-2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Conversion of the dematched fp16 LLRs of a failed resident PUSCH decode to the host HARQ soft-bit scale.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cuda_runtime.h>

namespace ocudu {

/// Largest host soft-bit magnitude, log_likelihood_ratio::max().
constexpr int pusch_softbit_export_max = 120;

/// \brief Converts one fp16 LLR, given by its bits, to a host soft bit.
///
/// The value is multiplied by \c scale, rounded half away from zero and clipped to +/-pusch_softbit_export_max; an
/// infinity or a NaN gives the clip value of its sign. The device kernel of pusch_softbit_export() gives the same
/// result for every pattern.
inline int8_t pusch_softbit_from_fp16(uint16_t bits, float scale)
{
  const uint32_t sign = (bits >> 15) & 0x1;
  const uint32_t exp  = (bits >> 10) & 0x1f;
  const uint32_t mant = bits & 0x3ff;
  float          val;
  if (exp == 0) {
    val = (sign ? -1.0f : 1.0f) * (static_cast<float>(mant) / 1024.0f) * (1.0f / 16384.0f);
  } else if (exp == 31) {
    val = sign ? -static_cast<float>(pusch_softbit_export_max) : static_cast<float>(pusch_softbit_export_max);
  } else {
    val = (sign ? -1.0f : 1.0f) * (1.0f + static_cast<float>(mant) / 1024.0f) *
          std::ldexp(1.0f, static_cast<int>(exp) - 15);
  }
  int scaled = static_cast<int>(std::lround(val * scale));
  scaled     = std::max(-pusch_softbit_export_max, std::min(pusch_softbit_export_max, scaled));
  return static_cast<int8_t>(scaled);
}

/// \brief Converts the dematched fp16 LLRs of every codeblock to host soft bits on the device.
///
/// Codeblock \c cb reads \c count LLRs from \c d_llrs_half + cb * \c in_stride + \c in_offset and writes them to
/// \c d_softbits + cb * \c count, converted as pusch_softbit_from_fp16() does.
///
/// \return The launch status.
cudaError_t pusch_softbit_export(const uint16_t* d_llrs_half,
                                 unsigned        nof_cbs,
                                 unsigned        in_stride,
                                 unsigned        in_offset,
                                 unsigned        count,
                                 float           scale,
                                 int8_t*         d_softbits,
                                 cudaStream_t    stream);

} // namespace ocudu
