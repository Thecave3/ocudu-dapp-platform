// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/result.h"

namespace ocudu::dapp::e3 {

/// Hand-written Protobuf (proto3) codec for E3AP as schemas/e3/protobuf/e3ap-shared-1.0.0.proto
/// defines it, so the gNB needs no libprotobuf. That schema is libe3 0.6.0's E3AP Protobuf schema
/// plus the additions of the shared grammar, numbered from 100 in each message, which a parser that
/// does not know them skips. It carries the same messages as \ref e3ap_asn1_codec does in APER.
///
/// One codec serves every peer, as in APER: it writes exactly the fields that are set in the value
/// it is given and reads every field. The E3 agent sets an addition only for a peer that negotiated
/// the capability it belongs to; nothing here depends on who the peer is. A PDU that carries no
/// addition is the bytes libe3 0.6.0's ProtobufE3Encoder writes.
///
/// Encoding is libprotobuf's deterministic output for the schema: fields in ascending number,
/// implicit-presence scalars omitted at their default, \c optional fields written whenever set,
/// repeated scalars packed. Like the APER codec it writes \c requestAck only when true, the fragment
/// index only when not 0, the fragment count only when not 1 and \c payloadBytes only next to a
/// fragment count; an empty text, byte string or list that the C++ types use for "absent" is not
/// written.
///
/// Decoding accepts any valid proto3 serialisation (any field order, packed or unpacked repeated
/// scalars, repeated singular fields merged, the last member of a oneof, unknown fields skipped) and
/// enforces the bounds of the shared grammar, the same ones the APER codec enforces. A cause this
/// codec does not know reads as \c unspecified.
///
/// Three things Protobuf cannot say and APER can: a PDU timestamp of 0 (it reads back as absent), an
/// empty RAN function list that is present in a setup response (\c ran_functions_present reads back
/// as false), and a zero message, request or sequence identifier (proto3 has no such field value;
/// the grammar forbids it anyway).
class e3ap_protobuf_codec
{
public:
  /// Largest single E3-PDU accepted on the wire, as for APER: libe3's limit on every transport.
  static constexpr std::size_t maximum_pdu_bytes = 64 * 1024;

  static codec_result<std::vector<uint8_t>> encode(const e3ap_pdu& pdu) noexcept;
  static codec_result<e3ap_pdu>             decode(ocudu::span<const uint8_t> bytes) noexcept;

  /// True when \p bytes is well-formed Protobuf wire data that holds a nonzero E3Pdu.id and a
  /// SetupRequest with its four mandatory texts. A cheap test (no allocation, nothing is decoded) for
  /// an endpoint that has to tell the encoding of a first message; \ref decode still decides whether
  /// the request is valid.
  static bool looks_like_setup_request(ocudu::span<const uint8_t> bytes) noexcept;

  /// What a link layer needs to route a PDU, read without decoding it (no allocation).
  struct routing_view {
    uint32_t pdu_id{};
    /// E3Pdu.msg field number: 3 = SetupRequest ... 14 = ControlResponse, 100 =
    /// SubscriptionModification, 101 = ServiceUpdate.
    uint32_t message{};
    /// dApp identifier the message names, when it names one.
    std::optional<uint16_t> dapp_identifier;
    /// Request identifier of a SetupResponse, SubscriptionResponse, MessageAck or ControlResponse.
    uint32_t request_id{};
    /// The response code of such a message is positive (true for every other message).
    bool positive{};
  };
  static std::optional<routing_view> peek(ocudu::span<const uint8_t> bytes) noexcept;

  /// True when \p message is within the grammar's bounds as-is.
  static bool representable(const e3ap_message& message, std::string* detail = nullptr) noexcept;
};

} // namespace ocudu::dapp::e3
