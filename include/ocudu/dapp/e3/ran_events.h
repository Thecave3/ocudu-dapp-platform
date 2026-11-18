// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/result.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/scheduler/slot_control/slot_snapshot.h"
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ocudu::dapp::e3 {

/// \brief Value of \c layoutId in the tensor descriptor of an indication of the RAN events function.
///
/// The row holds the APER encoding of the complete RanEvents-IndicationData. The payload of the indication is the
/// same data without the UE list of its slot snapshot.
inline constexpr uint16_t ran_events_layout_complete_indication = 1;

/// [Implementation-defined] Largest encoded slot snapshot that a row of the shared region holds.
inline constexpr uint64_t ran_events_maximum_snapshot_bytes = 512 * 1024;

/// Telemetry identifiers of RAN function 17. The values are stable.
enum class ran_events_stream : uint16_t {
  ue_identity      = 1,
  fapi_dl_tti      = 2,
  fapi_ul_tti      = 3,
  fapi_ul_dci      = 4,
  fapi_tx_data     = 5,
  fapi_crc         = 6,
  fapi_uci         = 7,
  fapi_srs         = 8,
  fapi_rach        = 9,
  fapi_rx_data     = 10,
  slice_allocation = 11,
  seam_stats       = 12,
  slot_snapshot    = 13,
  sched_input      = 14,
  sched_harq       = 15,
  ue_lifecycle     = 16,
  rrc_procedure    = 17,
  ngap_procedure   = 18,
  e1ap_bearer      = 19
};

/// Returns the seam that feeds a stream, or nullopt for a stream that no seam feeds.
std::optional<seams::seam_id> ran_events_seam_of(ran_events_stream stream) noexcept;

/// Returns the stream that a seam feeds, or nullopt for a seam that function 17 does not export.
std::optional<ran_events_stream> ran_events_stream_of(seams::seam_id seam) noexcept;

/// Returns the dotted name of a stream, or nullptr for an unknown identifier.
const char* ran_events_stream_name(uint16_t telemetry_id) noexcept;

struct ran_events_stream_descriptor {
  uint16_t    telemetry_id{};
  std::string name;
  /// 0 event, 1 slot, 2 periodic.
  uint8_t  trigger{};
  uint16_t record_version{};
  bool     has_rnti{};
  bool     slot_aligned{};
};

/// Content of RanEvents-RanFunctionData.
struct ran_events_function_data {
  std::vector<ran_events_stream_descriptor> streams;
  std::vector<uint16_t>                     cells;
  uint16_t                                  maximum_records_per_indication{};
  uint32_t                                  queue_records{};
};

/// Content of RanEvents-SubscriptionData. It applies to every stream of the subscription.
struct ran_events_subscription_data {
  std::optional<uint16_t> cell;
  std::vector<uint16_t>   rnti_filter;
  uint16_t                sample_every_n{1};
  telemetry_drop_policy   drop_policy{telemetry_drop_policy::drop_oldest};
  /// Rate cap of the subscription in records per second. Zero applies none.
  uint32_t maximum_records_per_second{0};
  /// Whether a slot snapshot carries the per-UE scheduler state.
  bool snapshot_ues{false};
};

/// Common header of a record.
struct ran_events_record_header {
  std::optional<uint16_t> cell;
  /// Slot of the record. The cell of the radio time is \c cell.
  std::optional<e3ap_radio_time> radio_time;
  uint64_t                       monotonic_ns{};
  /// Position of the record in its seam.
  uint32_t sequence{};
  /// Records of the stream that the subscription lost before this one.
  uint64_t dropped{};
};

/// Counters of one seam, with its name.
struct ran_events_seam_stats {
  std::string              name;
  seams::seam_stats_record counters{};
};

/// Slot snapshot of a record.
struct ran_events_snapshot {
  std::shared_ptr<const slot_snapshot> snapshot;
  /// Whether the record carries the per-UE list.
  bool has_ues{false};
};

using ran_events_body = std::variant<seams::ue_identity_record,
                                     seams::fapi_dl_tti_record,
                                     seams::fapi_ul_tti_record,
                                     seams::fapi_ul_dci_record,
                                     seams::fapi_tx_data_record,
                                     seams::fapi_crc_record,
                                     seams::fapi_uci_record,
                                     seams::fapi_srs_record,
                                     seams::fapi_rach_record,
                                     seams::fapi_rx_data_record,
                                     seams::slice_allocation_record,
                                     ran_events_seam_stats,
                                     ran_events_snapshot,
                                     seams::sched_input_record,
                                     seams::sched_harq_record,
                                     seams::ue_lifecycle_record,
                                     seams::rrc_procedure_record,
                                     seams::ngap_procedure_record,
                                     seams::e1ap_bearer_record>;

/// One record of a RanEvents-IndicationData.
struct ran_events_record {
  ran_events_record_header header;
  ran_events_body          body;
};

/// Returns the stream that a record body belongs to.
ran_events_stream ran_events_stream_of(const ran_events_body& body) noexcept;

/// \brief Builds the body of a record from the payload of a seam record.
/// \return nullopt if function 17 does not export the seam or the payload has another size than the record.
std::optional<ran_events_body> ran_events_body_from_seam(seams::seam_id seam, span<const uint8_t> payload) noexcept;

/// APER codec of the service model E3SM-OCUDU-RAN-EVENTS.
class ran_events_codec
{
public:
  /// [Implementation-defined] Largest number of records of one indication.
  static constexpr std::size_t maximum_records = 256;

  static codec_result<std::vector<uint8_t>> encode(const ran_events_function_data& data) noexcept;
  static codec_result<std::vector<uint8_t>> encode(const ran_events_subscription_data& data) noexcept;
  static codec_result<std::vector<uint8_t>> encode(span<const ran_events_record> records) noexcept;

  static codec_result<ran_events_function_data>       decode_function(span<const uint8_t> bytes) noexcept;
  static codec_result<ran_events_subscription_data>   decode_subscription(span<const uint8_t> bytes) noexcept;
  static codec_result<std::vector<ran_events_record>> decode_indication(span<const uint8_t> bytes) noexcept;
};

} // namespace ocudu::dapp::e3
