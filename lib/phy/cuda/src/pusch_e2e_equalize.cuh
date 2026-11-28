// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/**
 * @file pusch_e2e_equalize.cuh
 * @brief Private implementation header for the PUSCH E2E. Not public API
 * 
 * __constant__ tables are marked `static` so each including TU gets its own 
 * module-local copy (CUDA constant memory cannot be linked across TUs)
 */

#pragma once
#include <cuComplex.h>
// EQUALIZER_ZF/MMSE/MMSE_IRC
#include "pusch_e2e.h"
// mimo_invert_2x2_hermitian
#include "ocudu_phy_cuda_mimo_math.cuh"

/* Deep-fade sentinel: eq_noise_var set to this when channel is dead.
 * Makes inv_noise ≈ 0 → LLR ≈ 0 (erasure), matching CPU behavior.
 * SINR accumulation excludes this exact value as the GPU infinity-equivalent. */
static constexpr float EQ_NOISE_VAR_DEEP_FADE = 1e6f;

/**
 * Equalize a single symbol using the specified algorithm.
 *
 * @tparam NOF_PORTS Number of receive ports
 * @tparam ALGORITHM Equalization algorithm (EQUALIZER_ZF, EQUALIZER_MMSE, EQUALIZER_MMSE_IRC)
 * @param y Received symbols per port
 * @param h Channel estimates per port
 * @param noise_vars Per-port noise variances
 * @param tx_scaling TX amplitude scaling
 * @param eq_symbol Output equalized symbol
 * @param eq_noise_var Output post-equalization noise variance
 */
__device__ __forceinline__ bool mimo_invert_4x4_gauss_jordan_inplace(cuFloatComplex* in, cuFloatComplex* G_inv);
__device__ __forceinline__ void mimo_invert_3x3(const cuFloatComplex* G, cuFloatComplex* G_inv, float reg);

template <int NOF_PORTS, int ALGORITHM>
__device__ __forceinline__ void equalize_symbol(
    const cuFloatComplex* y,
    const cuFloatComplex* h,
    const float* noise_vars,
    float tx_scaling,
    cuFloatComplex& eq_symbol,
    float& eq_noise_var)
{
    float inv_scaling = 1.0f / tx_scaling;

    if (ALGORITHM == EQUALIZER_ZF) {
        /* Zero Forcing: w = h^H / |h|^2 */
        float H_sq = 0.0f;
        cuFloatComplex hH_y = make_cuFloatComplex(0.0f, 0.0f);

        #pragma unroll
        for (int p = 0; p < NOF_PORTS; p++) {
            H_sq += h[p].x * h[p].x + h[p].y * h[p].y;
            /* h^H * y = conj(h) * y */
            hH_y.x += h[p].x * y[p].x + h[p].y * y[p].y;
            hH_y.y += h[p].x * y[p].y - h[p].y * y[p].x;
        }

        float inv_H_sq = (H_sq > 1e-10f) ? (1.0f / H_sq) : 0.0f;
        eq_symbol.x = hH_y.x * inv_H_sq * inv_scaling;
        eq_symbol.y = hH_y.y * inv_H_sq * inv_scaling;

        /* ZF noise enhancement: sigma^2 / |h|^2 */
        float avg_noise = 0.0f;
        for (int p = 0; p < NOF_PORTS; p++) {
            avg_noise += noise_vars[p];
        }
        avg_noise /= NOF_PORTS;
        eq_noise_var = (H_sq > 1e-10f)
            ? fmaxf(avg_noise * inv_H_sq / (tx_scaling * tx_scaling), 1e-10f)
            : EQ_NOISE_VAR_DEEP_FADE;

    } else if (ALGORITHM == EQUALIZER_MMSE) {
        /* MMSE: w = h^H / (|h|^2 + sigma^2) with gain normalization
         *
         * CPU formula (equalize_mmse_mxn_simd.h, single-layer):
         *   correction = H_sq / (H_sq + σ²)    where σ² = avg noise across ports
         *   gain_norm  = 1 / correction
         *   eq_symbol  = (h^H y) / (H_sq + σ²) * gain_norm / tx_scaling
         *             = (h^H y) / H_sq / tx_scaling
         *   noise_var  = gain_norm - 1 = σ² / H_sq   (scaled by 1/tx_scaling²)
         */
        float H_sq = 0.0f;
        float avg_noise = 0.0f;
        cuFloatComplex hH_y = make_cuFloatComplex(0.0f, 0.0f);

        #pragma unroll
        for (int p = 0; p < NOF_PORTS; p++) {
            float h_norm_sq = h[p].x * h[p].x + h[p].y * h[p].y;
            H_sq += h_norm_sq;
            avg_noise += noise_vars[p];
            hH_y.x += h[p].x * y[p].x + h[p].y * y[p].y;
            hH_y.y += h[p].x * y[p].y - h[p].y * y[p].x;
        }
        avg_noise *= (1.0f / static_cast<float>(NOF_PORTS));

        const float inv_H_sq = (H_sq > 1e-10f) ? (1.0f / H_sq) : 0.0f;
        const float scale_eq = inv_H_sq * inv_scaling;
        eq_symbol.x = hH_y.x * scale_eq;
        eq_symbol.y = hH_y.y * scale_eq;

        /* CPU-matching noise: σ²/H_sq scaled by 1/tx_scaling² */
        eq_noise_var = (H_sq > 1e-10f)
            ? fmaxf(avg_noise * inv_H_sq * (inv_scaling * inv_scaling), 1e-10f)
            : EQ_NOISE_VAR_DEEP_FADE;

    } else {
        /* MMSE-IRC: w = (H^H R_n^{-1} H + I)^{-1} H^H R_n^{-1} y
         *
         * Uses per-port noise weighting but CPU-matching gain normalization:
         *   correction = Σ Re(w_p * h_p)     (effective combining gain)
         *   gain_norm  = 1 / correction
         *   noise_var  = gain_norm - 1
         */
        float HRnH = 1.0f;
        cuFloatComplex Rn_inv_H[8];

        #pragma unroll
        for (int p = 0; p < NOF_PORTS; p++) {
            float inv_sigma = (noise_vars[p] > 1e-10f) ? (1.0f / noise_vars[p]) : 0.0f;
            Rn_inv_H[p] = make_cuFloatComplex(inv_sigma * h[p].x, inv_sigma * h[p].y);
            HRnH += h[p].x * Rn_inv_H[p].x + h[p].y * Rn_inv_H[p].y;
        }

        float inv_HRnH = 1.0f / HRnH;  /* Always > 0 due to +1 regularization */

        cuFloatComplex eq = make_cuFloatComplex(0.0f, 0.0f);
        float correction = 0.0f;
        #pragma unroll
        for (int p = 0; p < NOF_PORTS; p++) {
            cuFloatComplex w = make_cuFloatComplex(Rn_inv_H[p].x * inv_HRnH, Rn_inv_H[p].y * inv_HRnH);
            eq.x += w.x * y[p].x + w.y * y[p].y;
            eq.y += w.x * y[p].y - w.y * y[p].x;
            /* correction = Σ Re(w_p * h_p) = Σ Re(h_p^H R_n^{-1} h_p) / (H^H R_n^{-1} H + 1) */
            correction += w.x * h[p].x + w.y * h[p].y;
        }

        float gain_norm = (correction > 1e-10f) ? (1.0f / correction) : 1.0f;

        eq_symbol.x = eq.x * inv_scaling * gain_norm;
        eq_symbol.y = eq.y * inv_scaling * gain_norm;
        /* CPU-matching noise: gain_norm - 1, scaled by 1/tx_scaling² */
        eq_noise_var = (correction > 1e-10f)
            ? fmaxf((gain_norm - 1.0f) / (tx_scaling * tx_scaling), 1e-10f)
            : EQ_NOISE_VAR_DEEP_FADE;
    }
}

/* ============================================================================
 * MIMO EQUALIZATION HELPERS (2-layer and 4-layer support)
 * ============================================================================ */

/* ============================================================================
 * INCREMENTAL GRAM ACCUMULATION (port by port) + SOLVE
 *
 * Same arithmetic and operation order as equalize_symbol_{2,3,4}layer, split
 * so a kernel can consume one port's channel row at a time and never hold the
 * whole channel matrix in registers.
 * ============================================================================ */
template <int NOF_LAYERS>
struct mimo_gram_acc {
    cuFloatComplex G[NOF_LAYERS * NOF_LAYERS];
    cuFloatComplex mf[NOF_LAYERS];
};

template <int NOF_LAYERS>
__device__ __forceinline__ void mimo_gram_init(mimo_gram_acc<NOF_LAYERS>& acc)
{
    #pragma unroll
    for (int i = 0; i < NOF_LAYERS * NOF_LAYERS; i++) {
        acc.G[i] = make_cuFloatComplex(0.0f, 0.0f);
    }
    #pragma unroll
    for (int l = 0; l < NOF_LAYERS; l++) {
        acc.mf[l] = make_cuFloatComplex(0.0f, 0.0f);
    }
}

/// Adds one receive port: h = channel of that port to every layer, y = its received sample.
template <int NOF_LAYERS>
__device__ __forceinline__ void mimo_gram_accumulate(mimo_gram_acc<NOF_LAYERS>& acc,
                                                     const cuFloatComplex h[NOF_LAYERS],
                                                     cuFloatComplex y)
{
    if constexpr (NOF_LAYERS == 2) {
        const cuFloatComplex h0 = h[0];
        const cuFloatComplex h1 = h[1];
        acc.G[0].x += h0.x * h0.x + h0.y * h0.y;
        acc.G[1] = cuCaddf(acc.G[1], cuCmulf(cuConjf(h0), h1));
        acc.G[3].x += h1.x * h1.x + h1.y * h1.y;
        acc.mf[0] = cuCaddf(acc.mf[0], cuCmulf(cuConjf(h0), y));
        acc.mf[1] = cuCaddf(acc.mf[1], cuCmulf(cuConjf(h1), y));
    } else {
        #pragma unroll
        for (int i = 0; i < NOF_LAYERS; i++) {
            #pragma unroll
            for (int j = i; j < NOF_LAYERS; j++) {
                acc.G[i * NOF_LAYERS + j] = cuCaddf(acc.G[i * NOF_LAYERS + j], cuCmulf(cuConjf(h[i]), h[j]));
            }
        }
        #pragma unroll
        for (int l = 0; l < NOF_LAYERS; l++) {
            acc.mf[l] = cuCaddf(acc.mf[l], cuCmulf(cuConjf(h[l]), y));
        }
    }
}

template <int NOF_LAYERS, int ALGORITHM>
__device__ __forceinline__ void mimo_equalize_from_gram(mimo_gram_acc<NOF_LAYERS>& acc,
                                                        float noise_var_est,
                                                        float tx_scaling,
                                                        cuFloatComplex eq_symbols[NOF_LAYERS],
                                                        float eq_noise_vars[NOF_LAYERS])
{
    float tx_scaling_sq = tx_scaling * tx_scaling;
    float noise_reg = noise_var_est / tx_scaling_sq;
    float inv_scaling = 1.0f / tx_scaling;

    if constexpr (NOF_LAYERS == 2) {
        cuFloatComplex G00 = acc.G[0];
        cuFloatComplex G01 = acc.G[1];
        cuFloatComplex G11 = acc.G[3];
        if constexpr (ALGORITHM == EQUALIZER_MMSE || ALGORITHM == EQUALIZER_MMSE_IRC) {
            G00.x += noise_reg;
            G11.x += noise_reg;
        }
        cuFloatComplex G_inv[4];
        mimo_invert_2x2_hermitian(G00, G01, G11, G_inv, 1e-6f);
        const cuFloatComplex* mf = acc.mf;
        cuFloatComplex eq0 = cuCaddf(cuCmulf(G_inv[0], mf[0]), cuCmulf(G_inv[1], mf[1]));
        cuFloatComplex eq1 = cuCaddf(cuCmulf(G_inv[2], mf[0]), cuCmulf(G_inv[3], mf[1]));
        if constexpr (ALGORITHM == EQUALIZER_MMSE || ALGORITHM == EQUALIZER_MMSE_IRC) {
            float c0 = 1.0f - noise_reg * G_inv[0].x;
            float c1 = 1.0f - noise_reg * G_inv[3].x;
            float corr0 = (c0 > 1e-10f) ? (1.0f / c0) : 0.0f;
            float corr1 = (c1 > 1e-10f) ? (1.0f / c1) : 0.0f;
            eq_symbols[0] = make_cuFloatComplex(eq0.x * inv_scaling * corr0, eq0.y * inv_scaling * corr0);
            eq_symbols[1] = make_cuFloatComplex(eq1.x * inv_scaling * corr1, eq1.y * inv_scaling * corr1);
            eq_noise_vars[0] = (c0 > 1e-10f) ? fmaxf(corr0 - 1.0f, 1e-10f) : EQ_NOISE_VAR_DEEP_FADE;
            eq_noise_vars[1] = (c1 > 1e-10f) ? fmaxf(corr1 - 1.0f, 1e-10f) : EQ_NOISE_VAR_DEEP_FADE;
        } else {
            eq_symbols[0] = make_cuFloatComplex(eq0.x * inv_scaling, eq0.y * inv_scaling);
            eq_symbols[1] = make_cuFloatComplex(eq1.x * inv_scaling, eq1.y * inv_scaling);
            float noise_scale = noise_var_est / tx_scaling_sq;
            eq_noise_vars[0] = (noise_scale * G_inv[0].x > 1e-10f) ? noise_scale * G_inv[0].x : EQ_NOISE_VAR_DEEP_FADE;
            eq_noise_vars[1] = (noise_scale * G_inv[3].x > 1e-10f) ? noise_scale * G_inv[3].x : EQ_NOISE_VAR_DEEP_FADE;
        }
    } else {
        constexpr int L = NOF_LAYERS;
        cuFloatComplex* G = acc.G;
        #pragma unroll
        for (int i = 0; i < L; i++) {
            #pragma unroll
            for (int j = i; j < L; j++) {
                cuFloatComplex sum = G[i * L + j];
                if constexpr (ALGORITHM == EQUALIZER_MMSE || ALGORITHM == EQUALIZER_MMSE_IRC) {
                    if (i == j) {
                        sum.x += noise_reg;
                    }
                }
                G[i * L + j] = sum;
                if (i != j) {
                    G[j * L + i] = cuConjf(sum);
                }
            }
        }
        cuFloatComplex G_inv[L * L];
        bool valid_inverse = true;
        if constexpr (L == 3) {
            mimo_invert_3x3(G, G_inv, 1e-6f);
        } else {
            valid_inverse = mimo_invert_4x4_gauss_jordan_inplace(G, G_inv);
        }
        const cuFloatComplex* mf = acc.mf;
        #pragma unroll
        for (int l = 0; l < L; l++) {
            cuFloatComplex eq = make_cuFloatComplex(0.0f, 0.0f);
            #pragma unroll
            for (int k = 0; k < L; k++) {
                eq = cuCaddf(eq, cuCmulf(G_inv[l * L + k], mf[k]));
            }
            if (!valid_inverse) {
                eq_symbols[l] = make_cuFloatComplex(0.0f, 0.0f);
                eq_noise_vars[l] = EQ_NOISE_VAR_DEEP_FADE;
                continue;
            }
            if constexpr (ALGORITHM == EQUALIZER_MMSE || ALGORITHM == EQUALIZER_MMSE_IRC) {
                float c = 1.0f - noise_reg * G_inv[l * L + l].x;
                float corr = (c > 1e-10f) ? (1.0f / c) : 0.0f;
                eq_symbols[l] = make_cuFloatComplex(eq.x * inv_scaling * corr, eq.y * inv_scaling * corr);
                eq_noise_vars[l] = (c > 1e-10f) ? fmaxf(corr - 1.0f, 1e-10f) : EQ_NOISE_VAR_DEEP_FADE;
            } else {
                float noise_scale = noise_var_est / tx_scaling_sq;
                eq_symbols[l] = make_cuFloatComplex(eq.x * inv_scaling, eq.y * inv_scaling);
                eq_noise_vars[l] = (noise_scale * G_inv[l * L + l].x > 1e-10f)
                    ? noise_scale * G_inv[l * L + l].x : EQ_NOISE_VAR_DEEP_FADE;
            }
        }
    }
}

/**
 * Equalize a single RE for 2-layer MIMO using ZF or MMSE.
 *
 * For 2-layer MIMO, we compute:
 *   G = H^H * H (2x2 Gram matrix)
 *   eq = G^{-1} * H^H * y
 *
 * @tparam NOF_PORTS Number of receive ports (must be >= 2)
 * @tparam ALGORITHM Equalization algorithm (ZF or MMSE)
 * @param y Received symbols per port [NOF_PORTS]
 * @param H Channel matrix H[port][layer] with shape [NOF_PORTS][2]
 * @param noise_vars Per-port noise variances [NOF_PORTS]
 * @param tx_scaling TX amplitude scaling
 * @param eq_symbols Output equalized symbols [2]
 * @param eq_noise_vars Output per-layer noise variances [2]
 */
template <int NOF_PORTS, int ALGORITHM>
__device__ __forceinline__ void equalize_symbol_2layer(
    const cuFloatComplex* y,
    const cuFloatComplex H[NOF_PORTS][2],
    const float* noise_vars,
    float tx_scaling,
    cuFloatComplex eq_symbols[2],
    float eq_noise_vars[2])
{
    // CPU multi-layer equalizer uses the most pessimistic per-port estimate.
    float noise_var_est = 0.0f;
    #pragma unroll
    for (int p = 0; p < NOF_PORTS; p++) {
        noise_var_est = fmaxf(noise_var_est, noise_vars[p]);
    }
    mimo_gram_acc<2> acc;
    mimo_gram_init<2>(acc);
    #pragma unroll
    for (int p = 0; p < NOF_PORTS; p++) {
        mimo_gram_accumulate<2>(acc, H[p], y[p]);
    }
    mimo_equalize_from_gram<2, ALGORITHM>(acc, noise_var_est, tx_scaling, eq_symbols, eq_noise_vars);
}

__device__ __forceinline__ cuFloatComplex cuCnegf_local(cuFloatComplex a)
{
    return make_cuFloatComplex(-a.x, -a.y);
}

__device__ __forceinline__ cuFloatComplex cuCdivf_regularized(cuFloatComplex a, cuFloatComplex b, float reg)
{
    float denom = b.x * b.x + b.y * b.y + reg;
    return make_cuFloatComplex((a.x * b.x + a.y * b.y) / denom,
                               (a.y * b.x - a.x * b.y) / denom);
}

__device__ __forceinline__ bool mimo_invert_4x4_gauss_jordan_inplace(
    cuFloatComplex* in,
    cuFloatComplex* G_inv)
{
    #pragma unroll
    for (int i = 0; i < 16; i++) {
        G_inv[i] = make_cuFloatComplex(0.0f, 0.0f);
    }

    #pragma unroll
    for (int i = 0; i < 4; i++) {
        G_inv[i * 4 + i] = make_cuFloatComplex(1.0f, 0.0f);
    }

    bool valid = true;

    #pragma unroll
    for (int i = 0; i < 4; i++) {
        cuFloatComplex pivot = in[i * 4 + i];
        float pivot_norm = pivot.x * pivot.x + pivot.y * pivot.y;
        valid = valid && (pivot_norm > 0.0f) && isfinite(pivot_norm);

        float inv_pivot_norm = (pivot_norm > 0.0f) ? (1.0f / pivot_norm) : 0.0f;
        cuFloatComplex pivot_inv = make_cuFloatComplex(pivot.x * inv_pivot_norm, -pivot.y * inv_pivot_norm);

        #pragma unroll
        for (int j = i + 1; j < 4; j++) {
            in[i * 4 + j] = cuCmulf(in[i * 4 + j], pivot_inv);
        }

        #pragma unroll
        for (int j = 0; j <= i; j++) {
            G_inv[i * 4 + j] = cuCmulf(G_inv[i * 4 + j], pivot_inv);
        }

        #pragma unroll
        for (int k = 0; k < 4; k++) {
            if (k != i) {
                cuFloatComplex factor = in[k * 4 + i];

                #pragma unroll
                for (int j = i; j < 4; j++) {
                    in[k * 4 + j] = cuCsubf(in[k * 4 + j], cuCmulf(factor, in[i * 4 + j]));
                }

                #pragma unroll
                for (int j = 0; j < i; j++) {
                    G_inv[k * 4 + j] = cuCsubf(G_inv[k * 4 + j], cuCmulf(factor, G_inv[i * 4 + j]));
                }

                G_inv[k * 4 + i] = cuCnegf_local(cuCmulf(factor, G_inv[i * 4 + i]));
            }
        }
    }

    return valid;
}

__device__ __forceinline__ void mimo_invert_3x3(
    const cuFloatComplex* G,
    cuFloatComplex* G_inv,
    float reg = 1e-6f)
{
    cuFloatComplex a = G[0], b = G[1], c = G[2];
    cuFloatComplex d = G[3], e = G[4], f = G[5];
    cuFloatComplex g = G[6], h = G[7], i = G[8];

    cuFloatComplex ei_fh = cuCsubf(cuCmulf(e, i), cuCmulf(f, h));
    cuFloatComplex di_fg = cuCsubf(cuCmulf(d, i), cuCmulf(f, g));
    cuFloatComplex dh_eg = cuCsubf(cuCmulf(d, h), cuCmulf(e, g));
    cuFloatComplex det = cuCaddf(cuCsubf(cuCmulf(a, ei_fh), cuCmulf(b, di_fg)), cuCmulf(c, dh_eg));

    cuFloatComplex cof0 = ei_fh;
    cuFloatComplex cof1 = cuCnegf_local(di_fg);
    cuFloatComplex cof2 = dh_eg;
    cuFloatComplex cof3 = cuCnegf_local(cuCsubf(cuCmulf(b, i), cuCmulf(c, h)));
    cuFloatComplex cof4 = cuCsubf(cuCmulf(a, i), cuCmulf(c, g));
    cuFloatComplex cof5 = cuCnegf_local(cuCsubf(cuCmulf(a, h), cuCmulf(b, g)));
    cuFloatComplex cof6 = cuCsubf(cuCmulf(b, f), cuCmulf(c, e));
    cuFloatComplex cof7 = cuCnegf_local(cuCsubf(cuCmulf(a, f), cuCmulf(c, d)));
    cuFloatComplex cof8 = cuCsubf(cuCmulf(a, e), cuCmulf(b, d));

    const float det_mag_sq = det.x * det.x + det.y * det.y;
    const float inv_det_denom = (det_mag_sq > 1e-36f && isfinite(det_mag_sq)) ? (1.0f / det_mag_sq) : 0.0f;
    (void)reg;
    const cuFloatComplex inv_det = make_cuFloatComplex(det.x * inv_det_denom, -det.y * inv_det_denom);

    G_inv[0] = cuCmulf(cof0, inv_det);
    G_inv[1] = cuCmulf(cof3, inv_det);
    G_inv[2] = cuCmulf(cof6, inv_det);
    G_inv[3] = cuCmulf(cof1, inv_det);
    G_inv[4] = cuCmulf(cof4, inv_det);
    G_inv[5] = cuCmulf(cof7, inv_det);
    G_inv[6] = cuCmulf(cof2, inv_det);
    G_inv[7] = cuCmulf(cof5, inv_det);
    G_inv[8] = cuCmulf(cof8, inv_det);
}

/* Fast Hermitian positive-definite 4x4 matrix inverse via Cholesky L*L^H = G.
 * G must be Hermitian (upper triangle or full Hermitian; diagonal real in .x). */
__device__ __forceinline__ bool mimo_invert_4x4_hermitian(
    const cuFloatComplex* G,
    cuFloatComplex* G_inv)
{
    auto cmul = [](cuFloatComplex a, cuFloatComplex b) -> cuFloatComplex {
        return make_cuFloatComplex(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
    };
    auto cmul_conj_b = [](cuFloatComplex a, cuFloatComplex b) -> cuFloatComplex {
        return make_cuFloatComplex(a.x * b.x + a.y * b.y, a.y * b.x - a.x * b.y);
    };
    auto cmul_conj_a = [](cuFloatComplex a, cuFloatComplex b) -> cuFloatComplex {
        return make_cuFloatComplex(a.x * b.x + a.y * b.y, a.x * b.y - a.y * b.x);
    };

    /* Column 0 of L (lower triangular; G[i*4+j] = conj(G[j*4+i])) */
    const float d0 = G[0].x;
    if (!(d0 > 0.0f) || !isfinite(d0)) return false;
    const float inv_l00 = rsqrtf(d0);
    const cuFloatComplex l10 = make_cuFloatComplex(G[1].x * inv_l00, -G[1].y * inv_l00);
    const cuFloatComplex l20 = make_cuFloatComplex(G[2].x * inv_l00, -G[2].y * inv_l00);
    const cuFloatComplex l30 = make_cuFloatComplex(G[3].x * inv_l00, -G[3].y * inv_l00);

    /* Column 1 of L */
    const float d1 = G[5].x - (l10.x * l10.x + l10.y * l10.y);
    if (!(d1 > 0.0f) || !isfinite(d1)) return false;
    const float inv_l11 = rsqrtf(d1);
    const cuFloatComplex g21 = cuCsubf(cuConjf(G[6]), cmul_conj_b(l20, l10));
    const cuFloatComplex g31 = cuCsubf(cuConjf(G[7]), cmul_conj_b(l30, l10));
    const cuFloatComplex l21 = make_cuFloatComplex(g21.x * inv_l11, g21.y * inv_l11);
    const cuFloatComplex l31 = make_cuFloatComplex(g31.x * inv_l11, g31.y * inv_l11);

    /* Column 2 of L */
    const float d2 = G[10].x - (l20.x * l20.x + l20.y * l20.y) - (l21.x * l21.x + l21.y * l21.y);
    if (!(d2 > 0.0f) || !isfinite(d2)) return false;
    const float inv_l22 = rsqrtf(d2);
    const cuFloatComplex g32 = cuCsubf(cuCsubf(cuConjf(G[11]), cmul_conj_b(l30, l20)), cmul_conj_b(l31, l21));
    const cuFloatComplex l32 = make_cuFloatComplex(g32.x * inv_l22, g32.y * inv_l22);

    /* Column 3 of L */
    const float d3 = G[15].x - (l30.x * l30.x + l30.y * l30.y)
                             - (l31.x * l31.x + l31.y * l31.y)
                             - (l32.x * l32.x + l32.y * l32.y);
    if (!(d3 > 0.0f) || !isfinite(d3)) return false;
    const float inv_l33 = rsqrtf(d3);

    /* Invert lower triangular L -> K = L^{-1} */
    const float k00 = inv_l00;
    const float k11 = inv_l11;
    const float k22 = inv_l22;
    const float k33 = inv_l33;

    const cuFloatComplex k10 = make_cuFloatComplex(-l10.x * k00 * k11, -l10.y * k00 * k11);
    const cuFloatComplex k21 = make_cuFloatComplex(-l21.x * k11 * k22, -l21.y * k11 * k22);
    const cuFloatComplex t20 = cuCaddf(make_cuFloatComplex(l20.x * k00, l20.y * k00), cmul(l21, k10));
    const cuFloatComplex k20 = make_cuFloatComplex(-t20.x * k22, -t20.y * k22);

    const cuFloatComplex k32 = make_cuFloatComplex(-l32.x * k22 * k33, -l32.y * k22 * k33);
    const cuFloatComplex t31 = cuCaddf(make_cuFloatComplex(l31.x * k11, l31.y * k11), cmul(l32, k21));
    const cuFloatComplex k31 = make_cuFloatComplex(-t31.x * k33, -t31.y * k33);
    const cuFloatComplex t30 = cuCaddf(cuCaddf(make_cuFloatComplex(l30.x * k00, l30.y * k00), cmul(l31, k10)),
                                       cmul(l32, k20));
    const cuFloatComplex k30 = make_cuFloatComplex(-t30.x * k33, -t30.y * k33);

    /* G_inv = K^H * K (Hermitian) */
    auto norm2 = [](cuFloatComplex z) -> float { return z.x * z.x + z.y * z.y; };
    G_inv[0]  = make_cuFloatComplex(k00 * k00 + norm2(k10) + norm2(k20) + norm2(k30), 0.0f);
    G_inv[5]  = make_cuFloatComplex(k11 * k11 + norm2(k21) + norm2(k31), 0.0f);
    G_inv[10] = make_cuFloatComplex(k22 * k22 + norm2(k32), 0.0f);
    G_inv[15] = make_cuFloatComplex(k33 * k33, 0.0f);

    const cuFloatComplex g01 = cuCaddf(cuCaddf(make_cuFloatComplex(k10.x * k11, -k10.y * k11),
                                               cmul_conj_a(k20, k21)),
                                       cmul_conj_a(k30, k31));
    const cuFloatComplex g02 = cuCaddf(make_cuFloatComplex(k20.x * k22, -k20.y * k22), cmul_conj_a(k30, k32));
    const cuFloatComplex g03 = make_cuFloatComplex(k30.x * k33, -k30.y * k33);
    const cuFloatComplex g12 = cuCaddf(make_cuFloatComplex(k21.x * k22, -k21.y * k22), cmul_conj_a(k31, k32));
    const cuFloatComplex g13 = make_cuFloatComplex(k31.x * k33, -k31.y * k33);
    const cuFloatComplex g23 = make_cuFloatComplex(k32.x * k33, -k32.y * k33);

    G_inv[1] = g01;  G_inv[4]  = cuConjf(g01);
    G_inv[2] = g02;  G_inv[8]  = cuConjf(g02);
    G_inv[3] = g03;  G_inv[12] = cuConjf(g03);
    G_inv[6] = g12;  G_inv[9]  = cuConjf(g12);
    G_inv[7] = g13;  G_inv[13] = cuConjf(g13);
    G_inv[11] = g23; G_inv[14] = cuConjf(g23);
    return true;
}

template <int NOF_PORTS, int ALGORITHM>
__device__ __forceinline__ void equalize_symbol_3layer(
    const cuFloatComplex* y,
    const cuFloatComplex H[NOF_PORTS][3],
    const float* noise_vars,
    float tx_scaling,
    cuFloatComplex eq_symbols[3],
    float eq_noise_vars[3])
{
    // CPU multi-layer equalizer uses the most pessimistic per-port estimate.
    float noise_var_est = 0.0f;
    #pragma unroll
    for (int p = 0; p < NOF_PORTS; p++) {
        noise_var_est = fmaxf(noise_var_est, noise_vars[p]);
    }
    mimo_gram_acc<3> acc;
    mimo_gram_init<3>(acc);
    #pragma unroll
    for (int p = 0; p < NOF_PORTS; p++) {
        mimo_gram_accumulate<3>(acc, H[p], y[p]);
    }
    mimo_equalize_from_gram<3, ALGORITHM>(acc, noise_var_est, tx_scaling, eq_symbols, eq_noise_vars);
}

/**
 * Equalize a single RE for 4-layer MIMO using ZF or MMSE.
 *
 * @tparam NOF_PORTS Number of receive ports (must be >= 4)
 * @tparam ALGORITHM Equalization algorithm (ZF or MMSE)
 * @param y Received symbols per port [NOF_PORTS]
 * @param H Channel matrix H[port][layer] with shape [NOF_PORTS][4]
 * @param noise_vars Per-port noise variances [NOF_PORTS]
 * @param tx_scaling TX amplitude scaling
 * @param eq_symbols Output equalized symbols [4]
 * @param eq_noise_vars Output per-layer noise variances [4]
 */
template <int NOF_PORTS, int ALGORITHM>
__device__ __forceinline__ void equalize_symbol_4layer(
    const cuFloatComplex* y,
    const cuFloatComplex H[NOF_PORTS][4],
    const float* noise_vars,
    float tx_scaling,
    cuFloatComplex eq_symbols[4],
    float eq_noise_vars[4])
{
    // CPU multi-layer equalizer uses the most pessimistic per-port estimate.
    float noise_var_est = 0.0f;
    #pragma unroll
    for (int p = 0; p < NOF_PORTS; p++) {
        noise_var_est = fmaxf(noise_var_est, noise_vars[p]);
    }
    mimo_gram_acc<4> acc;
    mimo_gram_init<4>(acc);
    #pragma unroll
    for (int p = 0; p < NOF_PORTS; p++) {
        mimo_gram_accumulate<4>(acc, H[p], y[p]);
    }
    mimo_equalize_from_gram<4, ALGORITHM>(acc, noise_var_est, tx_scaling, eq_symbols, eq_noise_vars);
}
