// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/result.h"

namespace ocudu::dapp::e3 {

/// APER codec for E3AP as the shared grammar defines it (schemas/e3/e3ap-shared-1.0.0.asn1), generated
/// by the pinned asn1c.
///
/// The grammar's root is libe3's E3AP 1.0.0 module, and its additions sit behind libe3's extension
/// markers. So a PDU that carries no addition is the octets libe3 writes, and one codec serves every
/// peer: the codec writes exactly the fields that are set in the value it is given, and the E3 agent
/// sets an addition only for a peer that negotiated the capability it belongs to. Nothing here
/// depends on who the peer is.
class e3ap_asn1_codec
{
public:
  /// Identifier bounds (E3-DAppID and every other 1..65535 identifier).
  static constexpr uint32_t maximum_identifier = 65535;
  /// E3-MessageID and E3-SequenceID: 1..4294967295.
  static constexpr uint32_t    maximum_message_id    = 4294967295U;
  static constexpr std::size_t maximum_list_entries  = 256;
  static constexpr std::size_t maximum_ran_functions = 64;
  /// Largest protocolData, actionData, reportData, xAppControlData or controlOutcome of one message.
  static constexpr std::size_t maximum_payload_bytes = 32768;
  static constexpr std::size_t maximum_name_bytes    = 64;
  static constexpr std::size_t maximum_version_bytes = 32;
  static constexpr std::size_t maximum_text_bytes    = 512;
  /// Largest single E3-PDU accepted on the wire: libe3's limit on every transport.
  static constexpr std::size_t maximum_pdu_bytes = 64 * 1024;

  static codec_result<std::vector<uint8_t>> encode(const e3ap_pdu& pdu) noexcept;
  static codec_result<e3ap_pdu>             decode(ocudu::span<const uint8_t> bytes) noexcept;

  /// True when \p message is within the grammar's bounds as-is.
  static bool representable(const e3ap_message& message, std::string* detail = nullptr) noexcept;
};

} // namespace ocudu::dapp::e3
