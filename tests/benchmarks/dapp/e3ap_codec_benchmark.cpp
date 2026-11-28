// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Benchmark of the E3AP codecs: time and heap allocations of one encode and of one decode, and the size on
/// the wire, for the PDUs of a dApp session in APER and in Protobuf.
///
/// The PDUs are those of a peer that negotiated every capability that the agent grants: a setup, a subscription, a
/// small indication, one fragment of a large indication, and a control with its response.

#include "allocation_counter.h"
#include "e3_bench_codec.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <getopt.h>
#include <string>
#include <vector>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

/// Keeps the result of the measured calls alive.
volatile uint64_t result_sink;

struct named_pdu {
  const char* name;
  e3ap_pdu    pdu;
};

std::vector<uint8_t> pattern(std::size_t size)
{
  std::vector<uint8_t> bytes(size);
  for (std::size_t i = 0; i != size; ++i) {
    bytes[i] = static_cast<uint8_t>(i * 131 + 7);
  }
  return bytes;
}

e3ap_pdu envelope(uint32_t id, e3ap_message message)
{
  e3ap_pdu pdu;
  pdu.id           = id;
  pdu.timestamp_ns = 1795000000123456789LL;
  pdu.message      = std::move(message);
  return pdu;
}

std::vector<named_pdu> make_pdus()
{
  static constexpr uint16_t dapp_id         = 7;
  static constexpr uint16_t subscription_id = 3;
  static constexpr uint16_t telemetry_id    = 4;
  std::vector<named_pdu>    pdus;

  e3ap_setup_request setup_request;
  setup_request.dapp_name    = "codec-benchmark";
  setup_request.dapp_version = "1.0.0";
  setup_request.vendor       = "OCUDU";
  setup_request.dapp_instance.emplace();
  setup_request.dapp_instance->bytes.fill(0x5a);
  bench::request_all_capabilities(setup_request);
  pdus.push_back({"setup request", envelope(1, setup_request)});

  e3ap_setup_response setup_response;
  setup_response.request_id            = 1;
  setup_response.response_code         = e3ap_response_code::positive;
  setup_response.ran_identifier        = "ocudu-gnb";
  setup_response.e3ap_protocol_version = e3ap_version_string;
  setup_response.dapp_identifier       = dapp_id;
  setup_response.ran_functions_present = true;
  e3ap_ran_function_definition telemetry;
  telemetry.ran_function_identifier = e3ap_ran_function_telemetry;
  telemetry.telemetry_identifiers   = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  telemetry.ran_function_data       = pattern(96);
  telemetry.ran_function_name       = "E3SM-OCUDU-PHY-DATA";
  telemetry.ran_function_version    = "1.0.0";
  e3ap_ran_function_definition management;
  management.ran_function_identifier = e3ap_ran_function_management;
  management.control_identifiers     = {e3ap_management_control_request};
  management.ran_function_data       = pattern(16);
  management.ran_function_name       = "E3SM-DAPP-MGMT";
  management.ran_function_version    = "1.0.0";
  setup_response.ran_functions       = {telemetry, management};
  setup_response.ran_instance.emplace();
  setup_response.ran_instance->bytes.fill(0xa5);
  setup_response.maximum_payload_bytes  = 4U * 1024U * 1024U;
  setup_response.maximum_fragment_bytes = e3ap_maximum_fragment_bytes;
  bench::grant_all_capabilities(setup_response);
  pdus.push_back({"setup response", envelope(1, setup_response)});

  e3ap_subscription_request subscription_request;
  subscription_request.dapp_identifier         = dapp_id;
  subscription_request.ran_function_identifier = e3ap_ran_function_telemetry;
  subscription_request.telemetry_identifiers   = {telemetry_id};
  subscription_request.subscription_time_s     = 3600;
  subscription_request.subscription_data       = pattern(6);
  bench::set_interval(subscription_request, std::chrono::milliseconds(20));
  pdus.push_back({"subscription request", envelope(2, subscription_request)});

  e3ap_subscription_response subscription_response;
  subscription_response.request_id            = 2;
  subscription_response.dapp_identifier       = dapp_id;
  subscription_response.response_code         = e3ap_response_code::positive;
  subscription_response.subscription_id       = subscription_id;
  subscription_response.telemetry_identifiers = std::vector<uint16_t>{telemetry_id};
  subscription_response.control_identifiers   = std::vector<uint16_t>{};
  bench::set_granted(subscription_response, e3ap_ran_function_telemetry, std::chrono::milliseconds(20));
  pdus.push_back({"subscription response", envelope(2, subscription_response)});

  e3ap_indication_message small;
  small.dapp_identifier         = dapp_id;
  small.ran_function_identifier = e3ap_ran_function_telemetry;
  small.protocol_data           = pattern(45);
  small.subscription_id         = subscription_id;
  small.telemetry_identifier    = telemetry_id;
  small.sequence                = 123456;
  pdus.push_back({"indication, 45 bytes", envelope(1000, small)});

  e3ap_indication_message fragment = small;
  fragment.protocol_data           = pattern(e3ap_maximum_fragment_bytes);
  fragment.fragment_index          = 3;
  fragment.fragment_count          = 46;
  fragment.payload_bytes           = 1467648;
  pdus.push_back({"indication fragment, 32 KiB", envelope(1001, fragment)});

  e3ap_dapp_control_action control;
  control.dapp_identifier         = dapp_id;
  control.ran_function_identifier = e3ap_ran_function_management;
  control.control_identifier      = e3ap_management_control_request;
  control.action_data             = pattern(24);
  bench::ask_for_response(control);
  pdus.push_back({"control", envelope(3, control)});

  if (bench::control_is_acknowledged_first) {
    e3ap_message_ack ack;
    ack.request_id    = 3;
    ack.response_code = e3ap_response_code::positive;
    pdus.push_back({"control acknowledgement", envelope(3, ack)});
  }

  e3ap_control_response control_response;
  control_response.request_id              = 3;
  control_response.dapp_identifier         = dapp_id;
  control_response.ran_function_identifier = e3ap_ran_function_management;
  control_response.control_identifier      = e3ap_management_control_request;
  control_response.response_code           = e3ap_response_code::positive;
  control_response.control_outcome         = pattern(180);
  pdus.push_back({"control response", envelope(3, control_response)});

  return pdus;
}

/// Returns the mean time of one call in nanoseconds, the best of a few runs, and the allocations of one call.
template <typename Func>
std::pair<double, double> measure(uint64_t nof_repetitions, Func&& func)
{
  double   best        = 1e30;
  uint64_t allocations = 0;
  for (unsigned run = 0; run != 5; ++run) {
    const uint64_t before = bench::allocation_counter::thread_count();
    const auto     start  = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i != nof_repetitions; ++i) {
      func();
    }
    const auto stop = std::chrono::steady_clock::now();
    allocations     = bench::allocation_counter::thread_count() - before;
    best            = std::min(
        best, std::chrono::duration<double, std::nano>(stop - start).count() / static_cast<double>(nof_repetitions));
  }
  return {best, static_cast<double>(allocations) / static_cast<double>(nof_repetitions)};
}

} // namespace

int main(int argc, char** argv)
{
  uint64_t    nof_repetitions = 20000;
  std::string filter;
  int         opt = 0;
  while ((opt = getopt(argc, argv, "R:f:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtoull(optarg, nullptr, 10);
        break;
      case 'f':
        filter = optarg;
        break;
      default:
        std::printf(
            "Usage: %s [-R repetitions] [-f text that the measured rows contain, such as \"aper indication\"]\n",
            argv[0]);
        return 0;
    }
  }

  const std::vector<named_pdu> pdus = make_pdus();
  std::printf("E3AP codecs, grammar %s, %llu repetitions, best of 5 runs\n",
              bench::grammar_name,
              static_cast<unsigned long long>(nof_repetitions));
  std::printf("%-9s| %-28s| %6s | %10s | %7s | %10s | %7s |\n",
              "encoding",
              "PDU",
              "bytes",
              "encode ns",
              "allocs",
              "decode ns",
              "allocs");
  for (const bool protobuf : {false, true}) {
    for (const named_pdu& item : pdus) {
      const std::string row = std::string(protobuf ? "protobuf " : "aper ") + item.name;
      if (row.find(filter) == std::string::npos) {
        continue;
      }
      auto encoded = bench::encode(item.pdu, protobuf);
      if (!encoded) {
        std::fprintf(stderr, "cannot encode %s: %s\n", item.name, encoded.detail.c_str());
        return 1;
      }
      const std::vector<uint8_t> bytes   = *encoded.value;
      auto                       decoded = bench::decode(bytes, protobuf);
      if (!decoded || decoded.value->message.index() != item.pdu.message.index()) {
        std::fprintf(stderr, "cannot decode %s: %s\n", item.name, decoded.detail.c_str());
        return 1;
      }
      // The repetitions scale down with the size, so that every row takes a similar time.
      const uint64_t repetitions = std::max<uint64_t>(nof_repetitions * 64 / (64 + bytes.size() / 16), 100);
      const auto     encode_cost = measure(repetitions, [&]() {
        auto out    = bench::encode(item.pdu, protobuf);
        result_sink = out.value->size();
      });
      const auto     decode_cost = measure(repetitions, [&]() {
        auto out    = bench::decode(bytes, protobuf);
        result_sink = out.value->id;
      });
      std::printf("%-9s| %-28s| %6zu | %10.1f | %7.2f | %10.1f | %7.2f |\n",
                  protobuf ? "protobuf" : "aper",
                  item.name,
                  bytes.size(),
                  encode_cost.first,
                  encode_cost.second,
                  decode_cost.first,
                  decode_cost.second);
    }
  }
  return 0;
}
