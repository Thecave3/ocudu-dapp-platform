// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
#ifndef OCUDU_DAPP_USE_CASES_V1_BEAMFORMER_H
#define OCUDU_DAPP_USE_CASES_V1_BEAMFORMER_H
#include "common.h"
#ifdef __cplusplus
extern "C" {
#endif

/// Class-A downlink beamformer and precoding dApp interface.
///
/// Consumes per-UE uplink channel knowledge (e.g. SRS channel matrix), optional candidate beam codebook
/// weights, antenna array topology, and link-quality CSI, and produces:
/// - complex downlink precoding/beamforming weights (CF32 [nof_prgs, nof_antennas, nof_layers]); and/or
/// - codebook beam identifiers (U16 [nof_prgs, nof_layers]).
///
/// The host validates all output dimensions, finiteness, and beam-identifier bounds before applying the
/// result; any failure falls back to conventional host precoding/beamforming.
#define OCUDU_DAPP_INTERFACE_BEAMFORMER_V1 0x0001000bu

#define OCUDU_DAPP_METADATA_BEAMFORMER_V1 0x00010701u
#define OCUDU_DAPP_BEAMFORMER_PROFILE_V1 0x00010702u

/// Input channel matrix, CF32 [nof_antennas, nof_tx_ports, nof_prgs].
#define OCUDU_DAPP_LAYOUT_BEAMFORMER_CHANNEL_ANT_TX_PRG_CF32_V1 0x00010701u
/// Optional candidate codebook matrix, CF32 [nof_codebook_beams, nof_antennas].
#define OCUDU_DAPP_LAYOUT_BEAMFORMER_CODEBOOK_BEAM_ANT_CF32_V1 0x00010702u
/// Output complex precoding/beamforming weights, CF32 [nof_prgs, nof_antennas, nof_layers].
#define OCUDU_DAPP_LAYOUT_BEAMFORMER_WEIGHTS_PRG_ANT_LAYER_CF32_V1 0x00010703u
/// Output codebook beam identifiers, U16 [nof_prgs, nof_layers].
#define OCUDU_DAPP_LAYOUT_BEAMFORMER_BEAM_IDS_PRG_LAYER_U16_V1 0x00010704u

#define OCUDU_DAPP_BEAMFORMER_MAX_ANTENNAS_V1 64u
#define OCUDU_DAPP_BEAMFORMER_MAX_TX_PORTS_V1 4u
#define OCUDU_DAPP_BEAMFORMER_MAX_LAYERS_V1 4u
#define OCUDU_DAPP_BEAMFORMER_MAX_PRGS_V1 275u
#define OCUDU_DAPP_BEAMFORMER_MAX_CODEBOOK_BEAMS_V1 256u

/// Output mode bitmask (ocudu_dapp_beamformer_profile_v1::mode_mask,
/// ocudu_dapp_beamformer_metadata_v1::requested_modes, ocudu_dapp_beamformer_output_v1::valid_modes).
#define OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1 (UINT32_C(1) << 0u)
#define OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1 (UINT32_C(1) << 1u)
#define OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1                                                                         \
  (OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1 | OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1)

/// Bits of ocudu_dapp_beamformer_metadata_v1::flags.
#define OCUDU_DAPP_BEAMFORMER_FLAG_CHANNEL_VALID_V1 (UINT32_C(1) << 0u)
#define OCUDU_DAPP_BEAMFORMER_FLAG_CODEBOOK_VALID_V1 (UINT32_C(1) << 1u)
#define OCUDU_DAPP_BEAMFORMER_FLAG_CSI_VALID_V1 (UINT32_C(1) << 2u)
#define OCUDU_DAPP_BEAMFORMER_FLAG_NORMALIZE_WEIGHTS_V1 (UINT32_C(1) << 3u)
#define OCUDU_DAPP_BEAMFORMER_FLAG_KNOWN_MASK_V1                                                                       \
  (OCUDU_DAPP_BEAMFORMER_FLAG_CHANNEL_VALID_V1 | OCUDU_DAPP_BEAMFORMER_FLAG_CODEBOOK_VALID_V1 |                        \
   OCUDU_DAPP_BEAMFORMER_FLAG_CSI_VALID_V1 | OCUDU_DAPP_BEAMFORMER_FLAG_NORMALIZE_WEIGHTS_V1)

/// Capability bit: module accepts device-resident (CUDA) tensors on invocation.execution_stream.
#define OCUDU_DAPP_BEAMFORMER_CAP_RESIDENT_ACCELERATOR_V1 (UINT64_C(1) << 0u)

/// Per-invocation beamformer request metadata (OCUDU_DAPP_METADATA_BEAMFORMER_V1).
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// Number of gNB transmit antenna ports (1 .. OCUDU_DAPP_BEAMFORMER_MAX_ANTENNAS_V1).
  uint32_t nof_antennas;
  /// Number of UE sounding/TX ports in channel_matrix (1 .. OCUDU_DAPP_BEAMFORMER_MAX_TX_PORTS_V1 when CHANNEL_VALID).
  uint32_t nof_tx_ports;
  /// Requested number of DL transmission layers (1 .. OCUDU_DAPP_BEAMFORMER_MAX_LAYERS_V1, <= nof_antennas).
  uint32_t nof_layers;
  /// Number of precoding resource block groups (1 .. OCUDU_DAPP_BEAMFORMER_MAX_PRGS_V1; 1 = wideband).
  uint32_t nof_prgs;
  /// Number of candidate beams in the cell codebook (0 .. OCUDU_DAPP_BEAMFORMER_MAX_CODEBOOK_BEAMS_V1).
  /// Must be > 0 when MODE_BEAM_ID_V1 is requested or CODEBOOK_VALID is set.
  uint32_t nof_codebook_beams;
  /// Non-zero bitmask of OCUDU_DAPP_BEAMFORMER_MODE_*_V1 outputs requested by the host.
  uint32_t requested_modes;
  /// Bitmask of OCUDU_DAPP_BEAMFORMER_FLAG_*_V1.
  uint32_t flags;
  /// Target UE C-RNTI (0 if cell-wide or unattributed).
  uint16_t rnti;
  /// Antenna array topology (0 if unspecified): panels, polarizations, dim1, dim2.
  uint16_t nof_panels;
  uint16_t nof_pols;
  uint16_t nof_ant_dim1;
  uint16_t nof_ant_dim2;
  uint16_t reserved0;
  /// Optional scalar CSI link measurements (valid when OCUDU_DAPP_BEAMFORMER_FLAG_CSI_VALID_V1 is set).
  float    sinr_db;
  float    rsrp_db;
  float    noise_variance;
  float    cqi;
  uint64_t reserved[4];
} ocudu_dapp_beamformer_metadata_v1;

/// Immutable capability profile carried in ocudu_dapp_interface_descriptor_v1::use_case_profile.
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  uint32_t profile_id;
  uint32_t max_nof_antennas;
  uint32_t max_nof_layers;
  uint32_t max_nof_prgs;
  uint32_t mode_mask;
  uint32_t flags;
  uint64_t reserved[4];
} ocudu_dapp_beamformer_profile_v1;

typedef struct {
  ocudu_dapp_invocation_v1     invocation;
  /// Optional channel matrix, CF32 [nof_antennas, nof_tx_ports, nof_prgs].
  ocudu_dapp_tensor_view_v1    channel_matrix;
  /// Optional candidate beam codebook, CF32 [nof_codebook_beams, nof_antennas].
  ocudu_dapp_tensor_view_v1    codebook;
  ocudu_dapp_typed_metadata_v1 metadata;
  uint64_t                     reserved[4];
} ocudu_dapp_beamformer_input_v1;

typedef struct {
  uint32_t                  struct_size;
  uint16_t                  abi_major;
  uint16_t                  abi_minor;
  /// Caller-owned writable complex weights, CF32 [nof_prgs, nof_antennas, nof_layers].
  ocudu_dapp_tensor_view_v1 weights;
  /// Caller-owned writable beam IDs, U16 [nof_prgs, nof_layers].
  ocudu_dapp_tensor_view_v1 beam_ids;
  /// Bitmask of OCUDU_DAPP_BEAMFORMER_MODE_*_V1 populated by the module.
  uint32_t                  valid_modes;
  /// Advisory Q16 confidence in [0, 65536].
  uint32_t                  confidence_q16;
  uint64_t                  reserved[4];
} ocudu_dapp_beamformer_output_v1;

typedef ocudu_dapp_status_v1 (*ocudu_dapp_beamformer_invoke_v1)(void*,
                                                                const ocudu_dapp_beamformer_input_v1*,
                                                                ocudu_dapp_beamformer_output_v1*);

typedef struct {
  ocudu_dapp_worker_api_v1        worker;
  ocudu_dapp_beamformer_invoke_v1 invoke;
  uint64_t                        reserved[8];
} ocudu_dapp_beamformer_interface_v1;

#ifdef __cplusplus
}
#endif

#endif
