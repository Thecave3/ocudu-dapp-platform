// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Helpers of the builders of seam \c msg.copy.
///
/// The builders run behind \c OCUDU_SEAM on the executor of the layer that sends or receives the message, never on a
/// radio thread. A message of an application protocol is packed once more for the copy, as the pcap writers do.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <algorithm>
#include <cstring>

namespace ocudu {
namespace seams {

/// Clears the fixed part of a message copy and sets its interface and direction. The octets are left as they are.
inline void reset_msg_copy(msg_copy_record& record, uint8_t interface, uint8_t direction) noexcept
{
  std::memset(&record, 0, msg_copy_record::fixed_bytes);
  record.interface = interface;
  record.direction = direction;
}

/// Copies the octets of a message into a message copy, truncating them to the size of the record.
template <typename Buffer>
void set_msg_copy_octets(msg_copy_record& record, const Buffer& pdu) noexcept
{
  const size_t length  = pdu.length();
  record.message_bytes = static_cast<uint32_t>(length);
  record.copied_bytes  = static_cast<uint32_t>(
      copy_segments(pdu, span<uint8_t>(record.message, std::min(length, msg_copy_record::max_message_bytes))));
  if (length > msg_copy_record::max_message_bytes) {
    record.flags |= msg_copy_record::flag_truncated;
  }
}

/// \brief Sets the type and the procedure code of a message of an application protocol: F1AP, NGAP, E1AP or XnAP.
/// \return False if the PDU has no message.
template <typename Pdu>
bool set_msg_copy_procedure(msg_copy_record& record, const Pdu& pdu) noexcept
{
  using types = typename Pdu::types_opts;
  switch (pdu.type().value) {
    case types::init_msg:
      record.message_type   = msg_copy_record::message_initiating;
      record.procedure_code = pdu.init_msg().proc_code;
      return true;
    case types::successful_outcome:
      record.message_type   = msg_copy_record::message_successful;
      record.procedure_code = pdu.successful_outcome().proc_code;
      return true;
    case types::unsuccessful_outcome:
      record.message_type   = msg_copy_record::message_unsuccessful;
      record.procedure_code = pdu.unsuccessful_outcome().proc_code;
      return true;
    default:
      break;
  }
  return false;
}

/// \brief Packs an ASN.1 PDU into a message copy.
/// \return False if the PDU cannot be packed or the buffer pool is empty: the copy is then not emitted.
template <typename Pdu>
bool pack_msg_copy_octets(msg_copy_record& record, const Pdu& pdu) noexcept
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (asn1::pack(bref, pdu) != asn1::OCUDUASN_SUCCESS) {
    return false;
  }
  set_msg_copy_octets(record, buffer);
  return true;
}

} // namespace seams
} // namespace ocudu
