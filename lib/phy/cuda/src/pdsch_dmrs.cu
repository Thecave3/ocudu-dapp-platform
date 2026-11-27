// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "pdsch_dmrs.h"
#include <cuda_runtime.h>

namespace {

constexpr int THREADS           = 256;
constexpr int LFSR_BITS         = 31;
/// The Gold sequence starts after this many steps.
constexpr int NC                = 1600;
/// Jumps of up to 2^14 - 1 steps: the sequence of any carrier.
constexpr int JUMP_POWERS       = 14;
constexpr int SUBCARRIERS_PER_RB = 12;

/// Transition matrices of the Gold sequence LFSRs over 2^p steps, p < JUMP_POWERS: row i holds the state bits
/// that feed bit i.
__device__ __constant__ uint32_t d_jump_x1[JUMP_POWERS][LFSR_BITS];
__device__ __constant__ uint32_t d_jump_x2[JUMP_POWERS][LFSR_BITS];

/// C = A * B over GF(2), matrices as rows of input-bit masks.
static void matrix_multiply_gf2(const uint32_t a[LFSR_BITS], const uint32_t b[LFSR_BITS], uint32_t c[LFSR_BITS]) {
    for (int i = 0; i < LFSR_BITS; ++i) {
        uint32_t row = 0;
        for (int k = 0; k < LFSR_BITS; ++k) {
            if ((a[i] >> k) & 1u) {
                row ^= b[k];
            }
        }
        c[i] = row;
    }
}

/// Builds the jump tables by squaring the one-step matrix, with state bit i = x(n + i): bit i takes bit i + 1
/// and bit 30 the feedback taps.
static bool upload_jump_tables() {
    uint32_t x1[JUMP_POWERS][LFSR_BITS];
    uint32_t x2[JUMP_POWERS][LFSR_BITS];
    for (int i = 0; i < LFSR_BITS - 1; ++i) {
        x1[0][i] = 1u << (i + 1);
        x2[0][i] = 1u << (i + 1);
    }
    x1[0][LFSR_BITS - 1] = (1u << 0) | (1u << 3);
    x2[0][LFSR_BITS - 1] = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3);
    for (int p = 1; p < JUMP_POWERS; ++p) {
        matrix_multiply_gf2(x1[p - 1], x1[p - 1], x1[p]);
        matrix_multiply_gf2(x2[p - 1], x2[p - 1], x2[p]);
    }
    if ((cudaMemcpyToSymbol(d_jump_x1, x1, sizeof(x1)) != cudaSuccess) ||
        (cudaMemcpyToSymbol(d_jump_x2, x2, sizeof(x2)) != cudaSuccess)) {
        (void)cudaGetLastError();
        return false;
    }
    return true;
}

__device__ __forceinline__ uint32_t apply_jump(uint32_t state, const uint32_t rows[LFSR_BITS]) {
    uint32_t result = 0;
    #pragma unroll
    for (int i = 0; i < LFSR_BITS; ++i) {
        result |= static_cast<uint32_t>(__popc(state & rows[i]) & 1) << i;
    }
    return result;
}

/// The LFSR state advanced by n steps.
__device__ __forceinline__ uint32_t advance(uint32_t state, int n, const uint32_t jump[JUMP_POWERS][LFSR_BITS]) {
    #pragma unroll
    for (int p = 0; p < JUMP_POWERS; ++p) {
        if ((n >> p) & 1) {
            state = apply_jump(state, jump[p]);
        }
    }
    return state;
}

/// Bits c(n) and c(n + 1) of the Gold sequence of c_init.
__device__ __forceinline__ void gold_pair(uint32_t c_init, int n, uint32_t& c0, uint32_t& c1) {
    const uint32_t x1 = advance(1u, NC + n, d_jump_x1);
    const uint32_t x2 = advance(c_init & 0x7FFFFFFFu, NC + n, d_jump_x2);
    c0               = (x1 ^ x2) & 1u;
    // One more step: bit 1 of each state is x(n + 1).
    c1 = ((x1 >> 1) ^ (x2 >> 1)) & 1u;
}

__device__ __forceinline__ uint16_t float_to_bf16_bits(float value) {
    uint32_t bits = __float_as_uint(value);
    bits += 0x7FFFu + ((bits >> 16) & 1u);
    return static_cast<uint16_t>(bits >> 16);
}

/// One thread per (DM-RS symbol, resource block, subcarrier of the block). The thread finds the CDM group of its
/// subcarrier, generates the group's sequence value, sums the layers of the group with their CDM weights and
/// writes every port with the precoding applied. Subcarriers of groups without a layer are left untouched.
__global__ void __launch_bounds__(THREADS) pdsch_dmrs_bf16_grid_kernel(const ocudu_pdsch_dmrs_params_t p)
{
    const int idx       = blockIdx.x * blockDim.x + threadIdx.x;
    const int per_symbol = p.nof_crb * SUBCARRIERS_PER_RB;
    if (idx >= p.nof_symbols * per_symbol) {
        return;
    }
    const int i_symbol = idx / per_symbol;
    const int crb      = p.first_crb + (idx % per_symbol) / SUBCARRIERS_PER_RB;
    const int k_rel    = idx % SUBCARRIERS_PER_RB;
    if (((p.crb_mask[crb >> 6] >> (crb & 63)) & 1ull) == 0) {
        return;
    }

    // CDM group and frequency index of the subcarrier within the group, and the sequence index m from the
    // reference point: six values per resource block and group for type 1, four for type 2.
    int group;
    int k_prime;
    int m;
    if (p.dmrs_type == 1) {
        group   = k_rel & 1;
        k_prime = (k_rel >> 1) & 1;
        m       = (crb - p.reference_point_k_rb) * 6 + (k_rel >> 1);
    } else {
        group   = (k_rel >> 1) % 3;
        k_prime = k_rel & 1;
        m       = (crb - p.reference_point_k_rb) * 4 + (k_rel / 6) * 2 + k_prime;
    }

    // Layers of the group: DM-RS port p belongs to group (p / 2) mod 2 (type 1) or (p / 2) mod 3 (type 2); odd
    // ports alternate the sign in frequency and the upper half of the ports in time (TS 38.211 Tables 7.4.1.1.2-1
    // and 7.4.1.1.2-2). Check group membership before running the GF(2) Gold jump so inactive CDM groups exit early.
    const int nof_layers = p.weights.nof_layers;
    const int nof_ports  = p.weights.nof_ports;
    unsigned  layer_mask = 0u;
    for (int l = 0; l < nof_layers; ++l) {
        const int port       = p.dmrs_ports[l];
        const int port_group = (p.dmrs_type == 1) ? ((port >> 1) & 1) : ((port >> 1) % 3);
        if (port_group == group) {
            layer_mask |= (1u << l);
        }
    }
    if (layer_mask == 0u) {
        return;
    }

    const int   half  = (p.dmrs_type == 1) ? 4 : 6;
    const float scale = p.amplitude * 0.70710678118654752f;
    float       re[PDSCH_PRECODING_MAX_PORTS];
    float       im[PDSCH_PRECODING_MAX_PORTS];
    #pragma unroll
    for (int q = 0; q < PDSCH_PRECODING_MAX_PORTS; ++q) {
        re[q] = 0.0f;
        im[q] = 0.0f;
    }
    uint32_t c0 = 0;
    uint32_t c1 = 0;
    gold_pair(p.c_init[i_symbol], 2 * m, c0, c1);
    const float r_re = (c0 != 0u) ? -scale : scale;
    const float r_im = (c1 != 0u) ? -scale : scale;
    for (int l = 0; l < nof_layers; ++l) {
        if (((layer_mask >> l) & 1u) == 0u) {
            continue;
        }
        const int   port = p.dmrs_ports[l];
        float       sign = ((port & 1) && (k_prime != 0)) ? -1.0f : 1.0f;
        sign             = ((port >= half) && (p.l_prime[i_symbol] != 0)) ? -sign : sign;
        const float x_re = r_re * sign;
        const float x_im = r_im * sign;
        for (int q = 0; q < nof_ports; ++q) {
            const float w_re = p.weights.re[q][l];
            const float w_im = p.weights.im[q][l];
            re[q] += w_re * x_re - w_im * x_im;
            im[q] += w_re * x_im + w_im * x_re;
        }
    }
    const int re_index = p.symbols[i_symbol] * p.nof_subc + crb * SUBCARRIERS_PER_RB + k_rel;
    uint32_t* d_grid_u32 = reinterpret_cast<uint32_t*>(p.d_grid_bf16);
    for (int q = 0; q < nof_ports; ++q) {
        const uint32_t packed = static_cast<uint32_t>(float_to_bf16_bits(re[q])) |
                                (static_cast<uint32_t>(float_to_bf16_bits(im[q])) << 16u);
        d_grid_u32[static_cast<size_t>(p.grid_ports[q]) * p.nof_grid_re_per_port + re_index] = packed;
    }
}

} // namespace

int ocudu_pdsch_dmrs_init(void)
{
    return upload_jump_tables() ? 1 : 0;
}

int ocudu_pdsch_dmrs_map_bf16_grid(const ocudu_pdsch_dmrs_params_t* params, cudaStream_t stream)
{
    if ((params == nullptr) || (params->d_grid_bf16 == nullptr) || (params->nof_symbols <= 0) ||
        (params->nof_symbols > OCUDU_PDSCH_DMRS_MAX_SYMBOLS) || (params->nof_crb <= 0) || (params->first_crb < 0) ||
        (params->first_crb + params->nof_crb > 64 * OCUDU_PDSCH_DMRS_CRB_WORDS) || (params->nof_subc <= 0) ||
        ((params->first_crb + params->nof_crb) * SUBCARRIERS_PER_RB > params->nof_subc) ||
        (params->weights.nof_layers <= 0) || (params->weights.nof_layers > PDSCH_PRECODING_MAX_LAYERS) ||
        (params->weights.nof_ports <= 0) || (params->weights.nof_ports > PDSCH_PRECODING_MAX_PORTS) ||
        (params->nof_ports != params->weights.nof_ports) || ((params->dmrs_type != 1) && (params->dmrs_type != 2)) ||
        (params->reference_point_k_rb > params->first_crb)) {
        return 0;
    }
    for (int i = 0; i < params->nof_symbols; ++i) {
        if ((params->symbols[i] < 0) || ((params->symbols[i] + 1) * params->nof_subc > params->nof_grid_re_per_port)) {
            return 0;
        }
    }
    // Ports in ascending order, within the ports of the DM-RS type.
    const int max_ports = (params->dmrs_type == 1) ? 8 : 12;
    for (int l = 0; l < params->weights.nof_layers; ++l) {
        if ((params->dmrs_ports[l] < 0) || (params->dmrs_ports[l] >= max_ports) ||
            ((l > 0) && (params->dmrs_ports[l] <= params->dmrs_ports[l - 1]))) {
            return 0;
        }
    }
    const int items  = params->nof_symbols * params->nof_crb * SUBCARRIERS_PER_RB;
    const int blocks = (items + THREADS - 1) / THREADS;
    pdsch_dmrs_bf16_grid_kernel<<<blocks, THREADS, 0, stream>>>(*params);
    return (cudaGetLastError() == cudaSuccess) ? 1 : 0;
}
