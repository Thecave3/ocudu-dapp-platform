// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#pragma once

#include "ocudu/dapp/e3/telemetry_types.h"
#include "ocudu/dapp/management/types.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ocudu::dapp::e3 {

/// Transport-neutral C++ representation of E3AP as the shared grammar defines it
/// (schemas/e3/e3ap-shared-1.0.0.asn1: libe3's E3AP 1.0.0 root plus the additions both projects
/// declare, in APER or Protobuf) and of the service models OCUDU carries over it. Service-model
/// bodies stay opaque at the E3AP layer and may be split into fragments.
constexpr const char* e3ap_version_string         = "1.0.0";
constexpr uint32_t    e3ap_maximum_payload_bytes  = 16U * 1024U * 1024U;
constexpr uint32_t    e3ap_maximum_fragment_bytes = 32U * 1024U;
constexpr uint32_t    e3ap_maximum_function_data  = 256U * 1024U;
constexpr uint32_t    e3ap_payload_protocol_id    = 0x00E3A001U;
constexpr uint16_t    e3ap_procedure_stream       = 0;
constexpr uint16_t    e3ap_indication_stream      = 1;
constexpr uint16_t    e3ap_default_port           = 36423;

/// \brief Default identifiers of the RAN functions.
///
/// A RAN function is identified by the name of its service model. The agent serves each function under the
/// identifier of its configuration, which defaults to these values.
constexpr uint16_t e3ap_ran_function_telemetry  = 10;
constexpr uint16_t e3ap_ran_function_management = 11;
/// Service model E3SM-RC (schemas/e3/e3sm-rc-v1.asn1): selected O-RAN E2SM-RC controls over E3.
constexpr uint16_t e3ap_ran_function_rc = 15;
/// Service model E3SM-OCUDU-RAN-EVENTS (schemas/e3/e3sm-ocudu-ran-events-v1.asn1).
constexpr uint16_t e3ap_ran_function_ran_events = 17;
/// Control identifier of the management RAN function.
constexpr uint16_t e3ap_management_control_request = 1;

enum class e3ap_response_code : uint8_t { positive, negative };

/// Optional features of the shared grammar (E3-Capabilities). The value is the bit number.
enum class e3ap_capability : uint8_t {
  /// Payloads above \ref e3ap_maximum_fragment_bytes in ordered fragments.
  fragmentation = 0,
  /// Bulk data in shared memory, located by an \ref e3ap_tensor_descriptor.
  by_reference = 1,
  /// Slot-aligned subscriptions, the slot of an indication, target and applied slots of a control.
  radio_time = 2,
  /// Memory regions handed over as file descriptors on a local data channel.
  data_channel = 3,
  /// E3-SubscriptionModification.
  subscription_modification = 4,
  /// E3-ServiceUpdate.
  service_update = 5
};

/// A set of \ref e3ap_capability. A dApp states what it implements in its setup request and the RAN
/// answers with what it grants; a feature is used only when it is in both. A peer that sends no set
/// at all gets the root messages and the additions libe3 itself writes, nothing more.
class e3ap_capabilities
{
public:
  constexpr e3ap_capabilities() = default;
  constexpr explicit e3ap_capabilities(uint64_t bits_) : bits(bits_) {}
  constexpr e3ap_capabilities(std::initializer_list<e3ap_capability> list)
  {
    for (const auto capability : list) {
      bits |= mask(capability);
    }
  }

  constexpr bool     has(e3ap_capability capability) const noexcept { return (bits & mask(capability)) != 0; }
  constexpr void     set(e3ap_capability capability) noexcept { bits |= mask(capability); }
  constexpr void     reset(e3ap_capability capability) noexcept { bits &= ~mask(capability); }
  constexpr uint64_t to_bits() const noexcept { return bits; }
  constexpr bool     empty() const noexcept { return bits == 0; }

  constexpr e3ap_capabilities operator&(e3ap_capabilities other) const noexcept
  {
    return e3ap_capabilities(bits & other.bits);
  }
  constexpr bool operator==(e3ap_capabilities other) const noexcept { return bits == other.bits; }
  constexpr bool operator!=(e3ap_capabilities other) const noexcept { return bits != other.bits; }

private:
  static constexpr uint64_t mask(e3ap_capability capability) noexcept
  {
    return uint64_t{1} << static_cast<uint8_t>(capability);
  }

  /// Bit i set: the capability numbered i. Bits this implementation does not know are kept on
  /// decode and never acted on.
  uint64_t bits{};
};

enum class e3ap_cause : uint8_t {
  unspecified,
  protocol_error,
  setup_required,
  setup_already_complete,
  unsupported_protocol_version,
  unsupported_ran_function,
  unsupported_identifier,
  invalid_request,
  not_found,
  duplicate,
  resource_exhausted,
  authorization_rejected,
  payload_too_large,
  transport_overrun,
  shutting_down,
  /// A control named a target slot that had passed when it reached the RAN.
  target_time_missed
};

/// Last cause this implementation knows; a larger wire value reads as \ref e3ap_cause::unspecified.
constexpr e3ap_cause e3ap_last_cause = e3ap_cause::target_time_missed;

const char* to_string(e3ap_cause cause) noexcept;

/// Requested tensor delivery for a subscription.
enum class e3ap_delivery_mode : uint8_t { in_band, by_reference };

/// Memory domain of a by-reference tensor. Values mirror the Class-C OCC3
/// metadata (\c MemoryDomain in class-c-publication-v1.fbs).
enum class e3ap_memory_domain : uint8_t {
  host,
  host_pinned,
  accelerator_device,
  managed_coherent,
  posix_shared,
  accelerator_ipc_export,
  /// A sealed memory file whose descriptor the dApp receives on the data channel.
  shared_fd
};

/// Element type of a by-reference tensor. Values mirror the Class-C OCC3
/// metadata (\c ElementType in class-c-publication-v1.fbs).
enum class e3ap_element_type : uint8_t {
  int8,
  uint8,
  int16,
  uint16,
  int32,
  fp16,
  bf16,
  fp32,
  complex_int16,
  complex_bf16,
  complex_fp16,
  complex_fp32
};

/// One shared-memory region that the RAN writes for by-reference subscriptions, stated in the
/// subscription response. Its descriptor reaches the dApp on the data channel.
struct e3ap_shared_region {
  e3ap_memory_domain memory_domain{e3ap_memory_domain::shared_fd};
  /// Key of the region on the data channel, e.g. "e3r-1".
  std::string region_name;
  uint64_t    region_bytes{};
  uint16_t    header_bytes{64};
  uint64_t    row_bytes{};
  uint16_t    nof_rows{};
  uint16_t    layout_version{1};
};

/// Tensor located in a shared region row (CPU consumers).
struct e3ap_posix_shared_location {
  std::string region_name;
  uint16_t    row_index{};
  /// Offset of the tensor bytes from the start of the region.
  uint64_t byte_offset{};
};

/// Tensor located in an accelerator IPC export (GPU consumers). The handles
/// mirror the Class-C CUDA export slot: opaque 64-byte memory and ready-event
/// handles interpreted only by the matching accelerator runtime.
struct e3ap_accelerator_ipc_location {
  uint16_t                               device_ordinal{};
  uint64_t                               allocation_id{};
  std::array<uint8_t, 64>                memory_handle{};
  std::optional<std::array<uint8_t, 64>> ready_event_handle;
  uint64_t                               byte_offset{};
};

using e3ap_tensor_location = std::variant<e3ap_posix_shared_location, e3ap_accelerator_ipc_location>;

/// Locates one published tensor delivered by reference.
struct e3ap_tensor_descriptor {
  e3ap_memory_domain   memory_domain{e3ap_memory_domain::posix_shared};
  e3ap_tensor_location location;
  uint64_t             byte_length{};
  /// Row (or slot) generation at publication; readers that observe a different
  /// value after copying have read a torn row and must discard it.
  uint64_t                         generation{};
  std::optional<e3ap_element_type> element_type;
  std::vector<uint32_t>            dimensions;
  std::vector<uint64_t>            byte_strides;
  std::optional<uint16_t>          layout_id;
  std::optional<uint64_t>          lease_expiry_ns;
};

/// A point on the air-interface timeline of one cell (E3-RadioTime). Named without reference to a
/// radio access technology: a frame counter, a slot in the frame and the number of slots a frame has.
struct e3ap_radio_time {
  uint16_t frame{};
  uint16_t slot{};
  uint16_t slots_per_frame{10};
  std::optional<uint16_t> hyper_frame;
  /// Start of the slot in nanoseconds since the Unix epoch, when the RAN is disciplined to UTC.
  std::optional<uint64_t> utc_ns;
  std::optional<uint16_t> cell;

  bool operator==(const e3ap_radio_time& other) const noexcept
  {
    return frame == other.frame && slot == other.slot && slots_per_frame == other.slots_per_frame &&
           hyper_frame == other.hyper_frame && utc_ns == other.utc_ns && cell == other.cell;
  }
};

/// The next slot the RAN can still reach.
struct e3ap_next_slot {};
/// A number of slots after the slot in which the control reaches the RAN (1..20480).
struct e3ap_relative_slots {
  uint16_t slots{1};
};
/// When a control takes effect (E3-TimeTarget).
using e3ap_time_target = std::variant<e3ap_next_slot, e3ap_radio_time, e3ap_relative_slots>;

/// Indications on the RAN's slot grid: every \c every_n_slots slots, at the slots whose count since
/// frame 0 slot 0 is \c phase modulo \c every_n_slots (E3-TimeAlignment).
struct e3ap_time_alignment {
  uint16_t                every_n_slots{1};
  uint16_t                phase{};
  std::optional<uint16_t> cell;
};

/// Local socket on which a dApp on the same host receives the file descriptors of the memory
/// regions it was granted (E3-DataChannel).
struct e3ap_data_channel {
  /// AF_UNIX sequenced-packet socket path; a leading '@' names the abstract namespace.
  std::string path;
  /// Presented once by the dApp as its first message on the channel.
  management::identifier token;
};

struct e3ap_ran_function_definition {
  uint16_t              ran_function_identifier{};
  std::vector<uint16_t> telemetry_identifiers;
  std::vector<uint16_t> control_identifiers;
  std::vector<uint8_t>  ran_function_data;
  /// Name and version of the function's service model; empty when the RAN states none.
  std::string ran_function_name;
  std::string ran_function_version;
  /// Object identifier of the service model, as E2AP's RANfunctionOID; empty when the RAN states none.
  std::vector<uint32_t> ran_function_oid;
};

/// First PDU on a new association: identifies the dApp. Any protocol version of major 1 is
/// accepted; features are chosen by \c capabilities, never by the version text. Every other
/// procedure before setup fails with \ref e3ap_cause::setup_required.
struct e3ap_setup_request {
  std::string e3ap_protocol_version{e3ap_version_string};
  std::string dapp_name;
  std::string dapp_version;
  std::string vendor;
  /// Optional stable identity a reconnecting dApp presents.
  std::optional<management::identifier> dapp_instance;
  /// Optional features the dApp implements; absent: none (a peer of the root grammar only).
  std::optional<e3ap_capabilities> capabilities;
};

/// Positive responses assign the dApp identifier the client must echo on
/// every later procedure and advertise the RAN-function catalog together with
/// the server's payload/fragment bounds.
struct e3ap_setup_response {
  uint32_t           request_id{};
  e3ap_response_code response_code{e3ap_response_code::negative};
  /// Server identity (configured \c ran_identifier, defaults to the gNB name).
  std::string                ran_identifier;
  std::optional<std::string> e3ap_protocol_version;
  /// Identifier assigned to this dApp for the life of the association.
  std::optional<uint16_t>                   dapp_identifier;
  std::vector<e3ap_ran_function_definition> ran_functions;
  bool                                      ran_functions_present{};
  std::optional<e3ap_cause>                 cause;
  std::string                               detail;
  std::optional<management::identifier>     ran_instance;
  /// Largest reassembled service-model payload the server accepts or produces
  /// (4 MiB by default, bounded by the portable store's maximum object size;
  /// the protocol ceiling is \ref e3ap_maximum_payload_bytes).
  std::optional<uint32_t> maximum_payload_bytes;
  /// Fragmentation threshold (32 KiB); larger payloads arrive in fragments.
  std::optional<uint32_t> maximum_fragment_bytes;
  /// The requested features the RAN grants; present exactly when the request carried a set.
  std::optional<e3ap_capabilities> capabilities;
  /// Present when \ref e3ap_capability::data_channel was granted.
  std::optional<e3ap_data_channel> data_channel;
};

/// Subscribes to telemetry of one RAN function, and names the controls of that function the dApp
/// intends to send. Subscriptions live until their requested duration expires, they are deleted or
/// released, or the association closes.
struct e3ap_subscription_request {
  uint16_t              dapp_identifier{};
  uint16_t              ran_function_identifier{};
  std::vector<uint16_t> telemetry_identifiers;
  std::vector<uint16_t> control_identifiers;
  /// Requested subscription duration in seconds (wire range 0..86400).
  /// Absent or zero means no duration limit. Positive durations are measured
  /// from admission with a monotonic clock; store polling never extends them.
  std::optional<uint32_t> subscription_time_s;
  /// Requested interval between indications (wire: microseconds, 0..60 s). Zero asks for every
  /// event; absent uses the stream default. A per-stream interval in \c subscription_data overrides it.
  std::optional<std::chrono::microseconds> periodicity;
  /// Opaque service-model subscription parameters (for function 10, APER Telemetry-SubscriptionData).
  std::vector<uint8_t> subscription_data;
  /// Ask for bulk tensors by reference through a shared region.
  std::optional<e3ap_delivery_mode> delivery_mode;
  /// Objects whose tensor is smaller than this stay in band.
  std::optional<uint32_t> minimum_by_reference_bytes;
  /// Indications on the slot grid instead of at \c periodicity.
  std::optional<e3ap_time_alignment> time_alignment;
};

struct e3ap_subscription_delete {
  uint16_t dapp_identifier{};
  uint16_t subscription_id{};
};

struct e3ap_subscription_response {
  uint32_t                             request_id{};
  uint16_t                             dapp_identifier{};
  e3ap_response_code                   response_code{e3ap_response_code::negative};
  std::optional<uint16_t>              subscription_id;
  std::optional<std::vector<uint16_t>> telemetry_identifiers;
  std::optional<std::vector<uint16_t>> control_identifiers;
  std::optional<e3ap_cause>            cause;
  std::string                          detail;
  /// The function the subscription belongs to, so a dApp matches a response without its request.
  std::optional<uint16_t> ran_function_identifier;
  /// The interval the RAN applies after its floors; differs from the request when a floor is higher.
  std::optional<std::chrono::microseconds> periodicity;
  /// Present when by-reference delivery was granted.
  std::optional<e3ap_shared_region> shared_region;
};

/// Changes a subscription in place: present fields replace, absent fields stay. Answered with an
/// \ref e3ap_subscription_response.
struct e3ap_subscription_modification {
  uint16_t                                 dapp_identifier{};
  uint16_t                                 subscription_id{};
  std::optional<uint32_t>                  subscription_time_s;
  std::optional<std::chrono::microseconds> periodicity;
  std::vector<uint8_t>                     subscription_data;
  std::optional<e3ap_delivery_mode>        delivery_mode;
  std::optional<uint32_t>                  minimum_by_reference_bytes;
  std::optional<e3ap_time_alignment>       time_alignment;
};

struct e3ap_indication_message {
  uint16_t                dapp_identifier{};
  uint16_t                ran_function_identifier{};
  std::vector<uint8_t>    protocol_data;
  std::optional<uint16_t> subscription_id;
  std::optional<uint16_t> telemetry_identifier;
  std::optional<uint64_t> sequence;
  uint16_t                fragment_index{};
  uint32_t                fragment_count{1};
  std::optional<uint32_t> payload_bytes;
  /// Present when the record's bulk field was delivered by reference.
  std::optional<e3ap_tensor_descriptor> by_reference;
  /// The slot the data was taken in.
  std::optional<e3ap_radio_time> radio_time;
};

struct e3ap_dapp_control_action {
  uint16_t dapp_identifier{};
  uint16_t ran_function_identifier{};
  uint16_t control_identifier{};
  /// libe3 E3-SequenceID: present when the dApp re-issues a control it received as an
  /// E3-XAppControlAction.
  std::optional<uint32_t> sequence_identifier;
  std::vector<uint8_t>    action_data;
  /// The dApp wants an \ref e3ap_control_response. A refused control is answered either way.
  bool                    request_ack{};
  uint16_t                fragment_index{};
  uint32_t                fragment_count{1};
  std::optional<uint32_t> payload_bytes;
  /// The slot at which the RAN applies the control; absent: as soon as it can.
  std::optional<e3ap_time_target> target_time;
  /// Slots the control holds before the RAN reverts it; absent or zero: until changed.
  std::optional<uint32_t> validity_slots;
};

struct e3ap_control_response {
  uint32_t                  request_id{};
  uint16_t                  dapp_identifier{};
  uint16_t                  ran_function_identifier{};
  uint16_t                  control_identifier{};
  e3ap_response_code        response_code{e3ap_response_code::negative};
  std::optional<e3ap_cause> cause;
  std::string               detail;
  std::vector<uint8_t>      control_outcome;
  uint16_t                  fragment_index{};
  uint32_t                  fragment_count{1};
  /// Size of the whole outcome; absent for an outcome in one message.
  std::optional<uint32_t> payload_bytes;
  /// The slot at which the control took effect, or, with \ref e3ap_cause::target_time_missed, the
  /// slot the RAN was in when it found the target had passed.
  std::optional<e3ap_radio_time> applied_time;
};

struct e3ap_dapp_report {
  uint16_t             dapp_identifier{};
  uint16_t             ran_function_identifier{};
  std::vector<uint8_t> report_data;
  /// E3-SequenceID: assigned by the dApp per detection and
  /// carried by every later message of the E2-E3 procedure. Mandatory on the wire.
  std::optional<uint32_t> sequence_identifier;
};

struct e3ap_xapp_control_action {
  uint16_t             dapp_identifier{};
  uint16_t             ran_function_identifier{};
  std::vector<uint8_t> xapp_control_data;
  /// E3-SequenceID (mandatory on the wire): copied from the E2SM-DAPP control header.
  std::optional<uint32_t> sequence_identifier;
  /// The RAN wants an \ref e3ap_control_response from the dApp.
  bool request_ack{};
};

struct e3ap_release_message {
  uint16_t dapp_identifier{};
};

/// From the RAN when its RAN functions change after setup. Not answered.
struct e3ap_service_update {
  uint16_t                                  dapp_identifier{};
  /// Functions that were added or whose definition changed.
  std::vector<e3ap_ran_function_definition> ran_functions;
  /// Functions that are gone; their subscriptions end with them.
  std::vector<uint16_t> removed_ran_functions;
};

/// Deprecated in the shared grammar (libe3 0.5): kept decodable, and sent only to refuse a message
/// that has no response of its own.
struct e3ap_message_ack {
  uint32_t                  request_id{};
  e3ap_response_code        response_code{e3ap_response_code::negative};
  std::optional<e3ap_cause> cause;
  std::string               detail;
};

using e3ap_message = std::variant<e3ap_setup_request,
                                  e3ap_setup_response,
                                  e3ap_subscription_request,
                                  e3ap_subscription_delete,
                                  e3ap_subscription_response,
                                  e3ap_indication_message,
                                  e3ap_dapp_control_action,
                                  e3ap_dapp_report,
                                  e3ap_xapp_control_action,
                                  e3ap_release_message,
                                  e3ap_message_ack,
                                  e3ap_control_response,
                                  e3ap_subscription_modification,
                                  e3ap_service_update>;

struct e3ap_pdu {
  uint32_t id{1};
  /// Producer realtime clock at send time in nanoseconds since the Unix epoch
  /// (libe3-compatible envelope field); absent means no producer reference.
  std::optional<int64_t> timestamp_ns;
  e3ap_message           message;
};

// ---------------------------------------------------------------------------
// OCUDU-TELEMETRY-SM
// ---------------------------------------------------------------------------

enum class telemetry_drop_policy : uint8_t { drop_newest, drop_oldest, coalesce_latest };

struct telemetry_stream_record {
  uint16_t                telemetry_id{};
  std::string             name;
  std::string             description;
  bool                    class_c_portable{};
  uint32_t                interface_id{};
  std::optional<uint64_t> minimum_interval_us;
  std::vector<uint16_t>   cell_ids;
  /// Floor no subscriber can go below; absent means full rate is available.
  std::optional<uint64_t> hard_floor_interval_us;
};

struct telemetry_ran_function_data {
  std::string                          name{"OCUDU Telemetry"};
  uint16_t                             version{1};
  std::string                          description{"PUSCH, SRS, DM-RS and gNB metrics observation streams"};
  std::vector<telemetry_stream_record> streams;
  uint32_t                             maximum_object_bytes{};
  uint32_t                             maximum_subscriptions{};
};

struct telemetry_subscription_config {
  uint16_t                telemetry_id{};
  std::optional<uint16_t> cell_id;
  uint16_t                sample_every_n{1};
  telemetry_drop_policy   drop_policy{telemetry_drop_policy::coalesce_latest};
  /// Requested per-RNTI capture interval; zero asks for every event. Absent
  /// keeps the advertised default floor.
  std::optional<uint32_t> minimum_interval_ms;
  std::vector<uint16_t>   rnti_filter;
};

struct telemetry_subscription_data {
  std::vector<telemetry_subscription_config> configs;
};

struct telemetry_radio_slot_value {
  uint16_t sfn{};
  uint8_t  slot{};
  uint8_t  numerology{};
};

/// Grant parameters carried with PUSCH records so an offline receiver can
/// regenerate the DM-RS, descramble, de-multiplex UCI and LDPC-decode.
struct pusch_grant_parameters {
  uint8_t harq_id{};
  /// Data scrambling identity (TS 38.211 dataScramblingIdentityPUSCH).
  uint16_t n_id{};
  /// Transport block size in bytes.
  uint32_t tbs_bytes{};
  /// Redundancy version (0..3).
  uint8_t rv{};
  /// New-data indicator: true for a first transmission.
  bool    new_data{true};
  uint8_t ldpc_base_graph{1}; ///< 1 or 2.
  /// TBS assumed for limited buffer rate matching, in bytes.
  uint32_t                tbs_lbrm_bytes{};
  std::optional<uint8_t>  mcs_index; ///< TS 38.214 MCS row; absent when unknown.
  std::optional<uint8_t>  mcs_table; ///< 0 qam64, 1 qam256, 2 qam64LowSe.
  bool                    transform_precoding{};
  std::optional<uint16_t> n_rs_id;         ///< DFT-s-OFDM low-PAPR sequence group id.
  uint8_t                 cyclic_prefix{}; ///< 0 normal, 1 extended.
  /// Time allocation: first OFDM symbol and symbol count within the slot.
  uint8_t start_symbol{};
  uint8_t nof_symbols{};
  /// Bit s set when OFDM symbol s of the slot carries DM-RS.
  uint16_t dmrs_symbol_mask{};
  uint8_t  dmrs_type{1}; ///< DM-RS configuration type, 1 or 2.
  uint8_t  nof_cdm_groups_without_data{2};
  uint16_t dmrs_scrambling_id{};
  bool     n_scid{};
  /// BWP position as CRB start and size in RBs.
  uint16_t                bwp_start_rb{};
  uint16_t                bwp_size_rb{};
  std::array<uint8_t, 35> prb_mask{}; ///< CRB mask, 275 bits, LSB-first per byte.
  uint8_t                 nof_rx_ports{};
  uint8_t                 nof_layers{};
  /// Transmitter DC subcarrier position within the grid; absent when unknown.
  std::optional<uint16_t> dc_position;
  /// UCI multiplexed on PUSCH: payload bit counts and TS 38.213 scaling.
  uint16_t nof_harq_ack_bits{};
  uint16_t nof_csi_part1_bits{};
  bool     csi_part2_expected{};
  double   alpha_scaling{1.0};
  double   beta_offset_harq_ack{};
  double   beta_offset_csi_part1{};
  double   beta_offset_csi_part2{};
};

struct pusch_symbols_record {
  uint16_t                              rnti{};
  telemetry_radio_slot_value            radio_slot{};
  uint16_t                              nof_prb{};
  uint8_t                               nof_data_symbols{};
  uint8_t                               nof_layers{};
  uint8_t                               modulation_bits{};
  std::optional<double>                 sinr_db;
  std::optional<double>                 epre_db;
  std::optional<double>                 rsrp_db;
  std::optional<double>                 evm;
  std::optional<double>                 time_alignment_us;
  std::optional<double>                 cfo_hz;
  std::optional<double>                 target_code_rate;
  std::vector<uint8_t>                  equalized_symbols; // interleaved binary32 (re, im)
  std::optional<pusch_grant_parameters> grant;
  std::optional<bool>                   crc_ok;
  bool                                  symbols_truncated{};
};

/// Raw (pre-equalization) PUSCH resource grid for one grant, DM-RS included.
struct pusch_grid_record {
  uint16_t                   rnti{};
  telemetry_radio_slot_value radio_slot{};
  uint16_t                   nof_prb{};
  uint8_t                    nof_rx_ports{};
  uint8_t                    start_symbol{};
  uint8_t                    nof_symbols{};
  pusch_grant_parameters     grant;
  std::vector<uint8_t>       resource_elements; // interleaved binary32 (re, im)
};

struct pusch_crc_record {
  uint16_t                   rnti{};
  telemetry_radio_slot_value radio_slot{};
  bool                       crc_ok{};
  /// Code blocks of the transport block (TS 38.212 5.2.2). Absent when the decoder reports none.
  std::optional<uint16_t> nof_codeblocks;
};

struct srs_channel_record {
  uint16_t                   rnti{};
  telemetry_radio_slot_value radio_slot{};
  uint16_t                   nof_subcarriers{};
  uint8_t                    comb_size{};
  uint8_t                    nof_rx_ports{};
  uint8_t                    nof_tx_ports{};
  uint8_t                    rx_port_index{};
  uint8_t                    tx_port_index{};
  uint8_t                    start_symbol{};
  uint8_t                    nof_symbols{};
  std::optional<double>      rsrp_db;
  std::optional<double>      epre_db;
  std::optional<double>      noise_variance;
  std::optional<double>      time_alignment_ns;
  std::optional<uint16_t>    mapping_initial_subcarrier;
  std::optional<uint8_t>     comb_offset;
  std::optional<uint8_t>     cyclic_shift;
  std::optional<uint16_t>    sequence_id;
  std::optional<uint16_t>    sequence_group;
  std::optional<uint16_t>    sequence_number;
  std::optional<uint16_t>    cyclic_shift_index;
  std::optional<uint16_t>    cyclic_shift_maximum;
  std::optional<uint8_t>     bandwidth_index;
  std::optional<uint8_t>     frequency_position;
  std::optional<uint16_t>    frequency_shift;
  std::optional<uint8_t>     frequency_hopping;
  std::vector<uint8_t>       coefficients;
  /// CF32 [symbol, pilot]: the received pilots at the transmit port's comb subcarriers; empty when not captured.
  std::vector<uint8_t> received_pilots;
  /// CF32 [pilot]: the transmit port's sequence, cyclic shift included; empty when not captured.
  std::vector<uint8_t> reference_symbols;
};

struct pusch_dmrs_channel_record {
  uint16_t                   rnti{};
  telemetry_radio_slot_value radio_slot{};
  uint16_t                   start_prb{};
  uint16_t                   nof_prb{};
  uint16_t                   nof_subcarriers{};
  uint8_t                    dmrs_symbol_index{};
  uint8_t                    start_symbol{};
  uint8_t                    nof_symbols{};
  uint8_t                    nof_rx_ports{};
  uint8_t                    nof_tx_layers{};
  uint8_t                    rx_port_index{};
  uint8_t                    tx_layer_index{};
  uint8_t                    dmrs_type{1};
  uint8_t                    nof_cdm_groups_without_data{};
  bool                       transform_precoding{};
  uint16_t                   scrambling_id{};
  bool                       n_scid{};
  std::optional<double>      sinr_db;
  std::optional<double>      epre_db;
  std::optional<double>      rsrp_db;
  std::optional<double>      noise_variance;
  std::optional<double>      time_alignment_us;
  std::optional<double>      cfo_hz;
  std::optional<double>      target_code_rate;
  std::vector<uint8_t>       estimates;
};

struct gnb_metrics_json_record {
  std::vector<uint8_t> json;
};

struct class_c_portable_record {
  uint32_t             interface_id{};
  std::vector<uint8_t> metadata;
  std::vector<uint8_t> tensor;
};

using telemetry_object = std::variant<pusch_symbols_record,
                                      pusch_crc_record,
                                      srs_channel_record,
                                      pusch_dmrs_channel_record,
                                      gnb_metrics_json_record,
                                      class_c_portable_record,
                                      pusch_grid_record>;

struct telemetry_indication {
  uint16_t         telemetry_id{};
  uint16_t         cell_id{};
  uint64_t         sequence{};
  uint64_t         route_epoch{};
  uint64_t         monotonic_ns{};
  uint64_t         dropped_objects{};
  telemetry_object object;
};

// ---------------------------------------------------------------------------
// OCUDU-DAPP-MGMT-CARRIER-SM
// ---------------------------------------------------------------------------

struct management_ran_function_data {
  std::string name{"OCUDU dApp Management"};
  uint16_t    version{1};
  std::string description{"Inventory, lifecycle, configuration, models, metrics and incidents of hosted dApps"};
  std::string schema_module{"E3SM-OCUDU-DAPP-MGMT-V1"};
  uint32_t    maximum_bytes{2U * 1024U * 1024U};
};

/// Telemetry identifiers of RAN function 10 and their store interfaces.
constexpr uint16_t telemetry_id_pusch_symbols      = 1;
constexpr uint16_t telemetry_id_pusch_crc          = 2;
constexpr uint16_t telemetry_id_srs_channel        = 3;
constexpr uint16_t telemetry_id_pusch_dmrs_channel = 4;
constexpr uint16_t telemetry_id_gnb_metrics_json   = 5;
constexpr uint16_t telemetry_id_class_c_spectrum   = 6;
constexpr uint16_t telemetry_id_class_c_srs_isac   = 7;
constexpr uint16_t telemetry_id_pusch_grid         = 8;

std::optional<uint32_t> telemetry_interface_for(uint16_t telemetry_id) noexcept;
std::optional<uint16_t> telemetry_id_for(uint32_t interface_id) noexcept;

/// Built-in stream catalog advertised in the telemetry RAN-function data.
std::vector<telemetry_stream_record> default_telemetry_streams();

} // namespace ocudu::dapp::e3
