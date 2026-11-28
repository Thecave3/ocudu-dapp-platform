// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Aligned PER codec of the module E2SM-OCUDU-BULK-IEs (schemas/e2/e2sm-ocudu-bulk.asn), as per ITU-T X.691.

#include "ocudu/asn1/asn1_per.h"
#include "ocudu/e2/e2_bulk.h"
#include <algorithm>

using namespace ocudu;
using namespace asn1;

namespace {

/// Number of root values of the ENUMERATED reason of OCUDU-BulkInBand.
constexpr uint32_t nof_reasons = 6;

bool ok(OCUDUASN_CODE code)
{
  return code == OCUDUASN_SUCCESS;
}

/// OCTET STRING (SIZE (N)) with N > 2: octet-aligned, no length.
bool pack_fixed(bit_ref& bref, span<const uint8_t> octets)
{
  return ok(bref.align_bytes_zero()) and ok(bref.pack_bytes(octets));
}

bool unpack_fixed(cbit_ref& bref, span<uint8_t> octets)
{
  return ok(bref.align_bytes()) and ok(bref.unpack_bytes(octets));
}

/// OCTET STRING (SIZE (lb..ub)) with ub < 64K: the length as a constrained whole number, then the octets aligned.
bool pack_bounded(bit_ref& bref, span<const uint8_t> octets, uint32_t lb, uint32_t ub)
{
  if (octets.size() < lb or octets.size() > ub) {
    return false;
  }
  return ok(pack_constrained_whole_number(bref, static_cast<uint32_t>(octets.size()), lb, ub, true)) and
         ok(bref.align_bytes_zero()) and ok(bref.pack_bytes(octets));
}

bool unpack_bounded(cbit_ref& bref, std::vector<uint8_t>& octets, uint32_t lb, uint32_t ub)
{
  uint32_t length = 0;
  if (not ok(unpack_constrained_whole_number(length, bref, lb, ub, true)) or not ok(bref.align_bytes())) {
    return false;
  }
  octets.resize(length);
  return ok(bref.unpack_bytes(octets));
}

bool pack_octets(bit_ref& bref, span<const uint8_t> octets)
{
  auto buffer = byte_buffer::create(octets);
  return buffer.has_value() and ok(pack_unconstrained_octets(bref, buffer.value(), true));
}

bool unpack_octets(cbit_ref& bref, std::vector<uint8_t>& octets)
{
  byte_buffer buffer;
  if (not ok(unpack_unconstrained_octets(buffer, bref, true))) {
    return false;
  }
  octets.assign(buffer.begin(), buffer.end());
  return true;
}

bool pack_u32(bit_ref& bref, uint32_t value)
{
  return ok(pack_constrained_whole_number<uint64_t>(bref, value, 0, 0xffffffffULL, true));
}

bool unpack_u32(cbit_ref& bref, uint32_t& value)
{
  uint64_t raw = 0;
  if (not ok(unpack_constrained_whole_number<uint64_t>(raw, bref, 0, 0xffffffffULL, true))) {
    return false;
  }
  value = static_cast<uint32_t>(raw);
  return true;
}

bool pack_u16(bit_ref& bref, uint16_t value)
{
  return ok(pack_constrained_whole_number<uint32_t>(bref, value, 0, 65535, true));
}

bool unpack_u16(cbit_ref& bref, uint16_t& value)
{
  uint32_t raw = 0;
  if (not ok(unpack_constrained_whole_number<uint32_t>(raw, bref, 0, 65535, true))) {
    return false;
  }
  value = static_cast<uint16_t>(raw);
  return true;
}

/// OCTET STRING (SIZE (8)) holding an unsigned integer, most significant octet first.
bool pack_u64(bit_ref& bref, uint64_t value)
{
  std::array<uint8_t, 8> octets;
  for (unsigned i = 0; i != 8; ++i) {
    octets[i] = static_cast<uint8_t>(value >> (56 - 8 * i));
  }
  return pack_fixed(bref, octets);
}

bool unpack_u64(cbit_ref& bref, uint64_t& value)
{
  std::array<uint8_t, 8> octets;
  if (not unpack_fixed(bref, octets)) {
    return false;
  }
  value = 0;
  for (uint8_t octet : octets) {
    value = (value << 8U) | octet;
  }
  return true;
}

bool unpack_magic(cbit_ref& bref)
{
  std::array<uint8_t, 4> magic;
  return unpack_fixed(bref, magic) and magic == e2_bulk_magic;
}

/// Returns true if the decoder consumed the octets up to the padding of the last one.
bool consumed_all(const cbit_ref& bref, size_t nof_octets)
{
  return static_cast<size_t>((bref.distance() + 7) / 8) == nof_octets;
}

std::vector<uint8_t> to_vector(const bit_ref& bref)
{
  const byte_buffer_view view = bref.data();
  return std::vector<uint8_t>(view.begin(), view.end());
}

bool pack_data_channel(bit_ref& bref, const e2_bulk_data_channel& channel)
{
  const auto* path = reinterpret_cast<const uint8_t*>(channel.path.data());
  return ok(bref.pack(0, 1)) and pack_bounded(bref, span<const uint8_t>(path, channel.path.size()), 1, 108) and
         pack_fixed(bref, channel.token) and pack_u16(bref, channel.peer_identifier);
}

bool unpack_data_channel(cbit_ref& bref, e2_bulk_data_channel& channel)
{
  bool                 ext = false;
  std::vector<uint8_t> path;
  if (not ok(bref.unpack(ext, 1)) or not unpack_bounded(bref, path, 1, 108) or not unpack_fixed(bref, channel.token) or
      not unpack_u16(bref, channel.peer_identifier)) {
    return false;
  }
  channel.path.assign(path.begin(), path.end());
  // Extension additions of a later version are not read: they would follow the root.
  return not ext;
}

bool pack_reference(bit_ref& bref, const e2_bulk_reference& reference)
{
  const auto* name = reinterpret_cast<const uint8_t*>(reference.region_name.data());
  return ok(bref.pack(0, 1)) and ok(bref.pack(reference.lease_expiry_ns.has_value() ? 1 : 0, 1)) and
         pack_bounded(bref, span<const uint8_t>(name, reference.region_name.size()), 1, 63) and
         pack_u16(bref, reference.row_index) and pack_u32(bref, reference.byte_offset) and
         pack_u32(bref, reference.byte_length) and pack_u64(bref, reference.generation) and
         (not reference.lease_expiry_ns.has_value() or pack_u64(bref, *reference.lease_expiry_ns));
}

bool unpack_reference(cbit_ref& bref, e2_bulk_reference& reference)
{
  bool                 ext       = false;
  bool                 has_lease = false;
  std::vector<uint8_t> name;
  if (not ok(bref.unpack(ext, 1)) or not ok(bref.unpack(has_lease, 1)) or not unpack_bounded(bref, name, 1, 63) or
      not unpack_u16(bref, reference.row_index) or not unpack_u32(bref, reference.byte_offset) or
      not unpack_u32(bref, reference.byte_length) or not unpack_u64(bref, reference.generation)) {
    return false;
  }
  reference.region_name.assign(name.begin(), name.end());
  if (has_lease) {
    uint64_t lease = 0;
    if (not unpack_u64(bref, lease)) {
      return false;
    }
    reference.lease_expiry_ns = lease;
  }
  return not ext;
}

} // namespace

std::optional<e2_bulk_action_definition> ocudu::decode_e2_bulk_action_definition(span<const uint8_t> octets)
{
  // The magic sits after the extension bit and its padding: anything shorter, or with another magic, is the action
  // definition of the service model itself.
  if (octets.size() < 1 + e2_bulk_magic.size() + 2 or octets[0] != 0 or
      not std::equal(e2_bulk_magic.begin(), e2_bulk_magic.end(), octets.begin() + 1)) {
    return std::nullopt;
  }
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return std::nullopt;
  }
  cbit_ref                  bref(buffer.value());
  bool                      ext = false;
  e2_bulk_action_definition out;
  if (not ok(bref.unpack(ext, 1)) or ext or not unpack_magic(bref) or not unpack_u32(bref, out.minimum_bytes) or
      not unpack_octets(bref, out.action_definition) or not consumed_all(bref, octets.size())) {
    return std::nullopt;
  }
  return out;
}

std::vector<uint8_t> ocudu::encode_e2_bulk_action_definition(const e2_bulk_action_definition& definition)
{
  byte_buffer buffer;
  bit_ref     bref(buffer);
  if (not ok(bref.pack(0, 1)) or not pack_fixed(bref, e2_bulk_magic) or not pack_u32(bref, definition.minimum_bytes) or
      not pack_octets(bref, definition.action_definition)) {
    return {};
  }
  return to_vector(bref);
}

std::vector<uint8_t> ocudu::encode_e2_bulk_indication_header(const e2_bulk_indication_header& header)
{
  byte_buffer buffer;
  bit_ref     bref(buffer);
  if (not ok(bref.pack(0, 1)) or not pack_fixed(bref, e2_bulk_magic)) {
    return {};
  }
  // OCUDU-BulkDelivery: extension bit and the index of the alternative.
  bool delivered = ok(bref.pack(0, 1)) and ok(bref.pack(header.delivery.index(), 1));
  if (const auto* in_band = std::get_if<e2_bulk_in_band>(&header.delivery)) {
    delivered = delivered and ok(bref.pack(0, 1)) and ok(bref.pack(in_band->data_channel.has_value() ? 1 : 0, 1)) and
                ok(bref.pack(0, 1)) and ok(bref.pack(static_cast<uint32_t>(in_band->reason), 3)) and
                (not in_band->data_channel.has_value() or pack_data_channel(bref, *in_band->data_channel));
  } else {
    delivered = delivered and pack_reference(bref, std::get<e2_bulk_reference>(header.delivery));
  }
  if (not delivered or not pack_octets(bref, header.indication_header)) {
    return {};
  }
  return to_vector(bref);
}

std::optional<e2_bulk_indication_header> ocudu::decode_e2_bulk_indication_header(span<const uint8_t> octets)
{
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return std::nullopt;
  }
  cbit_ref bref(buffer.value());
  bool     ext = false;
  if (not ok(bref.unpack(ext, 1)) or ext or not unpack_magic(bref)) {
    return std::nullopt;
  }
  bool     choice_ext = false;
  uint32_t index      = 0;
  if (not ok(bref.unpack(choice_ext, 1)) or choice_ext or not ok(bref.unpack(index, 1))) {
    return std::nullopt;
  }
  e2_bulk_indication_header out;
  if (index == 0) {
    e2_bulk_in_band in_band;
    bool            seq_ext = false, has_channel = false, enum_ext = false;
    uint32_t        reason = 0;
    if (not ok(bref.unpack(seq_ext, 1)) or seq_ext or not ok(bref.unpack(has_channel, 1)) or
        not ok(bref.unpack(enum_ext, 1)) or (not enum_ext and not ok(bref.unpack(reason, 3)))) {
      return std::nullopt;
    }
    if (enum_ext) {
      // A reason of a later version: a normally small extension index that this version does not name.
      uint32_t ext_index = 0;
      if (not ok(bref.unpack(ext_index, 7))) {
        return std::nullopt;
      }
      reason = static_cast<uint32_t>(e2_bulk_in_band_reason::not_served);
    }
    if (reason >= nof_reasons) {
      return std::nullopt;
    }
    in_band.reason = static_cast<e2_bulk_in_band_reason>(reason);
    if (has_channel) {
      e2_bulk_data_channel channel;
      if (not unpack_data_channel(bref, channel)) {
        return std::nullopt;
      }
      in_band.data_channel = std::move(channel);
    }
    out.delivery = std::move(in_band);
  } else {
    e2_bulk_reference reference;
    if (not unpack_reference(bref, reference)) {
      return std::nullopt;
    }
    out.delivery = std::move(reference);
  }
  if (not unpack_octets(bref, out.indication_header) or not consumed_all(bref, octets.size())) {
    return std::nullopt;
  }
  return out;
}
