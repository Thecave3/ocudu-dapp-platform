// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3ap_protobuf_codec.h"
#include "utf8.h"
#include <array>
#include <cstring>
#include <stdexcept>
#include <type_traits>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

// ---------------------------------------------------------------------------
// Wire format
// ---------------------------------------------------------------------------

constexpr uint8_t wire_varint  = 0;
constexpr uint8_t wire_fixed64 = 1;
constexpr uint8_t wire_length  = 2;
constexpr uint8_t wire_fixed32 = 5;

/// E3Pdu fields (schemas/e3/protobuf/e3ap-shared-1.0.0.proto).
namespace field {
constexpr uint32_t pdu_id                    = 1;
constexpr uint32_t pdu_timestamp             = 2;
constexpr uint32_t setup_request             = 3;
constexpr uint32_t setup_response            = 4;
constexpr uint32_t subscription_request      = 5;
constexpr uint32_t subscription_delete       = 6;
constexpr uint32_t subscription_response     = 7;
constexpr uint32_t indication_message        = 8;
constexpr uint32_t dapp_control_action       = 9;
constexpr uint32_t dapp_report               = 10;
constexpr uint32_t xapp_control_action       = 11;
constexpr uint32_t release_message           = 12;
constexpr uint32_t message_ack               = 13;
constexpr uint32_t control_response          = 14;
constexpr uint32_t subscription_modification = 100;
constexpr uint32_t service_update            = 101;
} // namespace field

/// Bounds of the shared grammar (schemas/e3/e3ap-shared-1.0.0.asn1).
constexpr uint32_t    maximum_identifier     = 65535;
constexpr std::size_t maximum_payload_bytes  = e3ap_maximum_fragment_bytes;
constexpr std::size_t maximum_function_data  = e3ap_maximum_function_data;
constexpr std::size_t maximum_name_bytes     = 64;
constexpr std::size_t maximum_version_bytes  = 32;
constexpr std::size_t maximum_text_bytes     = 512;
constexpr std::size_t maximum_list_entries   = 256;
constexpr std::size_t maximum_ran_functions  = 64;
constexpr uint32_t    maximum_subscription_s = 86400;
constexpr uint32_t    maximum_periodicity_us = 60'000'000;
constexpr uint32_t    maximum_validity_slots = 1048575;
constexpr uint32_t    maximum_fragments      = 65536;
constexpr std::size_t maximum_tensor_rank    = 8;
constexpr std::size_t maximum_oid_arcs       = 32;
constexpr std::size_t handle_bytes           = 64;

[[noreturn]] void fail(const std::string& what)
{
  throw std::runtime_error(what);
}

constexpr std::size_t varint_size(uint64_t value) noexcept
{
  std::size_t size = 1;
  while (value >= 0x80) {
    value >>= 7;
    ++size;
  }
  return size;
}

/// Sizing pass: counts the bytes a message body serialises to.
struct size_sink {
  std::size_t size{};
  void        varint(uint64_t value) noexcept { size += varint_size(value); }
  void        raw(const uint8_t* data, std::size_t length) noexcept
  {
    static_cast<void>(data);
    size += length;
  }
};

/// Writing pass into a buffer sized by the sizing pass.
struct write_sink {
  uint8_t* cursor;
  void     varint(uint64_t value) noexcept
  {
    while (value >= 0x80) {
      *cursor++ = static_cast<uint8_t>(value | 0x80);
      value >>= 7;
    }
    *cursor++ = static_cast<uint8_t>(value);
  }
  void raw(const uint8_t* data, std::size_t length) noexcept
  {
    if (length != 0) {
      std::memcpy(cursor, data, length);
      cursor += length;
    }
  }
};

template <typename Sink>
void put_tag(Sink& sink, uint32_t number, uint8_t wire_type)
{
  sink.varint((uint64_t{number} << 3) | wire_type);
}

/// Any varint-encoded scalar, written even when zero (explicit presence).
template <typename Sink>
void put_varint(Sink& sink, uint32_t number, uint64_t value)
{
  put_tag(sink, number, wire_varint);
  sink.varint(value);
}

/// Implicit-presence scalar: omitted at its default.
template <typename Sink>
void put_scalar(Sink& sink, uint32_t number, uint64_t value)
{
  if (value != 0) {
    put_varint(sink, number, value);
  }
}

template <typename Sink, typename T>
void put_optional(Sink& sink, uint32_t number, const std::optional<T>& value)
{
  if (value) {
    put_varint(sink, number, static_cast<uint64_t>(*value));
  }
}

/// Length-delimited bytes, written even when empty (explicit presence).
template <typename Sink>
void put_length_delimited(Sink& sink, uint32_t number, const void* data, std::size_t length)
{
  put_tag(sink, number, wire_length);
  sink.varint(length);
  sink.raw(static_cast<const uint8_t*>(data), length);
}

/// Bytes or text that are absent when empty: an implicit-presence field at its default, or an
/// \c optional one whose absence the C++ types spell as an empty value.
template <typename Sink>
void put_bytes(Sink& sink, uint32_t number, const void* data, std::size_t length)
{
  if (length != 0) {
    put_length_delimited(sink, number, data, length);
  }
}

template <typename Sink>
void put_bytes(Sink& sink, uint32_t number, const std::vector<uint8_t>& value)
{
  put_bytes(sink, number, value.data(), value.size());
}

template <typename Sink>
void put_string(Sink& sink, uint32_t number, const std::string& value)
{
  put_bytes(sink, number, value.data(), value.size());
}

/// Packed repeated varints (omitted when empty).
template <typename Sink, typename T>
void put_packed(Sink& sink, uint32_t number, const std::vector<T>& values)
{
  if (values.empty()) {
    return;
  }
  std::size_t length = 0;
  for (const T value : values) {
    length += varint_size(static_cast<uint64_t>(value));
  }
  put_tag(sink, number, wire_length);
  sink.varint(length);
  for (const T value : values) {
    sink.varint(static_cast<uint64_t>(value));
  }
}

/// Embedded message: \p body is called once to size it and once more to write it.
template <typename Sink, typename Body>
void put_message(Sink& sink, uint32_t number, const Body& body)
{
  size_sink sizer;
  body(sizer);
  put_tag(sink, number, wire_length);
  sink.varint(sizer.size);
  if constexpr (!std::is_same_v<Sink, size_sink>) {
    body(sink);
  } else {
    sink.size += sizer.size;
  }
}

// ---------------------------------------------------------------------------
// Encode-side checks
// ---------------------------------------------------------------------------

uint32_t identifier(uint64_t value, const char* what)
{
  if (value < 1 || value > maximum_identifier) {
    fail(std::string(what) + " " + std::to_string(value) + " is outside 1..65535");
  }
  return static_cast<uint32_t>(value);
}

uint32_t message_id(uint32_t value, const char* what = "message id")
{
  if (value < 1) {
    fail(std::string(what) + " 0 is outside 1..4294967295");
  }
  return value;
}

void check_text(const std::string& value, std::size_t minimum, std::size_t maximum, const char* what)
{
  if (value.size() < minimum || value.size() > maximum) {
    fail(std::string(what) + " must be " + std::to_string(minimum) + ".." + std::to_string(maximum) + " bytes");
  }
  if (!valid_utf8(reinterpret_cast<const uint8_t*>(value.data()), value.size())) {
    fail(std::string(what) + " is not valid UTF-8");
  }
}

void check_bytes(const std::vector<uint8_t>& value, std::size_t minimum, std::size_t maximum, const char* what)
{
  if (value.size() < minimum || value.size() > maximum) {
    fail(std::string(what) + " must be " + std::to_string(minimum) + ".." + std::to_string(maximum) + " bytes");
  }
}

template <typename T>
void check_optional(const std::optional<T>& value, uint64_t minimum, uint64_t maximum, const char* what)
{
  if (value && (static_cast<uint64_t>(*value) < minimum || static_cast<uint64_t>(*value) > maximum)) {
    fail(std::string(what) + " " + std::to_string(static_cast<uint64_t>(*value)) + " is outside its bound");
  }
}

void check_identifier_list(const std::vector<uint16_t>& values, std::size_t maximum, const char* what)
{
  if (values.size() > maximum) {
    fail(std::string(what) + " list exceeds " + std::to_string(maximum) + " entries");
  }
  for (const uint16_t value : values) {
    if (value == 0) {
      fail(std::string(what) + " 0 is outside 1..65535");
    }
  }
}

void check_fragments(uint64_t fragment_index, uint64_t fragment_count, const char* what)
{
  if (fragment_count < 1 || fragment_count > maximum_fragments || fragment_index >= fragment_count) {
    fail(std::string(what) + " fragment " + std::to_string(fragment_index) + " of " + std::to_string(fragment_count) +
         " is invalid");
  }
}

template <typename Enum>
uint64_t enumerated(Enum value, Enum last, const char* what)
{
  if (static_cast<uint64_t>(value) > static_cast<uint64_t>(last)) {
    fail(std::string("unknown ") + what);
  }
  return static_cast<uint64_t>(value);
}

uint64_t response_code(e3ap_response_code code)
{
  return code == e3ap_response_code::positive ? 0 : 1;
}

/// The values an OBJECT IDENTIFIER can hold (X.660): a first arc of 0..2, a second arc below 40
/// under the first arcs 0 and 1, and under 2 one that still fits 32 bits with 80 added (asn1c's
/// arc width, so both encodings accept the same identifiers).
void check_oid(const std::vector<uint32_t>& arcs)
{
  if (arcs.size() < 2 || arcs.size() > maximum_oid_arcs) {
    fail("object identifier needs 2..32 arcs");
  }
  if (arcs[0] > 2 || (arcs[0] < 2 && arcs[1] >= 40) || (arcs[0] == 2 && arcs[1] > 0xffffffffU - 80)) {
    fail("object identifier is not encodable");
  }
}

// ---------------------------------------------------------------------------
// Messages (encode)
// ---------------------------------------------------------------------------

template <typename Sink>
void put_reason(Sink& sink, uint32_t cause_field, const std::optional<e3ap_cause>& cause, const std::string& detail)
{
  if (cause) {
    put_varint(sink, cause_field, enumerated(*cause, e3ap_last_cause, "E3 cause"));
  }
  check_text(detail, 0, maximum_text_bytes, "detail");
  put_string(sink, cause_field + 1, detail);
}

template <typename Sink>
void put_instance(Sink& sink, uint32_t number, const std::optional<management::identifier>& value)
{
  if (value) {
    put_length_delimited(sink, number, value->bytes.data(), value->bytes.size());
  }
}

template <typename Sink>
void put_capabilities(Sink& sink, uint32_t number, const std::optional<e3ap_capabilities>& value)
{
  if (value) {
    put_varint(sink, number, value->to_bits());
  }
}

template <typename Sink>
void put_periodicity(Sink& sink, uint32_t number, const std::optional<std::chrono::microseconds>& value)
{
  if (!value) {
    return;
  }
  if (value->count() < 0 || value->count() > maximum_periodicity_us) {
    fail("periodicity " + std::to_string(value->count()) + " us is outside 0..60000000");
  }
  put_varint(sink, number, static_cast<uint64_t>(value->count()));
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_radio_time& source)
{
  if (source.frame > 1023 || source.slots_per_frame < 1 || source.slots_per_frame > 640 ||
      source.slot >= source.slots_per_frame || source.hyper_frame.value_or(0) > 1023) {
    fail("radio time is outside its bounds");
  }
  put_scalar(sink, 1, source.frame);
  put_scalar(sink, 2, source.slot);
  put_scalar(sink, 3, source.slots_per_frame);
  put_optional(sink, 4, source.hyper_frame);
  put_optional(sink, 5, source.utc_ns);
  put_optional(sink, 6, source.cell);
}

template <typename Sink>
void put_radio_time(Sink& sink, uint32_t number, const std::optional<e3ap_radio_time>& source)
{
  if (source) {
    put_message(sink, number, [&](auto& inner) { put_body(inner, *source); });
  }
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_time_target& source)
{
  if (std::holds_alternative<e3ap_next_slot>(source)) {
    // The NULL alternative: a member of the oneof whose value carries nothing.
    put_varint(sink, 1, 1);
  } else if (const auto* absolute = std::get_if<e3ap_radio_time>(&source)) {
    put_message(sink, 2, [&](auto& inner) { put_body(inner, *absolute); });
  } else {
    const auto slots = std::get<e3ap_relative_slots>(source).slots;
    if (slots < 1 || slots > 20480) {
      fail("relative target slots are outside 1..20480");
    }
    put_varint(sink, 3, slots);
  }
}

template <typename Sink>
void put_alignment(Sink& sink, uint32_t number, const std::optional<e3ap_time_alignment>& source)
{
  if (!source) {
    return;
  }
  if (source->every_n_slots < 1 || source->every_n_slots > 10240 || source->phase >= source->every_n_slots) {
    fail("time alignment is outside its bounds");
  }
  put_message(sink, number, [&](auto& inner) {
    put_scalar(inner, 1, source->every_n_slots);
    put_scalar(inner, 2, source->phase);
    put_optional(inner, 3, source->cell);
  });
}

/// The parameters a subscription request and a subscription modification share, at consecutive
/// field numbers from \p first: subscriptionData, deliveryMode, minimumByReferenceBytes,
/// timeAlignment.
template <typename Sink, typename Message>
void put_subscription_parameters(Sink& sink, uint32_t first, const Message& source)
{
  check_bytes(source.subscription_data, 0, maximum_function_data, "subscriptionData");
  check_optional(source.minimum_by_reference_bytes, 0, e3ap_maximum_payload_bytes, "minimumByReferenceBytes");
  put_bytes(sink, first, source.subscription_data);
  if (source.delivery_mode) {
    put_varint(
        sink, first + 1, enumerated(*source.delivery_mode, e3ap_delivery_mode::by_reference, "E3 delivery mode"));
  }
  put_optional(sink, first + 2, source.minimum_by_reference_bytes);
  put_alignment(sink, first + 3, source.time_alignment);
}

/// Fragment bookkeeping at consecutive field numbers from \p first: fragmentIndex, fragmentCount,
/// payloadBytes. A whole payload writes nothing, so it is the bytes a peer without the
/// fragmentation capability writes; the size of the whole is stated only next to a fragment count.
template <typename Sink>
void put_fragments(Sink&                          sink,
                   uint32_t                       first,
                   uint16_t                       fragment_index,
                   uint32_t                       fragment_count,
                   const std::optional<uint32_t>& payload_bytes,
                   const char*                    what)
{
  check_fragments(fragment_index, fragment_count, what);
  if (fragment_index != 0) {
    put_varint(sink, first, fragment_index);
  }
  if (fragment_count != 1) {
    put_varint(sink, first + 1, fragment_count);
    check_optional(payload_bytes, 1, e3ap_maximum_payload_bytes, "payload bytes");
    put_optional(sink, first + 2, payload_bytes);
  }
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_shared_region& source)
{
  check_text(source.region_name, 1, maximum_name_bytes, "shared region name");
  if (source.nof_rows < 1 || source.row_bytes == 0) {
    fail("shared region needs at least one non-empty row");
  }
  put_scalar(sink, 1, enumerated(source.memory_domain, e3ap_memory_domain::shared_fd, "E3 memory domain"));
  put_string(sink, 2, source.region_name);
  put_scalar(sink, 3, source.region_bytes);
  put_scalar(sink, 4, source.header_bytes);
  put_scalar(sink, 5, source.row_bytes);
  put_scalar(sink, 6, source.nof_rows);
  put_scalar(sink, 7, source.layout_version);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_tensor_location& source)
{
  if (const auto* shared = std::get_if<e3ap_posix_shared_location>(&source)) {
    check_text(shared->region_name, 1, maximum_name_bytes, "tensor region name");
    put_message(sink, 1, [&](auto& inner) {
      put_string(inner, 1, shared->region_name);
      put_scalar(inner, 2, shared->row_index);
      put_scalar(inner, 3, shared->byte_offset);
    });
  } else {
    const auto& ipc = std::get<e3ap_accelerator_ipc_location>(source);
    put_message(sink, 2, [&](auto& inner) {
      put_scalar(inner, 1, ipc.device_ordinal);
      put_scalar(inner, 2, ipc.allocation_id);
      put_bytes(inner, 3, ipc.memory_handle.data(), ipc.memory_handle.size());
      if (ipc.ready_event_handle) {
        put_length_delimited(inner, 4, ipc.ready_event_handle->data(), ipc.ready_event_handle->size());
      }
      put_scalar(inner, 5, ipc.byte_offset);
    });
  }
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_tensor_descriptor& source)
{
  if (source.dimensions.size() > maximum_tensor_rank || source.byte_strides.size() > maximum_tensor_rank) {
    fail("tensor descriptor carries more than eight dimensions");
  }
  put_scalar(sink, 1, enumerated(source.memory_domain, e3ap_memory_domain::shared_fd, "E3 memory domain"));
  put_message(sink, 2, [&](auto& inner) { put_body(inner, source.location); });
  put_scalar(sink, 3, source.byte_length);
  put_scalar(sink, 4, source.generation);
  if (source.element_type) {
    put_varint(sink, 5, enumerated(*source.element_type, e3ap_element_type::complex_fp32, "E3 element type"));
  }
  put_packed(sink, 6, source.dimensions);
  put_packed(sink, 7, source.byte_strides);
  put_optional(sink, 8, source.layout_id);
  put_optional(sink, 9, source.lease_expiry_ns);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_setup_request& source)
{
  check_text(source.e3ap_protocol_version, 1, maximum_version_bytes, "e3apProtocolVersion");
  check_text(source.dapp_name, 1, maximum_name_bytes, "dAppName");
  check_text(source.dapp_version, 1, maximum_version_bytes, "dAppVersion");
  check_text(source.vendor, 1, maximum_name_bytes, "vendor");
  put_string(sink, 1, source.e3ap_protocol_version);
  put_string(sink, 2, source.dapp_name);
  put_string(sink, 3, source.dapp_version);
  put_string(sink, 4, source.vendor);
  put_capabilities(sink, 100, source.capabilities);
  put_instance(sink, 101, source.dapp_instance);
}

/// The dotted form of an object identifier ("1.3.6.1.4.1.53148.1.1.2.2"); written straight into
/// the sink so that encoding allocates nothing for it.
template <typename Sink>
void put_oid(Sink& sink, uint32_t number, const std::vector<uint32_t>& arcs)
{
  if (arcs.empty()) {
    return;
  }
  check_oid(arcs);
  // Up to 32 arcs of at most ten digits, and the dots between them.
  std::array<char, maximum_oid_arcs * 11> text{};
  std::size_t                             size = 0;
  for (const uint32_t arc : arcs) {
    if (size != 0) {
      text[size++] = '.';
    }
    char        digits[10];
    std::size_t count = 0;
    uint32_t    rest  = arc;
    do {
      digits[count++] = static_cast<char>('0' + rest % 10);
      rest /= 10;
    } while (rest != 0);
    while (count != 0) {
      text[size++] = digits[--count];
    }
  }
  put_length_delimited(sink, number, text.data(), size);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_ran_function_definition& source)
{
  check_identifier_list(source.telemetry_identifiers, maximum_list_entries, "telemetry identifier");
  check_identifier_list(source.control_identifiers, maximum_list_entries, "control identifier");
  check_bytes(source.ran_function_data, 1, maximum_function_data, "ranFunctionData");
  check_text(source.ran_function_name, 0, maximum_name_bytes, "ranFunctionName");
  check_text(source.ran_function_version, 0, maximum_version_bytes, "ranFunctionVersion");
  put_scalar(sink, 1, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_packed(sink, 2, source.telemetry_identifiers);
  put_packed(sink, 3, source.control_identifiers);
  put_bytes(sink, 4, source.ran_function_data);
  put_string(sink, 100, source.ran_function_name);
  put_string(sink, 101, source.ran_function_version);
  put_oid(sink, 102, source.ran_function_oid);
}

template <typename Sink>
void put_ran_functions(Sink& sink, uint32_t number, const std::vector<e3ap_ran_function_definition>& functions)
{
  if (functions.size() > maximum_ran_functions) {
    fail("RAN function list exceeds its bound");
  }
  for (const auto& function : functions) {
    put_message(sink, number, [&](auto& inner) { put_body(inner, function); });
  }
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_setup_response& source)
{
  check_text(source.ran_identifier, 1, maximum_name_bytes, "ranIdentifier");
  put_scalar(sink, 1, message_id(source.request_id, "request id"));
  put_scalar(sink, 2, response_code(source.response_code));
  if (source.e3ap_protocol_version) {
    check_text(*source.e3ap_protocol_version, 1, maximum_version_bytes, "e3apProtocolVersion");
    put_length_delimited(sink, 3, source.e3ap_protocol_version->data(), source.e3ap_protocol_version->size());
  }
  if (source.dapp_identifier) {
    put_varint(sink, 4, identifier(*source.dapp_identifier, "dApp identifier"));
  }
  put_string(sink, 5, source.ran_identifier);
  // A repeated field: an empty list that is present (ran_functions_present) has no encoding.
  put_ran_functions(sink, 6, source.ran_functions);
  put_reason(sink, 7, source.cause, source.detail);
  put_capabilities(sink, 100, source.capabilities);
  put_instance(sink, 101, source.ran_instance);
  check_optional(source.maximum_payload_bytes, 1, e3ap_maximum_payload_bytes, "maximumPayloadBytes");
  check_optional(source.maximum_fragment_bytes, 1, e3ap_maximum_fragment_bytes, "maximumFragmentBytes");
  put_optional(sink, 102, source.maximum_payload_bytes);
  put_optional(sink, 103, source.maximum_fragment_bytes);
  if (source.data_channel) {
    check_text(source.data_channel->path, 1, maximum_text_bytes, "data channel path");
    put_message(sink, 104, [&](auto& inner) {
      put_string(inner, 1, source.data_channel->path);
      put_length_delimited(inner, 2, source.data_channel->token.bytes.data(), source.data_channel->token.bytes.size());
    });
  }
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_subscription_request& source)
{
  check_identifier_list(source.telemetry_identifiers, maximum_list_entries, "telemetry identifier");
  check_identifier_list(source.control_identifiers, maximum_list_entries, "control identifier");
  check_optional(source.subscription_time_s, 0, maximum_subscription_s, "subscription time");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_packed(sink, 3, source.telemetry_identifiers);
  put_packed(sink, 4, source.control_identifiers);
  put_optional(sink, 5, source.subscription_time_s);
  put_periodicity(sink, 6, source.periodicity);
  put_subscription_parameters(sink, 100, source);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_subscription_delete& source)
{
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.subscription_id, "subscription identifier"));
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_subscription_response& source)
{
  put_scalar(sink, 1, message_id(source.request_id, "request id"));
  put_scalar(sink, 2, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 3, response_code(source.response_code));
  if (source.subscription_id) {
    put_varint(sink, 4, identifier(*source.subscription_id, "subscription identifier"));
  }
  // IdentifierList wrappers: an absent list and an empty one differ.
  if (source.telemetry_identifiers) {
    check_identifier_list(*source.telemetry_identifiers, maximum_list_entries, "telemetry identifier");
    put_message(sink, 5, [&](auto& inner) { put_packed(inner, 1, *source.telemetry_identifiers); });
  }
  if (source.control_identifiers) {
    check_identifier_list(*source.control_identifiers, maximum_list_entries, "control identifier");
    put_message(sink, 6, [&](auto& inner) { put_packed(inner, 1, *source.control_identifiers); });
  }
  if (source.ran_function_identifier) {
    put_varint(sink, 7, identifier(*source.ran_function_identifier, "RAN function identifier"));
  }
  put_periodicity(sink, 8, source.periodicity);
  put_reason(sink, 9, source.cause, source.detail);
  if (source.shared_region) {
    put_message(sink, 100, [&](auto& inner) { put_body(inner, *source.shared_region); });
  }
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_subscription_modification& source)
{
  check_optional(source.subscription_time_s, 0, maximum_subscription_s, "subscription time");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.subscription_id, "subscription identifier"));
  put_optional(sink, 3, source.subscription_time_s);
  put_periodicity(sink, 4, source.periodicity);
  put_subscription_parameters(sink, 5, source);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_service_update& source)
{
  check_identifier_list(source.removed_ran_functions, maximum_ran_functions, "removed RAN function identifier");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_ran_functions(sink, 2, source.ran_functions);
  put_packed(sink, 3, source.removed_ran_functions);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_indication_message& source)
{
  check_bytes(source.protocol_data, 1, maximum_payload_bytes, "protocolData");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_bytes(sink, 3, source.protocol_data);
  if (source.subscription_id) {
    put_varint(sink, 100, identifier(*source.subscription_id, "subscription identifier"));
  }
  if (source.telemetry_identifier) {
    put_varint(sink, 101, identifier(*source.telemetry_identifier, "telemetry identifier"));
  }
  put_optional(sink, 102, source.sequence);
  put_fragments(sink, 103, source.fragment_index, source.fragment_count, source.payload_bytes, "indication");
  if (source.by_reference) {
    put_message(sink, 106, [&](auto& inner) { put_body(inner, *source.by_reference); });
  }
  put_radio_time(sink, 107, source.radio_time);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_dapp_control_action& source)
{
  check_bytes(source.action_data, 1, maximum_payload_bytes, "actionData");
  check_optional(source.validity_slots, 0, maximum_validity_slots, "validity slots");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_scalar(sink, 3, identifier(source.control_identifier, "control identifier"));
  put_bytes(sink, 4, source.action_data);
  if (source.sequence_identifier) {
    put_scalar(sink, 5, message_id(*source.sequence_identifier, "sequence identifier"));
  }
  put_scalar(sink, 6, source.request_ack ? 1 : 0);
  put_fragments(sink, 100, source.fragment_index, source.fragment_count, source.payload_bytes, "control action");
  if (source.target_time) {
    put_message(sink, 103, [&](auto& inner) { put_body(inner, *source.target_time); });
  }
  put_optional(sink, 104, source.validity_slots);
}

/// E3-SequenceID is mandatory on reports and xApp controls.
uint32_t required_sequence(const std::optional<uint32_t>& value, const char* what)
{
  if (!value) {
    fail(std::string(what) + " needs a sequence identifier");
  }
  return message_id(*value, "sequence identifier");
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_dapp_report& source)
{
  check_bytes(source.report_data, 1, maximum_payload_bytes, "reportData");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_bytes(sink, 3, source.report_data);
  put_scalar(sink, 4, required_sequence(source.sequence_identifier, "E3-DAppReport"));
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_xapp_control_action& source)
{
  check_bytes(source.xapp_control_data, 1, maximum_payload_bytes, "xAppControlData");
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 2, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_bytes(sink, 3, source.xapp_control_data);
  put_scalar(sink, 4, required_sequence(source.sequence_identifier, "E3-XAppControlAction"));
  put_scalar(sink, 5, source.request_ack ? 1 : 0);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_release_message& source)
{
  put_scalar(sink, 1, identifier(source.dapp_identifier, "dApp identifier"));
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_message_ack& source)
{
  put_scalar(sink, 1, message_id(source.request_id, "request id"));
  put_scalar(sink, 2, response_code(source.response_code));
  put_reason(sink, 3, source.cause, source.detail);
}

template <typename Sink>
void put_body(Sink& sink, const e3ap_control_response& source)
{
  check_bytes(source.control_outcome, 0, maximum_payload_bytes, "controlOutcome");
  put_scalar(sink, 1, message_id(source.request_id, "request id"));
  put_scalar(sink, 2, identifier(source.dapp_identifier, "dApp identifier"));
  put_scalar(sink, 3, identifier(source.ran_function_identifier, "RAN function identifier"));
  put_scalar(sink, 4, identifier(source.control_identifier, "control identifier"));
  put_scalar(sink, 5, response_code(source.response_code));
  put_reason(sink, 6, source.cause, source.detail);
  put_bytes(sink, 8, source.control_outcome);
  put_fragments(sink, 100, source.fragment_index, source.fragment_count, source.payload_bytes, "control response");
  put_radio_time(sink, 103, source.applied_time);
}

template <typename T>
constexpr uint32_t message_field() noexcept
{
  if constexpr (std::is_same_v<T, e3ap_setup_request>) {
    return field::setup_request;
  } else if constexpr (std::is_same_v<T, e3ap_setup_response>) {
    return field::setup_response;
  } else if constexpr (std::is_same_v<T, e3ap_subscription_request>) {
    return field::subscription_request;
  } else if constexpr (std::is_same_v<T, e3ap_subscription_delete>) {
    return field::subscription_delete;
  } else if constexpr (std::is_same_v<T, e3ap_subscription_response>) {
    return field::subscription_response;
  } else if constexpr (std::is_same_v<T, e3ap_indication_message>) {
    return field::indication_message;
  } else if constexpr (std::is_same_v<T, e3ap_dapp_control_action>) {
    return field::dapp_control_action;
  } else if constexpr (std::is_same_v<T, e3ap_dapp_report>) {
    return field::dapp_report;
  } else if constexpr (std::is_same_v<T, e3ap_xapp_control_action>) {
    return field::xapp_control_action;
  } else if constexpr (std::is_same_v<T, e3ap_release_message>) {
    return field::release_message;
  } else if constexpr (std::is_same_v<T, e3ap_message_ack>) {
    return field::message_ack;
  } else if constexpr (std::is_same_v<T, e3ap_control_response>) {
    return field::control_response;
  } else if constexpr (std::is_same_v<T, e3ap_subscription_modification>) {
    return field::subscription_modification;
  } else {
    static_assert(std::is_same_v<T, e3ap_service_update>);
    return field::service_update;
  }
}

template <typename Sink>
void put_pdu(Sink& sink, const e3ap_pdu& pdu)
{
  put_scalar(sink, field::pdu_id, message_id(pdu.id));
  if (pdu.timestamp_ns) {
    put_scalar(sink, field::pdu_timestamp, static_cast<uint64_t>(*pdu.timestamp_ns));
  }
  std::visit(
      [&](const auto& message) {
        using message_type = std::decay_t<decltype(message)>;
        put_message(sink, message_field<message_type>(), [&](auto& inner) { put_body(inner, message); });
      },
      pdu.message);
}

// ---------------------------------------------------------------------------
// Wire reader
// ---------------------------------------------------------------------------

using byte_span = ocudu::span<const uint8_t>;

struct reader {
  const uint8_t* cursor;
  const uint8_t* end;

  explicit reader(byte_span bytes) : cursor(bytes.data()), end(bytes.data() + bytes.size()) {}

  bool done() const noexcept { return cursor == end; }

  uint64_t varint()
  {
    uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
      if (cursor == end) {
        fail("truncated Protobuf varint");
      }
      const uint8_t byte = *cursor++;
      if (shift == 63 && byte > 1) {
        fail("Protobuf varint overflows 64 bits");
      }
      value |= uint64_t{byte & 0x7fU} << shift;
      if ((byte & 0x80) == 0) {
        return value;
      }
    }
    fail("Protobuf varint is longer than 10 bytes");
  }

  /// Next field: number and wire type.
  std::pair<uint32_t, uint8_t> tag()
  {
    const uint64_t key    = varint();
    const uint64_t number = key >> 3;
    const auto     type   = static_cast<uint8_t>(key & 7);
    if (number < 1 || number > 536870911) {
      fail("invalid Protobuf field number");
    }
    return {static_cast<uint32_t>(number), type};
  }

  byte_span length_delimited()
  {
    const uint64_t length = varint();
    if (length > static_cast<uint64_t>(end - cursor)) {
      fail("truncated Protobuf length-delimited field");
    }
    byte_span result(cursor, static_cast<std::size_t>(length));
    cursor += length;
    return result;
  }

  void skip_bytes(std::size_t count)
  {
    if (count > static_cast<std::size_t>(end - cursor)) {
      fail("truncated Protobuf field");
    }
    cursor += count;
  }

  /// Skips a field this codec does not read (libprotobuf keeps it as unknown).
  void skip(uint8_t type)
  {
    switch (type) {
      case wire_varint:
        varint();
        return;
      case wire_fixed64:
        skip_bytes(8);
        return;
      case wire_length:
        length_delimited();
        return;
      case wire_fixed32:
        skip_bytes(4);
        return;
      default:
        // Groups (3, 4) do not exist in proto3; 6 and 7 are not wire types.
        fail("unsupported Protobuf wire type " + std::to_string(type));
    }
  }
};

/// Decodes one message body: \p on_field(number, type, reader) returns false for fields it does
/// not read, which are then skipped. A known field arriving with an unexpected wire type is unknown
/// to libprotobuf too, so the handlers check the type themselves.
template <typename Handler>
void read_message(byte_span bytes, const Handler& on_field)
{
  reader input(bytes);
  while (!input.done()) {
    const auto [number, type] = input.tag();
    if (!on_field(number, type, input)) {
      input.skip(type);
    }
  }
}

/// A singular embedded message. Protobuf merges a singular message that occurs more than once,
/// which equals parsing the concatenation of the occurrences; the usual single occurrence is read
/// in place.
struct submessage {
  void add(byte_span part)
  {
    if (!present) {
      first   = part;
      present = true;
      return;
    }
    if (!is_joined) {
      joined.assign(first.begin(), first.end());
      is_joined = true;
    }
    joined.insert(joined.end(), part.begin(), part.end());
  }
  void clear() noexcept
  {
    present   = false;
    is_joined = false;
    joined.clear();
  }
  byte_span bytes() const noexcept { return is_joined ? byte_span(joined.data(), joined.size()) : first; }
  explicit  operator bool() const noexcept { return present; }

private:
  byte_span            first;
  std::vector<uint8_t> joined;
  bool                 present{false};
  bool                 is_joined{false};
};

/// Repeated varint scalars, packed or not; values are appended (repeated fields merge).
template <typename T>
bool read_repeated(uint8_t         type,
                   reader&         input,
                   std::vector<T>& destination,
                   uint64_t        minimum,
                   uint64_t        maximum,
                   std::size_t     maximum_count,
                   const char*     what)
{
  const auto append = [&](uint64_t value) {
    if constexpr (sizeof(T) <= sizeof(uint32_t)) {
      // proto uint32 keeps the low 32 bits
      value = static_cast<uint32_t>(value);
    }
    if (value < minimum || value > maximum) {
      fail(std::string(what) + " " + std::to_string(value) + " is outside its bound");
    }
    if (destination.size() == maximum_count) {
      fail(std::string(what) + " list exceeds " + std::to_string(maximum_count) + " entries");
    }
    destination.push_back(static_cast<T>(value));
  };
  if (type == wire_varint) {
    append(input.varint());
    return true;
  }
  if (type == wire_length) {
    reader packed(input.length_delimited());
    while (!packed.done()) {
      append(packed.varint());
    }
    return true;
  }
  return false;
}

bool read_identifiers(uint8_t                type,
                      reader&                input,
                      std::vector<uint16_t>& destination,
                      std::size_t            maximum_count,
                      const char*            what)
{
  return read_repeated(type, input, destination, 1, maximum_identifier, maximum_count, what);
}

uint32_t read_uint32(reader& input)
{
  return static_cast<uint32_t>(input.varint());
}

uint32_t read_ranged(reader& input, uint32_t minimum, uint32_t maximum, const char* what)
{
  const uint32_t value = read_uint32(input);
  if (value < minimum || value > maximum) {
    fail(std::string(what) + " " + std::to_string(value) + " is outside its bound");
  }
  return value;
}

uint16_t read_u16(reader& input, const char* what)
{
  return static_cast<uint16_t>(read_ranged(input, 0, 65535, what));
}

uint16_t read_identifier(reader& input, const char* what)
{
  return static_cast<uint16_t>(read_ranged(input, 1, maximum_identifier, what));
}

/// An identifier in an implicit-presence field: zero is what an absent field reads as.
uint16_t required_identifier(uint32_t value, const char* what)
{
  if (value < 1 || value > maximum_identifier) {
    fail(std::string(what) + " " + std::to_string(value) + " is outside 1..65535");
  }
  return static_cast<uint16_t>(value);
}

uint32_t required_message_id(uint32_t value, const char* what = "message id")
{
  if (value < 1) {
    fail(std::string(what) + " is missing (0 is outside 1..4294967295)");
  }
  return value;
}

std::string read_text(reader& input, std::size_t minimum, std::size_t maximum, const char* what)
{
  const auto bytes = input.length_delimited();
  if (bytes.size() < minimum || bytes.size() > maximum) {
    fail(std::string(what) + " must be " + std::to_string(minimum) + ".." + std::to_string(maximum) + " bytes");
  }
  if (!valid_utf8(bytes.data(), bytes.size())) {
    fail(std::string(what) + " is not valid UTF-8");
  }
  return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

void require_text(const std::string& value, const char* what)
{
  if (value.empty()) {
    fail(std::string(what) + " is missing");
  }
}

std::vector<uint8_t> read_bytes(reader& input, std::size_t minimum, std::size_t maximum, const char* what)
{
  const auto bytes = input.length_delimited();
  if (bytes.size() < minimum || bytes.size() > maximum) {
    fail(std::string(what) + " must be " + std::to_string(minimum) + ".." + std::to_string(maximum) + " bytes");
  }
  return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

void require_payload(const std::vector<uint8_t>& value, const char* what)
{
  if (value.empty()) {
    fail(std::string(what) + " must not be empty");
  }
}

template <std::size_t Size>
std::array<uint8_t, Size> read_fixed(reader& input, const char* what)
{
  const auto bytes = input.length_delimited();
  if (bytes.size() != Size) {
    fail(std::string(what) + " must be " + std::to_string(Size) + " bytes");
  }
  std::array<uint8_t, Size> result;
  std::memcpy(result.data(), bytes.data(), Size);
  return result;
}

management::identifier read_instance(reader& input, const char* what)
{
  management::identifier result;
  result.bytes = read_fixed<16>(input, what);
  return result;
}

e3ap_response_code read_response_code(reader& input)
{
  // proto3 enums are open; libe3 maps unknown values to POSITIVE, which would turn a garbled
  // rejection into an acceptance, so they are refused here.
  const uint64_t value = input.varint();
  if (value == 0) {
    return e3ap_response_code::positive;
  }
  if (value == 1) {
    return e3ap_response_code::negative;
  }
  fail("unknown response code " + std::to_string(static_cast<int32_t>(value)));
}

template <typename Enum>
Enum read_enum(reader& input, Enum last, const char* what)
{
  const uint64_t value = input.varint();
  if (value > static_cast<uint64_t>(last)) {
    fail(std::string("unknown ") + what + " " + std::to_string(static_cast<int32_t>(value)));
  }
  return static_cast<Enum>(value);
}

/// E3-Cause is extensible: a newer peer's cause reads as unspecified.
e3ap_cause read_cause(reader& input)
{
  const uint64_t value = input.varint();
  return value > static_cast<uint64_t>(e3ap_last_cause) ? e3ap_cause::unspecified : static_cast<e3ap_cause>(value);
}

std::chrono::microseconds read_periodicity(reader& input)
{
  return std::chrono::microseconds(read_ranged(input, 0, maximum_periodicity_us, "periodicity"));
}

/// The dotted form of an object identifier: decimal arcs without sign, space or leading zero.
std::vector<uint32_t> read_oid(reader& input)
{
  const auto            text = input.length_delimited();
  std::vector<uint32_t> arcs;
  std::size_t           index = 0;
  while (true) {
    const std::size_t start = index;
    uint64_t          arc   = 0;
    while (index != text.size() && text[index] >= '0' && text[index] <= '9') {
      arc = arc * 10 + static_cast<uint64_t>(text[index] - '0');
      if (arc > 0xffffffffULL) {
        fail("object identifier arc exceeds 32 bits");
      }
      ++index;
    }
    if (index == start || (index - start > 1 && text[start] == '0')) {
      fail("object identifier is malformed");
    }
    if (arcs.size() == maximum_oid_arcs) {
      fail("object identifier has more than 32 arcs");
    }
    arcs.push_back(static_cast<uint32_t>(arc));
    if (index == text.size()) {
      break;
    }
    if (text[index] != '.') {
      fail("object identifier is malformed");
    }
    ++index;
  }
  check_oid(arcs);
  return arcs;
}

// ---------------------------------------------------------------------------
// Messages (decode)
// ---------------------------------------------------------------------------

#define E3_EXPECT(wire)                                                                                                \
  if (type != (wire)) {                                                                                                \
    return false;                                                                                                      \
  }

e3ap_radio_time read_radio_time(byte_span bytes)
{
  e3ap_radio_time result;
  result.slots_per_frame = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    E3_EXPECT(wire_varint);
    switch (number) {
      case 1:
        result.frame = static_cast<uint16_t>(read_ranged(input, 0, 1023, "frame"));
        return true;
      case 2:
        result.slot = static_cast<uint16_t>(read_ranged(input, 0, 639, "slot"));
        return true;
      case 3:
        result.slots_per_frame = static_cast<uint16_t>(read_ranged(input, 0, 640, "slots per frame"));
        return true;
      case 4:
        result.hyper_frame = static_cast<uint16_t>(read_ranged(input, 0, 1023, "hyper frame"));
        return true;
      case 5:
        result.utc_ns = input.varint();
        return true;
      case 6:
        result.cell = read_u16(input, "cell");
        return true;
      default:
        return false;
    }
  });
  if (result.slots_per_frame < 1) {
    fail("slots per frame is missing");
  }
  if (result.slot >= result.slots_per_frame) {
    fail("slot exceeds the slots of a frame");
  }
  return result;
}

std::optional<e3ap_radio_time> read_optional_radio_time(const submessage& source)
{
  if (!source) {
    return std::nullopt;
  }
  return read_radio_time(source.bytes());
}

e3ap_time_target read_time_target(byte_span bytes)
{
  // A oneof: the last member on the wire is the one that is set.
  uint32_t   member         = 0;
  uint32_t   relative_slots = 0;
  submessage absolute;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        input.varint();
        break;
      case 2:
        E3_EXPECT(wire_length);
        if (member != 2) {
          absolute.clear();
        }
        absolute.add(input.length_delimited());
        break;
      case 3:
        E3_EXPECT(wire_varint);
        relative_slots = read_uint32(input);
        break;
      default:
        return false;
    }
    member = number;
    return true;
  });
  switch (member) {
    case 1:
      return e3ap_next_slot{};
    case 2:
      return read_radio_time(absolute.bytes());
    case 3:
      if (relative_slots < 1 || relative_slots > 20480) {
        fail("relative target slots are outside 1..20480");
      }
      return e3ap_relative_slots{static_cast<uint16_t>(relative_slots)};
    default:
      fail("unknown target time");
  }
}

e3ap_time_alignment read_alignment(byte_span bytes)
{
  e3ap_time_alignment result;
  result.every_n_slots = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    E3_EXPECT(wire_varint);
    switch (number) {
      case 1:
        result.every_n_slots = static_cast<uint16_t>(read_ranged(input, 0, 10240, "alignment period"));
        return true;
      case 2:
        result.phase = static_cast<uint16_t>(read_ranged(input, 0, 10239, "alignment phase"));
        return true;
      case 3:
        result.cell = read_u16(input, "cell");
        return true;
      default:
        return false;
    }
  });
  if (result.every_n_slots < 1) {
    fail("alignment period is missing");
  }
  if (result.phase >= result.every_n_slots) {
    fail("alignment phase exceeds its period");
  }
  return result;
}

e3ap_data_channel read_data_channel(byte_span bytes)
{
  e3ap_data_channel result;
  bool              token = false;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    E3_EXPECT(wire_length);
    switch (number) {
      case 1:
        result.path = read_text(input, 0, maximum_text_bytes, "data channel path");
        return true;
      case 2:
        result.token = read_instance(input, "data channel token");
        token        = true;
        return true;
      default:
        return false;
    }
  });
  if (result.path.empty()) {
    fail("data channel path must not be empty");
  }
  if (!token) {
    fail("data channel token is missing");
  }
  return result;
}

e3ap_shared_region read_region(byte_span bytes)
{
  e3ap_shared_region result;
  result.memory_domain  = e3ap_memory_domain::host;
  result.header_bytes   = 0;
  result.layout_version = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.memory_domain = read_enum(input, e3ap_memory_domain::shared_fd, "E3 memory domain");
        return true;
      case 2:
        E3_EXPECT(wire_length);
        result.region_name = read_text(input, 0, maximum_name_bytes, "shared region name");
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        result.region_bytes = input.varint();
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        result.header_bytes = read_u16(input, "shared region header bytes");
        return true;
      case 5:
        E3_EXPECT(wire_varint);
        result.row_bytes = input.varint();
        return true;
      case 6:
        E3_EXPECT(wire_varint);
        result.nof_rows = read_u16(input, "shared region rows");
        return true;
      case 7:
        E3_EXPECT(wire_varint);
        result.layout_version = read_u16(input, "shared region layout version");
        return true;
      default:
        return false;
    }
  });
  if (result.region_name.empty() || result.row_bytes == 0 || result.nof_rows == 0) {
    fail("shared region is malformed");
  }
  return result;
}

e3ap_posix_shared_location read_posix_shared(byte_span bytes)
{
  e3ap_posix_shared_location result;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_length);
        result.region_name = read_text(input, 0, maximum_name_bytes, "tensor region name");
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        result.row_index = read_u16(input, "tensor row index");
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        result.byte_offset = input.varint();
        return true;
      default:
        return false;
    }
  });
  require_text(result.region_name, "tensor region name");
  return result;
}

e3ap_accelerator_ipc_location read_accelerator_ipc(byte_span bytes)
{
  e3ap_accelerator_ipc_location result;
  bool                          handle = false;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.device_ordinal = read_u16(input, "tensor device ordinal");
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        result.allocation_id = input.varint();
        return true;
      case 3:
        E3_EXPECT(wire_length);
        result.memory_handle = read_fixed<handle_bytes>(input, "accelerator memory handle");
        handle               = true;
        return true;
      case 4:
        E3_EXPECT(wire_length);
        result.ready_event_handle = read_fixed<handle_bytes>(input, "accelerator event handle");
        return true;
      case 5:
        E3_EXPECT(wire_varint);
        result.byte_offset = input.varint();
        return true;
      default:
        return false;
    }
  });
  if (!handle) {
    fail("accelerator memory handle is missing");
  }
  return result;
}

e3ap_tensor_location read_location(byte_span bytes)
{
  uint32_t   member = 0;
  submessage body;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    if ((number != 1 && number != 2) || type != wire_length) {
      return false;
    }
    if (number != member) {
      body.clear();
      member = number;
    }
    body.add(input.length_delimited());
    return true;
  });
  switch (member) {
    case 1:
      return read_posix_shared(body.bytes());
    case 2:
      return read_accelerator_ipc(body.bytes());
    default:
      fail("unknown tensor location");
  }
}

e3ap_tensor_descriptor read_descriptor(byte_span bytes)
{
  e3ap_tensor_descriptor result;
  result.memory_domain = e3ap_memory_domain::host;
  submessage location;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.memory_domain = read_enum(input, e3ap_memory_domain::shared_fd, "E3 memory domain");
        return true;
      case 2:
        E3_EXPECT(wire_length);
        location.add(input.length_delimited());
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        result.byte_length = input.varint();
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        result.generation = input.varint();
        return true;
      case 5:
        E3_EXPECT(wire_varint);
        result.element_type = read_enum(input, e3ap_element_type::complex_fp32, "E3 element type");
        return true;
      case 6:
        return read_repeated(type, input, result.dimensions, 0, 0xffffffffULL, maximum_tensor_rank, "tensor dimension");
      case 7:
        return read_repeated(type, input, result.byte_strides, 0, ~uint64_t{0}, maximum_tensor_rank, "tensor stride");
      case 8:
        E3_EXPECT(wire_varint);
        result.layout_id = read_u16(input, "layout id");
        return true;
      case 9:
        E3_EXPECT(wire_varint);
        result.lease_expiry_ns = input.varint();
        return true;
      default:
        return false;
    }
  });
  if (!location) {
    fail("tensor descriptor misses its location");
  }
  result.location = read_location(location.bytes());
  return result;
}

e3ap_setup_request read_setup_request(byte_span bytes)
{
  e3ap_setup_request result;
  result.e3ap_protocol_version.clear();
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_length);
        result.e3ap_protocol_version = read_text(input, 0, maximum_version_bytes, "e3apProtocolVersion");
        return true;
      case 2:
        E3_EXPECT(wire_length);
        result.dapp_name = read_text(input, 0, maximum_name_bytes, "dAppName");
        return true;
      case 3:
        E3_EXPECT(wire_length);
        result.dapp_version = read_text(input, 0, maximum_version_bytes, "dAppVersion");
        return true;
      case 4:
        E3_EXPECT(wire_length);
        result.vendor = read_text(input, 0, maximum_name_bytes, "vendor");
        return true;
      case 100:
        E3_EXPECT(wire_varint);
        result.capabilities = e3ap_capabilities(input.varint());
        return true;
      case 101:
        E3_EXPECT(wire_length);
        result.dapp_instance = read_instance(input, "dAppInstance");
        return true;
      default:
        return false;
    }
  });
  require_text(result.e3ap_protocol_version, "e3apProtocolVersion");
  require_text(result.dapp_name, "dAppName");
  require_text(result.dapp_version, "dAppVersion");
  require_text(result.vendor, "vendor");
  return result;
}

e3ap_ran_function_definition read_ran_function(byte_span bytes)
{
  e3ap_ran_function_definition result;
  uint32_t                     function = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        function = read_uint32(input);
        return true;
      case 2:
        return read_identifiers(
            type, input, result.telemetry_identifiers, maximum_list_entries, "telemetry identifier");
      case 3:
        return read_identifiers(type, input, result.control_identifiers, maximum_list_entries, "control identifier");
      case 4:
        E3_EXPECT(wire_length);
        result.ran_function_data = read_bytes(input, 0, maximum_function_data, "ranFunctionData");
        return true;
      case 100:
        E3_EXPECT(wire_length);
        result.ran_function_name = read_text(input, 1, maximum_name_bytes, "ranFunctionName");
        return true;
      case 101:
        E3_EXPECT(wire_length);
        result.ran_function_version = read_text(input, 1, maximum_version_bytes, "ranFunctionVersion");
        return true;
      case 102:
        E3_EXPECT(wire_length);
        result.ran_function_oid = read_oid(input);
        return true;
      default:
        return false;
    }
  });
  result.ran_function_identifier = required_identifier(function, "RAN function identifier");
  require_payload(result.ran_function_data, "ranFunctionData");
  return result;
}

void append_ran_function(std::vector<e3ap_ran_function_definition>& functions, byte_span bytes)
{
  if (functions.size() == maximum_ran_functions) {
    fail("RAN function list exceeds its bound");
  }
  functions.push_back(read_ran_function(bytes));
}

e3ap_setup_response read_setup_response(byte_span bytes)
{
  e3ap_setup_response result;
  result.response_code = e3ap_response_code::positive;
  submessage data_channel;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.request_id = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        result.response_code = read_response_code(input);
        return true;
      case 3:
        E3_EXPECT(wire_length);
        result.e3ap_protocol_version = read_text(input, 1, maximum_version_bytes, "e3apProtocolVersion");
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        result.dapp_identifier = read_identifier(input, "dApp identifier");
        return true;
      case 5:
        E3_EXPECT(wire_length);
        result.ran_identifier = read_text(input, 0, maximum_name_bytes, "ranIdentifier");
        return true;
      case 6:
        E3_EXPECT(wire_length);
        append_ran_function(result.ran_functions, input.length_delimited());
        return true;
      case 7:
        E3_EXPECT(wire_varint);
        result.cause = read_cause(input);
        return true;
      case 8:
        E3_EXPECT(wire_length);
        result.detail = read_text(input, 0, maximum_text_bytes, "detail");
        return true;
      case 100:
        E3_EXPECT(wire_varint);
        result.capabilities = e3ap_capabilities(input.varint());
        return true;
      case 101:
        E3_EXPECT(wire_length);
        result.ran_instance = read_instance(input, "ranInstance");
        return true;
      case 102:
        E3_EXPECT(wire_varint);
        result.maximum_payload_bytes = read_ranged(input, 1, e3ap_maximum_payload_bytes, "maximumPayloadBytes");
        return true;
      case 103:
        E3_EXPECT(wire_varint);
        result.maximum_fragment_bytes = read_ranged(input, 1, e3ap_maximum_fragment_bytes, "maximumFragmentBytes");
        return true;
      case 104:
        E3_EXPECT(wire_length);
        data_channel.add(input.length_delimited());
        return true;
      default:
        return false;
    }
  });
  required_message_id(result.request_id, "request id");
  require_text(result.ran_identifier, "ranIdentifier");
  // A repeated field cannot say "present and empty".
  result.ran_functions_present = !result.ran_functions.empty();
  if (data_channel) {
    result.data_channel = read_data_channel(data_channel.bytes());
  }
  return result;
}

/// The fields a subscription request and a subscription modification share, at consecutive numbers
/// from \p first (see put_subscription_parameters).
template <typename Message>
bool read_subscription_parameter(uint32_t index, uint8_t type, reader& input, Message& result, submessage& alignment)
{
  switch (index) {
    case 0:
      E3_EXPECT(wire_length);
      result.subscription_data = read_bytes(input, 1, maximum_function_data, "subscriptionData");
      return true;
    case 1:
      E3_EXPECT(wire_varint);
      result.delivery_mode = read_enum(input, e3ap_delivery_mode::by_reference, "E3 delivery mode");
      return true;
    case 2:
      E3_EXPECT(wire_varint);
      result.minimum_by_reference_bytes = read_ranged(input, 0, e3ap_maximum_payload_bytes, "minimumByReferenceBytes");
      return true;
    case 3:
      E3_EXPECT(wire_length);
      alignment.add(input.length_delimited());
      return true;
    default:
      return false;
  }
}

e3ap_subscription_request read_subscription_request(byte_span bytes)
{
  e3ap_subscription_request result;
  uint32_t                  dapp = 0, function = 0;
  submessage                alignment;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        function = read_uint32(input);
        return true;
      case 3:
        return read_identifiers(
            type, input, result.telemetry_identifiers, maximum_list_entries, "telemetry identifier");
      case 4:
        return read_identifiers(type, input, result.control_identifiers, maximum_list_entries, "control identifier");
      case 5:
        E3_EXPECT(wire_varint);
        result.subscription_time_s = read_ranged(input, 0, maximum_subscription_s, "subscription time");
        return true;
      case 6:
        E3_EXPECT(wire_varint);
        result.periodicity = read_periodicity(input);
        return true;
      default:
        return number >= 100 && read_subscription_parameter(number - 100, type, input, result, alignment);
    }
  });
  result.dapp_identifier         = required_identifier(dapp, "dApp identifier");
  result.ran_function_identifier = required_identifier(function, "RAN function identifier");
  if (alignment) {
    result.time_alignment = read_alignment(alignment.bytes());
  }
  return result;
}

e3ap_subscription_delete read_subscription_delete(byte_span bytes)
{
  uint32_t dapp = 0, subscription = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    E3_EXPECT(wire_varint);
    switch (number) {
      case 1:
        dapp = read_uint32(input);
        return true;
      case 2:
        subscription = read_uint32(input);
        return true;
      default:
        return false;
    }
  });
  e3ap_subscription_delete result;
  result.dapp_identifier = required_identifier(dapp, "dApp identifier");
  result.subscription_id = required_identifier(subscription, "subscription identifier");
  return result;
}

std::vector<uint16_t> read_identifier_list(byte_span bytes, const char* what)
{
  std::vector<uint16_t> result;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    return number == 1 && read_identifiers(type, input, result, maximum_list_entries, what);
  });
  return result;
}

e3ap_subscription_response read_subscription_response(byte_span bytes)
{
  e3ap_subscription_response result;
  result.response_code = e3ap_response_code::positive;
  uint32_t   dapp      = 0;
  submessage telemetry, control, region;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.request_id = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        result.response_code = read_response_code(input);
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        result.subscription_id = read_identifier(input, "subscription identifier");
        return true;
      case 5:
        E3_EXPECT(wire_length);
        telemetry.add(input.length_delimited());
        return true;
      case 6:
        E3_EXPECT(wire_length);
        control.add(input.length_delimited());
        return true;
      case 7:
        E3_EXPECT(wire_varint);
        result.ran_function_identifier = read_identifier(input, "RAN function identifier");
        return true;
      case 8:
        E3_EXPECT(wire_varint);
        result.periodicity = read_periodicity(input);
        return true;
      case 9:
        E3_EXPECT(wire_varint);
        result.cause = read_cause(input);
        return true;
      case 10:
        E3_EXPECT(wire_length);
        result.detail = read_text(input, 0, maximum_text_bytes, "detail");
        return true;
      case 100:
        E3_EXPECT(wire_length);
        region.add(input.length_delimited());
        return true;
      default:
        return false;
    }
  });
  required_message_id(result.request_id, "request id");
  result.dapp_identifier = required_identifier(dapp, "dApp identifier");
  if (telemetry) {
    result.telemetry_identifiers = read_identifier_list(telemetry.bytes(), "telemetry identifier");
  }
  if (control) {
    result.control_identifiers = read_identifier_list(control.bytes(), "control identifier");
  }
  if (region) {
    result.shared_region = read_region(region.bytes());
  }
  return result;
}

e3ap_subscription_modification read_subscription_modification(byte_span bytes)
{
  e3ap_subscription_modification result;
  uint32_t                       dapp = 0, subscription = 0;
  submessage                     alignment;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        subscription = read_uint32(input);
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        result.subscription_time_s = read_ranged(input, 0, maximum_subscription_s, "subscription time");
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        result.periodicity = read_periodicity(input);
        return true;
      default:
        return number >= 5 && read_subscription_parameter(number - 5, type, input, result, alignment);
    }
  });
  result.dapp_identifier = required_identifier(dapp, "dApp identifier");
  result.subscription_id = required_identifier(subscription, "subscription identifier");
  if (alignment) {
    result.time_alignment = read_alignment(alignment.bytes());
  }
  return result;
}

e3ap_service_update read_service_update(byte_span bytes)
{
  e3ap_service_update result;
  uint32_t            dapp = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_length);
        append_ran_function(result.ran_functions, input.length_delimited());
        return true;
      case 3:
        return read_identifiers(
            type, input, result.removed_ran_functions, maximum_ran_functions, "removed RAN function identifier");
      default:
        return false;
    }
  });
  result.dapp_identifier = required_identifier(dapp, "dApp identifier");
  return result;
}

/// Fragment fields as they arrive: absent reads as fragment 0 of 1.
struct fragment_fields {
  uint32_t                index{0};
  uint32_t                count{1};
  std::optional<uint32_t> payload_bytes;

  /// Reads the field at offset \p offset from the first fragment field of a message.
  bool read(uint32_t offset, uint8_t type, reader& input)
  {
    E3_EXPECT(wire_varint);
    switch (offset) {
      case 0:
        index = read_ranged(input, 0, 65535, "fragment index");
        return true;
      case 1:
        count = read_ranged(input, 1, maximum_fragments, "fragment count");
        return true;
      case 2:
        payload_bytes = read_ranged(input, 1, e3ap_maximum_payload_bytes, "payload bytes");
        return true;
      default:
        return false;
    }
  }

  template <typename Message>
  void store(Message& result) const
  {
    if (index >= count) {
      fail("fragment index exceeds the fragment count");
    }
    result.fragment_index = static_cast<uint16_t>(index);
    result.fragment_count = count;
    result.payload_bytes  = payload_bytes;
  }
};

e3ap_indication_message read_indication(byte_span bytes)
{
  e3ap_indication_message result;
  uint32_t                dapp = 0, function = 0;
  fragment_fields         fragments;
  submessage              by_reference, radio_time;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        function = read_uint32(input);
        return true;
      case 3:
        E3_EXPECT(wire_length);
        result.protocol_data = read_bytes(input, 0, maximum_payload_bytes, "protocolData");
        return true;
      case 100:
        E3_EXPECT(wire_varint);
        result.subscription_id = read_identifier(input, "subscription identifier");
        return true;
      case 101:
        E3_EXPECT(wire_varint);
        result.telemetry_identifier = read_identifier(input, "telemetry identifier");
        return true;
      case 102:
        E3_EXPECT(wire_varint);
        result.sequence = input.varint();
        return true;
      case 103:
      case 104:
      case 105:
        return fragments.read(number - 103, type, input);
      case 106:
        E3_EXPECT(wire_length);
        by_reference.add(input.length_delimited());
        return true;
      case 107:
        E3_EXPECT(wire_length);
        radio_time.add(input.length_delimited());
        return true;
      default:
        return false;
    }
  });
  result.dapp_identifier         = required_identifier(dapp, "dApp identifier");
  result.ran_function_identifier = required_identifier(function, "RAN function identifier");
  require_payload(result.protocol_data, "protocolData");
  fragments.store(result);
  if (!result.payload_bytes && result.fragment_count == 1) {
    result.payload_bytes = static_cast<uint32_t>(result.protocol_data.size());
  }
  if (by_reference) {
    result.by_reference = read_descriptor(by_reference.bytes());
  }
  result.radio_time = read_optional_radio_time(radio_time);
  return result;
}

e3ap_dapp_control_action read_control_action(byte_span bytes)
{
  e3ap_dapp_control_action result;
  uint32_t                 dapp = 0, function = 0, control = 0, sequence = 0;
  fragment_fields          fragments;
  submessage               target_time;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        function = read_uint32(input);
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        control = read_uint32(input);
        return true;
      case 4:
        E3_EXPECT(wire_length);
        result.action_data = read_bytes(input, 0, maximum_payload_bytes, "actionData");
        return true;
      case 5:
        E3_EXPECT(wire_varint);
        sequence = read_uint32(input);
        return true;
      case 6:
        E3_EXPECT(wire_varint);
        result.request_ack = input.varint() != 0;
        return true;
      case 100:
      case 101:
      case 102:
        return fragments.read(number - 100, type, input);
      case 103:
        E3_EXPECT(wire_length);
        target_time.add(input.length_delimited());
        return true;
      case 104:
        E3_EXPECT(wire_varint);
        result.validity_slots = read_ranged(input, 0, maximum_validity_slots, "validity slots");
        return true;
      default:
        return false;
    }
  });
  result.dapp_identifier         = required_identifier(dapp, "dApp identifier");
  result.ran_function_identifier = required_identifier(function, "RAN function identifier");
  result.control_identifier      = required_identifier(control, "control identifier");
  require_payload(result.action_data, "actionData");
  if (sequence != 0) {
    result.sequence_identifier = sequence;
  }
  fragments.store(result);
  if (!result.payload_bytes && result.fragment_count == 1) {
    result.payload_bytes = static_cast<uint32_t>(result.action_data.size());
  }
  if (target_time) {
    result.target_time = read_time_target(target_time.bytes());
  }
  return result;
}

/// E3-DAppReport and E3-XAppControlAction: the same first four fields, and requestAck on the second.
template <typename T>
T read_report_like(byte_span bytes, const char* payload_name)
{
  T                    result;
  uint32_t             dapp = 0, function = 0, sequence = 0;
  std::vector<uint8_t> payload;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        function = read_uint32(input);
        return true;
      case 3:
        E3_EXPECT(wire_length);
        payload = read_bytes(input, 0, maximum_payload_bytes, payload_name);
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        sequence = read_uint32(input);
        return true;
      case 5:
        if constexpr (std::is_same_v<T, e3ap_xapp_control_action>) {
          E3_EXPECT(wire_varint);
          result.request_ack = input.varint() != 0;
          return true;
        }
        return false;
      default:
        return false;
    }
  });
  result.dapp_identifier         = required_identifier(dapp, "dApp identifier");
  result.ran_function_identifier = required_identifier(function, "RAN function identifier");
  require_payload(payload, payload_name);
  result.sequence_identifier = required_message_id(sequence, "sequence identifier");
  if constexpr (std::is_same_v<T, e3ap_dapp_report>) {
    result.report_data = std::move(payload);
  } else {
    result.xapp_control_data = std::move(payload);
  }
  return result;
}

e3ap_release_message read_release(byte_span bytes)
{
  uint32_t dapp = 0;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    if (number != 1 || type != wire_varint) {
      return false;
    }
    dapp = read_uint32(input);
    return true;
  });
  return e3ap_release_message{required_identifier(dapp, "dApp identifier")};
}

e3ap_message_ack read_ack(byte_span bytes)
{
  e3ap_message_ack result;
  result.response_code = e3ap_response_code::positive;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.request_id = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        result.response_code = read_response_code(input);
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        result.cause = read_cause(input);
        return true;
      case 4:
        E3_EXPECT(wire_length);
        result.detail = read_text(input, 0, maximum_text_bytes, "detail");
        return true;
      default:
        return false;
    }
  });
  required_message_id(result.request_id, "request id");
  return result;
}

e3ap_control_response read_control_response(byte_span bytes)
{
  e3ap_control_response result;
  result.response_code = e3ap_response_code::positive;
  uint32_t        dapp = 0, function = 0, control = 0;
  fragment_fields fragments;
  submessage      applied_time;
  read_message(bytes, [&](uint32_t number, uint8_t type, reader& input) {
    switch (number) {
      case 1:
        E3_EXPECT(wire_varint);
        result.request_id = read_uint32(input);
        return true;
      case 2:
        E3_EXPECT(wire_varint);
        dapp = read_uint32(input);
        return true;
      case 3:
        E3_EXPECT(wire_varint);
        function = read_uint32(input);
        return true;
      case 4:
        E3_EXPECT(wire_varint);
        control = read_uint32(input);
        return true;
      case 5:
        E3_EXPECT(wire_varint);
        result.response_code = read_response_code(input);
        return true;
      case 6:
        E3_EXPECT(wire_varint);
        result.cause = read_cause(input);
        return true;
      case 7:
        E3_EXPECT(wire_length);
        result.detail = read_text(input, 0, maximum_text_bytes, "detail");
        return true;
      case 8:
        E3_EXPECT(wire_length);
        result.control_outcome = read_bytes(input, 1, maximum_payload_bytes, "controlOutcome");
        return true;
      case 100:
      case 101:
      case 102:
        return fragments.read(number - 100, type, input);
      case 103:
        E3_EXPECT(wire_length);
        applied_time.add(input.length_delimited());
        return true;
      default:
        return false;
    }
  });
  required_message_id(result.request_id, "request id");
  result.dapp_identifier         = required_identifier(dapp, "dApp identifier");
  result.ran_function_identifier = required_identifier(function, "RAN function identifier");
  result.control_identifier      = required_identifier(control, "control identifier");
  fragments.store(result);
  result.applied_time = read_optional_radio_time(applied_time);
  return result;
}

#undef E3_EXPECT

e3ap_message read_body(uint32_t number, byte_span bytes)
{
  switch (number) {
    case field::setup_request:
      return read_setup_request(bytes);
    case field::setup_response:
      return read_setup_response(bytes);
    case field::subscription_request:
      return read_subscription_request(bytes);
    case field::subscription_delete:
      return read_subscription_delete(bytes);
    case field::subscription_response:
      return read_subscription_response(bytes);
    case field::indication_message:
      return read_indication(bytes);
    case field::dapp_control_action:
      return read_control_action(bytes);
    case field::dapp_report:
      return read_report_like<e3ap_dapp_report>(bytes, "reportData");
    case field::xapp_control_action:
      return read_report_like<e3ap_xapp_control_action>(bytes, "xAppControlData");
    case field::release_message:
      return read_release(bytes);
    case field::message_ack:
      return read_ack(bytes);
    case field::control_response:
      return read_control_response(bytes);
    case field::subscription_modification:
      return read_subscription_modification(bytes);
    case field::service_update:
      return read_service_update(bytes);
    default:
      fail("unknown E3Pdu message");
  }
}

/// Members of E3Pdu.msg.
constexpr bool is_message_field(uint32_t number) noexcept
{
  return (number >= field::setup_request && number <= field::control_response) ||
         number == field::subscription_modification || number == field::service_update;
}

/// Top-level E3Pdu fields: id, timestamp and the member of the oneof that is set (the last one on
/// the wire; the same member repeated merges).
struct pdu_scan {
  uint32_t   id{};
  uint64_t   timestamp{};
  uint32_t   message{};
  submessage body;
};

void scan_pdu(byte_span bytes, pdu_scan& scan)
{
  reader input(bytes);
  while (!input.done()) {
    const auto [number, type] = input.tag();
    if (number == field::pdu_id && type == wire_varint) {
      scan.id = read_uint32(input);
    } else if (number == field::pdu_timestamp && type == wire_varint) {
      scan.timestamp = input.varint();
    } else if (type == wire_length && is_message_field(number)) {
      if (number != scan.message) {
        scan.body.clear();
        scan.message = number;
      }
      scan.body.add(input.length_delimited());
    } else {
      input.skip(type);
    }
  }
}

} // namespace

codec_result<std::vector<uint8_t>> e3ap_protobuf_codec::encode(const e3ap_pdu& pdu) noexcept
{
  try {
    size_sink sizer;
    put_pdu(sizer, pdu);
    if (sizer.size > maximum_pdu_bytes) {
      return {std::nullopt, "E3-PDU of " + std::to_string(sizer.size) + " bytes exceeds the PDU bound"};
    }
    std::vector<uint8_t> result(sizer.size);
    write_sink           writer{result.data()};
    put_pdu(writer, pdu);
    return {std::move(result), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "Protobuf encoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown Protobuf encoding failure"};
  }
}

codec_result<e3ap_pdu> e3ap_protobuf_codec::decode(ocudu::span<const uint8_t> bytes) noexcept
{
  try {
    if (bytes.size() > maximum_pdu_bytes) {
      return {std::nullopt, "E3-PDU exceeds the PDU bound"};
    }
    pdu_scan scan;
    scan_pdu(bytes, scan);
    if (scan.message == 0) {
      return {std::nullopt, "E3Pdu carries no message this codec knows"};
    }
    e3ap_pdu result;
    result.id = required_message_id(scan.id);
    if (scan.timestamp != 0) {
      result.timestamp_ns = static_cast<int64_t>(scan.timestamp);
    }
    result.message = read_body(scan.message, scan.body.bytes());
    return {std::move(result), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "Protobuf decoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown Protobuf decoding failure"};
  }
}

bool e3ap_protobuf_codec::looks_like_setup_request(ocudu::span<const uint8_t> bytes) noexcept
{
  try {
    if (bytes.empty() || bytes.size() > maximum_pdu_bytes) {
      return false;
    }
    // The last member of the oneof, as a parser would keep it; its last occurrence is enough here.
    uint32_t  id      = 0;
    uint32_t  message = 0;
    byte_span body;
    reader    input(bytes);
    while (!input.done()) {
      const auto [number, type] = input.tag();
      if (number == field::pdu_id && type == wire_varint) {
        id = read_uint32(input);
      } else if (type == wire_length && is_message_field(number)) {
        message = number;
        body    = input.length_delimited();
      } else {
        input.skip(type);
      }
    }
    if (id == 0 || message != field::setup_request) {
      return false;
    }
    unsigned texts = 0;
    read_message(body, [&](uint32_t number, uint8_t type, reader& field_input) {
      if (number >= 1 && number <= 4 && type == wire_length) {
        if (!field_input.length_delimited().empty()) {
          texts |= 1U << number;
        }
        return true;
      }
      return false;
    });
    return texts == 0x1eU;
  } catch (...) {
    return false;
  }
}

std::optional<e3ap_protobuf_codec::routing_view> e3ap_protobuf_codec::peek(ocudu::span<const uint8_t> bytes) noexcept
{
  try {
    // In place: the last occurrence of the message is the one read, which is all of it unless a
    // peer split one message over repeated members (no encoder does).
    routing_view view;
    reader       input(bytes);
    byte_span    body;
    while (!input.done()) {
      const auto [number, type] = input.tag();
      if (number == field::pdu_id && type == wire_varint) {
        view.pdu_id = read_uint32(input);
      } else if (type == wire_length && is_message_field(number)) {
        view.message = number;
        body         = input.length_delimited();
      } else {
        input.skip(type);
      }
    }
    if (view.message == 0) {
      return std::nullopt;
    }
    // Where each message keeps its dApp identifier, request id and response code.
    uint32_t dapp_field = 1, request_field = 0, code_field = 0;
    switch (view.message) {
      case field::setup_request:
        dapp_field = 0;
        break;
      case field::setup_response:
        dapp_field = 4, request_field = 1, code_field = 2;
        break;
      case field::subscription_response:
        dapp_field = 2, request_field = 1, code_field = 3;
        break;
      case field::message_ack:
        dapp_field = 0, request_field = 1, code_field = 2;
        break;
      case field::control_response:
        dapp_field = 2, request_field = 1, code_field = 5;
        break;
      default:
        break;
    }
    view.positive = true;
    read_message(body, [&](uint32_t number, uint8_t type, reader& field_input) {
      if (type != wire_varint) {
        return false;
      }
      if (number == dapp_field) {
        const uint32_t value = read_uint32(field_input);
        if (value >= 1 && value <= maximum_identifier) {
          view.dapp_identifier = static_cast<uint16_t>(value);
        }
        return true;
      }
      if (number == request_field) {
        view.request_id = read_uint32(field_input);
        return true;
      }
      if (number == code_field) {
        view.positive = field_input.varint() == 0;
        return true;
      }
      return false;
    });
    return view;
  } catch (...) {
    return std::nullopt;
  }
}

bool e3ap_protobuf_codec::representable(const e3ap_message& message, std::string* detail) noexcept
{
  e3ap_pdu probe;
  probe.id      = 1;
  probe.message = message;
  auto encoded  = encode(probe);
  if (!encoded && detail != nullptr) {
    *detail = encoded.detail;
  }
  return static_cast<bool>(encoded);
}
