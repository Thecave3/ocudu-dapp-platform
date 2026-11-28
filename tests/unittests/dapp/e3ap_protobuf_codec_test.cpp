// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "e3ap_pdu_generator.h"
#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_protobuf_codec.h"
#include <gtest/gtest.h>
#include <random>

using namespace ocudu::dapp::e3;
using ocudu::dapp::e3::testing::pdu_content;
using ocudu::dapp::e3::testing::pdu_generator;

namespace {

std::vector<uint8_t> from_hex(const std::string& hex)
{
  std::vector<uint8_t> bytes;
  for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
    bytes.push_back(static_cast<uint8_t>(std::stoul(hex.substr(index, 2), nullptr, 16)));
  }
  return bytes;
}

std::string to_hex(const std::vector<uint8_t>& bytes)
{
  static const char digits[] = "0123456789abcdef";
  std::string       text;
  for (const uint8_t byte : bytes) {
    text.push_back(digits[byte >> 4]);
    text.push_back(digits[byte & 15]);
  }
  return text;
}

const char* kind_name(const e3ap_message& message)
{
  static const char* names[] = {"SetupRequest",
                                "SetupResponse",
                                "SubscriptionRequest",
                                "SubscriptionDelete",
                                "SubscriptionResponse",
                                "IndicationMessage",
                                "DAppControlAction",
                                "DAppReport",
                                "XAppControlAction",
                                "ReleaseMessage",
                                "MessageAck",
                                "ControlResponse",
                                "SubscriptionModification",
                                "ServiceUpdate"};
  return message.index() < 14 ? names[message.index()] : "?";
}

e3ap_pdu pdu_of(e3ap_message message, uint32_t id = 7, std::optional<int64_t> timestamp = std::nullopt)
{
  e3ap_pdu pdu;
  pdu.id           = id;
  pdu.timestamp_ns = timestamp;
  pdu.message      = std::move(message);
  return pdu;
}

std::vector<uint8_t> encode(const e3ap_pdu& pdu)
{
  auto encoded = e3ap_protobuf_codec::encode(pdu);
  EXPECT_TRUE(encoded) << encoded.detail;
  return encoded ? *encoded.value : std::vector<uint8_t>{};
}

/// The APER encoding of a PDU: an independent witness that two values are the same message, field
/// for field.
std::string aper_of(const e3ap_pdu& pdu)
{
  auto encoded = e3ap_asn1_codec::encode(pdu);
  EXPECT_TRUE(encoded) << encoded.detail;
  return encoded ? to_hex(*encoded.value) : std::string("<not encodable>");
}

/// Encodes, decodes and re-encodes. The second encoding must equal the first, and the decoded value
/// must be the message that went in. Returns the decoded body.
template <typename T>
T round_trip(const T& message, std::optional<int64_t> timestamp = std::nullopt)
{
  const auto pdu   = pdu_of(message, 9, timestamp);
  const auto bytes = encode(pdu);
  auto       back  = e3ap_protobuf_codec::decode(bytes);
  EXPECT_TRUE(back) << back.detail;
  if (!back) {
    return T{};
  }
  EXPECT_EQ(back.value->id, 9U);
  EXPECT_EQ(back.value->timestamp_ns, timestamp);
  EXPECT_EQ(to_hex(encode(*back.value)), to_hex(bytes));
  EXPECT_EQ(aper_of(*back.value), aper_of(pdu));
  const auto* body = std::get_if<T>(&back.value->message);
  EXPECT_NE(body, nullptr);
  return body != nullptr ? *body : T{};
}

// Minimal proto3 writer for hand-made wire input.
void varint(std::vector<uint8_t>& out, uint64_t value)
{
  while (value >= 0x80) {
    out.push_back(static_cast<uint8_t>(value | 0x80));
    value >>= 7;
  }
  out.push_back(static_cast<uint8_t>(value));
}

void tag(std::vector<uint8_t>& out, uint32_t field, uint8_t type)
{
  varint(out, (uint64_t{field} << 3) | type);
}

void put_varint(std::vector<uint8_t>& out, uint32_t field, uint64_t value)
{
  tag(out, field, 0);
  varint(out, value);
}

void put_bytes(std::vector<uint8_t>& out, uint32_t field, const std::vector<uint8_t>& value)
{
  tag(out, field, 2);
  varint(out, value.size());
  out.insert(out.end(), value.begin(), value.end());
}

void put_text(std::vector<uint8_t>& out, uint32_t field, const std::string& value)
{
  put_bytes(out, field, std::vector<uint8_t>(value.begin(), value.end()));
}

std::vector<uint8_t> wrap(uint32_t id, uint32_t message_field, const std::vector<uint8_t>& body)
{
  std::vector<uint8_t> out;
  put_varint(out, 1, id);
  put_bytes(out, message_field, body);
  return out;
}

/// Field numbers of a message body, in wire order.
std::vector<uint32_t> field_numbers(const std::vector<uint8_t>& body)
{
  std::vector<uint32_t> numbers;
  std::size_t           at   = 0;
  const auto            next = [&]() {
    uint64_t value = 0;
    for (unsigned shift = 0;; shift += 7) {
      const uint8_t byte = body.at(at++);
      value |= uint64_t{byte & 0x7fU} << shift;
      if ((byte & 0x80) == 0) {
        return value;
      }
    }
  };
  while (at != body.size()) {
    const uint64_t key = next();
    numbers.push_back(static_cast<uint32_t>(key >> 3));
    switch (key & 7) {
      case 0:
        next();
        break;
      case 2:
        at += next();
        break;
      default:
        ADD_FAILURE() << "unexpected wire type";
        return numbers;
    }
  }
  return numbers;
}

/// The first length-delimited field of a message (the one numbered \p wanted, when given): its
/// number and its content. For a PDU that is the message it holds and the E3Pdu.msg member it is in.
std::pair<uint32_t, std::vector<uint8_t>> message_body(const std::vector<uint8_t>& bytes, uint32_t wanted = 0)
{
  std::size_t at   = 0;
  const auto  next = [&]() {
    uint64_t value = 0;
    for (unsigned shift = 0;; shift += 7) {
      const uint8_t byte = bytes.at(at++);
      value |= uint64_t{byte & 0x7fU} << shift;
      if ((byte & 0x80) == 0) {
        return value;
      }
    }
  };
  while (at != bytes.size()) {
    const uint64_t key = next();
    if ((key & 7) == 0) {
      next();
      continue;
    }
    const uint64_t length = next();
    if (wanted == 0 || wanted == key >> 3) {
      return {static_cast<uint32_t>(key >> 3),
              std::vector<uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                                   bytes.begin() + static_cast<std::ptrdiff_t>(at + length))};
    }
    at += length;
  }
  return {};
}

bool contains(const std::vector<uint8_t>& bytes, const std::string& text)
{
  return std::search(bytes.begin(), bytes.end(), text.begin(), text.end()) != bytes.end();
}

ocudu::dapp::management::identifier identity(uint8_t first)
{
  ocudu::dapp::management::identifier value;
  for (std::size_t index = 0; index != value.bytes.size(); ++index) {
    value.bytes[index] = static_cast<uint8_t>(first + index);
  }
  return value;
}

e3ap_radio_time full_radio_time()
{
  e3ap_radio_time time;
  time.frame           = 1023;
  time.slot            = 19;
  time.slots_per_frame = 20;
  time.hyper_frame     = 1023;
  time.utc_ns          = 1756800000123456789ULL;
  time.cell            = 65535;
  return time;
}

e3ap_ran_function_definition full_ran_function()
{
  e3ap_ran_function_definition function;
  function.ran_function_identifier = e3ap_ran_function_telemetry;
  function.telemetry_identifiers   = {1, 2, 300};
  function.control_identifiers     = {65535};
  function.ran_function_data       = std::vector<uint8_t>(200, 0x5a);
  function.ran_function_name       = "OCUDU-TELEMETRY";
  function.ran_function_version    = "1.2";
  function.ran_function_oid        = {1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 2};
  return function;
}

e3ap_setup_response full_setup_response()
{
  e3ap_setup_response response;
  response.request_id            = 1;
  response.response_code         = e3ap_response_code::positive;
  response.ran_identifier        = "ocudu-gnb";
  response.e3ap_protocol_version = "1.0.0";
  response.dapp_identifier       = 101;
  response.ran_functions.push_back(full_ran_function());
  response.ran_functions_present  = true;
  response.cause                  = e3ap_cause::duplicate;
  response.detail                 = "détail ✓";
  response.capabilities           = e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time};
  response.ran_instance           = identity(0x40);
  response.maximum_payload_bytes  = e3ap_maximum_payload_bytes;
  response.maximum_fragment_bytes = e3ap_maximum_fragment_bytes;
  response.data_channel           = e3ap_data_channel{"/run/ocudu/e3-data.sock", identity(0x80)};
  return response;
}

e3ap_tensor_descriptor shared_tensor()
{
  e3ap_tensor_descriptor descriptor;
  descriptor.memory_domain   = e3ap_memory_domain::shared_fd;
  descriptor.location        = e3ap_posix_shared_location{"ocudu-e3-7", 65535, ~uint64_t{0}};
  descriptor.byte_length     = 1U << 20;
  descriptor.generation      = 0x0102030405060708ULL;
  descriptor.element_type    = e3ap_element_type::complex_fp32;
  descriptor.dimensions      = {14, 3276, 4, 0xffffffffU};
  descriptor.byte_strides    = {8, 112, ~uint64_t{0}};
  descriptor.layout_id       = 65535;
  descriptor.lease_expiry_ns = 1;
  return descriptor;
}

e3ap_indication_message plain_indication()
{
  e3ap_indication_message indication;
  indication.dapp_identifier         = 3;
  indication.ran_function_identifier = 10;
  indication.protocol_data           = {1, 2, 3, 4};
  return indication;
}

e3ap_dapp_control_action plain_control()
{
  e3ap_dapp_control_action control;
  control.dapp_identifier         = 3;
  control.ran_function_identifier = 11;
  control.control_identifier      = 1;
  control.action_data             = {9, 8};
  return control;
}

e3ap_control_response plain_control_response()
{
  e3ap_control_response response;
  response.request_id              = 5;
  response.dapp_identifier         = 3;
  response.ran_function_identifier = 11;
  response.control_identifier      = 1;
  response.response_code           = e3ap_response_code::positive;
  return response;
}

e3ap_subscription_request plain_subscription()
{
  e3ap_subscription_request request;
  request.dapp_identifier         = 3;
  request.ran_function_identifier = 10;
  request.telemetry_identifiers   = {1};
  return request;
}

} // namespace

TEST(dapp_e3ap_protobuf_codec, decodes_and_reproduces_vectors_from_the_libe3_protobuf_encoder)
{
  const std::vector<std::pair<std::string, std::string>> vectors = {
#include "e3ap_libe3_protobuf_vectors.inc"
  };
  ASSERT_EQ(vectors.size(), 20U) << "one vector per message libe3 0.6.0 writes, and nine for its optional fields";
  std::vector<bool> seen(12, false);
  for (const auto& [name, hex] : vectors) {
    SCOPED_TRACE(name);
    const auto bytes   = from_hex(hex);
    auto       decoded = e3ap_protobuf_codec::decode(bytes);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(decoded.value->id, 42U);
    EXPECT_EQ(decoded.value->timestamp_ns, std::optional<int64_t>(1756800000123456789LL));
    EXPECT_EQ(name.substr(0, name.find('.')), kind_name(decoded.value->message));
    EXPECT_EQ(to_hex(encode(*decoded.value)), hex) << "not byte-identical to libe3's ProtobufE3Encoder";
    seen.at(decoded.value->message.index()) = true;
    const auto view                         = e3ap_protobuf_codec::peek(bytes);
    ASSERT_TRUE(view);
    EXPECT_EQ(view->pdu_id, 42U);
    EXPECT_EQ(e3ap_protobuf_codec::looks_like_setup_request(bytes), name == "SetupRequest");
    // And it is a message of the grammar: APER carries it too.
    EXPECT_TRUE(e3ap_asn1_codec::encode(*decoded.value));

    // What libe3 wrote, for the fields it has that 1.0.0 did not.
    const auto& message = decoded.value->message;
    if (name == "SetupResponse.refused") {
      const auto& response = std::get<e3ap_setup_response>(message);
      EXPECT_EQ(response.response_code, e3ap_response_code::negative);
      EXPECT_EQ(response.cause, std::optional(e3ap_cause::unsupported_protocol_version));
      EXPECT_EQ(response.detail, "E3AP 9.9.9 is not served");
      EXPECT_FALSE(response.ran_functions_present);
    } else if (name == "SubscriptionRequest.bounds") {
      const auto& request = std::get<e3ap_subscription_request>(message);
      EXPECT_EQ(request.subscription_time_s, std::optional<uint32_t>(86400));
      EXPECT_EQ(request.periodicity, std::optional(std::chrono::microseconds(60'000'000)));
      EXPECT_EQ(request.control_identifiers, (std::vector<uint16_t>{3}));
    } else if (name == "SubscriptionResponse.granted") {
      const auto& response = std::get<e3ap_subscription_response>(message);
      EXPECT_EQ(response.subscription_id, std::optional<uint16_t>(65535));
      EXPECT_EQ(response.telemetry_identifiers, std::optional(std::vector<uint16_t>{1, 2, 300}));
      EXPECT_EQ(response.control_identifiers, std::optional(std::vector<uint16_t>{})) << "granted none, not absent";
      EXPECT_EQ(response.ran_function_identifier, std::optional<uint16_t>(1));
      EXPECT_EQ(response.periodicity, std::optional(std::chrono::microseconds(2500)));
    } else if (name == "SubscriptionResponse.refused") {
      const auto& response = std::get<e3ap_subscription_response>(message);
      EXPECT_EQ(response.cause, std::optional(e3ap_cause::unsupported_identifier));
      EXPECT_EQ(response.detail, "telemetry 9 is not advertised");
      EXPECT_FALSE(response.telemetry_identifiers);
    } else if (name == "DAppControlAction.requestAck") {
      const auto& control = std::get<e3ap_dapp_control_action>(message);
      EXPECT_TRUE(control.request_ack);
      EXPECT_FALSE(control.sequence_identifier);
    } else if (name == "DAppControlAction") {
      const auto& control = std::get<e3ap_dapp_control_action>(message);
      EXPECT_FALSE(control.request_ack);
      EXPECT_EQ(control.sequence_identifier, std::optional<uint32_t>(3000000000U));
      EXPECT_EQ(control.fragment_count, 1U);
      EXPECT_EQ(control.payload_bytes, std::optional<uint32_t>(2)) << "a whole payload: its own size";
    } else if (name == "XAppControlAction.requestAck") {
      const auto& xapp = std::get<e3ap_xapp_control_action>(message);
      EXPECT_TRUE(xapp.request_ack);
      EXPECT_EQ(xapp.sequence_identifier, std::optional<uint32_t>(4294967295U));
    } else if (name == "MessageAck.refused") {
      const auto& ack = std::get<e3ap_message_ack>(message);
      EXPECT_EQ(ack.cause, std::optional(e3ap_cause::shutting_down));
      EXPECT_EQ(ack.detail, "stopping");
    } else if (name == "ControlResponse") {
      const auto& response = std::get<e3ap_control_response>(message);
      EXPECT_EQ(response.response_code, e3ap_response_code::positive);
      EXPECT_EQ(response.control_outcome, (std::vector<uint8_t>{0xca, 0xfe}));
      EXPECT_FALSE(response.cause);
    } else if (name == "ControlResponse.refused") {
      const auto& response = std::get<e3ap_control_response>(message);
      EXPECT_EQ(response.dapp_identifier, 65535);
      EXPECT_EQ(response.cause, std::optional(e3ap_cause::unspecified)) << "zero, and present";
      EXPECT_EQ(response.detail, "refus\xC3\xA9");
      EXPECT_TRUE(response.control_outcome.empty());
    }
  }
  for (std::size_t index = 0; index != seen.size(); ++index) {
    EXPECT_TRUE(seen[index]) << "no libe3 vector for message " << index;
  }
}

TEST(dapp_e3ap_protobuf_codec, round_trips_every_message_without_additions)
{
  e3ap_setup_request setup;
  setup.dapp_name    = "dApp ✓";
  setup.dapp_version = "1.2.3";
  setup.vendor       = "OCUDU";
  auto setup_back    = round_trip(setup, 1756800000123456789LL);
  EXPECT_EQ(setup_back.e3ap_protocol_version, "1.0.0");
  EXPECT_EQ(setup_back.dapp_name, "dApp ✓");
  EXPECT_EQ(setup_back.dapp_version, "1.2.3");
  EXPECT_EQ(setup_back.vendor, "OCUDU");
  EXPECT_FALSE(setup_back.capabilities);
  EXPECT_FALSE(setup_back.dapp_instance);

  e3ap_setup_response response;
  response.request_id            = 4294967295U;
  response.response_code         = e3ap_response_code::positive;
  response.ran_identifier        = "gnb";
  response.e3ap_protocol_version = "1.0.0";
  response.dapp_identifier       = 65535;
  e3ap_ran_function_definition function;
  function.ran_function_identifier = 10;
  function.telemetry_identifiers   = {1, 128, 65535};
  function.ran_function_data       = {0xde, 0xad};
  response.ran_functions           = {function, function};
  response.ran_functions_present   = true;
  auto response_back               = round_trip(response);
  EXPECT_EQ(response_back.request_id, 4294967295U);
  EXPECT_EQ(response_back.response_code, e3ap_response_code::positive);
  EXPECT_EQ(response_back.dapp_identifier, std::optional<uint16_t>(65535));
  ASSERT_EQ(response_back.ran_functions.size(), 2U);
  EXPECT_TRUE(response_back.ran_functions_present);
  EXPECT_EQ(response_back.ran_functions[1].telemetry_identifiers, (std::vector<uint16_t>{1, 128, 65535}));
  EXPECT_TRUE(response_back.ran_functions[1].control_identifiers.empty());
  EXPECT_TRUE(response_back.ran_functions[1].ran_function_name.empty());
  EXPECT_TRUE(response_back.ran_functions[1].ran_function_oid.empty());
  EXPECT_FALSE(response_back.cause);
  EXPECT_FALSE(response_back.capabilities);
  EXPECT_FALSE(response_back.data_channel);

  e3ap_setup_response refusal;
  refusal.request_id     = 2;
  refusal.ran_identifier = "gnb";
  refusal.cause          = e3ap_cause::unsupported_protocol_version;
  refusal.detail         = "no";
  auto refusal_back      = round_trip(refusal);
  EXPECT_EQ(refusal_back.response_code, e3ap_response_code::negative);
  EXPECT_EQ(refusal_back.cause, std::optional(e3ap_cause::unsupported_protocol_version));
  EXPECT_EQ(refusal_back.detail, "no");
  EXPECT_FALSE(refusal_back.e3ap_protocol_version);
  EXPECT_FALSE(refusal_back.dapp_identifier);
  EXPECT_FALSE(refusal_back.ran_functions_present);

  auto request                = plain_subscription();
  request.control_identifiers = {7, 8};
  request.subscription_time_s = 0;
  request.periodicity         = std::chrono::microseconds(0);
  auto request_back           = round_trip(request);
  EXPECT_EQ(request_back.telemetry_identifiers, (std::vector<uint16_t>{1}));
  EXPECT_EQ(request_back.control_identifiers, (std::vector<uint16_t>{7, 8}));
  EXPECT_EQ(request_back.subscription_time_s, std::optional<uint32_t>(0)) << "zero is present, not absent";
  EXPECT_EQ(request_back.periodicity, std::optional(std::chrono::microseconds(0)));
  request.subscription_time_s.reset();
  request.periodicity = std::chrono::microseconds(60'000'000);
  request_back        = round_trip(request);
  EXPECT_FALSE(request_back.subscription_time_s);
  EXPECT_EQ(request_back.periodicity, std::optional(std::chrono::microseconds(60'000'000)));
  EXPECT_TRUE(request_back.subscription_data.empty());
  EXPECT_FALSE(request_back.delivery_mode);
  EXPECT_FALSE(request_back.time_alignment);

  auto deleted = round_trip(e3ap_subscription_delete{65535, 1});
  EXPECT_EQ(deleted.dapp_identifier, 65535);
  EXPECT_EQ(deleted.subscription_id, 1);

  e3ap_subscription_response granted;
  granted.request_id              = 9;
  granted.dapp_identifier         = 3;
  granted.response_code           = e3ap_response_code::positive;
  granted.subscription_id         = 12;
  granted.telemetry_identifiers   = std::vector<uint16_t>{1, 2};
  granted.control_identifiers     = std::vector<uint16_t>{};
  granted.ran_function_identifier = 10;
  granted.periodicity             = std::chrono::microseconds(500);
  auto granted_back               = round_trip(granted);
  EXPECT_EQ(granted_back.subscription_id, std::optional<uint16_t>(12));
  EXPECT_EQ(granted_back.telemetry_identifiers, std::optional(std::vector<uint16_t>{1, 2}));
  EXPECT_EQ(granted_back.control_identifiers, std::optional(std::vector<uint16_t>{})) << "empty is not absent";
  EXPECT_EQ(granted_back.ran_function_identifier, std::optional<uint16_t>(10));
  EXPECT_EQ(granted_back.periodicity, std::optional(std::chrono::microseconds(500)));
  EXPECT_FALSE(granted_back.shared_region);
  e3ap_subscription_response refused;
  refused.request_id      = 9;
  refused.dapp_identifier = 3;
  refused.cause           = e3ap_cause::unsupported_ran_function;
  refused.detail          = std::string(512, 'x');
  auto refused_back       = round_trip(refused);
  EXPECT_EQ(refused_back.response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused_back.cause, std::optional(e3ap_cause::unsupported_ran_function));
  EXPECT_EQ(refused_back.detail.size(), 512U);
  EXPECT_FALSE(refused_back.subscription_id);
  EXPECT_FALSE(refused_back.telemetry_identifiers);
  EXPECT_FALSE(refused_back.control_identifiers);

  auto indication          = plain_indication();
  indication.protocol_data = std::vector<uint8_t>(32768, 0xa5);
  auto indication_back     = round_trip(indication);
  EXPECT_EQ(indication_back.protocol_data.size(), 32768U);
  EXPECT_EQ(indication_back.fragment_index, 0);
  EXPECT_EQ(indication_back.fragment_count, 1U);
  EXPECT_EQ(indication_back.payload_bytes, std::optional<uint32_t>(32768)) << "a whole payload: its own size";
  EXPECT_FALSE(indication_back.subscription_id);
  EXPECT_FALSE(indication_back.by_reference);
  EXPECT_FALSE(indication_back.radio_time);

  auto control      = plain_control();
  auto control_back = round_trip(control);
  EXPECT_EQ(control_back.control_identifier, 1);
  EXPECT_EQ(control_back.action_data, (std::vector<uint8_t>{9, 8}));
  EXPECT_FALSE(control_back.sequence_identifier);
  EXPECT_FALSE(control_back.request_ack);
  EXPECT_FALSE(control_back.target_time);
  control.sequence_identifier = 4294967295U;
  control.request_ack         = true;
  control_back                = round_trip(control);
  EXPECT_EQ(control_back.sequence_identifier, std::optional<uint32_t>(4294967295U));
  EXPECT_TRUE(control_back.request_ack);

  e3ap_dapp_report report;
  report.dapp_identifier         = 3;
  report.ran_function_identifier = 11;
  report.report_data             = {1};
  report.sequence_identifier     = 77;
  auto report_back               = round_trip(report);
  EXPECT_EQ(report_back.sequence_identifier, std::optional<uint32_t>(77));
  EXPECT_EQ(report_back.report_data, (std::vector<uint8_t>{1}));

  e3ap_xapp_control_action xapp;
  xapp.dapp_identifier         = 3;
  xapp.ran_function_identifier = 11;
  xapp.xapp_control_data       = {2, 3};
  xapp.sequence_identifier     = 1;
  EXPECT_FALSE(round_trip(xapp).request_ack);
  xapp.request_ack = true;
  auto xapp_back   = round_trip(xapp);
  EXPECT_TRUE(xapp_back.request_ack);
  EXPECT_EQ(xapp_back.xapp_control_data, (std::vector<uint8_t>{2, 3}));

  EXPECT_EQ(round_trip(e3ap_release_message{4242}).dapp_identifier, 4242);

  e3ap_message_ack ack;
  ack.request_id    = 6;
  ack.response_code = e3ap_response_code::positive;
  auto ack_back     = round_trip(ack);
  EXPECT_EQ(ack_back.response_code, e3ap_response_code::positive);
  EXPECT_FALSE(ack_back.cause);
  ack.response_code = e3ap_response_code::negative;
  ack.cause         = e3ap_cause::unspecified;
  ack.detail        = "why";
  ack_back          = round_trip(ack);
  EXPECT_EQ(ack_back.cause, std::optional(e3ap_cause::unspecified)) << "zero is present, not absent";
  EXPECT_EQ(ack_back.detail, "why");

  auto answer            = plain_control_response();
  answer.control_outcome = {0xca, 0xfe};
  auto answer_back       = round_trip(answer);
  EXPECT_EQ(answer_back.request_id, 5U);
  EXPECT_EQ(answer_back.control_identifier, 1);
  EXPECT_EQ(answer_back.response_code, e3ap_response_code::positive);
  EXPECT_EQ(answer_back.control_outcome, (std::vector<uint8_t>{0xca, 0xfe}));
  EXPECT_EQ(answer_back.fragment_count, 1U);
  EXPECT_FALSE(answer_back.payload_bytes);
  EXPECT_FALSE(answer_back.applied_time);
  answer.response_code = e3ap_response_code::negative;
  answer.cause         = e3ap_cause::invalid_request;
  answer.detail        = "bad";
  answer.control_outcome.clear();
  answer_back = round_trip(answer);
  EXPECT_EQ(answer_back.cause, std::optional(e3ap_cause::invalid_request));
  EXPECT_TRUE(answer_back.control_outcome.empty());
}

TEST(dapp_e3ap_protobuf_codec, round_trips_every_addition_of_the_shared_grammar)
{
  e3ap_setup_request setup;
  setup.dapp_name     = "d";
  setup.dapp_version  = std::string(32, 'v');
  setup.vendor        = "v";
  setup.capabilities  = e3ap_capabilities{e3ap_capability::by_reference, e3ap_capability::service_update};
  setup.dapp_instance = identity(1);
  auto setup_back     = round_trip(setup);
  EXPECT_EQ(setup_back.dapp_version.size(), 32U);
  ASSERT_TRUE(setup_back.capabilities);
  EXPECT_EQ(setup_back.capabilities->to_bits(), 0x22U) << "bit n of the field is feature n";
  EXPECT_EQ(setup_back.dapp_instance, std::optional(identity(1)));
  setup.capabilities = e3ap_capabilities{};
  setup_back         = round_trip(setup);
  ASSERT_TRUE(setup_back.capabilities) << "none is present, not absent";
  EXPECT_TRUE(setup_back.capabilities->empty());
  setup.capabilities = e3ap_capabilities(~uint64_t{0});
  EXPECT_EQ(round_trip(setup).capabilities->to_bits(), ~uint64_t{0});

  const auto response      = full_setup_response();
  const auto response_wire = encode(pdu_of(response));
  EXPECT_TRUE(contains(response_wire, "1.3.6.1.4.1.53148.1.1.2.2")) << "the object identifier in dotted form";
  auto response_back = round_trip(response);
  ASSERT_EQ(response_back.ran_functions.size(), 1U);
  EXPECT_EQ(response_back.ran_functions[0].ran_function_name, "OCUDU-TELEMETRY");
  EXPECT_EQ(response_back.ran_functions[0].ran_function_version, "1.2");
  EXPECT_EQ(response_back.ran_functions[0].ran_function_oid,
            (std::vector<uint32_t>{1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 2}));
  EXPECT_EQ(response_back.ran_functions[0].ran_function_data.size(), 200U);
  EXPECT_EQ(response_back.cause, std::optional(e3ap_cause::duplicate));
  EXPECT_EQ(response_back.detail, "détail ✓");
  ASSERT_TRUE(response_back.capabilities);
  EXPECT_TRUE(response_back.capabilities->has(e3ap_capability::radio_time));
  EXPECT_FALSE(response_back.capabilities->has(e3ap_capability::by_reference));
  EXPECT_EQ(response_back.ran_instance, std::optional(identity(0x40)));
  EXPECT_EQ(response_back.maximum_payload_bytes, std::optional<uint32_t>(e3ap_maximum_payload_bytes));
  EXPECT_EQ(response_back.maximum_fragment_bytes, std::optional<uint32_t>(e3ap_maximum_fragment_bytes));
  ASSERT_TRUE(response_back.data_channel);
  EXPECT_EQ(response_back.data_channel->path, "/run/ocudu/e3-data.sock");
  EXPECT_EQ(response_back.data_channel->token, identity(0x80));

  auto request                       = plain_subscription();
  request.subscription_data          = std::vector<uint8_t>(40000, 0x11);
  request.delivery_mode              = e3ap_delivery_mode::in_band;
  request.minimum_by_reference_bytes = 0;
  request.time_alignment             = e3ap_time_alignment{10240, 10239, 0};
  auto request_back                  = round_trip(request);
  EXPECT_EQ(request_back.subscription_data.size(), 40000U);
  EXPECT_EQ(request_back.delivery_mode, std::optional(e3ap_delivery_mode::in_band)) << "zero is present";
  EXPECT_EQ(request_back.minimum_by_reference_bytes, std::optional<uint32_t>(0));
  ASSERT_TRUE(request_back.time_alignment);
  EXPECT_EQ(request_back.time_alignment->every_n_slots, 10240);
  EXPECT_EQ(request_back.time_alignment->phase, 10239);
  EXPECT_EQ(request_back.time_alignment->cell, std::optional<uint16_t>(0));
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = e3ap_maximum_payload_bytes;
  request.time_alignment             = e3ap_time_alignment{};
  request_back                       = round_trip(request);
  EXPECT_EQ(request_back.delivery_mode, std::optional(e3ap_delivery_mode::by_reference));
  EXPECT_EQ(request_back.minimum_by_reference_bytes, std::optional<uint32_t>(e3ap_maximum_payload_bytes));
  ASSERT_TRUE(request_back.time_alignment);
  EXPECT_EQ(request_back.time_alignment->every_n_slots, 1);
  EXPECT_EQ(request_back.time_alignment->phase, 0);
  EXPECT_FALSE(request_back.time_alignment->cell);

  e3ap_subscription_response granted;
  granted.request_id      = 9;
  granted.dapp_identifier = 3;
  granted.response_code   = e3ap_response_code::positive;
  granted.subscription_id = 12;
  e3ap_shared_region region;
  region.memory_domain  = e3ap_memory_domain::shared_fd;
  region.region_name    = "ocudu-e3-7";
  region.region_bytes   = 1ULL << 40;
  region.row_bytes      = 1ULL << 33;
  region.nof_rows       = 65535;
  granted.shared_region = region;
  auto granted_back     = round_trip(granted);
  ASSERT_TRUE(granted_back.shared_region);
  EXPECT_EQ(granted_back.shared_region->memory_domain, e3ap_memory_domain::shared_fd);
  EXPECT_EQ(granted_back.shared_region->region_name, "ocudu-e3-7");
  EXPECT_EQ(granted_back.shared_region->region_bytes, 1ULL << 40);
  EXPECT_EQ(granted_back.shared_region->header_bytes, 64);
  EXPECT_EQ(granted_back.shared_region->row_bytes, 1ULL << 33);
  EXPECT_EQ(granted_back.shared_region->nof_rows, 65535);
  EXPECT_EQ(granted_back.shared_region->layout_version, 1);
  granted.shared_region->memory_domain  = e3ap_memory_domain::host;
  granted.shared_region->header_bytes   = 0;
  granted.shared_region->layout_version = 0;
  granted_back                          = round_trip(granted);
  EXPECT_EQ(granted_back.shared_region->memory_domain, e3ap_memory_domain::host);
  EXPECT_EQ(granted_back.shared_region->header_bytes, 0) << "not the default of the C++ type";
  EXPECT_EQ(granted_back.shared_region->layout_version, 0);

  auto indication                 = plain_indication();
  indication.subscription_id      = 65535;
  indication.telemetry_identifier = 8;
  indication.sequence             = ~uint64_t{0};
  indication.fragment_index       = 65535;
  indication.fragment_count       = 65536;
  indication.payload_bytes        = e3ap_maximum_payload_bytes;
  indication.by_reference         = shared_tensor();
  indication.radio_time           = full_radio_time();
  auto indication_back            = round_trip(indication);
  EXPECT_EQ(indication_back.subscription_id, std::optional<uint16_t>(65535));
  EXPECT_EQ(indication_back.telemetry_identifier, std::optional<uint16_t>(8));
  EXPECT_EQ(indication_back.sequence, std::optional<uint64_t>(~uint64_t{0}));
  EXPECT_EQ(indication_back.fragment_index, 65535);
  EXPECT_EQ(indication_back.fragment_count, 65536U);
  EXPECT_EQ(indication_back.payload_bytes, std::optional<uint32_t>(e3ap_maximum_payload_bytes));
  EXPECT_EQ(indication_back.radio_time, std::optional(full_radio_time()));
  ASSERT_TRUE(indication_back.by_reference);
  const auto& tensor = *indication_back.by_reference;
  EXPECT_EQ(tensor.memory_domain, e3ap_memory_domain::shared_fd);
  const auto* shared = std::get_if<e3ap_posix_shared_location>(&tensor.location);
  ASSERT_NE(shared, nullptr);
  EXPECT_EQ(shared->region_name, "ocudu-e3-7");
  EXPECT_EQ(shared->row_index, 65535);
  EXPECT_EQ(shared->byte_offset, ~uint64_t{0});
  EXPECT_EQ(tensor.byte_length, 1U << 20);
  EXPECT_EQ(tensor.generation, 0x0102030405060708ULL);
  EXPECT_EQ(tensor.element_type, std::optional(e3ap_element_type::complex_fp32));
  EXPECT_EQ(tensor.dimensions, (std::vector<uint32_t>{14, 3276, 4, 0xffffffffU}));
  EXPECT_EQ(tensor.byte_strides, (std::vector<uint64_t>{8, 112, ~uint64_t{0}}));
  EXPECT_EQ(tensor.layout_id, std::optional<uint16_t>(65535));
  EXPECT_EQ(tensor.lease_expiry_ns, std::optional<uint64_t>(1));

  // The other location, the zero values that are still present, and a sequence of 0.
  indication                = plain_indication();
  indication.sequence       = 0;
  indication.fragment_index = 0;
  indication.fragment_count = 2;
  e3ap_accelerator_ipc_location ipc;
  ipc.device_ordinal = 1;
  ipc.allocation_id  = 99;
  ipc.memory_handle.fill(0xab);
  ipc.ready_event_handle.emplace();
  ipc.ready_event_handle->fill(0);
  ipc.byte_offset = 4096;
  e3ap_tensor_descriptor device;
  device.memory_domain    = e3ap_memory_domain::accelerator_ipc_export;
  device.location         = ipc;
  device.element_type     = e3ap_element_type::int8;
  device.layout_id        = 0;
  device.lease_expiry_ns  = 0;
  indication.by_reference = device;
  e3ap_radio_time minimal;
  minimal.frame           = 0;
  minimal.slot            = 0;
  minimal.slots_per_frame = 1;
  indication.radio_time   = minimal;
  indication_back         = round_trip(indication);
  EXPECT_EQ(indication_back.sequence, std::optional<uint64_t>(0));
  EXPECT_EQ(indication_back.fragment_count, 2U);
  EXPECT_FALSE(indication_back.payload_bytes) << "not known until the last fragment";
  EXPECT_EQ(indication_back.radio_time, std::optional(minimal));
  ASSERT_TRUE(indication_back.by_reference);
  const auto* device_back = std::get_if<e3ap_accelerator_ipc_location>(&indication_back.by_reference->location);
  ASSERT_NE(device_back, nullptr);
  EXPECT_EQ(device_back->device_ordinal, 1);
  EXPECT_EQ(device_back->allocation_id, 99U);
  EXPECT_EQ(device_back->memory_handle, ipc.memory_handle);
  EXPECT_EQ(device_back->ready_event_handle, ipc.ready_event_handle);
  EXPECT_EQ(device_back->byte_offset, 4096U);
  EXPECT_EQ(indication_back.by_reference->element_type, std::optional(e3ap_element_type::int8));
  EXPECT_EQ(indication_back.by_reference->layout_id, std::optional<uint16_t>(0));
  EXPECT_EQ(indication_back.by_reference->lease_expiry_ns, std::optional<uint64_t>(0));
  EXPECT_TRUE(indication_back.by_reference->dimensions.empty());

  auto control           = plain_control();
  control.fragment_index = 1;
  control.fragment_count = 3;
  control.payload_bytes  = 70000;
  control.validity_slots = 1048575;
  control.target_time    = e3ap_time_target{e3ap_next_slot{}};
  auto control_back      = round_trip(control);
  EXPECT_EQ(control_back.fragment_index, 1);
  EXPECT_EQ(control_back.fragment_count, 3U);
  EXPECT_EQ(control_back.payload_bytes, std::optional<uint32_t>(70000));
  EXPECT_EQ(control_back.validity_slots, std::optional<uint32_t>(1048575));
  ASSERT_TRUE(control_back.target_time);
  EXPECT_TRUE(std::holds_alternative<e3ap_next_slot>(*control_back.target_time));
  control.target_time    = e3ap_time_target{full_radio_time()};
  control.validity_slots = 0;
  control_back           = round_trip(control);
  ASSERT_TRUE(control_back.target_time);
  ASSERT_TRUE(std::holds_alternative<e3ap_radio_time>(*control_back.target_time));
  EXPECT_EQ(std::get<e3ap_radio_time>(*control_back.target_time), full_radio_time());
  EXPECT_EQ(control_back.validity_slots, std::optional<uint32_t>(0));
  control.target_time = e3ap_time_target{e3ap_relative_slots{20480}};
  control_back        = round_trip(control);
  ASSERT_TRUE(control_back.target_time);
  ASSERT_TRUE(std::holds_alternative<e3ap_relative_slots>(*control_back.target_time));
  EXPECT_EQ(std::get<e3ap_relative_slots>(*control_back.target_time).slots, 20480);

  auto answer            = plain_control_response();
  answer.response_code   = e3ap_response_code::negative;
  answer.cause           = e3ap_cause::target_time_missed;
  answer.control_outcome = {1};
  answer.fragment_index  = 2;
  answer.fragment_count  = 3;
  answer.payload_bytes   = 65537;
  answer.applied_time    = full_radio_time();
  auto answer_back       = round_trip(answer);
  EXPECT_EQ(answer_back.cause, std::optional(e3ap_cause::target_time_missed));
  EXPECT_EQ(answer_back.fragment_index, 2);
  EXPECT_EQ(answer_back.fragment_count, 3U);
  EXPECT_EQ(answer_back.payload_bytes, std::optional<uint32_t>(65537));
  EXPECT_EQ(answer_back.applied_time, std::optional(full_radio_time()));

  e3ap_subscription_modification modification;
  modification.dapp_identifier = 3;
  modification.subscription_id = 12;
  auto modification_back       = round_trip(modification);
  EXPECT_EQ(modification_back.dapp_identifier, 3);
  EXPECT_EQ(modification_back.subscription_id, 12);
  EXPECT_FALSE(modification_back.subscription_time_s);
  EXPECT_FALSE(modification_back.periodicity);
  EXPECT_FALSE(modification_back.delivery_mode);
  modification.subscription_time_s        = 86400;
  modification.periodicity                = std::chrono::microseconds(0);
  modification.subscription_data          = {1, 2, 3};
  modification.delivery_mode              = e3ap_delivery_mode::by_reference;
  modification.minimum_by_reference_bytes = 4096;
  modification.time_alignment             = e3ap_time_alignment{20, 3, 7};
  modification_back                       = round_trip(modification);
  EXPECT_EQ(modification_back.subscription_time_s, std::optional<uint32_t>(86400));
  EXPECT_EQ(modification_back.periodicity, std::optional(std::chrono::microseconds(0)));
  EXPECT_EQ(modification_back.subscription_data, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(modification_back.delivery_mode, std::optional(e3ap_delivery_mode::by_reference));
  EXPECT_EQ(modification_back.minimum_by_reference_bytes, std::optional<uint32_t>(4096));
  ASSERT_TRUE(modification_back.time_alignment);
  EXPECT_EQ(modification_back.time_alignment->every_n_slots, 20);
  EXPECT_EQ(modification_back.time_alignment->phase, 3);
  EXPECT_EQ(modification_back.time_alignment->cell, std::optional<uint16_t>(7));

  e3ap_service_update update;
  update.dapp_identifier = 3;
  auto update_back       = round_trip(update);
  EXPECT_EQ(update_back.dapp_identifier, 3);
  EXPECT_TRUE(update_back.ran_functions.empty());
  EXPECT_TRUE(update_back.removed_ran_functions.empty());
  update.ran_functions         = {full_ran_function(), full_ran_function()};
  update.removed_ran_functions = {11, 65535};
  update_back                  = round_trip(update);
  ASSERT_EQ(update_back.ran_functions.size(), 2U);
  EXPECT_EQ(update_back.ran_functions[1].ran_function_oid, full_ran_function().ran_function_oid);
  EXPECT_EQ(update_back.removed_ran_functions, (std::vector<uint16_t>{11, 65535}));
}

TEST(dapp_e3ap_protobuf_codec,
     a_message_without_additions_has_no_field_from_100_and_the_new_messages_are_members_100_and_101)
{
  pdu_generator generator(5, pdu_content::libe3_only);
  for (std::size_t iteration = 0; iteration != 1200; ++iteration) {
    const auto pdu            = generator.next(iteration);
    const auto [member, body] = message_body(encode(pdu));
    EXPECT_EQ(member, 3U + pdu.message.index()) << kind_name(pdu.message);
    for (const uint32_t number : field_numbers(body)) {
      ASSERT_LT(number, 100U) << kind_name(pdu.message);
    }
  }
  e3ap_subscription_modification modification;
  modification.dapp_identifier = 1;
  modification.subscription_id = 1;
  EXPECT_EQ(message_body(encode(pdu_of(modification))).first, 100U);
  e3ap_service_update update;
  update.dapp_identifier = 1;
  EXPECT_EQ(message_body(encode(pdu_of(update))).first, 101U);

  // Each addition has the number the schema gives it.
  const auto numbers = [](const e3ap_message& message) {
    return field_numbers(message_body(encode(pdu_of(message))).second);
  };
  e3ap_setup_request setup;
  setup.dapp_name     = "d";
  setup.dapp_version  = "1";
  setup.vendor        = "v";
  setup.capabilities  = e3ap_capabilities{};
  setup.dapp_instance = identity(0);
  EXPECT_EQ(numbers(setup), (std::vector<uint32_t>{1, 2, 3, 4, 100, 101}));
  EXPECT_EQ(numbers(full_setup_response()), (std::vector<uint32_t>{1, 3, 4, 5, 6, 7, 8, 100, 101, 102, 103, 104}));
  e3ap_setup_response one_function;
  one_function.request_id     = 1;
  one_function.ran_identifier = "r";
  one_function.ran_functions  = {full_ran_function()};
  const auto response_body    = message_body(encode(pdu_of(one_function))).second;
  EXPECT_EQ(field_numbers(message_body(response_body, 6).second), (std::vector<uint32_t>{1, 2, 3, 4, 100, 101, 102}))
      << "RanFunctionDef";
  auto request                       = plain_subscription();
  request.subscription_data          = {1};
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = 1;
  request.time_alignment             = e3ap_time_alignment{};
  EXPECT_EQ(numbers(request), (std::vector<uint32_t>{1, 2, 3, 100, 101, 102, 103}));
  e3ap_subscription_response granted;
  granted.request_id      = 1;
  granted.dapp_identifier = 1;
  granted.response_code   = e3ap_response_code::positive;
  granted.shared_region   = e3ap_shared_region{e3ap_memory_domain::shared_fd, "r", 1, 64, 1, 1, 1};
  EXPECT_EQ(numbers(granted), (std::vector<uint32_t>{1, 2, 100}));
  auto indication                 = plain_indication();
  indication.subscription_id      = 1;
  indication.telemetry_identifier = 1;
  indication.sequence             = 1;
  indication.fragment_index       = 1;
  indication.fragment_count       = 2;
  indication.payload_bytes        = 9;
  indication.by_reference         = shared_tensor();
  indication.radio_time           = full_radio_time();
  EXPECT_EQ(numbers(indication), (std::vector<uint32_t>{1, 2, 3, 100, 101, 102, 103, 104, 105, 106, 107}));
  auto control           = plain_control();
  control.fragment_index = 1;
  control.fragment_count = 2;
  control.payload_bytes  = 9;
  control.target_time    = e3ap_time_target{e3ap_next_slot{}};
  control.validity_slots = 1;
  EXPECT_EQ(numbers(control), (std::vector<uint32_t>{1, 2, 3, 4, 100, 101, 102, 103, 104}));
  auto answer           = plain_control_response();
  answer.fragment_index = 1;
  answer.fragment_count = 2;
  answer.payload_bytes  = 9;
  answer.applied_time   = full_radio_time();
  EXPECT_EQ(numbers(answer), (std::vector<uint32_t>{1, 2, 3, 4, 100, 101, 102, 103}));
}

TEST(dapp_e3ap_protobuf_codec, whole_payloads_write_no_fragment_field_and_request_ack_only_when_true)
{
  // What a peer without the fragmentation capability writes, byte for byte.
  auto       indication = plain_indication();
  const auto plain      = to_hex(encode(pdu_of(indication)));
  // the size of a whole payload is not stated
  indication.payload_bytes = 4;
  EXPECT_EQ(to_hex(encode(pdu_of(indication))), plain);
  // nor is it checked: it is not on the wire
  indication.payload_bytes = 0;
  EXPECT_EQ(to_hex(encode(pdu_of(indication))), plain);
  EXPECT_EQ(plain, "0807420a0803100a1a0401020304");

  auto control = plain_control();
  EXPECT_EQ(to_hex(encode(pdu_of(control))), "08074a0a0803100b180122020908");
  control.request_ack = true;
  EXPECT_EQ(to_hex(encode(pdu_of(control))), "08074a0c0803100b1801220209083001");

  auto answer          = plain_control_response();
  answer.payload_bytes = 77;
  EXPECT_EQ(to_hex(encode(pdu_of(answer))), "0807720808051003180b2001") << "response code 0 is not written either";

  // A fragment says where it is, and may leave the size of the whole out.
  indication                = plain_indication();
  indication.fragment_count = 2;
  EXPECT_EQ(to_hex(encode(pdu_of(indication))), "0807420d0803100a1a0401020304c00602");
  indication.fragment_index = 1;
  indication.payload_bytes  = 8;
  EXPECT_EQ(to_hex(encode(pdu_of(indication))), "080742130803100a1a0401020304b80601c00602c80608");

  // The NULL alternative of the target time is a member of the oneof set to true.
  control                = plain_control();
  control.target_time    = e3ap_time_target{e3ap_next_slot{}};
  const auto target_wire = encode(pdu_of(control));
  EXPECT_EQ(to_hex(target_wire), "08074a0f0803100b180122020908ba06020801");
}

TEST(dapp_e3ap_protobuf_codec, encoder_refuses_values_outside_the_grammar)
{
  const auto refused = [](const e3ap_message& message, const char* why) {
    std::string detail;
    EXPECT_FALSE(e3ap_protobuf_codec::representable(message, &detail)) << why;
    EXPECT_FALSE(detail.empty()) << why;
    // The same protocol: APER refuses it too.
    EXPECT_FALSE(e3ap_asn1_codec::representable(message)) << why << " (APER)";
  };
  const auto accepted = [](const e3ap_message& message, const char* why) {
    std::string detail;
    EXPECT_TRUE(e3ap_protobuf_codec::representable(message, &detail)) << why << ": " << detail;
    EXPECT_TRUE(e3ap_asn1_codec::representable(message, &detail)) << why << " (APER): " << detail;
  };

  e3ap_setup_request setup;
  setup.dapp_name    = "d";
  setup.dapp_version = "1";
  setup.vendor       = "v";
  accepted(setup, "minimal setup");
  auto bad = setup;
  bad.vendor.clear();
  refused(bad, "empty vendor");
  bad           = setup;
  bad.dapp_name = std::string(65, 'n');
  refused(bad, "name over 64 bytes");
  bad                       = setup;
  bad.e3ap_protocol_version = std::string(33, '1');
  refused(bad, "version over 32 bytes");
  bad.e3ap_protocol_version = std::string(32, '1');
  accepted(bad, "version of 32 bytes");
  bad           = setup;
  bad.dapp_name = "\xff";
  refused(bad, "invalid UTF-8");

  e3ap_pdu zero_id = pdu_of(setup, 0);
  EXPECT_FALSE(e3ap_protobuf_codec::encode(zero_id));
  EXPECT_FALSE(e3ap_asn1_codec::encode(zero_id));

  auto response = full_setup_response();
  accepted(response, "full setup response");
  auto bad_response       = response;
  bad_response.request_id = 0;
  refused(bad_response, "request id 0");
  bad_response                 = response;
  bad_response.dapp_identifier = 0;
  refused(bad_response, "dApp identifier 0");
  bad_response        = response;
  bad_response.detail = std::string(513, 'x');
  refused(bad_response, "detail over 512 bytes");
  bad_response                       = response;
  bad_response.maximum_payload_bytes = e3ap_maximum_payload_bytes + 1;
  refused(bad_response, "maximumPayloadBytes over 16 MiB");
  bad_response                        = response;
  bad_response.maximum_fragment_bytes = 0;
  refused(bad_response, "maximumFragmentBytes 0");
  bad_response = response;
  bad_response.data_channel->path.clear();
  refused(bad_response, "empty data channel path");
  bad_response = response;
  bad_response.ran_functions.assign(65, full_ran_function());
  refused(bad_response, "65 RAN functions");
  for (const auto& oid : std::vector<std::vector<uint32_t>>{
           {1}, {3, 1}, {1, 40}, {0, 40}, {2, 0xffffffffU - 79}, std::vector<uint32_t>(33, 1)}) {
    bad_response                                   = response;
    bad_response.ran_functions[0].ran_function_oid = oid;
    refused(bad_response, "object identifier that X.660 or the 32-arc bound excludes");
  }
  for (const auto& oid : std::vector<std::vector<uint32_t>>{
           {0, 0}, {1, 39}, {2, 0xffffffffU - 80}, {2, 999, 0xffffffffU}, std::vector<uint32_t>(32, 1)}) {
    bad_response                                   = response;
    bad_response.ran_functions[0].ran_function_oid = oid;
    accepted(bad_response, "object identifier at a bound");
    EXPECT_EQ(round_trip(bad_response).ran_functions[0].ran_function_oid, oid);
  }
  bad_response = response;
  bad_response.ran_functions[0].ran_function_data.clear();
  refused(bad_response, "empty ranFunctionData");
  bad_response                                    = response;
  bad_response.ran_functions[0].ran_function_name = std::string(65, 'n');
  refused(bad_response, "function name over 64 bytes");
  bad_response                                        = response;
  bad_response.ran_functions[0].telemetry_identifiers = {1, 0};
  refused(bad_response, "telemetry identifier 0");

  auto request = plain_subscription();
  request.telemetry_identifiers.assign(256, 5);
  accepted(request, "256 telemetry identifiers");
  EXPECT_EQ(round_trip(request).telemetry_identifiers.size(), 256U);
  request.telemetry_identifiers.push_back(5);
  refused(request, "257 telemetry identifiers");
  request                     = plain_subscription();
  request.subscription_time_s = 86401;
  refused(request, "subscription time over a day");
  request             = plain_subscription();
  request.periodicity = std::chrono::microseconds(60'000'001);
  refused(request, "periodicity over a minute");
  request.periodicity = std::chrono::microseconds(-1);
  refused(request, "negative periodicity");
  request                            = plain_subscription();
  request.minimum_by_reference_bytes = e3ap_maximum_payload_bytes + 1;
  refused(request, "minimumByReferenceBytes over 16 MiB");
  request                = plain_subscription();
  request.time_alignment = e3ap_time_alignment{4, 4, std::nullopt};
  refused(request, "phase not below the period");
  request.time_alignment = e3ap_time_alignment{10241, 0, std::nullopt};
  refused(request, "period over 10240 slots");
  request.time_alignment = e3ap_time_alignment{0, 0, std::nullopt};
  refused(request, "period 0");

  auto indication = plain_indication();
  indication.protocol_data.clear();
  refused(indication, "empty protocolData");
  indication.protocol_data.assign(32769, 0);
  refused(indication, "protocolData over 32768 bytes");
  indication                = plain_indication();
  indication.fragment_count = 0;
  refused(indication, "zero fragments");
  indication.fragment_count = 65537;
  refused(indication, "over 65536 fragments");
  indication.fragment_count = 2;
  indication.fragment_index = 2;
  refused(indication, "fragment index not below the count");
  indication.fragment_index = 1;
  indication.payload_bytes  = e3ap_maximum_payload_bytes + 1;
  refused(indication, "payloadBytes over 16 MiB");
  indication.payload_bytes = 0;
  refused(indication, "payloadBytes 0 next to a fragment count");
  indication                 = plain_indication();
  indication.subscription_id = 0;
  refused(indication, "subscription identifier 0");
  indication                  = plain_indication();
  indication.radio_time       = full_radio_time();
  indication.radio_time->slot = 20;
  refused(indication, "slot not below the slots of a frame");
  indication.radio_time        = full_radio_time();
  indication.radio_time->frame = 1024;
  refused(indication, "frame over 1023");
  indication.radio_time                  = full_radio_time();
  indication.radio_time->slots_per_frame = 641;
  refused(indication, "over 640 slots in a frame");
  indication              = plain_indication();
  indication.by_reference = shared_tensor();
  indication.by_reference->dimensions.assign(9, 1);
  refused(indication, "nine dimensions");
  indication.by_reference = shared_tensor();
  std::get<e3ap_posix_shared_location>(indication.by_reference->location).region_name.clear();
  refused(indication, "empty region name");

  auto control                = plain_control();
  control.sequence_identifier = 0;
  refused(control, "sequence identifier 0");
  control                = plain_control();
  control.validity_slots = 1048576;
  refused(control, "validity over 2^20 - 1 slots");
  control             = plain_control();
  control.target_time = e3ap_time_target{e3ap_relative_slots{0}};
  refused(control, "relative target of 0 slots");
  control.target_time = e3ap_time_target{e3ap_relative_slots{20481}};
  refused(control, "relative target over 20480 slots");

  e3ap_dapp_report report;
  report.dapp_identifier         = 3;
  report.ran_function_identifier = 11;
  report.report_data             = {1};
  refused(report, "report without a sequence identifier");
  e3ap_xapp_control_action xapp;
  xapp.dapp_identifier         = 3;
  xapp.ran_function_identifier = 11;
  xapp.xapp_control_data       = {1};
  refused(xapp, "xApp control without a sequence identifier");

  auto answer = plain_control_response();
  answer.control_outcome.assign(32769, 0);
  refused(answer, "controlOutcome over 32768 bytes");

  e3ap_subscription_response granted;
  granted.request_id      = 1;
  granted.dapp_identifier = 1;
  granted.shared_region   = e3ap_shared_region{e3ap_memory_domain::shared_fd, "r", 1, 64, 0, 1, 1};
  refused(granted, "shared region with empty rows");
  granted.shared_region = e3ap_shared_region{e3ap_memory_domain::shared_fd, "r", 1, 64, 1, 0, 1};
  refused(granted, "shared region without rows");

  e3ap_service_update update;
  update.dapp_identifier = 3;
  update.removed_ran_functions.assign(65, 1);
  refused(update, "65 removed RAN functions");
  update.removed_ran_functions = {0};
  refused(update, "removed RAN function 0");

  // RAN function data up to 256 KiB is in the grammar; one PDU is still at most 64 KiB.
  e3ap_setup_response large = full_setup_response();
  large.ran_functions[0].ran_function_data.assign(e3ap_maximum_function_data, 1);
  std::string detail;
  EXPECT_FALSE(e3ap_protobuf_codec::representable(large, &detail));
  EXPECT_NE(detail.find("PDU bound"), std::string::npos) << detail;
  large.ran_functions[0].ran_function_data.assign(60000, 1);
  EXPECT_EQ(round_trip(large).ran_functions[0].ran_function_data.size(), 60000U);
}

TEST(dapp_e3ap_protobuf_codec, decoder_accepts_any_valid_proto3_serialisation)
{
  // SubscriptionRequest written backwards, with an unpacked list, unknown fields of every wire
  // type, and a scalar repeated (last one wins).
  std::vector<uint8_t> body;
  put_varint(body, 6, 50);
  tag(body, 3, 0);
  // unpacked telemetry id
  varint(body, 9);
  tag(body, 3, 2);
  varint(body, 2);
  varint(body, 10);
  // packed continuation: lists merge
  varint(body, 11);
  put_varint(body, 2, 10);
  // overwritten below
  put_varint(body, 1, 99);
  put_varint(body, 1, 4);
  // unknown varint
  put_varint(body, 77, 1);
  // unknown fixed64
  tag(body, 78, 1);
  body.insert(body.end(), 8, 0xff);
  // unknown fixed32
  tag(body, 79, 5);
  body.insert(body.end(), 4, 0xee);
  // unknown length-delimited
  put_text(body, 80, "unknown");
  // a field number after the last one this codec knows
  put_text(body, 104, "a later addition");
  // an addition, read
  put_text(body, 100, "subscription data!");
  // known field, wrong wire type: unknown to libprotobuf too
  tag(body, 2, 2);
  varint(body, 0);
  std::vector<uint8_t> pdu;
  put_text(pdu, 102, "a message this codec does not know");
  put_bytes(pdu, 5, body);
  // timestamp 0 = absent
  put_varint(pdu, 2, 0);
  put_varint(pdu, 1, 12);
  // unknown top-level field
  put_varint(pdu, 15, 1);
  auto decoded = e3ap_protobuf_codec::decode(pdu);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(decoded.value->id, 12U);
  EXPECT_FALSE(decoded.value->timestamp_ns);
  const auto& request = std::get<e3ap_subscription_request>(decoded.value->message);
  EXPECT_EQ(request.dapp_identifier, 4);
  EXPECT_EQ(request.ran_function_identifier, 10);
  EXPECT_EQ(request.telemetry_identifiers, (std::vector<uint16_t>{9, 10, 11}));
  EXPECT_EQ(request.periodicity, std::optional(std::chrono::microseconds(50)));
  EXPECT_EQ(request.subscription_data.size(), 18U);
  // What was skipped is gone from the canonical form.
  EXPECT_EQ(field_numbers(message_body(encode(*decoded.value)).second), (std::vector<uint32_t>{1, 2, 3, 6, 100}));

  // A member of the oneof that is repeated merges; a later different member replaces it.
  std::vector<uint8_t> first, second, merged;
  put_varint(first, 1, 3);
  put_varint(second, 2, 1);
  put_varint(merged, 1, 8);
  put_bytes(merged, 6, first);
  put_bytes(merged, 6, second);
  auto deleted = e3ap_protobuf_codec::decode(merged);
  ASSERT_TRUE(deleted) << deleted.detail;
  EXPECT_EQ(std::get<e3ap_subscription_delete>(deleted.value->message).dapp_identifier, 3);
  EXPECT_EQ(std::get<e3ap_subscription_delete>(deleted.value->message).subscription_id, 1);
  put_bytes(merged, 12, first);
  auto released = e3ap_protobuf_codec::decode(merged);
  ASSERT_TRUE(released) << released.detail;
  EXPECT_TRUE(std::holds_alternative<e3ap_release_message>(released.value->message));

  // The same inside a message: an embedded message in two parts merges, and the last member of a
  // nested oneof is the one that is set.
  std::vector<uint8_t> frame_part, slot_part, indication;
  put_varint(frame_part, 1, 5);
  put_varint(frame_part, 3, 10);
  put_varint(slot_part, 2, 9);
  put_varint(indication, 1, 3);
  put_varint(indication, 2, 10);
  put_bytes(indication, 3, {1});
  put_bytes(indication, 107, frame_part);
  put_bytes(indication, 107, slot_part);
  auto timed = e3ap_protobuf_codec::decode(wrap(1, 8, indication));
  ASSERT_TRUE(timed) << timed.detail;
  const auto& time = std::get<e3ap_indication_message>(timed.value->message).radio_time;
  ASSERT_TRUE(time);
  EXPECT_EQ(time->frame, 5);
  EXPECT_EQ(time->slot, 9);
  EXPECT_EQ(time->slots_per_frame, 10);

  std::vector<uint8_t> target, control;
  // absolute
  put_bytes(target, 2, frame_part);
  // then relative
  put_varint(target, 3, 4);
  // then next, whose value is not read
  put_varint(target, 1, 0);
  put_varint(control, 1, 3);
  put_varint(control, 2, 11);
  put_varint(control, 3, 1);
  put_bytes(control, 4, {1});
  put_bytes(control, 103, target);
  auto next = e3ap_protobuf_codec::decode(wrap(1, 9, control));
  ASSERT_TRUE(next) << next.detail;
  ASSERT_TRUE(std::get<e3ap_dapp_control_action>(next.value->message).target_time);
  EXPECT_TRUE(
      std::holds_alternative<e3ap_next_slot>(*std::get<e3ap_dapp_control_action>(next.value->message).target_time));
  EXPECT_EQ(to_hex(encode(*next.value)), "08014a0e0803100b1801220101ba06020801") << "canonical: next = true";

  // A cause this codec does not know reads as unspecified; an empty detail that is present reads
  // as none.
  std::vector<uint8_t> ack;
  put_varint(ack, 1, 4);
  put_varint(ack, 2, 1);
  put_varint(ack, 3, 99);
  put_text(ack, 4, "");
  auto acked = e3ap_protobuf_codec::decode(wrap(1, 13, ack));
  ASSERT_TRUE(acked) << acked.detail;
  EXPECT_EQ(std::get<e3ap_message_ack>(acked.value->message).cause, std::optional(e3ap_cause::unspecified));
  EXPECT_TRUE(std::get<e3ap_message_ack>(acked.value->message).detail.empty());

  // A whole payload may state its size.
  std::vector<uint8_t> sized;
  put_varint(sized, 1, 3);
  put_varint(sized, 2, 10);
  put_bytes(sized, 3, {1, 2});
  put_varint(sized, 105, 2);
  auto whole = e3ap_protobuf_codec::decode(wrap(1, 8, sized));
  ASSERT_TRUE(whole) << whole.detail;
  EXPECT_EQ(std::get<e3ap_indication_message>(whole.value->message).payload_bytes, std::optional<uint32_t>(2));
}

TEST(dapp_e3ap_protobuf_codec, decoder_rejects_malformed_and_out_of_bound_input)
{
  const auto rejected = [](const std::vector<uint8_t>& bytes, const char* why) {
    auto decoded = e3ap_protobuf_codec::decode(bytes);
    EXPECT_FALSE(decoded) << why;
    EXPECT_FALSE(decoded.detail.empty()) << why;
  };
  std::vector<uint8_t> release;
  put_varint(release, 1, 3);
  const auto valid = wrap(1, 12, release);
  ASSERT_TRUE(e3ap_protobuf_codec::decode(valid));

  rejected({}, "empty: no message");
  rejected(std::vector<uint8_t>(valid.begin(), valid.end() - 1), "truncated");
  rejected(wrap(0, 12, release), "message id 0");
  rejected(wrap(1, 12, {}), "release without a dApp identifier");
  rejected(wrap(1, 102, release), "a member of the oneof this codec does not know");
  std::vector<uint8_t> big_id;
  put_varint(big_id, 1, 65536);
  rejected(wrap(1, 12, big_id), "dApp identifier above 65535");
  rejected({0x08, 0x01, 0x18}, "truncated tag");
  rejected({0x0b, 0x0c}, "group wire type");
  rejected({0x08, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x01}, "11-byte varint");
  rejected(std::vector<uint8_t>(e3ap_protobuf_codec::maximum_pdu_bytes + 1, 0), "over the PDU bound");
  std::vector<uint8_t> ack;
  put_varint(ack, 1, 4);
  // ResponseCode 2: libe3 would read POSITIVE
  put_varint(ack, 2, 2);
  rejected(wrap(1, 13, ack), "unknown response code");
  std::vector<uint8_t> report;
  put_varint(report, 1, 1);
  put_varint(report, 2, 1);
  put_bytes(report, 3, {1});
  rejected(wrap(1, 10, report), "report without sequence");
  rejected(wrap(1, 11, report), "xApp control without sequence");
  std::vector<uint8_t> setup;
  put_text(setup, 1, "1.0.0");
  put_text(setup, 2, "d");
  put_text(setup, 3, "1");
  auto setup_valid = setup;
  put_text(setup_valid, 4, "v");
  ASSERT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 3, setup_valid)));
  rejected(wrap(1, 3, setup), "setup without vendor");
  auto setup_bad = setup;
  put_bytes(setup_bad, 4, {0xff});
  rejected(wrap(1, 3, setup_bad), "invalid UTF-8 vendor");
  setup_bad = setup;
  put_text(setup_bad, 4, std::string(65, 'v'));
  rejected(wrap(1, 3, setup_bad), "vendor over 64 bytes");
  setup_bad = setup_valid;
  put_bytes(setup_bad, 101, std::vector<uint8_t>(15, 1));
  rejected(wrap(1, 3, setup_bad), "dAppInstance of 15 bytes");
  setup_bad = setup_valid;
  put_bytes(setup_bad, 101, {});
  rejected(wrap(1, 3, setup_bad), "dAppInstance present and empty");

  std::vector<uint8_t> indication;
  put_varint(indication, 1, 1);
  put_varint(indication, 2, 1);
  auto over = indication;
  put_bytes(over, 3, std::vector<uint8_t>(32769, 0));
  rejected(wrap(1, 8, over), "protocolData over 32768 bytes");
  rejected(wrap(1, 8, indication), "indication without protocolData");
  put_bytes(indication, 3, {1});
  ASSERT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 8, indication)));
  const auto with = [&](uint32_t field, uint64_t value) {
    auto body = indication;
    put_varint(body, field, value);
    return wrap(1, 8, body);
  };
  const auto with_message = [&](uint32_t field, const std::vector<uint8_t>& value) {
    auto body = indication;
    put_bytes(body, field, value);
    return wrap(1, 8, body);
  };
  rejected(with(100, 0), "subscription identifier 0");
  rejected(with(101, 65536), "telemetry identifier over 65535");
  rejected(with(103, 1), "fragment 1 of 1");
  rejected(with(103, 65536), "fragment index over 65535");
  rejected(with(104, 0), "zero fragments");
  rejected(with(104, 65537), "over 65536 fragments");
  rejected(with(105, 0), "payloadBytes 0");
  rejected(with(105, e3ap_maximum_payload_bytes + 1), "payloadBytes over 16 MiB");
  EXPECT_TRUE(e3ap_protobuf_codec::decode(with(104, 65536)));
  EXPECT_TRUE(e3ap_protobuf_codec::decode(with(105, e3ap_maximum_payload_bytes)));

  std::vector<uint8_t> time;
  put_varint(time, 1, 1023);
  put_varint(time, 2, 9);
  rejected(with_message(107, time), "radio time without slots per frame");
  put_varint(time, 3, 10);
  EXPECT_TRUE(e3ap_protobuf_codec::decode(with_message(107, time)));
  auto bad_time = time;
  put_varint(bad_time, 2, 10);
  rejected(with_message(107, bad_time), "slot not below the slots of a frame");
  bad_time = time;
  put_varint(bad_time, 1, 1024);
  rejected(with_message(107, bad_time), "frame over 1023");
  bad_time = time;
  put_varint(bad_time, 3, 641);
  rejected(with_message(107, bad_time), "over 640 slots in a frame");
  bad_time = time;
  put_varint(bad_time, 4, 1024);
  rejected(with_message(107, bad_time), "hyper frame over 1023");
  bad_time = time;
  put_varint(bad_time, 6, 65536);
  rejected(with_message(107, bad_time), "cell over 65535");

  // Tensor descriptor: a location is mandatory, and its handles have a fixed size.
  std::vector<uint8_t> posix, location, descriptor;
  put_text(posix, 1, "region");
  put_bytes(location, 1, posix);
  rejected(with_message(106, {}), "descriptor without location");
  put_bytes(descriptor, 2, {});
  rejected(with_message(106, descriptor), "location without a member");
  descriptor.clear();
  put_bytes(descriptor, 2, location);
  EXPECT_TRUE(e3ap_protobuf_codec::decode(with_message(106, descriptor)));
  auto bad_descriptor = descriptor;
  put_varint(bad_descriptor, 1, 7);
  rejected(with_message(106, bad_descriptor), "unknown memory domain");
  bad_descriptor = descriptor;
  put_varint(bad_descriptor, 5, 12);
  rejected(with_message(106, bad_descriptor), "unknown element type");
  bad_descriptor = descriptor;
  put_bytes(bad_descriptor, 6, std::vector<uint8_t>(9, 1));
  rejected(with_message(106, bad_descriptor), "nine dimensions");
  bad_descriptor = descriptor;
  put_varint(bad_descriptor, 8, 65536);
  rejected(with_message(106, bad_descriptor), "layout id over 65535");
  std::vector<uint8_t> ipc, ipc_location, ipc_descriptor;
  put_bytes(ipc, 3, std::vector<uint8_t>(63, 1));
  put_bytes(ipc_location, 2, ipc);
  put_bytes(ipc_descriptor, 2, ipc_location);
  rejected(with_message(106, ipc_descriptor), "memory handle of 63 bytes");
  std::vector<uint8_t> nameless, nameless_location, nameless_descriptor;
  put_varint(nameless, 2, 1);
  put_bytes(nameless_location, 1, nameless);
  put_bytes(nameless_descriptor, 2, nameless_location);
  rejected(with_message(106, nameless_descriptor), "shared location without a region name");

  // Control action: target time and validity.
  std::vector<uint8_t> control;
  put_varint(control, 1, 3);
  put_varint(control, 2, 11);
  put_varint(control, 3, 1);
  put_bytes(control, 4, {1});
  ASSERT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 9, control)));
  const auto control_with = [&](uint32_t field, const std::vector<uint8_t>& value) {
    auto body = control;
    put_bytes(body, field, value);
    return wrap(1, 9, body);
  };
  rejected(control_with(103, {}), "target time without a member");
  std::vector<uint8_t> relative;
  put_varint(relative, 3, 0);
  rejected(control_with(103, relative), "relative target of 0 slots");
  relative.clear();
  put_varint(relative, 3, 20481);
  rejected(control_with(103, relative), "relative target over 20480 slots");
  auto control_bad = control;
  put_varint(control_bad, 104, 1048576);
  rejected(wrap(1, 9, control_bad), "validity over 2^20 - 1 slots");

  // Subscription request: periodicity, delivery mode, alignment, list sizes.
  std::vector<uint8_t> request;
  put_varint(request, 1, 3);
  put_varint(request, 2, 10);
  ASSERT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 5, request)));
  const auto request_with = [&](uint32_t field, uint64_t value) {
    auto body = request;
    put_varint(body, field, value);
    return wrap(1, 5, body);
  };
  rejected(request_with(5, 86401), "subscription time over a day");
  rejected(request_with(6, 60'000'001), "periodicity over a minute");
  rejected(request_with(101, 2), "unknown delivery mode");
  rejected(request_with(102, e3ap_maximum_payload_bytes + 1), "minimumByReferenceBytes over 16 MiB");
  rejected(request_with(3, 0), "telemetry identifier 0");
  EXPECT_TRUE(e3ap_protobuf_codec::decode(request_with(6, 60'000'000)));
  auto request_bad = request;
  put_bytes(request_bad, 100, {});
  rejected(wrap(1, 5, request_bad), "subscriptionData present and empty");
  request_bad = request;
  put_bytes(request_bad, 3, std::vector<uint8_t>(257, 1));
  rejected(wrap(1, 5, request_bad), "257 telemetry identifiers");
  request_bad = request;
  put_bytes(request_bad, 3, std::vector<uint8_t>(256, 1));
  EXPECT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 5, request_bad)));
  std::vector<uint8_t> alignment;
  put_varint(alignment, 2, 1);
  request_bad = request;
  put_bytes(request_bad, 103, alignment);
  rejected(wrap(1, 5, request_bad), "alignment without a period");
  put_varint(alignment, 1, 1);
  request_bad = request;
  put_bytes(request_bad, 103, alignment);
  rejected(wrap(1, 5, request_bad), "alignment phase not below the period");

  // Setup response: object identifiers, instance, data channel, function count.
  std::vector<uint8_t> function;
  put_varint(function, 1, 10);
  put_bytes(function, 4, {1});
  std::vector<uint8_t> response;
  put_varint(response, 1, 1);
  put_text(response, 5, "ran");
  const auto response_with_oid = [&](const std::string& oid) {
    auto entry = function;
    put_text(entry, 102, oid);
    auto body = response;
    put_bytes(body, 6, entry);
    return wrap(1, 4, body);
  };
  for (const char* oid : {"1.3.6.1.4.1.53148.1.1.2.2", "0.0", "2.4294967215", "1.39.4294967295"}) {
    EXPECT_TRUE(e3ap_protobuf_codec::decode(response_with_oid(oid))) << oid;
  }
  for (const char* oid : {"",
                          "1",
                          "1.",
                          ".1",
                          "1..2",
                          "01.2",
                          "1.02",
                          "3.1",
                          "1.40",
                          "2.4294967216",
                          "1.2.4294967296",
                          "1.2.x",
                          "1 .2",
                          "-1.2",
                          "1.2\n"}) {
    rejected(response_with_oid(oid), oid);
  }
  auto named = function;
  put_text(named, 100, "");
  auto response_bad = response;
  put_bytes(response_bad, 6, named);
  rejected(wrap(1, 4, response_bad), "function name present and empty");
  response_bad = response;
  for (int index = 0; index != 65; ++index) {
    put_bytes(response_bad, 6, function);
  }
  rejected(wrap(1, 4, response_bad), "65 RAN functions");
  response_bad = response;
  put_varint(response_bad, 102, 0);
  rejected(wrap(1, 4, response_bad), "maximumPayloadBytes 0");
  response_bad = response;
  put_varint(response_bad, 103, 32769);
  rejected(wrap(1, 4, response_bad), "maximumFragmentBytes over 32768");
  std::vector<uint8_t> channel;
  put_text(channel, 1, "/run/e3");
  response_bad = response;
  put_bytes(response_bad, 104, channel);
  rejected(wrap(1, 4, response_bad), "data channel without a token");
  channel.clear();
  put_bytes(channel, 2, std::vector<uint8_t>(16, 1));
  response_bad = response;
  put_bytes(response_bad, 104, channel);
  rejected(wrap(1, 4, response_bad), "data channel without a path");

  // Subscription response: the shared region.
  std::vector<uint8_t> granted;
  put_varint(granted, 1, 1);
  put_varint(granted, 2, 1);
  std::vector<uint8_t> region;
  put_text(region, 2, "r");
  put_varint(region, 5, 1);
  auto granted_bad = granted;
  put_bytes(granted_bad, 100, region);
  rejected(wrap(1, 7, granted_bad), "shared region without rows");
  put_varint(region, 6, 1);
  granted_bad = granted;
  put_bytes(granted_bad, 100, region);
  EXPECT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 7, granted_bad)));

  // Control response and the new messages.
  std::vector<uint8_t> answer;
  put_varint(answer, 1, 1);
  put_varint(answer, 2, 1);
  put_varint(answer, 3, 1);
  rejected(wrap(1, 14, answer), "control response without a control identifier");
  put_varint(answer, 4, 1);
  ASSERT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 14, answer)));
  put_bytes(answer, 8, {});
  rejected(wrap(1, 14, answer), "controlOutcome present and empty");
  std::vector<uint8_t> modification;
  put_varint(modification, 1, 1);
  rejected(wrap(1, 100, modification), "modification without a subscription identifier");
  std::vector<uint8_t> update;
  put_varint(update, 1, 1);
  ASSERT_TRUE(e3ap_protobuf_codec::decode(wrap(1, 101, update)));
  put_bytes(update, 3, std::vector<uint8_t>(65, 1));
  rejected(wrap(1, 101, update), "65 removed RAN functions");
}

TEST(dapp_e3ap_protobuf_codec, peek_reads_routing_fields_without_decoding)
{
  auto response = full_setup_response();
  auto view     = e3ap_protobuf_codec::peek(encode(pdu_of(response, 31)));
  ASSERT_TRUE(view);
  EXPECT_EQ(view->pdu_id, 31U);
  EXPECT_EQ(view->message, 4U);
  EXPECT_EQ(view->dapp_identifier, std::optional<uint16_t>(101));
  EXPECT_EQ(view->request_id, 1U);
  EXPECT_TRUE(view->positive);

  e3ap_message_ack ack;
  ack.request_id    = 77;
  ack.response_code = e3ap_response_code::negative;
  view              = e3ap_protobuf_codec::peek(encode(pdu_of(ack)));
  ASSERT_TRUE(view);
  EXPECT_EQ(view->message, 13U);
  EXPECT_FALSE(view->dapp_identifier);
  EXPECT_EQ(view->request_id, 77U);
  EXPECT_FALSE(view->positive);

  e3ap_dapp_report report;
  report.dapp_identifier         = 4000;
  report.ran_function_identifier = 1;
  report.report_data             = {1};
  report.sequence_identifier     = 1;
  view                           = e3ap_protobuf_codec::peek(encode(pdu_of(report)));
  ASSERT_TRUE(view);
  EXPECT_EQ(view->dapp_identifier, std::optional<uint16_t>(4000));
  EXPECT_TRUE(view->positive);

  auto answer            = plain_control_response();
  answer.response_code   = e3ap_response_code::negative;
  answer.dapp_identifier = 900;
  view                   = e3ap_protobuf_codec::peek(encode(pdu_of(answer)));
  ASSERT_TRUE(view);
  EXPECT_EQ(view->message, 14U);
  EXPECT_EQ(view->dapp_identifier, std::optional<uint16_t>(900));
  EXPECT_EQ(view->request_id, 5U);
  EXPECT_FALSE(view->positive);

  e3ap_subscription_modification modification;
  modification.dapp_identifier = 12;
  modification.subscription_id = 1;
  view                         = e3ap_protobuf_codec::peek(encode(pdu_of(modification)));
  ASSERT_TRUE(view);
  EXPECT_EQ(view->message, 100U);
  EXPECT_EQ(view->dapp_identifier, std::optional<uint16_t>(12));
  e3ap_service_update update;
  update.dapp_identifier = 13;
  view                   = e3ap_protobuf_codec::peek(encode(pdu_of(update)));
  ASSERT_TRUE(view);
  EXPECT_EQ(view->message, 101U);
  EXPECT_EQ(view->dapp_identifier, std::optional<uint16_t>(13));

  EXPECT_FALSE(e3ap_protobuf_codec::peek(std::vector<uint8_t>{0x08, 0x01}));
  EXPECT_FALSE(e3ap_protobuf_codec::peek(std::vector<uint8_t>{0x0b}));
}

TEST(dapp_e3ap_protobuf_codec, a_setup_request_is_recognised_in_protobuf_and_not_in_aper)
{
  e3ap_setup_request setup;
  setup.dapp_name    = "d";
  setup.dapp_version = "1";
  setup.vendor       = "v";
  EXPECT_TRUE(e3ap_protobuf_codec::looks_like_setup_request(encode(pdu_of(setup))));
  setup.capabilities  = e3ap_capabilities{e3ap_capability::fragmentation};
  setup.dapp_instance = identity(3);
  EXPECT_TRUE(e3ap_protobuf_codec::looks_like_setup_request(encode(pdu_of(setup, 4294967295U, 1))));
  EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(encode(pdu_of(e3ap_release_message{2}))));
  EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(encode(pdu_of(full_setup_response()))));
  EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(std::vector<uint8_t>{}));
  EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(std::vector<uint8_t>{0x0b}));
  // Without an id, or without one of its texts, it is not one.
  std::vector<uint8_t> body;
  put_text(body, 1, "1.0.0");
  put_text(body, 2, "d");
  put_text(body, 3, "1");
  EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(wrap(1, 3, body)));
  put_text(body, 4, "v");
  EXPECT_TRUE(e3ap_protobuf_codec::looks_like_setup_request(wrap(1, 3, body)));
  EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(wrap(0, 3, body)));

  // An endpoint that reads the first message of a peer can tell the two encodings: the APER
  // encoding of a setup request is never taken for a Protobuf one. The reverse needs care. APER has
  // no framing of its own, and some Protobuf setup requests (one in eight of these random ones) are
  // also a well-formed APER PDU, an E3-SubscriptionDelete. So such an endpoint asks
  // looks_like_setup_request first, or accepts an APER reading only when it is a setup request,
  // which it never is.
  pdu_generator generator(17);
  std::size_t   also_aper = 0;
  for (std::size_t iteration = 0; iteration != 4000; ++iteration) {
    // setup requests only
    const auto pdu  = generator.next(iteration * pdu_generator::nof_messages);
    auto       aper = e3ap_asn1_codec::encode(pdu);
    ASSERT_TRUE(aper) << aper.detail;
    EXPECT_FALSE(e3ap_protobuf_codec::looks_like_setup_request(*aper.value)) << to_hex(*aper.value);
    EXPECT_FALSE(e3ap_protobuf_codec::decode(*aper.value)) << to_hex(*aper.value);
    const auto protobuf = encode(pdu);
    EXPECT_TRUE(e3ap_protobuf_codec::looks_like_setup_request(protobuf));
    auto misread = e3ap_asn1_codec::decode(protobuf);
    if (misread) {
      ++also_aper;
      EXPECT_FALSE(std::holds_alternative<e3ap_setup_request>(misread.value->message)) << to_hex(protobuf);
    }
  }
  EXPECT_GT(also_aper, 0U) << "if APER no longer reads any of them, the note above can go";
}

TEST(dapp_e3ap_protobuf_codec, aper_and_protobuf_carry_the_same_protocol)
{
  for (const auto content : {pdu_content::libe3_only, pdu_content::shared_grammar}) {
    pdu_generator generator(content == pdu_content::shared_grammar ? 101 : 202, content);
    for (std::size_t iteration = 0; iteration != 14000; ++iteration) {
      const auto pdu = generator.next(iteration);
      SCOPED_TRACE(kind_name(pdu.message));
      auto aper     = e3ap_asn1_codec::encode(pdu);
      auto protobuf = e3ap_protobuf_codec::encode(pdu);
      ASSERT_TRUE(aper) << aper.detail;
      ASSERT_TRUE(protobuf) << protobuf.detail;
      // APER -> value -> Protobuf equals Protobuf directly, and the reverse.
      auto from_aper = e3ap_asn1_codec::decode(*aper.value);
      ASSERT_TRUE(from_aper) << from_aper.detail;
      auto as_protobuf = e3ap_protobuf_codec::encode(*from_aper.value);
      ASSERT_TRUE(as_protobuf) << as_protobuf.detail;
      ASSERT_EQ(to_hex(*as_protobuf.value), to_hex(*protobuf.value));
      auto from_protobuf = e3ap_protobuf_codec::decode(*protobuf.value);
      ASSERT_TRUE(from_protobuf) << from_protobuf.detail;
      auto as_aper = e3ap_asn1_codec::encode(*from_protobuf.value);
      ASSERT_TRUE(as_aper) << as_aper.detail;
      ASSERT_EQ(to_hex(*as_aper.value), to_hex(*aper.value));
    }
  }
}

TEST(dapp_e3ap_protobuf_codec, what_protobuf_cannot_say_is_documented_and_harmless)
{
  // A timestamp of 0 and an empty RAN function list that is present have no Protobuf encoding.
  auto response = full_setup_response();
  response.ran_functions.clear();
  response.ran_functions_present = true;
  const auto pdu                 = pdu_of(response, 3, 0);
  auto       back                = e3ap_protobuf_codec::decode(encode(pdu));
  ASSERT_TRUE(back) << back.detail;
  EXPECT_FALSE(back.value->timestamp_ns);
  EXPECT_FALSE(std::get<e3ap_setup_response>(back.value->message).ran_functions_present);
  // APER keeps both.
  auto aper = e3ap_asn1_codec::encode(pdu);
  ASSERT_TRUE(aper) << aper.detail;
  auto aper_back = e3ap_asn1_codec::decode(*aper.value);
  ASSERT_TRUE(aper_back) << aper_back.detail;
  EXPECT_EQ(aper_back.value->timestamp_ns, std::optional<int64_t>(0));
  EXPECT_TRUE(std::get<e3ap_setup_response>(aper_back.value->message).ran_functions_present);
  // A timestamp before the epoch survives.
  EXPECT_EQ(round_trip(e3ap_release_message{1}, -5).dapp_identifier, 1);
}

TEST(dapp_e3ap_protobuf_codec, mutated_input_never_crashes_and_accepted_input_is_canonicalised)
{
  std::mt19937                      random(20261118);
  std::vector<std::vector<uint8_t>> seeds;
  pdu_generator                     generator(77);
  for (std::size_t kind = 0; kind != 4 * pdu_generator::nof_messages; ++kind) {
    seeds.push_back(encode(generator.next(kind)));
  }
  seeds.push_back(encode(pdu_of(full_setup_response())));
  std::size_t accepted = 0;
  for (int iteration = 0; iteration != 40000; ++iteration) {
    auto bytes = seeds[static_cast<std::size_t>(iteration) % seeds.size()];
    for (int edit = 0, edits = 1 + static_cast<int>(random() % 4); edit != edits; ++edit) {
      const std::size_t at = random() % bytes.size();
      switch (random() % 3) {
        case 0:
          bytes[at] = static_cast<uint8_t>(random());
          break;
        case 1:
          bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at));
          break;
        default:
          bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at), static_cast<uint8_t>(random()));
          break;
      }
      if (bytes.empty()) {
        bytes.push_back(0);
      }
    }
    auto decoded = e3ap_protobuf_codec::decode(bytes);
    static_cast<void>(e3ap_protobuf_codec::peek(bytes));
    static_cast<void>(e3ap_protobuf_codec::looks_like_setup_request(bytes));
    if (decoded) {
      ++accepted;
      // Whatever is accepted re-encodes (the decoder accepts nothing the encoder would refuse), that
      // encoding is a fixed point, and APER can carry the value too.
      auto again = e3ap_protobuf_codec::encode(*decoded.value);
      ASSERT_TRUE(again) << again.detail << " for accepted input " << to_hex(bytes);
      auto twice = e3ap_protobuf_codec::decode(*again.value);
      ASSERT_TRUE(twice) << twice.detail;
      auto thrice = e3ap_protobuf_codec::encode(*twice.value);
      ASSERT_TRUE(thrice);
      ASSERT_EQ(to_hex(*thrice.value), to_hex(*again.value));
      auto aper = e3ap_asn1_codec::encode(*decoded.value);
      ASSERT_TRUE(aper) << aper.detail << " for accepted input " << to_hex(bytes);
    }
  }
  EXPECT_GT(accepted, 1000U) << "the mutations should leave many inputs valid";
}
