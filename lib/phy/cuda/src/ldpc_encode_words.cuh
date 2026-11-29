// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Block-level LDPC encoder on 32-bit words for the lifting size 384.
///
/// A codeword is N columns of Z = 384 bits, each held as 12 words with bit z of a column at word z / 32, bit
/// z % 32. A base-graph entry (column, shift) contributes the column rotated by the shift, which on this layout
/// is a funnel shift of two neighbouring words, so one thread produces 32 bits of a parity column per step
/// instead of one. The parity columns of rows 4 and above depend only on the systematic columns and the four
/// core parities, so they are computed in parallel across rows and words.
///
/// Usage, by every thread of a block of ldpc_words::THREADS threads: stage the base graph in shared memory with
/// ldpc_words::stage_graph, write the systematic columns 0..Kb-1 of the code buffer, synchronise, then
///   ldpc_words::encode_z384(code, scratch, graph);
/// The code buffer holds N * WORDS words; scratch holds ldpc_words::SCRATCH_WORDS words. On return, the block
/// has synchronised and every column of the codeword is in the code buffer.

#pragma once

#include <cstdint>
#include <cuda_runtime.h>

namespace ldpc_words {

constexpr int Z       = 384;
constexpr int WORDS   = Z / 32;
constexpr int THREADS = 384;
/// Syndromes of the four core rows plus the partial sums of their computation.
constexpr int CORE_ROWS     = 4;
constexpr int SLICES        = THREADS / (CORE_ROWS * WORDS);
constexpr int SCRATCH_WORDS = CORE_ROWS * WORDS * (SLICES + 1);

/// Largest base graph: rows and entries of BG1.
constexpr int MAX_ROWS    = 46;
constexpr int MAX_ENTRIES = 320;
/// Shared memory words of a staged graph: row pointers and packed entries.
constexpr int GRAPH_WORDS = (MAX_ROWS + 1) + MAX_ENTRIES;

/// Base graph of the encoder in shared memory: the entries of row r are [row_ptr[r], row_ptr[r + 1]), each
/// packed as (column << 16) | shift with the shift 0xFFFF for an entry without a circulant.
struct graph {
  const int*      row_ptr;
  const uint32_t* entries;
  int             Kb;
  int             N;
  int             M;
  int             base_graph;
  int             lifting_set_idx;
};

constexpr uint32_t NO_SHIFT = 0xFFFFu;

__device__ __forceinline__ int entry_col(uint32_t e)
{
  return static_cast<int>(e >> 16);
}
__device__ __forceinline__ int entry_shift(uint32_t e)
{
  return ((e & 0xFFFFu) == NO_SHIFT) ? -1 : static_cast<int>(e & 0xFFFFu);
}

/// Copies n words of global memory into shared memory with several loads in flight per thread; every thread
/// calls it and the caller synchronises.
__device__ __forceinline__ void stage_words(uint32_t* s_dst, const uint32_t* d_src, int n)
{
  constexpr int BATCH = 8;
  for (int base = threadIdx.x; base < n; base += BATCH * THREADS) {
    uint32_t v[BATCH];
#pragma unroll
    for (int i = 0; i < BATCH; ++i) {
      const int idx = base + i * THREADS;
      v[i]          = (idx < n) ? d_src[idx] : 0u;
    }
#pragma unroll
    for (int i = 0; i < BATCH; ++i) {
      const int idx = base + i * THREADS;
      if (idx < n) {
        s_dst[idx] = v[i];
      }
    }
  }
}

/// Packs a base graph given in CSR form (row pointers, int8 columns, int16 shifts) into GRAPH_WORDS words of
/// device memory, the layout a staged graph has in shared memory. Called by every thread of one block.
__device__ __forceinline__ void
pack_graph(uint32_t* d_packed, const int* row_ptr, const int8_t* col_idx, const int16_t* shifts, int M)
{
  const int nnz = row_ptr[M];
  for (int i = threadIdx.x; i <= M; i += THREADS) {
    d_packed[i] = static_cast<uint32_t>(row_ptr[i]);
  }
  for (int e = threadIdx.x; e < nnz; e += THREADS) {
    const int shift = shifts[e];
    d_packed[(MAX_ROWS + 1) + e] =
        (static_cast<uint32_t>(col_idx[e]) << 16) | ((shift < 0) ? NO_SHIFT : static_cast<uint32_t>(shift));
  }
}

/// Stages a packed base graph into shared memory; every thread of the block calls it and the caller synchronises.
__device__ __forceinline__ graph
stage_graph(uint32_t* s_graph, const uint32_t* d_packed, int Kb, int N, int M, int base_graph, int lifting_set_idx)
{
  stage_words(s_graph, d_packed, GRAPH_WORDS);
  return {reinterpret_cast<const int*>(s_graph), s_graph + (MAX_ROWS + 1), Kb, N, M, base_graph, lifting_set_idx};
}

/// Reverses the bits of each byte: converts a word of the byte stream (first bit of each byte in its MSB) to the
/// column layout (bit z at bit position z) and back.
__device__ __forceinline__ uint32_t reverse_bits_in_bytes(uint32_t x)
{
  x = ((x & 0x55555555u) << 1) | ((x >> 1) & 0x55555555u);
  x = ((x & 0x33333333u) << 2) | ((x >> 2) & 0x33333333u);
  x = ((x & 0x0F0F0F0Fu) << 4) | ((x >> 4) & 0x0F0F0F0Fu);
  return x;
}

/// Word w of column col rotated so that output bit z is input bit (z + shift) mod Z.
__device__ __forceinline__ uint32_t rotated(const uint32_t* col, int w, int shift)
{
  // q < 2 * WORDS.
  int q             = w + (shift >> 5);
  q                 = (q >= WORDS) ? q - WORDS : q;
  const int      q1 = (q + 1 == WORDS) ? 0 : q + 1;
  const uint32_t lo = col[q];
  const uint32_t hi = col[q1];
  return __funnelshift_r(lo, hi, shift & 31);
}

/// XOR over the entries e = first_entry, first_entry + entry_step, ... of row r with a column below col_limit of
/// the rotated column, word w. The entries are gathered CHUNK at a time so their loads overlap.
template <int CHUNK>
__device__ __forceinline__ uint32_t row_sum(const uint32_t* code,
                                            const graph&    g,
                                            int             row,
                                            int             w,
                                            int             col_limit,
                                            int             first_entry,
                                            int             entry_step,
                                            uint64_t        col_mask)
{
  const int      end  = g.row_ptr[row + 1];
  const uint32_t none = (static_cast<uint32_t>(col_limit) << 16) | NO_SHIFT;
  uint32_t       acc  = 0;
  for (int begin = g.row_ptr[row] + first_entry; begin < end; begin += CHUNK * entry_step) {
    uint32_t entry[CHUNK];
#pragma unroll
    for (int i = 0; i < CHUNK; ++i) {
      const int e = begin + i * entry_step;
      entry[i]    = (e < end) ? g.entries[e] : none;
    }
#pragma unroll
    for (int i = 0; i < CHUNK; ++i) {
      const int col   = entry_col(entry[i]);
      const int shift = entry_shift(entry[i]);
      if ((col < col_limit) && (shift >= 0) && ((col_mask >> col) & 1u)) {
        acc ^= rotated(code + col * WORDS, w, shift);
      }
    }
  }
  return acc;
}

/// Encodes the codeword whose systematic columns are in code. See the file comment for the contract. col_mask
/// names the systematic columns that may be nonzero (bit c for column c); the others are skipped.
__device__ __forceinline__ void
encode_z384(uint32_t* code, uint32_t* scratch, const graph& g, uint64_t col_mask = ~0ull)
{
  // Layouts: partial[SLICES][CORE_ROWS * WORDS], syn[CORE_ROWS][WORDS].
  uint32_t* partial = scratch;
  uint32_t* syn     = scratch + SLICES * CORE_ROWS * WORDS;
  const int t       = threadIdx.x;

  // Core syndromes: s_r = sum of the rotated systematic columns of row r, r < 4. Eight slices of entries per
  // (row, word) output keep every thread busy, then the slices are reduced.
  {
    const int o                            = t % (CORE_ROWS * WORDS);
    const int slice                        = t / (CORE_ROWS * WORDS);
    partial[slice * CORE_ROWS * WORDS + o] = row_sum<3>(code, g, o / WORDS, o % WORDS, g.Kb, slice, SLICES, col_mask);
  }
  __syncthreads();
  if (t < CORE_ROWS * WORDS) {
    uint32_t acc = 0;
#pragma unroll
    for (int slice = 0; slice < SLICES; ++slice) {
      acc ^= partial[slice * CORE_ROWS * WORDS + t];
    }
    syn[t] = acc;
  }
  __syncthreads();

  // Core parities p0..p3 (columns Kb..Kb+3), as in TS 38.212 for either base graph, by warp 0 with one word
  // per lane: p0 is the sum of the syndromes rotated as the lifting set requires, p1 and p3 follow from p0
  // rotated by one where required, and p2 from p3 (BG1) or p1 (BG2). A rotation reads the neighbour lane.
  if (t < 32) {
    const bool      bg1     = (g.base_graph == 1);
    const bool      bg1_i6  = bg1 && (g.lifting_set_idx == 6);
    const bool      bg2_i37 = !bg1 && ((g.lifting_set_idx == 3) || (g.lifting_set_idx == 7));
    const int       w       = (t < WORDS) ? t : 0;
    const uint32_t* s0      = syn + 0 * WORDS;
    const uint32_t* s1      = syn + 1 * WORDS;
    const uint32_t* s2      = syn + 2 * WORDS;
    const uint32_t* s3      = syn + 3 * WORDS;
    auto            rotate  = [](uint32_t value, int w, int shift) {
      // Word w of the vector whose word i is lane i's value, rotated by shift.
      int q             = w + (shift >> 5);
      q                 = (q >= WORDS) ? q - WORDS : q;
      const int      q1 = (q + 1 == WORDS) ? 0 : q + 1;
      const uint32_t lo = __shfl_sync(0xFFFFFFFFu, value, q);
      const uint32_t hi = __shfl_sync(0xFFFFFFFFu, value, q1);
      return __funnelshift_r(lo, hi, shift & 31);
    };
    const uint32_t sum      = s0[w] ^ s1[w] ^ s2[w] ^ s3[w];
    int            p0_shift = 0;
    if (bg1_i6) {
      p0_shift = Z - (105 % Z);
    } else if (!bg1 && !bg2_i37) {
      p0_shift = Z - 1;
    }
    const uint32_t p0         = rotate(sum, w, p0_shift);
    const uint32_t p0_shifted = rotate(p0, w, ((bg1 && !bg1_i6) || bg2_i37) ? 1 : 0);
    const uint32_t p1         = s0[w] ^ p0_shifted;
    const uint32_t p3         = s3[w] ^ p0_shifted;
    const uint32_t p2         = bg1 ? (s2[w] ^ p3) : (s1[w] ^ p1);
    if (t < WORDS) {
      code[(g.Kb + 0) * WORDS + w] = p0;
      code[(g.Kb + 1) * WORDS + w] = p1;
      code[(g.Kb + 2) * WORDS + w] = p2;
      code[(g.Kb + 3) * WORDS + w] = p3;
    }
  }
  __syncthreads();

  // Remaining parities: row r >= 4 defines column Kb + r as the sum of its other entries, all of which are
  // systematic or core parity columns, so every (row, word) is independent.
  const int core_cols = g.Kb + CORE_ROWS;
  // The core parities are never skipped.
  const uint64_t row_mask = col_mask | (0xFull << g.Kb);
  for (int o = t; o < (g.M - CORE_ROWS) * WORDS; o += THREADS) {
    const int row        = CORE_ROWS + o / WORDS;
    const int w          = o % WORDS;
    int       parity_col = -1;
    const int end        = g.row_ptr[row + 1];
    for (int e = g.row_ptr[row]; e < end; ++e) {
      if ((entry_col(g.entries[e]) >= core_cols) && (entry_shift(g.entries[e]) >= 0)) {
        parity_col = entry_col(g.entries[e]);
      }
    }
    if (parity_col >= 0) {
      code[parity_col * WORDS + w] = row_sum<10>(code, g, row, w, core_cols, 0, 1, row_mask);
    }
  }
  __syncthreads();
}

} // namespace ldpc_words
