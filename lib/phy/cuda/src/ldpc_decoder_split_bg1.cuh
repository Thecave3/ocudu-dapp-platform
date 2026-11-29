// SPDX-FileCopyrightText: Copyright (C) 2021-2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/**
 * @file ldpc_decoder_split_bg1.cuh
 * @brief Low-latency fused rate-dematch LDPC decode kernel (two codeblocks per block, half2), BG1 and BG2, any Z.
 *
 * Private header, included once from ldpc_decoder_flexible.cu after the shared helpers
 * (base-graph constant tables, compressed C2V helpers, CRC tables). Not a standalone TU.
 *
 * The decode latency of a transport block is the latency of one codeblock: rows are processed one
 * after the other with a block barrier each, and with every warp of the SM executing the same row
 * chain the kernel is bound by the instructions issued per lifting lane per iteration. This kernel
 * minimises that count:
 *
 *  - Two codeblocks per block, packed as half2 (.x = CB0, .y = CB1): every APP load, subtraction,
 *    min/max, compare and store handles both codeblocks in one instruction. One thread per lane; the
 *    block is Z rounded up to a warp, lanes >= Z idle.
 *  - Only the core columns (BG1: 26, BG2: 14) live in shared memory. The other columns have degree
 *    one: their V2C message is always the channel LLR, their APP is never read by another row and
 *    never output, so they are read from an L1/L2-cached side buffer (prefetched a row ahead) and
 *    never written back. In both base graphs rows 0-3 touch core columns only and every other row
 *    has exactly one degree-one column as its last edge.
 *  - Row bodies are compiled per core degree, so edge loops are branch-free and all table/shared
 *    loads of a row issue together. Per-edge addressing comes from a packed per-Z table
 *    ({col*Z+shift, Z-shift}) uploaded with the shift-table snapshot of the current configuration;
 *    the min1 edge index is tracked as an fp16 pair with HSET2 masks; the C2V signs are stored as
 *    per-edge words so the old C2V of an edge is rebuilt in five instructions.
 *  - The compressed C2V summary (16 bytes per lane and row) is prefetched a row ahead with a
 *    cp.async ring; iteration 0 is a separate instantiation that skips the reconstruction.
 *  - The CRC early-termination check is a block-wide XOR of per-bit weights x^p mod P (shared
 *    memory table) over the hard decisions.
 *  - The rate-dematch load is a coalesced scatter: each thread reads 16-byte chunks of soft bits,
 *    descrambles, de-interleaves and writes them to their codeword positions.
 *
 * Memory per block (codeblock pair p, cb0 = 2p):
 *  - Dynamic shared memory: half2 APP of the core columns, the CRC weight table, the prefetch ring.
 *  - Side buffer (degree-one columns' channel LLRs, half2; only received positions are written, the rest is
 *    masked at use) followed by a copy of the core columns' channel LLRs: the pair's region of @c d_app
 *    (N*Z half2, read back by the HARQ soft-bit export).
 *  - C2V summaries: the pair's region of @c d_c2v, one 16-byte c2v_split_summary per (row, lane).
 */

#pragma once

#define LDPC_SPLIT_MAX_Z 384
#define LDPC_SPLIT_MAX_THREADS LDPC_SPLIT_MAX_Z
#define LDPC_CRC_BITW_MAX (BG1_KB * LDPC_SPLIT_MAX_Z)

// Per-bit CRC weights W[p] = x^p mod P(x), p = distance of the bit from the end of the checked field.
// The CRC of a bit string is the XOR of W[p] over its set bits, so it parallelizes over all threads.
__device__ __align__(16) uint32_t d_ldpc_crc_bitw_24a[LDPC_CRC_BITW_MAX];
__device__ __align__(16) uint32_t d_ldpc_crc_bitw_24b[LDPC_CRC_BITW_MAX];
__device__ __align__(16) uint32_t d_ldpc_crc_bitw_16[LDPC_CRC_BITW_MAX];

// Phase timestamps (globaltimer, ns) of the last launch, per block: 0 start, 1 pre-fill done, 2 soft bits loaded,
// 3 first iteration done, 4 first CRC done, 5 end. Read with ldpc_decoder_split_read_trace().
#define LDPC_SPLIT_TRACE_BLOCKS 128
#define LDPC_SPLIT_TRACE_POINTS 8
__device__ unsigned long long d_ldpc_split_trace[LDPC_SPLIT_TRACE_BLOCKS][LDPC_SPLIT_TRACE_POINTS];

#ifdef OCUDU_LDPC_SPLIT_TRACE
__device__ __forceinline__ unsigned long long split_globaltimer()
{
  unsigned long long t;
  asm volatile("mov.u64 %0, %%globaltimer;" : "=l"(t));
  return t;
}
#define LDPC_SPLIT_TRACE(point)                                                                                        \
  do {                                                                                                                 \
    if (threadIdx.x == 0 && blockIdx.x < LDPC_SPLIT_TRACE_BLOCKS) {                                                    \
      d_ldpc_split_trace[blockIdx.x][(point)] = split_globaltimer();                                                   \
    }                                                                                                                  \
  } while (0)
#else
#define LDPC_SPLIT_TRACE(point)                                                                                        \
  do {                                                                                                                 \
  } while (0)
#endif

// Core degree per row (edges on core columns): rows 0-3 have no degree-one column, every other row has one
// as its last edge. Generated from the base-graph tables.
__device__ __constant__ uint8_t d_bg1_split_core_deg[BG1_M] = {19, 19, 19, 19, 2, 7, 8, 6, 9, 8, 6, 7, 6, 5, 6, 6,
                                                               5,  5,  5,  5,  5, 5, 4, 4, 5, 4, 4, 3, 4, 4, 4, 4,
                                                               4,  4,  4,  4,  4, 3, 4, 4, 3, 4, 3, 4, 4, 3};
__device__ __constant__ uint8_t d_bg2_split_core_deg[BG2_M] = {8, 10, 8, 10, 3, 5, 5, 5, 3, 4, 4, 4, 3, 4,
                                                               4, 3,  4, 4,  3, 3, 3, 3, 2, 3, 3, 2, 4, 2,
                                                               3, 2,  4, 2,  3, 3, 3, 3, 3, 2, 3, 3, 3, 3};

// Compile-time base-graph geometry.
template <int BG>
struct split_bg {
  static constexpr int                             N           = (BG == 1) ? BG1_N : BG2_N;
  static constexpr int                             M           = (BG == 1) ? BG1_M : BG2_M;
  static constexpr int                             Kb          = (BG == 1) ? BG1_KB : BG2_KB;
  static constexpr int                             CORE        = (BG == 1) ? 26 : 14;
  static constexpr int                             SIDE        = N - CORE;
  static constexpr int                             MAX_ROW_DEG = (BG == 1) ? BG1_MAX_DEG : BG2_MAX_DEG;
  __device__ static __forceinline__ const int16_t* row_ptr() { return (BG == 1) ? d_bg1_row_ptr : d_bg2_row_ptr; }
  __device__ static __forceinline__ const uint8_t* core_deg()
  {
    return (BG == 1) ? d_bg1_split_core_deg : d_bg2_split_core_deg;
  }
};

// Dynamic shared memory holds only the core-column APP half2 buffer (39 KiB for BG1 Z=384, 21 KiB for BG2 Z=384).
// CRC weights are read directly via __ldg() (shared L1/L2 across all resident blocks) and thread-private C2V/side
// fetches are prefetched in registers, enabling 2 blocks/SM on 100 KiB SMs (GB10/sm_86/sm_89/sm_120) and enabling
// the split kernel on 64 KiB SMs (sm_75).
__host__ __device__ __forceinline__ int split_core_cols(int bg)
{
  return (bg == 1) ? 26 : 14;
}
__host__ __device__ __forceinline__ int split_kb(int bg)
{
  return (bg == 1) ? BG1_KB : BG2_KB;
}
__host__ __device__ __forceinline__ int split_round16(int bytes)
{
  return (bytes + 15) & ~15;
}
__host__ __device__ __forceinline__ int split_app_bytes(int bg, int Z)
{
  return split_round16(split_core_cols(bg) * Z * 4);
}
__host__ __device__ __forceinline__ int split_shmem_bytes(int bg, int Z)
{
  return split_app_bytes(bg, Z);
}
__host__ __device__ __forceinline__ int split_threads(int Z)
{
  return ((Z + 31) / 32) * 32;
}
__host__ __device__ __forceinline__ int split_summary_bytes(int bg, int Z)
{
  return ((bg == 1) ? BG1_M : BG2_M) * Z * 16;
}

// Packed per-Z edge entry: bits 0-15 = col*Z + shift for core columns, (col-CORE)*Z + shift for degree-one
// columns; bits 16-31 = Z - shift (wrap threshold of the lane index).
static inline uint32_t split_pack_edge(int bg, int Z, int col, int shift)
{
  const int core = split_core_cols(bg);
  const int base = (col < core) ? (col * Z + shift) : ((col - core) * Z + shift);
  return static_cast<uint32_t>(base & 0xFFFF) | (static_cast<uint32_t>(Z - shift) << 16);
}

static void init_crc_bit_weights_ldpc()
{
  static bool initialized = false;
  if (initialized)
    return;
  static uint32_t h_w24a[LDPC_CRC_BITW_MAX];
  static uint32_t h_w24b[LDPC_CRC_BITW_MAX];
  static uint32_t h_w16[LDPC_CRC_BITW_MAX];
  uint32_t        w24a = 1, w24b = 1, w16 = 1;
  for (int p = 0; p < LDPC_CRC_BITW_MAX; p++) {
    h_w24a[p] = w24a;
    h_w24b[p] = w24b;
    h_w16[p]  = w16;
    w24a <<= 1;
    if (w24a & (1u << 24))
      w24a ^= (1u << 24) | CRC24A_POLY_LDPC;
    w24b <<= 1;
    if (w24b & (1u << 24))
      w24b ^= (1u << 24) | CRC24B_POLY_LDPC;
    w16 <<= 1;
    if (w16 & (1u << 16))
      w16 ^= (1u << 16) | CRC16_POLY_LDPC;
  }
  cudaMemcpyToSymbol(d_ldpc_crc_bitw_24a, h_w24a, sizeof(h_w24a));
  cudaMemcpyToSymbol(d_ldpc_crc_bitw_24b, h_w24b, sizeof(h_w24b));
  cudaMemcpyToSymbol(d_ldpc_crc_bitw_16, h_w16, sizeof(h_w16));
  initialized = true;
}

// Optional result sinks of the fused kernel beyond the decoder's own buffers (any pointer may be null; the TB CRC
// needs all four of its pointers).
struct ldpc_split_results {
  // [num_cbs] 1 when the codeblock's soft bits carry information
  int* cb_has_info;
  // [num_cbs] copy of the per-codeblock CRC status (0 = pass)
  int* cb_crc_out;
  // [num_cbs] x^(TB bits after the codeblock) mod the CRC24A polynomial
  const uint32_t* tb_shift_mul;
  // [num_cbs] per-codeblock contribution to the TB CRC
  uint32_t* tb_crc_partials;
  // zero between decodes; the last block of a decode resets it
  unsigned int* tb_done_counter;
  // 1 when the TB CRC passes
  int* tb_crc_result;
};

// Compressed C2V summary of one row and one lane (both codeblocks, 16 bytes): NMS-scaled |min1| and |min2| as
// half2, and the C2V signs: sgn_lo bit e / 16+e = sign of edge e < 16 (CB0 / CB1); sgn_hi bits 0-2 / 16-18 =
// edges 16-18, bits 4-8 / 20-24 = min1 edge index (CB0 / CB1).
struct __align__(16) c2v_split_summary {
  uint32_t min1;
  uint32_t min2;
  uint32_t sgn_lo;
  uint32_t sgn_hi;
};
static_assert(sizeof(c2v_split_summary) == 16, "split C2V summary must stay 16 bytes");

__device__ __forceinline__ uint32_t split_h2u(half2 v)
{
  return *reinterpret_cast<uint32_t*>(&v);
}
__device__ __forceinline__ half2 split_u2h(uint32_t v)
{
  return *reinterpret_cast<half2*>(&v);
}

// Per-component masks (0xFFFF in the low and/or high halfword).
__device__ __forceinline__ uint32_t split_hlt2_mask(half2 a, half2 b)
{
#if defined(CUDART_VERSION) && (CUDART_VERSION >= 12020)
  return __hlt2_mask(a, b);
#else
  uint32_t r = split_h2u(__hlt2(a, b));
  return ((r & 0xFFFFu) ? 0xFFFFu : 0u) | ((r >> 16) ? 0xFFFF0000u : 0u);
#endif
}
__device__ __forceinline__ uint32_t split_heq2_mask(half2 a, half2 b)
{
#if defined(CUDART_VERSION) && (CUDART_VERSION >= 12020)
  return __heq2_mask(a, b);
#else
  uint32_t r = split_h2u(__heq2(a, b));
  return ((r & 0xFFFFu) ? 0xFFFFu : 0u) | ((r >> 16) ? 0xFFFF0000u : 0u);
#endif
}

__device__ __forceinline__ uint32_t split_lds32(uint32_t addr)
{
  uint32_t v;
  asm volatile("ld.shared.b32 %0, [%1];" : "=r"(v) : "r"(addr));
  return v;
}
__device__ __forceinline__ void split_sts32(uint32_t addr, uint32_t v)
{
  asm volatile("st.shared.b32 [%0], %1;" ::"r"(addr), "r"(v));
}

// Asynchronous global->shared copies (sm_80+); synchronous fallback elsewhere.
__device__ __forceinline__ void split_cp_async16(uint32_t s_dst, const void* g_src)
{
#if defined(__CUDA_ARCH__) && (__CUDA_ARCH__ >= 800)
  asm volatile("cp.async.cg.shared.global [%0], [%1], 16;" ::"r"(s_dst), "l"(g_src));
#else
  uint4 v = *reinterpret_cast<const uint4*>(g_src);
  asm volatile("st.shared.v4.b32 [%0], {%1, %2, %3, %4};" ::"r"(s_dst), "r"(v.x), "r"(v.y), "r"(v.z), "r"(v.w));
#endif
}
__device__ __forceinline__ void split_cp_async4(uint32_t s_dst, const void* g_src)
{
#if defined(__CUDA_ARCH__) && (__CUDA_ARCH__ >= 800)
  asm volatile("cp.async.ca.shared.global [%0], [%1], 4;" ::"r"(s_dst), "l"(g_src));
#else
  uint32_t v = *reinterpret_cast<const uint32_t*>(g_src);
  asm volatile("st.shared.b32 [%0], %1;" ::"r"(s_dst), "r"(v));
#endif
}
__device__ __forceinline__ void split_cp_commit()
{
#if defined(__CUDA_ARCH__) && (__CUDA_ARCH__ >= 800)
  asm volatile("cp.async.commit_group;");
#endif
}
template <int N>
__device__ __forceinline__ void split_cp_wait()
{
#if defined(__CUDA_ARCH__) && (__CUDA_ARCH__ >= 800)
  asm volatile("cp.async.wait_group %0;" ::"n"(N));
#endif
}
__device__ __forceinline__ uint4 split_lds128(uint32_t addr)
{
  uint4 v;
  asm volatile("ld.shared.v4.b32 {%0, %1, %2, %3}, [%4];" : "=r"(v.x), "=r"(v.y), "=r"(v.z), "=r"(v.w) : "r"(addr));
  return v;
}

__device__ __forceinline__ half2 split_idx_from_summary(uint32_t sgn_hi)
{
  return __halves2half2(__int2half_rn(static_cast<int>((sgn_hi >> 4) & 0x1Fu)),
                        __int2half_rn(static_cast<int>((sgn_hi >> 20) & 0x1Fu)));
}

// idx / Z and idx % Z for a runtime Z with a reciprocal multiply and an exact fix-up.
__device__ __forceinline__ void split_divmod_z(int idx, int Z, float inv_Z, int& col, int& z)
{
  col = __float2int_rz(__int2float_rn(idx) * inv_Z);
  z   = idx - col * Z;
  if (z < 0) {
    col--;
    z += Z;
  } else if (z >= Z) {
    col++;
    z -= Z;
  }
}

// Direct rate-dematch soft-bit scatter (no repetition). The received soft bits of both codeblocks are read as
// 16-byte chunks (fully coalesced, all loads of a thread issued together), descrambled, de-interleaved and
// written to their codeword positions: core columns to shared memory, degree-one columns to the side buffer.
// Punctured, filler and unreceived positions were pre-filled by the caller.
template <int QM, int CORE, int ZT>
__device__ __forceinline__ void split_scatter_llrs(const __half* __restrict__ llrs,
                                                   const unsigned int* __restrict__ seq,
                                                   int          scramble_offset,
                                                   int          lane,
                                                   int          Z,
                                                   float        inv_Z,
                                                   int          E0,
                                                   unsigned int off0,
                                                   int          E1,
                                                   unsigned int off1,
                                                   int          Kd_cb,
                                                   int          filler_count,
                                                   int          Ncb_eff,
                                                   int          k0_eff,
                                                   __half*      s_app_h,
                                                   __half*      side_h,
                                                   __half       clamp,
                                                   uint32_t&    info0,
                                                   uint32_t&    info1)
{
  // soft bits per 16-byte chunk
  constexpr int CH = 8;
  // chunks per thread per trip (covers two codeblocks of E <= 15360 at Z = 384 in one trip)
  constexpr int BATCH = 10;
  const int     K0    = E0 / QM;
  const int     K1    = E1 / QM;
  // Chunk grids start at the 16-byte boundary at or before each codeblock's first soft bit.
  const unsigned int base0   = off0 & ~7u;
  const unsigned int base1   = off1 & ~7u;
  const int          nof_ch0 = (E0 > 0) ? static_cast<int>((off0 + E0 - base0 + CH - 1) / CH) : 0;
  const int          nof_ch1 = (E1 > 0) ? static_cast<int>((off1 + E1 - base1 + CH - 1) / CH) : 0;
  const int          nof_ch  = nof_ch0 + nof_ch1;
  const uint4*       llrs4   = reinterpret_cast<const uint4*>(llrs);

  for (int c0 = lane; c0 < nof_ch; c0 += BATCH * Z) {
    uint4    data[BATCH];
    uint32_t sbits[BATCH];
#pragma unroll
    for (int b = 0; b < BATCH; b++) {
      const int          c      = c0 + b * Z;
      const bool         ok     = (c < nof_ch);
      const bool         second = (c >= nof_ch0);
      const unsigned int src =
          ok ? ((second ? base1 : base0) + static_cast<unsigned int>(second ? (c - nof_ch0) : c) * CH) : base0;
      data[b] = __ldg(llrs4 + (src / CH));
      // bit 31-j = scrambling bit of soft bit j of the chunk
      sbits[b] = 0u;
      if (seq != nullptr) {
        const int      gp = scramble_offset + static_cast<int>(src);
        const int      wi = gp >> 5;
        const int      sh = gp & 31;
        const uint32_t w0 = __ldg(seq + wi) << sh;
        const uint32_t w1 = (sh + CH > 32) ? (__ldg(seq + wi + 1) >> (32 - sh)) : 0u;
        sbits[b]          = w0 | w1;
      }
    }
#pragma unroll
    for (int b = 0; b < BATCH; b++) {
      const int c = c0 + b * Z;
      if (c >= nof_ch)
        break;
      const bool         second   = (c >= nof_ch0);
      const int          cb       = second ? 1 : 0;
      const unsigned int base     = second ? base1 : base0;
      const unsigned int off      = second ? off1 : off0;
      const int          E        = second ? E1 : E0;
      const int          K        = second ? K1 : K0;
      const unsigned int src      = base + static_cast<unsigned int>(second ? (c - nof_ch0) : c) * CH;
      const uint32_t     words[4] = {data[b].x, data[b].y, data[b].z, data[b].w};
      {
        // A soft bit other than +0 / -0 marks the codeblock as carrying information. Interior chunks
        // test their four words at once; the two edge chunks of a codeblock test bit by bit.
        const int lo = max(0, static_cast<int>(off) - static_cast<int>(src));
        const int hi = min(CH, static_cast<int>(off + static_cast<unsigned int>(E)) - static_cast<int>(src));
        uint32_t  inf;
        if (lo == 0 && hi == CH) {
          inf = (words[0] | words[1] | words[2] | words[3]) & 0x7FFF7FFFu;
        } else {
          inf = 0u;
#pragma unroll
          for (int j = 0; j < CH; j++) {
            inf |= (j >= lo && j < hi) ? ((words[j / 2] >> (16 * (j & 1))) & 0x7FFFu) : 0u;
          }
        }
        info0 |= second ? 0u : inf;
        info1 |= second ? inf : 0u;
      }
#pragma unroll
      for (int j = 0; j < CH; j++) {
        const int src_pos = static_cast<int>(src + j) - static_cast<int>(off);
        if (src_pos < 0 || src_pos >= E)
          continue;
        // De-interleave: soft bit src_pos = i*QM + q came from rate-matched index q*K + i.
        int i, q;
        if constexpr (QM == 1) {
          i = src_pos;
          q = 0;
        } else if constexpr (QM == 2) {
          i = src_pos >> 1;
          q = src_pos & 1;
        } else if constexpr (QM == 4) {
          i = src_pos >> 2;
          q = src_pos & 3;
        } else if constexpr (QM == 8) {
          i = src_pos >> 3;
          q = src_pos & 7;
        }
        // QM == 6, exact for src_pos < 2^16
        else {
          i = (src_pos * 43691) >> 18;
          q = src_pos - i * 6;
        }
        int eff = q * K + i + k0_eff;
        eff -= (eff >= Ncb_eff) ? Ncb_eff : 0;
        const int cb_pos = eff + ((eff >= Kd_cb) ? filler_count : 0);
        const int idx    = cb_pos + 2 * Z;
        int       col, z;
        if constexpr (ZT > 0) {
          // constant divisor: multiply-shift
          col = idx / ZT;
          z   = idx - col * ZT;
        } else {
          split_divmod_z(idx, Z, inv_Z, col, z);
        }
        unsigned short r = static_cast<unsigned short>(words[j / 2] >> (16 * (j & 1)));
        r ^= static_cast<unsigned short>(((sbits[b] >> (31 - j)) & 1u) << 15);
        const __half v = clamp_half(__ushort_as_half(r), clamp);
        if (col < CORE) {
          s_app_h[2 * (col * Z + z) + cb] = v;
        } else {
          side_h[2 * ((col - CORE) * Z + z) + cb] = v;
        }
      }
    }
  }
}

// True when codeword position idx (>= 2Z, beyond the filler region) carries a received soft bit of a codeblock
// with E soft bits: its rate-matched index (idx - 2Z - F - k0) mod Ncb_eff is below E.
__device__ __forceinline__ bool split_received(int idx, int Z, int filler_count, int Ncb_eff, int k0_eff, int E)
{
  int d = idx - 2 * Z - filler_count - k0_eff;
  d += (d < 0) ? Ncb_eff : 0;
  return d < E;
}

// Per-thread context shared by the row bodies.
struct split_ctx {
  int lane;
  int Z;
  // lane < Z (compile-time true for the specialised lifting size)
  bool     active;
  uint32_t s_app_base;
  // Packed edge table of this decode, in the kernel parameter space.
  const uint32_t* edges;
  // Bit r-4 set: the degree-one column of row r holds a received soft bit for this lane (CB0 / CB1). Unreceived
  // positions of the side buffer are never written (no zero-fill); their LLR is masked to zero at use.
  unsigned long long rcv0;
  unsigned long long rcv1;
  half2              scale2;
  half2              offset2;
  half2              clamp2;
};

// One base-graph row of core degree NC for this lane (both codeblocks). HAS_PARITY: the row's last edge is a
// degree-one column whose channel LLR pair was prefetched into parity_v2c.
template <int NC, bool HAS_PARITY, bool OFFSET_ZERO, bool FIRST>
__device__ __forceinline__ void split_process_row(const split_ctx&         c,
                                                  int                      edge_off,
                                                  const c2v_split_summary& old,
                                                  uint32_t                 parity_v2c,
                                                  c2v_split_summary* __restrict__ out)
{
  constexpr uint32_t SIGN2 = 0x80008000u;
  const half2        big2  = __float2half2_rn(65504.0f);
  const half2        zero2 = __float2half2_rn(0.0f);

  // All edge entries, addresses and APP loads of the row up front.
  uint32_t addr[NC];
  uint32_t app[NC];
#pragma unroll
  for (int e = 0; e < NC; e++) {
    const uint32_t ent = c.edges[edge_off + e];
    int            pos = static_cast<int>(ent & 0xFFFFu) + c.lane;
    pos -= (static_cast<uint32_t>(c.lane) >= (ent >> 16)) ? c.Z : 0;
    addr[e] = c.s_app_base + static_cast<uint32_t>(pos) * 4u;
    app[e]  = split_lds32(addr[e]);
  }

  const half2 old_idx2h = FIRST ? zero2 : split_idx_from_summary(old.sgn_hi);
  half2       min1 = big2, min2 = big2;
  uint32_t    idx2h   = 0;
  uint32_t    xor_acc = 0;
  uint32_t    cache[NC];

  auto track = [&](uint32_t v2c, half2 e2h) {
    xor_acc ^= v2c;
    half2    ab = __habs2(split_u2h(v2c));
    uint32_t lt = split_hlt2_mask(ab, min1);
    min2        = __hmin2(min2, __hmax2(ab, min1));
    min1        = __hmin2(min1, ab);
    idx2h       = (idx2h & ~lt) | (split_h2u(e2h) & lt);
  };

// Pass 1: V2C of every edge, min1/min2/index/sign parity for both codeblocks.
#pragma unroll
  for (int e = 0; e < NC; e++) {
    const half2 e2h = __float2half2_rn(static_cast<float>(e));
    uint32_t    v2c;
    if constexpr (FIRST) {
      v2c = app[e];
    } else {
      const uint32_t m   = split_heq2_mask(old_idx2h, e2h);
      const uint32_t mag = (old.min1 & ~m) | (old.min2 & m);
      const uint32_t sg  = ((e < 16) ? (old.sgn_lo << (15 - e)) : (old.sgn_hi << (15 - (e - 16)))) & SIGN2;
      v2c                = split_h2u(__hsub2(split_u2h(app[e]), split_u2h(mag | sg)));
    }
    cache[e] = v2c;
    track(v2c, e2h);
  }
  if constexpr (HAS_PARITY) {
    // Degree-one column: V2C is the channel LLR (prefetched); no APP to update.
    track(parity_v2c, __float2half2_rn(static_cast<float>(NC)));
  }

  const uint32_t parity = xor_acc & SIGN2;
  half2          sm1, sm2;
  if constexpr (OFFSET_ZERO) {
    sm1 = __hmul2(c.scale2, min1);
    sm2 = __hmul2(c.scale2, min2);
  } else {
    sm1 = __hmin2(__hmax2(__hsub2(__hmul2(c.scale2, min1), c.offset2), zero2), c.clamp2);
    sm2 = __hmin2(__hmax2(__hsub2(__hmul2(c.scale2, min2), c.offset2), zero2), c.clamp2);
  }
  const uint32_t sm1u = split_h2u(sm1);
  const uint32_t sm2u = split_h2u(sm2);

  // Pass 2: new C2V of every edge, APP update, C2V sign words.
  uint32_t sgn_lo = 0, sgn_hi = 0;
#pragma unroll
  for (int e = 0; e < NC; e++) {
    const half2    e2h      = __float2half2_rn(static_cast<float>(e));
    const uint32_t m        = split_heq2_mask(split_u2h(idx2h), e2h);
    const uint32_t mag      = (sm1u & ~m) | (sm2u & m);
    const uint32_t c2v_sign = (cache[e] ^ parity) & SIGN2;
    const uint32_t app_new  = split_h2u(__hadd2(split_u2h(cache[e]), split_u2h(mag | c2v_sign)));
    split_sts32(addr[e], app_new);
    if (e < 16) {
      sgn_lo |= c2v_sign >> (15 - e);
    } else {
      sgn_hi |= c2v_sign >> (15 - (e - 16));
    }
  }
  const uint32_t idx_bits = (static_cast<uint32_t>(__half2int_rn(__low2half(split_u2h(idx2h)))) << 4) |
                            (static_cast<uint32_t>(__half2int_rn(__high2half(split_u2h(idx2h)))) << 20);
  c2v_split_summary ns;
  ns.min1   = sm1u;
  ns.min2   = sm2u;
  ns.sgn_lo = sgn_lo;
  ns.sgn_hi = sgn_hi | idx_bits;
  *out      = ns;
}

// Rows 0-3 (core columns only): BG1 degree 19, BG2 degrees 8 and 10. Other rows: core degree 2..9 plus the
// degree-one column.
template <bool OFFSET_ZERO, bool FIRST>
__device__ __forceinline__ void split_dispatch_row(const split_ctx&         c,
                                                   bool                     has_parity,
                                                   int                      deg,
                                                   int                      edge_off,
                                                   const c2v_split_summary& old,
                                                   uint32_t                 par,
                                                   c2v_split_summary* __restrict__ out)
{
#define SPLIT_ROW(NC, HP) split_process_row<NC, HP, OFFSET_ZERO, FIRST>(c, edge_off, old, par, out)
  if (!has_parity) {
    switch (deg) {
      case 8:
        SPLIT_ROW(8, false);
        break;
      case 10:
        SPLIT_ROW(10, false);
        break;
      default:
        SPLIT_ROW(19, false);
        break;
    }
  } else {
    switch (deg) {
      case 2:
        SPLIT_ROW(2, true);
        break;
      case 3:
        SPLIT_ROW(3, true);
        break;
      case 4:
        SPLIT_ROW(4, true);
        break;
      case 5:
        SPLIT_ROW(5, true);
        break;
      case 6:
        SPLIT_ROW(6, true);
        break;
      case 7:
        SPLIT_ROW(7, true);
        break;
      case 8:
        SPLIT_ROW(8, true);
        break;
      default:
        SPLIT_ROW(9, true);
        break;
    }
  }
#undef SPLIT_ROW
}

// Prefetch thread-private old C2V summary (16 B) and degree-one side channel LLR (4 B) into registers via __ldg().
template <int BG, bool FIRST>
__device__ __forceinline__ void split_prefetch_row(int              row,
                                                   const split_ctx& c,
                                                   const c2v_split_summary* __restrict__ summ,
                                                   const half2* __restrict__ side,
                                                   c2v_split_summary& out_old,
                                                   uint32_t&          out_par)
{
  using G = split_bg<BG>;
  out_old = {0u, 0u, 0u, 0u};
  out_par = 0x7BFF7BFFu;
  if (!c.active)
    return;
  if constexpr (!FIRST) {
    const uint4 v  = __ldg(reinterpret_cast<const uint4*>(summ + row * c.Z + c.lane));
    out_old.min1   = v.x;
    out_old.min2   = v.y;
    out_old.sgn_lo = v.z;
    out_old.sgn_hi = v.w;
  }
  if (row >= 4) {
    const uint32_t ent = c.edges[G::row_ptr()[row + 1] - 1];
    int            pos = static_cast<int>(ent & 0xFFFFu) + c.lane;
    pos -= (static_cast<uint32_t>(c.lane) >= (ent >> 16)) ? c.Z : 0;
    uint32_t       par = __ldg(reinterpret_cast<const uint32_t*>(side) + pos);
    const uint32_t m0  = ((c.rcv0 >> (row - 4)) & 1ull) ? 0x0000FFFFu : 0u;
    const uint32_t m1  = ((c.rcv1 >> (row - 4)) & 1ull) ? 0xFFFF0000u : 0u;
    out_par            = par & (m0 | m1);
  }
}

template <int BG, bool OFFSET_ZERO, bool FIRST>
__device__ __forceinline__ void split_run_iteration(const split_ctx& ctx,
                                                    c2v_split_summary* __restrict__ summ,
                                                    const half2* __restrict__ side,
                                                    const uint8_t* __restrict__ s_active_rows,
                                                    int nof_active_rows)
{
  using G           = split_bg<BG>;
  const int  lane   = ctx.lane;
  const int  Z      = ctx.Z;
  const bool active = ctx.active;

  int               cur_row = static_cast<int>(s_active_rows[0]);
  c2v_split_summary cur_old;
  uint32_t          cur_par;
  split_prefetch_row<BG, FIRST>(cur_row, ctx, summ, side, cur_old, cur_par);

  for (int k = 0; k < nof_active_rows; k++) {
    c2v_split_summary next_old = {0u, 0u, 0u, 0u};
    uint32_t          next_par = 0x7BFF7BFFu;
    int               next_row = cur_row;
    if (k + 1 < nof_active_rows) {
      next_row = static_cast<int>(s_active_rows[k + 1]);
      split_prefetch_row<BG, FIRST>(next_row, ctx, summ, side, next_old, next_par);
    }
    if (active) {
      const int deg      = G::core_deg()[cur_row];
      const int edge_off = G::row_ptr()[cur_row];
      split_dispatch_row<OFFSET_ZERO, FIRST>(
          ctx, cur_row >= 4, deg, edge_off, cur_old, cur_par, summ + cur_row * Z + lane);
    }
    __syncthreads();
    cur_row = next_row;
    cur_old = next_old;
    cur_par = next_par;
  }
}

__device__ __forceinline__ uint8_t split_fp16_to_host_i8(uint16_t raw_h)
{
  const float v   = __half2float(__ushort_as_half(raw_h));
  const float mag = fabsf(v) * 4.0f + 0.5f;
  int         s   = static_cast<int>(fminf(mag, 120.0f));
  s               = (v < 0.0f) ? -s : s;
  return static_cast<uint8_t>(static_cast<int8_t>(s));
}

// HARQ soft-bit export: converts the channel LLRs kept in the pair regions to the host int8 LLR scale and layout
// (per codeblock, first export_per_cb <= (N - 2) * Z values starting after the punctured systematic bits).
// Processes codeblock pairs so each packed half2 word in `regions` is loaded once for both CB0 and CB1,
// and uses 16-byte loads / 4-byte packed stores whenever Z and export_per_cb are multiples of 4.
__global__ void ldpc_split_export_int8_kernel(const uint32_t* __restrict__ regions,
                                              int   nof_cbs,
                                              int   N,
                                              int   core,
                                              int   Z,
                                              float inv_Z,
                                              const int* __restrict__ d_rm_lengths,
                                              int filler_count,
                                              int Ncb_eff,
                                              int k0_eff,
                                              int export_per_cb,
                                              int8_t* __restrict__ out)
{
  const int side = N - core;
  const int pair = blockIdx.y;
  const int cb0  = pair * 2;
  if (cb0 >= nof_cbs)
    return;
  const int  cb1       = cb0 + 1;
  const bool cb1_valid = (cb1 < nof_cbs);

  const uint32_t* region = regions + static_cast<size_t>(pair) * N * Z;
  const int       E0     = d_rm_lengths[cb0];
  const int       E1     = cb1_valid ? d_rm_lengths[cb1] : 0;
  int8_t*         out0   = out + static_cast<size_t>(cb0) * export_per_cb;
  int8_t*         out1   = cb1_valid ? (out + static_cast<size_t>(cb1) * export_per_cb) : nullptr;

  if (((Z & 3) == 0) && ((export_per_cb & 3) == 0)) {
    const int n4       = export_per_cb >> 2;
    uint32_t* out0_u32 = reinterpret_cast<uint32_t*>(out0);
    uint32_t* out1_u32 = reinterpret_cast<uint32_t*>(out1);
    for (int i4 = blockIdx.x * blockDim.x + threadIdx.x; i4 < n4; i4 += blockDim.x * gridDim.x) {
      const int i   = i4 << 2;
      const int idx = i + 2 * Z;
      int       col, z;
      split_divmod_z(idx, Z, inv_Z, col, z);
      const bool is_side = (col >= core);
      uint32_t   pack0   = 0u;
      uint32_t   pack1   = 0u;
      if (is_side) {
        const bool r0_0 = split_received(idx + 0, Z, filler_count, Ncb_eff, k0_eff, E0);
        const bool r0_1 = split_received(idx + 1, Z, filler_count, Ncb_eff, k0_eff, E0);
        const bool r0_2 = split_received(idx + 2, Z, filler_count, Ncb_eff, k0_eff, E0);
        const bool r0_3 = split_received(idx + 3, Z, filler_count, Ncb_eff, k0_eff, E0);
        const bool r1_0 = cb1_valid && split_received(idx + 0, Z, filler_count, Ncb_eff, k0_eff, E1);
        const bool r1_1 = cb1_valid && split_received(idx + 1, Z, filler_count, Ncb_eff, k0_eff, E1);
        const bool r1_2 = cb1_valid && split_received(idx + 2, Z, filler_count, Ncb_eff, k0_eff, E1);
        const bool r1_3 = cb1_valid && split_received(idx + 3, Z, filler_count, Ncb_eff, k0_eff, E1);
        if (r0_0 || r0_1 || r0_2 || r0_3 || r1_0 || r1_1 || r1_2 || r1_3) {
          const uint4 v = *reinterpret_cast<const uint4*>(region + (col - core) * Z + z);
          pack0         = (r0_0 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.x))) : 0u) |
                  ((r0_1 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.y))) : 0u) << 8) |
                  ((r0_2 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.z))) : 0u) << 16) |
                  ((r0_3 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.w))) : 0u) << 24);
          if (cb1_valid) {
            pack1 =
                (r1_0 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.x >> 16))) : 0u) |
                ((r1_1 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.y >> 16))) : 0u) << 8) |
                ((r1_2 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.z >> 16))) : 0u) << 16) |
                ((r1_3 ? static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.w >> 16))) : 0u) << 24);
          }
        }
      } else {
        const uint4 v = *reinterpret_cast<const uint4*>(region + (side + col) * Z + z);
        pack0         = static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.x))) |
                (static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.y))) << 8) |
                (static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.z))) << 16) |
                (static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.w))) << 24);
        if (cb1_valid) {
          pack1 = static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.x >> 16))) |
                  (static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.y >> 16))) << 8) |
                  (static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.z >> 16))) << 16) |
                  (static_cast<uint32_t>(split_fp16_to_host_i8(static_cast<uint16_t>(v.w >> 16))) << 24);
        }
      }
      out0_u32[i4] = pack0;
      if (cb1_valid) {
        out1_u32[i4] = pack1;
      }
    }
    return;
  }

  for (int i = blockIdx.x * blockDim.x + threadIdx.x; i < export_per_cb; i += blockDim.x * gridDim.x) {
    const int idx = i + 2 * Z;
    int       col, z;
    split_divmod_z(idx, Z, inv_Z, col, z);
    const int      stored   = (col < core) ? (side + col) : (col - core);
    const uint32_t raw_pair = region[stored * Z + z];
    uint16_t       r0       = static_cast<uint16_t>(raw_pair & 0xFFFFu);
    if (col >= core && !split_received(idx, Z, filler_count, Ncb_eff, k0_eff, E0))
      r0 = 0u;
    out0[i] = static_cast<int8_t>(split_fp16_to_host_i8(r0));
    if (cb1_valid) {
      uint16_t r1 = static_cast<uint16_t>(raw_pair >> 16);
      if (col >= core && !split_received(idx, Z, filler_count, Ncb_eff, k0_eff, E1))
        r1 = 0u;
      out1[i] = static_cast<int8_t>(split_fp16_to_host_i8(r1));
    }
  }
}

// ZT > 0 compiles the kernel for that lifting size (the dominant Z = 384 keeps compile-time addressing), ZT = 0
// takes Z at run time.
template <int BG, bool OFFSET_ZERO, int ZT>
__global__ void __launch_bounds__(LDPC_SPLIT_MAX_THREADS, 2)
    ldpc_decode_direct_split_kernel(const __half* __restrict__ d_rate_matched_llrs,
                                    __half* __restrict__ d_app,
                                    __half* __restrict__ d_c2v,
                                    uint32_t* __restrict__ d_output,
                                    int                                           output_stride,
                                    int                                           max_iterations,
                                    __half                                        scale,
                                    __half                                        offset,
                                    __half                                        clamp,
                                    int                                           num_cbs,
                                    int                                           Z_runtime,
                                    const __grid_constant__ ldpc_split_edge_table edges,
                                    int                                           Q_m,
                                    int                                           N_cb,
                                    int                                           k0,
                                    const int* __restrict__ d_rm_lengths,
                                    const unsigned int* __restrict__ d_rm_offsets,
                                    const unsigned int* __restrict__ d_scramble_seq,
                                    int scramble_offset,
                                    int* __restrict__ d_iterations,
                                    bool crc_early_termination,
                                    int  crc_check_bits,
                                    int  crc_type,
                                    int* __restrict__ d_crc_results,
                                    int filler_start,
                                    int filler_count,
                                    uint8_t* __restrict__ d_tb_output,
                                    int                tb_bits,
                                    int                tb_cb_info_bits,
                                    ldpc_split_results results)
{
  using G                 = split_bg<BG>;
  constexpr int N         = G::N;
  constexpr int M         = G::M;
  constexpr int Kb        = G::Kb;
  constexpr int CORE      = G::CORE;
  constexpr int SIDE      = G::SIDE;
  constexpr int MAX_WARPS = LDPC_SPLIT_MAX_THREADS / 32;
  const int     Z         = (ZT > 0) ? ZT : Z_runtime;

  __shared__ uint32_t           s_crc_partial[2][MAX_WARPS];
  __shared__ uint32_t           s_crc_result[2];
  __shared__ unsigned long long s_row_mask_warp[MAX_WARPS];
  __shared__ uint8_t            s_active_rows[M];
  __shared__ int                s_nof_active_rows;
  __shared__ uint32_t           s_tb_words[2][BG1_KB * LDPC_SPLIT_MAX_Z / 32];
  __shared__ int                s_tb_last;
  extern __shared__ __align__(16) char s_dynamic[];
  half2*                               s_app = reinterpret_cast<half2*>(s_dynamic);

  const int  cb0_idx   = 2 * blockIdx.x;
  const int  cb1_idx   = cb0_idx + 1;
  const bool cb1_valid = (cb1_idx < num_cbs);
  const int  tid       = threadIdx.x;
  const int  lane      = tid;
  // With a compile-time Z (a multiple of 32) every thread is a lane; otherwise lanes >= Z idle.
  const bool active = (ZT > 0) ? true : (lane < Z);
  // With a compile-time Z the block size is a compile-time constant too, so the prologue loops unroll.
  const int   nof_threads = (ZT > 0) ? split_threads(ZT) : static_cast<int>(blockDim.x);
  const int   nof_warps   = nof_threads / 32;
  const float inv_Z       = 1.0f / static_cast<float>(Z);
  LDPC_SPLIT_TRACE(0);

  half2*             side = reinterpret_cast<half2*>(d_app + static_cast<size_t>(cb0_idx) * N * Z);
  c2v_split_summary* summ =
      reinterpret_cast<c2v_split_summary*>(d_c2v + static_cast<size_t>(cb0_idx) * M * G::MAX_ROW_DEG * Z);

  const __half zero       = __float2half(0.0f);
  const __half large      = __float2half(1e4f);
  const bool   crc_on     = crc_early_termination && (crc_type != LDPC_CRC_NONE_INTERNAL);
  const int    total_bits = (crc_check_bits > 0) ? crc_check_bits : (Kb * Z);

  // ---- Soft-bit load. ----
  // Per-codeblock metadata first, so its latency overlaps the fills.
  const int          E0   = __ldg(d_rm_lengths + cb0_idx);
  const unsigned int off0 = __ldg(d_rm_offsets + cb0_idx);
  const int          E1   = cb1_valid ? __ldg(d_rm_lengths + cb1_idx) : 0;
  const unsigned int off1 = cb1_valid ? __ldg(d_rm_offsets + cb1_idx) : 0u;
  unsigned long long rcv0 = 0ull, rcv1 = 0ull;
  uint32_t           info0 = 0u, info1 = 0u;
  const uint32_t* __restrict__ crc_bitw = (crc_type == LDPC_CRC_24B_INTERNAL)   ? d_ldpc_crc_bitw_24b
                                          : (crc_type == LDPC_CRC_24A_INTERNAL) ? d_ldpc_crc_bitw_24a
                                                                                : d_ldpc_crc_bitw_16;
  {
    // Pre-fill: zeros everywhere (punctured and unreceived positions).
    uint4*    s_app4 = reinterpret_cast<uint4*>(s_app);
    const int app_u4 = split_app_bytes(BG, Z) / 16;
#pragma unroll 4
    for (int i = tid; i < app_u4; i += nof_threads) {
      s_app4[i] = make_uint4(0u, 0u, 0u, 0u);
    }
  }
  __syncthreads();
  LDPC_SPLIT_TRACE(1);
  {
    // Fillers, then the received soft bits of both codeblocks.
    __half* s_app_h = reinterpret_cast<__half*>(s_app);
    __half* side_h  = reinterpret_cast<__half*>(side);
    for (int f = tid; f < filler_count; f += nof_threads) {
      // info columns: always core, idx == col * Z + z
      s_app_h[2 * (filler_start + f)]     = large;
      s_app_h[2 * (filler_start + f) + 1] = large;
    }
    const int Kd_cb   = filler_start - 2 * Z;
    const int Ncb_eff = N_cb - filler_count;
    int       k0_eff;
    if (k0 < Kd_cb) {
      k0_eff = k0;
    } else if (k0 >= Kd_cb + filler_count) {
      k0_eff = k0 - filler_count;
    } else {
      k0_eff = Kd_cb;
    }
    // Received-position masks of this lane's degree-one columns (rows 4..M-1), see split_ctx.
    rcv0 = 0ull;
    rcv1 = 0ull;
    if (active && Ncb_eff > 0) {
      for (int row = 4; row < M; row++) {
        const uint32_t ent = edges.entries[G::row_ptr()[row + 1] - 1];
        int            pos = static_cast<int>(ent & 0xFFFFu) + lane;
        pos -= (static_cast<uint32_t>(lane) >= (ent >> 16)) ? Z : 0;
        const int idx = CORE * Z + pos;
        if (split_received(idx, Z, filler_count, Ncb_eff, k0_eff, E0))
          rcv0 |= 1ull << (row - 4);
        if (cb1_valid && split_received(idx, Z, filler_count, Ncb_eff, k0_eff, E1))
          rcv1 |= 1ull << (row - 4);
      }
    }
    if (Ncb_eff > 0 && active) {
#define SPLIT_SCATTER(QM)                                                                                              \
  split_scatter_llrs<QM, CORE, ZT>(d_rate_matched_llrs,                                                                \
                                   d_scramble_seq,                                                                     \
                                   scramble_offset,                                                                    \
                                   lane,                                                                               \
                                   Z,                                                                                  \
                                   inv_Z,                                                                              \
                                   E0,                                                                                 \
                                   off0,                                                                               \
                                   E1,                                                                                 \
                                   off1,                                                                               \
                                   Kd_cb,                                                                              \
                                   filler_count,                                                                       \
                                   Ncb_eff,                                                                            \
                                   k0_eff,                                                                             \
                                   s_app_h,                                                                            \
                                   side_h,                                                                             \
                                   clamp,                                                                              \
                                   info0,                                                                              \
                                   info1)
      switch (Q_m) {
        case 1:
          SPLIT_SCATTER(1);
          break;
        case 2:
          SPLIT_SCATTER(2);
          break;
        case 4:
          SPLIT_SCATTER(4);
          break;
        case 6:
          SPLIT_SCATTER(6);
          break;
        default:
          SPLIT_SCATTER(8);
          break;
      }
#undef SPLIT_SCATTER
    }
  }
  {
    // Compact active rows: rows 0..3 always run; degree-1 row r >= 4 is an exact mathematical no-op whenever
    // no lane in either CB received its degree-1 parity column (par == 0 across the entire block).
    unsigned long long warp_rmask = active ? (rcv0 | rcv1) : 0ull;
#pragma unroll
    for (int o = 16; o > 0; o >>= 1) {
      warp_rmask |= __shfl_xor_sync(0xFFFFFFFFu, warp_rmask, o);
    }
    if ((tid & 31) == 0) {
      s_row_mask_warp[tid >> 5] = warp_rmask;
    }
    // Information flags of the pair (block-wide OR, which also orders the shared-memory fills and s_row_mask_warp).
    const int has0 = __syncthreads_or(info0 != 0u);
    const int has1 = __syncthreads_or(info1 != 0u);
    if (tid == 0) {
      if (results.cb_has_info != nullptr) {
        results.cb_has_info[cb0_idx] = has0;
        if (cb1_valid)
          results.cb_has_info[cb1_idx] = has1;
      }
      unsigned long long full_rmask = 0ull;
      for (int w = 0; w < nof_warps; w++) {
        full_rmask |= s_row_mask_warp[w];
      }
      int        cnt         = 0;
      const bool row_skip_on = (d_ldpc_row_skip_enabled != 0);
      s_active_rows[cnt++]   = 0;
      s_active_rows[cnt++]   = 1;
      s_active_rows[cnt++]   = 2;
      s_active_rows[cnt++]   = 3;
      for (int r = 4; r < M; r++) {
        if (!row_skip_on || (((full_rmask >> (r - 4)) & 1ull) != 0ull)) {
          s_active_rows[cnt++] = static_cast<uint8_t>(r);
        }
      }
      s_nof_active_rows = cnt;
    }
  }
  // Keep the core columns' channel LLRs next to the side columns in the pair's region, so a failed first
  // transmission can seed the host HARQ soft buffers (ldpc_decoder_get_last_direct_split_export).
  {
    uint32_t*       region  = reinterpret_cast<uint32_t*>(side) + SIDE * Z;
    const uint32_t* s_app_u = reinterpret_cast<const uint32_t*>(s_app);
#pragma unroll 4
    for (int i = tid; i < CORE * Z; i += nof_threads) {
      region[i] = s_app_u[i];
    }
  }
  __syncthreads();
  const int nof_active_rows = s_nof_active_rows;
  LDPC_SPLIT_TRACE(2);

  split_ctx ctx;
  ctx.lane       = lane;
  ctx.Z          = Z;
  ctx.active     = active;
  ctx.s_app_base = static_cast<uint32_t>(__cvta_generic_to_shared(s_app));
  ctx.edges      = edges.entries;
  ctx.rcv0       = rcv0;
  ctx.rcv1       = rcv1;
  ctx.scale2     = __half2half2(scale);
  ctx.offset2    = __half2half2(offset);
  ctx.clamp2     = __half2half2(clamp);

  int final_iter = max_iterations;
  for (int iter = 0; iter < max_iterations; iter++) {
    if (iter == 0) {
      split_run_iteration<BG, OFFSET_ZERO, true>(ctx, summ, side, s_active_rows, nof_active_rows);
      LDPC_SPLIT_TRACE(3);
    } else {
      split_run_iteration<BG, OFFSET_ZERO, false>(ctx, summ, side, s_active_rows, nof_active_rows);
    }

    // ---- CRC early termination: block-wide XOR of per-bit weights over the hard decisions. ----
    if (crc_on) {
      uint32_t acc0 = 0, acc1 = 0;
      if (active) {
#pragma unroll
        for (int col = 0; col < Kb; col++) {
          const int b = col * Z + lane;
          if (b < total_bits) {
            const half2 v    = s_app[b];
            const bool  bit0 = __hlt(__low2half(v), zero);
            const bool  bit1 = __hlt(__high2half(v), zero);
            if (bit0 || bit1) {
              const uint32_t w = __ldg(crc_bitw + (total_bits - 1 - b));
              if (bit0)
                acc0 ^= w;
              if (bit1)
                acc1 ^= w;
            }
          }
        }
      }
#pragma unroll
      for (int o = 16; o > 0; o >>= 1) {
        acc0 ^= __shfl_xor_sync(0xFFFFFFFFu, acc0, o);
        acc1 ^= __shfl_xor_sync(0xFFFFFFFFu, acc1, o);
      }
      if ((tid & 31) == 0) {
        s_crc_partial[0][tid >> 5] = acc0;
        s_crc_partial[1][tid >> 5] = acc1;
      }
      __syncthreads();
      if (tid < 2) {
        uint32_t r = 0;
        for (int w = 0; w < nof_warps; w++)
          r ^= s_crc_partial[tid][w];
        s_crc_result[tid] = r;
      }
      __syncthreads();
      if (iter == 0)
        LDPC_SPLIT_TRACE(4);
      if ((s_crc_result[0] == 0) && (!cb1_valid || (s_crc_result[1] == 0))) {
        final_iter = iter + 1;
        break;
      }
    }
  }

  // ---- Hard-decision output, packed MSB-first per byte; the TB CRC fold rides on the same pass. ----
  // TB CRC: each codeblock folds its TB bits with the CRC24A per-bit weights (distance from the end of its own
  // contribution), multiplies by x^(bits after it) and the last block of the decode XORs the contributions; the
  // TB passes when the sum is zero.
  const bool tb_crc_on = (d_tb_output != nullptr) && (results.tb_crc_result != nullptr) &&
                         (results.tb_shift_mul != nullptr) && (results.tb_crc_partials != nullptr) &&
                         (results.tb_done_counter != nullptr);
  const int L0 = tb_crc_on ? min(tb_cb_info_bits, tb_bits - cb0_idx * tb_cb_info_bits) : 0;
  const int L1 = (tb_crc_on && cb1_valid) ? min(tb_cb_info_bits, tb_bits - cb1_idx * tb_cb_info_bits) : 0;
  // Both codeblocks of a pair contribute the same number of bits except in the last pair, so they share one
  // weight load.
  const bool tb_same_len = (L0 == L1);
  uint32_t   tb_acc0 = 0u, tb_acc1 = 0u;
  const bool use_shared_tb_words = ((Z & 31) == 0) && (d_tb_output != nullptr);
  {
    uint32_t* output0 = d_output + static_cast<size_t>(cb0_idx) * output_stride;
    uint32_t* output1 = d_output + static_cast<size_t>(cb1_idx) * output_stride;
    if ((Z & 31) == 0) {
// Z is a multiple of 32: every output word is one warp's ballot of one column.
#pragma unroll
      for (int col = 0; col < Kb; col++) {
        const int   flat_bit = col * Z + lane;
        const int   word_idx = flat_bit >> 5;
        const half2 v        = s_app[flat_bit];
        const bool  bit0     = __hlt(__low2half(v), zero);
        const bool  bit1     = __hlt(__high2half(v), zero);
        if (tb_crc_on) {
          if (tb_same_len) {
            if ((bit0 || bit1) && (flat_bit < L0)) {
              const uint32_t w0 = __ldg(d_ldpc_crc_bitw_24a + (L0 - 1 - flat_bit));
              if (bit0)
                tb_acc0 ^= w0;
              if (bit1)
                tb_acc1 ^= w0;
            }
          } else {
            if (bit0 && (flat_bit < L0))
              tb_acc0 ^= __ldg(d_ldpc_crc_bitw_24a + (L0 - 1 - flat_bit));
            if (bit1 && (flat_bit < L1))
              tb_acc1 ^= __ldg(d_ldpc_crc_bitw_24a + (L1 - 1 - flat_bit));
          }
        }
        const unsigned int ballot0 = __ballot_sync(0xFFFFFFFFu, bit0 ? 1 : 0);
        const unsigned int ballot1 = __ballot_sync(0xFFFFFFFFu, bit1 ? 1 : 0);
        if (((tid & 31) == 0) && (word_idx < output_stride)) {
          const uint32_t w0_out = reverse_bits_within_bytes_u32(ballot0);
          output0[word_idx]     = w0_out;
          if (use_shared_tb_words)
            s_tb_words[0][word_idx] = w0_out;
          if (cb1_valid) {
            const uint32_t w1_out = reverse_bits_within_bytes_u32(ballot1);
            output1[word_idx]     = w1_out;
            if (use_shared_tb_words)
              s_tb_words[1][word_idx] = w1_out;
          }
        }
      }
    } else {
      // Words straddle columns: clear the words, then set bits with atomics.
      for (int w = tid; w < output_stride; w += nof_threads) {
        output0[w] = 0u;
        if (cb1_valid)
          output1[w] = 0u;
      }
      __syncthreads();
      if (active) {
        for (int col = 0; col < Kb; col++) {
          const int flat_bit = col * Z + lane;
          const int word_idx = flat_bit >> 5;
          if (word_idx < output_stride) {
            const half2    v    = s_app[flat_bit];
            const bool     bit0 = __hlt(__low2half(v), zero);
            const bool     bit1 = __hlt(__high2half(v), zero);
            const uint32_t bit  = 1u << msb_first_bit_pos(flat_bit);
            if (bit0)
              atomicOr(&output0[word_idx], bit);
            if (cb1_valid && bit1)
              atomicOr(&output1[word_idx], bit);
            if (tb_crc_on) {
              if (bit0 && flat_bit < L0)
                tb_acc0 ^= __ldg(d_ldpc_crc_bitw_24a + (L0 - 1 - flat_bit));
              if (bit1 && flat_bit < L1)
                tb_acc1 ^= __ldg(d_ldpc_crc_bitw_24a + (L1 - 1 - flat_bit));
            }
          }
        }
      }
    }

    if (tid < 2 && (tid == 0 || cb1_valid)) {
      const int cb_idx = cb0_idx + tid;
      if (d_iterations != nullptr)
        d_iterations[cb_idx] = final_iter;
      const int crc_status = crc_on ? static_cast<int>(s_crc_result[tid]) : 0;
      if (d_crc_results != nullptr)
        d_crc_results[cb_idx] = crc_status;
      if (results.cb_crc_out != nullptr)
        results.cb_crc_out[cb_idx] = crc_status;
    }

    // TB CRC: each codeblock folds its TB bits with the CRC24A per-bit weights (distance from the end of
    // its own contribution), multiplies by x^(bits after it) and the last block of the decode XORs the
    // contributions; the TB passes when the sum is zero.
    LDPC_SPLIT_TRACE(5);
    if (tb_crc_on) {
      uint32_t acc0 = tb_acc0, acc1 = tb_acc1;
#pragma unroll
      for (int o = 16; o > 0; o >>= 1) {
        acc0 ^= __shfl_xor_sync(0xFFFFFFFFu, acc0, o);
        acc1 ^= __shfl_xor_sync(0xFFFFFFFFu, acc1, o);
      }
      // s_crc_partial may still be read by the early-termination check of other warps
      __syncthreads();
      if ((tid & 31) == 0) {
        s_crc_partial[0][tid >> 5] = acc0;
        s_crc_partial[1][tid >> 5] = acc1;
      }
      __syncthreads();
      if (tid < 32) {
        // Warp 0: block XOR of both codeblocks, then the shift-multiply by x^(bits after the codeblock)
        // lane-parallel: lane i contributes (c << i) for bit i of the multiplier, and the product's bits
        // above 23 reduce through the weight table (x^k mod P).
        uint32_t r0 = 0u, r1 = 0u;
        for (int w = 0; w < nof_warps; w++) {
          r0 ^= s_crc_partial[0][w];
          r1 ^= s_crc_partial[1][w];
        }
        const uint32_t     m0 = __ldg(results.tb_shift_mul + cb0_idx);
        const uint32_t     m1 = cb1_valid ? __ldg(results.tb_shift_mul + cb1_idx) : 0u;
        const int          i  = tid;
        unsigned long long p0 = (i < 24 && ((m0 >> i) & 1u)) ? (static_cast<unsigned long long>(r0) << i) : 0ull;
        unsigned long long p1 = (i < 24 && ((m1 >> i) & 1u)) ? (static_cast<unsigned long long>(r1) << i) : 0ull;
#pragma unroll
        for (int o = 16; o > 0; o >>= 1) {
          p0 ^= __shfl_xor_sync(0xFFFFFFFFu, p0, o);
          p1 ^= __shfl_xor_sync(0xFFFFFFFFu, p1, o);
        }
        uint32_t q0 = (i < 23 && ((p0 >> (24 + i)) & 1ull)) ? __ldg(d_ldpc_crc_bitw_24a + 24 + i) : 0u;
        uint32_t q1 = (i < 23 && ((p1 >> (24 + i)) & 1ull)) ? __ldg(d_ldpc_crc_bitw_24a + 24 + i) : 0u;
#pragma unroll
        for (int o = 16; o > 0; o >>= 1) {
          q0 ^= __shfl_xor_sync(0xFFFFFFFFu, q0, o);
          q1 ^= __shfl_xor_sync(0xFFFFFFFFu, q1, o);
        }
        if (tid == 0) {
          results.tb_crc_partials[cb0_idx] = (static_cast<uint32_t>(p0) & 0xFFFFFFu) ^ q0;
          if (cb1_valid)
            results.tb_crc_partials[cb1_idx] = (static_cast<uint32_t>(p1) & 0xFFFFFFu) ^ q1;
          __threadfence();
        }
      }
      __syncthreads();
      LDPC_SPLIT_TRACE(6);
      if (tid == 0) {
        const unsigned int prev = atomicAdd(results.tb_done_counter, 1u);
        s_tb_last               = (prev == gridDim.x - 1) ? 1 : 0;
      }
      __syncthreads();
      if (s_tb_last && tid < 32) {
        uint32_t x = 0u;
        for (int i = tid; i < num_cbs; i += 32)
          x ^= __ldcg(results.tb_crc_partials + i);
#pragma unroll
        for (int o = 16; o > 0; o >>= 1)
          x ^= __shfl_xor_sync(0xFFFFFFFFu, x, o);
        if (tid == 0) {
          *results.tb_crc_result = (x == 0u) ? 1 : 0;
          __threadfence();
          atomicExch(results.tb_done_counter, 0u);
        }
      }
    }

    // Fused TB output: the packed words of each codeblock become a byte run of the TB.
    if (d_tb_output != nullptr) {
      // Ensure s_tb_words (or output0/output1 for non-multiple-of-32 Z) is visible block-wide.
      __syncthreads();
      LDPC_SPLIT_TRACE(7);
      for (int cb = 0; cb < 2; cb++) {
        if (cb == 1 && !cb1_valid)
          break;
        const int cb_idx         = cb0_idx + cb;
        const int tb_offset_bits = cb_idx * tb_cb_info_bits;
        const int bits_to_copy   = min(tb_cb_info_bits, tb_bits - tb_offset_bits);
        if (bits_to_copy > 0) {
          const uint8_t* src        = use_shared_tb_words ? reinterpret_cast<const uint8_t*>(s_tb_words[cb])
                                                          : reinterpret_cast<const uint8_t*>(cb ? output1 : output0);
          const int      start_byte = tb_offset_bits >> 3;
          const int      nof_bytes  = bits_to_copy >> 3;
          for (int b = tid; b < nof_bytes; b += nof_threads) {
            d_tb_output[start_byte + b] = src[b];
          }
        }
      }
    }
  }
}
