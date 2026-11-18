// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/adt/span.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include <vector>

namespace ocudu {
namespace llc {

/// Encodes a value of the E2SM-LLC codec into octets.
template <class T>
bool pack_octets(std::vector<uint8_t>& out, const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (value.pack(bref) != asn1::OCUDUASN_SUCCESS) {
    return false;
  }
  out.assign(buffer.begin(), buffer.end());
  return true;
}

/// Decodes a value of the E2SM-LLC codec from octets.
template <class T>
bool unpack_octets(T& value, span<const uint8_t> octets)
{
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return false;
  }
  asn1::cbit_ref bref(buffer.value());
  return value.unpack(bref) == asn1::OCUDUASN_SUCCESS;
}

} // namespace llc
} // namespace ocudu
