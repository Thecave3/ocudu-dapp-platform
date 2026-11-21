// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
// Random E3AP PDUs of every message of the shared grammar, within its bounds. Shared by the APER
// tests, the Protobuf tests and the test that the two encodings carry the same protocol, so it
// depends on no codec.

#pragma once

#include "ocudu/dapp/e3/e3ap_protocol.h"
#include <algorithm>
#include <random>

namespace ocudu::dapp::e3::testing {

/// What the generated PDUs carry.
enum class pdu_content {
  /// Only what libe3 0.6.0 writes: the twelve messages of its grammar and none of the additions
  /// libe3 and OCUDU share.
  libe3_only,
  /// Every message, and at random every addition of the shared grammar.
  shared_grammar
};

/// Random PDUs of every message. Every PDU is valid, and is one that both encodings can carry: a
/// timestamp is never 0 and a RAN function list is never present and empty, which Protobuf cannot
/// tell from an absent one.
class pdu_generator
{
public:
  /// Number of messages of the shared grammar; with \c libe3_only the first twelve are generated.
  static constexpr std::size_t nof_messages = 14;

  explicit pdu_generator(uint32_t seed, pdu_content content_ = pdu_content::shared_grammar) :
    random(seed), content(content_)
  {
  }

  /// Number of different messages \ref next cycles through.
  std::size_t nof_kinds() const { return additions() ? nof_messages : 12; }

  /// A PDU that holds message \p kind modulo \ref nof_kinds, in the order of \ref e3ap_message.
  e3ap_pdu next(std::size_t kind)
  {
    e3ap_pdu pdu;
    pdu.id = message_id();
    if (coin()) {
      pdu.timestamp_ns = static_cast<int64_t>(range(1, 0x7FFFFFFFFFFFFFFFULL));
    }
    switch (kind % nof_kinds()) {
      case 0:
        pdu.message = setup_request();
        break;
      case 1:
        pdu.message = setup_response();
        break;
      case 2:
        pdu.message = subscription_request();
        break;
      case 3:
        pdu.message = e3ap_subscription_delete{id(), id()};
        break;
      case 4:
        pdu.message = subscription_response();
        break;
      case 5:
        pdu.message = indication();
        break;
      case 6:
        pdu.message = control_action();
        break;
      case 7: {
        e3ap_dapp_report report;
        report.dapp_identifier         = id();
        report.ran_function_identifier = id();
        report.report_data             = payload();
        report.sequence_identifier     = message_id();
        pdu.message                    = report;
        break;
      }
      case 8: {
        e3ap_xapp_control_action xapp;
        xapp.dapp_identifier         = id();
        xapp.ran_function_identifier = id();
        xapp.xapp_control_data       = payload();
        xapp.sequence_identifier     = message_id();
        xapp.request_ack             = coin();
        pdu.message                  = xapp;
        break;
      }
      case 9:
        pdu.message = e3ap_release_message{id()};
        break;
      case 10: {
        e3ap_message_ack ack;
        ack.request_id    = message_id();
        ack.response_code = code();
        ack.cause         = cause();
        ack.detail        = text(0, 512);
        pdu.message       = ack;
        break;
      }
      case 11:
        pdu.message = control_response();
        break;
      case 12:
        pdu.message = subscription_modification();
        break;
      default:
        pdu.message = service_update();
        break;
    }
    return pdu;
  }

private:
  bool additions() const { return content == pdu_content::shared_grammar; }
  /// True for about half of the additions of a PDU that may carry them.
  bool     addition() { return additions() && coin(); }
  uint64_t range(uint64_t low, uint64_t high)
  {
    // Bias toward the edges, where the encoded length of a number changes.
    switch (random() % 4) {
      case 0:
        return low;
      case 1:
        return high;
      default:
        return std::uniform_int_distribution<uint64_t>(low, high)(random);
    }
  }
  bool               coin() { return random() % 2 == 0; }
  uint16_t           u16() { return static_cast<uint16_t>(range(0, 65535)); }
  uint64_t           u64() { return range(0, ~uint64_t{0}); }
  uint16_t           id() { return static_cast<uint16_t>(range(1, 65535)); }
  uint32_t           message_id() { return static_cast<uint32_t>(range(1, 0xFFFFFFFFULL)); }
  e3ap_response_code code() { return coin() ? e3ap_response_code::positive : e3ap_response_code::negative; }
  std::optional<e3ap_cause> cause()
  {
    if (coin()) {
      return std::nullopt;
    }
    // targetTimeMissed is an addition of the shared grammar.
    const auto last = additions() ? e3ap_last_cause : e3ap_cause::shutting_down;
    return static_cast<e3ap_cause>(range(0, static_cast<uint64_t>(last)));
  }
  std::string text(std::size_t minimum, std::size_t maximum)
  {
    static const std::string pieces[] = {"a", "Z", "0", "-", ".", "é", "✓", "𝄞"};
    std::string              result;
    const std::size_t        target = range(minimum, maximum);
    while (result.size() < target) {
      const auto& piece = pieces[random() % 8];
      if (result.size() + piece.size() > maximum) {
        break;
      }
      result += piece;
    }
    while (result.size() < minimum) {
      result += "x";
    }
    return result;
  }
  std::vector<uint8_t> bytes(std::size_t minimum, std::size_t maximum)
  {
    std::vector<uint8_t> result(static_cast<std::size_t>(range(minimum, maximum)));
    for (auto& byte : result) {
      byte = static_cast<uint8_t>(random());
    }
    return result;
  }
  std::vector<uint8_t>  payload() { return bytes(1, 4096); }
  std::vector<uint16_t> ids(std::size_t maximum)
  {
    std::vector<uint16_t> result(static_cast<std::size_t>(range(0, maximum)));
    for (auto& value : result) {
      value = id();
    }
    return result;
  }
  management::identifier instance()
  {
    management::identifier result;
    for (auto& byte : result.bytes) {
      byte = static_cast<uint8_t>(random());
    }
    return result;
  }
  e3ap_capabilities capabilities()
  {
    // Any bit may be set: a peer ignores the ones it does not know.
    switch (random() % 4) {
      case 0:
        return e3ap_capabilities{};
      case 1:
        return e3ap_capabilities(u64());
      default:
        return e3ap_capabilities(random() % 64);
    }
  }
  std::optional<std::chrono::microseconds> periodicity()
  {
    if (coin()) {
      return std::nullopt;
    }
    return std::chrono::microseconds(range(0, 60'000'000));
  }
  std::vector<uint32_t> oid()
  {
    std::vector<uint32_t> arcs;
    arcs.push_back(static_cast<uint32_t>(range(0, 2)));
    arcs.push_back(static_cast<uint32_t>(arcs[0] < 2 ? range(0, 39) : range(0, 0xFFFFFFFFULL - 80)));
    for (std::size_t index = 0, count = range(0, 30); index != count; ++index) {
      arcs.push_back(static_cast<uint32_t>(range(0, 0xFFFFFFFFULL)));
    }
    return arcs;
  }
  e3ap_radio_time radio_time()
  {
    e3ap_radio_time time;
    time.frame           = static_cast<uint16_t>(range(0, 1023));
    time.slots_per_frame = static_cast<uint16_t>(range(1, 640));
    time.slot            = static_cast<uint16_t>(range(0, time.slots_per_frame - 1U));
    if (coin()) {
      time.hyper_frame = static_cast<uint16_t>(range(0, 1023));
    }
    if (coin()) {
      time.utc_ns = u64();
    }
    if (coin()) {
      time.cell = u16();
    }
    return time;
  }
  e3ap_time_target time_target()
  {
    switch (random() % 3) {
      case 0:
        return e3ap_next_slot{};
      case 1:
        return radio_time();
      default:
        return e3ap_relative_slots{static_cast<uint16_t>(range(1, 20480))};
    }
  }
  e3ap_time_alignment time_alignment()
  {
    e3ap_time_alignment alignment;
    alignment.every_n_slots = static_cast<uint16_t>(range(1, 10240));
    alignment.phase         = static_cast<uint16_t>(range(0, alignment.every_n_slots - 1U));
    if (coin()) {
      alignment.cell = u16();
    }
    return alignment;
  }
  /// The parameters a subscription request and a subscription modification share.
  template <typename Message>
  void subscription_parameters(Message& message)
  {
    if (addition()) {
      message.subscription_data = bytes(1, 200);
    }
    if (addition()) {
      message.delivery_mode = coin() ? e3ap_delivery_mode::in_band : e3ap_delivery_mode::by_reference;
    }
    if (addition()) {
      message.minimum_by_reference_bytes = static_cast<uint32_t>(range(0, e3ap_maximum_payload_bytes));
    }
    if (addition()) {
      message.time_alignment = time_alignment();
    }
  }
  /// Fragment fields of an indication, a control or a control response.
  template <typename Message>
  void fragments(Message& message)
  {
    if (!addition()) {
      return;
    }
    message.fragment_count = static_cast<uint32_t>(range(1, 65536));
    message.fragment_index = static_cast<uint16_t>(range(0, message.fragment_count - 1));
    if (message.fragment_count != 1 && coin()) {
      // The size of the whole is stated only next to a fragment count.
      message.payload_bytes = static_cast<uint32_t>(range(1, e3ap_maximum_payload_bytes));
    }
  }

  e3ap_setup_request setup_request()
  {
    e3ap_setup_request setup;
    setup.e3ap_protocol_version = text(1, 32);
    setup.dapp_name             = text(1, 64);
    setup.dapp_version          = text(1, 32);
    setup.vendor                = text(1, 64);
    if (addition()) {
      setup.capabilities = capabilities();
    }
    if (addition()) {
      setup.dapp_instance = instance();
    }
    return setup;
  }

  e3ap_ran_function_definition ran_function()
  {
    e3ap_ran_function_definition function;
    function.ran_function_identifier = id();
    function.telemetry_identifiers   = ids(20);
    function.control_identifiers     = ids(5);
    function.ran_function_data       = bytes(1, 300);
    if (addition()) {
      function.ran_function_name = text(1, 64);
    }
    if (addition()) {
      function.ran_function_version = text(1, 32);
    }
    if (addition()) {
      function.ran_function_oid = oid();
    }
    return function;
  }

  e3ap_setup_response setup_response()
  {
    e3ap_setup_response response;
    response.request_id     = message_id();
    response.response_code  = code();
    response.ran_identifier = text(1, 64);
    if (coin()) {
      response.e3ap_protocol_version = text(1, 32);
    }
    if (coin()) {
      response.dapp_identifier = id();
    }
    for (std::size_t index = 0, count = range(0, 4); index != count; ++index) {
      response.ran_functions.push_back(ran_function());
    }
    response.ran_functions_present = !response.ran_functions.empty();
    response.cause                 = cause();
    response.detail                = text(0, 64);
    if (addition()) {
      response.capabilities = capabilities();
    }
    if (addition()) {
      response.ran_instance = instance();
    }
    if (addition()) {
      response.maximum_payload_bytes = static_cast<uint32_t>(range(1, e3ap_maximum_payload_bytes));
    }
    if (addition()) {
      response.maximum_fragment_bytes = static_cast<uint32_t>(range(1, e3ap_maximum_fragment_bytes));
    }
    if (addition()) {
      response.data_channel = e3ap_data_channel{text(1, 512), instance()};
    }
    return response;
  }

  e3ap_subscription_request subscription_request()
  {
    e3ap_subscription_request request;
    request.dapp_identifier         = id();
    request.ran_function_identifier = id();
    request.telemetry_identifiers   = ids(30);
    request.control_identifiers     = ids(3);
    if (coin()) {
      request.subscription_time_s = static_cast<uint32_t>(range(0, 86400));
    }
    request.periodicity = periodicity();
    subscription_parameters(request);
    return request;
  }

  e3ap_subscription_modification subscription_modification()
  {
    e3ap_subscription_modification modification;
    modification.dapp_identifier = id();
    modification.subscription_id = id();
    if (coin()) {
      modification.subscription_time_s = static_cast<uint32_t>(range(0, 86400));
    }
    modification.periodicity = periodicity();
    subscription_parameters(modification);
    return modification;
  }

  e3ap_service_update service_update()
  {
    e3ap_service_update update;
    update.dapp_identifier = id();
    for (std::size_t index = 0, count = range(0, 3); index != count; ++index) {
      update.ran_functions.push_back(ran_function());
    }
    update.removed_ran_functions = ids(64);
    return update;
  }

  e3ap_shared_region shared_region()
  {
    e3ap_shared_region region;
    region.memory_domain  = static_cast<e3ap_memory_domain>(range(0, static_cast<uint64_t>(e3ap_memory_domain::shared_fd)));
    region.region_name    = text(1, 64);
    region.region_bytes   = u64();
    region.header_bytes   = u16();
    region.row_bytes      = range(1, ~uint64_t{0});
    region.nof_rows       = id();
    region.layout_version = u16();
    return region;
  }

  e3ap_subscription_response subscription_response()
  {
    e3ap_subscription_response response;
    response.request_id      = message_id();
    response.dapp_identifier = id();
    response.response_code   = code();
    if (coin()) {
      response.subscription_id = id();
    }
    if (coin()) {
      response.telemetry_identifiers = ids(10);
    }
    if (coin()) {
      response.control_identifiers = ids(3);
    }
    response.cause  = cause();
    response.detail = text(0, 100);
    if (coin()) {
      response.ran_function_identifier = id();
    }
    response.periodicity = periodicity();
    if (addition()) {
      response.shared_region = shared_region();
    }
    return response;
  }

  e3ap_tensor_descriptor tensor()
  {
    e3ap_tensor_descriptor descriptor;
    descriptor.memory_domain =
        static_cast<e3ap_memory_domain>(range(0, static_cast<uint64_t>(e3ap_memory_domain::shared_fd)));
    if (coin()) {
      descriptor.location = e3ap_posix_shared_location{text(1, 64), u16(), u64()};
    } else {
      e3ap_accelerator_ipc_location ipc;
      ipc.device_ordinal = u16();
      ipc.allocation_id  = u64();
      for (auto& byte : ipc.memory_handle) {
        byte = static_cast<uint8_t>(random());
      }
      if (coin()) {
        ipc.ready_event_handle.emplace();
        (*ipc.ready_event_handle)[5] = static_cast<uint8_t>(random());
      }
      ipc.byte_offset     = u64();
      descriptor.location = ipc;
    }
    descriptor.byte_length = u64();
    descriptor.generation  = u64();
    if (coin()) {
      descriptor.element_type =
          static_cast<e3ap_element_type>(range(0, static_cast<uint64_t>(e3ap_element_type::complex_fp32)));
    }
    for (std::size_t index = 0, rank = range(0, 8); index != rank; ++index) {
      descriptor.dimensions.push_back(static_cast<uint32_t>(range(0, 0xFFFFFFFFULL)));
    }
    for (std::size_t index = 0, rank = range(0, 8); index != rank; ++index) {
      descriptor.byte_strides.push_back(u64());
    }
    if (coin()) {
      descriptor.layout_id = u16();
    }
    if (coin()) {
      descriptor.lease_expiry_ns = u64();
    }
    return descriptor;
  }

  e3ap_indication_message indication()
  {
    e3ap_indication_message indication;
    indication.dapp_identifier         = id();
    indication.ran_function_identifier = id();
    indication.protocol_data           = payload();
    if (addition()) {
      indication.subscription_id = id();
    }
    if (addition()) {
      indication.telemetry_identifier = id();
    }
    if (addition()) {
      indication.sequence = u64();
    }
    fragments(indication);
    if (addition()) {
      indication.by_reference = tensor();
    }
    if (addition()) {
      indication.radio_time = radio_time();
    }
    return indication;
  }

  e3ap_dapp_control_action control_action()
  {
    e3ap_dapp_control_action control;
    control.dapp_identifier         = id();
    control.ran_function_identifier = id();
    control.control_identifier      = id();
    control.action_data             = payload();
    if (coin()) {
      control.sequence_identifier = message_id();
    }
    control.request_ack = coin();
    fragments(control);
    if (addition()) {
      control.target_time = time_target();
    }
    if (addition()) {
      control.validity_slots = static_cast<uint32_t>(range(0, 1048575));
    }
    return control;
  }

  e3ap_control_response control_response()
  {
    e3ap_control_response response;
    response.request_id              = message_id();
    response.dapp_identifier         = id();
    response.ran_function_identifier = id();
    response.control_identifier      = id();
    response.response_code           = code();
    response.cause                   = cause();
    response.detail                  = text(0, 100);
    response.control_outcome         = coin() ? payload() : std::vector<uint8_t>{};
    fragments(response);
    if (addition()) {
      response.applied_time = radio_time();
    }
    return response;
  }

  std::mt19937_64 random;
  pdu_content     content;
};

} // namespace ocudu::dapp::e3::testing
