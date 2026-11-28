// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
#ifndef OCUDU_DAPP_USE_CASES_V1_PRACH_DETECTOR_H
#define OCUDU_DAPP_USE_CASES_V1_PRACH_DETECTOR_H
#include "common.h"
#ifdef __cplusplus
extern "C" {
#endif

/// Class-A replacement of the gNB's PRACH preamble detector (TS 38.211 Section 6.3.3).
///
/// For every PRACH occasion the host hands the module the demodulated PRACH sequence of each receive port and
/// PRACH symbol (the L_RA subcarriers of the occasion, lowest first, as the O-RU and OCUDU's prach_buffer hold
/// them), the frequency-domain Zadoff-Chu root sequence of every logical root the cell's preambles use, and typed
/// occasion metadata. The module decides, for every monitored preamble, whether it was sent and returns its
/// timing advance, detection metric and power. The host builds the PRACH detection result from the detected
/// rows exactly as from its own detector, and falls back to its own detector for any occasion the module does
/// not serve.
#define OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1 0x00010009u

#define OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1 0x00010401u
#define OCUDU_DAPP_PRACH_PROFILE_V1 0x00010402u

/// Received PRACH sequence, CF32 [rx_port, symbol, subcarrier], subcarrier 0 the lowest of the occasion.
#define OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1 0x00010401u
/// Root sequences, CF32 [root, subcarrier]: the DFT of each logical root's Zadoff-Chu sequence, cyclic shift 0,
/// normalized to unit magnitude (TS 38.211 Section 6.3.3.1, y_{u,0}(k)).
#define OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1 0x00010402u
/// Per-preamble detections, F32 [preamble, OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1]; row i is preamble
/// start_preamble_index + i.
#define OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1 0x00010403u
/// Received PRACH sequence as the L1 PRACH buffer holds it, CBF16 [rx_port, symbol, subcarrier]: each element one
/// 32-bit word, the bfloat16 real part in the low half and the imaginary part in the high half. The subcarrier stride
/// is 4 bytes; the rx_port and symbol strides are the buffer's. The host passes this tensor, instead of the CF32 one,
/// only to a module whose profile sets OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1, and only in accelerator memory.
#define OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1 0x00010404u
/// Energy of the received window, F32 [1]: the sum of |y|^2 over every port, symbol and subcarrier, in rx-tensor
/// units.
#define OCUDU_DAPP_LAYOUT_PRACH_WINDOW_ENERGY_F32_V1 0x00010405u

#define OCUDU_DAPP_PRACH_MAX_RX_PORTS_V1 8u
/// Longest PRACH preamble: format B4, twelve sequence repetitions.
#define OCUDU_DAPP_PRACH_MAX_SYMBOLS_V1 12u
#define OCUDU_DAPP_PRACH_LONG_SEQUENCE_LENGTH_V1 839u
#define OCUDU_DAPP_PRACH_SHORT_SEQUENCE_LENGTH_V1 139u
#define OCUDU_DAPP_PRACH_MAX_PREAMBLES_V1 64u
/// At most one root per preamble (N_CS = 0, or every root carrying one cyclic shift).
#define OCUDU_DAPP_PRACH_MAX_ROOTS_V1 64u

/// Preamble formats (ocudu_dapp_prach_detector_metadata_v1::format), and bit (1 << format) of the profile's
/// format_mask.
#define OCUDU_DAPP_PRACH_FORMAT_0_V1 0u
#define OCUDU_DAPP_PRACH_FORMAT_1_V1 1u
#define OCUDU_DAPP_PRACH_FORMAT_2_V1 2u
#define OCUDU_DAPP_PRACH_FORMAT_3_V1 3u
#define OCUDU_DAPP_PRACH_FORMAT_A1_V1 4u
#define OCUDU_DAPP_PRACH_FORMAT_A2_V1 5u
#define OCUDU_DAPP_PRACH_FORMAT_A3_V1 6u
#define OCUDU_DAPP_PRACH_FORMAT_B1_V1 7u
#define OCUDU_DAPP_PRACH_FORMAT_B4_V1 8u
#define OCUDU_DAPP_PRACH_FORMAT_C0_V1 9u
#define OCUDU_DAPP_PRACH_FORMAT_C2_V1 10u
#define OCUDU_DAPP_PRACH_FORMAT_COUNT_V1 11u

/// Restricted-set types (ocudu_dapp_prach_detector_metadata_v1::restricted_set), and bit (1 << type) of the
/// profile's restricted_set_mask.
#define OCUDU_DAPP_PRACH_UNRESTRICTED_V1 0u
#define OCUDU_DAPP_PRACH_RESTRICTED_TYPE_A_V1 1u
#define OCUDU_DAPP_PRACH_RESTRICTED_TYPE_B_V1 2u

/// Columns of the F32 detection tensor.
/// 1.0 when the module detects the preamble, 0.0 otherwise.
#define OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1 0u
/// Timing advance of the strongest path, seconds, in [0, max_time_advance_s]; read for detected rows.
#define OCUDU_DAPP_PRACH_DETECTION_TIME_ADVANCE_S_V1 1u
/// Detection metric normalized to the module's threshold: at least 1 for a detected row. Every row carries a
/// finite, non-negative value, so a capture of the output is also the module's soft decision.
#define OCUDU_DAPP_PRACH_DETECTION_METRIC_V1 2u
/// Received preamble power, dB; NaN when not provided.
#define OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1 3u
/// Preamble SNR estimate, dB; NaN when not provided.
#define OCUDU_DAPP_PRACH_DETECTION_SNR_DB_V1 4u
#define OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1 8u

/// Capability bit: the module takes device-resident (CUDA) tensors on invocation.execution_stream.
#define OCUDU_DAPP_PRACH_CAP_RESIDENT_ACCELERATOR_V1 (UINT64_C(1) << 0u)

/// Profile flag: on an accelerator backend the module also accepts the CBF16 rx tensor
/// (OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1), reading the PRACH buffer in place, and then writes
/// the window energy to the output's window_energy tensor.
#define OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1 (1u << 0u)

/// Occasion description, carried in the input's typed metadata (OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1).
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// OCUDU_DAPP_PRACH_FORMAT_*.
  uint32_t format;
  /// Delta f_RA: 1250, 5000, 15000, 30000, 60000 or 120000.
  uint32_t subcarrier_spacing_hz;
  /// 1 .. OCUDU_DAPP_PRACH_MAX_RX_PORTS_V1.
  uint32_t nof_rx_ports;
  /// PRACH symbols (sequence repetitions) of the format.
  uint32_t nof_symbols;
  /// L_RA: 839 or 139.
  uint32_t sequence_length;
  /// Logical root of the cell's first preamble.
  uint32_t root_sequence_index;
  /// zeroCorrelationZoneConfig.
  uint32_t zero_correlation_zone;
  /// N_CS; 0 for one preamble per root.
  uint32_t cyclic_shift_length;
  /// OCUDU_DAPP_PRACH_UNRESTRICTED_V1 or a restricted type.
  uint32_t restricted_set;
  /// First monitored preamble, 0 .. 63.
  uint32_t start_preamble_index;
  /// Monitored preambles; start + count <= 64.
  uint32_t nof_preamble_indices;
  /// Preambles per root: min(64, floor(L_RA / N_CS)), or 1 for N_CS = 0.
  uint32_t nof_shifts_per_root;
  /// Rows of the root-sequence tensor: ceil(64 / nof_shifts_per_root).
  uint32_t nof_roots;
  /// Zero in v1.
  uint32_t flags;
  /// Physical root u of each row of the root-sequence tensor (logical roots root_sequence_index, +1, ...).
  uint32_t root_u[OCUDU_DAPP_PRACH_MAX_ROOTS_V1];
  /// Cyclic prefix of the preamble, seconds.
  double cyclic_prefix_s;
  /// Largest timing advance the module may report: the shorter of the cyclic-shift zone and the cyclic prefix,
  /// seconds. A row with a larger timing advance is an invalid output.
  double   max_time_advance_s;
  uint64_t reserved[4];
} ocudu_dapp_prach_detector_metadata_v1;

/// Envelope a module accepts; the host skips (and falls back on) occasions outside it.
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// OCUDU_DAPP_PRACH_PROFILE_V1.
  uint32_t profile_id;
  uint32_t max_nof_rx_ports;
  /// Bit (1 << OCUDU_DAPP_PRACH_FORMAT_*) for every format the module serves.
  uint32_t format_mask;
  /// Bit (1 << OCUDU_DAPP_PRACH_*) for every set type the module serves.
  uint32_t restricted_set_mask;
  /// OCUDU_DAPP_PRACH_PROFILE_* bits.
  uint32_t flags;
  uint32_t reserved0;
  uint64_t reserved[4];
} ocudu_dapp_prach_profile_v1;

typedef struct {
  ocudu_dapp_invocation_v1 invocation;
  /// CF32 [rx_port, symbol, subcarrier], OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1, or, for a module
  /// with OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1, CBF16 OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1.
  ocudu_dapp_tensor_view_v1 rx_symbols;
  /// CF32 [root, subcarrier], OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1.
  ocudu_dapp_tensor_view_v1    root_sequences;
  ocudu_dapp_typed_metadata_v1 prach;
} ocudu_dapp_prach_detector_input_v1;

typedef struct {
  /// Caller-owned writable F32 [nof_preamble_indices, OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1],
  /// OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1.
  ocudu_dapp_tensor_view_v1 detections;
  /// With the CBF16 rx tensor: caller-owned writable F32 [1], OCUDU_DAPP_LAYOUT_PRACH_WINDOW_ENERGY_F32_V1, in the
  /// memory of the other tensors, which the module sets to the window energy (the host reports the occasion's RSSI
  /// from it). With the CF32 rx tensor: all zero (struct_size 0), and the module writes nothing to it.
  ocudu_dapp_tensor_view_v1 window_energy;
  uint64_t                  reserved[4];
} ocudu_dapp_prach_detector_output_v1;

typedef ocudu_dapp_status_v1 (*ocudu_dapp_prach_detector_invoke_v1)(void*,
                                                                    const ocudu_dapp_prach_detector_input_v1*,
                                                                    ocudu_dapp_prach_detector_output_v1*);

typedef struct {
  ocudu_dapp_worker_api_v1            worker;
  ocudu_dapp_prach_detector_invoke_v1 invoke;
  uint64_t                            reserved[8];
} ocudu_dapp_prach_detector_interface_v1;

#ifdef __cplusplus
}
#endif
#endif
