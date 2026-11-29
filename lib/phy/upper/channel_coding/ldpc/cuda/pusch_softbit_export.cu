// SPDX-FileCopyrightText: Copyright (C) 2021-2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "pusch_softbit_export.h"
#include <cuda_fp16.h>

using namespace ocudu;

namespace {

__global__ void pusch_softbit_export_kernel(const uint16_t* __restrict__ d_llrs_half,
                                            unsigned in_stride,
                                            unsigned in_offset,
                                            unsigned count,
                                            float    scale,
                                            int8_t* __restrict__ d_softbits)
{
  const unsigned cb = blockIdx.y;
  const unsigned i  = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= count) {
    return;
  }

  const uint16_t bits = d_llrs_half[static_cast<size_t>(cb) * in_stride + in_offset + i];
  int            scaled;
  if (((bits >> 10) & 0x1f) == 0x1f) {
    // Infinity or NaN: the clip value of its sign, as the host conversion.
    scaled = ((bits >> 15) != 0) ? -pusch_softbit_export_max : pusch_softbit_export_max;
  } else {
    // Every finite fp16 value converts to float exactly; lroundf rounds half away from zero, as std::lround.
    const float val = __half2float(__ushort_as_half(bits));
    scaled          = static_cast<int>(lroundf(__fmul_rn(val, scale)));
    scaled          = max(-pusch_softbit_export_max, min(pusch_softbit_export_max, scaled));
  }
  d_softbits[static_cast<size_t>(cb) * count + i] = static_cast<int8_t>(scaled);
}

} // namespace

cudaError_t ocudu::pusch_softbit_export(const uint16_t* d_llrs_half,
                                        unsigned        nof_cbs,
                                        unsigned        in_stride,
                                        unsigned        in_offset,
                                        unsigned        count,
                                        float           scale,
                                        int8_t*         d_softbits,
                                        cudaStream_t    stream)
{
  if ((nof_cbs == 0) || (count == 0)) {
    return cudaSuccess;
  }
  constexpr unsigned block_size = 256;
  const dim3         grid((count + block_size - 1) / block_size, nof_cbs);
  pusch_softbit_export_kernel<<<grid, block_size, 0, stream>>>(
      d_llrs_half, in_stride, in_offset, count, scale, d_softbits);
  return cudaGetLastError();
}
