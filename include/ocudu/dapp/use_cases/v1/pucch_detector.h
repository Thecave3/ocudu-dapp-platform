// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
#ifndef OCUDU_DAPP_USE_CASES_V1_PUCCH_DETECTOR_H
#define OCUDU_DAPP_USE_CASES_V1_PUCCH_DETECTOR_H
#include "common.h"
#ifdef __cplusplus
extern "C" {
#endif

/// Class-A replacement of the detection and demodulation stage of the gNB's PUCCH receiver (TS 38.211 Section 6.3.2,
/// TS 38.213 Section 9.2), for every PUCCH format.
///
/// For every PUCCH reception the host extracts the resource elements of the PUCCH resource from the uplink grid (each
/// receive port and allocated symbol, the PRBs of the symbol's hop), and builds the reference sequences the format
/// defines, so that a module needs no sequence generator. The module returns:
///
/// - Formats 0 and 1 (sequence-based): a decision row per UE entry: whether the UE transmitted (or DTX), the HARQ-ACK
///   and SR bits, a detection metric and channel-state estimates. Format 1 resources can carry several UEs multiplexed
///   by initial cyclic shift and time-domain OCC; the host lists them as entries.
/// - Formats 2, 3 and 4 (coded payload): the soft bits of the received codeword in transmission order, before
///   descrambling, and the channel-state estimates. The host descrambles them and decodes the UCI (Reed-Muller or
///   polar, CRC, CSI Part 1 / Part 2 split) with its own decoder, exactly as after its own demodulator.
///
/// The host falls back to its own receiver for any reception outside the module's profile, and for any invocation the
/// module does not complete.
#define OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1 0x0001000au

#define OCUDU_DAPP_METADATA_PUCCH_DETECTOR_V1 0x00010501u
#define OCUDU_DAPP_PUCCH_PROFILE_V1 0x00010502u

/// Received resource elements, CF32 [rx_port, symbol, subcarrier]: symbol 0 is the PUCCH's first symbol, subcarrier 0
/// the lowest subcarrier of the symbol's PRBs (the first hop's PRBs before the hop symbol, the second hop's after it),
/// 12 * nof_prb subcarriers.
#define OCUDU_DAPP_LAYOUT_PUCCH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1 0x00010501u
/// Reference sequences, CF32 [symbol, subcarrier], the shape of one port of the rx tensor. Per format:
/// - Formats 0 and 1: on every symbol, the low-PAPR sequence r_{u,v}^{(alpha, delta)}(n) of TS 38.211 Section 5.2.2
///   with the symbol's group / sequence hopping and the cyclic shift alpha_l for m_0 = 0 and m_cs = 0 (that is,
///   n_cs(n_s, l) only). The module applies the cyclic shift of each hypothesis: a phase ramp
///   exp(j 2 pi (m_0 + m_cs) n / 12) on subcarrier n.
/// - Format 2: the DM-RS value of TS 38.211 Section 6.4.1.3.2 at DM-RS subcarriers (1, 4, 7, 10 of every PRB), zero at
///   data subcarriers.
/// - Formats 3 and 4: the DM-RS low-PAPR sequence of TS 38.211 Section 6.4.1.3.3 on DM-RS symbols (symbol_flags bit
///   OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1), zero on data symbols.
#define OCUDU_DAPP_LAYOUT_PUCCH_REFERENCE_SYMBOL_SUBCARRIER_CF32_V1 0x00010502u
/// Format 0 / 1 decisions, F32 [entry, OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1], one row per metadata entry.
#define OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1 0x00010503u
/// Format 2 / 3 / 4 soft bits, F32 [nof_codeword_bits]: log-likelihood ratios log(P(b = 0) / P(b = 1)) of the
/// scrambled codeword bits b~(i) of TS 38.211 Sections 6.3.2.5.1 / 6.3.2.6.1, in transmission order; zero is an
/// erasure. The host clamps and quantizes them as it does its own demodulator's.
#define OCUDU_DAPP_LAYOUT_PUCCH_SOFT_BITS_F32_V1 0x00010504u
/// Format 2 / 3 / 4 channel-state estimates, F32 [OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1]: the CSI columns of a
/// decision row (DETECTED and the bit columns are unused).
#define OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1 0x00010505u

#define OCUDU_DAPP_PUCCH_MAX_RX_PORTS_V1 8u
#define OCUDU_DAPP_PUCCH_MAX_SYMBOLS_V1 14u
/// Formats 2 and 3 span up to 16 PRBs; formats 0, 1 and 4 one PRB.
#define OCUDU_DAPP_PUCCH_MAX_PRBS_V1 16u
#define OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1 12u
/// Format 1: 12 initial cyclic shifts times up to 7 time-domain OCCs.
#define OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1 84u
/// Longest codeword: format 3, 16 PRBs, 12 data symbols, QPSK.
#define OCUDU_DAPP_PUCCH_MAX_CODEWORD_BITS_V1 4608u

/// PUCCH formats (ocudu_dapp_pucch_detector_metadata_v1::format), and bit (1 << format) of the profile's format_mask.
#define OCUDU_DAPP_PUCCH_FORMAT_0_V1 0u
#define OCUDU_DAPP_PUCCH_FORMAT_1_V1 1u
#define OCUDU_DAPP_PUCCH_FORMAT_2_V1 2u
#define OCUDU_DAPP_PUCCH_FORMAT_3_V1 3u
#define OCUDU_DAPP_PUCCH_FORMAT_4_V1 4u
#define OCUDU_DAPP_PUCCH_FORMAT_COUNT_V1 5u

/// Bits of ocudu_dapp_pucch_detector_metadata_v1::symbol_flags[symbol].
/// The symbol carries DM-RS (format 1: even symbol offsets; formats 3 and 4: TS 38.211 Table 6.4.1.3.3.2-1). Set only
/// for formats 1, 3 and 4: format 0 has no DM-RS, and on format 2 every symbol carries DM-RS and data subcarriers.
#define OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1 (1u << 0u)
/// The symbol is in the second hop (intra-slot frequency hopping).
#define OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1 (1u << 1u)

/// Bits of ocudu_dapp_pucch_detector_metadata_v1::flags.
/// Intra-slot frequency hopping is enabled.
#define OCUDU_DAPP_PUCCH_FLAG_INTRA_SLOT_HOPPING_V1 (1u << 0u)
/// Formats 3 and 4: pi/2-BPSK modulation (QPSK otherwise).
#define OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1 (1u << 1u)
/// Formats 3 and 4: additional DM-RS (TS 38.331 PUCCH-FormatConfig additionalDMRS).
#define OCUDU_DAPP_PUCCH_FLAG_ADDITIONAL_DMRS_V1 (1u << 2u)
/// Extended cyclic prefix.
#define OCUDU_DAPP_PUCCH_FLAG_EXTENDED_CP_V1 (1u << 3u)

/// Columns of a decision row (formats 0 and 1) and of the channel-state tensor (formats 2, 3 and 4).
/// 1.0 when the module decides that the UE transmitted, 0.0 for DTX.
#define OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1 0u
/// HARQ-ACK bit 0 and bit 1 (1.0 = ACK); read for detected rows, up to the entry's nof_harq_ack.
#define OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1 1u
#define OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_1_V1 2u
/// Positive SR (1.0) or not (0.0); read for detected rows with an SR opportunity. Format 1 reports a positive SR only
/// on an entry without HARQ-ACK bits (an SR-only resource); an entry with HARQ-ACK bits carries 0.0 here.
#define OCUDU_DAPP_PUCCH_DECISION_SR_V1 3u
/// Detection metric normalized to the module's threshold: at least 1 for a detected row. Every row carries a finite,
/// non-negative value, so a capture of the output is also the module's soft decision.
#define OCUDU_DAPP_PUCCH_DECISION_METRIC_V1 4u
/// SINR estimate, dB; NaN when not provided.
#define OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1 5u
/// Average received energy per resource element, dB in rx-tensor units; NaN when not provided.
#define OCUDU_DAPP_PUCCH_DECISION_EPRE_DB_V1 6u
/// Reference-signal received power, dB in rx-tensor units; NaN when not provided.
#define OCUDU_DAPP_PUCCH_DECISION_RSRP_DB_V1 7u
/// Time alignment estimate, seconds; NaN when not provided.
#define OCUDU_DAPP_PUCCH_DECISION_TIME_ALIGNMENT_S_V1 8u
#define OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1 12u

/// Capability bit: the module takes device-resident (CUDA) tensors on invocation.execution_stream.
#define OCUDU_DAPP_PUCCH_CAP_RESIDENT_ACCELERATOR_V1 (UINT64_C(1) << 0u)

/// A UE expected on the resource: formats 0, 2, 3 and 4 have one entry; format 1 one per multiplexed UE.
typedef struct {
  /// C-RNTI, 0 when unknown (for modules that track a UE across receptions).
  uint16_t rnti;
  /// Expected HARQ-ACK bits: formats 0 and 1 {0, 1, 2}; otherwise informational.
  uint8_t nof_harq_ack;
  /// Formats 0 and 1: 1 when the resource also carries an SR opportunity.
  uint8_t sr_opportunity;
  /// Formats 0 and 1: m_0 {0, ..., 11}.
  uint8_t initial_cyclic_shift;
  /// Format 1: OCC index {0, ..., 6}.
  uint8_t  time_domain_occ;
  uint16_t reserved0;
} ocudu_dapp_pucch_entry_v1;

/// Reception description, carried in the input's typed metadata (OCUDU_DAPP_METADATA_PUCCH_DETECTOR_V1).
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// OCUDU_DAPP_PUCCH_FORMAT_*.
  uint32_t format;
  /// 15000, 30000, 60000 or 120000.
  uint32_t subcarrier_spacing_hz;
  /// 1 .. OCUDU_DAPP_PUCCH_MAX_RX_PORTS_V1.
  uint32_t nof_rx_ports;
  /// First PUCCH symbol in the slot {0, ..., 13}.
  uint32_t start_symbol_index;
  /// Formats 0 and 2 {1, 2}; formats 1, 3 and 4 {4, ..., 14}.
  uint32_t nof_symbols;
  /// PRBs per symbol: formats 0, 1 and 4: 1; formats 2 and 3 {1, ..., 16}.
  uint32_t nof_prb;
  /// First hop's lowest PRB within the BWP (informational).
  uint32_t starting_prb;
  /// Second hop's lowest PRB, or UINT32_MAX without hopping (informational).
  uint32_t second_hop_prb;
  /// OCUDU_DAPP_PUCCH_FLAG_* bits.
  uint32_t flags;
  /// Rows of entries[] (and of the decision tensor): 1 .. MAX_ENTRIES.
  uint32_t nof_entries;
  /// Formats 2, 3 and 4: soft bits the module writes, the codeword length E of TS 38.212 Section 6.3.1.4; 0 for
  /// formats 0 and 1.
  uint32_t nof_codeword_bits;
  /// Format 4: spreading factor N_SF {2, 4} and OCC index {0, ..., N_SF - 1}; 0 otherwise.
  uint32_t occ_length;
  uint32_t occ_index;
  /// Slot within the frame, for modules that track a UE across receptions.
  uint32_t slot_index;
  /// System frame number.
  uint32_t sfn;
  uint32_t reserved1;
  /// OCUDU_DAPP_PUCCH_SYMBOL_* bits of each PUCCH symbol (index 0 is the PUCCH's first symbol).
  uint8_t                   symbol_flags[OCUDU_DAPP_PUCCH_MAX_SYMBOLS_V1];
  uint16_t                  reserved0;
  ocudu_dapp_pucch_entry_v1 entries[OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1];
  uint64_t                  reserved[4];
} ocudu_dapp_pucch_detector_metadata_v1;

/// Envelope a module accepts; the host skips (and falls back on) receptions outside it.
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// OCUDU_DAPP_PUCCH_PROFILE_V1.
  uint32_t profile_id;
  uint32_t max_nof_rx_ports;
  /// Bit (1 << OCUDU_DAPP_PUCCH_FORMAT_*) for every format the module serves.
  uint32_t format_mask;
  /// Largest nof_prb served (formats 2 and 3).
  uint32_t max_nof_prb;
  /// Zero in v1.
  uint32_t flags;
  uint32_t reserved0;
  uint64_t reserved[4];
} ocudu_dapp_pucch_profile_v1;

typedef struct {
  ocudu_dapp_invocation_v1 invocation;
  /// CF32 [rx_port, symbol, subcarrier], OCUDU_DAPP_LAYOUT_PUCCH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1.
  ocudu_dapp_tensor_view_v1 rx_symbols;
  /// CF32 [symbol, subcarrier], OCUDU_DAPP_LAYOUT_PUCCH_REFERENCE_SYMBOL_SUBCARRIER_CF32_V1.
  ocudu_dapp_tensor_view_v1    reference;
  ocudu_dapp_typed_metadata_v1 pucch;
} ocudu_dapp_pucch_detector_input_v1;

typedef struct {
  /// Formats 0 and 1: caller-owned writable F32 [nof_entries, OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1],
  /// OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1. Formats 2, 3 and 4: F32 [OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1],
  /// OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1.
  ocudu_dapp_tensor_view_v1 decisions;
  /// Formats 2, 3 and 4: caller-owned writable F32 [nof_codeword_bits], OCUDU_DAPP_LAYOUT_PUCCH_SOFT_BITS_F32_V1.
  /// Formats 0 and 1: all zero (struct_size 0), and the module writes nothing to it.
  ocudu_dapp_tensor_view_v1 soft_bits;
  uint64_t                  reserved[4];
} ocudu_dapp_pucch_detector_output_v1;

typedef ocudu_dapp_status_v1 (*ocudu_dapp_pucch_detector_invoke_v1)(void*,
                                                                    const ocudu_dapp_pucch_detector_input_v1*,
                                                                    ocudu_dapp_pucch_detector_output_v1*);

typedef struct {
  ocudu_dapp_worker_api_v1            worker;
  ocudu_dapp_pucch_detector_invoke_v1 invoke;
  uint64_t                            reserved[8];
} ocudu_dapp_pucch_detector_interface_v1;

#ifdef __cplusplus
}
#endif
#endif
