// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/**
 * @file pdsch_dmrs.h
 * @brief PDSCH DM-RS generation and mapping into a device resource grid (TS 38.211 Section 7.4.1.1).
 *
 * One kernel generates the DM-RS sequence of every DM-RS symbol of a PDSCH transmission, applies the CDM weights
 * of each layer, precodes the layers with a wideband matrix and writes the ports into a BF16 device grid, the
 * layout the device PDSCH mapper writes (port * nof_grid_re_per_port + symbol * nof_subc + subcarrier, two BF16
 * words per RE).
 */

#pragma once

#include "pdsch_fused.h"
#include <cuda_runtime.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Largest number of DM-RS symbols of a PDSCH transmission.
#define OCUDU_PDSCH_DMRS_MAX_SYMBOLS 4
/// Words of the CRB bitmap: 275 resource blocks.
#define OCUDU_PDSCH_DMRS_CRB_WORDS 5

typedef struct {
  uint16_t* d_grid_bf16;         ///< Device grid.
  int       nof_grid_re_per_port; ///< REs per grid port (symbols times subcarriers).
  int       nof_subc;            ///< Subcarriers per grid symbol.
  int       nof_ports;           ///< Grid ports written, one per precoding port.
  int       grid_ports[PDSCH_PRECODING_MAX_PORTS]; ///< Grid port of each precoding port.
  pdsch_precoding_weights_t weights; ///< Wideband precoding: layer l on port p is (re[p][l], im[p][l]).
  int       dmrs_ports[PDSCH_PRECODING_MAX_LAYERS]; ///< DM-RS antenna port of each layer, 0 for port 1000.
  int       dmrs_type;           ///< 1 or 2.
  int       nof_symbols;         ///< DM-RS symbols of the transmission.
  int       symbols[OCUDU_PDSCH_DMRS_MAX_SYMBOLS];  ///< Slot symbol index of each DM-RS symbol.
  int       l_prime[OCUDU_PDSCH_DMRS_MAX_SYMBOLS];  ///< 1 when the symbol is the second of a double symbol.
  uint32_t  c_init[OCUDU_PDSCH_DMRS_MAX_SYMBOLS];   ///< Sequence initialisation of each DM-RS symbol.
  int       first_crb;           ///< First resource block of the allocation.
  int       nof_crb;             ///< Resource blocks spanned by the allocation, from first_crb.
  uint64_t  crb_mask[OCUDU_PDSCH_DMRS_CRB_WORDS];  ///< Allocated resource blocks, bit i for CRB i.
  int       reference_point_k_rb; ///< Resource block the sequence starts at.
  float     amplitude;           ///< Linear amplitude of the signal.
} ocudu_pdsch_dmrs_params_t;

/**
 * @brief Uploads the sequence tables of the kernel to the current device.
 * @return 1 when the device holds the tables, 0 on a CUDA failure.
 */
int ocudu_pdsch_dmrs_init(void);

/**
 * @brief Enqueues the DM-RS generation and mapping on a stream; ocudu_pdsch_dmrs_init() must have succeeded on
 * the stream's device.
 * @return 1 when the kernel was enqueued, 0 on an invalid configuration or a CUDA failure.
 */
int ocudu_pdsch_dmrs_map_bf16_grid(const ocudu_pdsch_dmrs_params_t* params, cudaStream_t stream);

#ifdef __cplusplus
}
#endif
