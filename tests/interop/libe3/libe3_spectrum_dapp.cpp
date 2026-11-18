// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
// A dApp built on upstream libe3 (dApp role) that runs the session of a dApp of the Spectrum service
// model of the OpenAirInterface dApp framework (E3 RAN function 1) against a running OCUDU E3AP
// agent: setup, a subscription to the five telemetry and the two control identifiers of the service
// model, sensing and cell configuration indications, a PRB block control that asks for its answer
// and an optional second one, subscription delete and release. It links libe3 only. The octets of
// the service model pass through it untouched: the test driver writes the controls and reads the
// indications with the grammar of the specification (python/tests/test_spectrum_sm.py).
//
//   libe3_spectrum_dapp --port <e3ap port> [--indications <n>] [--control-hex <Spectrum-DAppControlData>]
//                       [--clear-hex <Spectrum-DAppControlData>] [--timeout-ms <ms>]

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <libe3/libe3.hpp>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace libe3;

namespace {

constexpr uint32_t spectrum_function = 1;

std::vector<uint8_t> bytes_of_hex(const std::string& hex)
{
  std::vector<uint8_t> bytes;
  for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
    bytes.push_back(static_cast<uint8_t>(std::stoul(hex.substr(index, 2), nullptr, 16)));
  }
  return bytes;
}

template <typename Bytes>
std::string hex_of(const Bytes& bytes)
{
  static const char digits[] = "0123456789abcdef";
  std::string       text;
  for (const auto byte : bytes) {
    text += digits[static_cast<uint8_t>(byte) >> 4];
    text += digits[static_cast<uint8_t>(byte) & 0x0f];
  }
  return text;
}

std::string json_list(const std::vector<uint32_t>& values)
{
  std::string text = "[";
  for (std::size_t index = 0; index != values.size(); ++index) {
    text += (index ? "," : "") + std::to_string(values[index]);
  }
  return text + "]";
}

struct session_log {
  std::mutex                               mutex;
  std::condition_variable                  changed;
  bool                                     served{false};
  std::vector<uint32_t>                    telemetry_ids;
  std::vector<uint32_t>                    control_ids;
  std::string                              function_data;
  std::map<uint32_t, SubscriptionResponse> subscription_responses;
  std::vector<std::string>                 indications;
  std::map<uint32_t, ControlResponse>      control_responses;
  unsigned                                 message_acks{0};

  template <typename Predicate>
  bool wait(Predicate&& ready, std::chrono::milliseconds limit)
  {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, limit, [&] { return ready(); });
  }
};

const char* code_text(const std::map<uint32_t, ControlResponse>& responses, uint32_t id)
{
  const auto found = responses.find(id);
  if (found == responses.end()) {
    return "missing";
  }
  return found->second.response_code == ResponseCode::POSITIVE ? "positive" : "negative";
}

} // namespace

int main(int argc, char** argv)
{
  uint16_t             port        = 0;
  unsigned             indications = 4;
  unsigned             timeout_ms  = 15000;
  std::string          encoding    = "asn1";
  std::vector<uint8_t> control;
  std::vector<uint8_t> clear;
  for (int index = 1; index + 1 < argc; index += 2) {
    const std::string option = argv[index];
    const std::string value  = argv[index + 1];
    if (option == "--port") {
      port = static_cast<uint16_t>(std::stoul(value));
    } else if (option == "--indications") {
      indications = static_cast<unsigned>(std::stoul(value));
    } else if (option == "--timeout-ms") {
      timeout_ms = static_cast<unsigned>(std::stoul(value));
    } else if (option == "--encoding") {
      encoding = value;
    } else if (option == "--control-hex") {
      control = bytes_of_hex(value);
    } else if (option == "--clear-hex") {
      clear = bytes_of_hex(value);
    } else {
      std::fprintf(stderr, "unknown option %s\n", option.c_str());
      return 2;
    }
  }
  if (port == 0 || (encoding != "asn1" && encoding != "protobuf")) {
    std::fprintf(stderr,
                 "usage: libe3_spectrum_dapp --port <port> [--encoding asn1|protobuf] [--indications n] "
                 "[--control-hex hex] [--clear-hex hex] [--timeout-ms ms]\n");
    return 2;
  }
#if !LIBE3_HAS_PROTOBUF
  if (encoding == "protobuf") {
    std::cout << "{\"skipped\": true, \"ok\": true}\n";
    return 0;
  }
#endif
  const auto limit = std::chrono::milliseconds(timeout_ms);

  E3Config config;
  config.role            = E3Role::DAPP;
  config.encoding        = encoding == "protobuf" ? EncodingFormat::PROTOBUF : EncodingFormat::ASN1;
  config.link_layer      = E3LinkLayer::POSIX;
  config.transport_layer = E3TransportLayer::SCTP;
  config.setup_endpoint  = "sctp://127.0.0.1";
  config.setup_port      = port;
  config.dapp_name       = "libe3-spectrum-dapp";
  config.dapp_version    = LIBE3_VERSION_STRING;
  config.vendor          = "DeepSig";
  config.log_level       = 1;

  session_log log;
  E3Agent     dapp(config);
  dapp.set_setup_response_handler([&](const SetupResponse& response) {
    std::lock_guard<std::mutex> lock(log.mutex);
    for (const auto& function : response.ran_function_list) {
      if (function.ran_function_identifier == spectrum_function) {
        log.served        = true;
        log.telemetry_ids = function.telemetry_identifier_list;
        log.control_ids   = function.control_identifier_list;
        log.function_data = hex_of(function.ran_function_data);
      }
    }
    log.changed.notify_all();
  });
  dapp.set_subscription_response_handler([&](const SubscriptionResponse& response) {
    std::lock_guard<std::mutex> lock(log.mutex);
    log.subscription_responses[response.request_id] = response;
    log.changed.notify_all();
  });
  dapp.set_indication_handler([&](const IndicationMessage& message) {
    std::lock_guard<std::mutex> lock(log.mutex);
    log.indications.push_back(hex_of(message.protocol_data));
    log.changed.notify_all();
  });
  dapp.set_message_ack_handler([&](const MessageAck&) {
    std::lock_guard<std::mutex> lock(log.mutex);
    ++log.message_acks;
    log.changed.notify_all();
  });
  dapp.set_control_response_handler([&](const ControlResponse& response) {
    std::lock_guard<std::mutex> lock(log.mutex);
    log.control_responses[response.request_id] = response;
    log.changed.notify_all();
  });

  if (dapp.start() != ErrorCode::SUCCESS) {
    std::cout << "{\"error\": \"start failed\", \"ok\": false}\n";
    return 1;
  }
  bool ok = dapp.wait_for_setup(limit) == ErrorCode::SUCCESS && dapp.dapp_id().has_value() && log.served;

  // The subscription names every identifier that the service model registers.
  uint32_t subscribe_id = 0;
  if (ok) {
    ok = dapp.subscribe(spectrum_function, {1, 2, 3, 4, 5}, {1, 2}, std::nullopt, std::nullopt, &subscribe_id) ==
             ErrorCode::SUCCESS &&
         log.wait([&] { return log.subscription_responses.count(subscribe_id) != 0; }, limit) &&
         log.subscription_responses[subscribe_id].response_code == ResponseCode::POSITIVE;
  }
  ok = ok && log.wait([&] { return log.indications.size() >= indications; }, limit);

  const auto answered   = [&](uint32_t id) { return log.control_responses.count(id) != 0; };
  uint32_t   control_id = 0;
  if (ok && !control.empty()) {
    ok = dapp.send_control(spectrum_function, 1, control, 0, &control_id, true) == ErrorCode::SUCCESS &&
         log.wait([&] { return answered(control_id); }, limit);
  }
  uint32_t clear_id = 0;
  if (ok && !clear.empty()) {
    ok = dapp.send_control(spectrum_function, 1, clear, 0, &clear_id, true) == ErrorCode::SUCCESS &&
         log.wait([&] { return answered(clear_id); }, limit);
  }
  if (ok) {
    ok                  = dapp.unsubscribe(spectrum_function) == ErrorCode::SUCCESS;
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (ok && !dapp.subscribed_ran_functions().empty() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ok = ok && dapp.subscribed_ran_functions().empty() && dapp.release() == ErrorCode::SUCCESS;
  }
  std::lock_guard<std::mutex> lock(log.mutex);
  std::string                 outcome;
  if (const auto found = log.control_responses.find(control_id); found != log.control_responses.end()) {
    outcome = hex_of(found->second.control_outcome.value_or(std::vector<uint8_t>{}));
  }
  std::cout << "{\"libe3_version\": \"" << LIBE3_VERSION_STRING << "\", \"encoding\": \"" << encoding
            << "\", \"ran_function_data\": {\"telemetry\": " << json_list(log.telemetry_ids)
            << ", \"controls\": " << json_list(log.control_ids) << ", \"hex\": \"" << log.function_data << "\"}"
            << ", \"indications\": [";
  for (std::size_t index = 0; index != log.indications.size(); ++index) {
    std::cout << (index ? "," : "") << "\"" << log.indications[index] << "\"";
  }
  std::cout << "], \"control_response\": \""
            << (control.empty() ? "skipped" : code_text(log.control_responses, control_id))
            << "\", \"control_outcome_hex\": \"" << outcome << "\", \"clear_response\": \""
            << (clear.empty() ? "skipped" : code_text(log.control_responses, clear_id))
            << "\", \"message_acks\": " << log.message_acks << ", \"ok\": " << (ok ? "true" : "false") << "}\n";
  return ok ? 0 : 1;
}
