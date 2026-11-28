// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include <gtest/gtest.h>
#include <map>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

constexpr uint32_t vector_message_id = 42;
constexpr int64_t  vector_timestamp  = 1756800000123456789LL;

struct libe3_vector {
  const char* name;
  /// What libe3 0.6.0 writes.
  const char* libe3;
  /// What the shared grammar writes, when its octets differ from libe3's.
  const char* shared;
};

const libe3_vector libe3_vectors[] = {
#include "e3ap_libe3_vectors.inc"
};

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

std::vector<uint8_t> from_hex(const std::string& text)
{
  std::vector<uint8_t> bytes;
  for (std::size_t index = 0; index + 1 < text.size(); index += 2) {
    bytes.push_back(static_cast<uint8_t>(std::stoul(text.substr(index, 2), nullptr, 16)));
  }
  return bytes;
}

e3ap_pdu pdu_of(e3ap_message message, uint32_t id = 7)
{
  e3ap_pdu pdu;
  pdu.id      = id;
  pdu.message = std::move(message);
  return pdu;
}

std::vector<uint8_t> encode(const e3ap_pdu& pdu)
{
  auto encoded = e3ap_asn1_codec::encode(pdu);
  EXPECT_TRUE(encoded) << encoded.detail;
  return encoded ? *encoded.value : std::vector<uint8_t>{};
}

template <typename Message>
Message round_trip(const Message& message)
{
  auto decoded = e3ap_asn1_codec::decode(encode(pdu_of(message)));
  EXPECT_TRUE(decoded) << decoded.detail;
  if (!decoded || !std::holds_alternative<Message>(decoded.value->message)) {
    ADD_FAILURE() << "decoded another message";
    return {};
  }
  return std::get<Message>(decoded.value->message);
}

/// The PDUs of libe3's golden test, built from OCUDU's types.
std::map<std::string, e3ap_message> libe3_golden_messages()
{
  std::map<std::string, e3ap_message> out;

  e3ap_setup_request setup;
  setup.e3ap_protocol_version = "1.0.0";
  setup.dapp_name             = "vector-dapp";
  setup.dapp_version          = "0.1.3";
  setup.vendor                = "wineslab";
  out["SetupRequest"]         = setup;

  e3ap_setup_response setup_response;
  setup_response.request_id            = vector_message_id;
  setup_response.response_code         = e3ap_response_code::positive;
  setup_response.e3ap_protocol_version = "1.0.0";
  setup_response.dapp_identifier       = 7;
  setup_response.ran_identifier        = "vector-ran";
  e3ap_ran_function_definition function;
  function.ran_function_identifier = 1;
  function.telemetry_identifiers   = {1, 2};
  function.control_identifiers     = {1};
  function.ran_function_data       = {0xde, 0xad};
  setup_response.ran_functions     = {function};
  out["SetupResponse"]             = setup_response;

  e3ap_subscription_request subscription;
  subscription.dapp_identifier         = 7;
  subscription.ran_function_identifier = 1;
  subscription.telemetry_identifiers   = {1, 2};
  subscription.subscription_time_s     = 60;
  subscription.periodicity             = std::chrono::microseconds(100);
  out["SubscriptionRequest"]           = subscription;

  out["SubscriptionDelete"] = e3ap_subscription_delete{7, 1};

  e3ap_subscription_response granted;
  granted.request_id          = vector_message_id;
  granted.dapp_identifier     = 7;
  granted.response_code       = e3ap_response_code::positive;
  granted.subscription_id     = 1;
  out["SubscriptionResponse"] = granted;

  e3ap_indication_message indication;
  indication.dapp_identifier         = 7;
  indication.ran_function_identifier = 1;
  indication.protocol_data           = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  out["IndicationMessage"]           = indication;

  e3ap_dapp_control_action control;
  control.dapp_identifier            = 7;
  control.ran_function_identifier    = 1;
  control.control_identifier         = 1;
  control.action_data                = {0xaa, 0xbb};
  out["DAppControlAction"]           = control;
  control.request_ack                = true;
  out["DAppControlActionRequestAck"] = control;

  e3ap_dapp_report report;
  report.dapp_identifier         = 7;
  report.ran_function_identifier = 1;
  report.report_data             = {0xcc};
  report.sequence_identifier     = 9;
  out["DAppReport"]              = report;

  e3ap_xapp_control_action xapp;
  xapp.dapp_identifier               = 7;
  xapp.ran_function_identifier       = 1;
  xapp.xapp_control_data             = {0xee, 0xff};
  xapp.sequence_identifier           = 9;
  out["XAppControlAction"]           = xapp;
  xapp.request_ack                   = true;
  out["XAppControlActionRequestAck"] = xapp;

  out["ReleaseMessage"] = e3ap_release_message{7};

  e3ap_message_ack ack;
  ack.request_id           = vector_message_id;
  ack.response_code        = e3ap_response_code::negative;
  out["MessageAck"]        = ack;
  ack.cause                = e3ap_cause::not_found;
  ack.detail               = "no subscription to this RAN function";
  out["MessageAckRefused"] = ack;

  e3ap_control_response response;
  response.request_id               = vector_message_id;
  response.dapp_identifier          = 7;
  response.ran_function_identifier  = 1;
  response.control_identifier       = 1;
  response.response_code            = e3ap_response_code::positive;
  out["ControlResponse"]            = response;
  auto with_outcome                 = response;
  with_outcome.control_outcome      = {0xca, 0xfe};
  out["ControlResponseWithOutcome"] = with_outcome;
  response.response_code            = e3ap_response_code::negative;
  response.cause                    = e3ap_cause::not_found;
  response.detail                   = "no subscription to this RAN function";
  out["ControlResponseRefused"]     = response;

  e3ap_setup_response setup_refused;
  setup_refused.request_id     = vector_message_id;
  setup_refused.ran_identifier = "vector-ran";
  setup_refused.cause          = e3ap_cause::unsupported_protocol_version;
  setup_refused.detail         = "unsupported version";
  out["SetupResponseRefused"]  = setup_refused;

  e3ap_subscription_response refused;
  refused.request_id                 = vector_message_id;
  refused.dapp_identifier            = 7;
  refused.cause                      = e3ap_cause::unsupported_identifier;
  refused.detail                     = "unknown telemetry identifier 7";
  out["SubscriptionResponseRefused"] = refused;

  granted.telemetry_identifiers      = std::vector<uint16_t>{1, 2};
  granted.control_identifiers        = std::vector<uint16_t>{};
  granted.ran_function_identifier    = 1;
  granted.periodicity                = std::chrono::microseconds(100);
  out["SubscriptionResponseGranted"] = granted;
  return out;
}

e3ap_tensor_descriptor sample_descriptor()
{
  e3ap_posix_shared_location location;
  location.region_name = "/ocudu-e3-1-1-1";
  location.row_index   = 3;
  location.byte_offset = 4096;
  e3ap_tensor_descriptor descriptor;
  descriptor.location        = location;
  descriptor.byte_length     = 1 << 20;
  descriptor.generation      = 42;
  descriptor.element_type    = e3ap_element_type::complex_fp32;
  descriptor.dimensions      = {14, 3276, 4};
  descriptor.byte_strides    = {8ULL * 3276 * 4, 8 * 4, 8};
  descriptor.layout_id       = 2;
  descriptor.lease_expiry_ns = 123456789ULL;
  return descriptor;
}

e3ap_radio_time sample_radio_time()
{
  e3ap_radio_time time;
  time.frame           = 1023;
  time.slot            = 19;
  time.slots_per_frame = 20;
  time.hyper_frame     = 512;
  time.utc_ns          = 1756800000123456789ULL;
  time.cell            = 3;
  return time;
}

} // namespace

TEST(dapp_e3ap_asn1_codec, writes_what_libe3_writes_for_every_message_of_its_golden_test)
{
  const auto messages = libe3_golden_messages();
  for (const auto& vector : libe3_vectors) {
    SCOPED_TRACE(vector.name);
    const auto found = messages.find(vector.name);
    ASSERT_NE(found, messages.end()) << "no OCUDU value for this libe3 vector";
    e3ap_pdu pdu;
    pdu.id           = vector_message_id;
    pdu.timestamp_ns = vector_timestamp;
    pdu.message      = found->second;

    // The octets: libe3's own, except where the shared grammar declares more additions than
    // libe3 does today and the message carries one (a longer presence bitmap, same content).
    const std::string expected = *vector.shared != '\0' ? vector.shared : vector.libe3;
    EXPECT_EQ(to_hex(encode(pdu)), expected);

    // Reading: what libe3 writes today decodes to the same value and re-encodes canonically.
    auto decoded = e3ap_asn1_codec::decode(from_hex(vector.libe3));
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(decoded.value->id, vector_message_id);
    EXPECT_EQ(decoded.value->timestamp_ns, std::optional<int64_t>(vector_timestamp));
    EXPECT_EQ(decoded.value->message.index(), found->second.index());
    EXPECT_EQ(to_hex(encode(*decoded.value)), expected);
  }
}

TEST(dapp_e3ap_asn1_codec, a_message_without_additions_carries_no_extension_group)
{
  // The property that keeps OCUDU and libe3 byte-identical for peers that negotiated nothing:
  // leaving every addition unset is the same octets as a grammar that does not have them.
  const auto messages = libe3_golden_messages();
  for (const char* name : {"SetupRequest",
                           "SetupResponse",
                           "SubscriptionRequest",
                           "SubscriptionResponse",
                           "IndicationMessage",
                           "DAppControlAction",
                           "ControlResponse"}) {
    SCOPED_TRACE(name);
    for (const auto& vector : libe3_vectors) {
      if (std::string(vector.name) == name) {
        EXPECT_EQ(*vector.shared, '\0');
      }
    }
  }
}

TEST(dapp_e3ap_asn1_codec, setup_additions_round_trip)
{
  e3ap_setup_request request;
  request.dapp_name = "dapp";
  // E3-Version holds 32 octets
  request.dapp_version = "1.2.3-rc1+build.20261118";
  request.vendor       = "OCUDU";
  request.capabilities =
      e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::by_reference, e3ap_capability::radio_time};
  request.dapp_instance.emplace();
  request.dapp_instance->bytes.fill(0xa5);
  const auto request_back = round_trip(request);
  EXPECT_EQ(request_back.dapp_version, request.dapp_version);
  ASSERT_TRUE(request_back.capabilities);
  EXPECT_EQ(*request_back.capabilities, *request.capabilities);
  ASSERT_TRUE(request_back.dapp_instance);
  EXPECT_EQ(request_back.dapp_instance->bytes, request.dapp_instance->bytes);

  e3ap_setup_response response;
  response.request_id            = 9;
  response.response_code         = e3ap_response_code::positive;
  response.ran_identifier        = "ocudu-gnb";
  response.e3ap_protocol_version = "1.0.0";
  response.dapp_identifier       = 65535;
  e3ap_ran_function_definition function;
  function.ran_function_identifier = 13;
  function.telemetry_identifiers   = {1, 2, 65535};
  function.control_identifiers     = {1};
  function.ran_function_data       = {1, 2, 3};
  function.ran_function_name       = "ORAN-E2SM-LLC";
  function.ran_function_version    = "1.0.5";
  function.ran_function_oid        = {1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 5};
  response.ran_functions           = {function};
  response.ran_functions_present   = true;
  response.capabilities            = e3ap_capabilities{e3ap_capability::fragmentation};
  response.ran_instance.emplace();
  response.ran_instance->bytes.fill(0x5a);
  response.maximum_payload_bytes  = e3ap_maximum_payload_bytes;
  response.maximum_fragment_bytes = e3ap_maximum_fragment_bytes;
  e3ap_data_channel channel;
  channel.path = "@ocudu-e3-data-1234";
  channel.token.bytes.fill(0x3c);
  response.data_channel    = channel;
  const auto response_back = round_trip(response);
  ASSERT_EQ(response_back.ran_functions.size(), 1U);
  EXPECT_EQ(response_back.ran_functions[0].ran_function_name, "ORAN-E2SM-LLC");
  EXPECT_EQ(response_back.ran_functions[0].ran_function_version, "1.0.5");
  EXPECT_EQ(response_back.ran_functions[0].ran_function_oid, function.ran_function_oid);
  EXPECT_EQ(response_back.capabilities, response.capabilities);
  EXPECT_EQ(response_back.maximum_payload_bytes, response.maximum_payload_bytes);
  EXPECT_EQ(response_back.maximum_fragment_bytes, response.maximum_fragment_bytes);
  ASSERT_TRUE(response_back.data_channel);
  EXPECT_EQ(response_back.data_channel->path, channel.path);
  EXPECT_EQ(response_back.data_channel->token.bytes, channel.token.bytes);
  ASSERT_TRUE(response_back.ran_instance);
  EXPECT_EQ(response_back.ran_instance->bytes, response.ran_instance->bytes);
}

TEST(dapp_e3ap_asn1_codec, capabilities_encode_canonically_and_keep_unknown_bits)
{
  e3ap_setup_request request;
  request.dapp_name    = "d";
  request.dapp_version = "1";
  request.vendor       = "v";
  // An empty set is still a statement ("I know the shared grammar and ask for nothing").
  request.capabilities = e3ap_capabilities{};
  auto back            = round_trip(request);
  ASSERT_TRUE(back.capabilities);
  EXPECT_TRUE(back.capabilities->empty());
  // A bit this implementation has no name for survives a round trip, so a relay does not lose it.
  request.capabilities = e3ap_capabilities((uint64_t{1} << 63) | 1U);
  back                 = round_trip(request);
  ASSERT_TRUE(back.capabilities);
  EXPECT_EQ(back.capabilities->to_bits(), (uint64_t{1} << 63) | 1U);
  EXPECT_TRUE(back.capabilities->has(e3ap_capability::fragmentation));
  EXPECT_FALSE(back.capabilities->has(e3ap_capability::by_reference));
  // Equal sets are equal octets.
  EXPECT_EQ(encode(pdu_of(request)), encode(pdu_of(back)));
}

TEST(dapp_e3ap_asn1_codec, subscription_additions_round_trip)
{
  e3ap_subscription_request request;
  request.dapp_identifier            = 2;
  request.ran_function_identifier    = 10;
  request.telemetry_identifiers      = {1, 8};
  request.control_identifiers        = {4};
  request.subscription_time_s        = 86400;
  request.periodicity                = std::chrono::seconds(60);
  request.subscription_data          = std::vector<uint8_t>(e3ap_maximum_function_data / 8, 0x7e);
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = 0;
  request.time_alignment             = e3ap_time_alignment{20, 3, 1};
  const auto back                    = round_trip(request);
  EXPECT_EQ(back.subscription_time_s, request.subscription_time_s);
  EXPECT_EQ(back.periodicity, request.periodicity);
  EXPECT_EQ(back.subscription_data, request.subscription_data);
  EXPECT_EQ(back.delivery_mode, request.delivery_mode);
  EXPECT_EQ(back.minimum_by_reference_bytes, request.minimum_by_reference_bytes);
  ASSERT_TRUE(back.time_alignment);
  EXPECT_EQ(back.time_alignment->every_n_slots, 20);
  EXPECT_EQ(back.time_alignment->phase, 3);
  EXPECT_EQ(back.time_alignment->cell, std::optional<uint16_t>(1));

  e3ap_subscription_response response;
  response.request_id              = 5;
  response.dapp_identifier         = 2;
  response.response_code           = e3ap_response_code::positive;
  response.subscription_id         = 9;
  response.ran_function_identifier = 10;
  response.periodicity             = std::chrono::milliseconds(20);
  e3ap_shared_region region;
  region.region_name       = "/ocudu-e3-1-1-9";
  region.region_bytes      = 64 + 4 * 4096;
  region.row_bytes         = 4096;
  region.nof_rows          = 4;
  region.memory_domain     = e3ap_memory_domain::shared_fd;
  response.shared_region   = region;
  const auto response_back = round_trip(response);
  EXPECT_EQ(response_back.ran_function_identifier, std::optional<uint16_t>(10));
  EXPECT_EQ(response_back.periodicity, std::optional<std::chrono::microseconds>(std::chrono::milliseconds(20)));
  ASSERT_TRUE(response_back.shared_region);
  EXPECT_EQ(response_back.shared_region->memory_domain, e3ap_memory_domain::shared_fd);
  EXPECT_EQ(response_back.shared_region->region_name, region.region_name);

  e3ap_subscription_modification modification;
  modification.dapp_identifier = 2;
  modification.subscription_id = 9;
  modification.periodicity     = std::chrono::microseconds(500);
  modification.delivery_mode   = e3ap_delivery_mode::in_band;
  modification.time_alignment  = e3ap_time_alignment{1, 0, std::nullopt};
  const auto modification_back = round_trip(modification);
  EXPECT_EQ(modification_back.subscription_id, 9);
  EXPECT_EQ(modification_back.periodicity, modification.periodicity);
  EXPECT_EQ(modification_back.delivery_mode, modification.delivery_mode);
  EXPECT_FALSE(modification_back.subscription_time_s);
  EXPECT_TRUE(modification_back.subscription_data.empty());
  ASSERT_TRUE(modification_back.time_alignment);
  EXPECT_FALSE(modification_back.time_alignment->cell);
}

TEST(dapp_e3ap_asn1_codec, indication_and_control_additions_round_trip)
{
  e3ap_indication_message indication;
  indication.dapp_identifier         = 2;
  indication.ran_function_identifier = 10;
  indication.protocol_data           = std::vector<uint8_t>(e3ap_maximum_fragment_bytes, 0x11);
  indication.subscription_id         = 9;
  indication.telemetry_identifier    = 8;
  indication.sequence                = 0xffffffffffffffffULL;
  indication.fragment_index          = 2;
  indication.fragment_count          = 40;
  indication.payload_bytes           = 40 * e3ap_maximum_fragment_bytes - 5;
  indication.by_reference            = sample_descriptor();
  indication.radio_time              = sample_radio_time();
  const auto indication_back         = round_trip(indication);
  EXPECT_EQ(indication_back.sequence, indication.sequence);
  EXPECT_EQ(indication_back.fragment_index, 2);
  EXPECT_EQ(indication_back.fragment_count, 40U);
  EXPECT_EQ(indication_back.payload_bytes, indication.payload_bytes);
  ASSERT_TRUE(indication_back.by_reference);
  EXPECT_EQ(indication_back.by_reference->dimensions, indication.by_reference->dimensions);
  EXPECT_EQ(indication_back.by_reference->byte_strides, indication.by_reference->byte_strides);
  EXPECT_EQ(indication_back.radio_time, indication.radio_time);

  e3ap_dapp_control_action control;
  control.dapp_identifier         = 2;
  control.ran_function_identifier = 15;
  control.control_identifier      = 6;
  control.action_data             = {1};
  control.request_ack             = true;
  control.validity_slots          = 200;
  for (const e3ap_time_target& target : {e3ap_time_target{e3ap_next_slot{}},
                                         e3ap_time_target{sample_radio_time()},
                                         e3ap_time_target{e3ap_relative_slots{20480}}}) {
    control.target_time = target;
    const auto back     = round_trip(control);
    ASSERT_TRUE(back.target_time);
    EXPECT_EQ(back.target_time->index(), target.index());
    if (const auto* absolute = std::get_if<e3ap_radio_time>(&target)) {
      EXPECT_EQ(std::get<e3ap_radio_time>(*back.target_time), *absolute);
    }
    if (const auto* relative = std::get_if<e3ap_relative_slots>(&target)) {
      EXPECT_EQ(std::get<e3ap_relative_slots>(*back.target_time).slots, relative->slots);
    }
    EXPECT_TRUE(back.request_ack);
    EXPECT_EQ(back.validity_slots, std::optional<uint32_t>(200));
  }

  e3ap_control_response response;
  response.request_id              = 77;
  response.dapp_identifier         = 2;
  response.ran_function_identifier = 15;
  response.control_identifier      = 6;
  response.cause                   = e3ap_cause::target_time_missed;
  response.detail                  = "target slot passed";
  response.applied_time            = sample_radio_time();
  response.control_outcome         = {9, 9};
  response.fragment_index          = 1;
  response.fragment_count          = 2;
  response.payload_bytes           = 40000;
  const auto response_back         = round_trip(response);
  EXPECT_EQ(response_back.cause, std::optional<e3ap_cause>(e3ap_cause::target_time_missed));
  EXPECT_EQ(response_back.applied_time, response.applied_time);
  EXPECT_EQ(response_back.fragment_index, 1);
  EXPECT_EQ(response_back.fragment_count, 2U);
  EXPECT_EQ(response_back.payload_bytes, std::optional<uint32_t>(40000));

  e3ap_service_update update;
  update.dapp_identifier = 2;
  e3ap_ran_function_definition function;
  function.ran_function_identifier = 12;
  function.telemetry_identifiers   = {1};
  function.ran_function_data       = {0};
  function.ran_function_name       = "E3SM-ISAC";
  update.ran_functions             = {function};
  update.removed_ran_functions     = {14, 15};
  const auto update_back           = round_trip(update);
  ASSERT_EQ(update_back.ran_functions.size(), 1U);
  EXPECT_EQ(update_back.ran_functions[0].ran_function_name, "E3SM-ISAC");
  EXPECT_EQ(update_back.removed_ran_functions, update.removed_ran_functions);
}

TEST(dapp_e3ap_asn1_codec, a_whole_payload_states_no_fragment_fields)
{
  e3ap_indication_message whole;
  whole.dapp_identifier         = 2;
  whole.ran_function_identifier = 10;
  whole.protocol_data           = {1, 2, 3};
  auto with_size                = whole;
  with_size.payload_bytes       = 3;
  // payloadBytes describes a fragmented payload; stating it for a whole one would only add an
  // extension group to every indication.
  EXPECT_EQ(encode(pdu_of(whole)), encode(pdu_of(with_size)));
  EXPECT_EQ(round_trip(whole).payload_bytes, std::optional<uint32_t>(3));
}

TEST(dapp_e3ap_asn1_codec, refuses_values_outside_the_grammar)
{
  e3ap_setup_request setup;
  setup.dapp_name    = std::string(65, 'n');
  setup.dapp_version = "1";
  setup.vendor       = "v";
  EXPECT_FALSE(e3ap_asn1_codec::representable(setup)) << "name over 64 octets";
  setup.dapp_name    = "n";
  setup.dapp_version = std::string(33, '1');
  EXPECT_FALSE(e3ap_asn1_codec::representable(setup)) << "version over 32 octets";
  setup.dapp_version.clear();
  EXPECT_FALSE(e3ap_asn1_codec::representable(setup)) << "empty version";

  e3ap_subscription_request subscription;
  subscription.dapp_identifier         = 1;
  subscription.ran_function_identifier = 10;
  subscription.telemetry_identifiers.assign(257, 1);
  EXPECT_FALSE(e3ap_asn1_codec::representable(subscription)) << "list over 256 entries";
  subscription.telemetry_identifiers = {0};
  EXPECT_FALSE(e3ap_asn1_codec::representable(subscription)) << "identifier 0";
  subscription.telemetry_identifiers = {1};
  subscription.periodicity           = std::chrono::microseconds(60'000'001);
  EXPECT_FALSE(e3ap_asn1_codec::representable(subscription)) << "periodicity over 60 s";
  subscription.periodicity         = std::chrono::microseconds(60'000'000);
  subscription.subscription_time_s = 86401;
  EXPECT_FALSE(e3ap_asn1_codec::representable(subscription)) << "subscription time over a day";
  subscription.subscription_time_s = 86400;
  EXPECT_TRUE(e3ap_asn1_codec::representable(subscription));
  subscription.time_alignment = e3ap_time_alignment{4, 4, std::nullopt};
  EXPECT_FALSE(e3ap_asn1_codec::representable(subscription)) << "phase outside its period";

  e3ap_indication_message indication;
  indication.dapp_identifier         = 1;
  indication.ran_function_identifier = 10;
  indication.protocol_data.assign(e3ap_maximum_fragment_bytes + 1, 0);
  EXPECT_FALSE(e3ap_asn1_codec::representable(indication)) << "over 32 KiB in one message";
  indication.protocol_data.clear();
  EXPECT_FALSE(e3ap_asn1_codec::representable(indication)) << "empty payload";
  indication.protocol_data  = {1};
  indication.fragment_index = 3;
  indication.fragment_count = 3;
  EXPECT_FALSE(e3ap_asn1_codec::representable(indication)) << "fragment index beyond the count";

  e3ap_dapp_report report;
  report.dapp_identifier         = 1;
  report.ran_function_identifier = 1;
  report.report_data             = {1};
  EXPECT_FALSE(e3ap_asn1_codec::representable(report)) << "a report needs a sequence identifier";

  e3ap_radio_time time;
  time.slot            = 20;
  time.slots_per_frame = 20;
  e3ap_dapp_control_action control;
  control.dapp_identifier         = 1;
  control.ran_function_identifier = 1;
  control.control_identifier      = 1;
  control.action_data             = {1};
  control.target_time             = time;
  EXPECT_FALSE(e3ap_asn1_codec::representable(control)) << "slot outside the frame";

  e3ap_pdu zero = pdu_of(e3ap_release_message{1}, 0);
  EXPECT_FALSE(e3ap_asn1_codec::encode(zero)) << "message id 0";
  EXPECT_FALSE(e3ap_asn1_codec::decode(std::vector<uint8_t>{}));
  EXPECT_FALSE(e3ap_asn1_codec::decode(std::vector<uint8_t>{0xff, 0xff, 0xff}));
}

TEST(dapp_e3ap_asn1_codec, every_cause_round_trips)
{
  for (uint8_t value = 0; value <= static_cast<uint8_t>(e3ap_last_cause); ++value) {
    e3ap_message_ack ack;
    ack.request_id = 1;
    ack.cause      = static_cast<e3ap_cause>(value);
    EXPECT_EQ(round_trip(ack).cause, std::optional<e3ap_cause>(static_cast<e3ap_cause>(value)));
  }
}
