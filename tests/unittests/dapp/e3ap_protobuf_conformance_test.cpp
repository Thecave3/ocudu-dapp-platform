// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
// The hand-written E3AP Protobuf codec against libprotobuf built from the two schemas:
//  - schemas/e3/interop/libe3/e3ap-1.0.0.proto (libe3 0.6.0's, vendored verbatim), and
//  - schemas/e3/protobuf/e3ap-shared-1.0.0.proto (the shared grammar, its wire superset).
// Checks that the superset schema really is one (every libe3 field unchanged, every addition
// numbered from 100 in the order pinned here), that every field means what its name says (messages
// built through the generated classes decode to the expected values), that random PDUs of every
// message encode exactly as libprotobuf serialises them, and that libe3's own schema reads them.

#include "e3ap-1.0.0.pb.h"
#include "e3ap-shared-1.0.0.pb.h"
#include "e3ap_pdu_generator.h"
#include "ocudu/dapp/e3/e3ap_protobuf_codec.h"
#include <gtest/gtest.h>
#include <map>
#include <random>

using namespace ocudu::dapp::e3;
namespace gpb    = google::protobuf;
namespace shared = e3ap::shared::v1;
using ocudu::dapp::e3::testing::pdu_content;
using ocudu::dapp::e3::testing::pdu_generator;

namespace {

std::string to_hex(const std::string& bytes)
{
  static const char digits[] = "0123456789abcdef";
  std::string       text;
  for (const char byte : bytes) {
    text.push_back(digits[static_cast<uint8_t>(byte) >> 4]);
    text.push_back(digits[static_cast<uint8_t>(byte) & 15]);
  }
  return text;
}

std::string as_string(const std::vector<uint8_t>& bytes)
{
  return std::string(bytes.begin(), bytes.end());
}

/// libprotobuf's canonical serialisation (deterministic, so maps and unknowns are stable).
std::string serialise(const gpb::Message& message)
{
  std::string                 out;
  gpb::io::StringOutputStream stream(&out);
  {
    gpb::io::CodedOutputStream coded(&stream);
    coded.SetSerializationDeterministic(true);
    EXPECT_TRUE(message.SerializeToCodedStream(&coded));
  }
  return out;
}

/// Decodes what libprotobuf serialised from \p message.
e3ap_pdu decode(const shared::E3Pdu& message)
{
  const std::string bytes   = serialise(message);
  auto              decoded = e3ap_protobuf_codec::decode(std::vector<uint8_t>(bytes.begin(), bytes.end()));
  EXPECT_TRUE(decoded) << decoded.detail << ": " << message.ShortDebugString();
  if (!decoded) {
    return {};
  }
  // And the codec writes the same bytes back.
  auto again = e3ap_protobuf_codec::encode(*decoded.value);
  EXPECT_TRUE(again) << again.detail;
  if (again) {
    EXPECT_EQ(to_hex(as_string(*again.value)), to_hex(bytes)) << message.ShortDebugString();
  }
  return *decoded.value;
}

const gpb::FileDescriptor* libe3_file()
{
  return libe3::e3ap::v1::E3Pdu::descriptor()->file();
}

const gpb::FileDescriptor* shared_file()
{
  return shared::E3Pdu::descriptor()->file();
}

std::string sixteen(char first)
{
  std::string value(16, first);
  value[15] = static_cast<char>(first + 1);
  return value;
}

void fill(shared::RadioTime& time)
{
  time.set_frame(1023);
  time.set_slot(19);
  time.set_slots_per_frame(20);
  time.set_hyper_frame(7);
  time.set_utc(1756800000123456789ULL);
  time.set_cell(65535);
}

e3ap_radio_time filled_radio_time()
{
  e3ap_radio_time time;
  time.frame           = 1023;
  time.slot            = 19;
  time.slots_per_frame = 20;
  time.hyper_frame     = 7;
  time.utc_ns          = 1756800000123456789ULL;
  time.cell            = 65535;
  return time;
}

void fill(shared::RanFunctionDef& function)
{
  function.set_ran_function_identifier(10);
  function.add_telemetry_identifier_list(1);
  function.add_telemetry_identifier_list(300);
  function.add_control_identifier_list(2);
  function.set_ran_function_data("\x01\x02");
  function.set_ran_function_name("OCUDU-TELEMETRY");
  function.set_ran_function_version("1.2");
  function.set_ran_function_oid("1.3.6.1.4.1.53148.1.1.2.2");
}

void expect_filled(const e3ap_ran_function_definition& function)
{
  EXPECT_EQ(function.ran_function_identifier, 10);
  EXPECT_EQ(function.telemetry_identifiers, (std::vector<uint16_t>{1, 300}));
  EXPECT_EQ(function.control_identifiers, (std::vector<uint16_t>{2}));
  EXPECT_EQ(function.ran_function_data, (std::vector<uint8_t>{1, 2}));
  EXPECT_EQ(function.ran_function_name, "OCUDU-TELEMETRY");
  EXPECT_EQ(function.ran_function_version, "1.2");
  EXPECT_EQ(function.ran_function_oid, (std::vector<uint32_t>{1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 2}));
}

} // namespace

TEST(dapp_e3ap_protobuf_conformance, shared_schema_is_a_wire_superset_of_the_libe3_schema)
{
  const auto* upstream = libe3_file();
  const auto* superset = shared_file();
  ASSERT_EQ(upstream->syntax(), superset->syntax());
  for (int index = 0; index != upstream->enum_type_count(); ++index) {
    const auto* theirs = upstream->enum_type(index);
    const auto* ours   = superset->FindEnumTypeByName(theirs->name());
    ASSERT_NE(ours, nullptr) << theirs->name();
    for (int value = 0; value != theirs->value_count(); ++value) {
      const auto* match = ours->FindValueByNumber(theirs->value(value)->number());
      ASSERT_NE(match, nullptr) << theirs->value(value)->name();
      EXPECT_EQ(match->name(), theirs->value(value)->name());
    }
    // A value the shared grammar adds comes after every value of libe3.
    for (int value = 0; value != ours->value_count(); ++value) {
      if (theirs->FindValueByNumber(ours->value(value)->number()) == nullptr) {
        EXPECT_GT(ours->value(value)->number(), theirs->value(theirs->value_count() - 1)->number())
            << ours->value(value)->name();
      }
    }
  }
  int libe3_fields = 0;
  /// "Message.field" -> number, for everything the shared grammar adds to a libe3 message.
  std::vector<std::string> additions;
  for (int index = 0; index != upstream->message_type_count(); ++index) {
    const auto* theirs = upstream->message_type(index);
    const auto* ours   = superset->FindMessageTypeByName(theirs->name());
    ASSERT_NE(ours, nullptr) << theirs->name();
    for (int item = 0; item != theirs->field_count(); ++item, ++libe3_fields) {
      const auto* field = theirs->field(item);
      const auto* match = ours->FindFieldByNumber(field->number());
      ASSERT_NE(match, nullptr) << theirs->name() << "." << field->name();
      SCOPED_TRACE(theirs->full_name() + "." + field->name());
      EXPECT_EQ(match->name(), field->name());
      EXPECT_EQ(match->type(), field->type());
      EXPECT_EQ(match->label(), field->label());
      EXPECT_EQ(match->has_presence(), field->has_presence());
      EXPECT_EQ(match->is_packed(), field->is_packed());
      EXPECT_EQ(match->containing_oneof() != nullptr, field->containing_oneof() != nullptr);
      if (field->containing_oneof() != nullptr && match->containing_oneof() != nullptr) {
        EXPECT_EQ(match->containing_oneof()->name(), field->containing_oneof()->name());
      }
      if (field->message_type() != nullptr) {
        EXPECT_EQ(match->message_type()->name(), field->message_type()->name());
      }
      if (field->enum_type() != nullptr) {
        EXPECT_EQ(match->enum_type()->name(), field->enum_type()->name());
      }
    }
    // Everything the shared grammar adds to a libe3 message is numbered 100, 101, ... in the order
    // it is declared, and an older parser can leave it out: it has presence or is repeated.
    int next = 100;
    for (int item = 0; item != ours->field_count(); ++item) {
      const auto* field = ours->field(item);
      if (theirs->FindFieldByNumber(field->number()) != nullptr) {
        continue;
      }
      EXPECT_EQ(field->number(), next) << ours->name() << "." << field->name();
      EXPECT_TRUE(field->has_presence()) << ours->name() << "." << field->name();
      additions.push_back(ours->name() + "." + field->name() + "=" + std::to_string(field->number()));
      ++next;
    }
  }
  EXPECT_EQ(libe3_fields, 80) << "libe3's schema changed: re-vendor it and review the superset";

  // The additions, as agreed with libe3 (the order of the "Shared grammar" fields of each message
  // in schemas/e3/e3ap-shared-1.0.0.asn1). A number never changes once it is here.
  const std::vector<std::string> agreed = {
      "SetupRequest.capabilities=100",
      "SetupRequest.dapp_instance=101",
      "RanFunctionDef.ran_function_name=100",
      "RanFunctionDef.ran_function_version=101",
      "RanFunctionDef.ran_function_oid=102",
      "SetupResponse.capabilities=100",
      "SetupResponse.ran_instance=101",
      "SetupResponse.maximum_payload_bytes=102",
      "SetupResponse.maximum_fragment_bytes=103",
      "SetupResponse.data_channel=104",
      "SubscriptionRequest.subscription_data=100",
      "SubscriptionRequest.delivery_mode=101",
      "SubscriptionRequest.minimum_by_reference_bytes=102",
      "SubscriptionRequest.time_alignment=103",
      "SubscriptionResponse.shared_region=100",
      "IndicationMessage.subscription_id=100",
      "IndicationMessage.telemetry_identifier=101",
      "IndicationMessage.sequence=102",
      "IndicationMessage.fragment_index=103",
      "IndicationMessage.fragment_count=104",
      "IndicationMessage.payload_bytes=105",
      "IndicationMessage.by_reference=106",
      "IndicationMessage.radio_time=107",
      "DAppControlAction.fragment_index=100",
      "DAppControlAction.fragment_count=101",
      "DAppControlAction.payload_bytes=102",
      "DAppControlAction.target_time=103",
      "DAppControlAction.validity_slots=104",
      "ControlResponse.fragment_index=100",
      "ControlResponse.fragment_count=101",
      "ControlResponse.payload_bytes=102",
      "ControlResponse.applied_time=103",
      "E3Pdu.subscription_modification=100",
      "E3Pdu.service_update=101",
  };
  EXPECT_EQ(additions, agreed);
  EXPECT_EQ(shared::CAUSE_TARGET_TIME_MISSED, 15);
  EXPECT_EQ(shared::MEMORY_DOMAIN_SHARED_FD, 6);
  for (const auto capability : {e3ap_capability::fragmentation, e3ap_capability::by_reference,
                                e3ap_capability::radio_time, e3ap_capability::data_channel,
                                e3ap_capability::subscription_modification, e3ap_capability::service_update}) {
    EXPECT_NE(shared::Capability_descriptor()->FindValueByNumber(static_cast<int>(capability)), nullptr);
  }
  EXPECT_EQ(shared::CAPABILITY_FRAGMENTATION, static_cast<int>(e3ap_capability::fragmentation));
  EXPECT_EQ(shared::CAPABILITY_BY_REFERENCE, static_cast<int>(e3ap_capability::by_reference));
  EXPECT_EQ(shared::CAPABILITY_RADIO_TIME, static_cast<int>(e3ap_capability::radio_time));
  EXPECT_EQ(shared::CAPABILITY_DATA_CHANNEL, static_cast<int>(e3ap_capability::data_channel));
  EXPECT_EQ(shared::CAPABILITY_SUBSCRIPTION_MODIFICATION, static_cast<int>(e3ap_capability::subscription_modification));
  EXPECT_EQ(shared::CAPABILITY_SERVICE_UPDATE, static_cast<int>(e3ap_capability::service_update));
  EXPECT_EQ(shared::Capability_descriptor()->value_count(), 6);
  // The members of E3Pdu.msg that libe3 has are the message's position in the grammar plus 3.
  EXPECT_EQ(shared::E3Pdu::kControlResponseFieldNumber, 14);
}

TEST(dapp_e3ap_protobuf_conformance, every_field_means_what_its_name_says)
{
  // Built through the classes protoc generates from the schema, so a field number this codec had
  // wrong would show as a wrong value here.
  {
    shared::E3Pdu pdu;
    pdu.set_id(4294967295U);
    pdu.set_timestamp(1756800000123456789ULL);
    auto& setup = *pdu.mutable_setup_request();
    setup.set_e3ap_protocol_version("1.0.0");
    setup.set_dapp_name("name");
    setup.set_dapp_version("version");
    setup.set_vendor("vendor");
    setup.set_capabilities((1U << shared::CAPABILITY_BY_REFERENCE) | (1U << shared::CAPABILITY_SERVICE_UPDATE));
    setup.set_dapp_instance(sixteen('a'));
    const auto decoded = decode(pdu);
    EXPECT_EQ(decoded.id, 4294967295U);
    EXPECT_EQ(decoded.timestamp_ns, std::optional<int64_t>(1756800000123456789LL));
    const auto& read = std::get<e3ap_setup_request>(decoded.message);
    EXPECT_EQ(read.e3ap_protocol_version, "1.0.0");
    EXPECT_EQ(read.dapp_name, "name");
    EXPECT_EQ(read.dapp_version, "version");
    EXPECT_EQ(read.vendor, "vendor");
    ASSERT_TRUE(read.capabilities);
    EXPECT_EQ(*read.capabilities,
              (e3ap_capabilities{e3ap_capability::by_reference, e3ap_capability::service_update}));
    ASSERT_TRUE(read.dapp_instance);
    EXPECT_EQ(std::string(read.dapp_instance->bytes.begin(), read.dapp_instance->bytes.end()), sixteen('a'));
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& response = *pdu.mutable_setup_response();
    response.set_request_id(77);
    response.set_response_code(shared::RESPONSE_CODE_NEGATIVE);
    response.set_e3ap_protocol_version("1.0.0");
    response.set_dapp_identifier(101);
    response.set_ran_identifier("ran");
    fill(*response.add_ran_function_list());
    response.set_cause(shared::CAUSE_TARGET_TIME_MISSED);
    response.set_detail("detail");
    response.set_capabilities(1U << shared::CAPABILITY_DATA_CHANNEL);
    response.set_ran_instance(sixteen('r'));
    response.set_maximum_payload_bytes(16777216);
    response.set_maximum_fragment_bytes(32768);
    response.mutable_data_channel()->set_path("/run/e3");
    response.mutable_data_channel()->set_token(sixteen('t'));
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_setup_response>(decoded.message);
    EXPECT_EQ(read.request_id, 77U);
    EXPECT_EQ(read.response_code, e3ap_response_code::negative);
    EXPECT_EQ(read.e3ap_protocol_version, std::optional<std::string>("1.0.0"));
    EXPECT_EQ(read.dapp_identifier, std::optional<uint16_t>(101));
    EXPECT_EQ(read.ran_identifier, "ran");
    ASSERT_EQ(read.ran_functions.size(), 1U);
    expect_filled(read.ran_functions[0]);
    EXPECT_EQ(read.cause, std::optional(e3ap_cause::target_time_missed));
    EXPECT_EQ(read.detail, "detail");
    EXPECT_EQ(read.capabilities, std::optional(e3ap_capabilities{e3ap_capability::data_channel}));
    ASSERT_TRUE(read.ran_instance);
    EXPECT_EQ(read.ran_instance->bytes[0], 'r');
    EXPECT_EQ(read.maximum_payload_bytes, std::optional<uint32_t>(16777216));
    EXPECT_EQ(read.maximum_fragment_bytes, std::optional<uint32_t>(32768));
    ASSERT_TRUE(read.data_channel);
    EXPECT_EQ(read.data_channel->path, "/run/e3");
    EXPECT_EQ(read.data_channel->token.bytes[15], 'u');
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& request = *pdu.mutable_subscription_request();
    request.set_dapp_identifier(3);
    request.set_ran_function_identifier(10);
    request.add_telemetry_identifier_list(5);
    request.add_control_identifier_list(6);
    request.set_subscription_time(86400);
    request.set_periodicity(2500);
    request.set_subscription_data("\x09\x08");
    request.set_delivery_mode(shared::DELIVERY_MODE_BY_REFERENCE);
    request.set_minimum_by_reference_bytes(4096);
    request.mutable_time_alignment()->set_every_n_slots(20);
    request.mutable_time_alignment()->set_phase(3);
    request.mutable_time_alignment()->set_cell(9);
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_subscription_request>(decoded.message);
    EXPECT_EQ(read.dapp_identifier, 3);
    EXPECT_EQ(read.ran_function_identifier, 10);
    EXPECT_EQ(read.telemetry_identifiers, (std::vector<uint16_t>{5}));
    EXPECT_EQ(read.control_identifiers, (std::vector<uint16_t>{6}));
    EXPECT_EQ(read.subscription_time_s, std::optional<uint32_t>(86400));
    EXPECT_EQ(read.periodicity, std::optional(std::chrono::microseconds(2500))) << "microseconds";
    EXPECT_EQ(read.subscription_data, (std::vector<uint8_t>{9, 8}));
    EXPECT_EQ(read.delivery_mode, std::optional(e3ap_delivery_mode::by_reference));
    EXPECT_EQ(read.minimum_by_reference_bytes, std::optional<uint32_t>(4096));
    ASSERT_TRUE(read.time_alignment);
    EXPECT_EQ(read.time_alignment->every_n_slots, 20);
    EXPECT_EQ(read.time_alignment->phase, 3);
    EXPECT_EQ(read.time_alignment->cell, std::optional<uint16_t>(9));
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& response = *pdu.mutable_subscription_response();
    response.set_request_id(8);
    response.set_dapp_identifier(3);
    response.set_response_code(shared::RESPONSE_CODE_POSITIVE);
    response.set_subscription_id(12);
    response.mutable_telemetry_identifier_list()->add_id(5);
    response.mutable_control_identifier_list();
    response.set_ran_function_identifier(10);
    response.set_periodicity(500);
    response.set_cause(shared::CAUSE_DUPLICATE);
    response.set_detail("d");
    auto& region = *response.mutable_shared_region();
    region.set_memory_domain(shared::MEMORY_DOMAIN_SHARED_FD);
    region.set_region_name("region");
    region.set_region_bytes(1ULL << 40);
    region.set_header_bytes(64);
    region.set_row_bytes(1ULL << 33);
    region.set_nof_rows(16);
    region.set_layout_version(2);
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_subscription_response>(decoded.message);
    EXPECT_EQ(read.request_id, 8U);
    EXPECT_EQ(read.dapp_identifier, 3);
    EXPECT_EQ(read.response_code, e3ap_response_code::positive);
    EXPECT_EQ(read.subscription_id, std::optional<uint16_t>(12));
    EXPECT_EQ(read.telemetry_identifiers, std::optional(std::vector<uint16_t>{5}));
    EXPECT_EQ(read.control_identifiers, std::optional(std::vector<uint16_t>{}));
    EXPECT_EQ(read.ran_function_identifier, std::optional<uint16_t>(10));
    EXPECT_EQ(read.periodicity, std::optional(std::chrono::microseconds(500)));
    EXPECT_EQ(read.cause, std::optional(e3ap_cause::duplicate));
    EXPECT_EQ(read.detail, "d");
    ASSERT_TRUE(read.shared_region);
    EXPECT_EQ(read.shared_region->memory_domain, e3ap_memory_domain::shared_fd);
    EXPECT_EQ(read.shared_region->region_name, "region");
    EXPECT_EQ(read.shared_region->region_bytes, 1ULL << 40);
    EXPECT_EQ(read.shared_region->header_bytes, 64);
    EXPECT_EQ(read.shared_region->row_bytes, 1ULL << 33);
    EXPECT_EQ(read.shared_region->nof_rows, 16);
    EXPECT_EQ(read.shared_region->layout_version, 2);
  }
  for (const bool on_device : {false, true}) {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& indication = *pdu.mutable_indication_message();
    indication.set_dapp_identifier(3);
    indication.set_ran_function_identifier(10);
    indication.set_protocol_data("\x01\x02\x03");
    indication.set_subscription_id(12);
    indication.set_telemetry_identifier(8);
    indication.set_sequence(0xFFFFFFFFFFFFFFFFULL);
    indication.set_fragment_index(2);
    indication.set_fragment_count(5);
    indication.set_payload_bytes(70000);
    auto& tensor = *indication.mutable_by_reference();
    tensor.set_memory_domain(on_device ? shared::MEMORY_DOMAIN_ACCELERATOR_IPC_EXPORT : shared::MEMORY_DOMAIN_POSIX_SHARED);
    if (on_device) {
      auto& ipc = *tensor.mutable_location()->mutable_accelerator_ipc();
      ipc.set_device_ordinal(1);
      ipc.set_allocation_id(99);
      ipc.set_memory_handle(std::string(64, 'm'));
      ipc.set_ready_event_handle(std::string(64, 'e'));
      ipc.set_byte_offset(4096);
    } else {
      auto& posix = *tensor.mutable_location()->mutable_posix_shared();
      posix.set_region_name("region");
      posix.set_row_index(15);
      posix.set_byte_offset(64);
    }
    tensor.set_byte_length(1U << 20);
    tensor.set_generation(31);
    tensor.set_element_type(shared::ELEMENT_TYPE_COMPLEX_FP32);
    tensor.add_dimensions(14);
    tensor.add_dimensions(3276);
    tensor.add_byte_strides(8);
    tensor.add_byte_strides(112);
    tensor.add_byte_strides(1ULL << 40);
    tensor.set_layout_id(4);
    tensor.set_lease_expiry_ns(123456789012345ULL);
    fill(*indication.mutable_radio_time());
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_indication_message>(decoded.message);
    EXPECT_EQ(read.dapp_identifier, 3);
    EXPECT_EQ(read.ran_function_identifier, 10);
    EXPECT_EQ(read.protocol_data, (std::vector<uint8_t>{1, 2, 3}));
    EXPECT_EQ(read.subscription_id, std::optional<uint16_t>(12));
    EXPECT_EQ(read.telemetry_identifier, std::optional<uint16_t>(8));
    EXPECT_EQ(read.sequence, std::optional<uint64_t>(0xFFFFFFFFFFFFFFFFULL));
    EXPECT_EQ(read.fragment_index, 2);
    EXPECT_EQ(read.fragment_count, 5U);
    EXPECT_EQ(read.payload_bytes, std::optional<uint32_t>(70000));
    EXPECT_EQ(read.radio_time, std::optional(filled_radio_time()));
    ASSERT_TRUE(read.by_reference);
    if (on_device) {
      EXPECT_EQ(read.by_reference->memory_domain, e3ap_memory_domain::accelerator_ipc_export);
      const auto* ipc = std::get_if<e3ap_accelerator_ipc_location>(&read.by_reference->location);
      ASSERT_NE(ipc, nullptr);
      EXPECT_EQ(ipc->device_ordinal, 1);
      EXPECT_EQ(ipc->allocation_id, 99U);
      EXPECT_EQ(ipc->memory_handle[63], 'm');
      ASSERT_TRUE(ipc->ready_event_handle);
      EXPECT_EQ((*ipc->ready_event_handle)[0], 'e');
      EXPECT_EQ(ipc->byte_offset, 4096U);
    } else {
      EXPECT_EQ(read.by_reference->memory_domain, e3ap_memory_domain::posix_shared);
      const auto* posix = std::get_if<e3ap_posix_shared_location>(&read.by_reference->location);
      ASSERT_NE(posix, nullptr);
      EXPECT_EQ(posix->region_name, "region");
      EXPECT_EQ(posix->row_index, 15);
      EXPECT_EQ(posix->byte_offset, 64U);
    }
    EXPECT_EQ(read.by_reference->byte_length, 1U << 20);
    EXPECT_EQ(read.by_reference->generation, 31U);
    EXPECT_EQ(read.by_reference->element_type, std::optional(e3ap_element_type::complex_fp32));
    EXPECT_EQ(read.by_reference->dimensions, (std::vector<uint32_t>{14, 3276}));
    EXPECT_EQ(read.by_reference->byte_strides, (std::vector<uint64_t>{8, 112, 1ULL << 40}));
    EXPECT_EQ(read.by_reference->layout_id, std::optional<uint16_t>(4));
    EXPECT_EQ(read.by_reference->lease_expiry_ns, std::optional<uint64_t>(123456789012345ULL));
  }
  for (int target = 0; target != 3; ++target) {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& control = *pdu.mutable_dapp_control_action();
    control.set_dapp_identifier(3);
    control.set_ran_function_identifier(11);
    control.set_control_identifier(2);
    control.set_action_data("\x07");
    control.set_sequence_id(4000000000U);
    control.set_request_ack(true);
    control.set_fragment_index(1);
    control.set_fragment_count(3);
    control.set_payload_bytes(65537);
    control.set_validity_slots(1048575);
    if (target == 0) {
      control.mutable_target_time()->set_next(true);
    } else if (target == 1) {
      fill(*control.mutable_target_time()->mutable_absolute());
    } else {
      control.mutable_target_time()->set_relative_slots(20480);
    }
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_dapp_control_action>(decoded.message);
    EXPECT_EQ(read.dapp_identifier, 3);
    EXPECT_EQ(read.ran_function_identifier, 11);
    EXPECT_EQ(read.control_identifier, 2);
    EXPECT_EQ(read.action_data, (std::vector<uint8_t>{7}));
    EXPECT_EQ(read.sequence_identifier, std::optional<uint32_t>(4000000000U));
    EXPECT_TRUE(read.request_ack);
    EXPECT_EQ(read.fragment_index, 1);
    EXPECT_EQ(read.fragment_count, 3U);
    EXPECT_EQ(read.payload_bytes, std::optional<uint32_t>(65537));
    EXPECT_EQ(read.validity_slots, std::optional<uint32_t>(1048575));
    ASSERT_TRUE(read.target_time);
    ASSERT_EQ(read.target_time->index(), static_cast<std::size_t>(target));
    if (target == 1) {
      EXPECT_EQ(std::get<e3ap_radio_time>(*read.target_time), filled_radio_time());
    } else if (target == 2) {
      EXPECT_EQ(std::get<e3ap_relative_slots>(*read.target_time).slots, 20480);
    }
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& report = *pdu.mutable_dapp_report();
    report.set_dapp_identifier(3);
    report.set_ran_function_identifier(11);
    report.set_report_data("\x05");
    report.set_sequence_id(9);
    const auto read_report = std::get<e3ap_dapp_report>(decode(pdu).message);
    EXPECT_EQ(read_report.sequence_identifier, std::optional<uint32_t>(9));
    EXPECT_EQ(read_report.report_data, (std::vector<uint8_t>{5}));
    auto& xapp = *pdu.mutable_xapp_control_action();
    xapp.set_dapp_identifier(4);
    xapp.set_ran_function_identifier(12);
    xapp.set_xapp_control_data("\x06");
    xapp.set_sequence_id(10);
    xapp.set_request_ack(true);
    const auto read_xapp = std::get<e3ap_xapp_control_action>(decode(pdu).message);
    EXPECT_EQ(read_xapp.dapp_identifier, 4);
    EXPECT_EQ(read_xapp.ran_function_identifier, 12);
    EXPECT_EQ(read_xapp.xapp_control_data, (std::vector<uint8_t>{6}));
    EXPECT_EQ(read_xapp.sequence_identifier, std::optional<uint32_t>(10));
    EXPECT_TRUE(read_xapp.request_ack);
    auto& ack = *pdu.mutable_message_ack();
    ack.set_request_id(11);
    ack.set_response_code(shared::RESPONSE_CODE_NEGATIVE);
    ack.set_cause(shared::CAUSE_SHUTTING_DOWN);
    ack.set_detail("bye");
    const auto read_ack = std::get<e3ap_message_ack>(decode(pdu).message);
    EXPECT_EQ(read_ack.request_id, 11U);
    EXPECT_EQ(read_ack.response_code, e3ap_response_code::negative);
    EXPECT_EQ(read_ack.cause, std::optional(e3ap_cause::shutting_down));
    EXPECT_EQ(read_ack.detail, "bye");
    pdu.mutable_release_message()->set_dapp_identifier(77);
    EXPECT_EQ(std::get<e3ap_release_message>(decode(pdu).message).dapp_identifier, 77);
    pdu.mutable_subscription_delete()->set_dapp_identifier(5);
    pdu.mutable_subscription_delete()->set_subscription_id(6);
    const auto read_delete = std::get<e3ap_subscription_delete>(decode(pdu).message);
    EXPECT_EQ(read_delete.dapp_identifier, 5);
    EXPECT_EQ(read_delete.subscription_id, 6);
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& response = *pdu.mutable_control_response();
    response.set_request_id(8);
    response.set_dapp_identifier(3);
    response.set_ran_function_identifier(11);
    response.set_control_identifier(2);
    response.set_response_code(shared::RESPONSE_CODE_NEGATIVE);
    response.set_cause(shared::CAUSE_TARGET_TIME_MISSED);
    response.set_detail("late");
    response.set_control_outcome("\x0a\x0b");
    response.set_fragment_index(1);
    response.set_fragment_count(2);
    response.set_payload_bytes(40000);
    fill(*response.mutable_applied_time());
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_control_response>(decoded.message);
    EXPECT_EQ(read.request_id, 8U);
    EXPECT_EQ(read.dapp_identifier, 3);
    EXPECT_EQ(read.ran_function_identifier, 11);
    EXPECT_EQ(read.control_identifier, 2);
    EXPECT_EQ(read.response_code, e3ap_response_code::negative);
    EXPECT_EQ(read.cause, std::optional(e3ap_cause::target_time_missed));
    EXPECT_EQ(read.detail, "late");
    EXPECT_EQ(read.control_outcome, (std::vector<uint8_t>{10, 11}));
    EXPECT_EQ(read.fragment_index, 1);
    EXPECT_EQ(read.fragment_count, 2U);
    EXPECT_EQ(read.payload_bytes, std::optional<uint32_t>(40000));
    EXPECT_EQ(read.applied_time, std::optional(filled_radio_time()));
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& modification = *pdu.mutable_subscription_modification();
    modification.set_dapp_identifier(3);
    modification.set_subscription_id(12);
    modification.set_subscription_time(60);
    modification.set_periodicity(1000);
    modification.set_subscription_data("\x04");
    modification.set_delivery_mode(shared::DELIVERY_MODE_IN_BAND);
    modification.set_minimum_by_reference_bytes(1);
    modification.mutable_time_alignment()->set_every_n_slots(2);
    modification.mutable_time_alignment()->set_phase(1);
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_subscription_modification>(decoded.message);
    EXPECT_EQ(read.dapp_identifier, 3);
    EXPECT_EQ(read.subscription_id, 12);
    EXPECT_EQ(read.subscription_time_s, std::optional<uint32_t>(60));
    EXPECT_EQ(read.periodicity, std::optional(std::chrono::microseconds(1000)));
    EXPECT_EQ(read.subscription_data, (std::vector<uint8_t>{4}));
    EXPECT_EQ(read.delivery_mode, std::optional(e3ap_delivery_mode::in_band));
    EXPECT_EQ(read.minimum_by_reference_bytes, std::optional<uint32_t>(1));
    ASSERT_TRUE(read.time_alignment);
    EXPECT_EQ(read.time_alignment->every_n_slots, 2);
    EXPECT_EQ(read.time_alignment->phase, 1);
    EXPECT_FALSE(read.time_alignment->cell);
  }
  {
    shared::E3Pdu pdu;
    pdu.set_id(1);
    auto& update = *pdu.mutable_service_update();
    update.set_dapp_identifier(3);
    fill(*update.add_ran_function_list());
    update.add_removed_ran_functions(11);
    update.add_removed_ran_functions(65535);
    const auto  decoded = decode(pdu);
    const auto& read    = std::get<e3ap_service_update>(decoded.message);
    EXPECT_EQ(read.dapp_identifier, 3);
    ASSERT_EQ(read.ran_functions.size(), 1U);
    expect_filled(read.ran_functions[0]);
    EXPECT_EQ(read.removed_ran_functions, (std::vector<uint16_t>{11, 65535}));
  }
}

TEST(dapp_e3ap_protobuf_conformance, random_pdus_encode_exactly_as_libprotobuf_serialises_them)
{
  for (const auto content : {pdu_content::libe3_only, pdu_content::shared_grammar}) {
    pdu_generator                      generator(content == pdu_content::shared_grammar ? 11 : 22, content);
    std::map<int, std::size_t>         members;
    for (std::size_t iteration = 0; iteration != 7000; ++iteration) {
      const auto pdu     = generator.next(iteration);
      auto       encoded = e3ap_protobuf_codec::encode(pdu);
      ASSERT_TRUE(encoded) << encoded.detail << " (message " << pdu.message.index() << ")";
      const std::string ours = as_string(*encoded.value);

      shared::E3Pdu superset;
      ASSERT_TRUE(superset.ParseFromString(ours));
      // Nothing libprotobuf does not know, at any depth: it would be kept and written back, and
      // the comparison below would not see it.
      std::string canonical = serialise(superset);
      superset.DiscardUnknownFields();
      ASSERT_EQ(to_hex(serialise(superset)), to_hex(canonical)) << "field not in e3ap-shared-1.0.0.proto";
      ASSERT_EQ(to_hex(canonical), to_hex(ours)) << "not libprotobuf-canonical: " << superset.ShortDebugString();
      ASSERT_NE(superset.msg_case(), shared::E3Pdu::MSG_NOT_SET);
      ++members[superset.msg_case()];

      // And it reads back to the same PDU.
      auto decoded = e3ap_protobuf_codec::decode(*encoded.value);
      ASSERT_TRUE(decoded) << decoded.detail;
      auto again = e3ap_protobuf_codec::encode(*decoded.value);
      ASSERT_TRUE(again);
      ASSERT_EQ(to_hex(as_string(*again.value)), to_hex(ours));

      // What libe3 0.6.0's own schema makes of it: never an error.
      libe3::e3ap::v1::E3Pdu upstream;
      ASSERT_TRUE(upstream.ParseFromString(ours));
      if (content == pdu_content::libe3_only) {
        // Without additions it is libe3's message exactly: nothing unknown, the same bytes.
        std::string theirs = serialise(upstream);
        upstream.DiscardUnknownFields();
        ASSERT_EQ(to_hex(serialise(upstream)), to_hex(theirs)) << "a field libe3 does not know";
        ASSERT_EQ(to_hex(theirs), to_hex(ours));
      } else if (pdu.message.index() >= 12) {
        // A message libe3 does not have is an empty oneof there, not another message.
        EXPECT_EQ(upstream.msg_case(), libe3::e3ap::v1::E3Pdu::MSG_NOT_SET);
      } else {
        // With additions libe3 reads its own part of the message: the same member, and what is left
        // after dropping the fields it does not know is what the shared schema reads from it too.
        EXPECT_EQ(static_cast<int>(upstream.msg_case()), static_cast<int>(superset.msg_case()));
        upstream.DiscardUnknownFields();
        const std::string libe3_part = serialise(upstream);
        shared::E3Pdu     reread;
        ASSERT_TRUE(reread.ParseFromString(libe3_part));
        EXPECT_EQ(to_hex(serialise(reread)), to_hex(libe3_part));
        auto libe3_view = e3ap_protobuf_codec::decode(std::vector<uint8_t>(libe3_part.begin(), libe3_part.end()));
        ASSERT_TRUE(libe3_view) << libe3_view.detail << ": " << upstream.ShortDebugString();
        EXPECT_EQ(libe3_view.value->message.index(), pdu.message.index());
      }
    }
    EXPECT_EQ(members.size(), generator.nof_kinds()) << "every message was generated";
  }
}

TEST(dapp_e3ap_protobuf_conformance, libprotobuf_output_with_reordered_fields_decodes_to_the_same_pdu)
{
  // libprotobuf may emit fields in any order on the wire (e.g. after merges); a message serialised
  // field by field in reverse must decode the same as the canonical form.
  pdu_generator generator(33);
  for (std::size_t iteration = 0; iteration != 1400; ++iteration) {
    const auto pdu     = generator.next(iteration);
    auto       encoded = e3ap_protobuf_codec::encode(pdu);
    ASSERT_TRUE(encoded) << encoded.detail;
    shared::E3Pdu message;
    ASSERT_TRUE(message.ParseFromString(as_string(*encoded.value)));

    // Reverse the top-level fields (the message first, then timestamp, then id), and inside the
    // message write every field as a part of its own, last field first: a parser merges the parts.
    const auto*                              reflection = message.GetReflection();
    std::vector<const gpb::FieldDescriptor*> fields;
    reflection->ListFields(message, &fields);
    std::string reversed;
    for (auto it = fields.rbegin(); it != fields.rend(); ++it) {
      if ((*it)->message_type() == nullptr) {
        shared::E3Pdu single;
        single.GetReflection()->SwapFields(&single, &message, {*it});
        reversed += serialise(single);
        single.GetReflection()->SwapFields(&single, &message, {*it});
        continue;
      }
      auto*                                    body = reflection->MutableMessage(&message, *it);
      std::vector<const gpb::FieldDescriptor*> inner;
      body->GetReflection()->ListFields(*body, &inner);
      std::unique_ptr<gpb::Message> part(body->New());
      std::unique_ptr<gpb::Message> outer(message.New());
      if (inner.empty()) {
        outer->GetReflection()->MutableMessage(outer.get(), *it);
        reversed += serialise(*outer);
        continue;
      }
      for (auto field = inner.rbegin(); field != inner.rend(); ++field) {
        part->Clear();
        part->GetReflection()->SwapFields(part.get(), body, {*field});
        outer->Clear();
        outer->GetReflection()->MutableMessage(outer.get(), *it)->CopyFrom(*part);
        reversed += serialise(*outer);
        part->GetReflection()->SwapFields(part.get(), body, {*field});
      }
    }
    auto decoded = e3ap_protobuf_codec::decode(std::vector<uint8_t>(reversed.begin(), reversed.end()));
    ASSERT_TRUE(decoded) << decoded.detail << " (message " << pdu.message.index() << ")";
    auto again = e3ap_protobuf_codec::encode(*decoded.value);
    ASSERT_TRUE(again);
    ASSERT_EQ(to_hex(as_string(*again.value)), to_hex(as_string(*encoded.value))) << "message " << pdu.message.index();
  }
}
