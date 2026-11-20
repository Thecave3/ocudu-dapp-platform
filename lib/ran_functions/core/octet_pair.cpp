// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "octet_pair.h"
#include "ocudu/asn1/asn1_per.h"
#include "ocudu/asn1/asn1_types.h"

using namespace ocudu;
using namespace asn1;

namespace {

/// [Implementation-defined] Largest number of extension additions that is skipped in one SEQUENCE.
constexpr uint32_t max_nof_ext_additions = 1024;

OCUDUASN_CODE pack_pair(bit_ref& bref, span<const uint8_t> first, span<const uint8_t> second)
{
  unbounded_octstring<true> a;
  unbounded_octstring<true> b;
  if (not a.append(first) or not b.append(second)) {
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(bref.pack(0, 1));
  HANDLE_CODE(a.pack(bref));
  return b.pack(bref);
}

/// Skips the extension additions of a SEQUENCE, as per X.691, Section 19.7 to 19.9.
OCUDUASN_CODE skip_additions(cbit_ref& bref)
{
  bool long_count = false;
  HANDLE_CODE(bref.unpack(long_count, 1));
  uint32_t nof_additions = 0;
  if (not long_count) {
    HANDLE_CODE(bref.unpack(nof_additions, 6));
    nof_additions += 1;
  } else {
    HANDLE_CODE(unpack_length(nof_additions, bref, true));
  }
  if (nof_additions == 0 or nof_additions > max_nof_ext_additions) {
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  std::vector<bool> present(nof_additions);
  for (uint32_t i = 0; i != nof_additions; ++i) {
    bool bit = false;
    HANDLE_CODE(bref.unpack(bit, 1));
    present[i] = bit;
  }
  for (uint32_t i = 0; i != nof_additions; ++i) {
    if (present[i]) {
      HANDLE_CODE(skip_unconstrained_octets(bref, true));
    }
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE unpack_pair(unbounded_octstring<true>& first, unbounded_octstring<true>& second, cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(first.unpack(bref));
  HANDLE_CODE(second.unpack(bref));
  return ext ? skip_additions(bref) : OCUDUASN_SUCCESS;
}

} // namespace

bool ran_functions::pack_octet_pair(std::vector<uint8_t>& out, span<const uint8_t> first, span<const uint8_t> second)
{
  byte_buffer buffer;
  bit_ref     bref(buffer);
  if (pack_pair(bref, first, second) != OCUDUASN_SUCCESS) {
    return false;
  }
  out.assign(buffer.begin(), buffer.end());
  return true;
}

bool ran_functions::unpack_octet_pair(std::vector<uint8_t>& first, std::vector<uint8_t>& second, span<const uint8_t> in)
{
  auto buffer = byte_buffer::create(in);
  if (not buffer.has_value()) {
    return false;
  }
  cbit_ref                  bref(buffer.value());
  unbounded_octstring<true> a;
  unbounded_octstring<true> b;
  if (unpack_pair(a, b, bref) != OCUDUASN_SUCCESS) {
    return false;
  }
  first.assign(a.begin(), a.end());
  second.assign(b.begin(), b.end());
  return true;
}
