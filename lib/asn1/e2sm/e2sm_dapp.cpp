// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/asn1/e2sm/e2sm_dapp.h"
#include "ocudu/asn1/asn1_per.h"

using namespace asn1;
using namespace asn1::e2sm_dapp;

namespace {

/// Largest number of extension additions that is skipped in one SEQUENCE.
constexpr uint32_t max_nof_ext_additions = 1024;

/// Packs the extension bit of a SEQUENCE. A value with extension additions cannot be packed, since none is defined.
OCUDUASN_CODE pack_ext_bit(bit_ref& bref, bool ext)
{
  if (ext) {
    log_error("E2SM-DAPP defines no extension additions to pack");
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  return bref.pack(0, 1);
}

/// Skips the extension additions of a SEQUENCE, as per X.691 - Section 19.7 to 19.9.
OCUDUASN_CODE skip_ext_additions(cbit_ref& bref)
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

/// Packs an INTEGER (0..4294967295, ...) within its root.
OCUDUASN_CODE pack_id(bit_ref& bref, uint64_t id)
{
  if (id > max_e2sm_dapp_id) {
    log_error("Identifier {} is above {}", id, max_e2sm_dapp_id);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(bref.pack(0, 1));
  return pack_constrained_whole_number<uint64_t>(bref, id, 0, max_e2sm_dapp_id, true);
}

/// Unpacks an INTEGER (0..4294967295, ...). A value outside the root is refused, since no user of it holds one.
OCUDUASN_CODE unpack_id(uint64_t& id, cbit_ref& bref)
{
  bool out_of_root = false;
  HANDLE_CODE(bref.unpack(out_of_root, 1));
  if (out_of_root) {
    log_error("Identifier outside 0..{}", max_e2sm_dapp_id);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  return unpack_constrained_whole_number<uint64_t>(id, bref, 0, max_e2sm_dapp_id, true);
}

/// Packs an INTEGER (0..255, ...) within its root.
OCUDUASN_CODE pack_node_type(bit_ref& bref, uint8_t node_type)
{
  HANDLE_CODE(bref.pack(0, 1));
  return pack_constrained_whole_number<uint8_t>(bref, node_type, 0, 255, true);
}

OCUDUASN_CODE unpack_node_type(uint8_t& node_type, cbit_ref& bref)
{
  bool out_of_root = false;
  HANDLE_CODE(bref.unpack(out_of_root, 1));
  if (out_of_root) {
    log_error("Node type outside 0..255");
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  return unpack_constrained_whole_number<uint8_t>(node_type, bref, 0, 255, true);
}

/// Packs an unconstrained INTEGER (Timestamp, SequenceId, RIC-Style-Type, RIC-Format-Type).
OCUDUASN_CODE pack_i64(bit_ref& bref, int64_t n)
{
  return pack_unconstrained_integer<int64_t>(bref, n, false, true);
}

OCUDUASN_CODE unpack_i64(int64_t& n, cbit_ref& bref)
{
  return unpack_unconstrained_integer<int64_t>(n, bref, false, true);
}

/// Returns true for the characters of PrintableString, as per X.680 - Section 41.4.
bool is_printable_char(char c)
{
  if ((c >= 'A' and c <= 'Z') or (c >= 'a' and c <= 'z') or (c >= '0' and c <= '9')) {
    return true;
  }
  switch (c) {
    case ' ':
    case '\'':
    case '(':
    case ')':
    case '+':
    case ',':
    case '-':
    case '.':
    case '/':
    case ':':
    case '=':
    case '?':
      return true;
    default:
      return false;
  }
}

/// Packs a PrintableString (SIZE(1..UB, ...)) within its root, after checking its size and alphabet.
template <uint32_t UB>
OCUDUASN_CODE pack_name(bit_ref& bref, const printable_string<1, UB, true, true>& name)
{
  std::string str = name.to_string();
  if (str.empty() or str.size() > UB) {
    log_error("PrintableString of {} characters is outside 1..{}", str.size(), UB);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  for (char c : str) {
    if (not is_printable_char(c)) {
      log_error("Character {:#x} is not in the PrintableString alphabet", static_cast<unsigned>(c) & 0xffU);
      return OCUDUASN_ERROR_ENCODE_FAIL;
    }
  }
  return name.pack(bref);
}

template <uint32_t UB>
OCUDUASN_CODE unpack_name(printable_string<1, UB, true, true>& name, cbit_ref& bref)
{
  HANDLE_CODE(name.unpack(bref));
  if (name.size() == 0 or name.size() > UB) {
    log_error("PrintableString of {} characters is outside 1..{}", name.size(), UB);
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE pack_subscriptions(bit_ref& bref, const dapp_e3_subscription_list_l& list)
{
  if (list.size() > maxnoof_dapps) {
    log_error("dApp E3 subscription list of {} items is above {}", list.size(), maxnoof_dapps);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_length(bref, list.size(), 0U, static_cast<uint32_t>(maxnoof_dapps), true));
  for (const auto& item : list) {
    HANDLE_CODE(item.pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE unpack_subscriptions(dapp_e3_subscription_list_l& list, cbit_ref& bref)
{
  uint32_t nof_items = 0;
  HANDLE_CODE(unpack_length(nof_items, bref, 0U, static_cast<uint32_t>(maxnoof_dapps), true));
  list.resize(nof_items);
  for (auto& item : list) {
    HANDLE_CODE(item.unpack(bref));
  }
  return OCUDUASN_SUCCESS;
}

/// Packs the extension bit and the index of an extensible CHOICE of \c nof_formats root alternatives.
OCUDUASN_CODE pack_format_index(bit_ref& bref, uint32_t index, uint32_t nof_formats)
{
  if (index >= nof_formats) {
    log_error("No format is set");
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(bref.pack(0, 1));
  return pack_constrained_whole_number<uint32_t>(bref, index, 0, nof_formats - 1, true);
}

/// Unpacks the extension bit and the index of an extensible CHOICE. A format outside the root is refused.
OCUDUASN_CODE unpack_format_index(uint32_t& index, cbit_ref& bref, uint32_t nof_formats)
{
  bool out_of_root = false;
  HANDLE_CODE(bref.unpack(out_of_root, 1));
  if (out_of_root) {
    log_error("Unknown format of an E2SM-DAPP element");
    return OCUDUASN_ERROR_DECODE_FAIL;
  }
  return unpack_constrained_whole_number<uint32_t>(index, bref, 0, nof_formats - 1, true);
}

/// Packs the data-size and data of the indication and control messages.
OCUDUASN_CODE pack_payload(bit_ref& bref, bool ext, uint16_t data_size, const payload_octstring& data)
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_integer<uint16_t>(bref, data_size, 0, 32768, false, true));
  return data.pack(bref);
}

OCUDUASN_CODE unpack_payload(bool& ext, uint16_t& data_size, payload_octstring& data, cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(unpack_integer<uint16_t>(data_size, bref, 0, 32768, false, true));
  HANDLE_CODE(data.unpack(bref));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

/// Node identity and stamps that both indication header formats end with.
template <class Hdr>
OCUDUASN_CODE pack_node_and_stamps(bit_ref& bref, const Hdr& hdr)
{
  HANDLE_CODE(pack_node_type(bref, hdr.node_type));
  HANDLE_CODE(hdr.node_plmn_id.pack(bref));
  HANDLE_CODE(pack_id(bref, hdr.node_nb_id));
  if (hdr.node_cu_du_id_present) {
    HANDLE_CODE(pack_id(bref, hdr.node_cu_du_id));
  }
  if (hdr.timestamp_present) {
    HANDLE_CODE(pack_i64(bref, hdr.timestamp));
  }
  if (hdr.sequence_id_present) {
    HANDLE_CODE(pack_i64(bref, hdr.sequence_id));
  }
  return OCUDUASN_SUCCESS;
}

template <class Hdr>
OCUDUASN_CODE unpack_node_and_stamps(Hdr& hdr, cbit_ref& bref)
{
  HANDLE_CODE(unpack_node_type(hdr.node_type, bref));
  HANDLE_CODE(hdr.node_plmn_id.unpack(bref));
  HANDLE_CODE(unpack_id(hdr.node_nb_id, bref));
  if (hdr.node_cu_du_id_present) {
    HANDLE_CODE(unpack_id(hdr.node_cu_du_id, bref));
  }
  if (hdr.timestamp_present) {
    HANDLE_CODE(unpack_i64(hdr.timestamp, bref));
  }
  if (hdr.sequence_id_present) {
    HANDLE_CODE(unpack_i64(hdr.sequence_id, bref));
  }
  if (hdr.ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    hdr.ext = false;
  }
  return OCUDUASN_SUCCESS;
}

template <class Hdr>
bool equal_node_and_stamps(const Hdr& lhs, const Hdr& rhs)
{
  return lhs.node_type == rhs.node_type and lhs.node_plmn_id.to_bytes() == rhs.node_plmn_id.to_bytes() and
         lhs.node_nb_id == rhs.node_nb_id and lhs.node_cu_du_id_present == rhs.node_cu_du_id_present and
         (not lhs.node_cu_du_id_present or lhs.node_cu_du_id == rhs.node_cu_du_id) and
         lhs.timestamp_present == rhs.timestamp_present and
         (not lhs.timestamp_present or lhs.timestamp == rhs.timestamp) and
         lhs.sequence_id_present == rhs.sequence_id_present and
         (not lhs.sequence_id_present or lhs.sequence_id == rhs.sequence_id);
}

} // namespace

// payload_octstring

OCUDUASN_CODE payload_octstring::pack(bit_ref& bref) const
{
  if (empty() or size() > static_cast<size_t>(max_e2sm_dapp_ind_msg_size)) {
    log_error("Payload of {} octets is outside 1..{}", size(), max_e2sm_dapp_ind_msg_size);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(pack_length(bref, static_cast<uint32_t>(size()), 1U, 32768U, true));
  HANDLE_CODE(bref.align_bytes_zero());
  return bref.pack_bytes(ocudu::span<const uint8_t>{data(), size()});
}

OCUDUASN_CODE payload_octstring::unpack(cbit_ref& bref)
{
  uint32_t len = 0;
  HANDLE_CODE(unpack_length(len, bref, 1U, 32768U, true));
  HANDLE_CODE(bref.align_bytes());
  // The octets are checked to be there before they are allocated.
  cbit_ref probe = bref;
  HANDLE_CODE(probe.advance_bytes(len));
  resize(len);
  return bref.unpack_bytes(ocudu::span<uint8_t>{data(), size()});
}

// ran_function_name_s

OCUDUASN_CODE ran_function_name_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(ran_function_instance_present, 1));
  HANDLE_CODE(pack_name(bref, ran_function_short_name));
  HANDLE_CODE(pack_name(bref, ran_function_e2sm_o_id));
  HANDLE_CODE(pack_name(bref, ran_function_description));
  if (ran_function_instance_present) {
    HANDLE_CODE(pack_i64(bref, ran_function_instance));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE ran_function_name_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(ran_function_instance_present, 1));
  HANDLE_CODE(unpack_name(ran_function_short_name, bref));
  HANDLE_CODE(unpack_name(ran_function_e2sm_o_id, bref));
  HANDLE_CODE(unpack_name(ran_function_description, bref));
  if (ran_function_instance_present) {
    HANDLE_CODE(unpack_i64(ran_function_instance, bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

bool ran_function_name_s::operator==(const ran_function_name_s& other) const
{
  return ran_function_short_name.to_string() == other.ran_function_short_name.to_string() and
         ran_function_e2sm_o_id.to_string() == other.ran_function_e2sm_o_id.to_string() and
         ran_function_description.to_string() == other.ran_function_description.to_string() and
         ran_function_instance_present == other.ran_function_instance_present and
         (not ran_function_instance_present or ran_function_instance == other.ran_function_instance);
}

// e2sm_dapp_event_trigger_s

OCUDUASN_CODE e2sm_dapp_event_trigger_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  return pack_format_index(bref, 0, 1);
}

OCUDUASN_CODE e2sm_dapp_event_trigger_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 1));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// e2sm_dapp_action_definition_s

OCUDUASN_CODE e2sm_dapp_action_definition_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_i64(bref, ric_style_type));
  return pack_format_index(bref, 0, 1);
}

OCUDUASN_CODE e2sm_dapp_action_definition_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(unpack_i64(ric_style_type, bref));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 1));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// dapp_e3_subscription_item_s

OCUDUASN_CODE dapp_e3_subscription_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_id(bref, dapp_id));
  HANDLE_CODE(pack_length(bref,
                          static_cast<uint32_t>(subscribed_e3_ran_functions.size()),
                          1U,
                          static_cast<uint32_t>(maxnoof_subscribed_e3_ran_functions),
                          true));
  for (uint64_t ran_function : subscribed_e3_ran_functions) {
    HANDLE_CODE(pack_id(bref, ran_function));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE dapp_e3_subscription_item_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(unpack_id(dapp_id, bref));
  uint32_t nof_functions = 0;
  HANDLE_CODE(unpack_length(nof_functions, bref, 1U, static_cast<uint32_t>(maxnoof_subscribed_e3_ran_functions), true));
  subscribed_e3_ran_functions.resize(nof_functions);
  for (uint64_t& ran_function : subscribed_e3_ran_functions) {
    HANDLE_CODE(unpack_id(ran_function, bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// ran_function_definition_report_item_s

OCUDUASN_CODE ran_function_definition_report_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(dapp_e3_subscriptions_present, 1));
  HANDLE_CODE(pack_i64(bref, ric_report_style_type));
  HANDLE_CODE(pack_name(bref, ric_report_style_name));
  HANDLE_CODE(pack_i64(bref, ric_ind_hdr_format_type));
  HANDLE_CODE(pack_i64(bref, ric_ind_msg_format_type));
  if (dapp_e3_subscriptions_present) {
    HANDLE_CODE(pack_subscriptions(bref, dapp_e3_subscriptions));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE ran_function_definition_report_item_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(dapp_e3_subscriptions_present, 1));
  HANDLE_CODE(unpack_i64(ric_report_style_type, bref));
  HANDLE_CODE(unpack_name(ric_report_style_name, bref));
  HANDLE_CODE(unpack_i64(ric_ind_hdr_format_type, bref));
  HANDLE_CODE(unpack_i64(ric_ind_msg_format_type, bref));
  if (dapp_e3_subscriptions_present) {
    HANDLE_CODE(unpack_subscriptions(dapp_e3_subscriptions, bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

bool ran_function_definition_report_item_s::operator==(const ran_function_definition_report_item_s& other) const
{
  return ric_report_style_type == other.ric_report_style_type and
         ric_report_style_name.to_string() == other.ric_report_style_name.to_string() and
         ric_ind_hdr_format_type == other.ric_ind_hdr_format_type and
         ric_ind_msg_format_type == other.ric_ind_msg_format_type and
         dapp_e3_subscriptions_present == other.dapp_e3_subscriptions_present and
         (not dapp_e3_subscriptions_present or dapp_e3_subscriptions == other.dapp_e3_subscriptions);
}

// ran_function_definition_ctrl_item_s

OCUDUASN_CODE ran_function_definition_ctrl_item_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(dapp_e3_subscriptions_present, 1));
  HANDLE_CODE(pack_i64(bref, ric_ctrl_style_type));
  HANDLE_CODE(pack_name(bref, ric_ctrl_style_name));
  HANDLE_CODE(pack_i64(bref, ric_ctrl_hdr_format_type));
  HANDLE_CODE(pack_i64(bref, ric_ctrl_msg_format_type));
  HANDLE_CODE(pack_i64(bref, ric_ctrl_outcome_format_type));
  if (dapp_e3_subscriptions_present) {
    HANDLE_CODE(pack_subscriptions(bref, dapp_e3_subscriptions));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE ran_function_definition_ctrl_item_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(dapp_e3_subscriptions_present, 1));
  HANDLE_CODE(unpack_i64(ric_ctrl_style_type, bref));
  HANDLE_CODE(unpack_name(ric_ctrl_style_name, bref));
  HANDLE_CODE(unpack_i64(ric_ctrl_hdr_format_type, bref));
  HANDLE_CODE(unpack_i64(ric_ctrl_msg_format_type, bref));
  HANDLE_CODE(unpack_i64(ric_ctrl_outcome_format_type, bref));
  if (dapp_e3_subscriptions_present) {
    HANDLE_CODE(unpack_subscriptions(dapp_e3_subscriptions, bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

bool ran_function_definition_ctrl_item_s::operator==(const ran_function_definition_ctrl_item_s& other) const
{
  return ric_ctrl_style_type == other.ric_ctrl_style_type and
         ric_ctrl_style_name.to_string() == other.ric_ctrl_style_name.to_string() and
         ric_ctrl_hdr_format_type == other.ric_ctrl_hdr_format_type and
         ric_ctrl_msg_format_type == other.ric_ctrl_msg_format_type and
         ric_ctrl_outcome_format_type == other.ric_ctrl_outcome_format_type and
         dapp_e3_subscriptions_present == other.dapp_e3_subscriptions_present and
         (not dapp_e3_subscriptions_present or dapp_e3_subscriptions == other.dapp_e3_subscriptions);
}

// ran_function_definition_event_trigger_s

OCUDUASN_CODE ran_function_definition_event_trigger_s::pack(bit_ref& bref) const
{
  return pack_ext_bit(bref, ext);
}

OCUDUASN_CODE ran_function_definition_event_trigger_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// ran_function_definition_report_s

OCUDUASN_CODE ran_function_definition_report_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  if (ric_report_style_list.size() == 0 or ric_report_style_list.size() > maxnoof_dapp_report_styles) {
    log_error(
        "Report style list of {} items is outside 1..{}", ric_report_style_list.size(), maxnoof_dapp_report_styles);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  HANDLE_CODE(
      pack_length(bref, ric_report_style_list.size(), 1U, static_cast<uint32_t>(maxnoof_dapp_report_styles), true));
  for (const auto& item : ric_report_style_list) {
    HANDLE_CODE(item.pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE ran_function_definition_report_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t nof_items = 0;
  HANDLE_CODE(unpack_length(nof_items, bref, 1U, static_cast<uint32_t>(maxnoof_dapp_report_styles), true));
  ric_report_style_list.resize(nof_items);
  for (auto& item : ric_report_style_list) {
    HANDLE_CODE(item.unpack(bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// ran_function_definition_ctrl_s

OCUDUASN_CODE ran_function_definition_ctrl_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  if (ric_ctrl_style_list.size() != maxnoof_dapp_control_styles) {
    log_error("Control style list of {} items is not of {}", ric_ctrl_style_list.size(), maxnoof_dapp_control_styles);
    return OCUDUASN_ERROR_ENCODE_FAIL;
  }
  // SIZE(1..1) takes no length.
  for (const auto& item : ric_ctrl_style_list) {
    HANDLE_CODE(item.pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE ran_function_definition_ctrl_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  ric_ctrl_style_list.resize(maxnoof_dapp_control_styles);
  for (auto& item : ric_ctrl_style_list) {
    HANDLE_CODE(item.unpack(bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// e2sm_dapp_ran_function_definition_s

OCUDUASN_CODE e2sm_dapp_ran_function_definition_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(ran_function_definition_event_trigger_present, 1));
  HANDLE_CODE(bref.pack(ran_function_definition_report_present, 1));
  HANDLE_CODE(bref.pack(ran_function_definition_ctrl_present, 1));
  HANDLE_CODE(ran_function_name.pack(bref));
  if (ran_function_definition_event_trigger_present) {
    HANDLE_CODE(ran_function_definition_event_trigger.pack(bref));
  }
  if (ran_function_definition_report_present) {
    HANDLE_CODE(ran_function_definition_report.pack(bref));
  }
  if (ran_function_definition_ctrl_present) {
    HANDLE_CODE(ran_function_definition_ctrl.pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_dapp_ran_function_definition_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(ran_function_definition_event_trigger_present, 1));
  HANDLE_CODE(bref.unpack(ran_function_definition_report_present, 1));
  HANDLE_CODE(bref.unpack(ran_function_definition_ctrl_present, 1));
  HANDLE_CODE(ran_function_name.unpack(bref));
  if (ran_function_definition_event_trigger_present) {
    HANDLE_CODE(ran_function_definition_event_trigger.unpack(bref));
  }
  if (ran_function_definition_report_present) {
    HANDLE_CODE(ran_function_definition_report.unpack(bref));
  }
  if (ran_function_definition_ctrl_present) {
    HANDLE_CODE(ran_function_definition_ctrl.unpack(bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

bool e2sm_dapp_ran_function_definition_s::operator==(const e2sm_dapp_ran_function_definition_s& other) const
{
  return ran_function_name == other.ran_function_name and
         ran_function_definition_event_trigger_present == other.ran_function_definition_event_trigger_present and
         ran_function_definition_report_present == other.ran_function_definition_report_present and
         (not ran_function_definition_report_present or
          ran_function_definition_report == other.ran_function_definition_report) and
         ran_function_definition_ctrl_present == other.ran_function_definition_ctrl_present and
         (not ran_function_definition_ctrl_present or
          ran_function_definition_ctrl == other.ran_function_definition_ctrl);
}

// e2sm_dapp_ind_hdr_format1_s

OCUDUASN_CODE e2sm_dapp_ind_hdr_format1_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(node_cu_du_id_present, 1));
  HANDLE_CODE(bref.pack(timestamp_present, 1));
  HANDLE_CODE(bref.pack(sequence_id_present, 1));
  HANDLE_CODE(pack_id(bref, ran_function_id));
  HANDLE_CODE(pack_id(bref, dapp_id));
  return pack_node_and_stamps(bref, *this);
}

OCUDUASN_CODE e2sm_dapp_ind_hdr_format1_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(node_cu_du_id_present, 1));
  HANDLE_CODE(bref.unpack(timestamp_present, 1));
  HANDLE_CODE(bref.unpack(sequence_id_present, 1));
  HANDLE_CODE(unpack_id(ran_function_id, bref));
  HANDLE_CODE(unpack_id(dapp_id, bref));
  return unpack_node_and_stamps(*this, bref);
}

bool e2sm_dapp_ind_hdr_format1_s::operator==(const e2sm_dapp_ind_hdr_format1_s& other) const
{
  return ran_function_id == other.ran_function_id and dapp_id == other.dapp_id and equal_node_and_stamps(*this, other);
}

// e2sm_dapp_ind_hdr_format2_s

OCUDUASN_CODE e2sm_dapp_ind_hdr_format2_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(node_cu_du_id_present, 1));
  HANDLE_CODE(bref.pack(timestamp_present, 1));
  HANDLE_CODE(bref.pack(sequence_id_present, 1));
  return pack_node_and_stamps(bref, *this);
}

OCUDUASN_CODE e2sm_dapp_ind_hdr_format2_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(node_cu_du_id_present, 1));
  HANDLE_CODE(bref.unpack(timestamp_present, 1));
  HANDLE_CODE(bref.unpack(sequence_id_present, 1));
  return unpack_node_and_stamps(*this, bref);
}

bool e2sm_dapp_ind_hdr_format2_s::operator==(const e2sm_dapp_ind_hdr_format2_s& other) const
{
  return equal_node_and_stamps(*this, other);
}

// e2sm_dapp_ind_hdr_s

const char* e2sm_dapp_ind_hdr_s::ric_ind_hdr_formats_c_::types_opts::to_string() const
{
  static const char* names[] = {"indicationHeader-Format1", "indicationHeader-Format2"};
  return value < nulltype ? names[value] : "nulltype";
}

void e2sm_dapp_ind_hdr_s::ric_ind_hdr_formats_c_::set(types::options e)
{
  type_ = e;
  switch (e) {
    case types::ind_hdr_format1:
      c.emplace<e2sm_dapp_ind_hdr_format1_s>();
      break;
    case types::ind_hdr_format2:
      c.emplace<e2sm_dapp_ind_hdr_format2_s>();
      break;
    default:
      c.emplace<std::monostate>();
      break;
  }
}

e2sm_dapp_ind_hdr_format1_s& e2sm_dapp_ind_hdr_s::ric_ind_hdr_formats_c_::set_ind_hdr_format1()
{
  set(types::ind_hdr_format1);
  return std::get<e2sm_dapp_ind_hdr_format1_s>(c);
}

e2sm_dapp_ind_hdr_format2_s& e2sm_dapp_ind_hdr_s::ric_ind_hdr_formats_c_::set_ind_hdr_format2()
{
  set(types::ind_hdr_format2);
  return std::get<e2sm_dapp_ind_hdr_format2_s>(c);
}

OCUDUASN_CODE e2sm_dapp_ind_hdr_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_format_index(bref, ric_ind_hdr_formats.type().value, 2));
  if (ric_ind_hdr_formats.type().value == ric_ind_hdr_formats_c_::types_opts::ind_hdr_format1) {
    return ric_ind_hdr_formats.ind_hdr_format1().pack(bref);
  }
  return ric_ind_hdr_formats.ind_hdr_format2().pack(bref);
}

OCUDUASN_CODE e2sm_dapp_ind_hdr_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 2));
  if (index == 0) {
    HANDLE_CODE(ric_ind_hdr_formats.set_ind_hdr_format1().unpack(bref));
  } else {
    HANDLE_CODE(ric_ind_hdr_formats.set_ind_hdr_format2().unpack(bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// e2sm_dapp_ind_msg

OCUDUASN_CODE e2sm_dapp_ind_msg_format1_s::pack(bit_ref& bref) const
{
  return pack_payload(bref, ext, data_size, data);
}

OCUDUASN_CODE e2sm_dapp_ind_msg_format1_s::unpack(cbit_ref& bref)
{
  return unpack_payload(ext, data_size, data, bref);
}

OCUDUASN_CODE e2sm_dapp_ind_msg_format2_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  return pack_subscriptions(bref, dapp_e3_subscriptions);
}

OCUDUASN_CODE e2sm_dapp_ind_msg_format2_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(unpack_subscriptions(dapp_e3_subscriptions, bref));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

const char* e2sm_dapp_ind_msg_s::ric_ind_msg_formats_c_::types_opts::to_string() const
{
  static const char* names[] = {"indicationMessage-Format1", "indicationMessage-Format2"};
  return value < nulltype ? names[value] : "nulltype";
}

void e2sm_dapp_ind_msg_s::ric_ind_msg_formats_c_::set(types::options e)
{
  type_ = e;
  switch (e) {
    case types::ind_msg_format1:
      c.emplace<e2sm_dapp_ind_msg_format1_s>();
      break;
    case types::ind_msg_format2:
      c.emplace<e2sm_dapp_ind_msg_format2_s>();
      break;
    default:
      c.emplace<std::monostate>();
      break;
  }
}

e2sm_dapp_ind_msg_format1_s& e2sm_dapp_ind_msg_s::ric_ind_msg_formats_c_::set_ind_msg_format1()
{
  set(types::ind_msg_format1);
  return std::get<e2sm_dapp_ind_msg_format1_s>(c);
}

e2sm_dapp_ind_msg_format2_s& e2sm_dapp_ind_msg_s::ric_ind_msg_formats_c_::set_ind_msg_format2()
{
  set(types::ind_msg_format2);
  return std::get<e2sm_dapp_ind_msg_format2_s>(c);
}

OCUDUASN_CODE e2sm_dapp_ind_msg_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_format_index(bref, ric_ind_msg_formats.type().value, 2));
  if (ric_ind_msg_formats.type().value == ric_ind_msg_formats_c_::types_opts::ind_msg_format1) {
    return ric_ind_msg_formats.ind_msg_format1().pack(bref);
  }
  return ric_ind_msg_formats.ind_msg_format2().pack(bref);
}

OCUDUASN_CODE e2sm_dapp_ind_msg_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 2));
  if (index == 0) {
    HANDLE_CODE(ric_ind_msg_formats.set_ind_msg_format1().unpack(bref));
  } else {
    HANDLE_CODE(ric_ind_msg_formats.set_ind_msg_format2().unpack(bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// e2sm_dapp_ctrl_hdr

OCUDUASN_CODE e2sm_dapp_ctrl_hdr_format1_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(timestamp_present, 1));
  HANDLE_CODE(bref.pack(sequence_id_present, 1));
  HANDLE_CODE(pack_id(bref, ran_function_id));
  HANDLE_CODE(pack_id(bref, dapp_id));
  if (timestamp_present) {
    HANDLE_CODE(pack_i64(bref, timestamp));
  }
  if (sequence_id_present) {
    HANDLE_CODE(pack_i64(bref, sequence_id));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_dapp_ctrl_hdr_format1_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(timestamp_present, 1));
  HANDLE_CODE(bref.unpack(sequence_id_present, 1));
  HANDLE_CODE(unpack_id(ran_function_id, bref));
  HANDLE_CODE(unpack_id(dapp_id, bref));
  if (timestamp_present) {
    HANDLE_CODE(unpack_i64(timestamp, bref));
  }
  if (sequence_id_present) {
    HANDLE_CODE(unpack_i64(sequence_id, bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

bool e2sm_dapp_ctrl_hdr_format1_s::operator==(const e2sm_dapp_ctrl_hdr_format1_s& other) const
{
  return ran_function_id == other.ran_function_id and dapp_id == other.dapp_id and
         timestamp_present == other.timestamp_present and (not timestamp_present or timestamp == other.timestamp) and
         sequence_id_present == other.sequence_id_present and
         (not sequence_id_present or sequence_id == other.sequence_id);
}

OCUDUASN_CODE e2sm_dapp_ctrl_hdr_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_format_index(bref, 0, 1));
  return ric_ctrl_hdr_formats.ctrl_hdr_format1().pack(bref);
}

OCUDUASN_CODE e2sm_dapp_ctrl_hdr_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 1));
  HANDLE_CODE(ric_ctrl_hdr_formats.ctrl_hdr_format1().unpack(bref));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// e2sm_dapp_ctrl_msg

OCUDUASN_CODE e2sm_dapp_ctrl_msg_format1_s::pack(bit_ref& bref) const
{
  return pack_payload(bref, ext, data_size, data);
}

OCUDUASN_CODE e2sm_dapp_ctrl_msg_format1_s::unpack(cbit_ref& bref)
{
  return unpack_payload(ext, data_size, data, bref);
}

OCUDUASN_CODE e2sm_dapp_ctrl_msg_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_format_index(bref, 0, 1));
  return ric_ctrl_msg_formats.ctrl_msg_format1().pack(bref);
}

OCUDUASN_CODE e2sm_dapp_ctrl_msg_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 1));
  HANDLE_CODE(ric_ctrl_msg_formats.ctrl_msg_format1().unpack(bref));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

// e2sm_dapp_ctrl_outcome

OCUDUASN_CODE e2sm_dapp_ctrl_outcome_format1_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(bref.pack(timestamp_present, 1));
  HANDLE_CODE(bref.pack(sequence_id_present, 1));
  HANDLE_CODE(bref.pack(e3_ctrl_outcome_present, 1));
  if (timestamp_present) {
    HANDLE_CODE(pack_i64(bref, timestamp));
  }
  if (sequence_id_present) {
    HANDLE_CODE(pack_i64(bref, sequence_id));
  }
  if (e3_ctrl_outcome_present) {
    HANDLE_CODE(e3_ctrl_outcome.pack(bref));
  }
  return OCUDUASN_SUCCESS;
}

OCUDUASN_CODE e2sm_dapp_ctrl_outcome_format1_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  HANDLE_CODE(bref.unpack(timestamp_present, 1));
  HANDLE_CODE(bref.unpack(sequence_id_present, 1));
  HANDLE_CODE(bref.unpack(e3_ctrl_outcome_present, 1));
  if (timestamp_present) {
    HANDLE_CODE(unpack_i64(timestamp, bref));
  }
  if (sequence_id_present) {
    HANDLE_CODE(unpack_i64(sequence_id, bref));
  }
  if (e3_ctrl_outcome_present) {
    HANDLE_CODE(e3_ctrl_outcome.unpack(bref));
  }
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}

bool e2sm_dapp_ctrl_outcome_format1_s::operator==(const e2sm_dapp_ctrl_outcome_format1_s& other) const
{
  return timestamp_present == other.timestamp_present and (not timestamp_present or timestamp == other.timestamp) and
         sequence_id_present == other.sequence_id_present and
         (not sequence_id_present or sequence_id == other.sequence_id) and
         e3_ctrl_outcome_present == other.e3_ctrl_outcome_present and
         (not e3_ctrl_outcome_present or e3_ctrl_outcome == other.e3_ctrl_outcome);
}

OCUDUASN_CODE e2sm_dapp_ctrl_outcome_s::pack(bit_ref& bref) const
{
  HANDLE_CODE(pack_ext_bit(bref, ext));
  HANDLE_CODE(pack_format_index(bref, 0, 1));
  return ric_ctrl_outcome_formats.ctrl_outcome_format1().pack(bref);
}

OCUDUASN_CODE e2sm_dapp_ctrl_outcome_s::unpack(cbit_ref& bref)
{
  HANDLE_CODE(bref.unpack(ext, 1));
  uint32_t index = 0;
  HANDLE_CODE(unpack_format_index(index, bref, 1));
  HANDLE_CODE(ric_ctrl_outcome_formats.ctrl_outcome_format1().unpack(bref));
  if (ext) {
    HANDLE_CODE(skip_ext_additions(bref));
    ext = false;
  }
  return OCUDUASN_SUCCESS;
}
