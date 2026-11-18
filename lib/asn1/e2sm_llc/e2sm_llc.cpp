// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/asn1/asn1_ap_codec.h"
#include "ocudu/asn1/asn1_per.h"

using namespace asn1;
using namespace asn1::e2sm_llc;

namespace {

/// Largest number of extension additions that is skipped in one SEQUENCE.
constexpr uint32_t max_nof_ext_additions = 1024;

/// Returns the number of bits of the encoding that are not read yet.
uint32_t bits_left(const cbit_ref& bref)
{
  return static_cast<uint32_t>(bref.data().length()) * 8U - static_cast<uint32_t>(bref.distance());
}

/// Packs the extension bit of a SEQUENCE, which is never set since the codec packs no extension addition, and the
/// presence bits of its optional elements.
OCUDUASN_CODE pack_preamble(bit_ref& bref, std::initializer_list<bool> present = {})
{
  HANDLE_CODE(bref.pack(0, 1));
  for (bool bit : present) {
    HANDLE_CODE(bref.pack(bit, 1));
  }
  return OCUDUASN_SUCCESS;
}

/// Unpacks the extension bit of a SEQUENCE and the presence bits of its optional elements.
OCUDUASN_CODE unpack_preamble(bool& ext, cbit_ref& bref, std::initializer_list<bool*> present = {})
{
  HANDLE_CODE(bref.unpack(ext, 1));
  for (bool* bit : present) {
    HANDLE_CODE(bref.unpack(*bit, 1));
  }
  return OCUDUASN_SUCCESS;
}

/// Skips the extension additions of a SEQUENCE whose extension bit is set, as per X.691 - Section 19.7 to 19.9.
OCUDUASN_CODE skip_ext_additions(cbit_ref& bref, bool ext)
{
  if (not ext) {
    return OCUDUASN_SUCCESS;
  }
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
    log_error("Invalid number of extension additions ({})", nof_additions);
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
      // Each addition is an open type.
      HANDLE_CODE(skip_unconstrained_octets(bref, true));
    }
  }
  return OCUDUASN_SUCCESS;
}

/// Packs an extensible ENUMERATED of \c nof_values root values, or the index of an extensible CHOICE of that many root
/// alternatives.
template <class Enum>
OCUDUASN_CODE pack_index(bit_ref& bref, Enum value, uint32_t nof_values)
{
  const auto index = static_cast<uint32_t>(value);
  if (index >= nof_values) {
    log_error("Value {} is outside the {} root values", index, nof_values);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(bref.pack(0, 1));
  return pack_constrained_whole_number<uint32_t>(bref, index, 0, nof_values - 1, true);
}

/// Unpacks an extensible ENUMERATED or the index of an extensible CHOICE. A value outside the root is refused.
template <class Enum>
OCUDUASN_CODE unpack_index(Enum& value, cbit_ref& bref, uint32_t nof_values)
{
  bool out_of_root = false;
  HANDLE_CODE(bref.unpack(out_of_root, 1));
  if (out_of_root) {
    log_error("Value outside the root of an E2SM-LLC element");
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  uint32_t index = 0;
  HANDLE_CODE(unpack_constrained_whole_number<uint32_t>(index, bref, 0, nof_values - 1, true));
  value = static_cast<Enum>(index);
  return OCUDUASN_SUCCESS;
}

/// Packs an INTEGER (lb..ub, ...) within its root.
OCUDUASN_CODE pack_root_int(bit_ref& bref, uint32_t value, uint32_t lb, uint32_t ub)
{
  if (value < lb or value > ub) {
    log_error("Value {} is outside {}..{}", value, lb, ub);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(bref.pack(0, 1));
  return pack_constrained_whole_number<uint32_t>(bref, value, lb, ub, true);
}

/// Unpacks an INTEGER (lb..ub, ...). A value outside the root is refused, since no user of it holds one.
template <class Int>
OCUDUASN_CODE unpack_root_int(Int& value, cbit_ref& bref, uint32_t lb, uint32_t ub)
{
  bool out_of_root = false;
  HANDLE_CODE(bref.unpack(out_of_root, 1));
  if (out_of_root) {
    log_error("Value outside {}..{}", lb, ub);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  uint32_t number = 0;
  HANDLE_CODE(unpack_constrained_whole_number<uint32_t>(number, bref, lb, ub, true));
  value = static_cast<Int>(number);
  return OCUDUASN_SUCCESS;
}

/// Packs an unconstrained INTEGER.
OCUDUASN_CODE pack_i64(bit_ref& bref, int64_t n)
{
  return pack_unconstrained_integer<int64_t>(bref, n, false, true);
}

OCUDUASN_CODE unpack_i64(int64_t& n, cbit_ref& bref)
{
  return unpack_unconstrained_integer<int64_t>(n, bref, false, true);
}

/// Packs a SEQUENCE (SIZE(lb..ub)) OF, or one with an extensible size within its root when \c ext is set.
template <class List>
OCUDUASN_CODE pack_list(bit_ref& bref, const List& list, uint32_t lb, uint32_t ub, bool ext = false)
{
  if (list.size() < lb or list.size() > ub) {
    log_error("List of {} items is outside {}..{}", list.size(), lb, ub);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  if (ext) {
    HANDLE_CODE(bref.pack(0, 1));
  }
  HANDLE_CODE(pack_length(bref, static_cast<uint32_t>(list.size()), lb, ub, true));
  for (const auto& item : list) {
    HANDLE_CODE(asn1::pack(bref, item));
  }
  return OCUDUASN_SUCCESS;
}

template <class List>
OCUDUASN_CODE unpack_list(List& list, cbit_ref& bref, uint32_t lb, uint32_t ub, bool ext = false)
{
  if (ext) {
    bool out_of_root = false;
    HANDLE_CODE(bref.unpack(out_of_root, 1));
    if (out_of_root) {
      log_error("List size outside {}..{}", lb, ub);
      return OCUDUASN_ERROR_DECODE_FAIL;
    }
  }
  uint32_t nof_items = 0;
  HANDLE_CODE(unpack_length(nof_items, bref, lb, ub, true));
  // An item takes at least one bit: a count above the bits left cannot be honest and is not allocated.
  if (nof_items > bits_left(bref)) {
    log_error("List of {} items exceeds the encoding", nof_items);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  list.resize(nof_items);
  for (auto& item : list) {
    HANDLE_CODE(asn1::unpack(item, bref));
  }
  return OCUDUASN_SUCCESS;
}

/// Packs a list of values of an extensible ENUMERATED with \c nof_values root values.
template <class Enum>
OCUDUASN_CODE
pack_enum_list(bit_ref& bref, const std::vector<Enum>& list, uint32_t lb, uint32_t ub, uint32_t nof_values)
{
  if (list.size() < lb or list.size() > ub) {
    log_error("List of {} items is outside {}..{}", list.size(), lb, ub);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_length(bref, static_cast<uint32_t>(list.size()), lb, ub, true));
  for (const auto& item : list) {
    // MeasurementToReport-Item is a SEQUENCE of the one value.
    HANDLE_CODE(pack_preamble(bref));
    HANDLE_CODE(pack_index(bref, item, nof_values));
  }
  return OCUDUASN_SUCCESS;
}

/// Packs a PrintableString (SIZE(1..150, ...)) within its root.
OCUDUASN_CODE pack_name(bit_ref& bref, const printable_string<1, 150, true, true>& name)
{
  if (name.size() == 0 or name.size() > 150) {
    log_error("PrintableString of {} characters is outside 1..150", name.size());
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  return name.pack(bref);
}

OCUDUASN_CODE unpack_name(printable_string<1, 150, true, true>& name, cbit_ref& bref)
{
  HANDLE_CODE(name.unpack(bref));
  if (name.size() == 0 or name.size() > 150) {
    log_error("PrintableString of {} characters is outside 1..150", name.size());
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE pack_logical_or(bit_ref& bref, logical_or_e value)
{
  return pack_index(bref, value, 2);
}

/// Packs a UE identifier item, which is a SEQUENCE of the one UEID.
OCUDUASN_CODE pack_ue_id_item(bit_ref& bref, const e2sm::ue_id_c& ue_id)
{
  HANDLE_CODE(pack_preamble(bref));
  return asn1::pack(bref, ue_id);
}

OCUDUASN_CODE unpack_ue_id_item(e2sm::ue_id_c& ue_id, cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(asn1::unpack(ue_id, bref));
  return skip_ext_additions(bref, ext);
}

} // namespace

// bit_string_s

void bit_string_s::from_unpacked_bits(ocudu::span<const uint8_t> bits)
{
  nof_bits = static_cast<uint32_t>(bits.size());
  octets.assign((bits.size() + 7) / 8, 0);
  for (size_t i = 0; i != bits.size(); ++i) {
    if (bits[i] != 0) {
      octets[i / 8] |= static_cast<uint8_t>(0x80U >> (i % 8));
    }
  }
}

OCUDUASN_CODE bit_string_s::pack(bit_ref& bref) const
{
  if (nof_bits > max_bit_string_bits or octets.size() != (nof_bits + 7) / 8) {
    log_error("BIT STRING of {} bits in {} octets cannot be packed", nof_bits, octets.size());
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_length(bref, nof_bits, true));
  HANDLE_CODE(bref.align_bytes_zero());
  for (uint32_t i = 0; i != nof_bits / 8; ++i) {
    HANDLE_CODE(bref.pack(octets[i], 8));
  }
  if (nof_bits % 8 != 0) {
    HANDLE_CODE(bref.pack(octets.back() >> (8U - nof_bits % 8), nof_bits % 8));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE bit_string_s::unpack(cbit_ref& bref)
{
  uint32_t len = 0;
  HANDLE_CODE(unpack_length(len, bref, true));
  if (len > max_bit_string_bits) {
    log_error("BIT STRING of {} bits is above {}", len, max_bit_string_bits);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  HANDLE_CODE(bref.align_bytes());
  nof_bits = len;
  octets.assign((len + 7) / 8, 0);
  for (uint32_t i = 0; i != len / 8; ++i) {
    HANDLE_CODE(bref.unpack(octets[i], 8));
  }
  if (len % 8 != 0) {
    uint8_t tail = 0;
    HANDLE_CODE(bref.unpack(tail, len % 8));
    octets.back() = static_cast<uint8_t>(tail << (8U - len % 8));
  }
  return OCUDUASN_SUCCESS;
}

// group_of_ues_s

OCUDUASN_CODE group_of_ues_s::pack(bit_ref& bref) const
{
  if (ue_id_list.size() > maxnoof_ues) {
    log_error("Group of {} UEs is above {}", ue_id_list.size(), maxnoof_ues);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_preamble(bref, {cell_global_id.has_value()}));
  if (cell_global_id.has_value()) {
    HANDLE_CODE(asn1::pack(bref, *cell_global_id));
  }
  HANDLE_CODE(pack_length(bref, static_cast<uint32_t>(ue_id_list.size()), 0U, maxnoof_ues, true));
  for (const auto& ue_id : ue_id_list) {
    HANDLE_CODE(pack_ue_id_item(bref, ue_id));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE group_of_ues_s::unpack(cbit_ref& bref)
{
  bool ext = false, cgi_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&cgi_present}));
  cell_global_id.reset();
  if (cgi_present) {
    HANDLE_CODE(asn1::unpack(cell_global_id.emplace(), bref));
  }
  uint32_t nof_ues = 0;
  HANDLE_CODE(unpack_length(nof_ues, bref, 0U, maxnoof_ues, true));
  if (nof_ues > bits_left(bref)) {
    log_error("Group of {} UEs exceeds the encoding", nof_ues);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  ue_id_list.resize(nof_ues);
  for (auto& ue_id : ue_id_list) {
    HANDLE_CODE(unpack_ue_id_item(ue_id, bref));
  }
  return skip_ext_additions(bref, ext);
}

// event_trigger_ue_info_item_s

OCUDUASN_CODE event_trigger_ue_info_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref, {logical_or.has_value()}));
  HANDLE_CODE(pack_root_int(bref, event_trigger_ue_id, 1, 65535));
  HANDLE_CODE(pack_index(bref, ue_type.index(), 2));
  // Each alternative is a SEQUENCE of one element.
  HANDLE_CODE(pack_preamble(bref));
  if (const auto* individual = std::get_if<e2sm::ue_id_c>(&ue_type)) {
    HANDLE_CODE(asn1::pack(bref, *individual));
  } else {
    HANDLE_CODE(std::get<group_of_ues_s>(ue_type).pack(bref));
  }
  if (logical_or.has_value()) {
    HANDLE_CODE(pack_logical_or(bref, *logical_or));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE event_trigger_ue_info_item_s::unpack(cbit_ref& bref)
{
  bool ext = false, logical_or_present = false, choice_ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&logical_or_present}));
  HANDLE_CODE(unpack_root_int(event_trigger_ue_id, bref, 1, 65535));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 2));
  HANDLE_CODE(unpack_preamble(choice_ext, bref));
  if (index == 0) {
    HANDLE_CODE(asn1::unpack(ue_type.emplace<e2sm::ue_id_c>(), bref));
  } else {
    HANDLE_CODE(ue_type.emplace<group_of_ues_s>().unpack(bref));
  }
  HANDLE_CODE(skip_ext_additions(bref, choice_ext));
  logical_or.reset();
  if (logical_or_present) {
    HANDLE_CODE(unpack_index(logical_or.emplace(), bref, 2));
  }
  return skip_ext_additions(bref, ext);
}

// event_trigger_ue_info_s

OCUDUASN_CODE event_trigger_ue_info_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, ue_info_list, 1, maxnoof_ue_info);
}

OCUDUASN_CODE event_trigger_ue_info_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(ue_info_list, bref, 1, maxnoof_ue_info));
  return skip_ext_additions(bref, ext);
}

// slot_info_s

OCUDUASN_CODE slot_info_s::pack(bit_ref& bref) const
{
  const uint32_t nof_slots = 10U << static_cast<uint32_t>(scs);
  if (static_cast<uint32_t>(scs) > 3 or slot_index >= nof_slots) {
    log_error("Slot {} is outside a frame of {} slots", slot_index, nof_slots);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_root_int(bref, sfn, 0, 1023));
  HANDLE_CODE(pack_index(bref, scs, 4));
  return pack_constrained_whole_number<uint32_t>(bref, slot_index, 0, nof_slots - 1, true);
}

OCUDUASN_CODE slot_info_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_root_int(sfn, bref, 0, 1023));
  HANDLE_CODE(unpack_index(scs, bref, 4));
  uint32_t slot = 0;
  HANDLE_CODE(unpack_constrained_whole_number<uint32_t>(slot, bref, 0, (10U << static_cast<uint32_t>(scs)) - 1, true));
  slot_index = static_cast<uint8_t>(slot);
  return skip_ext_additions(bref, ext);
}

// slot_time_stamp_s

OCUDUASN_CODE slot_time_stamp_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(slot_info.pack(bref));
  HANDLE_CODE(bref.align_bytes_zero());
  return bref.pack_bytes(ocudu::span<const uint8_t>{slot_start_time});
}

OCUDUASN_CODE slot_time_stamp_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(slot_info.unpack(bref));
  HANDLE_CODE(bref.align_bytes());
  HANDLE_CODE(bref.unpack_bytes(ocudu::span<uint8_t>{slot_start_time}));
  return skip_ext_additions(bref, ext);
}

// srs_symbol_item_s

OCUDUASN_CODE srs_symbol_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(bref.pack(srs_compression_hdr, 8));
  return raw_srs.pack(bref);
}

OCUDUASN_CODE srs_symbol_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(bref.unpack(srs_compression_hdr, 8));
  HANDLE_CODE(raw_srs.unpack(bref));
  return skip_ext_additions(bref, ext);
}

// srs_receive_ant_item_s

OCUDUASN_CODE srs_receive_ant_item_s::pack(bit_ref& bref) const
{
  if (srs_symbol_list.size() != 1 and srs_symbol_list.size() != 2 and srs_symbol_list.size() != 4) {
    log_error("SRS of {} symbols", srs_symbol_list.size());
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, srs_symbol_list, 1, 4, true);
}

OCUDUASN_CODE srs_receive_ant_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(srs_symbol_list, bref, 1, 4, true));
  return skip_ext_additions(bref, ext);
}

// srs_s

OCUDUASN_CODE srs_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, srs_receive_ant_list, 1, maxnoof_receive_antennas);
}

OCUDUASN_CODE srs_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(srs_receive_ant_list, bref, 1, maxnoof_receive_antennas));
  return skip_ext_additions(bref, ext);
}

// csi_report_item_s

OCUDUASN_CODE csi_report_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref, {csi_fields_csi_report_part2.has_value()}));
  HANDLE_CODE(pack_i64(bref, csi_report_cfg_id));
  HANDLE_CODE(csi_fields_csi_report_part1.pack(bref));
  if (csi_fields_csi_report_part2.has_value()) {
    HANDLE_CODE(csi_fields_csi_report_part2->pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE csi_report_item_s::unpack(cbit_ref& bref)
{
  bool ext = false, part2_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&part2_present}));
  HANDLE_CODE(unpack_i64(csi_report_cfg_id, bref));
  HANDLE_CODE(csi_fields_csi_report_part1.unpack(bref));
  csi_fields_csi_report_part2.reset();
  if (part2_present) {
    HANDLE_CODE(csi_fields_csi_report_part2.emplace().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// csi_ue_id_item_s

OCUDUASN_CODE csi_ue_id_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(asn1::pack(bref, ue_id));
  HANDLE_CODE(pack_index(bref, ch_carrying_uci, 2));
  return pack_list(bref, csi_report_list, 1, maxnoof_csi_reports);
}

OCUDUASN_CODE csi_ue_id_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(asn1::unpack(ue_id, bref));
  HANDLE_CODE(unpack_index(ch_carrying_uci, bref, 2));
  HANDLE_CODE(unpack_list(csi_report_list, bref, 1, maxnoof_csi_reports));
  return skip_ext_additions(bref, ext);
}

// csi_s

OCUDUASN_CODE csi_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, csi_ue_id_list, 1, maxnoof_ue_id);
}

OCUDUASN_CODE csi_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(csi_ue_id_list, bref, 1, maxnoof_ue_id));
  return skip_ext_additions(bref, ext);
}

// dl_rlc_ue_bearers_item_s

OCUDUASN_CODE dl_rlc_ue_bearers_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_root_int(bref, lc_id, 1, 32));
  HANDLE_CODE(pack_i64(bref, dl_rlc_buffer_occupancy));
  return pack_root_int(bref, dl_rlc_hol_time_to_live, 0, max_hol_time_to_live_root);
}

OCUDUASN_CODE dl_rlc_ue_bearers_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_root_int(lc_id, bref, 1, 32));
  HANDLE_CODE(unpack_i64(dl_rlc_buffer_occupancy, bref));
  HANDLE_CODE(unpack_root_int(dl_rlc_hol_time_to_live, bref, 0, max_hol_time_to_live_root));
  return skip_ext_additions(bref, ext);
}

// dl_rlc_ue_ids_item_s

OCUDUASN_CODE dl_rlc_ue_ids_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(asn1::pack(bref, ue_id));
  return pack_list(bref, dl_rlc_ue_bearers_list, 1, maxnoof_ue_bearers);
}

OCUDUASN_CODE dl_rlc_ue_ids_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(asn1::unpack(ue_id, bref));
  HANDLE_CODE(unpack_list(dl_rlc_ue_bearers_list, bref, 1, maxnoof_ue_bearers));
  return skip_ext_additions(bref, ext);
}

// dl_rlc_buffer_status_s

OCUDUASN_CODE dl_rlc_buffer_status_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, dl_rlc_ue_ids_list, 1, maxnoof_ue_id);
}

OCUDUASN_CODE dl_rlc_buffer_status_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(dl_rlc_ue_ids_list, bref, 1, maxnoof_ue_id));
  return skip_ext_additions(bref, ext);
}

// dl_pdcp_ue_bearers_item_s

OCUDUASN_CODE dl_pdcp_ue_bearers_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_root_int(bref, drb_id, 1, 32));
  HANDLE_CODE(pack_i64(bref, dl_pdcp_buffer_occupancy));
  return pack_root_int(bref, dl_pdcp_hol_time_to_live, 0, max_hol_time_to_live_root);
}

OCUDUASN_CODE dl_pdcp_ue_bearers_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_root_int(drb_id, bref, 1, 32));
  HANDLE_CODE(unpack_i64(dl_pdcp_buffer_occupancy, bref));
  HANDLE_CODE(unpack_root_int(dl_pdcp_hol_time_to_live, bref, 0, max_hol_time_to_live_root));
  return skip_ext_additions(bref, ext);
}

// dl_pdcp_ue_ids_item_s

OCUDUASN_CODE dl_pdcp_ue_ids_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(asn1::pack(bref, ue_id));
  return pack_list(bref, dl_pdcp_ue_bearers_list, 1, maxnoof_ue_bearers);
}

OCUDUASN_CODE dl_pdcp_ue_ids_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(asn1::unpack(ue_id, bref));
  HANDLE_CODE(unpack_list(dl_pdcp_ue_bearers_list, bref, 1, maxnoof_ue_bearers));
  return skip_ext_additions(bref, ext);
}

// dl_pdcp_buffer_status_s

OCUDUASN_CODE dl_pdcp_buffer_status_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, dl_pdcp_ue_ids_list, 1, maxnoof_ue_id);
}

OCUDUASN_CODE dl_pdcp_buffer_status_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(dl_pdcp_ue_ids_list, bref, 1, maxnoof_ue_id));
  return skip_ext_additions(bref, ext);
}

// dl_harq_codeword_item_s

OCUDUASN_CODE dl_harq_codeword_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  for (int64_t count :
       {dl_su_ack_count, dl_su_nack_count, dl_su_dtx_count, dl_mu_ack_count, dl_mu_nack_count, dl_mu_dtx_count}) {
    HANDLE_CODE(pack_i64(bref, count));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE dl_harq_codeword_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  for (int64_t* count :
       {&dl_su_ack_count, &dl_su_nack_count, &dl_su_dtx_count, &dl_mu_ack_count, &dl_mu_nack_count, &dl_mu_dtx_count}) {
    HANDLE_CODE(unpack_i64(*count, bref));
  }
  return skip_ext_additions(bref, ext);
}

// dl_harq_ue_id_item_s

OCUDUASN_CODE dl_harq_ue_id_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(asn1::pack(bref, harq_ue_id));
  return pack_list(bref, dl_harq_codeword_list, 1, 2, true);
}

OCUDUASN_CODE dl_harq_ue_id_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(asn1::unpack(harq_ue_id, bref));
  HANDLE_CODE(unpack_list(dl_harq_codeword_list, bref, 1, 2, true));
  return skip_ext_additions(bref, ext);
}

// dl_harq_statistics_s

OCUDUASN_CODE dl_harq_statistics_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, dl_harq_ue_id_list, 1, maxnoof_ue_id);
}

OCUDUASN_CODE dl_harq_statistics_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(dl_harq_ue_id_list, bref, 1, maxnoof_ue_id));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_event_trigger_format1_item_s

OCUDUASN_CODE e2sm_llc_event_trigger_format1_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref, {associated_ue_info.has_value(), logical_or.has_value()}));
  HANDLE_CODE(pack_root_int(bref, ric_event_trigger_condition_id, 1, 65535));
  HANDLE_CODE(pack_index(bref, lower_layers_info_type, 2));
  if (associated_ue_info.has_value()) {
    HANDLE_CODE(associated_ue_info->pack(bref));
  }
  if (logical_or.has_value()) {
    HANDLE_CODE(pack_logical_or(bref, *logical_or));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_llc_event_trigger_format1_item_s::unpack(cbit_ref& bref)
{
  bool ext = false, ue_info_present = false, logical_or_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&ue_info_present, &logical_or_present}));
  HANDLE_CODE(unpack_root_int(ric_event_trigger_condition_id, bref, 1, 65535));
  HANDLE_CODE(unpack_index(lower_layers_info_type, bref, 2));
  associated_ue_info.reset();
  if (ue_info_present) {
    HANDLE_CODE(associated_ue_info.emplace().unpack(bref));
  }
  logical_or.reset();
  if (logical_or_present) {
    HANDLE_CODE(unpack_index(logical_or.emplace(), bref, 2));
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_event_trigger_format1_s

OCUDUASN_CODE e2sm_llc_event_trigger_format1_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref, {global_associated_ue_info.has_value()}));
  HANDLE_CODE(pack_list(bref, msg_list, 1, maxnoof_llis));
  if (global_associated_ue_info.has_value()) {
    HANDLE_CODE(global_associated_ue_info->pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_llc_event_trigger_format1_s::unpack(cbit_ref& bref)
{
  bool ext = false, ue_info_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&ue_info_present}));
  HANDLE_CODE(unpack_list(msg_list, bref, 1, maxnoof_llis));
  global_associated_ue_info.reset();
  if (ue_info_present) {
    HANDLE_CODE(global_associated_ue_info.emplace().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_event_trigger_format2_s

OCUDUASN_CODE e2sm_llc_event_trigger_format2_s::pack(bit_ref& bref) const
{
  if (report_period < 1 or report_period > 65535) {
    log_error("Reporting period {} is outside 1..65535", report_period);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_preamble(bref, {associated_ue_info.has_value()}));
  HANDLE_CODE(pack_constrained_whole_number<uint32_t>(bref, report_period, 1, 65535, true));
  if (associated_ue_info.has_value()) {
    HANDLE_CODE(associated_ue_info->pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_llc_event_trigger_format2_s::unpack(cbit_ref& bref)
{
  bool ext = false, ue_info_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&ue_info_present}));
  HANDLE_CODE(unpack_constrained_whole_number<uint32_t>(report_period, bref, 1, 65535, true));
  associated_ue_info.reset();
  if (ue_info_present) {
    HANDLE_CODE(associated_ue_info.emplace().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_event_trigger_s

OCUDUASN_CODE e2sm_llc_event_trigger_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_index(bref, ric_event_trigger_formats.index(), 2));
  return std::visit([&bref](const auto& format) { return format.pack(bref); }, ric_event_trigger_formats);
}

OCUDUASN_CODE e2sm_llc_event_trigger_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 2));
  if (index == 0) {
    HANDLE_CODE(ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>().unpack(bref));
  } else {
    HANDLE_CODE(ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format2_s>().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_action_definition_format1_s

OCUDUASN_CODE e2sm_llc_action_definition_format1_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_index(bref, lower_layers_info_type, 2);
}

OCUDUASN_CODE e2sm_llc_action_definition_format1_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_index(lower_layers_info_type, bref, 2));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_action_definition_format2_s

OCUDUASN_CODE e2sm_llc_action_definition_format2_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_enum_list(bref, meas_to_report_list, 1, maxnoof_meass_to_report, 4);
}

OCUDUASN_CODE e2sm_llc_action_definition_format2_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t nof_items = 0;
  HANDLE_CODE(unpack_length(nof_items, bref, 1U, maxnoof_meass_to_report, true));
  if (nof_items > bits_left(bref)) {
    log_error("List of {} measurements exceeds the encoding", nof_items);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  meas_to_report_list.resize(nof_items);
  for (auto& item : meas_to_report_list) {
    bool item_ext = false;
    HANDLE_CODE(unpack_preamble(item_ext, bref));
    HANDLE_CODE(unpack_index(item, bref, 4));
    HANDLE_CODE(skip_ext_additions(bref, item_ext));
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_action_definition_s

OCUDUASN_CODE e2sm_llc_action_definition_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_i64(bref, ric_style_type));
  HANDLE_CODE(pack_index(bref, ric_action_definition_formats.index(), 2));
  return std::visit([&bref](const auto& format) { return format.pack(bref); }, ric_action_definition_formats);
}

OCUDUASN_CODE e2sm_llc_action_definition_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_i64(ric_style_type, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 2));
  if (index == 0) {
    HANDLE_CODE(ric_action_definition_formats.emplace<e2sm_llc_action_definition_format1_s>().unpack(bref));
  } else {
    HANDLE_CODE(ric_action_definition_formats.emplace<e2sm_llc_action_definition_format2_s>().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ind_hdr_s

OCUDUASN_CODE e2sm_llc_ind_hdr_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  // Indication header format 1 is the one alternative.
  HANDLE_CODE(pack_index(bref, 0U, 1));
  HANDLE_CODE(pack_preamble(bref, {ric_event_trigger_condition_id.has_value()}));
  if (ric_event_trigger_condition_id.has_value()) {
    HANDLE_CODE(pack_root_int(bref, *ric_event_trigger_condition_id, 1, 65535));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_llc_ind_hdr_s::unpack(cbit_ref& bref)
{
  bool ext = false, format_ext = false, condition_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 1));
  HANDLE_CODE(unpack_preamble(format_ext, bref, {&condition_present}));
  ric_event_trigger_condition_id.reset();
  if (condition_present) {
    HANDLE_CODE(unpack_root_int(ric_event_trigger_condition_id.emplace(), bref, 1, 65535));
  }
  HANDLE_CODE(skip_ext_additions(bref, format_ext));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ind_msg_format1_s

OCUDUASN_CODE e2sm_llc_ind_msg_format1_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(slot_time_stamp.pack(bref));
  HANDLE_CODE(pack_index(bref, lower_layers_info_type.index(), 2));
  return std::visit([&bref](const auto& info) { return info.pack(bref); }, lower_layers_info_type);
}

OCUDUASN_CODE e2sm_llc_ind_msg_format1_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(slot_time_stamp.unpack(bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 2));
  if (index == 0) {
    HANDLE_CODE(lower_layers_info_type.emplace<srs_s>().unpack(bref));
  } else {
    HANDLE_CODE(lower_layers_info_type.emplace<csi_s>().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// lower_layers_meas_item_s

OCUDUASN_CODE lower_layers_meas_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(slot_time_stamp.pack(bref));
  HANDLE_CODE(pack_index(bref, lower_layers_meas_type.index(), 4));
  switch (lower_layers_meas_type.index()) {
    case 0:
      return std::get<dl_rlc_buffer_status_s>(lower_layers_meas_type).pack(bref);
    case 1:
      return std::get<dl_pdcp_buffer_status_s>(lower_layers_meas_type).pack(bref);
    case 2:
      return std::get<dl_harq_statistics_s>(lower_layers_meas_type).pack(bref);
    default:
      // The slot time stamp alternative is NULL.
      return OCUDUASN_SUCCESS;
  }
}

OCUDUASN_CODE lower_layers_meas_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(slot_time_stamp.unpack(bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 4));
  switch (index) {
    case 0:
      HANDLE_CODE(lower_layers_meas_type.emplace<dl_rlc_buffer_status_s>().unpack(bref));
      break;
    case 1:
      HANDLE_CODE(lower_layers_meas_type.emplace<dl_pdcp_buffer_status_s>().unpack(bref));
      break;
    case 2:
      HANDLE_CODE(lower_layers_meas_type.emplace<dl_harq_statistics_s>().unpack(bref));
      break;
    default:
      lower_layers_meas_type.emplace<slot_time_stamp_meas_s>();
      break;
  }
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ind_msg_format2_s

OCUDUASN_CODE e2sm_llc_ind_msg_format2_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, lower_layers_meas_list, 1, maxnoof_meass);
}

OCUDUASN_CODE e2sm_llc_ind_msg_format2_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(lower_layers_meas_list, bref, 1, maxnoof_meass));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ind_msg_s

OCUDUASN_CODE e2sm_llc_ind_msg_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_index(bref, ric_ind_msg_formats.index(), 2));
  return std::visit([&bref](const auto& format) { return format.pack(bref); }, ric_ind_msg_formats);
}

OCUDUASN_CODE e2sm_llc_ind_msg_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 2));
  if (index == 0) {
    HANDLE_CODE(ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format1_s>().unpack(bref));
  } else {
    HANDLE_CODE(ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format2_s>().unpack(bref));
  }
  return skip_ext_additions(bref, ext);
}

// lc_cont_by_near_rt_ric_item_s

OCUDUASN_CODE lc_cont_by_near_rt_ric_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_root_int(bref, lc_id, 1, 32));
  return start_slot_num.pack(bref);
}

OCUDUASN_CODE lc_cont_by_near_rt_ric_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_root_int(lc_id, bref, 1, 32));
  HANDLE_CODE(start_slot_num.unpack(bref));
  return skip_ext_additions(bref, ext);
}

// lc_ue_id_item_s

OCUDUASN_CODE lc_ue_id_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(asn1::pack(bref, ue_id));
  HANDLE_CODE(pack_list(bref, lc_cont_by_near_rt_ric_to_add_list, 1, maxnoof_lcs));
  return pack_list(bref, lc_cont_by_near_rt_ric_to_rel_list, 1, maxnoof_lcs);
}

OCUDUASN_CODE lc_ue_id_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(asn1::unpack(ue_id, bref));
  HANDLE_CODE(unpack_list(lc_cont_by_near_rt_ric_to_add_list, bref, 1, maxnoof_lcs));
  HANDLE_CODE(unpack_list(lc_cont_by_near_rt_ric_to_rel_list, bref, 1, maxnoof_lcs));
  return skip_ext_additions(bref, ext);
}

// lc_handling_ctrl_s

OCUDUASN_CODE lc_handling_ctrl_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  return pack_list(bref, lc_ue_id_list, 1, maxnoof_ue_id);
}

OCUDUASN_CODE lc_handling_ctrl_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_list(lc_ue_id_list, bref, 1, maxnoof_ue_id));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ctrl_hdr_s

OCUDUASN_CODE e2sm_llc_ctrl_hdr_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  // Control header format 1 is the one alternative.
  HANDLE_CODE(pack_index(bref, 0U, 1));
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_i64(bref, ric_style_type));
  return pack_root_int(bref, ric_ctrl_action_id, 1, 65535);
}

OCUDUASN_CODE e2sm_llc_ctrl_hdr_s::unpack(cbit_ref& bref)
{
  bool ext = false, format_ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 1));
  HANDLE_CODE(unpack_preamble(format_ext, bref));
  HANDLE_CODE(unpack_i64(ric_style_type, bref));
  HANDLE_CODE(unpack_root_int(ric_ctrl_action_id, bref, 1, 65535));
  HANDLE_CODE(skip_ext_additions(bref, format_ext));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ctrl_msg_s

OCUDUASN_CODE e2sm_llc_ctrl_msg_s::pack(bit_ref& bref) const
{
  if (ctrl_type != ctrl_type_e::lc_handling_ctrl) {
    log_error("The DL scheduling control of E2SM-LLC is not coded");
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_preamble(bref));
  // Control message format 1 is the one alternative.
  HANDLE_CODE(pack_index(bref, 0U, 1));
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_index(bref, ctrl_type, 2));
  return lc_handling_ctrl.pack(bref);
}

OCUDUASN_CODE e2sm_llc_ctrl_msg_s::unpack(cbit_ref& bref)
{
  bool ext = false, format_ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 1));
  HANDLE_CODE(unpack_preamble(format_ext, bref));
  HANDLE_CODE(unpack_index(ctrl_type, bref, 2));
  lc_handling_ctrl.lc_ue_id_list.clear();
  if (ctrl_type != ctrl_type_e::lc_handling_ctrl) {
    return OCUDUASN_SUCCESS;
  }
  HANDLE_CODE(lc_handling_ctrl.unpack(bref));
  HANDLE_CODE(skip_ext_additions(bref, format_ext));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ctrl_outcome_s

OCUDUASN_CODE e2sm_llc_ctrl_outcome_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  // Control outcome format 1 is the one alternative; logicalChannelHandling is the first of its control types.
  HANDLE_CODE(pack_index(bref, 0U, 1));
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_index(bref, 0U, 2));
  HANDLE_CODE(bref.align_bytes_zero());
  return bref.pack_bytes(ocudu::span<const uint8_t>{received_timestamp});
}

OCUDUASN_CODE e2sm_llc_ctrl_outcome_s::unpack(cbit_ref& bref)
{
  bool ext = false, format_ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_index(index, bref, 1));
  HANDLE_CODE(unpack_preamble(format_ext, bref));
  HANDLE_CODE(unpack_index(index, bref, 2));
  if (index != 0) {
    log_error("The outcome of the DL scheduling control of E2SM-LLC is not coded");
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  HANDLE_CODE(bref.align_bytes());
  HANDLE_CODE(bref.unpack_bytes(ocudu::span<uint8_t>{received_timestamp}));
  HANDLE_CODE(skip_ext_additions(bref, format_ext));
  return skip_ext_additions(bref, ext);
}

// ran_function_definition_event_trigger_style_item_s

OCUDUASN_CODE ran_function_definition_event_trigger_style_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_i64(bref, ric_event_trigger_style_type));
  HANDLE_CODE(pack_name(bref, ric_event_trigger_style_name));
  return pack_i64(bref, ric_event_trigger_format_type);
}

OCUDUASN_CODE ran_function_definition_event_trigger_style_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_i64(ric_event_trigger_style_type, bref));
  HANDLE_CODE(unpack_name(ric_event_trigger_style_name, bref));
  HANDLE_CODE(unpack_i64(ric_event_trigger_format_type, bref));
  return skip_ext_additions(bref, ext);
}

// ran_function_definition_report_item_s

OCUDUASN_CODE ran_function_definition_report_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_i64(bref, ric_report_style_type));
  HANDLE_CODE(pack_name(bref, ric_report_style_name));
  HANDLE_CODE(pack_i64(bref, ric_supported_event_trigger_style_type));
  HANDLE_CODE(pack_i64(bref, ric_report_action_format_type));
  HANDLE_CODE(pack_i64(bref, ric_ind_hdr_format_type));
  return pack_i64(bref, ric_ind_msg_format_type);
}

OCUDUASN_CODE ran_function_definition_report_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_i64(ric_report_style_type, bref));
  HANDLE_CODE(unpack_name(ric_report_style_name, bref));
  HANDLE_CODE(unpack_i64(ric_supported_event_trigger_style_type, bref));
  HANDLE_CODE(unpack_i64(ric_report_action_format_type, bref));
  HANDLE_CODE(unpack_i64(ric_ind_hdr_format_type, bref));
  HANDLE_CODE(unpack_i64(ric_ind_msg_format_type, bref));
  return skip_ext_additions(bref, ext);
}

// ran_function_definition_ctrl_action_item_s

OCUDUASN_CODE ran_function_definition_ctrl_action_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref));
  HANDLE_CODE(pack_root_int(bref, ric_ctrl_action_id, 1, 65535));
  return pack_name(bref, ric_ctrl_action_name);
}

OCUDUASN_CODE ran_function_definition_ctrl_action_item_s::unpack(cbit_ref& bref)
{
  bool ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref));
  HANDLE_CODE(unpack_root_int(ric_ctrl_action_id, bref, 1, 65535));
  HANDLE_CODE(unpack_name(ric_ctrl_action_name, bref));
  return skip_ext_additions(bref, ext);
}

// ran_function_definition_ctrl_item_s

OCUDUASN_CODE ran_function_definition_ctrl_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(bref, {not ric_ctrl_action_list.empty(), ric_call_process_id_format_type.has_value()}));
  HANDLE_CODE(pack_i64(bref, ric_ctrl_style_type));
  HANDLE_CODE(pack_name(bref, ric_ctrl_style_name));
  if (not ric_ctrl_action_list.empty()) {
    HANDLE_CODE(pack_list(bref, ric_ctrl_action_list, 1, maxnoof_ctrl_action));
  }
  HANDLE_CODE(pack_i64(bref, ric_ctrl_hdr_format_type));
  HANDLE_CODE(pack_i64(bref, ric_ctrl_msg_format_type));
  if (ric_call_process_id_format_type.has_value()) {
    HANDLE_CODE(pack_i64(bref, *ric_call_process_id_format_type));
  }
  return pack_i64(bref, ric_ctrl_outcome_format_type);
}

OCUDUASN_CODE ran_function_definition_ctrl_item_s::unpack(cbit_ref& bref)
{
  bool ext = false, actions_present = false, call_process_present = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&actions_present, &call_process_present}));
  HANDLE_CODE(unpack_i64(ric_ctrl_style_type, bref));
  HANDLE_CODE(unpack_name(ric_ctrl_style_name, bref));
  ric_ctrl_action_list.clear();
  if (actions_present) {
    HANDLE_CODE(unpack_list(ric_ctrl_action_list, bref, 1, maxnoof_ctrl_action));
  }
  HANDLE_CODE(unpack_i64(ric_ctrl_hdr_format_type, bref));
  HANDLE_CODE(unpack_i64(ric_ctrl_msg_format_type, bref));
  ric_call_process_id_format_type.reset();
  if (call_process_present) {
    HANDLE_CODE(unpack_i64(ric_call_process_id_format_type.emplace(), bref));
  }
  HANDLE_CODE(unpack_i64(ric_ctrl_outcome_format_type, bref));
  return skip_ext_additions(bref, ext);
}

// e2sm_llc_ran_function_definition_s

OCUDUASN_CODE e2sm_llc_ran_function_definition_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_preamble(
      bref,
      {not ric_event_trigger_style_list.empty(), not ric_report_style_list.empty(), not ric_ctrl_style_list.empty()}));
  HANDLE_CODE(asn1::pack(bref, ran_function_name));
  // Each list is the one element of a SEQUENCE.
  if (not ric_event_trigger_style_list.empty()) {
    HANDLE_CODE(pack_preamble(bref));
    HANDLE_CODE(pack_list(bref, ric_event_trigger_style_list, 1, maxnoof_ric_styles));
  }
  if (not ric_report_style_list.empty()) {
    HANDLE_CODE(pack_preamble(bref));
    HANDLE_CODE(pack_list(bref, ric_report_style_list, 1, maxnoof_ric_styles));
  }
  if (not ric_ctrl_style_list.empty()) {
    HANDLE_CODE(pack_preamble(bref));
    HANDLE_CODE(pack_list(bref, ric_ctrl_style_list, 1, maxnoof_ric_styles));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_llc_ran_function_definition_s::unpack(cbit_ref& bref)
{
  bool ext = false, event_trigger_present = false, report_present = false, ctrl_present = false, list_ext = false;
  HANDLE_CODE(unpack_preamble(ext, bref, {&event_trigger_present, &report_present, &ctrl_present}));
  HANDLE_CODE(asn1::unpack(ran_function_name, bref));
  ric_event_trigger_style_list.clear();
  if (event_trigger_present) {
    HANDLE_CODE(unpack_preamble(list_ext, bref));
    HANDLE_CODE(unpack_list(ric_event_trigger_style_list, bref, 1, maxnoof_ric_styles));
    HANDLE_CODE(skip_ext_additions(bref, list_ext));
  }
  ric_report_style_list.clear();
  if (report_present) {
    HANDLE_CODE(unpack_preamble(list_ext, bref));
    HANDLE_CODE(unpack_list(ric_report_style_list, bref, 1, maxnoof_ric_styles));
    HANDLE_CODE(skip_ext_additions(bref, list_ext));
  }
  ric_ctrl_style_list.clear();
  if (ctrl_present) {
    HANDLE_CODE(unpack_preamble(list_ext, bref));
    HANDLE_CODE(unpack_list(ric_ctrl_style_list, bref, 1, maxnoof_ric_styles));
    HANDLE_CODE(skip_ext_additions(bref, list_ext));
  }
  return skip_ext_additions(bref, ext);
}
