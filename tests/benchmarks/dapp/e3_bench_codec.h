// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3ap_asn1_codec.h"
#include "ocudu/dapp/e3/e3ap_protobuf_codec.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include <chrono>

/// \file
/// \brief The E3AP codec calls and the grammar-specific fields that the E3 benchmarks use.
///
/// The benchmarks reach the codecs and the fields that depend on the grammar through this header only, so that the
/// same benchmark sources measure a tree with another E3AP grammar once this header is replaced.

namespace ocudu::dapp::bench {

/// Name of the grammar in the benchmark output.
inline constexpr const char* grammar_name = "shared-1.0.0";

/// True when the agent acknowledges a control before it answers it.
inline constexpr bool control_is_acknowledged_first = false;

inline e3::codec_result<std::vector<uint8_t>> encode(const e3::e3ap_pdu& pdu, bool protobuf) noexcept
{
  return protobuf ? e3::e3ap_protobuf_codec::encode(pdu) : e3::e3ap_asn1_codec::encode(pdu);
}

inline e3::codec_result<e3::e3ap_pdu> decode(span<const uint8_t> bytes, bool protobuf) noexcept
{
  return protobuf ? e3::e3ap_protobuf_codec::decode(bytes) : e3::e3ap_asn1_codec::decode(bytes);
}

/// Makes the setup request of a peer that takes every addition that the agent grants.
inline void request_all_capabilities(e3::e3ap_setup_request& request)
{
  request.capabilities = e3::e3ap_capabilities{e3::e3ap_capability::fragmentation,
                                               e3::e3ap_capability::by_reference,
                                               e3::e3ap_capability::data_channel,
                                               e3::e3ap_capability::subscription_modification};
}

/// Makes the setup response that the agent sends to such a peer.
inline void grant_all_capabilities(e3::e3ap_setup_response& response)
{
  response.capabilities = e3::e3ap_capabilities{e3::e3ap_capability::fragmentation,
                                                e3::e3ap_capability::by_reference,
                                                e3::e3ap_capability::data_channel,
                                                e3::e3ap_capability::subscription_modification};
}

inline void set_interval(e3::e3ap_subscription_request& request, std::chrono::microseconds interval)
{
  request.periodicity = interval;
}

/// Fills what a positive subscription response states about the subscription beyond its identifiers.
inline void set_granted(e3::e3ap_subscription_response& response, uint16_t function, std::chrono::microseconds interval)
{
  response.ran_function_identifier = function;
  response.periodicity             = interval;
}

inline void ask_for_response(e3::e3ap_dapp_control_action& action)
{
  action.request_ack = true;
}

} // namespace ocudu::dapp::bench
