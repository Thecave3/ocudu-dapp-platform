// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam.h"
#include <cstddef>
#include <cstdint>

namespace ocudu {
namespace seams {

/// \brief Header that the registry prepends to every record.
///
/// Records are plain data with a versioned layout, see \c seam_descriptor::record_version. They never hold pointers nor
/// types of the RAN, thus a refactor of the RAN does not change them.
struct seam_record_header {
  /// Flag of \c flags: the record holds a valid SFN, slot and numerology.
  static constexpr uint8_t flag_has_slot = 1U << 0U;

  /// Monotonic time at which the record was taken, in nanoseconds.
  uint64_t monotonic_ns;
  /// Position of the record in its seam, starting at zero. It wraps at 2^32.
  uint32_t sequence;
  /// Value of the \c seam_id.
  uint16_t seam;
  /// Size of the payload that follows in bytes.
  uint16_t payload_bytes;
  /// Cell index within the DU, or \c seam_point::none.
  uint16_t cell;
  /// RNTI that the record refers to, or \c seam_point::none.
  uint16_t rnti;
  uint16_t sfn;
  uint16_t slot;
  uint8_t  numerology;
  uint8_t  flags;
  uint8_t  reserved[6];
};
static_assert(sizeof(seam_record_header) == 32, "Unexpected seam record header layout");

/// Number of buckets of the copy-time histogram of a seam.
constexpr unsigned nof_copy_time_buckets = 8;

/// \brief Upper bounds in nanoseconds of the first buckets of the copy-time histogram. The last bucket is unbounded.
constexpr uint32_t copy_time_bucket_bounds_ns[nof_copy_time_buckets - 1] = {32, 64, 128, 256, 512, 1024, 4096};

/// \brief Record of seam \c seam.stats: counters of one seam since the process started.
///
/// Counterpart of the periodic statistics report of the hook frameworks that inspired the seam catalogue.
struct seam_stats_record {
  static constexpr seam_id id = seam_id::seam_stats;

  /// Value of the \c seam_id that the counters belong to.
  uint16_t seam;
  /// Number of consumers that subscribe to the seam.
  uint16_t nof_subscribers;
  uint32_t reserved;
  /// Records offered by the call site while the seam was armed.
  uint64_t hits;
  /// Records rejected by the filter of the seam.
  uint64_t filtered;
  /// Records copied into the ring.
  uint64_t emitted;
  /// Records lost because the ring was full.
  uint64_t dropped;
  /// Number of copies whose duration was sampled.
  uint64_t copy_samples;
  /// Sum of the sampled copy durations in nanoseconds.
  uint64_t copy_sum_ns;
  /// Longest sampled copy in nanoseconds.
  uint32_t copy_max_ns;
  /// Histogram of the sampled copy durations, see \c copy_time_bucket_bounds_ns.
  uint32_t copy_hist[nof_copy_time_buckets];
};

/// \brief Record of seam \c slot.clock: the scheduler of a cell starts to decide a slot.
///
/// The slot is ahead of the slot on the air by the processing delay of the cell.
struct slot_clock_record {
  static constexpr seam_id id = seam_id::slot_clock;

  /// Number of slots that the scheduler ran or skipped for the cell before this one. It never wraps.
  uint64_t slot_count;
  /// Monotonic time at the start of the decision, in nanoseconds.
  uint64_t monotonic_ns;
  /// Wall-clock time at the start of the decision, in nanoseconds since the Unix epoch.
  uint64_t realtime_ns;
  uint16_t hyper_sfn;
  uint16_t sfn;
  uint16_t slot;
  uint8_t  numerology;
  /// Synchronisation of the wall clock of the host: bit 0 synchronised, bit 1 TAI offset known.
  uint8_t sync_flags;
  /// TAI at the start of the decision, in nanoseconds since 1970-01-01T00:00:00 TAI, or 0 unless both bits of
  /// \c sync_flags are set.
  uint64_t tai_ns;
  /// Estimated maximum error of the wall clock as the kernel states it, in microseconds, or 0.
  uint32_t max_error_us;
  /// Source of the slot boundaries: 0 the radio, 1 the wall clock of the host counted from the GPS epoch.
  uint8_t timing_source;
  uint8_t reserved[3];
};

/// \brief Record of seam \c slot.control_applied: the scheduler of a cell acted on a slot-targeted control.
///
/// The header of the record carries the cell and the slot at which the scheduler acted.
struct slot_control_applied_record {
  static constexpr seam_id id = seam_id::slot_control_applied;

  /// Identifier that the submitter gave the control.
  uint64_t request_id;
  /// Count of the slot at which the scheduler acted, as in \c slot_clock_record::slot_count.
  uint64_t slot_count;
  /// Count of the slot that the control targeted.
  uint64_t target_slot_count;
  /// Monotonic time of the start of the decision of the slot, in nanoseconds.
  uint64_t monotonic_ns;
  /// Result: 0 applied, 1 applied partially, 2 target slot missed, 3 reverted, 4 superseded, 5 discarded.
  uint8_t result;
  /// Kind of the control: 1 slice allocation, 2 quiet window, 3 sensing schedule, 4 logical channel delegation, 5 DL
  /// grant set.
  uint8_t kind;
  /// Handle of the submitter, or 0xff.
  uint8_t  client;
  uint8_t  reserved;
  uint16_t hyper_sfn;
  uint16_t reserved2;
};

/// \brief Record of seam \c ue.identity: a layer created, updated or removed the context of a UE.
///
/// The records of the DU and of the CU-CP of one UE join on the PCI and the C-RNTI. The header of the record carries
/// the C-RNTI, and the cell index for the records of the DU.
struct ue_identity_record {
  static constexpr seam_id id = seam_id::ue_identity;

  /// Values of \c source.
  static constexpr uint8_t source_du    = 0;
  static constexpr uint8_t source_cu_cp = 1;
  /// Values of \c event.
  static constexpr uint8_t event_add    = 0;
  static constexpr uint8_t event_update = 1;
  static constexpr uint8_t event_remove = 2;
  /// Bits of \c valid: the fields that the layer knows at the time of the event.
  static constexpr uint16_t valid_du_ue_index       = 1U << 0U;
  static constexpr uint16_t valid_cu_cp_ue_index    = 1U << 1U;
  static constexpr uint16_t valid_crnti             = 1U << 2U;
  static constexpr uint16_t valid_pci               = 1U << 3U;
  static constexpr uint16_t valid_plmn              = 1U << 4U;
  static constexpr uint16_t valid_nci               = 1U << 5U;
  static constexpr uint16_t valid_tac               = 1U << 6U;
  static constexpr uint16_t valid_gnb_du_id         = 1U << 7U;
  static constexpr uint16_t valid_gnb_du_ue_f1ap_id = 1U << 8U;
  static constexpr uint16_t valid_pcell_index       = 1U << 9U;
  static constexpr uint16_t valid_cu_cp_du_index    = 1U << 10U;

  uint8_t  source;
  uint8_t  event;
  uint16_t valid;
  /// UE index in the DU.
  uint32_t du_ue_index;
  /// UE index in the CU-CP.
  uint64_t cu_cp_ue_index;
  uint16_t crnti;
  uint16_t pci;
  /// Index of the primary cell within its DU.
  uint16_t pcell_index;
  /// Index of the DU within the CU-CP.
  uint16_t cu_cp_du_index;
  /// PLMN identity in BCD form.
  uint32_t plmn_bcd;
  uint32_t tac;
  /// NR cell identity, 36 bits.
  uint64_t nci;
  uint64_t gnb_du_id;
  uint32_t gnb_du_ue_f1ap_id;
  uint32_t reserved;
};

/// Value of an index or identifier that a FAPI record does not carry.
constexpr uint16_t fapi_record_none = 0xffff;

/// \brief Record of seam \c fapi.dl_tti: one PDU of a DL_TTI.request message.
///
/// The header of the record carries the sector, the slot and the RNTI of the PDU.
struct fapi_dl_tti_record {
  static constexpr seam_id id = seam_id::fapi_dl_tti;

  /// Values of \c pdu_type.
  static constexpr uint8_t pdu_pdcch  = 0;
  static constexpr uint8_t pdu_pdsch  = 1;
  static constexpr uint8_t pdu_csi_rs = 2;
  static constexpr uint8_t pdu_ssb    = 3;
  static constexpr uint8_t pdu_prs    = 4;
  /// Flag of \c flags: the frequency allocation is a bitmap. \c rb_start is its first RB, \c nof_rbs its RB count.
  static constexpr uint8_t flag_non_contiguous = 1U << 0U;

  uint8_t pdu_type;
  /// Position of the PDU in the message.
  uint8_t  pdu_index;
  uint16_t rnti;
  /// Bandwidth part of the PDU in common RBs.
  uint16_t bwp_start;
  uint16_t bwp_size;
  /// PDSCH: virtual RBs of the allocation.
  uint16_t rb_start;
  uint16_t nof_rbs;
  uint8_t  symbol_start;
  uint8_t  nof_symbols;
  /// PDSCH: number of layers and of codewords, and the parameters of the first codeword.
  uint8_t nof_layers;
  uint8_t nof_codewords;
  uint8_t mcs;
  uint8_t mcs_table;
  /// Bits per modulation symbol.
  uint8_t  modulation_bits;
  uint8_t  rv;
  uint32_t tbs_bytes;
  /// Precoding matrix index of the first PRG, or \c fapi_record_none.
  uint16_t precoding_matrix_index;
  uint16_t prg_size;
  /// PDCCH: first CCE, aggregation level and DCI payload size.
  uint8_t  cce_index;
  uint8_t  aggregation_level;
  uint16_t dci_payload_bits;
  uint8_t  flags;
  uint8_t  reserved[3];
};

/// \brief Record of seam \c fapi.ul_tti: one PDU of an UL_TTI.request message.
///
/// The header of the record carries the sector, the slot and the RNTI of the PDU.
struct fapi_ul_tti_record {
  static constexpr seam_id id = seam_id::fapi_ul_tti;

  /// Values of \c pdu_type.
  static constexpr uint8_t pdu_prach = 0;
  static constexpr uint8_t pdu_pusch = 1;
  static constexpr uint8_t pdu_pucch = 2;
  static constexpr uint8_t pdu_srs   = 3;
  /// Flags of \c flags.
  static constexpr uint8_t flag_new_data       = 1U << 0U;
  static constexpr uint8_t flag_has_pusch_data = 1U << 1U;
  static constexpr uint8_t flag_has_pusch_uci  = 1U << 2U;
  static constexpr uint8_t flag_sr             = 1U << 3U;

  uint8_t  pdu_type;
  uint8_t  pdu_index;
  uint16_t rnti;
  /// Handle that the indications of the PDU carry back.
  uint32_t handle;
  uint16_t bwp_start;
  uint16_t bwp_size;
  /// PUSCH: virtual RBs. PUCCH: physical RBs.
  uint16_t rb_start;
  uint16_t nof_rbs;
  uint8_t  symbol_start;
  uint8_t  nof_symbols;
  /// PUSCH parameters.
  uint8_t  nof_layers;
  uint8_t  mcs;
  uint8_t  mcs_table;
  uint8_t  modulation_bits;
  uint8_t  rv;
  uint8_t  harq_id;
  uint32_t tbs_bytes;
  /// PUCCH format, 0 to 4. PRACH: format as in TS 38.211, Tables 6.3.3.1-1 and 6.3.3.1-2.
  uint8_t format;
  uint8_t flags;
  /// PUCCH and PUSCH UCI: expected number of HARQ-ACK and CSI part 1 bits.
  uint16_t harq_ack_bits;
  uint16_t csi_part1_bits;
  /// PRACH: number of occasions, frequency index and range of preambles.
  uint8_t  prach_nof_occasions;
  uint8_t  prach_fd_index;
  uint8_t  prach_preamble_start;
  uint8_t  prach_nof_preambles;
  /// SRS: repetition factor (1, 2 or 4) and time-domain behaviour of the resource (0 aperiodic, 1 semi-persistent,
  /// 2 periodic), as the FAPI SRS PDU states them. Zero for the other PDU types.
  uint8_t srs_nof_repetitions;
  uint8_t srs_resource_type;
  /// SRS: periodicity and slot offset of the resource, in slots. Meaningful for a resource that is not aperiodic.
  uint16_t srs_periodicity_slots;
  uint16_t srs_slot_offset;
};

/// \brief Record of seam \c fapi.ul_dci: one PDCCH PDU of an UL_DCI.request message.
struct fapi_ul_dci_record {
  static constexpr seam_id id = seam_id::fapi_ul_dci;

  uint8_t  pdu_index;
  uint8_t  cce_index;
  uint16_t rnti;
  /// CORESET bandwidth part in common RBs.
  uint16_t bwp_start;
  uint16_t bwp_size;
  uint8_t  symbol_start;
  uint8_t  nof_symbols;
  uint8_t  aggregation_level;
  uint8_t  reserved;
  uint16_t dci_payload_bits;
  /// Precoding matrix index of the first PRG, or \c fapi_record_none.
  uint16_t precoding_matrix_index;
};

/// \brief Record of seam \c fapi.tx_data: size of one PDU of a Tx_Data.request message.
struct fapi_tx_data_record {
  static constexpr seam_id id = seam_id::fapi_tx_data;

  /// Index of the PDSCH PDU of the DL_TTI.request message that the transport block belongs to.
  uint16_t pdu_index;
  uint8_t  cw_index;
  uint8_t  reserved;
  uint32_t tb_bytes;
};

/// Bits of the \c valid field of the records of the FAPI indications.
constexpr uint8_t fapi_valid_sinr = 1U << 0U;
constexpr uint8_t fapi_valid_ta   = 1U << 1U;
constexpr uint8_t fapi_valid_rssi = 1U << 2U;
constexpr uint8_t fapi_valid_rsrp = 1U << 3U;

/// \brief Record of seam \c fapi.crc: one CRC.indication message.
struct fapi_crc_record {
  static constexpr seam_id id = seam_id::fapi_crc;

  uint32_t handle;
  uint16_t rnti;
  uint8_t  harq_id;
  uint8_t  crc_ok;
  /// Fields that the PHY reported, see \c fapi_valid_sinr and the following constants.
  uint8_t valid;
  /// RAPID of a Msg3, or 0xff.
  uint8_t  rapid;
  uint16_t reserved;
  float    sinr_db;
  /// Timing advance offset in nanoseconds.
  int32_t ta_offset_ns;
  /// Powers in dBFS.
  float rssi_dbfs;
  float rsrp_dbfs;
};

/// [Implementation-defined] Largest numbers of raw UCI bytes that a record of seam \c fapi.uci holds.
constexpr unsigned fapi_uci_max_harq_bytes      = 16;
constexpr unsigned fapi_uci_max_csi_part1_bytes = 16;
constexpr unsigned fapi_uci_max_csi_part2_bytes = 96;

/// \brief Record of seam \c fapi.uci: one UCI.indication message.
///
/// The CSI payloads are the bits as decoded, not interpreted. Bit \c i of a payload is bit <tt>7 - i % 8</tt> of byte
/// <tt>i / 8</tt>.
struct fapi_uci_record {
  static constexpr seam_id id = seam_id::fapi_uci;

  /// Values of \c pdu_type.
  static constexpr uint8_t pdu_pusch       = 0;
  static constexpr uint8_t pdu_pucch_f0_f1 = 1;
  static constexpr uint8_t pdu_pucch_f2_f4 = 2;
  /// Flags of \c flags.
  static constexpr uint8_t flag_sr_present     = 1U << 0U;
  static constexpr uint8_t flag_sr_detected    = 1U << 1U;
  static constexpr uint8_t flag_harq_present   = 1U << 2U;
  static constexpr uint8_t flag_csi1_present   = 1U << 3U;
  static constexpr uint8_t flag_csi2_present   = 1U << 4U;
  static constexpr uint8_t flag_harq_truncated = 1U << 5U;
  static constexpr uint8_t flag_csi1_truncated = 1U << 6U;
  static constexpr uint8_t flag_csi2_truncated = 1U << 7U;
  /// Values of the detection status fields: CRC pass, CRC failure, DTX, no DTX and DTX not checked, as in FAPI.
  /// PUCCH formats 0 and 1 report one value per HARQ-ACK bit in \c harq instead: 0 NACK, 1 ACK, 2 DTX.

  uint32_t handle;
  uint16_t rnti;
  uint8_t  pdu_type;
  /// PUCCH format, 0 to 4.
  uint8_t pucch_format;
  uint8_t valid;
  uint8_t flags;
  /// SR payload of PUCCH formats 2 to 4 and its size in bits.
  uint8_t sr_bits;
  uint8_t sr_nof_bits;
  float   sinr_db;
  int32_t ta_offset_ns;
  float   rssi_dbfs;
  float   rsrp_dbfs;
  uint8_t harq_status;
  uint8_t csi1_status;
  uint8_t csi2_status;
  uint8_t reserved;
  /// Numbers of bits that the PHY reported, before any truncation of the payloads below.
  uint16_t harq_nof_bits;
  uint16_t csi1_nof_bits;
  uint16_t csi2_nof_bits;
  uint16_t reserved2;
  uint8_t  harq[fapi_uci_max_harq_bytes];
  uint8_t  csi1[fapi_uci_max_csi_part1_bytes];
  uint8_t  csi2[fapi_uci_max_csi_part2_bytes];
};

/// \brief Record of seam \c fapi.srs: one SRS.indication message, without its channel matrix.
struct fapi_srs_record {
  static constexpr seam_id id = seam_id::fapi_srs;

  /// Flags of \c flags.
  static constexpr uint8_t flag_has_matrix      = 1U << 0U;
  static constexpr uint8_t flag_has_positioning = 1U << 1U;

  uint32_t handle;
  uint16_t rnti;
  uint8_t  valid;
  uint8_t  flags;
  int32_t  ta_offset_ns;
  /// Dimensions of the channel matrix that the indication carries.
  uint8_t  nof_rx_ports;
  uint8_t  nof_tx_ports;
  uint16_t reserved;
  /// Positioning report: RSRP in dBFS.
  float rsrp_dbfs;
};

/// \brief Record of seam \c fapi.rach: one detected preamble of a RACH.indication message.
struct fapi_rach_record {
  static constexpr seam_id id = seam_id::fapi_rach;

  uint32_t handle;
  uint8_t  symbol_index;
  uint8_t  slot_index;
  uint8_t  ra_index;
  uint8_t  preamble_index;
  /// Fields that the PHY reported: \c fapi_valid_ta, \c fapi_valid_rssi for the power and \c fapi_valid_sinr.
  uint8_t valid;
  uint8_t reserved[3];
  int32_t ta_offset_ns;
  /// Power of the preamble in dBFS.
  float power_dbfs;
  float snr_db;
  /// Average RSSI of the occasion in dBFS. Valid with \c fapi_valid_rsrp.
  float avg_rssi_dbfs;
};

/// \brief Record of seam \c fapi.rx_data: size of the transport block of one Rx_Data.indication message.
struct fapi_rx_data_record {
  static constexpr seam_id id = seam_id::fapi_rx_data;

  uint32_t handle;
  uint16_t rnti;
  uint8_t  harq_id;
  /// RAPID of a Msg3, or 0xff.
  uint8_t  rapid;
  uint32_t tb_bytes;
};

/// \brief Record of seam \c slice.allocation: RB limits of one slice of a cell and the RBs it holds in a slot.
///
/// The header of the record carries the cell and the slot. A slot produces one record per slice.
struct slice_allocation_record {
  static constexpr seam_id id = seam_id::slice_allocation;

  /// Value of \c sd when the S-NSSAI has no slice differentiator.
  static constexpr uint32_t no_sd = 0xffffff;

  /// PLMN identity in BCD form.
  uint32_t plmn_bcd;
  uint32_t sd;
  uint8_t  sst;
  /// Identifier of the slice in the scheduler of the cell. Slices 0 and 1 are the default SRB and DRB slices.
  uint8_t slice_id;
  uint8_t priority;
  uint8_t nof_slices;
  /// Dedicated, dedicated plus prioritized, and dedicated plus prioritized plus shared RBs.
  uint16_t ded_rbs;
  uint16_t min_rbs;
  uint16_t max_rbs;
  /// RBs of the PDSCHs and PUSCHs that the slice holds in the slot.
  uint16_t pdsch_rbs;
  uint16_t pusch_rbs;
  /// RBs of the downlink bandwidth of the cell, to convert the limits into ratios.
  uint16_t cell_nof_rbs;
};

/// [Implementation-defined] Largest number of bytes of one part of a CSI report that a record of seam \c uci.csi_raw
/// holds. The MAC handles CSI reports of at most 101 bits.
constexpr unsigned uci_csi_raw_max_part_bytes = 16;

/// \brief Record of seam \c uci.csi_raw: one CSI report of a UCI indication, as the MAC receives it.
///
/// The record exists for the reports that the PHY decoded and whose CSI report configuration the MAC knows. The
/// payloads are the bits as decoded, not interpreted. Bit \c i of a payload is bit <tt>7 - i % 8</tt> of byte
/// <tt>i / 8</tt>. The header of the record carries the cell, the slot of the UCI and the RNTI.
struct uci_csi_raw_record {
  static constexpr seam_id id = seam_id::uci_csi_raw;

  /// Values of \c channel.
  static constexpr uint8_t channel_pucch = 0;
  static constexpr uint8_t channel_pusch = 1;
  /// Flag of \c flags: the report has a second part.
  static constexpr uint8_t flag_part2_present = 1U << 0U;

  uint16_t du_ue_index;
  uint16_t rnti;
  /// \c CSI-ReportConfigId of the report, as per TS 38.331. Values: {0, ..., 47}.
  uint8_t report_cfg_id;
  uint8_t channel;
  uint8_t flags;
  uint8_t reserved;
  /// Numbers of bits of the two parts.
  uint16_t part1_nof_bits;
  uint16_t part2_nof_bits;
  uint8_t  part1[uci_csi_raw_max_part_bytes];
  uint8_t  part2[uci_csi_raw_max_part_bytes];
};

/// \brief Record of seam \c rlc.dl_buffer_state: one buffer state that a transmitting RLC entity reports to the MAC.
struct rlc_dl_buffer_state_record {
  static constexpr seam_id id = seam_id::rlc_dl_buffer_state;

  /// Flag of \c flags: \c hol_toa_monotonic_ns holds the arrival of the head-of-line packet.
  static constexpr uint8_t flag_hol_toa_valid = 1U << 0U;

  uint16_t du_ue_index;
  uint8_t  lcid;
  uint8_t  flags;
  /// Bytes pending for transmission in the RLC entity.
  uint32_t pending_bytes;
  /// Monotonic time of arrival of the oldest SDU or retransmission that is queued, in nanoseconds.
  uint64_t hol_toa_monotonic_ns;
};

/// \brief Record of seam \c sched.input: one indication that the MAC hands to the scheduler.
///
/// The fields that the kind of the indication does not use are zero. The header of the record carries the cell, the
/// RNTI when the indication states it, and the slot of reception of a PHR and of a Timing Advance Report.
struct sched_input_record {
  static constexpr seam_id id = seam_id::sched_input;

  /// Values of \c kind.
  static constexpr uint8_t kind_ul_bsr          = 0;
  static constexpr uint8_t kind_ul_phr          = 1;
  static constexpr uint8_t kind_dl_mac_ce       = 2;
  static constexpr uint8_t kind_dl_buffer_state = 3;
  static constexpr uint8_t kind_ul_ta_report    = 4;
  static constexpr uint8_t kind_crnti_ce        = 5;
  /// Flags of \c flags.
  static constexpr uint8_t flag_p_cmax_valid = 1U << 0U;
  /// The PHR has more entries than the one that the record holds, see \c nof_ph_entries.
  static constexpr uint8_t flag_ph_truncated = 1U << 1U;
  /// Value of \c rnti when the indication does not state it.
  static constexpr uint16_t no_rnti = 0xffff;
  /// Number of logical channel groups, as per TS 38.321.
  static constexpr unsigned nof_lcgs = 8;

  uint16_t du_ue_index;
  uint16_t rnti;
  uint8_t  kind;
  uint8_t  flags;
  /// UL BSR: format as per TS 38.321, Section 6.1.3.1: 0 short, 1 long, 2 short truncated, 3 long truncated.
  uint8_t bsr_format;
  /// UL BSR: bit \c i is set when the report holds the buffer size of LCG \c i.
  uint8_t lcg_bitmap;
  /// UL BSR: buffer size of each reported LCG in bytes, indexed by LCG ID.
  uint32_t lcg_buffer_bytes[nof_lcgs];
  /// PHR: type of the PH field (0 type 1, 1 type 2, 2 type 3) and serving cell of the first entry of the report.
  uint8_t ph_type;
  uint8_t serv_cell_index;
  /// PHR: number of entries of the report. The record holds the first one.
  uint8_t nof_ph_entries;
  /// DL buffer state: LCID of the bearer. DL MAC CE: LCID of the DL-SCH, as per TS 38.321, Table 6.2.1-1.
  uint8_t lcid;
  /// PHR: power headroom interval in dB, as per TS 38.133, Table 10.1.17.1-1.
  int8_t ph_db_min;
  int8_t ph_db_max;
  /// PHR: P_CMAX,f,c interval in dBm, as per TS 38.133, Table 10.1.18.1-1. Valid with \c flag_p_cmax_valid.
  int8_t p_cmax_dbm_min;
  int8_t p_cmax_dbm_max;
  /// DL buffer state: bytes pending in the RLC entity of the bearer.
  uint32_t dl_buffer_bytes;
  /// Timing Advance Report: T_TA in microseconds.
  uint32_t ul_ta_us;
};

/// \brief Record of seam \c sched.harq: one event of a HARQ process of the scheduler.
///
/// The header of the record carries the RNTI and the slot: of the PDSCH or PUSCH for a transmission, of the expected
/// HARQ-ACK or CRC for a feedback, and the slot at which the scheduler gave up for a timeout. It carries no cell: the
/// HARQ manager of a cell does not know its index.
struct sched_harq_record {
  static constexpr seam_id id = seam_id::sched_harq;

  /// Values of \c direction.
  static constexpr uint8_t direction_dl = 0;
  static constexpr uint8_t direction_ul = 1;
  /// Values of \c event.
  static constexpr uint8_t event_new_tx   = 0;
  static constexpr uint8_t event_retx     = 1;
  static constexpr uint8_t event_feedback = 2;
  static constexpr uint8_t event_timeout  = 3;
  /// Values of \c feedback. A DL process reports the HARQ-ACK and an UL process the CRC as ACK or NACK.
  static constexpr uint8_t feedback_nack = 0;
  static constexpr uint8_t feedback_ack  = 1;
  static constexpr uint8_t feedback_dtx  = 2;
  /// Timeout: no HARQ-ACK or CRC arrived for the transmission.
  static constexpr uint8_t feedback_missing = 3;
  /// Timeout: the scheduler did not retransmit in time.
  static constexpr uint8_t feedback_not_rescheduled = 4;
  /// The event is a transmission.
  static constexpr uint8_t feedback_none = 0xff;
  /// Value of \c rv for the events that are not a transmission.
  static constexpr uint8_t no_rv = 0xff;
  /// Flag of \c flags: the transport block leaves the process without having been acknowledged.
  static constexpr uint8_t flag_tb_discarded = 1U << 0U;

  uint16_t du_ue_index;
  uint16_t rnti;
  uint8_t  direction;
  uint8_t  event;
  uint8_t  harq_process_id;
  /// New data indicator of the transport block.
  uint8_t ndi;
  /// Redundancy version of the transmission, or \c no_rv.
  uint8_t rv;
  /// MCS index and MCS table (the value of the PDSCH or PUSCH MCS table enumeration) of the last transmission.
  uint8_t mcs;
  uint8_t mcs_table;
  uint8_t nof_layers;
  /// Retransmissions of the transport block so far, and the number after which it is discarded.
  uint8_t nof_retxs;
  uint8_t max_nof_harq_retxs;
  uint8_t feedback;
  uint8_t flags;
  /// Transport block size in bytes.
  uint32_t tbs_bytes;
};

/// \brief Record of seam \c ue.lifecycle: the MAC scheduler accepted a request that creates, reconfigures or removes
/// a UE, or was told that the UE applied its configuration.
///
/// The header of the record carries the index of the primary cell and the C-RNTI when the request states it.
struct ue_lifecycle_record {
  static constexpr seam_id id = seam_id::ue_lifecycle;

  /// Values of \c event.
  static constexpr uint8_t event_creation        = 0;
  static constexpr uint8_t event_reconfiguration = 1;
  static constexpr uint8_t event_config_applied  = 2;
  static constexpr uint8_t event_removal         = 3;
  /// Flags of \c flags, for a creation: the UE starts without its dedicated configuration; the UE expects a
  /// contention-free random access.
  static constexpr uint8_t flag_starts_in_fallback = 1U << 0U;
  static constexpr uint8_t flag_cfra               = 1U << 1U;
  /// Value of \c crnti when the request does not state it.
  static constexpr uint16_t no_rnti = 0xffff;

  uint16_t du_ue_index;
  uint16_t crnti;
  /// Index of the primary cell within the DU.
  uint16_t pcell_index;
  uint8_t  event;
  uint8_t  flags;
};

/// \brief Record of seam \c rrc.procedure: an RRC procedure of a UE started or completed in the CU-CP.
///
/// The header of the record carries the C-RNTI. The records join those of \c ue.identity on the CU-CP UE index, or on
/// the PCI and the C-RNTI.
struct rrc_procedure_record {
  static constexpr seam_id id = seam_id::rrc_procedure;

  /// Values of \c procedure.
  static constexpr uint8_t procedure_setup           = 0;
  static constexpr uint8_t procedure_reconfiguration = 1;
  static constexpr uint8_t procedure_reestablishment = 2;
  static constexpr uint8_t procedure_release         = 3;
  /// Values of \c event.
  static constexpr uint8_t event_started   = 0;
  static constexpr uint8_t event_completed = 1;
  /// Values of \c outcome.
  static constexpr uint8_t outcome_success = 0;
  static constexpr uint8_t outcome_failure = 1;
  /// The event is the start of a procedure.
  static constexpr uint8_t outcome_none = 0xff;

  /// UE index in the CU-CP.
  uint64_t cu_cp_ue_index;
  /// Completed: time since the start of the procedure in microseconds.
  uint32_t duration_us;
  uint16_t crnti;
  uint16_t pci;
  uint8_t  procedure;
  uint8_t  event;
  uint8_t  outcome;
  uint8_t  reserved[5];
};

/// \brief Record of seam \c ngap.procedure: an NGAP procedure of a UE started or completed in the CU-CP.
///
/// The records join those of \c ue.identity and \c rrc.procedure on the CU-CP UE index.
struct ngap_procedure_record {
  static constexpr seam_id id = seam_id::ngap_procedure;

  /// Values of \c procedure, the elementary procedures of TS 38.413.
  static constexpr uint8_t procedure_initial_context_setup        = 0;
  static constexpr uint8_t procedure_ue_context_release           = 1;
  static constexpr uint8_t procedure_pdu_session_resource_setup   = 2;
  static constexpr uint8_t procedure_pdu_session_resource_modify  = 3;
  static constexpr uint8_t procedure_pdu_session_resource_release = 4;
  /// Values of \c event.
  static constexpr uint8_t event_started   = 0;
  static constexpr uint8_t event_completed = 1;
  /// Values of \c outcome.
  static constexpr uint8_t outcome_success = 0;
  static constexpr uint8_t outcome_failure = 1;
  /// The event is the start of a procedure.
  static constexpr uint8_t outcome_none = 0xff;

  /// UE index in the CU-CP.
  uint64_t cu_cp_ue_index;
  /// AMF UE NGAP ID and RAN UE NGAP ID, as per TS 38.413.
  uint64_t amf_ue_ngap_id;
  uint32_t ran_ue_ngap_id;
  /// Completed: time since the start of the procedure in microseconds.
  uint32_t duration_us;
  uint8_t  procedure;
  uint8_t  event;
  uint8_t  outcome;
  uint8_t  reserved[5];
};

/// \brief Record of seam \c e1ap.bearer: an E1AP bearer context procedure started or completed in the CU-CP.
///
/// The records join those of \c ue.identity, \c rrc.procedure and \c ngap.procedure on the CU-CP UE index.
struct e1ap_bearer_record {
  static constexpr seam_id id = seam_id::e1ap_bearer;

  /// Values of \c procedure, the bearer context procedures of TS 37.483.
  static constexpr uint8_t procedure_bearer_context_setup        = 0;
  static constexpr uint8_t procedure_bearer_context_modification = 1;
  static constexpr uint8_t procedure_bearer_context_release      = 2;
  /// Values of \c event.
  static constexpr uint8_t event_started   = 0;
  static constexpr uint8_t event_completed = 1;
  /// Values of \c outcome.
  static constexpr uint8_t outcome_success = 0;
  static constexpr uint8_t outcome_failure = 1;
  /// The event is the start of a procedure.
  static constexpr uint8_t outcome_none = 0xff;
  /// Flag of \c flags: the CU-UP had assigned its identifier when the procedure started.
  static constexpr uint8_t flag_cu_up_ue_e1ap_id_valid = 1U << 0U;

  /// UE index in the CU-CP.
  uint64_t cu_cp_ue_index;
  /// gNB-CU-CP UE E1AP ID and gNB-CU-UP UE E1AP ID, as per TS 37.483.
  uint32_t gnb_cu_cp_ue_e1ap_id;
  uint32_t gnb_cu_up_ue_e1ap_id;
  /// Completed: time since the start of the procedure in microseconds.
  uint32_t duration_us;
  uint8_t  procedure;
  uint8_t  event;
  uint8_t  outcome;
  uint8_t  flags;
};

/// \brief Record of seam \c msg.copy: a copy of one message that the CU-CP sent or received, as encoded on the wire.
///
/// The record has a fixed part followed by the octets of the message. It holds at most \c max_message_bytes of them:
/// a longer message is truncated, flagged, and its length is kept. The header of the record carries the C-RNTI when
/// the layer knows it. The UE identifiers that the message or the layer state are in the fixed part and join the
/// records of \c ue.identity, \c rrc.procedure, \c ngap.procedure and \c e1ap.bearer.
struct msg_copy_record {
  static constexpr seam_id id = seam_id::msg_copy;

  /// Values of \c interface.
  static constexpr uint8_t interface_rrc  = 0;
  static constexpr uint8_t interface_f1ap = 1;
  static constexpr uint8_t interface_ngap = 2;
  static constexpr uint8_t interface_e1ap = 3;
  static constexpr uint8_t interface_xnap = 4;
  /// Values of \c direction, as seen from the node that hosts the hook.
  static constexpr uint8_t direction_incoming = 0;
  static constexpr uint8_t direction_outgoing = 1;
  /// Values of \c message_type for the application protocols: the type of the PDU.
  static constexpr uint8_t message_initiating   = 0;
  static constexpr uint8_t message_successful   = 1;
  static constexpr uint8_t message_unsuccessful = 2;
  /// Values of \c message_type for RRC: the logical channel of the message, numbered as RRCclass-NR of
  /// O-RAN.WG3.E2SM.
  static constexpr uint8_t rrc_bcch_bch    = 0;
  static constexpr uint8_t rrc_bcch_dl_sch = 1;
  static constexpr uint8_t rrc_dl_ccch     = 2;
  static constexpr uint8_t rrc_dl_dcch     = 3;
  static constexpr uint8_t rrc_pcch        = 4;
  static constexpr uint8_t rrc_ul_ccch     = 5;
  static constexpr uint8_t rrc_ul_ccch1    = 6;
  static constexpr uint8_t rrc_ul_dcch     = 7;
  /// Value of \c procedure_code for an RRC message of an extension of its class.
  static constexpr uint16_t rrc_message_extension = 0xffff;
  /// Flag of \c flags: the record holds the first \c copied_bytes octets of a longer message.
  static constexpr uint8_t flag_truncated = 1U << 0U;
  /// Bits of \c valid: the identifiers that the message or the layer state.
  static constexpr uint16_t valid_cu_cp_ue_index       = 1U << 0U;
  static constexpr uint16_t valid_crnti                = 1U << 1U;
  static constexpr uint16_t valid_gnb_cu_ue_f1ap_id    = 1U << 2U;
  static constexpr uint16_t valid_gnb_du_ue_f1ap_id    = 1U << 3U;
  static constexpr uint16_t valid_amf_ue_ngap_id       = 1U << 4U;
  static constexpr uint16_t valid_ran_ue_ngap_id       = 1U << 5U;
  static constexpr uint16_t valid_gnb_cu_cp_ue_e1ap_id = 1U << 6U;
  static constexpr uint16_t valid_gnb_cu_up_ue_e1ap_id = 1U << 7U;
  static constexpr uint16_t valid_srb                  = 1U << 8U;
  /// Size of the fixed part.
  static constexpr size_t fixed_bytes = 64;
  /// [Implementation-defined] Largest number of octets of a message that a record holds.
  static constexpr size_t max_message_bytes = max_variable_record_payload_bytes - fixed_bytes;

  uint8_t interface;
  uint8_t direction;
  /// Type of the PDU of an application protocol, or logical channel of an RRC message.
  uint8_t message_type;
  uint8_t flags;
  /// Procedure code of an application protocol message, or position of an RRC message in the CHOICE of its class
  /// counted from zero, as per O-RAN.WG3.E2SM, RRC-MessageID.
  uint16_t procedure_code;
  uint16_t valid;
  uint16_t crnti;
  uint16_t reserved0;
  /// SRB of an RRC message.
  uint8_t srb;
  uint8_t reserved1[3];
  /// Length of the message in octets.
  uint32_t message_bytes;
  /// Octets of the message in \c message.
  uint32_t copied_bytes;
  /// UE index in the CU-CP.
  uint64_t cu_cp_ue_index;
  /// gNB-CU UE F1AP ID and gNB-DU UE F1AP ID, as per TS 38.473.
  uint32_t gnb_cu_ue_f1ap_id;
  uint32_t gnb_du_ue_f1ap_id;
  /// AMF UE NGAP ID and RAN UE NGAP ID, as per TS 38.413.
  uint64_t amf_ue_ngap_id;
  uint32_t ran_ue_ngap_id;
  /// gNB-CU-CP UE E1AP ID, as per TS 37.483.
  uint32_t gnb_cu_cp_ue_e1ap_id;
  /// gNB-CU-UP UE E1AP ID, as per TS 37.483.
  uint32_t gnb_cu_up_ue_e1ap_id;
  uint32_t reserved2;
  uint8_t  message[max_message_bytes];
};
static_assert(offsetof(msg_copy_record, message) == msg_copy_record::fixed_bytes, "Unexpected message copy layout");
static_assert(sizeof(msg_copy_record) == max_variable_record_payload_bytes, "Unexpected message copy size");

/// \brief Copies a message copy into the ring of seam \c msg.copy: the fixed part and the octets of the message.
///
/// Call it behind \c OCUDU_SEAM or \c armed().
inline void emit(const msg_copy_record& record, const seam_point& where = {}) noexcept
{
  const size_t copied = record.copied_bytes < msg_copy_record::max_message_bytes ? record.copied_bytes
                                                                                 : msg_copy_record::max_message_bytes;
  detail::push(msg_copy_record::id, where, &record, msg_copy_record::fixed_bytes + copied);
}

/// \brief [Implementation-defined] Length in milliseconds of the window of the summary seams \c pdcp.dl, \c pdcp.ul,
/// \c rlc.dl and \c rlc.ul.
///
/// A summary record covers the events of one entity during one window. The window opens at the first event after the
/// previous record and a timer of the entity closes it, thus an idle entity emits nothing.
constexpr unsigned l2_summary_window_ms = 10;

/// [Implementation-defined] Number of buckets of the delay histograms of the PDCP and RLC summary records.
constexpr unsigned nof_l2_delay_buckets = 8;

/// \brief [Implementation-defined] Upper bounds in microseconds of the first buckets of the delay histograms of the
/// PDCP and RLC summary records. The last bucket is unbounded.
constexpr uint32_t l2_delay_bucket_bounds_us[nof_l2_delay_buckets - 1] = {100, 250, 500, 1000, 2000, 5000, 10000};

/// Values of the \c rb_type field of the PDCP and RLC records.
constexpr uint8_t l2_rb_srb = 0;
constexpr uint8_t l2_rb_drb = 1;

/// Values of the \c mode field of the PDCP and RLC records: the RLC mode of the bearer.
constexpr uint8_t l2_mode_tm = 0;
constexpr uint8_t l2_mode_um = 1;
constexpr uint8_t l2_mode_am = 2;

/// \brief Record of seam \c pdcp.dl: what a transmitting PDCP entity of the CU-UP did during one window.
///
/// The delay of an SDU is the time from its arrival from the upper layer to the submission of its first PDU to the
/// lower layer (TS 28.552, 5.1.3.3.1). The TX window state is that at the end of the window: it holds the SDUs that the
/// lower layers have not yet reported as transmitted (RLC UM) or delivered (RLC AM), and the discard timer of its
/// oldest SDU is the first to expire.
struct pdcp_dl_record {
  static constexpr seam_id id = seam_id::pdcp_dl;

  /// Flag of \c flags: \c hol_toa_ns holds the arrival of the oldest SDU of the TX window.
  static constexpr uint8_t flag_hol_valid = 1U << 0U;
  /// Flag of \c flags: the entity was re-established during the window.
  static constexpr uint8_t flag_reestablished = 1U << 1U;
  /// Flag of \c flags: last record of the entity, which stopped.
  static constexpr uint8_t flag_stopped = 1U << 2U;
  /// Value of \c discard_timer_ms when the discard timer is not configured or infinite.
  static constexpr uint16_t no_discard_timer = 0xffff;

  /// UE index in the CU-UP for a DRB, in the CU-CP for an SRB.
  uint32_t ue_index;
  /// DRB or SRB identifier, see \c rb_type.
  uint8_t rb_id;
  uint8_t rb_type;
  /// RLC mode of the bearer.
  uint8_t mode;
  uint8_t flags;
  /// Duration of the window in microseconds.
  uint32_t window_us;
  /// Discard timer of the bearer in milliseconds, or \c no_discard_timer.
  uint16_t discard_timer_ms;
  uint16_t reserved;
  /// SDUs received from the upper layer, and their bytes.
  uint32_t nof_sdus;
  /// SDUs dropped before any part of them reached the lower layer: entity stopped, SDU too large, buffer full,
  /// desired buffer size or TX window exceeded, maximum COUNT reached, no resource for the PDU.
  uint32_t nof_dropped_sdus;
  uint64_t sdu_bytes;
  /// Data PDUs submitted to the lower layer for the first time and again (data recovery, re-establishment).
  uint32_t nof_pdus;
  uint32_t nof_retx_pdus;
  /// Bytes of all data PDUs submitted to the lower layer.
  uint64_t pdu_bytes;
  /// Control PDUs (status reports) submitted to the lower layer.
  uint32_t nof_control_pdus;
  /// SDUs discarded on expiry of their discard timer or on a status report, and their bytes.
  uint32_t nof_discarded_sdus;
  uint64_t discarded_bytes;
  /// Longest and summed delay of the SDUs of \c nof_pdus.
  uint32_t delay_max_us;
  uint32_t reserved2;
  uint64_t delay_sum_ns;
  /// Histogram of the delays of \c nof_pdus, see \c l2_delay_bucket_bounds_us.
  uint32_t delay_hist[nof_l2_delay_buckets];
  /// SDUs and SDU bytes in the TX window at the end of the window.
  uint32_t buffer_sdus;
  uint32_t buffer_bytes;
  /// Monotonic time of arrival of the oldest SDU of the TX window, in nanoseconds.
  uint64_t hol_toa_ns;
};

/// \brief Record of seam \c pdcp.ul: what a receiving PDCP entity of the CU-UP did during one window.
///
/// The delay of an SDU is the time from the arrival of its PDU from the lower layer to its delivery to the upper layer,
/// which includes the reordering.
struct pdcp_ul_record {
  static constexpr seam_id id = seam_id::pdcp_ul;

  /// Flag of \c flags: the entity was re-established during the window.
  static constexpr uint8_t flag_reestablished = 1U << 1U;
  /// Flag of \c flags: last record of the entity, which stopped.
  static constexpr uint8_t flag_stopped = 1U << 2U;

  /// UE index in the CU-UP for a DRB, in the CU-CP for an SRB.
  uint32_t ue_index;
  uint8_t  rb_id;
  uint8_t  rb_type;
  uint8_t  mode;
  uint8_t  flags;
  /// Duration of the window in microseconds.
  uint32_t window_us;
  /// Data PDUs received from the lower layer, control PDUs received, and the bytes of all PDUs.
  uint32_t nof_pdus;
  uint32_t nof_control_pdus;
  uint32_t reserved;
  uint64_t pdu_bytes;
  /// SDUs delivered to the upper layer, and their bytes.
  uint32_t nof_sdus;
  /// PDUs dropped: entity stopped, PDU too large, buffer full, duplicate, outside the window, header or decompression
  /// failure, no resource.
  uint32_t nof_dropped_pdus;
  uint64_t sdu_bytes;
  /// PDUs that failed the integrity check or the deciphering.
  uint32_t nof_integrity_failures;
  /// COUNTs that the expiry of t-Reordering skipped without having received them.
  uint32_t nof_lost_pdus;
  /// Expiries of t-Reordering.
  uint32_t nof_reordering_timeouts;
  /// Longest delay of the SDUs of \c nof_sdus.
  uint32_t delay_max_us;
  /// Summed delay of the SDUs of \c nof_sdus.
  uint64_t delay_sum_ns;
  /// Histogram of the delays of \c nof_sdus, see \c l2_delay_bucket_bounds_us.
  uint32_t delay_hist[nof_l2_delay_buckets];
};

/// \brief Record of seam \c rlc.dl: what a transmitting RLC entity of the DU did during one window.
///
/// The entity has two sides that run on different threads, thus each side emits its own records: the upper side
/// (\c part_upper) receives the SDUs from the F1-U and the discards of the PDCP; the lower side (\c part_lower) builds
/// the PDUs for the MAC and handles the status reports. The fields of the other side are zero. The delay of an SDU is
/// the time from its arrival to the transmission of its last byte to the MAC (TS 28.552, 5.1.3.3.3).
struct rlc_dl_record {
  static constexpr seam_id id = seam_id::rlc_dl;

  /// Values of \c part.
  static constexpr uint8_t part_upper = 0;
  static constexpr uint8_t part_lower = 1;
  /// Flag of \c flags: last record of the side, whose entity stopped.
  static constexpr uint8_t flag_stopped = 1U << 2U;

  uint16_t du_ue_index;
  uint8_t  rb_id;
  uint8_t  rb_type;
  uint8_t  mode;
  uint8_t  part;
  uint8_t  flags;
  uint8_t  reserved;
  /// Duration of the window in microseconds.
  uint32_t window_us;
  /// Upper side: SDUs received, SDUs dropped because the SDU queue was full, and the bytes of the received SDUs.
  uint32_t nof_sdus;
  uint32_t nof_dropped_sdus;
  uint32_t reserved2;
  uint64_t sdu_bytes;
  /// Upper side: SDUs discarded on request of the PDCP, and requests that found no SDU to discard.
  uint32_t nof_discarded_sdus;
  uint32_t nof_discard_failures;
  /// Lower side: PDUs of new data, retransmitted PDUs, and their bytes.
  uint32_t nof_pdus;
  uint32_t nof_retx_pdus;
  uint64_t pdu_bytes;
  uint64_t retx_bytes;
  /// Lower side: status PDUs sent (AM), status PDUs received (AM), SDUs whose last byte was sent, and AM PDUs that
  /// reached the maximum number of retransmissions.
  uint32_t nof_status_tx;
  uint32_t nof_status_rx;
  uint32_t nof_sdus_sent;
  uint32_t nof_max_retx;
  /// Lower side: longest and summed delay of the SDUs of \c nof_sdus_sent.
  uint32_t delay_max_us;
  uint32_t reserved3;
  uint64_t delay_sum_ns;
  /// Lower side: histogram of the delays of \c nof_sdus_sent, see \c l2_delay_bucket_bounds_us.
  uint32_t delay_hist[nof_l2_delay_buckets];
};

/// \brief Record of seam \c rlc.ul: what a receiving RLC entity of the DU did during one window.
///
/// The delay of an SDU is the time from the reception of its first byte to its delivery to the upper layer.
struct rlc_ul_record {
  static constexpr seam_id id = seam_id::rlc_ul;

  /// Flag of \c flags: last record of the entity, which stopped.
  static constexpr uint8_t flag_stopped = 1U << 2U;

  uint16_t du_ue_index;
  uint8_t  rb_id;
  uint8_t  rb_type;
  uint8_t  mode;
  uint8_t  flags;
  uint16_t reserved;
  /// Duration of the window in microseconds.
  uint32_t window_us;
  /// Data PDUs and control PDUs received, and the bytes of all PDUs.
  uint32_t nof_pdus;
  uint32_t nof_control_pdus;
  uint32_t reserved2;
  uint64_t pdu_bytes;
  /// SDUs delivered to the upper layer, and their bytes.
  uint32_t nof_sdus;
  /// PDUs or SDUs lost: duplicates, outside the window, or SDUs abandoned by the reassembly.
  uint32_t nof_lost_pdus;
  uint64_t sdu_bytes;
  /// PDUs that could not be decoded.
  uint32_t nof_malformed_pdus;
  /// Longest delay of the SDUs of \c nof_sdus.
  uint32_t delay_max_us;
  /// Summed delay of the SDUs of \c nof_sdus.
  uint64_t delay_sum_ns;
  /// Histogram of the delays of \c nof_sdus, see \c l2_delay_bucket_bounds_us.
  uint32_t delay_hist[nof_l2_delay_buckets];
};

/// \brief Record of seam \c pdcp.event: one event of a PDCP entity of the CU-UP.
///
/// The seam is opt-in: it costs one record per SDU and per PDU while it is armed. A burst of discards, which one
/// expiry of the discard timer or one status report makes, is one record.
struct pdcp_event_record {
  static constexpr seam_id id = seam_id::pdcp_event;

  /// Values of \c direction.
  static constexpr uint8_t direction_dl = 0;
  static constexpr uint8_t direction_ul = 1;
  /// Values of \c event for the transmitting entity.
  static constexpr uint8_t event_sdu            = 0;
  static constexpr uint8_t event_pdu_tx         = 1;
  static constexpr uint8_t event_pdu_retx       = 2;
  static constexpr uint8_t event_control_pdu_tx = 3;
  static constexpr uint8_t event_tx_notified    = 4;
  static constexpr uint8_t event_delivered      = 5;
  static constexpr uint8_t event_discard        = 6;
  static constexpr uint8_t event_sdu_dropped    = 7;
  /// Value of \c event for both entities.
  static constexpr uint8_t event_reestablished = 8;
  /// Values of \c event for the receiving entity.
  static constexpr uint8_t event_pdu_rx             = 16;
  static constexpr uint8_t event_control_pdu_rx     = 17;
  static constexpr uint8_t event_sdu_delivered      = 18;
  static constexpr uint8_t event_pdu_dropped        = 19;
  static constexpr uint8_t event_integrity_failed   = 20;
  static constexpr uint8_t event_reordering_timeout = 21;
  /// Values of \c value for \c event_sdu_dropped and \c event_pdu_dropped.
  static constexpr uint32_t drop_other         = 0;
  static constexpr uint32_t drop_stopped       = 1;
  static constexpr uint32_t drop_too_large     = 2;
  static constexpr uint32_t drop_buffer_full   = 3;
  static constexpr uint32_t drop_window_full   = 4;
  static constexpr uint32_t drop_max_count     = 5;
  static constexpr uint32_t drop_queue_full    = 6;
  static constexpr uint32_t drop_duplicate     = 7;
  static constexpr uint32_t drop_out_of_window = 8;

  /// UE index in the CU-UP for a DRB, in the CU-CP for an SRB.
  uint32_t ue_index;
  uint8_t  rb_id;
  uint8_t  rb_type;
  uint8_t  direction;
  uint8_t  event;
  /// COUNT of the SDU or PDU; for a notification, the notified SN; for a discard, the COUNT of the first SDU; for a
  /// t-Reordering expiry, RX_DELIV after it.
  uint32_t count;
  /// Bytes of the SDU or PDU; for a discard, of all the discarded SDUs.
  uint32_t bytes;
  /// Transmission: delay of the SDU; delivery: delay of the SDU; discard: age of the oldest discarded SDU. In
  /// microseconds.
  uint32_t delay_us;
  /// Discard: number of discarded SDUs. Drop: reason. t-Reordering expiry: COUNTs skipped without reception.
  uint32_t value;
};

/// \brief Record of seam \c rlc.event: one event of an RLC entity of the DU.
///
/// The seam is opt-in: it costs one record per SDU and per PDU while it is armed. A discard request of the PDCP,
/// which names a block of SDUs, is one record.
struct rlc_event_record {
  static constexpr seam_id id = seam_id::rlc_event;

  /// Values of \c direction.
  static constexpr uint8_t direction_dl = 0;
  static constexpr uint8_t direction_ul = 1;
  /// Values of \c event for the transmitting entity.
  static constexpr uint8_t event_sdu         = 0;
  static constexpr uint8_t event_sdu_dropped = 1;
  static constexpr uint8_t event_discard     = 2;
  static constexpr uint8_t event_pdu_tx      = 3;
  static constexpr uint8_t event_pdu_retx    = 4;
  static constexpr uint8_t event_sdu_sent    = 5;
  static constexpr uint8_t event_status_rx   = 6;
  static constexpr uint8_t event_max_retx    = 7;
  static constexpr uint8_t event_delivered   = 8;
  /// Values of \c event for the receiving entity.
  static constexpr uint8_t event_pdu_rx        = 16;
  static constexpr uint8_t event_sdu_delivered = 17;
  static constexpr uint8_t event_pdu_lost      = 18;
  static constexpr uint8_t event_malformed     = 19;
  /// Flags of \c flags for \c event_pdu_tx and \c event_pdu_retx: the PDU holds the first or the last byte of an SDU.
  static constexpr uint8_t flag_first_segment = 1U << 0U;
  static constexpr uint8_t flag_last_segment  = 1U << 1U;

  uint16_t du_ue_index;
  uint8_t  rb_id;
  uint8_t  rb_type;
  uint8_t  direction;
  uint8_t  event;
  uint8_t  mode;
  uint8_t  flags;
  /// RLC SN of the PDU or SDU; PDCP SN for an SDU arrival, a discard or a delivery notification; ACK_SN of a status
  /// report.
  uint32_t sn;
  /// Bytes of the SDU or PDU.
  uint32_t bytes;
  /// Delay of the SDU in microseconds, for \c event_sdu_sent and \c event_sdu_delivered.
  uint32_t delay_us;
  /// Discard: SDUs discarded. Status: NACKs. Retransmission: retransmissions of the SDU so far.
  uint32_t value;
};

/// \brief Record of seam \c bearer.identity: a DRB was set up, moved to another F1-U tunnel or removed, in the CU-UP
/// or in the DU.
///
/// The F1-U UL GTP-TEID, which the CU-UP allocates and the DU uses, joins the records of the two sides: it joins the
/// records of \c pdcp.dl and \c pdcp.ul, keyed by the CU-UP UE index and the DRB, with those of the DU, keyed by the DU
/// UE index and the LCID.
struct bearer_identity_record {
  static constexpr seam_id id = seam_id::bearer_identity;

  /// Values of \c source.
  static constexpr uint8_t source_cu_up = 0;
  static constexpr uint8_t source_du    = 1;
  /// Values of \c event.
  static constexpr uint8_t event_setup        = 0;
  static constexpr uint8_t event_tunnel_moved = 1;
  static constexpr uint8_t event_removal      = 2;
  /// Value of \c lcid in the records of the CU-UP, and of \c f1u_dl_teid when the side does not know it.
  static constexpr uint8_t  no_lcid = 0xff;
  static constexpr uint32_t no_teid = 0;
  /// Value of \c sd when the S-NSSAI has no SD.
  static constexpr uint32_t no_sd = 0xffffff;

  uint8_t source;
  uint8_t event;
  uint8_t drb_id;
  uint8_t lcid;
  /// UE index in the CU-UP or in the DU, see \c source.
  uint32_t ue_index;
  /// F1-U UL and DL GTP-TEIDs of the DRB.
  uint32_t f1u_ul_teid;
  uint32_t f1u_dl_teid;
  /// 5QI of the DRB.
  uint16_t five_qi;
  /// SST of the S-NSSAI of the DRB.
  uint8_t sst;
  uint8_t reserved;
  /// SD of the S-NSSAI of the DRB, or \c no_sd.
  uint32_t sd;
};

/// \brief Record of seam \c srs.raw: the resource elements of one SRS reception.
///
/// The resource elements do not travel in the ring: they are in a slot of the bulk area of the seam
/// (\c seam_bulk_area), which the record names. The slot holds \c nof_rx_ports x \c nof_symbols x
/// (\c nof_prbs x 12) complex values in BF16 (\c cbf16_t: the real part in the first 16-bit word, both in host byte
/// order), ordered by receive port, then SRS symbol, then subcarrier, from the first subcarrier of PRB
/// \c start_prb. A consumer opens the slot, reads it and closes it; a slot that is not opened within the lease of the
/// area goes back to the producer. The header of the record carries the cell (sector) and the RNTI of the SRS and the
/// slot of its reception.
struct srs_raw_record {
  static constexpr seam_id id = seam_id::srs_raw;

  /// Flag of \c flags: more than 255 PRBs are sounded, so the copy covers every PRB of the carrier from PRB 0.
  static constexpr uint8_t flag_whole_carrier = 1U << 0U;
  /// Flag of \c flags: the grid of the copy is a CUDA-visible grid, read through its host path.
  static constexpr uint8_t flag_cuda_visible_grid = 1U << 1U;

  /// Slot of the bulk area that holds the resource elements, and its generation.
  uint32_t bulk_slot;
  uint32_t bulk_generation;
  /// Octets of the resource elements in the slot.
  uint32_t bulk_bytes;
  /// Time the PHY took to copy the resource elements, in nanoseconds.
  uint32_t copy_ns;
  /// First PRB of the copy, counted from the first subcarrier of the resource grid, and number of PRBs.
  uint16_t start_prb;
  uint16_t nof_prbs;
  /// Number of PRBs of the resource grid.
  uint16_t grid_prbs;
  /// SRS sequence identifier, \f$n_{ID}^{SRS}\f$.
  uint16_t sequence_id;
  /// First OFDM symbol of the SRS, \f$l_0\f$, and number of SRS symbols (1, 2 or 4).
  uint8_t start_symbol;
  uint8_t nof_symbols;
  /// Number of receive ports of the copy, and number of transmit ports of the SRS resource.
  uint8_t nof_rx_ports;
  uint8_t nof_tx_ports;
  /// Transmission comb \f$K_{TC}\f$, comb offset and cyclic shift of the SRS resource.
  uint8_t comb_size;
  uint8_t comb_offset;
  uint8_t cyclic_shift;
  /// \f$C_{SRS}\f$ and \f$B_{SRS}\f$ of the SRS resource.
  uint8_t configuration_index;
  uint8_t bandwidth_index;
  /// \f$n_{RRC}\f$ of the SRS resource.
  uint8_t freq_position;
  /// \f$n_{shift}\f$ of the SRS resource.
  uint16_t freq_shift;
  /// First subcarrier of the SRS sequence of transmit port 0, \f$k_0^{(p_0)}\f$, within the resource grid.
  uint16_t initial_subcarrier;
  uint8_t  flags;
  uint8_t  reserved;
  /// Ports of the resource grid that the copy holds, in the order of the copy. Only the first \c nof_rx_ports apply.
  uint8_t rx_ports[8];
};

/// Largest number of receive ports of an SRS copy.
constexpr unsigned srs_raw_max_rx_ports = 8;
/// Largest number of SRS symbols of an SRS copy, as per TS 38.331, Section 6.3.2, \c nrofSymbols of \c SRS-Resource.
constexpr unsigned srs_raw_max_symbols = 4;
/// Largest number of PRBs of an SRS copy: every PRB of the largest carrier, as per TS 38.101-1, Table 5.3.2-1.
constexpr unsigned srs_raw_max_prbs = 275;
/// Octets of the copy of one SRS reception of the largest size: receive ports, symbols and 12 subcarriers of 4 octets
/// per PRB.
constexpr size_t srs_raw_max_bytes =
    static_cast<size_t>(srs_raw_max_rx_ports) * srs_raw_max_symbols * srs_raw_max_prbs * 12 * 4;
/// [Implementation-defined] Number of slots of the bulk area of seam \c srs.raw: the SRS receptions that can wait for
/// the consumer at once.
constexpr unsigned srs_raw_bulk_slots = 32;

} // namespace seams
} // namespace ocudu
