// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/scheduler/slot_control/slot_time.h"
#include <cstdint>

namespace ocudu {

/// Reason for which delegated DL logical channels returned to the scheduler of the DU without an actuation that
/// releases them.
enum class slot_delegation_end_reason : uint8_t {
  /// The validity of the actuation that delegated the channels expired.
  validity_expired = 1,
  /// The external scheduler granted nothing for the UE during the watchdog time of its delegation.
  watchdog = 2,
  /// A reconfiguration of the UE removed the channels.
  reconfigured = 3,
  /// The UE was removed.
  ue_removed = 4
};

/// Delegated DL logical channels of a UE that returned to the scheduler of the DU.
struct slot_delegation_end {
  /// DU UE index.
  uint16_t                   ue_index;
  slot_delegation_end_reason reason;
  uint8_t                    reserved[5];
  /// Bit \c i is set for the channel with LCID \c i.
  uint64_t dl_lcids;
};

/// [Implementation-defined] Largest number of DL grants of an external scheduler that a cell executes in one slot, and
/// largest number of grants of one grant set.
constexpr unsigned MAX_SLOT_DL_GRANTS = 16;
/// [Implementation-defined] Largest number of logical channels that one DL grant of an external scheduler serves.
constexpr unsigned MAX_SLOT_DL_GRANT_LCS = 4;
/// [Implementation-defined] Largest number of DL allocations of the DU that the outcome of a slot lists.
constexpr unsigned MAX_SLOT_DL_ADDITIONAL_ALLOCS = 24;
/// [Implementation-defined] Number of slots ahead of the slot that the scheduler decides for which a cell keeps DL
/// grants of an external scheduler. It covers the 63 future slots of a DL scheduling control of O-RAN E2SM-LLC.
constexpr unsigned SLOT_DL_GRANT_HORIZON = 64;

/// Bytes of one delegated DL logical channel that a grant carries.
struct slot_dl_grant_lc {
  uint8_t lcid;
  uint8_t reserved[3];
  /// Bytes of the logical channel, MAC subheader not included.
  uint32_t nof_bytes;
};

/// \brief DL grant of an external scheduler for one UE in one slot: the fields of a DCI format 1_0 or 1_1 that
/// O-RAN E2SM-LLC, clause 8.3.26, lets the Near-RT RIC state, and the bytes of each delegated logical channel.
///
/// The scheduler of the DU chooses what the grant does not state: the HARQ process and its new data indicator, the
/// PDSCH-to-HARQ feedback timing, the PUCCH resource, the downlink assignment index and the PUCCH power control.
struct slot_dl_grant {
  /// Value of \c dci_format for DCI format 1_0 and for DCI format 1_1.
  static constexpr uint8_t format_1_0 = 0;
  static constexpr uint8_t format_1_1 = 1;

  /// DU UE index.
  uint16_t ue_index;
  /// Identifier that the external scheduler gave the grant. The outcome carries it back.
  uint8_t grant_id;
  uint8_t dci_format;
  /// Frequency domain resource assignment field of the DCI, first bit in the most significant position.
  uint32_t freq_resource;
  /// Number of bits of \c freq_resource for DCI format 1_1. Unused for DCI format 1_0, whose field is a number.
  uint8_t nof_freq_resource_bits;
  /// Time domain resource assignment field of the DCI.
  uint8_t time_resource;
  /// Nonzero for interleaved VRB-to-PRB mapping.
  uint8_t interleaved;
  /// Modulation and coding scheme field of the DCI.
  uint8_t mcs;
  /// \brief Redundancy version. Zero grants a new transport block on a HARQ process that the scheduler chooses. Any
  /// other value retransmits the oldest transport block of the UE that the external scheduler granted and that waits
  /// for a retransmission.
  uint8_t rv;
  /// Antenna ports field of DCI format 1_1.
  uint8_t          antenna_ports;
  uint8_t          nof_lcs;
  uint8_t          reserved;
  slot_dl_grant_lc lcs[MAX_SLOT_DL_GRANT_LCS];
};

/// What the scheduler did with a DL grant of an external scheduler. The values are stable.
enum class slot_dl_grant_status : uint8_t {
  /// The grant was placed with the bytes that each logical channel had.
  executed = 0,
  /// The cell has no such UE, or the UE cannot receive a PDSCH in the slot: it is in fallback, the slot is not a DL
  /// slot for it, it already has a PDSCH in the slot or its channel quality is unknown.
  ue_unavailable = 1,
  /// No logical channel of the grant is delegated to an external scheduler.
  not_delegated = 2,
  /// A field of the grant does not fit the configuration of the UE: DCI format, time or frequency domain resource,
  /// VRB-to-PRB mapping, antenna ports or MCS.
  invalid_allocation = 3,
  /// The RBs of the grant are taken: by SSB, CSI-RS, PDCCH, common channels, or another allocation of the slot.
  resources_occupied = 4,
  /// The UE has signalling or MAC control elements to receive, which the scheduler of the DU serves first.
  signalling_first = 5,
  /// The UE has no free HARQ process.
  no_harq_process = 6,
  /// The grant is a retransmission and no transport block of the external scheduler waits for one, or the grant
  /// does not give the transport block size, the number of layers or the DCI format of the first transmission.
  no_retransmission = 7,
  /// The MCS and the RBs give no transport block within the code rate limit.
  code_rate = 8,
  /// The slot has no PDCCH candidate or no room for one more PDSCH.
  no_pdcch = 9,
  /// The slot has no PUCCH resource for the HARQ-ACK of the grant.
  no_pucch = 10,
  /// No logical channel of the grant has bytes waiting.
  no_data = 11,
  /// The cell executes no more grants of external schedulers in the slot.
  too_many_grants = 12,
  /// The grant reached the scheduler when the decision of its slot had been taken.
  too_late = 13,
};

/// Outcome of one DL grant of an external scheduler.
struct slot_dl_grant_result {
  uint8_t              grant_id;
  slot_dl_grant_status status;
  /// HARQ process of the transport block, for an executed grant.
  uint8_t harq_id;
  uint8_t nof_lcs;
  /// DU UE index.
  uint16_t ue_index;
  /// Nonzero for an executed retransmission.
  uint8_t retransmission;
  uint8_t reserved;
  /// Transport block size in bytes, for an executed grant.
  uint32_t tbs_bytes;
  /// Bytes of each logical channel of the grant that the transport block carries, in the order of the grant.
  slot_dl_grant_lc lcs[MAX_SLOT_DL_GRANT_LCS];
};

/// DL allocation that the scheduler of the DU made in a slot beside the grants of an external scheduler.
struct slot_dl_additional_alloc {
  /// Value of \c ue_index of an allocation that belongs to no UE: system information, paging, random access response.
  static constexpr uint16_t no_ue = 0xffff;

  uint16_t ue_index;
  /// Logical channel of the bytes, or zero when the allocation is not that of a logical channel.
  uint8_t  lcid;
  uint8_t  start_symbol;
  uint8_t  nof_symbols;
  uint8_t  reserved;
  uint16_t rb_start;
  uint16_t nof_rbs;
  uint16_t reserved2;
  uint32_t nof_bytes;
};

/// \brief What the scheduler did in one slot with the DL grants of one grant set, and what else it allocated.
struct slot_dl_grant_outcome {
  /// Request identifier of the actuation that carried the grants.
  uint64_t request_id;
  uint8_t  nof_grants;
  uint8_t  nof_additional;
  /// Nonzero when the slot had more allocations of the DU than \c additional holds.
  uint8_t                  additional_truncated;
  uint8_t                  reserved[5];
  slot_dl_grant_result     grants[MAX_SLOT_DL_GRANTS];
  slot_dl_additional_alloc additional[MAX_SLOT_DL_ADDITIONAL_ALLOCS];
};

/// Kind of a record of the logical channel control of a cell. The values are stable.
enum class slot_lc_control_record_kind : uint8_t {
  /// Delegated channels returned to the DU.
  delegation_end = 1,
  /// The scheduler decided a slot for which it had DL grants of an external scheduler.
  dl_grant_outcome = 2,
};

/// \brief Record that the scheduler writes for the controller of delegated logical channels.
///
/// Plain data. The slot is the one that the scheduler was deciding.
struct slot_lc_control_record {
  slot_lc_control_record_kind kind;
  slot_time                   slot;
  /// Count of \c slot, see \c slot_clock_reading::slot_count.
  uint64_t slot_count;
  /// Monotonic time of the start of the decision of \c slot, in nanoseconds.
  uint64_t monotonic_ns;
  union {
    slot_delegation_end   delegation_end;
    slot_dl_grant_outcome dl_grants;
  };

  slot_lc_control_record() : kind(slot_lc_control_record_kind::delegation_end), slot_count(0), monotonic_ns(0)
  {
    delegation_end = {};
  }
};

} // namespace ocudu
