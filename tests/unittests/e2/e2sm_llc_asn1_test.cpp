// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/asn1/asn1_per.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include <gtest/gtest.h>
#include <map>

using namespace asn1;
using namespace asn1::e2sm_llc;
using ocudu::byte_buffer;

namespace {

/// Reference encoding of a value: its name, its type and the octets that asn1c and asn1tools produce.
struct golden_vector {
  const char* name;
  const char* type;
  const char* hex;
};

const golden_vector golden_vectors[] = {
#include "e2sm_llc_golden.inc"
};

std::vector<uint8_t> from_hex(std::string_view hex)
{
  std::vector<uint8_t> out(hex.size() / 2);
  octet_string_helper::hex_string_to_octets(out, hex);
  return out;
}

std::vector<uint8_t> golden(const std::string& name)
{
  for (const auto& vector : golden_vectors) {
    if (name == vector.name) {
      return from_hex(vector.hex);
    }
  }
  ADD_FAILURE() << "no reference vector named " << name;
  return {};
}

template <class T>
std::vector<uint8_t> pack_of(const T& value)
{
  byte_buffer buf;
  bit_ref     bref(buf);
  EXPECT_EQ(value.pack(bref), OCUDUASN_SUCCESS);
  return std::vector<uint8_t>(buf.begin(), buf.end());
}

template <class T>
bool packs(const T& value)
{
  byte_buffer buf;
  bit_ref     bref(buf);
  return value.pack(bref) == OCUDUASN_SUCCESS;
}

template <class T>
OCUDUASN_CODE unpack_from(T& value, const std::vector<uint8_t>& bytes)
{
  byte_buffer buf = byte_buffer::create(bytes).value();
  cbit_ref    bref(buf);
  return value.unpack(bref);
}

/// Unpacks octets as the given type and packs the value again.
template <class T>
bool repack(std::vector<uint8_t>& out, const std::vector<uint8_t>& bytes)
{
  T value;
  if (unpack_from(value, bytes) != OCUDUASN_SUCCESS) {
    return false;
  }
  byte_buffer buf;
  bit_ref     bref(buf);
  if (value.pack(bref) != OCUDUASN_SUCCESS) {
    return false;
  }
  out.assign(buf.begin(), buf.end());
  return true;
}

bool repack_as(std::vector<uint8_t>& out, const std::string& type, const std::vector<uint8_t>& bytes)
{
  if (type == "E2SM-LLC-RANFunctionDefinition") {
    return repack<e2sm_llc_ran_function_definition_s>(out, bytes);
  }
  if (type == "E2SM-LLC-EventTrigger") {
    return repack<e2sm_llc_event_trigger_s>(out, bytes);
  }
  if (type == "E2SM-LLC-ActionDefinition") {
    return repack<e2sm_llc_action_definition_s>(out, bytes);
  }
  if (type == "E2SM-LLC-IndicationHeader") {
    return repack<e2sm_llc_ind_hdr_s>(out, bytes);
  }
  if (type == "E2SM-LLC-IndicationMessage") {
    return repack<e2sm_llc_ind_msg_s>(out, bytes);
  }
  if (type == "E2SM-LLC-ControlHeader") {
    return repack<e2sm_llc_ctrl_hdr_s>(out, bytes);
  }
  if (type == "E2SM-LLC-ControlMessage") {
    return repack<e2sm_llc_ctrl_msg_s>(out, bytes);
  }
  if (type == "E2SM-LLC-ControlOutcome") {
    return repack<e2sm_llc_ctrl_outcome_s>(out, bytes);
  }
  if (type == "E3LLC-SubscriptionData") {
    return repack<asn1::e3sm_llc::e3_llc_subscription_data_s>(out, bytes);
  }
  if (type == "E3LLC-IndicationData") {
    return repack<asn1::e3sm_llc::e3_llc_ind_data_s>(out, bytes);
  }
  ADD_FAILURE() << "unknown type " << type;
  return false;
}

/// UEID of a UE of a gNB-DU, as the reference vectors build it.
e2sm::ue_id_c du_ue(uint64_t f1ap_id, std::optional<uint16_t> rnti = std::nullopt)
{
  e2sm::ue_id_c ue;
  ue.set(e2sm::ue_id_c::types::gnb_du_ue_id);
  ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id = f1ap_id;
  if (rnti.has_value()) {
    auto& cell  = *(ue.gnb_du_ue_id().cell_rnti = copy_ptr<e2sm::cell_rnti_s>(new e2sm::cell_rnti_s()));
    cell.c_rnti = *rnti;
    cell.cell_global_id.set(e2sm::cgi_c::types::nr_cgi);
    cell.cell_global_id.nr_cgi().plmn_id.from_number(0x00f110);
    cell.cell_global_id.nr_cgi().nr_cell_id.from_number(0x00066c001ULL);
  }
  return ue;
}

e2sm::cgi_c nr_cgi()
{
  e2sm::cgi_c cgi;
  cgi.set(e2sm::cgi_c::types::nr_cgi);
  cgi.nr_cgi().plmn_id.from_number(0x00f110);
  cgi.nr_cgi().nr_cell_id.from_number(0x00066c001ULL);
  return cgi;
}

slot_time_stamp_s stamp(uint16_t sfn, slot_info_s::scs_e scs, uint8_t slot)
{
  slot_time_stamp_s out;
  out.slot_info.sfn        = sfn;
  out.slot_info.scs        = scs;
  out.slot_info.slot_index = slot;
  out.slot_start_time      = {0xec, 0xc6, 0xc2, 0x20, 0x80, 0x00, 0x00, 0x00};
  return out;
}

bit_string_s bits(std::vector<uint8_t> octets, uint32_t nof_bits)
{
  bit_string_s out;
  out.octets   = std::move(octets);
  out.nof_bits = nof_bits;
  return out;
}

dl_rlc_buffer_status_s reference_rlc()
{
  dl_rlc_buffer_status_s rlc;
  rlc.dl_rlc_ue_ids_list.resize(2);
  rlc.dl_rlc_ue_ids_list[0].ue_id                  = du_ue(7, 0x4601);
  rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list = {{1, 0, 1023}, {4, 123456, 600}, {32, 4294967295LL, 0}};
  rlc.dl_rlc_ue_ids_list[1].ue_id                  = du_ue(8);
  rlc.dl_rlc_ue_ids_list[1].dl_rlc_ue_bearers_list = {{5, 255, 1032}};
  return rlc;
}

dl_harq_statistics_s reference_harq()
{
  dl_harq_statistics_s harq;
  harq.dl_harq_ue_id_list.resize(2);
  harq.dl_harq_ue_id_list[0].harq_ue_id            = du_ue(7, 0x4601);
  harq.dl_harq_ue_id_list[0].dl_harq_codeword_list = {{950, 48, 2, 0, 0, 0}};
  harq.dl_harq_ue_id_list[1].harq_ue_id            = du_ue(8);
  harq.dl_harq_ue_id_list[1].dl_harq_codeword_list = {{0, 127, 128, 32768, 1, 65536}, {1, 2, 3, 4, 5, 6}};
  return harq;
}

e2sm_llc_ind_msg_s format2(std::vector<lower_layers_meas_item_s> items)
{
  e2sm_llc_ind_msg_s msg;
  msg.ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format2_s>().lower_layers_meas_list = std::move(items);
  return msg;
}

} // namespace

// Every reference vector decodes, and the value packs into the octets of the reference encoders.
TEST(e2sm_llc_asn1, reference_vectors_survive_a_round_trip)
{
  for (const auto& vector : golden_vectors) {
    const std::vector<uint8_t> bytes = from_hex(vector.hex);
    std::vector<uint8_t>       repacked;
    ASSERT_TRUE(repack_as(repacked, vector.type, bytes)) << vector.name;
    EXPECT_EQ(repacked, bytes) << vector.name;
  }
}

// No prefix of a reference vector is read past its end, and none is taken for the whole value of a longer vector.
TEST(e2sm_llc_asn1, truncated_vectors_do_not_overrun)
{
  for (const auto& vector : golden_vectors) {
    const std::vector<uint8_t> bytes = from_hex(vector.hex);
    if (bytes.size() > 400) {
      continue;
    }
    for (size_t len = 1; len < bytes.size(); ++len) {
      std::vector<uint8_t> prefix(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(len));
      std::vector<uint8_t> repacked;
      if (repack_as(repacked, vector.type, prefix)) {
        EXPECT_NE(repacked, bytes) << vector.name << " cut at " << len;
      }
    }
  }
}

TEST(e2sm_llc_asn1, ran_function_definition_of_the_report_services)
{
  e2sm_llc_ran_function_definition_s def;
  def.ran_function_name.ran_function_short_name.from_string("ORAN-E2SM-LLC");
  def.ran_function_name.ran_function_e2sm_o_id.from_string("1.3.6.1.4.1.53148.1.1.2.5");
  def.ran_function_name.ran_function_description.from_string("Lower Layers Control");
  def.ric_event_trigger_style_list.resize(2);
  def.ric_event_trigger_style_list[0].ric_event_trigger_style_type = 1;
  def.ric_event_trigger_style_list[0].ric_event_trigger_style_name.from_string("Lower Layers Information Event");
  def.ric_event_trigger_style_list[0].ric_event_trigger_format_type = 1;
  def.ric_event_trigger_style_list[1].ric_event_trigger_style_type  = 2;
  def.ric_event_trigger_style_list[1].ric_event_trigger_style_name.from_string("Periodic");
  def.ric_event_trigger_style_list[1].ric_event_trigger_format_type = 2;
  def.ric_report_style_list.resize(2);
  def.ric_report_style_list[0] = {1, {}, 1, 1, 1, 1};
  def.ric_report_style_list[0].ric_report_style_name.from_string("Lower Layers Information Copy");
  def.ric_report_style_list[1] = {2, {}, 2, 2, 1, 2};
  def.ric_report_style_list[1].ric_report_style_name.from_string("Lower Layers Measurements");
  EXPECT_EQ(pack_of(def), golden("ran_function_definition_report"));

  e2sm_llc_ran_function_definition_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("ran_function_definition_control")), OCUDUASN_SUCCESS);
  EXPECT_TRUE(decoded.ric_event_trigger_style_list.empty());
  EXPECT_TRUE(decoded.ric_report_style_list.empty());
  ASSERT_EQ(decoded.ric_ctrl_style_list.size(), 2U);
  ASSERT_EQ(decoded.ric_ctrl_style_list[0].ric_ctrl_action_list.size(), 1U);
  EXPECT_EQ(decoded.ric_ctrl_style_list[0].ric_ctrl_action_list[0].ric_ctrl_action_name.to_string(),
            "DL Logical Channels Handling Control");
  EXPECT_EQ(decoded.ric_ctrl_style_list[1].ric_call_process_id_format_type, 70000);
  EXPECT_EQ(decoded.ric_ctrl_style_list[1].ric_ctrl_outcome_format_type, -2);

  ASSERT_EQ(unpack_from(decoded, golden("ran_function_definition_name_only")), OCUDUASN_SUCCESS);
  EXPECT_TRUE(decoded.ran_function_name.ran_function_instance_present);
  EXPECT_EQ(decoded.ran_function_name.ran_function_instance, 3);
  EXPECT_TRUE(decoded.ric_ctrl_style_list.empty());
}

TEST(e2sm_llc_asn1, event_triggers)
{
  e2sm_llc_event_trigger_s trigger;
  auto&                    periodic = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format2_s>();
  periodic.report_period            = 10;
  EXPECT_EQ(pack_of(trigger), golden("event_trigger_periodic_10ms"));
  periodic.report_period = 65535;
  EXPECT_EQ(pack_of(trigger), golden("event_trigger_periodic_max"));
  periodic.report_period = 1;
  periodic.associated_ue_info.emplace().ue_info_list.resize(1);
  periodic.associated_ue_info->ue_info_list[0].event_trigger_ue_id = 1;
  periodic.associated_ue_info->ue_info_list[0].ue_type             = du_ue(7);
  EXPECT_EQ(pack_of(trigger), golden("event_trigger_periodic_one_ue"));
  periodic.report_period = 0;
  EXPECT_FALSE(packs(trigger));
  periodic.report_period = 65536;
  EXPECT_FALSE(packs(trigger));

  auto& event = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>();
  event.msg_list.resize(1);
  event.msg_list[0].ric_event_trigger_condition_id = 1;
  event.msg_list[0].lower_layers_info_type         = lower_layers_info_type_e::csi;
  EXPECT_EQ(pack_of(trigger), golden("event_trigger_csi_any_ue"));

  event.msg_list[0].ric_event_trigger_condition_id = 65535;
  event.msg_list[0].associated_ue_info.emplace().ue_info_list.resize(1);
  event.msg_list[0].associated_ue_info->ue_info_list[0].event_trigger_ue_id = 9;
  event.msg_list[0].associated_ue_info->ue_info_list[0].ue_type             = du_ue(0xffffffffU);
  EXPECT_EQ(pack_of(trigger), golden("event_trigger_csi_one_ue"));

  event.msg_list.resize(3);
  event.msg_list[0] = {1, lower_layers_info_type_e::srs, std::nullopt, logical_or_e::true_value};
  event.msg_list[1] = {2, lower_layers_info_type_e::csi, std::nullopt, logical_or_e::false_value};
  event.msg_list[2] = {300, lower_layers_info_type_e::csi, std::nullopt, std::nullopt};
  auto& global      = event.global_associated_ue_info.emplace().ue_info_list;
  global.resize(3);
  global[0] = {1, du_ue(1), logical_or_e::true_value};
  group_of_ues_s group;
  group.cell_global_id = nr_cgi();
  group.ue_id_list     = {du_ue(2), du_ue(3, 0x4601)};
  global[1]            = {2, group, std::nullopt};
  global[2]            = {3, group_of_ues_s{}, std::nullopt};
  EXPECT_EQ(pack_of(trigger), golden("event_trigger_srs_or_csi_global_group"));

  // The fields of the decoded value are the ones that were packed.
  e2sm_llc_event_trigger_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("event_trigger_srs_or_csi_global_group")), OCUDUASN_SUCCESS);
  const auto& format1 = std::get<e2sm_llc_event_trigger_format1_s>(decoded.ric_event_trigger_formats);
  ASSERT_EQ(format1.msg_list.size(), 3U);
  EXPECT_EQ(format1.msg_list[2].ric_event_trigger_condition_id, 300U);
  EXPECT_EQ(format1.msg_list[0].logical_or, logical_or_e::true_value);
  EXPECT_FALSE(format1.msg_list[2].logical_or.has_value());
  ASSERT_TRUE(format1.global_associated_ue_info.has_value());
  const auto& decoded_group = std::get<group_of_ues_s>(format1.global_associated_ue_info->ue_info_list[1].ue_type);
  ASSERT_EQ(decoded_group.ue_id_list.size(), 2U);
  EXPECT_EQ(decoded_group.ue_id_list[1].gnb_du_ue_id().gnb_cu_ue_f1ap_id, 3U);
  ASSERT_TRUE(decoded_group.ue_id_list[1].gnb_du_ue_id().cell_rnti.is_present());
  EXPECT_EQ(decoded_group.ue_id_list[1].gnb_du_ue_id().cell_rnti->c_rnti, 0x4601U);

  // Bounds of the list of events.
  event.msg_list.assign(maxnoof_llis + 1, {1, lower_layers_info_type_e::csi, std::nullopt, std::nullopt});
  event.global_associated_ue_info.reset();
  EXPECT_FALSE(packs(trigger));
  event.msg_list.resize(maxnoof_llis);
  EXPECT_TRUE(packs(trigger));
  event.msg_list.clear();
  EXPECT_FALSE(packs(trigger));
}

TEST(e2sm_llc_asn1, action_definitions)
{
  e2sm_llc_action_definition_s action;
  action.ric_style_type = 1;
  action.ric_action_definition_formats.emplace<e2sm_llc_action_definition_format1_s>().lower_layers_info_type =
      lower_layers_info_type_e::csi;
  EXPECT_EQ(pack_of(action), golden("action_definition_csi"));
  std::get<e2sm_llc_action_definition_format1_s>(action.ric_action_definition_formats).lower_layers_info_type =
      lower_layers_info_type_e::srs;
  EXPECT_EQ(pack_of(action), golden("action_definition_srs"));

  action.ric_style_type = 2;
  auto& measurements    = action.ric_action_definition_formats.emplace<e2sm_llc_action_definition_format2_s>();
  measurements.meas_to_report_list = {lower_layers_meas_type_e::dl_rlc_buffer_status,
                                      lower_layers_meas_type_e::dl_pdcp_buffer_status,
                                      lower_layers_meas_type_e::dl_harq_statistics,
                                      lower_layers_meas_type_e::slot_time_stamp};
  EXPECT_EQ(pack_of(action), golden("action_definition_all_measurements"));
  measurements.meas_to_report_list = {lower_layers_meas_type_e::dl_rlc_buffer_status,
                                      lower_layers_meas_type_e::dl_harq_statistics,
                                      lower_layers_meas_type_e::slot_time_stamp};
  EXPECT_EQ(pack_of(action), golden("action_definition_rlc_harq_stamp"));
  measurements.meas_to_report_list.clear();
  EXPECT_FALSE(packs(action));
}

TEST(e2sm_llc_asn1, control_headers)
{
  e2sm_llc_ctrl_hdr_s hdr;
  hdr.ric_style_type     = 1;
  hdr.ric_ctrl_action_id = 1;
  EXPECT_EQ(pack_of(hdr), golden("control_header_style1"));
  hdr.ric_style_type     = 70000;
  hdr.ric_ctrl_action_id = 65535;
  EXPECT_EQ(pack_of(hdr), golden("control_header_large"));
  hdr.ric_ctrl_action_id = 0;
  EXPECT_FALSE(packs(hdr));

  e2sm_llc_ctrl_hdr_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_header_large")), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.ric_style_type, 70000);
  EXPECT_EQ(decoded.ric_ctrl_action_id, 65535U);
}

TEST(e2sm_llc_asn1, logical_channel_handling_controls)
{
  const auto channel = [](uint8_t lcid, uint16_t sfn, slot_info_s::scs_e scs, uint8_t slot) {
    lc_cont_by_near_rt_ric_item_s item;
    item.lc_id                     = lcid;
    item.start_slot_num.sfn        = sfn;
    item.start_slot_num.scs        = scs;
    item.start_slot_num.slot_index = slot;
    return item;
  };

  // One channel of one UE held from a slot and handed back at a later one.
  e2sm_llc_ctrl_msg_s msg;
  msg.lc_handling_ctrl.lc_ue_id_list.resize(1);
  msg.lc_handling_ctrl.lc_ue_id_list[0].ue_id                              = du_ue(7);
  msg.lc_handling_ctrl.lc_ue_id_list[0].lc_cont_by_near_rt_ric_to_add_list = {
      channel(5, 513, slot_info_s::scs_e::scs_30, 19)};
  msg.lc_handling_ctrl.lc_ue_id_list[0].lc_cont_by_near_rt_ric_to_rel_list = {
      channel(5, 515, slot_info_s::scs_e::scs_30, 0)};
  EXPECT_EQ(pack_of(msg), golden("control_lc_hold_and_release"));

  // Two UEs, every subcarrier spacing, the bounds of the channel identifier and of the frame number.
  msg.lc_handling_ctrl.lc_ue_id_list.resize(2);
  msg.lc_handling_ctrl.lc_ue_id_list[0].ue_id                              = du_ue(7, 0x4601);
  msg.lc_handling_ctrl.lc_ue_id_list[0].lc_cont_by_near_rt_ric_to_add_list = {
      channel(4, 0, slot_info_s::scs_e::scs_15, 9),
      channel(32, 1023, slot_info_s::scs_e::scs_120, 79),
      channel(6, 100, slot_info_s::scs_e::scs_60, 39)};
  msg.lc_handling_ctrl.lc_ue_id_list[0].lc_cont_by_near_rt_ric_to_rel_list = {
      channel(1, 0, slot_info_s::scs_e::scs_15, 0)};
  msg.lc_handling_ctrl.lc_ue_id_list[1].ue_id                              = du_ue(4294967295ULL);
  msg.lc_handling_ctrl.lc_ue_id_list[1].lc_cont_by_near_rt_ric_to_add_list = {
      channel(9, 1, slot_info_s::scs_e::scs_30, 1)};
  msg.lc_handling_ctrl.lc_ue_id_list[1].lc_cont_by_near_rt_ric_to_rel_list = {
      channel(10, 2, slot_info_s::scs_e::scs_30, 2), channel(11, 3, slot_info_s::scs_e::scs_30, 3)};
  EXPECT_EQ(pack_of(msg), golden("control_lc_two_ues"));

  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_lc_two_ues")), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_msg_s::ctrl_type_e::lc_handling_ctrl);
  ASSERT_EQ(decoded.lc_handling_ctrl.lc_ue_id_list.size(), 2U);
  EXPECT_EQ(decoded.lc_handling_ctrl.lc_ue_id_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 7U);
  EXPECT_EQ(decoded.lc_handling_ctrl.lc_ue_id_list[0].lc_cont_by_near_rt_ric_to_add_list,
            msg.lc_handling_ctrl.lc_ue_id_list[0].lc_cont_by_near_rt_ric_to_add_list);
  EXPECT_EQ(decoded.lc_handling_ctrl.lc_ue_id_list[1].lc_cont_by_near_rt_ric_to_rel_list,
            msg.lc_handling_ctrl.lc_ue_id_list[1].lc_cont_by_near_rt_ric_to_rel_list);

  // The largest lists of the grammar: 63 channels to add and 63 to release.
  msg.lc_handling_ctrl.lc_ue_id_list.resize(1);
  auto& item = msg.lc_handling_ctrl.lc_ue_id_list[0];
  item.ue_id = du_ue(1);
  item.lc_cont_by_near_rt_ric_to_add_list.clear();
  item.lc_cont_by_near_rt_ric_to_rel_list.clear();
  for (unsigned i = 0; i != 63; ++i) {
    item.lc_cont_by_near_rt_ric_to_add_list.push_back(channel(1 + i % 32, i, slot_info_s::scs_e::scs_30, i % 20));
    item.lc_cont_by_near_rt_ric_to_rel_list.push_back(
        channel(1 + i % 32, 1000 - i, slot_info_s::scs_e::scs_15, i % 10));
  }
  EXPECT_EQ(pack_of(msg), golden("control_lc_63_channels"));

  // The grammar has no control without a channel to add and one to release, and no channel 0 or 33.
  item.lc_cont_by_near_rt_ric_to_add_list.push_back(channel(1, 0, slot_info_s::scs_e::scs_30, 0));
  EXPECT_FALSE(packs(msg));
  item.lc_cont_by_near_rt_ric_to_add_list.clear();
  EXPECT_FALSE(packs(msg));
  item.lc_cont_by_near_rt_ric_to_add_list = {channel(0, 0, slot_info_s::scs_e::scs_30, 0)};
  EXPECT_FALSE(packs(msg));
  item.lc_cont_by_near_rt_ric_to_add_list = {channel(33, 0, slot_info_s::scs_e::scs_30, 0)};
  EXPECT_FALSE(packs(msg));
  item.lc_cont_by_near_rt_ric_to_add_list = {channel(4, 0, slot_info_s::scs_e::scs_30, 0)};
  item.lc_cont_by_near_rt_ric_to_rel_list.clear();
  EXPECT_FALSE(packs(msg));
}

// The DL scheduling control is not coded: it is recognised, so that the node can refuse it by name, and never packed.
TEST(e2sm_llc_asn1, dl_scheduling_control_is_recognised_and_not_coded)
{
  // Extension bits of the message, of the choice of formats and of format 1, then the second control type.
  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, {0x08, 0x00, 0x00}), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_msg_s::ctrl_type_e::dl_sched_ctrl);
  EXPECT_TRUE(decoded.lc_handling_ctrl.lc_ue_id_list.empty());
  EXPECT_FALSE(packs(decoded));

  // The outcome of the DL scheduling control is refused.
  e2sm_llc_ctrl_outcome_s outcome;
  EXPECT_NE(unpack_from(outcome, {0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}), OCUDUASN_SUCCESS);
}

TEST(e2sm_llc_asn1, control_outcome_of_the_logical_channel_handling)
{
  e2sm_llc_ctrl_outcome_s outcome;
  outcome.received_timestamp = {0xec, 0xc6, 0xc2, 0x20, 0x80, 0x00, 0x00, 0x00};
  EXPECT_EQ(pack_of(outcome), golden("control_outcome_lc"));

  e2sm_llc_ctrl_outcome_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_outcome_lc")), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.received_timestamp, outcome.received_timestamp);
}

TEST(e2sm_llc_asn1, indication_headers)
{
  e2sm_llc_ind_hdr_s hdr;
  EXPECT_EQ(pack_of(hdr), golden("indication_header_plain"));
  hdr.ric_event_trigger_condition_id = 300;
  EXPECT_EQ(pack_of(hdr), golden("indication_header_condition"));
  hdr.ric_event_trigger_condition_id = 0;
  EXPECT_FALSE(packs(hdr));
}

TEST(e2sm_llc_asn1, slot_time_stamps_of_every_subcarrier_spacing)
{
  const slot_time_stamp_meas_s null;
  EXPECT_EQ(pack_of(format2({{stamp(513, slot_info_s::scs_e::scs_30, 19), null}})),
            golden("indication_slot_time_stamp"));
  EXPECT_EQ(pack_of(format2({{stamp(0, slot_info_s::scs_e::scs_15, 9), null},
                             {stamp(1023, slot_info_s::scs_e::scs_30, 0), null},
                             {stamp(255, slot_info_s::scs_e::scs_60, 39), null},
                             {stamp(256, slot_info_s::scs_e::scs_120, 79), null}})),
            golden("indication_slot_time_stamp_every_scs"));

  // A slot outside the frame of its subcarrier spacing and a frame above 1023 are refused.
  EXPECT_FALSE(packs(stamp(0, slot_info_s::scs_e::scs_15, 10)));
  EXPECT_FALSE(packs(stamp(0, slot_info_s::scs_e::scs_30, 20)));
  EXPECT_FALSE(packs(stamp(0, slot_info_s::scs_e::scs_60, 40)));
  EXPECT_FALSE(packs(stamp(0, slot_info_s::scs_e::scs_120, 80)));
  EXPECT_FALSE(packs(stamp(1024, slot_info_s::scs_e::scs_30, 0)));
}

TEST(e2sm_llc_asn1, measurements)
{
  const auto at = stamp(513, slot_info_s::scs_e::scs_30, 19);
  EXPECT_EQ(pack_of(format2({{at, reference_rlc()}})), golden("indication_rlc_buffer_status"));
  EXPECT_EQ(pack_of(format2({{at, reference_harq()}})), golden("indication_harq_statistics"));

  dl_pdcp_buffer_status_s pdcp;
  pdcp.dl_pdcp_ue_ids_list.resize(1);
  pdcp.dl_pdcp_ue_ids_list[0].ue_id                   = du_ue(7);
  pdcp.dl_pdcp_ue_ids_list[0].dl_pdcp_ue_bearers_list = {{1, 1500, 20}, {32, 0, 1023}};
  EXPECT_EQ(pack_of(format2({{at, pdcp}})), golden("indication_pdcp_buffer_status"));

  EXPECT_EQ(pack_of(format2({{at, reference_rlc()},
                             {at, reference_harq()},
                             {stamp(514, slot_info_s::scs_e::scs_30, 1), slot_time_stamp_meas_s{}}})),
            golden("indication_rlc_harq_stamp"));

  // 300 UEs with one bearer each.
  dl_rlc_buffer_status_s many;
  for (unsigned i = 0; i != 300; ++i) {
    many.dl_rlc_ue_ids_list.push_back({du_ue(i), {{4, static_cast<int64_t>(i) * 1000, static_cast<uint16_t>(i)}}});
  }
  EXPECT_EQ(pack_of(format2({{stamp(1, slot_info_s::scs_e::scs_15, 1), many}})), golden("indication_rlc_300_ues"));

  // The decoded fields are the ones that were packed.
  e2sm_llc_ind_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("indication_rlc_harq_stamp")), OCUDUASN_SUCCESS);
  const auto& items = std::get<e2sm_llc_ind_msg_format2_s>(decoded.ric_ind_msg_formats).lower_layers_meas_list;
  ASSERT_EQ(items.size(), 3U);
  EXPECT_EQ(items[0].slot_time_stamp, at);
  const auto& rlc = std::get<dl_rlc_buffer_status_s>(items[0].lower_layers_meas_type);
  ASSERT_EQ(rlc.dl_rlc_ue_ids_list.size(), 2U);
  EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[1].lc_id, 4);
  EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[1].dl_rlc_buffer_occupancy, 123456);
  EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[1].dl_rlc_hol_time_to_live, 600);
  const auto& harq = std::get<dl_harq_statistics_s>(items[1].lower_layers_meas_type);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_ack_count, 950);
  EXPECT_EQ(harq.dl_harq_ue_id_list[1].dl_harq_codeword_list[0].dl_mu_dtx_count, 65536);
  EXPECT_EQ(harq.dl_harq_ue_id_list[1].dl_harq_codeword_list[1].dl_mu_dtx_count, 6);
  EXPECT_TRUE(std::holds_alternative<slot_time_stamp_meas_s>(items[2].lower_layers_meas_type));
}

TEST(e2sm_llc_asn1, measurement_bounds)
{
  const auto at = stamp(1, slot_info_s::scs_e::scs_30, 1);

  // At most 63 measurements in an indication message, and at least one.
  std::vector<lower_layers_meas_item_s> items;
  for (unsigned i = 0; i != 63; ++i) {
    items.push_back({stamp(i, slot_info_s::scs_e::scs_30, i % 20), slot_time_stamp_meas_s{}});
  }
  EXPECT_EQ(pack_of(format2(items)), golden("indication_63_measurements"));
  items.push_back({at, slot_time_stamp_meas_s{}});
  EXPECT_FALSE(packs(format2(items)));
  EXPECT_FALSE(packs(format2({})));

  // Logical channel identities 1..32 and a time to live of at most 1032.
  dl_rlc_buffer_status_s rlc;
  rlc.dl_rlc_ue_ids_list.push_back({du_ue(1), {{1, 0, 0}}});
  EXPECT_TRUE(packs(rlc));
  rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0].lc_id = 0;
  EXPECT_FALSE(packs(rlc));
  rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0].lc_id = 33;
  EXPECT_FALSE(packs(rlc));
  rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0] = {32, 0, 1033};
  EXPECT_FALSE(packs(rlc));
  rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list.clear();
  EXPECT_FALSE(packs(rlc));
  rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list.assign(maxnoof_ue_bearers + 1, {1, 0, 0});
  EXPECT_FALSE(packs(rlc));
  rlc.dl_rlc_ue_ids_list.clear();
  EXPECT_FALSE(packs(rlc));

  // One or two codewords.
  dl_harq_statistics_s harq;
  harq.dl_harq_ue_id_list.push_back({du_ue(1), {}});
  EXPECT_FALSE(packs(harq));
  harq.dl_harq_ue_id_list[0].dl_harq_codeword_list.resize(3);
  EXPECT_FALSE(packs(harq));
  harq.dl_harq_ue_id_list[0].dl_harq_codeword_list.resize(2);
  EXPECT_TRUE(packs(harq));
}

TEST(e2sm_llc_asn1, csi_and_srs_copies)
{
  e2sm_llc_ind_msg_s msg;
  auto&              format1 = msg.ric_ind_msg_formats.emplace<e2sm_llc_ind_msg_format1_s>();
  format1.slot_time_stamp    = stamp(100, slot_info_s::scs_e::scs_30, 8);
  auto& csi                  = format1.lower_layers_info_type.emplace<csi_s>();
  csi.csi_ue_id_list.resize(1);
  csi.csi_ue_id_list[0].ue_id           = du_ue(7, 0x4601);
  csi.csi_ue_id_list[0].ch_carrying_uci = csi_ue_id_item_s::ch_carrying_uci_e::pucch;
  csi.csi_ue_id_list[0].csi_report_list.resize(1);
  // The bits 1011010, first bit first.
  const uint8_t part1[] = {1, 0, 1, 1, 0, 1, 0};
  csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1.from_unpacked_bits(part1);
  EXPECT_EQ(csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1, bits({0xb4}, 7));
  EXPECT_EQ(pack_of(msg), golden("indication_csi_pucch_part1"));

  csi.csi_ue_id_list.resize(2);
  csi.csi_ue_id_list[0].ue_id           = du_ue(7);
  csi.csi_ue_id_list[0].ch_carrying_uci = csi_ue_id_item_s::ch_carrying_uci_e::pusch;
  std::vector<uint8_t> part2(32);
  for (unsigned i = 0; i != 32; ++i) {
    part2[i] = static_cast<uint8_t>(i + 1);
  }
  csi.csi_ue_id_list[0].csi_report_list = {{47, bits({0xa5, 0x5a, 0xc0}, 18), bits(part2, 256)},
                                           {1, bits({0xff}, 8), bits({0x80}, 1)}};
  csi.csi_ue_id_list[1].ue_id           = du_ue(8);
  csi.csi_ue_id_list[1].ch_carrying_uci = csi_ue_id_item_s::ch_carrying_uci_e::pusch;
  csi.csi_ue_id_list[1].csi_report_list = {{2, bits({}, 0), std::nullopt}};
  EXPECT_EQ(pack_of(msg), golden("indication_csi_pusch_two_parts"));

  e2sm_llc_ind_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("indication_csi_pusch_two_parts")), OCUDUASN_SUCCESS);
  const auto& decoded_csi =
      std::get<csi_s>(std::get<e2sm_llc_ind_msg_format1_s>(decoded.ric_ind_msg_formats).lower_layers_info_type);
  ASSERT_EQ(decoded_csi.csi_ue_id_list.size(), 2U);
  EXPECT_EQ(decoded_csi.csi_ue_id_list[0].csi_report_list[0].csi_report_cfg_id, 47);
  EXPECT_EQ(decoded_csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1, bits({0xa5, 0x5a, 0xc0}, 18));
  EXPECT_EQ(decoded_csi.csi_ue_id_list[0].csi_report_list[1].csi_fields_csi_report_part2, bits({0x80}, 1));
  EXPECT_FALSE(decoded_csi.csi_ue_id_list[1].csi_report_list[0].csi_fields_csi_report_part2.has_value());

  // A BIT STRING whose octets do not match its length, and a list of 256 reports, are refused.
  csi.csi_ue_id_list[1].csi_report_list[0].csi_fields_csi_report_part1 = bits({0xff, 0xff}, 7);
  EXPECT_FALSE(packs(msg));
  csi.csi_ue_id_list[1].csi_report_list.assign(maxnoof_csi_reports + 1, {2, bits({}, 0), std::nullopt});
  EXPECT_FALSE(packs(msg));

  auto& srs = format1.lower_layers_info_type.emplace<srs_s>();
  srs.srs_receive_ant_list.resize(2);
  const auto octets = [](unsigned count) {
    unbounded_octstring<true> out;
    for (unsigned i = 0; i != count; ++i) {
      EXPECT_TRUE(out.append(static_cast<uint8_t>(i)));
    }
    return out;
  };
  srs.srs_receive_ant_list[0].srs_symbol_list.resize(1);
  srs.srs_receive_ant_list[0].srs_symbol_list[0].srs_compression_hdr = 0x91;
  srs.srs_receive_ant_list[0].srs_symbol_list[0].raw_srs             = octets(48);
  srs.srs_receive_ant_list[1].srs_symbol_list.resize(4);
  srs.srs_receive_ant_list[1].srs_symbol_list[0].raw_srs = octets(200);
  srs.srs_receive_ant_list[1].srs_symbol_list[2].raw_srs.from_string("01");
  srs.srs_receive_ant_list[1].srs_symbol_list[3].srs_compression_hdr = 0xff;
  srs.srs_receive_ant_list[1].srs_symbol_list[3].raw_srs.from_string("0203");
  EXPECT_EQ(pack_of(msg), golden("indication_srs_two_antennas"));
  srs.srs_receive_ant_list[1].srs_symbol_list.resize(3);
  EXPECT_FALSE(packs(msg));
}

// A SEQUENCE that carries extension additions of a later version of the grammar is read, and the additions are
// skipped.
TEST(e2sm_llc_asn1, unknown_extension_additions_are_skipped)
{
  byte_buffer buf;
  bit_ref     bref(buf);
  // E2SM-LLC-EventTrigger without additions, format 2.
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  // E2SM-LLC-EventTrigger-Format2 with additions and without associatedUEInfo.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_constrained_whole_number<uint32_t>(bref, 20, 1, 65535, true), OCUDUASN_SUCCESS);
  // Two additions, both present, each an open type.
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b11, 2), OCUDUASN_SUCCESS);
  for (unsigned addition = 0; addition != 2; ++addition) {
    ASSERT_EQ(pack_length(bref, 3U, true), OCUDUASN_SUCCESS);
    ASSERT_EQ(bref.align_bytes_zero(), OCUDUASN_SUCCESS);
    ASSERT_EQ(bref.pack(0xabcdef, 24), OCUDUASN_SUCCESS);
  }
  e2sm_llc_event_trigger_s trigger;
  ASSERT_EQ(unpack_from(trigger, std::vector<uint8_t>(buf.begin(), buf.end())), OCUDUASN_SUCCESS);
  EXPECT_EQ(std::get<e2sm_llc_event_trigger_format2_s>(trigger.ric_event_trigger_formats).report_period, 20U);
}

// A value outside the root of an extensible type is refused, since the service has no meaning for it.
TEST(e2sm_llc_asn1, values_outside_the_root_are_refused)
{
  // E2SM-LLC-ActionDefinition-Format1 with a lower layers information type outside {srs, csi}.
  std::vector<uint8_t> bytes = golden("action_definition_csi");
  e2sm_llc_action_definition_s action;
  ASSERT_EQ(unpack_from(action, bytes), OCUDUASN_SUCCESS);
  // The last octet holds the extension bit of the CHOICE, its index, the extension bit of format 1, the extension bit
  // of the enumeration and its value.
  bytes.back() |= 0x10;
  EXPECT_NE(unpack_from(action, bytes), OCUDUASN_SUCCESS);
}

// The containers of E3SM-LLC hold the octets of the E2SM-LLC elements unchanged.
TEST(e2sm_llc_asn1, e3sm_llc_containers)
{
  using namespace asn1::e3sm_llc;
  const auto octets = [](const std::vector<uint8_t>& bytes) {
    unbounded_octstring<true> out;
    EXPECT_TRUE(out.append(ocudu::span<const uint8_t>(bytes)));
    return out;
  };
  const auto bytes_of = [](const unbounded_octstring<true>& value) {
    return std::vector<uint8_t>(value.begin(), value.end());
  };

  e3_llc_subscription_data_s subscription;
  subscription.event_trigger     = octets(golden("event_trigger_periodic_10ms"));
  subscription.action_definition = octets(golden("action_definition_rlc_harq_stamp"));
  EXPECT_EQ(pack_of(subscription), golden("e3_subscription_periodic_all_measurements"));

  e3_llc_ind_data_s indication;
  indication.ind_hdr = octets(golden("indication_header_plain"));
  indication.ind_msg = octets(golden("indication_rlc_harq_stamp"));
  EXPECT_EQ(pack_of(indication), golden("e3_indication_measurements"));

  e3_llc_ind_data_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("e3_indication_csi")), OCUDUASN_SUCCESS);
  EXPECT_EQ(bytes_of(decoded.ind_hdr), golden("indication_header_condition"));
  EXPECT_EQ(bytes_of(decoded.ind_msg), golden("indication_csi_pusch_two_parts"));

  // A message above 16383 octets.
  std::vector<uint8_t> large(20000);
  for (size_t i = 0; i != large.size(); ++i) {
    large[i] = static_cast<uint8_t>(i % 251);
  }
  indication.ind_msg = octets(large);
  EXPECT_EQ(pack_of(indication), golden("e3_indication_20000_octets"));
  ASSERT_EQ(unpack_from(decoded, golden("e3_indication_20000_octets")), OCUDUASN_SUCCESS);
  EXPECT_EQ(bytes_of(decoded.ind_msg), large);
}
