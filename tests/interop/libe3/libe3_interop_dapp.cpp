// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
// A dApp built on upstream libe3 (dApp role) that attaches to a running OCUDU E3AP agent and drives
// one complete E3AP session over libe3's own link layers (its POSIX link over SCTP, or its ZeroMQ
// link): setup, a subscription and its repeat, indications, a refused subscription, controls that ask
// for an answer and controls that do not, a refused control, a report, an xApp control and its
// answer, subscription delete, and either a release or waiting for the RAN's release. It links libe3
// only, so it is the same binary a third party would build, and it prints one JSON object with what
// happened so a test driver can assert on it.
//
//   libe3_interop_dapp --port <e3ap port> [--telemetry <id>] [--indications <n>]
//                      [--control-hex <APER ManagementRequest>] [--timeout-ms <ms>] ...

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <libe3/libe3.hpp>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace libe3;
using namespace std::chrono_literals;

namespace {

struct options {
  /// sctp (libe3's POSIX link over SCTP) | zmq-ipc | zmq-tcp (libe3's ZeroMQ link).
  std::string          transport{"sctp"};
  /// asn1 (libe3 EncodingFormat::ASN1, APER) | protobuf (EncodingFormat::PROTOBUF).
  std::string          encoding{"asn1"};
  uint16_t             port{0};
  /// zmq-ipc: directory holding the setup/dapp_socket/e3_socket endpoints; zmq-tcp: base port
  /// (setup = base, RAN publisher = base + 1, RAN subscriber = base + 9, as libe3's 9990/9991/9999).
  std::string          ipc_dir;
  uint32_t             report_sequence{4242};
  bool                 reissue{false};
  uint32_t             telemetry{2};
  unsigned             indications{3};
  unsigned             timeout_ms{10000};
  unsigned             expect_xapp{0};  // xApp control actions to wait for after the report
  /// Requested interval between indications in microseconds; 0 leaves it to the RAN.
  uint32_t periodicity_us{0};
  /// Instead of releasing, wait for the RAN to end the session and report how it did.
  bool                 await_ran_release{false};
  std::vector<uint8_t> control;
};

std::vector<uint8_t> bytes_of_hex(const std::string& hex)
{
  std::vector<uint8_t> bytes;
  for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
    bytes.push_back(static_cast<uint8_t>(std::stoul(hex.substr(index, 2), nullptr, 16)));
  }
  return bytes;
}

options parse(int argc, char** argv)
{
  options result;
  for (int index = 1; index + 1 < argc; index += 2) {
    const std::string option = argv[index];
    const std::string value  = argv[index + 1];
    if (option == "--transport") {
      result.transport = value;
    } else if (option == "--encoding") {
      result.encoding = value;
    } else if (option == "--ipc-dir") {
      result.ipc_dir = value;
    } else if (option == "--report-sequence") {
      result.report_sequence = static_cast<uint32_t>(std::stoul(value));
    } else if (option == "--reissue") {
      result.reissue = value != "0";
    } else if (option == "--port") {
      result.port = static_cast<uint16_t>(std::stoul(value));
    } else if (option == "--telemetry") {
      result.telemetry = static_cast<uint32_t>(std::stoul(value));
    } else if (option == "--indications") {
      result.indications = static_cast<unsigned>(std::stoul(value));
    } else if (option == "--timeout-ms") {
      result.timeout_ms = static_cast<unsigned>(std::stoul(value));
    } else if (option == "--control-hex") {
      result.control = bytes_of_hex(value);
    } else if (option == "--periodicity-us") {
      result.periodicity_us = static_cast<uint32_t>(std::stoul(value));
    } else if (option == "--await-ran-release") {
      result.await_ran_release = value != "0";
    } else if (option == "--expect-xapp") {
      result.expect_xapp = static_cast<unsigned>(std::stoul(value));
    } else {
      std::fprintf(stderr, "unknown option %s\n", option.c_str());
      std::exit(2);
    }
  }
  const bool ipc = result.transport == "zmq-ipc";
  if ((result.transport != "sctp" && result.transport != "zmq-tcp" && !ipc) || (ipc && result.ipc_dir.empty()) ||
      (!ipc && result.port == 0) || (result.encoding != "asn1" && result.encoding != "protobuf")) {
    std::fprintf(stderr,
                 "usage: libe3_interop_dapp [--transport sctp|zmq-tcp|zmq-ipc] [--encoding asn1|protobuf] (--port <port> | --ipc-dir <dir>) "
                 "[--telemetry id] [--indications n] [--control-hex hex] [--expect-xapp n] [--reissue 0|1] "
                 "[--report-sequence n] [--periodicity-us n] [--await-ran-release 0|1] [--timeout-ms ms]\n");
    std::exit(2);
  }
  return result;
}

struct session_log {
  std::mutex                               mutex;
  std::condition_variable                  changed;
  bool                                     setup_positive{false};
  uint32_t                                 dapp_id{0};
  std::string                              ran_identifier;
  std::vector<uint32_t>                    ran_functions;
  std::vector<uint32_t>                    telemetry_ids;
  std::vector<uint32_t>                    control_ids;
  std::map<uint32_t, SubscriptionResponse> subscription_responses;
  std::vector<std::size_t>                 indication_bytes;
  /// E3-ControlResponse by the id of the control it answers.
  std::map<uint32_t, ControlResponse> control_responses;
  /// E3-MessageAck is deprecated; the RAN sends one only to refuse a message without a response.
  unsigned                       message_acks{0};
  std::vector<XAppControlAction> xapp_controls;
  uint32_t                       reissue_id{0};
  bool                           disconnected{false};
  DisconnectReason               disconnect_reason{DisconnectReason::CONNECTION_LOST};

  template <typename Predicate>
  bool wait(Predicate&& ready, std::chrono::milliseconds limit)
  {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, limit, [&] { return ready(); });
  }
};

std::string json_list(const std::vector<uint32_t>& values)
{
  std::string text = "[";
  for (std::size_t index = 0; index != values.size(); ++index) {
    text += (index ? "," : "") + std::to_string(values[index]);
  }
  return text + "]";
}

std::string json_sizes(const std::vector<std::size_t>& values)
{
  std::string text = "[";
  for (std::size_t index = 0; index != values.size(); ++index) {
    text += (index ? "," : "") + std::to_string(values[index]);
  }
  return text + "]";
}

std::string hex_of(const std::vector<uint8_t>& bytes)
{
  static const char digits[] = "0123456789abcdef";
  std::string       text;
  for (uint8_t byte : bytes) {
    text += digits[byte >> 4];
    text += digits[byte & 0x0f];
  }
  return text;
}

std::string json_text(const std::string& text)
{
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
    }
    out += (static_cast<unsigned char>(c) < 0x20) ? ' ' : c;
  }
  return out + "\"";
}

/// "positive", "negative" or "missing" for the answer to control \p id.
const char* code_text(const std::map<uint32_t, ControlResponse>& responses, uint32_t id)
{
  auto found = responses.find(id);
  if (found == responses.end()) {
    return "missing";
  }
  return found->second.response_code == ResponseCode::POSITIVE ? "positive" : "negative";
}

} // namespace

int main(int argc, char** argv)
{
  const options opts  = parse(argc, argv);
  const auto    limit = std::chrono::milliseconds(opts.timeout_ms);

  E3Config config;
  config.role     = E3Role::DAPP;
  config.encoding = opts.encoding == "protobuf" ? EncodingFormat::PROTOBUF : EncodingFormat::ASN1;
  if (opts.transport == "sctp") {
    // libe3's own POSIX link: one SCTP association for the dApp, one PDU per message.
    config.link_layer      = E3LinkLayer::POSIX;
    config.transport_layer = E3TransportLayer::SCTP;
    config.setup_endpoint  = "sctp://127.0.0.1";
    config.setup_port      = opts.port;
  } else {
#if LIBE3_HAS_ZMQ
    // libe3's ZeroMQ link: the RAN binds REP (setup), PUB (publisher) and SUB
    // (subscriber); this dApp connects REQ, SUB and PUB to them.
    config.link_layer = E3LinkLayer::ZMQ;
    if (opts.transport == "zmq-ipc") {
      config.transport_layer     = E3TransportLayer::IPC;
      config.setup_endpoint      = "ipc://" + opts.ipc_dir + "/setup";
      config.subscriber_endpoint = "ipc://" + opts.ipc_dir + "/dapp_socket";
      config.publisher_endpoint  = "ipc://" + opts.ipc_dir + "/e3_socket";
    } else {
      config.transport_layer = E3TransportLayer::TCP;
      config.setup_port      = opts.port;
      config.publisher_port  = static_cast<uint16_t>(opts.port + 1);
      config.subscriber_port = static_cast<uint16_t>(opts.port + 9);
    }
#else
    std::cout << "{\"error\": \"libe3 built without ZMQ\"}\n";
    return 2;
#endif
  }
#ifdef OCUDU_LIBE3_SHARED_GRAMMAR
  // libe3 with the proposed shared-grammar series: the dApp states what it implements, and the RAN
  // may then send it payloads above 32 KiB in fragments, which libe3 hands to the handler whole.
  config.capabilities = capability_bit(Capability::FRAGMENTATION);
#endif
  config.dapp_name       = "libe3-interop-dapp";
  config.dapp_version    = LIBE3_VERSION_STRING;
  config.vendor          = "DeepSig";
  config.log_level       = 1;

  session_log log;
  E3Agent     dapp(config);
  dapp.set_setup_response_handler([&](const SetupResponse& response) {
    std::lock_guard<std::mutex> lock(log.mutex);
    log.setup_positive = response.response_code == ResponseCode::POSITIVE;
    log.dapp_id        = response.dapp_identifier.value_or(0);
    log.ran_identifier = response.ran_identifier;
    for (const auto& function : response.ran_function_list) {
      log.ran_functions.push_back(function.ran_function_identifier);
      if (function.ran_function_identifier == 10) {
        log.telemetry_ids = function.telemetry_identifier_list;
      }
      if (function.ran_function_identifier == 11) {
        log.control_ids = function.control_identifier_list;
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
    log.indication_bytes.push_back(message.protocol_data.size());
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
  dapp.set_disconnect_handler([&](DisconnectReason reason) {
    std::lock_guard<std::mutex> lock(log.mutex);
    log.disconnected      = true;
    log.disconnect_reason = reason;
    log.changed.notify_all();
  });
  dapp.set_xapp_control_handler([&](const XAppControlAction& action) {
    std::lock_guard<std::mutex> lock(log.mutex);
    log.xapp_controls.push_back(action);
    log.changed.notify_all();
  });

  bool ok = true;
  if (dapp.start() != ErrorCode::SUCCESS) {
    std::cout << "{\"error\": \"start failed\"}\n";
    return 1;
  }
  const bool setup = dapp.wait_for_setup(limit) == ErrorCode::SUCCESS;
  ok               = ok && setup && dapp.dapp_id().has_value();
  // Read while the session is up: libe3 forgets what was granted when the session ends.
  long long granted_capabilities = -1; // -1: this libe3 has no capabilities
#ifdef OCUDU_LIBE3_SHARED_GRAMMAR
  granted_capabilities = static_cast<long long>(dapp.granted_capabilities());
#endif
  if (setup) {
    // Announced as soon as it is known so the driver can address this dApp (xApp control) while the
    // session is still open; the summary at the end is the last JSON object printed.
    std::lock_guard<std::mutex> lock(log.mutex);
    std::cout << "{\"event\": \"setup\", \"dapp_id\": " << log.dapp_id << "}" << std::endl;
  }

  const std::optional<uint32_t> periodicity =
      opts.periodicity_us != 0 ? std::optional<uint32_t>(opts.periodicity_us) : std::nullopt;
  const auto answered = [&](uint32_t id) { return log.control_responses.count(id) != 0; };

  uint32_t subscribe_id = 0;
  bool     subscribed   = false;
  if (ok) {
    ok = dapp.subscribe(10, {opts.telemetry}, {}, std::nullopt, periodicity, &subscribe_id) == ErrorCode::SUCCESS;
    subscribed = ok && log.wait([&] { return log.subscription_responses.count(subscribe_id) != 0; }, limit) &&
                 log.subscription_responses[subscribe_id].response_code == ResponseCode::POSITIVE;
    ok = ok && subscribed;
  }
  const bool got_indications = ok && log.wait([&] { return log.indication_bytes.size() >= opts.indications; }, limit);
  ok                         = ok && got_indications;

  // A subscription to a telemetry the function does not have is refused, and the refusal says why.
  uint32_t refused_id = 0;
  bool     refused    = false;
  if (ok) {
    ok = dapp.subscribe(10, {65000}, {}, std::nullopt, std::nullopt, &refused_id) == ErrorCode::SUCCESS;
    refused = ok && log.wait([&] { return log.subscription_responses.count(refused_id) != 0; }, limit) &&
              log.subscription_responses[refused_id].response_code == ResponseCode::NEGATIVE;
    ok = ok && refused;
  }

  // A control that asks is answered once, with the service model's outcome.
  uint32_t control_id = 0;
  if (ok && !opts.control.empty()) {
    ok = dapp.send_control(11, 1, opts.control, 0, &control_id, true) == ErrorCode::SUCCESS &&
         log.wait([&] { return answered(control_id); }, limit);
  }
  // The same control without asking is applied and not answered.
  uint32_t quiet_id       = 0;
  bool     quiet_answered = false;
  if (ok && !opts.control.empty()) {
    ok             = dapp.send_control(11, 1, opts.control, 0, &quiet_id, false) == ErrorCode::SUCCESS;
    quiet_answered = log.wait([&] { return answered(quiet_id); }, 300ms);
  }
  // A control the RAN cannot read is refused whether or not it asked.
  uint32_t malformed_id = 0;
  if (ok && !opts.control.empty()) {
    ok = dapp.send_control(11, 1, {0xff, 0xff, 0xff, 0xff}, 0, &malformed_id, false) == ErrorCode::SUCCESS &&
         log.wait([&] { return answered(malformed_id); }, limit);
  }
  // A report is not answered.
  uint32_t report_id = 0;
  if (ok) {
    ok = dapp.send_report(10, {0x01, 0x02, 0x03}, opts.report_sequence, &report_id) == ErrorCode::SUCCESS;
  }
  const bool got_xapp = ok && log.wait([&] { return log.xapp_controls.size() >= opts.expect_xapp; }, limit);
  ok                  = ok && got_xapp;
  // Answer the first xApp control if it asked, then re-issue it as a dApp control carrying its
  // sequenceId, as a dApp relaying an xApp decision would.
  uint32_t reissue_sequence = 0;
  bool     xapp_asked       = false;
  if (ok && opts.reissue && !log.xapp_controls.empty()) {
    XAppControlAction first;
    {
      std::lock_guard<std::mutex> lock(log.mutex);
      first = log.xapp_controls.front();
    }
    xapp_asked = first.request_ack;
    if (first.request_ack) {
      ControlResult result;
      result.outcome = {0xa5, 0x5a};
      ok = dapp.send_control_response(first.message_id, first.ran_function_identifier, 1, result) == ErrorCode::SUCCESS;
    }
    reissue_sequence    = first.sequence_id;
    uint32_t reissue_id = 0;
    ok = ok &&
         dapp.send_control(11, 1, first.xapp_control_data, first.sequence_id, &reissue_id, true) == ErrorCode::SUCCESS &&
         log.wait([&] { return answered(reissue_id); }, limit);
    std::lock_guard<std::mutex> lock(log.mutex);
    log.reissue_id = reissue_id;
  }
  bool unsubscribed = false;
  if (ok && !opts.await_ran_release) {
    ok                  = dapp.unsubscribe(10) == ErrorCode::SUCCESS;
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (ok && !dapp.subscribed_ran_functions().empty() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(10ms);
    }
    unsubscribed = ok && dapp.subscribed_ran_functions().empty();
    ok           = ok && unsubscribed;
  }
  bool released = false;
  if (ok && opts.await_ran_release) {
    // The driver stops the RAN now; a RAN that ends a session says so before the link goes down.
    std::cout << "{\"event\": \"awaiting_release\"}" << std::endl;
    ok = log.wait([&] { return log.disconnected; }, limit);
  } else if (ok) {
    released = dapp.release() == ErrorCode::SUCCESS;
    ok       = ok && released;
    std::this_thread::sleep_for(100ms);
  }
  dapp.stop();

  std::lock_guard<std::mutex> lock(log.mutex);
  std::cout << "{\"libe3_version\": \"" << LIBE3_VERSION_STRING << "\"" << ", \"granted_capabilities\": " << granted_capabilities << ", \"transport\": \"" << opts.transport << "\", \"encoding\": \"" << opts.encoding
            << "\"" << ", \"setup\": " << (setup ? "true" : "false") << ", \"dapp_id\": " << log.dapp_id
            << ", \"ran_identifier\": \"" << log.ran_identifier << "\""
            << ", \"ran_functions\": " << json_list(log.ran_functions)
            << ", \"telemetry_ids\": " << json_list(log.telemetry_ids)
            << ", \"control_ids\": " << json_list(log.control_ids)
            << ", \"subscribed\": " << (subscribed ? "true" : "false");
  if (subscribed) {
    const auto& response = log.subscription_responses[subscribe_id];
    std::cout << ", \"subscription_id\": " << response.subscription_id.value_or(0);
  }
  if (subscribed) {
    const auto& response = log.subscription_responses[subscribe_id];
    // What libe3 reads of the granted subscription: the function it belongs to and the interval the
    // RAN applies, in microseconds (0 when the response states none).
    std::cout << ", \"granted_ran_function\": " << response.ran_function_identifier.value_or(0)
              << ", \"granted_periodicity_us\": " << response.periodicity.value_or(0)
              << ", \"granted_periodicity_present\": " << (response.periodicity ? "true" : "false");
  }
  std::cout << ", \"refused\": " << (refused ? "true" : "false");
  if (refused) {
    const auto& response = log.subscription_responses[refused_id];
    std::cout << ", \"refused_cause\": " << (response.cause ? static_cast<int>(*response.cause) : -1)
              << ", \"refused_detail\": " << json_text(response.detail.value_or(""));
  }
  const auto outcome_bytes = [&](uint32_t id) -> std::size_t {
    const auto found = log.control_responses.find(id);
    return found != log.control_responses.end() && found->second.control_outcome ? found->second.control_outcome->size()
                                                                                 : 0;
  };
  const auto cause_of = [&](uint32_t id) {
    const auto found = log.control_responses.find(id);
    return found != log.control_responses.end() && found->second.cause ? static_cast<int>(*found->second.cause) : -1;
  };
  const bool controls = !opts.control.empty();
  std::cout << ", \"indications\": " << log.indication_bytes.size()
            << ", \"indication_bytes\": " << json_sizes(log.indication_bytes) << ", \"control_response\": \""
            << (controls ? code_text(log.control_responses, control_id) : "skipped") << "\""
            << ", \"control_outcome_bytes\": " << outcome_bytes(control_id) << ", \"quiet_control_answered\": "
            << (quiet_answered ? "true" : "false") << ", \"malformed_control_response\": \""
            << (controls ? code_text(log.control_responses, malformed_id) : "skipped") << "\""
            << ", \"malformed_control_cause\": " << cause_of(malformed_id) << ", \"message_acks\": " << log.message_acks
            << ", \"xapp_controls\": " << log.xapp_controls.size() << ", \"xapp_control_hex\": \""
            << (log.xapp_controls.empty() ? "" : hex_of(log.xapp_controls.front().xapp_control_data)) << "\""
            << ", \"xapp_ran_function\": "
            << (log.xapp_controls.empty() ? 0U : log.xapp_controls.front().ran_function_identifier)
            << ", \"xapp_sequence\": " << (log.xapp_controls.empty() ? 0U : log.xapp_controls.front().sequence_id)
            << ", \"xapp_asked\": " << (xapp_asked ? "true" : "false") << ", \"report_sequence\": " << opts.report_sequence
            << ", \"reissue_sequence\": " << reissue_sequence << ", \"reissue_response\": \""
            << (opts.reissue ? code_text(log.control_responses, log.reissue_id) : "skipped") << "\""
            << ", \"unsubscribed\": " << (unsubscribed ? "true" : "false")
            << ", \"released\": " << (released ? "true" : "false") << ", \"disconnect\": \""
            << (!log.disconnected ? "none"
                                  : (log.disconnect_reason == DisconnectReason::RELEASED_BY_RAN ? "released_by_ran"
                                                                                                : "connection_lost"))
            << "\", \"ok\": " << (ok ? "true" : "false") << "}\n";
  return ok ? 0 : 1;
}
