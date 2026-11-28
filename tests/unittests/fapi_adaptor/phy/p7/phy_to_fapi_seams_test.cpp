// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "phy_to_fapi_results_event_fastpath_translator.h"
#include "phy_to_fapi_seams.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/fapi/p7/messages/crc_indication.h"
#include "ocudu/fapi/p7/messages/rach_indication.h"
#include "ocudu/fapi/p7/messages/rx_data_indication.h"
#include "ocudu/fapi/p7/messages/srs_indication.h"
#include "ocudu/fapi/p7/messages/uci_indication.h"
#include "ocudu/fapi/p7/p7_indications_notifier.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ocudulog/ocudulog.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace fapi_adaptor;

namespace {

/// Notifier that keeps the last indication of each kind, to compare the records with.
class p7_indications_notifier_spy : public fapi::p7_indications_notifier
{
public:
  void on_rx_data_indication(const fapi::rx_data_indication& msg) override { last_rx_data = msg; }
  void on_crc_indication(const fapi::crc_indication& msg) override { last_crc = msg; }
  void on_uci_indication(const fapi::uci_indication& msg) override { last_uci = msg; }
  void on_srs_indication(const fapi::srs_indication& msg) override {}
  void on_rach_indication(const fapi::rach_indication& msg) override { last_rach = msg; }

  std::optional<fapi::rx_data_indication> last_rx_data;
  std::optional<fapi::crc_indication>     last_crc;
  std::optional<fapi::uci_indication>     last_uci;
  std::optional<fapi::rach_indication>    last_rach;
};

class phy_to_fapi_seams_test : public ::testing::Test
{
protected:
  static constexpr unsigned sector_id = 2;

  phy_to_fapi_seams_test() :
    translator(
        phy_to_fapi_results_event_fastpath_translator_config{.sector_id                     = sector_id,
                                                             .dbfs_to_dbm_conversion_factor = 0.F,
                                                             .db_to_dbfs_conversion_factor  = 0.F,
                                                             .msg1_scs = subcarrier_spacing::kHz30},
        phy_to_fapi_results_event_fastpath_translator_dependencies{.logger = ocudulog::fetch_basic_logger("FAPI")})
  {
    translator.set_p7_indications_notifier(notifier);
  }

  static void expect_origin(const seams::seam_record_header& header, slot_point slot, uint16_t rnti)
  {
    EXPECT_EQ(header.cell, sector_id);
    EXPECT_EQ(header.rnti, rnti);
    EXPECT_EQ(header.sfn, slot.sfn());
    EXPECT_EQ(header.slot, slot.slot_index());
    EXPECT_EQ(header.numerology, slot.numerology());
  }

  const slot_point                              slot{subcarrier_spacing::kHz30, 77, 13};
  p7_indications_notifier_spy                   notifier;
  phy_to_fapi_results_event_fastpath_translator translator;
};

TEST_F(phy_to_fapi_seams_test, pusch_data_result_emits_a_crc_and_an_rx_data_record)
{
  seams::seam_collector<seams::fapi_crc_record>     crc_seam;
  seams::seam_collector<seams::fapi_rx_data_record> rx_data_seam;

  const std::array<uint8_t, 37> payload{};
  ul_pusch_results_data         result{};
  result.slot                       = slot;
  result.rnti                       = to_rnti(0x4602);
  result.harq_id                    = to_harq_id(5);
  result.decoder_result.input_valid = true;
  result.decoder_result.tb_crc_ok   = true;
  result.payload                    = payload;
  result.csi.set_sinr_dB(channel_state_information::sinr_type::channel_estimator, 17.5F);
  result.csi.set_time_alignment(phy_time_unit::from_seconds(260e-9));
  result.csi.set_epre(-21.F);
  translator.on_new_pusch_results_data(result);

  ASSERT_TRUE(notifier.last_crc.has_value());
  ASSERT_EQ(crc_seam.drain(), 1U);
  const seams::fapi_crc_record& crc = crc_seam.records[0];
  expect_origin(crc_seam.headers[0], slot, 0x4602);
  EXPECT_EQ(crc.rnti, 0x4602U);
  EXPECT_EQ(crc.harq_id, 5U);
  EXPECT_EQ(crc.crc_ok, 1U);
  EXPECT_EQ(crc.rapid, 0xffU);
  EXPECT_EQ(crc.handle, notifier.last_crc->pdu.handle);
  ASSERT_NE(crc.valid & seams::fapi_valid_sinr, 0U);
  EXPECT_FLOAT_EQ(crc.sinr_db, *notifier.last_crc->pdu.ul_sinr_metric_dB);
  ASSERT_NE(crc.valid & seams::fapi_valid_ta, 0U);
  EXPECT_NEAR(crc.ta_offset_ns, 260, 1);
  ASSERT_NE(crc.valid & seams::fapi_valid_rssi, 0U);
  EXPECT_FLOAT_EQ(crc.rssi_dbfs, notifier.last_crc->pdu.rssi->to_dBFS());
  EXPECT_EQ(crc.valid & seams::fapi_valid_rsrp, notifier.last_crc->pdu.rsrp.has_value() ? seams::fapi_valid_rsrp : 0U);

  ASSERT_EQ(rx_data_seam.drain(), 1U);
  expect_origin(rx_data_seam.headers[0], slot, 0x4602);
  EXPECT_EQ(rx_data_seam.records[0].rnti, 0x4602U);
  EXPECT_EQ(rx_data_seam.records[0].harq_id, 5U);
  EXPECT_EQ(rx_data_seam.records[0].tb_bytes, 37U);
}

TEST_F(phy_to_fapi_seams_test, pusch_control_result_emits_a_uci_record_with_the_raw_csi_bits)
{
  seams::seam_collector<seams::fapi_uci_record> seam;

  ul_pusch_results_control result{};
  result.slot = slot;
  result.rnti = to_rnti(0x4603);
  result.csi.set_sinr_dB(channel_state_information::sinr_type::channel_estimator, 9.F);
  result.harq_ack.emplace();
  result.harq_ack->status = uci_status::valid;
  result.harq_ack->payload.resize(3);
  result.harq_ack->payload.set(0);
  result.harq_ack->payload.set(2);
  result.csi1.emplace();
  result.csi1->status = uci_status::valid;
  result.csi1->payload.resize(11);
  for (unsigned bit : {1U, 4U, 8U, 10U}) {
    result.csi1->payload.set(bit);
  }
  translator.on_new_pusch_results_control(result);

  ASSERT_EQ(seam.drain(), 1U);
  const seams::fapi_uci_record& record = seam.records[0];
  expect_origin(seam.headers[0], slot, 0x4603);
  EXPECT_EQ(record.pdu_type, seams::fapi_uci_record::pdu_pusch);
  EXPECT_EQ(record.rnti, 0x4603U);
  ASSERT_NE(record.valid & seams::fapi_valid_sinr, 0U);
  EXPECT_FLOAT_EQ(record.sinr_db, 9.F);
  EXPECT_EQ(record.flags, seams::fapi_uci_record::flag_harq_present | seams::fapi_uci_record::flag_csi1_present);
  ASSERT_TRUE(notifier.last_uci.has_value());
  const auto& pdu = std::get<fapi::uci_pusch_pdu>(notifier.last_uci->pdu);
  EXPECT_EQ(record.harq_status, static_cast<uint8_t>(pdu.harq->detection_status));
  EXPECT_EQ(record.harq_nof_bits, 3U);
  EXPECT_EQ(record.harq[0], 0xa0U) << "Bits 0 and 2, most significant bit first";
  EXPECT_EQ(record.csi1_status, static_cast<uint8_t>(pdu.csi_part1->detection_status));
  EXPECT_EQ(record.csi1_nof_bits, 11U);
  EXPECT_EQ(record.csi1[0], 0x48U);
  EXPECT_EQ(record.csi1[1], 0xa0U);
  EXPECT_EQ(record.csi2_nof_bits, 0U);
}

TEST_F(phy_to_fapi_seams_test, prach_result_emits_one_rach_record_per_preamble)
{
  seams::seam_collector<seams::fapi_rach_record> seam;

  ul_prach_results result;
  result.context.slot         = slot;
  result.context.start_symbol = 0;
  result.context.format       = prach_format_type::B4;
  result.result.rssi_dB       = -30.F;
  for (unsigned index : {3U, 41U}) {
    prach_detection_result::preamble_indication& preamble = result.result.preambles.emplace_back();
    preamble.preamble_index                               = index;
    preamble.time_advance                                 = phy_time_unit::from_seconds(index * 100e-9);
    preamble.preamble_power_dB                            = -10.F - static_cast<float>(index);
  }
  translator.on_new_prach_results(result);

  ASSERT_TRUE(notifier.last_rach.has_value());
  const fapi::rach_indication_pdu& pdu = notifier.last_rach->pdu;
  ASSERT_EQ(pdu.preambles.size(), 2U);
  ASSERT_EQ(seam.drain(), 2U);
  for (unsigned i = 0; i != 2; ++i) {
    const seams::fapi_rach_record& record = seam.records[i];
    expect_origin(seam.headers[i], notifier.last_rach->slot, seams::seam_point::none);
    EXPECT_EQ(record.preamble_index, pdu.preambles[i].preamble_index);
    EXPECT_EQ(record.symbol_index, pdu.symbol_index);
    EXPECT_EQ(record.slot_index, pdu.slot_index);
    EXPECT_EQ(record.ra_index, pdu.ra_index);
    ASSERT_NE(record.valid & seams::fapi_valid_ta, 0U);
    EXPECT_NEAR(record.ta_offset_ns, pdu.preambles[i].preamble_index * 100, 1);
    ASSERT_NE(record.valid & seams::fapi_valid_rssi, 0U);
    EXPECT_FLOAT_EQ(record.power_dbfs, pdu.preambles[i].preamble_pwr->to_dBFS());
  }
}

TEST_F(phy_to_fapi_seams_test, pucch_format_1_indication_reports_sr_and_one_value_per_harq_bit)
{
  seams::seam_collector<seams::fapi_uci_record> seam;

  fapi::uci_indication msg;
  msg.slot = slot;
  fapi::uci_pucch_pdu_format_0_1 pdu{};
  pdu.handle            = 9;
  pdu.rnti              = to_rnti(0x4604);
  pdu.pucch_format      = fapi::uci_pucch_pdu_format_0_1::format_type::format_1;
  pdu.ul_sinr_metric_dB = 4.F;
  pdu.sr.emplace();
  pdu.sr->sr_detected = true;
  pdu.harq.emplace();
  pdu.harq->harq_values.push_back(uci_pucch_f0_or_f1_harq_values::ack);
  pdu.harq->harq_values.push_back(uci_pucch_f0_or_f1_harq_values::dtx);
  msg.pdu = pdu;
  emit_uci_seam(sector_id, msg);

  ASSERT_EQ(seam.drain(), 1U);
  const seams::fapi_uci_record& record = seam.records[0];
  expect_origin(seam.headers[0], slot, 0x4604);
  EXPECT_EQ(record.pdu_type, seams::fapi_uci_record::pdu_pucch_f0_f1);
  EXPECT_EQ(record.pucch_format, 1U);
  EXPECT_EQ(record.handle, 9U);
  EXPECT_EQ(record.flags,
            seams::fapi_uci_record::flag_sr_present | seams::fapi_uci_record::flag_sr_detected |
                seams::fapi_uci_record::flag_harq_present);
  EXPECT_EQ(record.harq_nof_bits, 2U);
  EXPECT_EQ(record.harq[0], 1U);
  EXPECT_EQ(record.harq[1], 2U);
  EXPECT_EQ(record.valid, seams::fapi_valid_sinr);
}

TEST_F(phy_to_fapi_seams_test, pucch_format_2_indication_carries_raw_csi_and_flags_a_truncated_part_2)
{
  seams::seam_collector<seams::fapi_uci_record> seam;

  fapi::uci_indication msg;
  msg.slot = slot;
  fapi::uci_pucch_pdu_format_2_3_4 pdu{};
  pdu.handle       = 1;
  pdu.rnti         = to_rnti(0x4605);
  pdu.pucch_format = fapi::uci_pucch_pdu_format_2_3_4::format_type::format_3;
  pdu.sr.emplace();
  pdu.sr->sr_payload.resize(2);
  pdu.sr->sr_payload.set(1);
  pdu.csi_part1.emplace();
  pdu.csi_part1->detection_status = uci_pusch_or_pucch_f2_3_4_detection_status::crc_pass;
  pdu.csi_part1->payload.resize(20);
  pdu.csi_part1->payload.set(19);
  // More bits than a record holds.
  const unsigned csi2_bits = seams::fapi_uci_max_csi_part2_bytes * 8 + 40;
  pdu.csi_part2.emplace();
  pdu.csi_part2->detection_status = uci_pusch_or_pucch_f2_3_4_detection_status::crc_pass;
  pdu.csi_part2->payload.resize(csi2_bits);
  pdu.csi_part2->payload.set(7);
  pdu.csi_part2->payload.set(csi2_bits - 1);
  msg.pdu = pdu;
  emit_uci_seam(sector_id, msg);

  ASSERT_EQ(seam.drain(), 1U);
  const seams::fapi_uci_record& record = seam.records[0];
  EXPECT_EQ(record.pdu_type, seams::fapi_uci_record::pdu_pucch_f2_f4);
  EXPECT_EQ(record.pucch_format, 3U);
  EXPECT_EQ(record.sr_nof_bits, 2U);
  EXPECT_EQ(record.sr_bits, 0x2U);
  EXPECT_EQ(record.flags,
            seams::fapi_uci_record::flag_sr_present | seams::fapi_uci_record::flag_sr_detected |
                seams::fapi_uci_record::flag_csi1_present | seams::fapi_uci_record::flag_csi2_present |
                seams::fapi_uci_record::flag_csi2_truncated);
  EXPECT_EQ(record.csi1_nof_bits, 20U);
  EXPECT_EQ(record.csi1[2], 0x10U);
  EXPECT_EQ(record.csi2_nof_bits, csi2_bits) << "The record keeps the reported length";
  EXPECT_EQ(record.csi2[0], 0x01U);
  EXPECT_EQ(record.valid, 0U);
}

TEST_F(phy_to_fapi_seams_test, srs_indication_emits_a_record_without_the_channel_matrix)
{
  seams::seam_collector<seams::fapi_srs_record> seam;

  fapi::srs_indication msg;
  msg.slot                      = slot;
  msg.pdu.handle                = 4;
  msg.pdu.rnti                  = to_rnti(0x4606);
  msg.pdu.timing_advance_offset = phy_time_unit::from_seconds(-130e-9);
  emit_srs_seam(sector_id, msg);

  ASSERT_EQ(seam.drain(), 1U);
  expect_origin(seam.headers[0], slot, 0x4606);
  EXPECT_EQ(seam.records[0].handle, 4U);
  EXPECT_EQ(seam.records[0].rnti, 0x4606U);
  EXPECT_EQ(seam.records[0].valid, seams::fapi_valid_ta);
  EXPECT_NEAR(seam.records[0].ta_offset_ns, -130, 1);
  EXPECT_EQ(seam.records[0].flags, 0U);
}

TEST_F(phy_to_fapi_seams_test, unarmed_indication_seams_emit_no_record)
{
  const auto            before = seams::seam_registry::instance().stats(seams::seam_id::fapi_crc);
  ul_pusch_results_data result{};
  result.slot                       = slot;
  result.rnti                       = to_rnti(0x4602);
  result.harq_id                    = to_harq_id(1);
  result.decoder_result.input_valid = true;
  translator.on_new_pusch_results_data(result);
  ASSERT_TRUE(notifier.last_crc.has_value());
  EXPECT_EQ(seams::seam_registry::instance().stats(seams::seam_id::fapi_crc).hits, before.hits);
}

} // namespace
