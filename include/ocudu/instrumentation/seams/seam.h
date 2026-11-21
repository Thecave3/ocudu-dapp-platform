// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/support/compiler.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace ocudu {
namespace seams {

/// \brief Identifier of a seam.
///
/// A seam is a named, versioned observation point compiled into the RAN. The values are stable: a new seam takes the
/// next free value and a retired one is never reused.
enum class seam_id : uint16_t {
  /// Per-seam hit, filter, drop and copy-time counters.
  seam_stats = 0,
  /// Start of the decision of a slot by the scheduler of a cell.
  slot_clock = 1,
  /// Outcome of a slot-targeted control of a cell.
  slot_control_applied = 2,
  /// Creation, update and removal of a UE context in the DU and in the CU-CP.
  ue_identity = 3,
  /// PDUs of the FAPI DL_TTI.request messages.
  fapi_dl_tti = 4,
  /// PDUs of the FAPI UL_TTI.request messages.
  fapi_ul_tti = 5,
  /// PDUs of the FAPI UL_DCI.request messages.
  fapi_ul_dci = 6,
  /// PDUs of the FAPI Tx_Data.request messages.
  fapi_tx_data = 7,
  /// FAPI CRC.indication messages.
  fapi_crc = 8,
  /// FAPI UCI.indication messages.
  fapi_uci = 9,
  /// FAPI SRS.indication messages.
  fapi_srs = 10,
  /// Preambles of the FAPI RACH.indication messages.
  fapi_rach = 11,
  /// FAPI Rx_Data.indication messages.
  fapi_rx_data = 12,
  /// RB limits and usage of the slices of a cell in a slot.
  slice_allocation = 13,
  /// Raw CSI reports of the UCI indications, with the CSI report configuration that the MAC decodes them with.
  uci_csi_raw = 14,
  /// Buffer states that the transmitting RLC entities of the DU report to the MAC.
  rlc_dl_buffer_state = 15,
  /// Indications that the MAC hands to the scheduler: UL BSR, PHR, MAC CEs and DL buffer states.
  sched_input = 16,
  /// Transmissions, retransmissions, feedback and timeouts of the HARQ processes of the scheduler.
  sched_harq = 17,
  /// Creation, reconfiguration, applied configuration and removal of a UE in the MAC scheduler.
  ue_lifecycle = 18,
  /// Start and completion of the RRC procedures of a UE in the CU-CP.
  rrc_procedure = 19,
  /// Start and completion of the NGAP procedures of a UE in the CU-CP.
  ngap_procedure = 20,
  /// Start and completion of the E1AP bearer context procedures in the CU-CP.
  e1ap_bearer = 21,
  /// Copies of the RRC, F1AP, NGAP, E1AP and XnAP messages that the CU-CP sends and receives, as encoded on the wire.
  msg_copy = 22,
  /// Windowed summary of a transmitting PDCP entity: SDUs, PDUs, drops, discards, SDU delay and TX window.
  pdcp_dl = 23,
  /// Windowed summary of a receiving PDCP entity: PDUs, delivered SDUs, drops, losses and delivery delay.
  pdcp_ul = 24,
  /// Windowed summary of a transmitting RLC entity: SDUs, discards, PDUs, retransmissions and SDU delay.
  rlc_dl = 25,
  /// Windowed summary of a receiving RLC entity: PDUs, delivered SDUs, losses and reassembly delay.
  rlc_ul = 26,
  /// Individual events of the PDCP entities. Opt-in: one record per SDU or PDU.
  pdcp_event = 27,
  /// Individual events of the RLC entities. Opt-in: one record per SDU or PDU.
  rlc_event = 28,
  /// Setup, F1-U tunnel change and removal of a DRB in the CU-UP and in the DU.
  bearer_identity = 29,
  /// Resource elements of the SRS received in a slot, per receive port and SRS symbol. The record references a slot of
  /// the bulk area of the seam (\c seam_bulk_area), which holds the resource elements.
  srs_raw = 30,
  /// Number of seams.
  count
};

/// Number of seams compiled into this binary.
constexpr size_t nof_seams = static_cast<size_t>(seam_id::count);

/// [Implementation-defined] Largest payload of a seam record in bytes.
constexpr size_t max_record_payload_bytes = 256;

/// \brief [Implementation-defined] Largest payload of a record of variable length in bytes.
///
/// Only the message copies of seam \c msg.copy have a variable length: a fixed part followed by the octets of the
/// message, which the record truncates to fit.
constexpr size_t max_variable_record_payload_bytes = 8192;

/// Layer of the RAN that hosts a seam.
enum class seam_layer : uint8_t { registry, scheduler, fapi, du_manager, cu_cp, mac, rlc, pdcp, cu_up, phy };

/// Event that produces the records of a seam.
enum class seam_trigger : uint8_t {
  /// One record per occurrence of an asynchronous event.
  event,
  /// Records produced once per slot.
  slot,
  /// Records produced by a timer.
  periodic
};

/// Cost class of an armed seam on the thread that hosts it.
enum class seam_cost : uint8_t {
  /// At most a few records per second.
  low,
  /// At most a few records per slot.
  medium,
  /// One record per PDU or per UE in a slot.
  high
};

/// Static description of a seam.
struct seam_descriptor {
  seam_id id;
  /// Dotted name of the seam, unique across the registry.
  const char*  name;
  seam_layer   layer;
  seam_trigger trigger;
  seam_cost    cost;
  /// Version of the record layout. It increases when the layout changes.
  uint16_t record_version;
  /// Size of the record payload in bytes.
  uint16_t record_bytes;
  /// Number of records that the ring of the seam holds. Power of two.
  uint32_t ring_capacity;
};

/// Where and when a record originates. Unknown fields keep their default value.
struct seam_point {
  /// Value of \c cell and \c rnti when they do not apply.
  static constexpr uint16_t none = 0xffff;

  uint16_t cell = none;
  uint16_t rnti = none;
  uint16_t sfn  = 0;
  uint16_t slot = 0;
  /// Numerology of the slot, or 0xff when the record has no slot.
  uint8_t numerology = 0xff;
};

namespace detail {

/// Per-seam armed flags. Written by the registry only, thus the cache line that holds them stays shared.
extern std::atomic<uint8_t> armed_flags[nof_seams];

/// \brief Filters, timestamps and copies a record into the ring of the seam. Never blocks and never allocates.
/// \return True if the record is in the ring, false if it was filtered out or dropped.
bool push(seam_id id, const seam_point& where, const void* payload, size_t payload_bytes) noexcept;

/// Adds \c count samples of the copy time of a seam, as \c push does for one record out of its sampling period. For
/// the tests of the statistics.
void add_copy_time_samples(seam_id id, uint64_t duration_ns, uint64_t count) noexcept;

} // namespace detail

/// \brief Returns true if at least one consumer subscribes to the seam.
///
/// It costs one relaxed atomic load. A producer that observes a stale value emits or skips one record at most.
OCUDU_FORCE_INLINE bool armed(seam_id id) noexcept
{
  return detail::armed_flags[static_cast<size_t>(id)].load(std::memory_order_relaxed) != 0;
}

/// \brief Copies a typed record into the ring of its seam.
///
/// The record type names its seam through a static member \c id. Call it behind \c OCUDU_SEAM or \c armed().
template <typename Record>
void emit(const Record& record, const seam_point& where = {}) noexcept
{
  static_assert(std::is_trivially_copyable_v<Record>, "A seam record is a trivially copyable type");
  static_assert(sizeof(Record) <= max_record_payload_bytes, "A seam record exceeds the largest payload");
  detail::push(Record::id, where, &record, sizeof(Record));
}

/// \brief Copies a typed record into the ring of its seam and tells whether it got there.
///
/// For a record that references a resource of its producer (a slot of a bulk area), which the producer releases when
/// the record does not reach the ring.
template <typename Record>
bool try_emit(const Record& record, const seam_point& where = {}) noexcept
{
  static_assert(std::is_trivially_copyable_v<Record>, "A seam record is a trivially copyable type");
  static_assert(sizeof(Record) <= max_record_payload_bytes, "A seam record exceeds the largest payload");
  return detail::push(Record::id, where, &record, sizeof(Record));
}

} // namespace seams
} // namespace ocudu

/// \brief Hook of a seam at a call site.
///
/// Evaluates the statements that follow the seam name only while the seam is armed. An unarmed seam costs one relaxed
/// atomic load and one branch that is predicted not taken.
///
/// \code
/// OCUDU_SEAM(fapi_crc, emit_crc_records(msg));
/// \endcode
#define OCUDU_SEAM(seam_name, ...)                                                                                     \
  do {                                                                                                                 \
    if (OCUDU_UNLIKELY(::ocudu::seams::armed(::ocudu::seams::seam_id::seam_name))) {                                   \
      __VA_ARGS__;                                                                                                     \
    }                                                                                                                  \
  } while (false)
