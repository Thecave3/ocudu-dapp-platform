// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/scheduler/slot_control/slot_time.h"
#include <cstdint>

namespace ocudu {

/// [Implementation-defined] Largest number of UE data grants per direction that a slot snapshot holds.
constexpr unsigned MAX_SLOT_SNAPSHOT_GRANTS = 64;
/// [Implementation-defined] Largest number of slices that a slot snapshot holds.
constexpr unsigned MAX_SLOT_SNAPSHOT_SLICES = 16;
/// [Implementation-defined] Largest number of UEs that a slot snapshot holds.
constexpr unsigned MAX_SLOT_SNAPSHOT_UES = 1024;
/// [Implementation-defined] Number of the most recent slot snapshots of a cell that a reader can copy.
constexpr unsigned SLOT_SNAPSHOT_HISTORY = 15;

/// UE data grant of a slot snapshot.
struct slot_snapshot_grant {
  /// Flag of \c flags: the grant carries a new transmission.
  static constexpr uint8_t flag_new_data = 1U << 0U;
  /// Flag of \c flags: the allocation is not contiguous. \c rb_start is its first RB and \c nof_rbs its RB count.
  static constexpr uint8_t flag_non_contiguous = 1U << 1U;

  uint16_t rnti;
  uint16_t ue_index;
  /// First virtual RB of the allocation.
  uint16_t rb_start;
  uint16_t nof_rbs;
  uint8_t  symbol_start;
  uint8_t  nof_symbols;
  uint8_t  mcs;
  /// Index of the MCS table in the order of TS 38.214, Tables 5.1.3.1-1 to 5.1.3.1-4 or 6.1.4.1-1 and 6.1.4.1-2.
  uint8_t mcs_table;
  uint8_t nof_layers;
  uint8_t harq_id;
  uint8_t rv;
  uint8_t nof_retxs;
  /// k1 of a PDSCH or k2 of a PUSCH. A PUSCH of a snapshot is on the air in the slot of the snapshot: the scheduler
  /// decided its grant \c k slots before that slot. The value is not an offset to add to the slot of the snapshot.
  uint8_t  k;
  uint8_t  flags;
  uint16_t reserved;
  uint32_t tbs_bytes;
};

/// Slice state of a slot snapshot.
struct slot_snapshot_slice {
  /// Value of \c sd when the S-NSSAI has no slice differentiator.
  static constexpr uint32_t no_sd = 0xffffff;

  /// PLMN identity in BCD form.
  uint32_t plmn_bcd;
  /// Slice differentiator, or \c no_sd.
  uint32_t sd;
  uint8_t  sst;
  /// Identifier of the slice in the scheduler of the cell.
  uint8_t slice_id;
  /// Scheduling priority of the slice. Values: {0, ..., 255}.
  uint8_t priority;
  uint8_t reserved;
  /// Dedicated RBs of the slice.
  uint16_t ded_rbs;
  /// Dedicated plus prioritized RBs of the slice.
  uint16_t min_rbs;
  /// Dedicated plus prioritized plus shared RBs of the slice.
  uint16_t max_rbs;
  /// RBs of the PDSCHs that the slice holds in the slot.
  uint16_t pdsch_rbs;
  /// RBs of the PUSCHs that the slice holds in the slot.
  uint16_t pusch_rbs;
  uint16_t reserved2;
};

/// Per-UE scheduler state of a slot snapshot.
struct slot_snapshot_ue {
  /// Flag of \c flags: a scheduling request is pending.
  static constexpr uint8_t flag_pending_sr = 1U << 0U;
  /// Flag of \c flags: the UE is in fallback mode.
  static constexpr uint8_t flag_fallback = 1U << 1U;
  /// Flag of \c flags: \c ph_db holds a reported power headroom.
  static constexpr uint8_t flag_ph_valid = 1U << 2U;
  /// Flag of \c flags: \c dl_mcs is valid.
  static constexpr uint8_t flag_dl_mcs_valid = 1U << 3U;
  /// Flag of \c flags: \c ul_mcs is valid.
  static constexpr uint8_t flag_ul_mcs_valid = 1U << 4U;
  /// Flag of \c flags: a downlink HARQ process waits for a retransmission.
  static constexpr uint8_t flag_dl_retx_pending = 1U << 5U;
  /// Flag of \c flags: an uplink HARQ process waits for a retransmission.
  static constexpr uint8_t flag_ul_retx_pending = 1U << 6U;

  uint16_t ue_index;
  uint16_t rnti;
  /// Bytes pending for new downlink transmissions.
  uint32_t dl_pending_bytes;
  /// Bytes pending for new uplink transmissions, from the buffer status reports.
  uint32_t ul_pending_bytes;
  /// Last reported wideband CQI.
  uint8_t wideband_cqi;
  /// Number of downlink layers in use, from the reported rank.
  uint8_t dl_nof_layers;
  uint8_t ul_nof_layers;
  uint8_t flags;
  /// MCS that the link adaptation recommends.
  uint8_t dl_mcs;
  uint8_t ul_mcs;
  uint8_t reserved[2];
  /// Last PUSCH SNR in dB.
  float pusch_snr_db;
  /// Outer-loop link adaptation offsets in dB.
  float dl_olla_db;
  float ul_olla_db;
  /// Last reported power headroom in dB.
  float ph_db;
};

/// \brief What the scheduler writes into the snapshot of a slot. Each level includes the levels below it.
///
/// The scheduler writes the highest level that a reader of the cell asked for, so that a reader of the header pays
/// for the header only.
enum class slot_snapshot_detail : uint8_t {
  /// The header: slot clock, decision time, RBs of the cell, RBs and transport blocks of the UE data grants. No list.
  summary = 0,
  /// The header, the slice list and the grant lists.
  grants = 1,
  /// The header, the slice list, the grant lists and the UE list.
  full = 2
};

/// Number of levels of \c slot_snapshot_detail.
constexpr unsigned nof_slot_snapshot_details = 3;

/// \brief State of a cell at the end of the decision of one slot.
///
/// Fixed-capacity plain data. Lists that exceed their capacity are truncated and flagged. The lists that the level of
/// the snapshot does not include are empty.
struct slot_snapshot {
  /// Flag of \c flags: the grant lists were truncated.
  static constexpr uint32_t flag_grants_truncated = 1U << 0U;
  /// Flag of \c flags: the UE list was truncated.
  static constexpr uint32_t flag_ues_truncated = 1U << 1U;

  /// Slot that the scheduler decided.
  slot_clock_reading clock;
  /// Duration of the decision in nanoseconds.
  uint32_t decision_ns;
  uint32_t flags;
  uint16_t cell_index;
  /// RBs of the downlink and uplink bandwidth of the cell.
  uint16_t cell_nof_dl_rbs;
  uint16_t cell_nof_ul_rbs;
  /// RBs of the UE data grants of the slot.
  uint16_t dl_rbs_used;
  uint16_t ul_rbs_used;
  uint16_t nof_dl_grants;
  uint16_t nof_ul_grants;
  uint16_t nof_slices;
  uint16_t nof_ues;
  /// Transport blocks of the UE data grants of the slot, and those of them that carry new data.
  uint16_t nof_dl_tbs;
  uint16_t nof_dl_new_tbs;
  uint16_t nof_ul_tbs;
  uint16_t nof_ul_new_tbs;
  /// Level of the snapshot, see \c slot_snapshot_detail.
  slot_snapshot_detail detail;
  /// Largest number of layers of a PDSCH and of a PUSCH with UE data in the slot, or zero.
  uint8_t dl_max_layers;
  uint8_t ul_max_layers;
  uint8_t reserved8;
  /// Sum over the PDSCHs and the PUSCHs with UE data of the slot of their RBs times their layers.
  uint32_t dl_layer_rbs;
  uint32_t ul_layer_rbs;

  slot_snapshot_slice slices[MAX_SLOT_SNAPSHOT_SLICES];
  slot_snapshot_grant dl_grants[MAX_SLOT_SNAPSHOT_GRANTS];
  slot_snapshot_grant ul_grants[MAX_SLOT_SNAPSHOT_GRANTS];
  slot_snapshot_ue    ues[MAX_SLOT_SNAPSHOT_UES];
};

} // namespace ocudu
