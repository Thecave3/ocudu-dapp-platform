// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/asn1/asn1_per.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include <gtest/gtest.h>
#include <limits>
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

slot_info_s slot(uint16_t sfn, slot_info_s::scs_e scs, uint8_t index)
{
  slot_info_s out;
  out.sfn        = sfn;
  out.scs        = scs;
  out.slot_index = index;
  return out;
}

dci_10_s dci10(int64_t freq, uint8_t time, uint8_t mcs, uint8_t rv)
{
  dci_10_s dci;
  dci.freq_domain_res    = freq;
  dci.time_domain_res    = time;
  dci.mcs                = mcs;
  dci.redundancy_version = rv;
  return dci;
}

dci_11_s
dci11(bit_string_s freq, uint8_t time, uint8_t bundling, uint8_t mcs, uint8_t rv, bit_string_s ports, uint8_t dmrs)
{
  dci_11_s dci;
  dci.freq_domain_res        = std::move(freq);
  dci.time_domain_res        = time;
  dci.prb_bundling_size_ind  = bundling;
  dci.mcs_tb1                = mcs;
  dci.redundancy_version_tb1 = rv;
  dci.ant_ports              = std::move(ports);
  dci.dmrs_seq_init          = dmrs;
  return dci;
}

dl_grant_item_s grant(uint8_t                                              grant_id,
                      e2sm::ue_id_c                                        ue,
                      std::vector<lc_item_s>                               channels,
                      std::variant<dci_10_s, dci_11_s, semi_persistence_s> dci,
                      std::optional<uint8_t>                               bwp = std::nullopt)
{
  dl_grant_item_s item;
  item.grant_id          = grant_id;
  item.bwp_id            = bwp;
  item.ue_id             = std::move(ue);
  item.lc_list           = std::move(channels);
  item.dl_ctrl_info_type = std::move(dci);
  return item;
}

csi_rs_precoding_band_item_s
band(uint8_t precoder_id, e2sm::ue_id_c ue, uint8_t resource, int64_t start_rb, int64_t rbs)
{
  csi_rs_precoding_band_item_s item;
  item.precoder_id       = precoder_id;
  item.ue_id             = std::move(ue);
  item.nzp_csi_rs_res_id = resource;
  item.start_rb          = start_rb;
  item.nof_rbs           = rbs;
  return item;
}

unbounded_octstring<true> octets_of(const std::vector<uint8_t>& bytes)
{
  unbounded_octstring<true> out;
  EXPECT_TRUE(out.append(ocudu::span<const uint8_t>(bytes)));
  return out;
}

precoder_item_s precoder(std::vector<precoder_coeff_item_s> coefficients)
{
  precoder_item_s item;
  item.precoder_coeff_list = std::move(coefficients);
  return item;
}

precoder_item_s precoder(std::vector<precoder_coeff_item_s> coefficients,
                         const std::vector<uint8_t>&        compression_hdr,
                         const std::vector<uint8_t>&        compression_param)
{
  precoder_item_s item = precoder(std::move(coefficients));
  item.compression_info.emplace();
  item.compression_info->precoder_compression_hdr   = octets_of(compression_hdr);
  item.compression_info->precoder_compression_param = octets_of(compression_param);
  return item;
}

dl_slot_to_be_sched_item_s sched_slot(slot_info_s                               slot_info,
                                      std::vector<dl_grant_item_s>              grants,
                                      std::vector<pdsch_smg_item_s>             smgs,
                                      std::vector<precoder_item_s>              precoders,
                                      std::vector<csi_rs_precoding_band_item_s> bands = {})
{
  dl_slot_to_be_sched_item_s item;
  item.slot_info                  = slot_info;
  item.dl_grant_list              = std::move(grants);
  item.pdsch_smg_list             = std::move(smgs);
  item.csi_rs_precoding_band_list = std::move(bands);
  item.precoder_list              = std::move(precoders);
  return item;
}

e2sm_llc_ctrl_msg_s scheduling(std::vector<dl_slot_to_be_sched_item_s> slots)
{
  e2sm_llc_ctrl_msg_s msg;
  msg.ctrl_type                              = e2sm_llc_ctrl_msg_s::ctrl_type_e::dl_sched_ctrl;
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list = std::move(slots);
  return msg;
}

/// The smallest DL scheduling control: one slot, one grant by DCI 1_0, one SMG, one precoder of one coefficient.
e2sm_llc_ctrl_msg_s minimal_scheduling()
{
  return scheduling({sched_slot(slot(513, slot_info_s::scs_e::scs_30, 19),
                                {grant(1, du_ue(7), {{4, 1500, std::nullopt}}, dci10(275, 3, 16, 0))},
                                {{0, std::nullopt, 0, 25, 2, 12}},
                                {precoder({{1, 0}})})});
}

dl_grant_outcome_item_s executed(uint8_t grant_id)
{
  dl_grant_outcome_item_s item;
  item.grant_id = grant_id;
  return item;
}

dl_grant_outcome_item_s not_executed(uint8_t grant_id, std::vector<sched_lc_outcome_item_s> channels)
{
  dl_grant_outcome_item_s item;
  item.grant_id                                                              = grant_id;
  item.execution_level.emplace<not_fully_executed_s>().sched_lc_outcome_list = std::move(channels);
  return item;
}

dl_sched_slot_outcome_item_s slot_outcome(slot_info_s                                             slot_info,
                                          std::vector<dl_grant_outcome_item_s>                    grants,
                                          std::vector<add_dl_alloc_item_s>                        additional = {},
                                          std::vector<csi_rs_precoding_bands_not_executed_item_s> bands      = {})
{
  dl_sched_slot_outcome_item_s item;
  item.slot_info                                = slot_info;
  item.dl_grant_outcome_list                    = std::move(grants);
  item.add_dl_alloc_list                        = std::move(additional);
  item.csi_rs_precoding_bands_not_executed_list = std::move(bands);
  return item;
}

e2sm_llc_ctrl_outcome_s sched_outcome(int16_t margin, std::vector<dl_sched_slot_outcome_item_s> slots)
{
  e2sm_llc_ctrl_outcome_s outcome;
  outcome.ctrl_type                               = e2sm_llc_ctrl_outcome_s::ctrl_type_e::dl_sched_params;
  outcome.dl_sched_params.received_timestamp      = {0xec, 0xc6, 0xc2, 0x20, 0x80, 0x00, 0x00, 0x00};
  outcome.dl_sched_params.processing_time_margin  = margin;
  outcome.dl_sched_params.sched_slot_outcome_list = std::move(slots);
  return outcome;
}

/// Additional allocation whose optional elements are the ones that the bits of \c combination name.
add_dl_alloc_item_s additional(unsigned combination)
{
  add_dl_alloc_item_s item;
  item.nof_bytes_sched = static_cast<int64_t>(combination) * 1000;
  if ((combination & 1U) != 0) {
    item.ue_id = du_ue(combination);
  }
  if ((combination & 2U) != 0) {
    item.lc_id = static_cast<uint8_t>(1 + combination % 32);
  }
  if ((combination & 4U) != 0) {
    item.start_symbol = combination % 14;
  }
  if ((combination & 8U) != 0) {
    item.nof_symbols = 14 - combination % 14;
  }
  if ((combination & 16U) != 0) {
    item.start_rb = combination * 4;
  }
  if ((combination & 32U) != 0) {
    item.nof_rbs = 300 - combination;
  }
  return item;
}

/// Packs two extension additions of a SEQUENCE, each an open type of three octets.
void pack_two_additions(bit_ref& bref)
{
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b11, 2), OCUDUASN_SUCCESS);
  for (unsigned addition = 0; addition != 2; ++addition) {
    ASSERT_EQ(pack_length(bref, 3U, true), OCUDUASN_SUCCESS);
    ASSERT_EQ(bref.align_bytes_zero(), OCUDUASN_SUCCESS);
    ASSERT_EQ(bref.pack(0xabcdef, 24), OCUDUASN_SUCCESS);
  }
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

// A control message or a control outcome with one bit inverted is refused or read as a value of the grammar, which
// packs again.
TEST(e2sm_llc_asn1, control_vectors_with_an_inverted_bit_are_refused_or_valid)
{
  unsigned nof_accepted = 0;
  for (const auto& vector : golden_vectors) {
    const std::string          type  = vector.type;
    const std::vector<uint8_t> bytes = from_hex(vector.hex);
    if ((type != "E2SM-LLC-ControlMessage" and type != "E2SM-LLC-ControlOutcome") or bytes.size() > 400) {
      continue;
    }
    for (size_t bit = 0; bit != bytes.size() * 8; ++bit) {
      std::vector<uint8_t> mutated = bytes;
      mutated[bit / 8] ^= static_cast<uint8_t>(0x80U >> (bit % 8));
      if (type == "E2SM-LLC-ControlMessage") {
        e2sm_llc_ctrl_msg_s msg;
        if (unpack_from(msg, mutated) == OCUDUASN_SUCCESS) {
          EXPECT_TRUE(packs(msg)) << vector.name << " bit " << bit;
          ++nof_accepted;
        }
      } else {
        e2sm_llc_ctrl_outcome_s outcome;
        if (unpack_from(outcome, mutated) == OCUDUASN_SUCCESS) {
          EXPECT_TRUE(packs(outcome)) << vector.name << " bit " << bit;
          ++nof_accepted;
        }
      }
    }
  }
  // Most inverted bits change a number and leave a valid value.
  EXPECT_GT(nof_accepted, 1000U);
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

TEST(e2sm_llc_asn1, ran_function_definition_of_the_control_services)
{
  e2sm_llc_ran_function_definition_s def;
  def.ran_function_name.ran_function_short_name.from_string("ORAN-E2SM-LLC");
  def.ran_function_name.ran_function_e2sm_o_id.from_string("1.3.6.1.4.1.53148.1.1.2.5");
  def.ran_function_name.ran_function_description.from_string("Lower Layers Control");
  def.ric_ctrl_style_list.resize(2);
  const char* style_names[]  = {"Logical Channels Handling Control", "Scheduling Parameters Control"};
  const char* action_names[] = {"DL Logical Channels Handling Control", "DL Scheduling Parameters Control"};
  for (unsigned i = 0; i != 2; ++i) {
    auto& style               = def.ric_ctrl_style_list[i];
    style.ric_ctrl_style_type = i + 1;
    style.ric_ctrl_style_name.from_string(style_names[i]);
    style.ric_ctrl_action_list.resize(1);
    style.ric_ctrl_action_list[0].ric_ctrl_action_id = 1;
    style.ric_ctrl_action_list[0].ric_ctrl_action_name.from_string(action_names[i]);
    style.ric_ctrl_hdr_format_type     = 1;
    style.ric_ctrl_msg_format_type     = 1;
    style.ric_ctrl_outcome_format_type = 1;
  }
  EXPECT_EQ(pack_of(def), golden("ran_function_definition_control_styles"));

  e2sm_llc_ran_function_definition_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("ran_function_definition_control_styles")), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.ric_ctrl_style_list.size(), 2U);
  EXPECT_EQ(decoded.ric_ctrl_style_list[1].ric_ctrl_style_type, 2);
  EXPECT_EQ(decoded.ric_ctrl_style_list[1].ric_ctrl_style_name.to_string(), "Scheduling Parameters Control");
  ASSERT_EQ(decoded.ric_ctrl_style_list[1].ric_ctrl_action_list.size(), 1U);
  EXPECT_EQ(decoded.ric_ctrl_style_list[1].ric_ctrl_action_list[0].ric_ctrl_action_id, 1U);
  EXPECT_EQ(decoded.ric_ctrl_style_list[1].ric_ctrl_action_list[0].ric_ctrl_action_name.to_string(),
            "DL Scheduling Parameters Control");
  EXPECT_FALSE(decoded.ric_ctrl_style_list[1].ric_call_process_id_format_type.has_value());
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
  hdr.ric_style_type = 2;
  EXPECT_EQ(pack_of(hdr), golden("control_header_style2"));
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

TEST(e2sm_llc_asn1, dl_scheduling_controls_by_dci_1_0)
{
  using scs_e = slot_info_s::scs_e;

  e2sm_llc_ctrl_msg_s msg = minimal_scheduling();
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_minimal"));

  // The DCI scrambled by the CS-RNTI, with and without the index of the SPS configuration.
  dci_10_s activate = dci10(1099, 15, 31, 3);
  activate.use_csi_rnti.emplace();
  dci_10_s deactivate = dci10(0, 0, 0, 0);
  deactivate.use_csi_rnti.emplace(dci_10_s::use_csi_rnti_s{7, dci_10_s::activation_e::deactivate});
  deactivate.vrb_to_prb_map_interleaved = true;
  dci_10_s indexed                      = dci10(37949, 1, 9, 1);
  indexed.use_csi_rnti.emplace(dci_10_s::use_csi_rnti_s{0, dci_10_s::activation_e::activate});
  dci_10_s interleaved                   = dci10(-1, 2, 10, 2);
  interleaved.vrb_to_prb_map_interleaved = true;

  msg = scheduling({sched_slot(slot(100, scs_e::scs_60, 39),
                               {grant(1, du_ue(7), {{4, 300, std::nullopt}}, activate),
                                grant(2, du_ue(8), {{5, 301, std::nullopt}}, deactivate, 0),
                                grant(3, du_ue(9), {{6, 302, std::nullopt}}, indexed),
                                grant(4, du_ue(10), {{7, 303, std::nullopt}}, interleaved, 1)},
                               {{1, 0, 0, 106, 2, 12}},
                               {precoder({{1, 0}}), precoder({{0, 1}})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_dci10_cs_rnti"));

  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_dci10_cs_rnti")), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_msg_s::ctrl_type_e::dl_sched_ctrl);
  EXPECT_TRUE(decoded.lc_handling_ctrl.lc_ue_id_list.empty());
  ASSERT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list.size(), 1U);
  const auto& decoded_slot = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0];
  EXPECT_EQ(decoded_slot.slot_info, slot(100, scs_e::scs_60, 39));
  ASSERT_EQ(decoded_slot.dl_grant_list.size(), 4U);
  EXPECT_EQ(std::get<dci_10_s>(decoded_slot.dl_grant_list[0].dl_ctrl_info_type), activate);
  EXPECT_EQ(std::get<dci_10_s>(decoded_slot.dl_grant_list[1].dl_ctrl_info_type), deactivate);
  EXPECT_EQ(std::get<dci_10_s>(decoded_slot.dl_grant_list[2].dl_ctrl_info_type), indexed);
  EXPECT_EQ(std::get<dci_10_s>(decoded_slot.dl_grant_list[3].dl_ctrl_info_type), interleaved);
  EXPECT_FALSE(decoded_slot.dl_grant_list[0].bwp_id.has_value());
  EXPECT_EQ(decoded_slot.dl_grant_list[1].bwp_id, 0);
  EXPECT_EQ(decoded_slot.dl_grant_list[3].bwp_id, 1);
  EXPECT_EQ(decoded_slot.dl_grant_list[3].grant_id, 4);
  EXPECT_EQ(decoded_slot.dl_grant_list[3].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 10U);
  EXPECT_EQ(decoded_slot.dl_grant_list[3].lc_list, (std::vector<lc_item_s>{{7, 303, std::nullopt}}));
  EXPECT_EQ(decoded_slot.pdsch_smg_list, (std::vector<pdsch_smg_item_s>{{1, 0, 0, 106, 2, 12}}));
  EXPECT_TRUE(decoded_slot.csi_rs_precoding_band_list.empty());
  ASSERT_EQ(decoded_slot.precoder_list.size(), 2U);
  EXPECT_EQ(decoded_slot.precoder_list[1].precoder_coeff_list, (std::vector<precoder_coeff_item_s>{{0, 1}}));

  // Semi-persistent resources have no DCI.
  msg = scheduling({sched_slot(slot(2, scs_e::scs_30, 5),
                               {grant(9, du_ue(7), {{4, 120, std::nullopt}}, semi_persistence_s{}, 2)},
                               {{0, std::nullopt, 4, 8, 1, 13}},
                               {precoder({{3, -4}})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_semi_persistence"));
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_semi_persistence")), OCUDUASN_SUCCESS);
  EXPECT_TRUE(std::holds_alternative<semi_persistence_s>(
      decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].dl_grant_list[0].dl_ctrl_info_type));

  // The elements of the DCI have the ranges of the grammar.
  for (const auto& spoil : std::initializer_list<void (*)(dci_10_s&)>{
           [](dci_10_s& dci) { dci.time_domain_res = 16; },
           [](dci_10_s& dci) { dci.mcs = 32; },
           [](dci_10_s& dci) { dci.redundancy_version = 4; },
           [](dci_10_s& dci) { dci.use_csi_rnti.emplace().sps_cfg_idx = 8; },
           [](dci_10_s& dci) { dci.use_csi_rnti.emplace().activation = static_cast<dci_10_s::activation_e>(2); }}) {
    dci_10_s dci = dci10(275, 3, 16, 0);
    EXPECT_TRUE(packs(dci));
    spoil(dci);
    EXPECT_FALSE(packs(dci));
  }
}

TEST(e2sm_llc_asn1, dl_scheduling_controls_by_dci_1_1)
{
  using scs_e = slot_info_s::scs_e;

  // Every optional element of the grant and of the DCI.
  dci_11_s full                           = dci11(bits({0xff, 0xff, 0x80}, 18), 15, 1, 27, 3, bits({0xa8}, 6), 1);
  full.use_csi_rnti.emplace().sps_cfg_idx = 7;
  full.carrier_ind                        = 7;
  full.vrb_to_prb_map_interleaved         = true;
  full.mcs_tb2                            = 31;
  full.redundancy_version_tb2             = 2;
  full.tx_cfg_ind                         = 5;
  full.srs_request                        = bits({0xa0}, 3);

  e2sm_llc_ctrl_msg_s msg = scheduling({sched_slot(slot(1023, scs_e::scs_120, 79),
                                                   {grant(63, du_ue(7, 0x4601), {{4, 1500, 700}}, full, 4)},
                                                   {{63, 31, 10, 52, 0, 14}},
                                                   {precoder({{127, -128}})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_dci11_every_field"));

  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_dci11_every_field")), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list.size(), 1U);
  const auto& decoded_grant = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].dl_grant_list[0];
  EXPECT_EQ(decoded_grant.grant_id, 63);
  EXPECT_EQ(decoded_grant.bwp_id, 4);
  EXPECT_EQ(decoded_grant.ue_id.gnb_du_ue_id().cell_rnti->c_rnti, 0x4601U);
  EXPECT_EQ(decoded_grant.lc_list, (std::vector<lc_item_s>{{4, 1500, 700}}));
  EXPECT_EQ(std::get<dci_11_s>(decoded_grant.dl_ctrl_info_type), full);
  EXPECT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].pdsch_smg_list,
            (std::vector<pdsch_smg_item_s>{{63, 31, 10, 52, 0, 14}}));

  // No optional element, and the bounds of the sizes of the BIT STRINGs.
  std::vector<uint8_t> resources(35);
  for (unsigned i = 0; i != 34; ++i) {
    resources[i] = static_cast<uint8_t>(i + 1);
  }
  resources[34]  = 0x80;
  dci_11_s plain = dci11(bits({}, 0), 0, 0, 0, 0, bits({0x90}, 4), 0);
  dci_11_s wide  = dci11(bits(resources, 273), 7, 0, 9, 1, bits({0x58}, 5), 1);
  wide.use_csi_rnti.emplace();
  dci_11_s srs    = dci11(bits({0x01}, 8), 1, 1, 1, 2, bits({0xfc}, 6), 0);
  srs.srs_request = bits({0x40}, 2);
  msg             = scheduling({sched_slot(slot(0, scs_e::scs_15, 0),
                                           {grant(1, du_ue(1), {{1, 1, std::nullopt}}, plain),
                                            grant(2, du_ue(2), {{32, 2, std::nullopt}}, wide),
                                            grant(3, du_ue(3), {{5, 3, std::nullopt}}, srs)},
                                           {{0, std::nullopt, 0, 1, 0, 1}},
                                           {precoder({{0, 0}})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_dci11_plain"));
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_dci11_plain")), OCUDUASN_SUCCESS);
  const auto& grants = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].dl_grant_list;
  ASSERT_EQ(grants.size(), 3U);
  EXPECT_EQ(std::get<dci_11_s>(grants[0].dl_ctrl_info_type), plain);
  EXPECT_EQ(std::get<dci_11_s>(grants[1].dl_ctrl_info_type), wide);
  EXPECT_EQ(std::get<dci_11_s>(grants[2].dl_ctrl_info_type), srs);

  // The elements of the DCI have the ranges and the sizes of the grammar.
  for (const auto& spoil :
       std::initializer_list<void (*)(dci_11_s&)>{[](dci_11_s& dci) { dci.use_csi_rnti.emplace().sps_cfg_idx = 8; },
                                                  [](dci_11_s& dci) { dci.carrier_ind = 0; },
                                                  [](dci_11_s& dci) { dci.carrier_ind = 8; },
                                                  [](dci_11_s& dci) { dci.time_domain_res = 16; },
                                                  [](dci_11_s& dci) { dci.prb_bundling_size_ind = 2; },
                                                  [](dci_11_s& dci) { dci.mcs_tb1 = 32; },
                                                  [](dci_11_s& dci) { dci.redundancy_version_tb1 = 4; },
                                                  [](dci_11_s& dci) { dci.mcs_tb2 = 32; },
                                                  [](dci_11_s& dci) { dci.redundancy_version_tb2 = 4; },
                                                  [](dci_11_s& dci) { dci.ant_ports = bits({0xe0}, 3); },
                                                  [](dci_11_s& dci) { dci.ant_ports = bits({0xfe}, 7); },
                                                  [](dci_11_s& dci) { dci.ant_ports = bits({}, 0); },
                                                  [](dci_11_s& dci) { dci.tx_cfg_ind = 8; },
                                                  [](dci_11_s& dci) { dci.srs_request = bits({0x80}, 1); },
                                                  [](dci_11_s& dci) { dci.srs_request = bits({0xf0}, 4); },
                                                  [](dci_11_s& dci) { dci.dmrs_seq_init = 2; },
                                                  [](dci_11_s& dci) { dci.freq_domain_res = bits({0xff}, 9); }}) {
    dci_11_s dci = full;
    EXPECT_TRUE(packs(dci));
    spoil(dci);
    EXPECT_FALSE(packs(dci));
  }
}

TEST(e2sm_llc_asn1, dl_scheduling_controls_of_several_slots_grants_and_bands)
{
  using scs_e = slot_info_s::scs_e;

  // Two slots with grants of the three kinds and logical channels in one and in two transport blocks.
  dci_11_s two_blocks               = dci11(bits({0xf0, 0x0f}, 16), 4, 0, 20, 0, bits({0x20}, 4), 0);
  two_blocks.mcs_tb2                = 18;
  two_blocks.redundancy_version_tb2 = 0;
  e2sm_llc_ctrl_msg_s msg =
      scheduling({sched_slot(slot(513, scs_e::scs_30, 19),
                             {grant(1,
                                    du_ue(7, 0x4601),
                                    {{4, 1500, std::nullopt}, {5, 20, 10}, {1, 0, std::nullopt}},
                                    dci10(275, 3, 16, 0)),
                              grant(2, du_ue(8), {{4, 9000, 9000}, {32, 1, 2}}, two_blocks, 1),
                              grant(3, du_ue(9), {{6, 64, std::nullopt}}, semi_persistence_s{})},
                             {{0, std::nullopt, 0, 25, 2, 12}, {1, 3, 25, 27, 2, 12}},
                             {precoder({{1, 0}, {0, 1}}), precoder({{-1, 0}, {0, -1}, {16384, -16384}})}),
                  sched_slot(slot(514, scs_e::scs_30, 0),
                             {grant(1, du_ue(7, 0x4601), {{4, 800, std::nullopt}}, dci10(550, 0, 5, 2)),
                              grant(2,
                                    du_ue(4294967295ULL),
                                    {{9, 1, std::nullopt}, {10, 2, std::nullopt}, {11, 3, std::nullopt}, {12, 4, 5}},
                                    dci10(12, 1, 0, 1))},
                             {{0, std::nullopt, 0, 52, 0, 14}},
                             {precoder({{32767, -32768}})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_two_slots"));

  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_two_slots")), OCUDUASN_SUCCESS);
  const auto& slots = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list;
  ASSERT_EQ(slots.size(), 2U);
  EXPECT_EQ(slots[1].slot_info, slot(514, scs_e::scs_30, 0));
  ASSERT_EQ(slots[0].dl_grant_list.size(), 3U);
  EXPECT_EQ(slots[0].dl_grant_list[0].lc_list,
            (std::vector<lc_item_s>{{4, 1500, std::nullopt}, {5, 20, 10}, {1, 0, std::nullopt}}));
  EXPECT_EQ(slots[0].dl_grant_list[1].lc_list, (std::vector<lc_item_s>{{4, 9000, 9000}, {32, 1, 2}}));
  EXPECT_EQ(std::get<dci_11_s>(slots[0].dl_grant_list[1].dl_ctrl_info_type), two_blocks);
  EXPECT_TRUE(std::holds_alternative<semi_persistence_s>(slots[0].dl_grant_list[2].dl_ctrl_info_type));
  EXPECT_EQ(slots[0].pdsch_smg_list,
            (std::vector<pdsch_smg_item_s>{{0, std::nullopt, 0, 25, 2, 12}, {1, 3, 25, 27, 2, 12}}));
  EXPECT_EQ(slots[0].precoder_list[1].precoder_coeff_list,
            (std::vector<precoder_coeff_item_s>{{-1, 0}, {0, -1}, {16384, -16384}}));
  ASSERT_EQ(slots[1].dl_grant_list.size(), 2U);
  EXPECT_EQ(slots[1].dl_grant_list[1].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 4294967295ULL);
  EXPECT_EQ(slots[1].dl_grant_list[1].lc_list.back(), (lc_item_s{12, 4, 5}));

  // CSI-RS precoding bands at the bounds of their elements.
  msg = scheduling({sched_slot(
      slot(7, scs_e::scs_15, 9),
      {grant(1, du_ue(7), {{4, 100, std::nullopt}}, dci10(1, 1, 1, 1))},
      {{2, std::nullopt, 0, 24, 0, 14}},
      {precoder({{1, 1}}), precoder({{2, 2}}), precoder({{3, 3}})},
      {band(0, du_ue(7), 0, 0, 52), band(63, du_ue(8, 0x4601), 191, 52, 54), band(1, du_ue(9), 100, 270, 5)})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_csi_rs_bands"));
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_csi_rs_bands")), OCUDUASN_SUCCESS);
  const auto& bands = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].csi_rs_precoding_band_list;
  ASSERT_EQ(bands.size(), 3U);
  EXPECT_EQ(bands[1].precoder_id, 63);
  EXPECT_EQ(bands[1].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 8U);
  EXPECT_EQ(bands[1].nzp_csi_rs_res_id, 191);
  EXPECT_EQ(bands[1].start_rb, 52);
  EXPECT_EQ(bands[2].nof_rbs, 5);
  auto& band_list          = msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0].csi_rs_precoding_band_list;
  band_list[0].precoder_id = 64;
  EXPECT_FALSE(packs(msg));
  band_list[0].precoder_id       = 0;
  band_list[0].nzp_csi_rs_res_id = 192;
  EXPECT_FALSE(packs(msg));
  band_list.assign(maxnoof_csi_rs_precoding_bands, band(0, du_ue(7), 0, 0, 52));
  EXPECT_TRUE(packs(msg));
  band_list.push_back(band(0, du_ue(7), 0, 0, 52));
  EXPECT_FALSE(packs(msg));
}

TEST(e2sm_llc_asn1, precoders_and_unconstrained_integers_of_a_dl_scheduling_control)
{
  using scs_e             = slot_info_s::scs_e;
  const int64_t int64_max = std::numeric_limits<int64_t>::max();
  const int64_t int64_min = std::numeric_limits<int64_t>::min();

  // Coefficients at the limits of 1, 2, 4 and 8 octets, with and without compression information.
  const std::vector<precoder_coeff_item_s> compressed = {
      {0, -1}, {127, -128}, {128, -129}, {32767, -32768}, {32768, -32769}, {2147483647LL, -2147483648LL}};
  const std::vector<precoder_coeff_item_s> extreme = {{2147483648LL, -2147483649LL}, {int64_max, int64_min}};
  const std::vector<pdsch_smg_item_s>      one_smg = {{0, std::nullopt, 0, 24, 0, 14}};
  const std::vector<dl_grant_item_s> one_grant     = {grant(1, du_ue(7), {{4, 100, std::nullopt}}, dci10(1, 1, 1, 1))};

  e2sm_llc_ctrl_msg_s msg = scheduling(
      {sched_slot(slot(8, scs_e::scs_30, 8),
                  one_grant,
                  {{0, std::nullopt, 0, 24, 0, 14}, {1, std::nullopt, 24, 24, 0, 14}, {2, std::nullopt, 48, 4, 0, 14}},
                  {precoder(compressed, {0x91}, {0x01, 0x02, 0x03}), precoder(extreme), precoder({{5, 6}}, {}, {})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_precoder_compression"));

  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_precoder_compression")), OCUDUASN_SUCCESS);
  const auto& precoders = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list;
  ASSERT_EQ(precoders.size(), 3U);
  ASSERT_TRUE(precoders[0].compression_info.has_value());
  EXPECT_EQ(precoders[0].compression_info->precoder_compression_hdr.to_string(), "91");
  EXPECT_EQ(precoders[0].compression_info->precoder_compression_param.to_string(), "010203");
  EXPECT_EQ(precoders[0].precoder_coeff_list, compressed);
  EXPECT_FALSE(precoders[1].compression_info.has_value());
  EXPECT_EQ(precoders[1].precoder_coeff_list, extreme);
  ASSERT_TRUE(precoders[2].compression_info.has_value());
  EXPECT_EQ(precoders[2].compression_info->precoder_compression_hdr.size(), 0U);
  EXPECT_EQ(precoders[2].compression_info->precoder_compression_param.size(), 0U);

  // 300 coefficients.
  std::vector<precoder_coeff_item_s> many;
  for (int i = 0; i != 300; ++i) {
    many.push_back({i * 100 - 15000, 15000 - i * 101});
  }
  msg = scheduling({sched_slot(slot(8, scs_e::scs_30, 9), one_grant, one_smg, {precoder(many, {0x91}, {0x00})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_300_coefficients"));
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_300_coefficients")), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list[0].precoder_coeff_list, many);

  // The largest precoder of the grammar survives a round trip, and one more coefficient is refused.
  many.assign(maxnoof_precoder_coeffs, {-70000, 70000});
  many.back()                                                                        = {int64_min, int64_max};
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list[0].precoder_coeff_list = many;
  const std::vector<uint8_t> largest                                                 = pack_of(msg);
  ASSERT_EQ(unpack_from(decoded, largest), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list[0].precoder_coeff_list, many);
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list[0].precoder_coeff_list.push_back({0, 0});
  EXPECT_FALSE(packs(msg));
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list[0].precoder_coeff_list.clear();
  EXPECT_FALSE(packs(msg));

  // Numbers of bytes, resources and an SMG that take 1 to 8 octets.
  msg = scheduling({sched_slot(slot(9, scs_e::scs_30, 1),
                               {grant(1,
                                      du_ue(7),
                                      {{1, 0, 127},
                                       {2, 128, 255},
                                       {3, 256, 32767},
                                       {4, 32768, 65535},
                                       {5, 65536, 8388607},
                                       {6, 8388608, 2147483647LL},
                                       {7, 2147483648LL, 4294967296LL},
                                       {8, 1099511627775LL, int64_max},
                                       {9, -1, int64_min}},
                                      dci10(2147483648LL, 0, 0, 0))},
                               {{0, std::nullopt, 65536, 2147483648LL, -129, 1099511627776LL}},
                               {precoder({{0, 0}})})});
  EXPECT_EQ(pack_of(msg), golden("control_dl_sched_large_integers"));
  ASSERT_EQ(unpack_from(decoded, golden("control_dl_sched_large_integers")), OCUDUASN_SUCCESS);
  const auto& decoded_slot = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0];
  EXPECT_EQ(decoded_slot.dl_grant_list[0].lc_list,
            msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0].dl_grant_list[0].lc_list);
  EXPECT_EQ(std::get<dci_10_s>(decoded_slot.dl_grant_list[0].dl_ctrl_info_type).freq_domain_res, 2147483648LL);
  EXPECT_EQ(decoded_slot.pdsch_smg_list, msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0].pdsch_smg_list);
}

TEST(e2sm_llc_asn1, bounds_of_a_dl_scheduling_control)
{
  using scs_e = slot_info_s::scs_e;

  // The largest lists of a slot: 63 grants, 63 logical channels in the first of them, 63 SMGs.
  std::vector<dl_grant_item_s>  grants;
  std::vector<pdsch_smg_item_s> smgs;
  std::vector<precoder_item_s>  precoders;
  for (unsigned i = 0; i != 63; ++i) {
    std::vector<lc_item_s> channels = {{static_cast<uint8_t>(1 + i % 32), i * 100, std::nullopt}};
    if (i == 0) {
      channels.clear();
      for (unsigned j = 0; j != 63; ++j) {
        channels.push_back({static_cast<uint8_t>(1 + j % 32), j, std::nullopt});
      }
    }
    grants.push_back(
        grant(static_cast<uint8_t>(1 + i),
              du_ue(1000 + i),
              channels,
              dci10(i, static_cast<uint8_t>(i % 16), static_cast<uint8_t>(i % 32), static_cast<uint8_t>(i % 4))));
    smgs.push_back({static_cast<uint8_t>(i), std::nullopt, i * 4, 4, 2, 12});
  }
  for (int i = 0; i != 64; ++i) {
    precoders.push_back(precoder({{i, -i}}));
  }
  e2sm_llc_ctrl_msg_s  msg   = scheduling({sched_slot(slot(10, scs_e::scs_30, 10), grants, smgs, precoders)});
  std::vector<uint8_t> bytes = pack_of(msg);
  EXPECT_EQ(bytes, golden("control_dl_sched_63_grants"));

  // A count of 64 grants is refused when unpacking. The sixth octet starts with the count of grants less one.
  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].dl_grant_list.size(), 63U);
  ASSERT_EQ(bytes[5] & 0xfcU, 62U << 2U);
  bytes[5] |= 0x04U;
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);

  // One more item than the grammar holds, and one less than it asks for, in every list.
  auto& item = msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0];
  item.dl_grant_list.push_back(grants[0]);
  EXPECT_FALSE(packs(msg));
  item.dl_grant_list.clear();
  EXPECT_FALSE(packs(msg));
  item.dl_grant_list = {grants[1]};
  EXPECT_TRUE(packs(msg));
  item.dl_grant_list[0].lc_list.assign(maxnoof_lcs + 1, {1, 0, std::nullopt});
  EXPECT_FALSE(packs(msg));
  item.dl_grant_list[0].lc_list.clear();
  EXPECT_FALSE(packs(msg));
  item.dl_grant_list[0].lc_list = {{1, 0, std::nullopt}};
  EXPECT_TRUE(packs(msg));
  item.pdsch_smg_list.push_back(smgs[0]);
  EXPECT_FALSE(packs(msg));
  item.pdsch_smg_list.clear();
  EXPECT_FALSE(packs(msg));
  item.pdsch_smg_list = {smgs[0]};
  item.precoder_list.assign(maxnoof_precoders, precoder({{1, 0}}));
  EXPECT_TRUE(packs(msg));
  item.precoder_list.push_back(precoder({{1, 0}}));
  EXPECT_FALSE(packs(msg));
  item.precoder_list.clear();
  EXPECT_FALSE(packs(msg));
  item.precoder_list = {precoder({{1, 0}})};
  EXPECT_TRUE(packs(msg));
  const dl_slot_to_be_sched_item_s small = item;
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list.assign(maxnoof_sched_dl_slots, small);
  EXPECT_TRUE(packs(msg));
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list.push_back(small);
  EXPECT_FALSE(packs(msg));
  msg.dl_sched_ctrl.dl_slot_to_be_sched_list.clear();
  EXPECT_FALSE(packs(msg));

  // The ranges of the elements of a grant, of a logical channel and of an SMG.
  for (const auto& spoil : std::initializer_list<void (*)(dl_slot_to_be_sched_item_s&)>{
           [](dl_slot_to_be_sched_item_s& s) { s.dl_grant_list[0].grant_id = 0; },
           [](dl_slot_to_be_sched_item_s& s) { s.dl_grant_list[0].grant_id = 64; },
           [](dl_slot_to_be_sched_item_s& s) { s.dl_grant_list[0].bwp_id = 5; },
           [](dl_slot_to_be_sched_item_s& s) { s.dl_grant_list[0].lc_list[0].lc_id = 0; },
           [](dl_slot_to_be_sched_item_s& s) { s.dl_grant_list[0].lc_list[0].lc_id = 33; },
           [](dl_slot_to_be_sched_item_s& s) { s.pdsch_smg_list[0].precoder_id = 64; },
           [](dl_slot_to_be_sched_item_s& s) { s.pdsch_smg_list[0].smg_prio = 32; },
           [](dl_slot_to_be_sched_item_s& s) { s.slot_info.slot_index = 20; }}) {
    msg = minimal_scheduling();
    EXPECT_TRUE(packs(msg));
    spoil(msg.dl_sched_ctrl.dl_slot_to_be_sched_list[0]);
    EXPECT_FALSE(packs(msg));
  }

  // A control type outside the two of the grammar is refused.
  msg           = minimal_scheduling();
  msg.ctrl_type = static_cast<e2sm_llc_ctrl_msg_s::ctrl_type_e>(2);
  EXPECT_FALSE(packs(msg));
}

// A count of coefficients that the octets left cannot hold is refused before anything is allocated for it, and an
// INTEGER of more than eight octets is refused.
TEST(e2sm_llc_asn1, hostile_counts_and_integers_are_refused)
{
  // The reference control ends with the count of coefficients less one in two octets, the extension bit of the one
  // coefficient, and a length and a content octet for each of its two numbers.
  const std::vector<uint8_t> reference = golden("control_dl_sched_minimal");
  ASSERT_GT(reference.size(), 7U);
  const size_t         count_at = reference.size() - 7;
  e2sm_llc_ctrl_msg_s  decoded;
  std::vector<uint8_t> bytes = reference;
  ASSERT_EQ(bytes[count_at], 0x00);
  ASSERT_EQ(bytes[count_at + 1], 0x00);
  bytes[count_at]     = 0xff;
  bytes[count_at + 1] = 0xfe;
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  bytes[count_at + 1] = 0xff;
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  // Two coefficients announced, one present.
  bytes[count_at]     = 0x00;
  bytes[count_at + 1] = 0x01;
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);

  // The last coefficient in eight octets is read; in nine octets and in none it is refused.
  bytes = reference;
  bytes.resize(reference.size() - 2);
  const std::vector<uint8_t> prefix = bytes;
  bytes.push_back(0x08);
  bytes.insert(bytes.end(), {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe});
  ASSERT_EQ(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0].precoder_list[0].precoder_coeff_list[0].precoder_coeff_q,
            -2);
  bytes = prefix;
  bytes.push_back(0x09);
  bytes.insert(bytes.end(), {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe});
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  bytes = prefix;
  bytes.push_back(0x00);
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  // A length of 16384 octets and more, which X.691 encodes in fragments.
  bytes = prefix;
  bytes.push_back(0xc1);
  bytes.resize(bytes.size() + 16384, 0x00);
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);

  // The style type of a control header in nine octets.
  e2sm_llc_ctrl_hdr_s hdr;
  EXPECT_EQ(unpack_from(hdr, {0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00}),
            OCUDUASN_SUCCESS);
  EXPECT_EQ(hdr.ric_style_type, 2);
  EXPECT_NE(unpack_from(hdr, {0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00}),
            OCUDUASN_SUCCESS);

  // A control message that ends at its control type holds no control.
  EXPECT_NE(unpack_from(decoded, {0x08}), OCUDUASN_SUCCESS);
  EXPECT_NE(unpack_from(decoded, {0x08, 0x00, 0x00}), OCUDUASN_SUCCESS);
  e2sm_llc_ctrl_outcome_s outcome;
  EXPECT_NE(unpack_from(outcome, {0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}), OCUDUASN_SUCCESS);
}

TEST(e2sm_llc_asn1, control_outcomes_of_the_dl_scheduling)
{
  using scs_e = slot_info_s::scs_e;

  e2sm_llc_ctrl_outcome_s outcome =
      sched_outcome(330,
                    {slot_outcome(slot(513, scs_e::scs_30, 19), {executed(1), executed(2), executed(3)}),
                     slot_outcome(slot(514, scs_e::scs_30, 0), {executed(1), executed(2)})});
  EXPECT_EQ(pack_of(outcome), golden("control_outcome_dl_sched_fully_executed"));

  // Grants not fully executed, with the causes 0 to 6.
  outcome = sched_outcome(
      -1,
      {slot_outcome(slot(513, scs_e::scs_30, 19),
                    {executed(1), not_executed(2, {{4, 4500, 5}, {32, 0, 2}}), not_executed(63, {{6, 0, 4}})}),
       slot_outcome(slot(514, scs_e::scs_30, 0),
                    {not_executed(1,
                                  {{1, 0, 0},
                                   {2, 10, 1},
                                   {3, 200, 2},
                                   {4, 3000, 3},
                                   {5, 40000, 4},
                                   {6, 500000, 5},
                                   {7, 2147483648LL, 6}}),
                     executed(2)})});
  EXPECT_EQ(pack_of(outcome), golden("control_outcome_dl_sched_mixed"));

  e2sm_llc_ctrl_outcome_s decoded;
  ASSERT_EQ(unpack_from(decoded, golden("control_outcome_dl_sched_mixed")), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_outcome_s::ctrl_type_e::dl_sched_params);
  EXPECT_EQ(decoded.dl_sched_params.received_timestamp, outcome.dl_sched_params.received_timestamp);
  EXPECT_EQ(decoded.dl_sched_params.processing_time_margin, -1);
  const auto& slots = decoded.dl_sched_params.sched_slot_outcome_list;
  ASSERT_EQ(slots.size(), 2U);
  EXPECT_EQ(slots[0].slot_info, slot(513, scs_e::scs_30, 19));
  ASSERT_EQ(slots[0].dl_grant_outcome_list.size(), 3U);
  EXPECT_TRUE(std::holds_alternative<fully_executed_s>(slots[0].dl_grant_outcome_list[0].execution_level));
  EXPECT_EQ(slots[0].dl_grant_outcome_list[1].grant_id, 2);
  EXPECT_EQ(std::get<not_fully_executed_s>(slots[0].dl_grant_outcome_list[1].execution_level).sched_lc_outcome_list,
            (std::vector<sched_lc_outcome_item_s>{{4, 4500, 5}, {32, 0, 2}}));
  EXPECT_EQ(slots[0].dl_grant_outcome_list[2].grant_id, 63);
  const auto& causes =
      std::get<not_fully_executed_s>(slots[1].dl_grant_outcome_list[0].execution_level).sched_lc_outcome_list;
  ASSERT_EQ(causes.size(), 7U);
  for (unsigned i = 0; i != 7; ++i) {
    EXPECT_EQ(causes[i].cause, i);
  }
  EXPECT_EQ(causes[6].nof_bytes_sched, 2147483648LL);
  EXPECT_TRUE(slots[1].add_dl_alloc_list.empty());
  EXPECT_TRUE(slots[1].csi_rs_precoding_bands_not_executed_list.empty());

  // The outcome of the logical channel handling still decodes, and clears what the other alternative left.
  ASSERT_EQ(unpack_from(decoded, golden("control_outcome_lc")), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_outcome_s::ctrl_type_e::lc_handling);
  EXPECT_TRUE(decoded.dl_sched_params.sched_slot_outcome_list.empty());

  // Additional allocations with every combination of their six optional elements.
  std::vector<add_dl_alloc_item_s> first, second;
  for (unsigned i = 0; i != 32; ++i) {
    first.push_back(additional(i));
    second.push_back(additional(32 + i));
  }
  outcome = sched_outcome(100,
                          {slot_outcome(slot(1, scs_e::scs_30, 1), {executed(1)}, first),
                           slot_outcome(slot(1, scs_e::scs_30, 2), {executed(1)}, second)});
  EXPECT_EQ(pack_of(outcome), golden("control_outcome_dl_sched_additional_allocations"));
  ASSERT_EQ(unpack_from(decoded, golden("control_outcome_dl_sched_additional_allocations")), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.dl_sched_params.sched_slot_outcome_list.size(), 2U);
  for (unsigned i = 0; i != 64; ++i) {
    const auto& item     = decoded.dl_sched_params.sched_slot_outcome_list[i / 32].add_dl_alloc_list[i % 32];
    const auto  expected = additional(i);
    EXPECT_EQ(item.ue_id.has_value(), (i & 1U) != 0) << i;
    if (item.ue_id.has_value()) {
      EXPECT_EQ(item.ue_id->gnb_du_ue_id().gnb_cu_ue_f1ap_id, i);
    }
    EXPECT_EQ(item.lc_id, expected.lc_id) << i;
    EXPECT_EQ(item.nof_bytes_sched, expected.nof_bytes_sched) << i;
    EXPECT_EQ(item.start_symbol, expected.start_symbol) << i;
    EXPECT_EQ(item.nof_symbols, expected.nof_symbols) << i;
    EXPECT_EQ(item.start_rb, expected.start_rb) << i;
    EXPECT_EQ(item.nof_rbs, expected.nof_rbs) << i;
  }

  // CSI-RS precoding bands not executed, with the causes 0 to 4.
  outcome = sched_outcome(
      12,
      {slot_outcome(slot(7, scs_e::scs_15, 9), {executed(1)}, {}, {{0, 0}, {1, 1}, {2, 2}, {62, 3}, {63, 4}}),
       slot_outcome(
           slot(8, scs_e::scs_15, 0), {not_executed(5, {{4, 1, 1}})}, {additional(1), additional(62)}, {{3, 1}})});
  EXPECT_EQ(pack_of(outcome), golden("control_outcome_dl_sched_csi_rs_not_executed"));
  ASSERT_EQ(unpack_from(decoded, golden("control_outcome_dl_sched_csi_rs_not_executed")), OCUDUASN_SUCCESS);
  EXPECT_EQ(decoded.dl_sched_params.sched_slot_outcome_list[0].csi_rs_precoding_bands_not_executed_list,
            (std::vector<csi_rs_precoding_bands_not_executed_item_s>{{0, 0}, {1, 1}, {2, 2}, {62, 3}, {63, 4}}));
  EXPECT_EQ(decoded.dl_sched_params.sched_slot_outcome_list[1].csi_rs_precoding_bands_not_executed_list,
            (std::vector<csi_rs_precoding_bands_not_executed_item_s>{{3, 1}}));
  EXPECT_EQ(decoded.dl_sched_params.sched_slot_outcome_list[1].add_dl_alloc_list.size(), 2U);
}

TEST(e2sm_llc_asn1, bounds_of_a_control_outcome_of_the_dl_scheduling)
{
  using scs_e = slot_info_s::scs_e;

  // The bounds of the processing time margin, and zero.
  const std::pair<const char*, int16_t> margins[] = {{"control_outcome_dl_sched_margin_min", -32767},
                                                     {"control_outcome_dl_sched_margin_zero", 0},
                                                     {"control_outcome_dl_sched_margin_max", 32767}};
  for (const auto& [name, margin] : margins) {
    const auto outcome = sched_outcome(margin, {slot_outcome(slot(0, scs_e::scs_15, 0), {executed(1)})});
    EXPECT_EQ(pack_of(outcome), golden(name));
    e2sm_llc_ctrl_outcome_s decoded;
    ASSERT_EQ(unpack_from(decoded, golden(name)), OCUDUASN_SUCCESS);
    EXPECT_EQ(decoded.dl_sched_params.processing_time_margin, margin);
  }
  EXPECT_FALSE(packs(sched_outcome(-32768, {slot_outcome(slot(0, scs_e::scs_15, 0), {executed(1)})})));
  // The 16 bits of the margin hold one value more than its range, which is refused.
  std::vector<uint8_t> bytes = golden("control_outcome_dl_sched_margin_max");
  ASSERT_EQ(bytes[9], 0xff);
  ASSERT_EQ(bytes[10], 0xfe);
  bytes[10] = 0xff;
  e2sm_llc_ctrl_outcome_s decoded;
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);

  // The largest lists of a slot outcome.
  std::vector<sched_lc_outcome_item_s>                    channels;
  std::vector<dl_grant_outcome_item_s>                    grants;
  std::vector<add_dl_alloc_item_s>                        allocations;
  std::vector<csi_rs_precoding_bands_not_executed_item_s> bands;
  for (unsigned i = 0; i != 63; ++i) {
    channels.push_back({static_cast<uint8_t>(1 + i % 32), i, i % 7});
    allocations.push_back(additional(i));
    bands.push_back({static_cast<uint8_t>(i), i % 5});
  }
  grants.push_back(not_executed(1, channels));
  for (unsigned i = 1; i != 63; ++i) {
    grants.push_back(executed(static_cast<uint8_t>(1 + i)));
  }
  e2sm_llc_ctrl_outcome_s outcome =
      sched_outcome(-32767, {slot_outcome(slot(10, scs_e::scs_30, 10), grants, allocations, bands)});
  bytes = pack_of(outcome);
  EXPECT_EQ(bytes, golden("control_outcome_dl_sched_63_grants"));

  // A count of 64 grants is refused when unpacking. The count of slots follows the margin, then the slot in four
  // octets, then the count of grants less one in the first six bits of an octet.
  ASSERT_EQ(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.dl_sched_params.sched_slot_outcome_list[0].dl_grant_outcome_list.size(), 63U);
  ASSERT_EQ(bytes[16] & 0xfcU, 62U << 2U);
  bytes[16] |= 0x04U;
  EXPECT_NE(unpack_from(decoded, bytes), OCUDUASN_SUCCESS);

  // One more item than the grammar holds, and one less than it asks for, in every list.
  auto& item = outcome.dl_sched_params.sched_slot_outcome_list[0];
  item.dl_grant_outcome_list.push_back(executed(1));
  EXPECT_FALSE(packs(outcome));
  item.dl_grant_outcome_list.clear();
  EXPECT_FALSE(packs(outcome));
  item.dl_grant_outcome_list = {executed(1)};
  EXPECT_TRUE(packs(outcome));
  item.add_dl_alloc_list.push_back(additional(0));
  EXPECT_FALSE(packs(outcome));
  item.add_dl_alloc_list.clear();
  EXPECT_TRUE(packs(outcome));
  item.csi_rs_precoding_bands_not_executed_list.push_back({0, 0});
  EXPECT_FALSE(packs(outcome));
  item.csi_rs_precoding_bands_not_executed_list = {{64, 0}};
  EXPECT_FALSE(packs(outcome));
  item.csi_rs_precoding_bands_not_executed_list.clear();
  EXPECT_TRUE(packs(outcome));
  item.dl_grant_outcome_list = {not_executed(1, {})};
  EXPECT_FALSE(packs(outcome));
  channels.push_back({1, 0, 0});
  item.dl_grant_outcome_list = {not_executed(1, channels)};
  EXPECT_FALSE(packs(outcome));
  item.dl_grant_outcome_list = {not_executed(1, {{33, 0, 0}})};
  EXPECT_FALSE(packs(outcome));
  item.dl_grant_outcome_list = {executed(0)};
  EXPECT_FALSE(packs(outcome));
  item.dl_grant_outcome_list = {executed(64)};
  EXPECT_FALSE(packs(outcome));
  item.dl_grant_outcome_list = {executed(63)};
  item.add_dl_alloc_list     = {additional(2)};
  EXPECT_TRUE(packs(outcome));
  item.add_dl_alloc_list[0].lc_id = 33;
  EXPECT_FALSE(packs(outcome));
  item.add_dl_alloc_list.clear();
  const dl_sched_slot_outcome_item_s small = item;
  outcome.dl_sched_params.sched_slot_outcome_list.assign(maxnoof_sched_dl_slots, small);
  EXPECT_TRUE(packs(outcome));
  outcome.dl_sched_params.sched_slot_outcome_list.push_back(small);
  EXPECT_FALSE(packs(outcome));
  outcome.dl_sched_params.sched_slot_outcome_list.clear();
  EXPECT_FALSE(packs(outcome));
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

// The SEQUENCEs of a DL scheduling control that carry extension additions of a later version of the grammar are read,
// and the additions are skipped.
TEST(e2sm_llc_asn1, unknown_extension_additions_of_a_dl_scheduling_control_are_skipped)
{
  const e2sm_llc_ctrl_msg_s reference = minimal_scheduling();
  const auto&               ref_slot  = reference.dl_sched_ctrl.dl_slot_to_be_sched_list[0];
  const auto&               ref_grant = ref_slot.dl_grant_list[0];

  byte_buffer buf;
  bit_ref     bref(buf);
  // E2SM-LLC-ControlMessage, the choice of formats, format 1 and the choice of control types, without additions; the
  // second control type.
  ASSERT_EQ(bref.pack(0b00001, 5), OCUDUASN_SUCCESS);
  // DlSchedulingControl with additions and one slot.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  // DlSlotToBeScheduled-Item with additions and one grant.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(ref_slot.slot_info.pack(bref), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  // DlGrant-Item with additions and without bwpID.
  ASSERT_EQ(bref.pack(0b10, 2), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(ref_grant.grant_id - 1, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(asn1::pack(bref, ref_grant.ue_id), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  // LogicalChannel-Item with additions and without noofBytes-TB2.
  ASSERT_EQ(bref.pack(0b10, 2), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(ref_grant.lc_list[0].lc_id - 1, 5), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, ref_grant.lc_list[0].nof_bytes_tb1, false, true),
            OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  // The first alternative of dlControlInfoType: Dci-10 with additions, with useCsiRnti, without vrbToPrbMapping.
  ASSERT_EQ(bref.pack(0b000, 3), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b110, 3), OCUDUASN_SUCCESS);
  // useCsiRnti with additions, without spsConfigIndex, which deactivates.
  ASSERT_EQ(bref.pack(0b101, 3), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 275, false, true), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(3, 5), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(16, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 3), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  // Additions of the grant.
  pack_two_additions(bref);
  // One PdschSMG-Item with additions and without smgPriority.
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b10, 2), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 7), OCUDUASN_SUCCESS);
  for (int64_t number : {0, 25, 2, 12}) {
    ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, number, false, true), OCUDUASN_SUCCESS);
  }
  pack_two_additions(bref);
  // No CSI-RS precoding band; one Precoder-Item with additions and with compressionInformation, which has additions
  // and two empty OCTET STRINGs.
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 8), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b11, 2), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  for (unsigned string = 0; string != 2; ++string) {
    ASSERT_EQ(pack_length(bref, 0U, true), OCUDUASN_SUCCESS);
  }
  pack_two_additions(bref);
  // One PrecoderCoeff-Item with additions.
  ASSERT_EQ(pack_length(bref, 1U, 1U, maxnoof_precoder_coeffs, true), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 1, false, true), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 0, false, true), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  // Additions of the precoder, of the slot and of the control.
  pack_two_additions(bref);
  pack_two_additions(bref);
  pack_two_additions(bref);

  e2sm_llc_ctrl_msg_s decoded;
  ASSERT_EQ(unpack_from(decoded, std::vector<uint8_t>(buf.begin(), buf.end())), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_msg_s::ctrl_type_e::dl_sched_ctrl);
  ASSERT_EQ(decoded.dl_sched_ctrl.dl_slot_to_be_sched_list.size(), 1U);
  const auto& decoded_slot = decoded.dl_sched_ctrl.dl_slot_to_be_sched_list[0];
  EXPECT_EQ(decoded_slot.slot_info, ref_slot.slot_info);
  ASSERT_EQ(decoded_slot.dl_grant_list.size(), 1U);
  EXPECT_EQ(decoded_slot.dl_grant_list[0].grant_id, 1);
  EXPECT_EQ(decoded_slot.dl_grant_list[0].lc_list, ref_grant.lc_list);
  dci_10_s expected_dci                          = std::get<dci_10_s>(ref_grant.dl_ctrl_info_type);
  expected_dci.use_csi_rnti.emplace().activation = dci_10_s::activation_e::deactivate;
  EXPECT_EQ(std::get<dci_10_s>(decoded_slot.dl_grant_list[0].dl_ctrl_info_type), expected_dci);
  EXPECT_EQ(decoded_slot.pdsch_smg_list, ref_slot.pdsch_smg_list);
  ASSERT_EQ(decoded_slot.precoder_list.size(), 1U);
  EXPECT_TRUE(decoded_slot.precoder_list[0].compression_info.has_value());
  EXPECT_EQ(decoded_slot.precoder_list[0].precoder_coeff_list, ref_slot.precoder_list[0].precoder_coeff_list);

  // Without its last addition the control is refused.
  std::vector<uint8_t> cut(buf.begin(), buf.end());
  cut.pop_back();
  EXPECT_NE(unpack_from(decoded, cut), OCUDUASN_SUCCESS);
}

// The same for the SEQUENCEs of the outcome of a DL scheduling control.
TEST(e2sm_llc_asn1, unknown_extension_additions_of_a_dl_scheduling_outcome_are_skipped)
{
  const slot_info_s at = slot(513, slot_info_s::scs_e::scs_30, 19);

  byte_buffer buf;
  bit_ref     bref(buf);
  // E2SM-LLC-ControlOutcome, the choice of formats, format 1 and the choice of control types, without additions; the
  // second control type.
  ASSERT_EQ(bref.pack(0b00001, 5), OCUDUASN_SUCCESS);
  // DlSchedulingControlOutcome with additions: timestamp, a margin of -2, one slot.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.align_bytes_zero(), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0x0102030405060708ULL, 64), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(32765, 16), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  // DlScheduledSlotOutcome-Item with additions and two grants.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(at.pack(bref), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 6), OCUDUASN_SUCCESS);
  // DlGrantOutcome-Item 5 with additions, not fully executed; the alternative has additions and one logical channel.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(4, 7), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b01, 2), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0, 6), OCUDUASN_SUCCESS);
  // ScheduledLogicalChannelOutcome-Item with additions.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(3, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 1200, false, true), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 6, false, true), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  pack_two_additions(bref);
  pack_two_additions(bref);
  // DlGrantOutcome-Item 6 with additions, fully executed.
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(5, 7), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b00, 2), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  // One AdditionalDlAllocation-Item with additions and without optional elements.
  ASSERT_EQ(bref.pack(1, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(0b1000000, 7), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 77, false, true), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  // One CsiRsPrecodingBandsNotExecuted-Item with additions.
  ASSERT_EQ(bref.pack(1, 6), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  ASSERT_EQ(bref.pack(9, 7), OCUDUASN_SUCCESS);
  ASSERT_EQ(pack_unconstrained_integer<int64_t>(bref, 4, false, true), OCUDUASN_SUCCESS);
  pack_two_additions(bref);
  // Additions of the slot and of the outcome.
  pack_two_additions(bref);
  pack_two_additions(bref);

  e2sm_llc_ctrl_outcome_s decoded;
  ASSERT_EQ(unpack_from(decoded, std::vector<uint8_t>(buf.begin(), buf.end())), OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_outcome_s::ctrl_type_e::dl_sched_params);
  EXPECT_EQ(decoded.dl_sched_params.received_timestamp, (std::array<uint8_t, 8>{1, 2, 3, 4, 5, 6, 7, 8}));
  EXPECT_EQ(decoded.dl_sched_params.processing_time_margin, -2);
  ASSERT_EQ(decoded.dl_sched_params.sched_slot_outcome_list.size(), 1U);
  const auto& decoded_slot = decoded.dl_sched_params.sched_slot_outcome_list[0];
  EXPECT_EQ(decoded_slot.slot_info, at);
  ASSERT_EQ(decoded_slot.dl_grant_outcome_list.size(), 2U);
  EXPECT_EQ(decoded_slot.dl_grant_outcome_list[0].grant_id, 5);
  EXPECT_EQ(std::get<not_fully_executed_s>(decoded_slot.dl_grant_outcome_list[0].execution_level).sched_lc_outcome_list,
            (std::vector<sched_lc_outcome_item_s>{{4, 1200, 6}}));
  EXPECT_EQ(decoded_slot.dl_grant_outcome_list[1].grant_id, 6);
  EXPECT_TRUE(std::holds_alternative<fully_executed_s>(decoded_slot.dl_grant_outcome_list[1].execution_level));
  ASSERT_EQ(decoded_slot.add_dl_alloc_list.size(), 1U);
  EXPECT_EQ(decoded_slot.add_dl_alloc_list[0].nof_bytes_sched, 77);
  EXPECT_FALSE(decoded_slot.add_dl_alloc_list[0].ue_id.has_value());
  EXPECT_EQ(decoded_slot.csi_rs_precoding_bands_not_executed_list,
            (std::vector<csi_rs_precoding_bands_not_executed_item_s>{{9, 4}}));
}

// A value outside the root of an extensible type is refused, since the service has no meaning for it.
TEST(e2sm_llc_asn1, values_outside_the_root_are_refused)
{
  // E2SM-LLC-ActionDefinition-Format1 with a lower layers information type outside {srs, csi}.
  std::vector<uint8_t>         bytes = golden("action_definition_csi");
  e2sm_llc_action_definition_s action;
  ASSERT_EQ(unpack_from(action, bytes), OCUDUASN_SUCCESS);
  // The last octet holds the extension bit of the CHOICE, its index, the extension bit of format 1, the extension bit
  // of the enumeration and its value.
  bytes.back() |= 0x10;
  EXPECT_NE(unpack_from(action, bytes), OCUDUASN_SUCCESS);

  // E2SM-LLC-ControlMessage-Format1 and E2SM-LLC-ControlOutcome-Format1 with a control type outside the two of the
  // grammar: the fourth bit of the first octet is the extension bit of the choice.
  bytes = golden("control_dl_sched_minimal");
  e2sm_llc_ctrl_msg_s msg;
  ASSERT_EQ(unpack_from(msg, bytes), OCUDUASN_SUCCESS);
  bytes[0] |= 0x10;
  EXPECT_NE(unpack_from(msg, bytes), OCUDUASN_SUCCESS);
  bytes = golden("control_outcome_dl_sched_fully_executed");
  e2sm_llc_ctrl_outcome_s outcome;
  ASSERT_EQ(unpack_from(outcome, bytes), OCUDUASN_SUCCESS);
  bytes[0] |= 0x10;
  EXPECT_NE(unpack_from(outcome, bytes), OCUDUASN_SUCCESS);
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

namespace {

/// Encodes an E3SM-LLC container of two OCTET STRINGs followed by extension additions, as a later version of the
/// module would. An absent addition is std::nullopt. With \c long_count the number of additions is encoded as a
/// length determinant, as per X.691 - Section 11.9.3.4.
std::vector<uint8_t> pack_container_with_additions(const std::vector<uint8_t>&                    first,
                                                   const std::vector<uint8_t>&                    second,
                                                   const std::vector<std::optional<byte_buffer>>& additions,
                                                   bool                                           long_count,
                                                   std::optional<uint32_t>                        count = {})
{
  byte_buffer               buf;
  bit_ref                   bref(buf);
  unbounded_octstring<true> a;
  unbounded_octstring<true> b;
  EXPECT_TRUE(a.append(ocudu::span<const uint8_t>(first)));
  EXPECT_TRUE(b.append(ocudu::span<const uint8_t>(second)));
  EXPECT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
  EXPECT_EQ(a.pack(bref), OCUDUASN_SUCCESS);
  EXPECT_EQ(b.pack(bref), OCUDUASN_SUCCESS);
  const uint32_t nof_additions = count.value_or(additions.size());
  if (not long_count) {
    EXPECT_EQ(bref.pack(0, 1), OCUDUASN_SUCCESS);
    EXPECT_EQ(bref.pack(nof_additions - 1, 6), OCUDUASN_SUCCESS);
  } else {
    EXPECT_EQ(bref.pack(1, 1), OCUDUASN_SUCCESS);
    EXPECT_EQ(pack_length(bref, nof_additions, true), OCUDUASN_SUCCESS);
  }
  for (const auto& addition : additions) {
    EXPECT_EQ(bref.pack(addition.has_value(), 1), OCUDUASN_SUCCESS);
  }
  for (const auto& addition : additions) {
    if (addition.has_value()) {
      EXPECT_EQ(pack_unconstrained_octets(bref, *addition, true), OCUDUASN_SUCCESS);
    }
  }
  return std::vector<uint8_t>(buf.begin(), buf.end());
}

byte_buffer open_type(std::initializer_list<uint8_t> bytes)
{
  return byte_buffer::create(bytes).value();
}

} // namespace

TEST(e2sm_llc_asn1, e3sm_llc_control_container_round_trips)
{
  using namespace asn1::e3sm_llc;
  e3_llc_ctrl_data_s         control;
  const std::vector<uint8_t> hdr = {0x10, 0x20};
  const std::vector<uint8_t> msg = {0x30, 0x40, 0x50};
  ASSERT_TRUE(control.ctrl_hdr.append(ocudu::span<const uint8_t>(hdr)));
  ASSERT_TRUE(control.ctrl_msg.append(ocudu::span<const uint8_t>(msg)));
  e3_llc_ctrl_data_s decoded;
  ASSERT_EQ(unpack_from(decoded, pack_of(control)), OCUDUASN_SUCCESS);
  EXPECT_EQ(std::vector<uint8_t>(decoded.ctrl_hdr.begin(), decoded.ctrl_hdr.end()), hdr);
  EXPECT_EQ(std::vector<uint8_t>(decoded.ctrl_msg.begin(), decoded.ctrl_msg.end()), msg);
}

// A container of a later version of E3SM-LLC decodes: its extension additions are skipped.
TEST(e2sm_llc_asn1, e3sm_llc_containers_skip_the_extension_additions_of_a_later_version)
{
  using namespace asn1::e3sm_llc;
  const std::vector<uint8_t> first  = {0x01, 0x02};
  const std::vector<uint8_t> second = {0x03};

  std::vector<std::optional<byte_buffer>> additions;
  additions.emplace_back(open_type({0xaa, 0xbb}));
  additions.emplace_back(std::nullopt);
  additions.emplace_back(open_type({0xcc}));
  e3_llc_ind_data_s indication;
  ASSERT_EQ(unpack_from(indication, pack_container_with_additions(first, second, additions, false)), OCUDUASN_SUCCESS);
  EXPECT_EQ(std::vector<uint8_t>(indication.ind_hdr.begin(), indication.ind_hdr.end()), first);
  EXPECT_EQ(std::vector<uint8_t>(indication.ind_msg.begin(), indication.ind_msg.end()), second);

  // More than 64 additions take the long form of the count.
  std::vector<std::optional<byte_buffer>> many;
  for (unsigned i = 0; i != 70; ++i) {
    many.emplace_back(i % 3 == 0 ? std::optional<byte_buffer>(open_type({static_cast<uint8_t>(i)})) : std::nullopt);
  }
  e3_llc_subscription_data_s subscription;
  ASSERT_EQ(unpack_from(subscription, pack_container_with_additions(first, second, many, true)), OCUDUASN_SUCCESS);
  EXPECT_EQ(std::vector<uint8_t>(subscription.event_trigger.begin(), subscription.event_trigger.end()), first);
  EXPECT_EQ(std::vector<uint8_t>(subscription.action_definition.begin(), subscription.action_definition.end()), second);

  e3_llc_ctrl_data_s control;
  ASSERT_EQ(unpack_from(control, pack_container_with_additions(first, second, additions, false)), OCUDUASN_SUCCESS);
  EXPECT_EQ(std::vector<uint8_t>(control.ctrl_msg.begin(), control.ctrl_msg.end()), second);
}

TEST(e2sm_llc_asn1, e3sm_llc_container_with_an_invalid_or_truncated_extension_is_refused)
{
  using namespace asn1::e3sm_llc;
  const std::vector<uint8_t> first  = {0x01};
  const std::vector<uint8_t> second = {0x02};
  e3_llc_ind_data_s          indication;

  // A count of zero additions in the long form.
  EXPECT_NE(unpack_from(indication, pack_container_with_additions(first, second, {}, true, 0)), OCUDUASN_SUCCESS);

  // More additions than a decoder skips.
  EXPECT_NE(unpack_from(indication, pack_container_with_additions(first, second, {}, true, 1025)), OCUDUASN_SUCCESS);

  // An addition whose octets are missing.
  std::vector<std::optional<byte_buffer>> additions;
  additions.emplace_back(open_type({0xaa, 0xbb, 0xcc, 0xdd}));
  std::vector<uint8_t> truncated = pack_container_with_additions(first, second, additions, false);
  truncated.resize(truncated.size() - 2);
  EXPECT_NE(unpack_from(indication, truncated), OCUDUASN_SUCCESS);

  // A container cut inside its second OCTET STRING.
  std::vector<uint8_t> cut = pack_container_with_additions({0x01, 0x02, 0x03}, {0x04, 0x05, 0x06}, additions, false);
  cut.resize(4);
  EXPECT_NE(unpack_from(indication, cut), OCUDUASN_SUCCESS);
}
