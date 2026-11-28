// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Metrics of the PUSCH grants served by an inline dApp receiver, reduced on the accelerated PUSCH context.

#pragma once

#include "pusch_e2e.h"

/**
 * Reduce qualified dApp post-EQ noise and enqueue an eight-byte pinned readback.
 * Uses only existing context scratch/accumulators; no allocation or synchronization.
 * Finite positive values below 1e5 contribute, matching the dApp host convention.
 * A zero count (with null input allowed) clears the result and warms both kernels.
 * Count is bounded by 273 PRBs * 12 subcarriers * 14 symbols * 4 layers.
 *
 * The caller owns a contiguous device input of at least count floats, disjoint
 * from context storage, on the context device. Input and context must remain
 * alive until stream completion. Serialize use with all other context work.
 * On failure, do not consume the result; already enqueued work still needs draining.
 * Managed readback uses the existing aliases and needs the same completion fence.
 * This does not estimate noise or authorize an unqualified receiver metric.
 */
nr_ldpc_status_t
pusch_e2e_dapp_noise_async(pusch_e2e_handle_t handle, const float* d_noise, unsigned count, cudaStream_t stream);

/**
 * dapp_noise_async plus decision-directed EVM of the dApp's equalized symbols, in the same
 * reduction pass. With symbols, the unit-power QAM error of every finite symbol (the fused
 * baseline's convention) is reduced into the EVM half of the mailbox and the readback grows to
 * sixteen bytes; read it with pusch_e2e_evm_get_result after the same completion fence. Without
 * symbols this is exactly dapp_noise_async and the EVM half is left untouched. Either input may
 * be null (its result is then unavailable); both null with a nonzero count is invalid.
 * Symbols are CF32, RE-major/layer-minor, count elements, modulation_bits in {2, 4, 6, 8}.
 */
nr_ldpc_status_t pusch_e2e_dapp_metrics_async(pusch_e2e_handle_t handle,
                                              const float*       d_noise,
                                              const float2*      d_symbols,
                                              unsigned           count,
                                              unsigned           modulation_bits,
                                              cudaStream_t       stream);

/**
 * Read mean noise ONLY after successful dapp_noise_async and its completion fence.
 * Empty/erased/malformed results return NAN; never falls back to prior DMRS CSI.
 */
float pusch_e2e_dapp_noise_get_mean(pusch_e2e_handle_t handle);
