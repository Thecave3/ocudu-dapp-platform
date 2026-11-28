// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/scheduler/slot_control/slot_time.h"
#include <cstdint>

namespace ocudu {

/// [Implementation-defined] Largest number of UEs that a lower layers snapshot holds.
constexpr unsigned MAX_SLOT_LOWER_LAYERS_UES = 1024;
/// [Implementation-defined] Largest number of logical channels, of all UEs, that a lower layers snapshot holds.
constexpr unsigned MAX_SLOT_LOWER_LAYERS_LCS = 4096;
/// [Implementation-defined] Number of the most recent lower layers snapshots of a cell that a reader can copy.
constexpr unsigned SLOT_LOWER_LAYERS_HISTORY = 3;

/// Downlink logical channel of a lower layers snapshot.
struct slot_lower_layers_lc {
  /// Flag of \c flags: \c hol_age_slots holds the age of the head-of-line packet.
  static constexpr uint8_t flag_hol_age_valid = 1U << 0U;
  /// Flag of \c flags: the logical channel has a QoS configuration and \c pdb_ms holds its packet delay budget.
  static constexpr uint8_t flag_pdb_valid = 1U << 1U;

  uint8_t lcid;
  uint8_t flags;
  /// Packet delay budget of the 5QI of the logical channel in milliseconds.
  uint16_t pdb_ms;
  /// Bytes that the scheduler holds as pending for new transmissions, with its estimate of the MAC subheaders.
  uint32_t pending_bytes;
  /// Slots between the arrival of the head-of-line packet that the scheduler was told of and the slot of the snapshot.
  uint32_t hol_age_slots;
};

/// UE of a lower layers snapshot.
struct slot_lower_layers_ue {
  uint16_t ue_index;
  uint16_t rnti;
  /// Position of the first logical channel of the UE in the list of logical channels, and their number.
  uint16_t first_lc;
  uint16_t nof_lcs;
  /// \brief Numbers of HARQ-ACK reports of the downlink transport blocks of the UE in this cell since the UE was
  /// created: positive, negative, and not detected.
  ///
  /// The scheduler transmits one codeword per PDSCH, thus the counters are those of the first codeword. They wrap.
  uint32_t dl_harq_acks;
  uint32_t dl_harq_nacks;
  uint32_t dl_harq_dtxs;
};

/// \brief Buffers and HARQ feedback counters of the UEs of a cell at the end of the decision of one slot.
///
/// Fixed-capacity plain data. Lists that exceed their capacity are truncated and flagged.
struct slot_lower_layers_snapshot {
  /// Flag of \c flags: the UE list was truncated.
  static constexpr uint32_t flag_ues_truncated = 1U << 0U;
  /// Flag of \c flags: the list of logical channels was truncated. The UEs after the truncation have none.
  static constexpr uint32_t flag_lcs_truncated = 1U << 1U;

  /// Slot that the scheduler decided.
  slot_clock_reading clock;
  uint32_t           flags;
  uint16_t           cell_index;
  uint16_t           nof_ues;
  uint16_t           nof_lcs;
  uint16_t           reserved[3];

  slot_lower_layers_ue ues[MAX_SLOT_LOWER_LAYERS_UES];
  slot_lower_layers_lc lcs[MAX_SLOT_LOWER_LAYERS_LCS];
};

} // namespace ocudu
