// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

//
// File implements SCH LLR compaction
//

#include "pusch_uci_short_block_decoder.cuh"
#include "ercheck.cuh"

__device__ __forceinline__ void compact_one_sch_re(const __half* __restrict__ full_llrs,
                                                   __half* __restrict__ sch_llrs,
                                                   unsigned src_re_idx,
                                                   unsigned dst_re_idx,
                                                   unsigned nof_bits_per_re,
                                                   bool     erase)
{
  const unsigned src_base = src_re_idx * nof_bits_per_re;
  const unsigned dst_base = dst_re_idx * nof_bits_per_re;
  if ((nof_bits_per_re & 1U) == 0U) {
    const unsigned nof_pairs = nof_bits_per_re >> 1;
    const __half2* src2      = reinterpret_cast<const __half2*>(full_llrs + src_base);
    __half2*       dst2      = reinterpret_cast<__half2*>(sch_llrs + dst_base);
    const __half2  z2        = __float2half2_rn(0.0F);
    for (unsigned p = 0U; p != nof_pairs; ++p) {
      dst2[p] = erase ? z2 : src2[p];
    }
  } else {
    const __half z = __float2half(0.0F);
    for (unsigned b = 0U; b != nof_bits_per_re; ++b) {
      sch_llrs[dst_base + b] = erase ? z : full_llrs[src_base + b];
    }
  }
}

__global__ void pusch_compact_sch_llrs_half_kernel (const __half* __restrict__ full_llrs,
                                                   __half* __restrict__ sch_llrs,
                                                   const int* __restrict__ sch_re_indices,
                                                   unsigned nof_sch_re,
                                                   unsigned nof_bits_per_re,
                                                   const int* __restrict__ sch_erasure_re_indices,
                                                   unsigned nof_sch_erasure_re)
{
  unsigned sch_re_idx = blockIdx.x * blockDim.x + threadIdx.x;
  if (sch_re_idx >= nof_sch_re) {
    return;
  }

  unsigned src_re_idx = static_cast<unsigned>(sch_re_indices[sch_re_idx]);
  bool     erase      = (sch_erasure_re_indices != nullptr) &&
               cuocudu::contains_sorted_re_index(sch_erasure_re_indices, nof_sch_erasure_re, src_re_idx);
  compact_one_sch_re(full_llrs, sch_llrs, src_re_idx, sch_re_idx, nof_bits_per_re, erase);
}

__global__ void
pusch_compact_sch_and_decode_uci_short_blocks_half_kernel(const __half* __restrict__ full_llrs,
                                                          __half* __restrict__ sch_llrs,
                                                          const int* __restrict__ sch_re_indices,
                                                          unsigned nof_sch_re,
                                                          const int* __restrict__ harq_ack_re_indices,
                                                          unsigned                       nof_harq_ack_re,
                                                          unsigned                       nof_harq_ack_bits,
                                                          pusch_uci_short_decode_result* harq_ack_result,
                                                          const int* __restrict__ csi_part1_re_indices,
                                                          unsigned                       nof_csi_part1_re,
                                                          unsigned                       nof_csi_part1_bits,
                                                          pusch_uci_short_decode_result* csi_part1_result,
                                                          unsigned                       nof_bits_per_re,
                                                          unsigned                       bits_per_symbol,
                                                          const int* __restrict__ sch_erasure_re_indices,
                                                          unsigned nof_sch_erasure_re)
{
  unsigned sch_re_idx = blockIdx.x * blockDim.x + threadIdx.x;
  if (sch_re_idx < nof_sch_re) {
    unsigned src_re_idx = static_cast<unsigned>(sch_re_indices[sch_re_idx]);
    bool     erase      = (sch_erasure_re_indices != nullptr) &&
                 cuocudu::contains_sorted_re_index(sch_erasure_re_indices, nof_sch_erasure_re, src_re_idx);
    compact_one_sch_re(full_llrs, sch_llrs, src_re_idx, sch_re_idx, nof_bits_per_re, erase);
  }

  if (blockIdx.x == 0) {
    if (harq_ack_result) {
      cuocudu::decode_short_block_indexed_block(full_llrs,
                                                harq_ack_re_indices,
                                                nof_harq_ack_re,
                                                nof_harq_ack_bits,
                                                nof_bits_per_re,
                                                bits_per_symbol,
                                                harq_ack_result);
    }
    if (csi_part1_result) {
      cuocudu::decode_short_block_indexed_block(full_llrs,
                                                csi_part1_re_indices,
                                                nof_csi_part1_re,
                                                nof_csi_part1_bits,
                                                nof_bits_per_re,
                                                bits_per_symbol,
                                                csi_part1_result);
    }
  }
}

void pusch_compact_sch_llrs_half (const void*  d_full_llrs_half,
                                 void*        d_sch_llrs_half,
                                 const int*   d_sch_re_indices,
                                 unsigned     nof_sch_re,
                                 unsigned     nof_bits_per_re,
                                 cudaStream_t stream,
                                 const int*   d_sch_erasure_re_indices,
                                 unsigned     nof_sch_erasure_re)
{
  if (nof_sch_re == 0 || nof_bits_per_re == 0) {
    return;
  }

  constexpr unsigned block_size = 256;
  unsigned           grid_size  = (nof_sch_re + block_size - 1) / block_size;

  pusch_compact_sch_llrs_half_kernel <<<grid_size, block_size, 0, stream>>> (static_cast<const __half*>(d_full_llrs_half),
                                                                           static_cast<__half*>(d_sch_llrs_half),
                                                                           d_sch_re_indices,
                                                                           nof_sch_re,
                                                                           nof_bits_per_re,
                                                                           d_sch_erasure_re_indices,
                                                                           nof_sch_erasure_re);

  CHECK_NVFAILURE (cudaPeekAtLastError());
}

void pusch_compact_sch_and_decode_uci_short_blocks_half(const void*  d_full_llrs_half,
                                                        void*        d_sch_llrs_half,
                                                        const int*   d_sch_re_indices,
                                                        unsigned     nof_sch_re,
                                                        const int*   d_harq_ack_re_indices,
                                                        unsigned     nof_harq_ack_re,
                                                        unsigned     nof_harq_ack_bits,
                                                        void*        d_harq_ack_result,
                                                        const int*   d_csi_part1_re_indices,
                                                        unsigned     nof_csi_part1_re,
                                                        unsigned     nof_csi_part1_bits,
                                                        void*        d_csi_part1_result,
                                                        unsigned     nof_bits_per_re,
                                                        unsigned     bits_per_symbol,
                                                        cudaStream_t stream,
                                                        const int*   d_sch_erasure_re_indices,
                                                        unsigned     nof_sch_erasure_re)
{
  if (!d_full_llrs_half || !d_sch_llrs_half || !d_sch_re_indices || nof_sch_re == 0 || nof_bits_per_re == 0 ||
      bits_per_symbol == 0) {
    return;
  }

  constexpr unsigned block_size = 256;
  unsigned           grid_size  = (nof_sch_re + block_size - 1) / block_size;

  pusch_compact_sch_and_decode_uci_short_blocks_half_kernel<<<grid_size, block_size, 0, stream>>>(
      static_cast<const __half*>(d_full_llrs_half),
      static_cast<__half*>(d_sch_llrs_half),
      d_sch_re_indices,
      nof_sch_re,
      d_harq_ack_re_indices,
      nof_harq_ack_re,
      nof_harq_ack_bits,
      static_cast<pusch_uci_short_decode_result*>(d_harq_ack_result),
      d_csi_part1_re_indices,
      nof_csi_part1_re,
      nof_csi_part1_bits,
      static_cast<pusch_uci_short_decode_result*>(d_csi_part1_result),
      nof_bits_per_re,
      bits_per_symbol,
      d_sch_erasure_re_indices,
      nof_sch_erasure_re);

  CHECK_NVFAILURE (cudaPeekAtLastError());
}
