// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "mac_to_fapi_fastpath_translator.h"
#include "pdu_translators/helpers.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/fapi/p7/messages/dl_tti_request.h"
#include "ocudu/fapi/p7/messages/tx_data_request.h"
#include "ocudu/fapi/p7/messages/ul_dci_request.h"
#include "ocudu/fapi/p7/messages/ul_tti_request.h"
#include "ocudu/fapi/p7/p7_last_request_notifier.h"
#include "ocudu/fapi/p7/p7_requests_gateway.h"
#include "ocudu/fapi_adaptor/precoding_codebook_generator.h"
#include "ocudu/fapi_adaptor/uci_part2_correspondence_generator.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ocudulog/ocudulog.h"
#include <gtest/gtest.h>
#include <vector>

using namespace ocudu;
using namespace fapi_adaptor;
using namespace unittests;

namespace {

/// Spy implementation of a P7 requests gateway, that keeps the last message of each request.
class p7_requests_gateway_spy : public fapi::p7_requests_gateway
{
public:
  void send_dl_tti_request(const fapi::dl_tti_request& msg) override { dl_tti_msg = msg; }
  void send_ul_tti_request(const fapi::ul_tti_request& msg) override { ul_tti_msg = msg; }
  void send_ul_dci_request(const fapi::ul_dci_request& msg) override { ul_dci_msg = msg; }
  void send_tx_data_request(const fapi::tx_data_request& msg) override { tx_data_msg = msg; }

  std::optional<fapi::dl_tti_request>  dl_tti_msg;
  std::optional<fapi::ul_tti_request>  ul_tti_msg;
  std::optional<fapi::ul_dci_request>  ul_dci_msg;
  std::optional<fapi::tx_data_request> tx_data_msg;
};

class slot_last_message_notifier_spy : public fapi::p7_last_request_notifier
{
public:
  void on_last_message(slot_point slot) override { notified_slot = slot; }

  std::optional<slot_point> notified_slot;
};

class mac_to_fapi_translator_fixture : public ::testing::Test
{
  using precoding_tools =
      std::pair<std::unique_ptr<precoding_codebook_mapper>, std::unique_ptr<precoding_codebook_repository>>;
  using uci_part2_tools =
      std::pair<std::unique_ptr<uci_part2_correspondence_mapper>, std::unique_ptr<uci_part2_correspondence_repository>>;

protected:
  static constexpr unsigned nof_prbs  = 51U;
  static constexpr unsigned sector_id = 1U;

  mac_to_fapi_translator_fixture() :
    translator(mac_to_fapi_fastpath_translator_config{.cell_nof_prbs = nof_prbs, .sector_id = sector_id},
               mac_to_fapi_fastpath_translator_dependencies{.p7_gateway           = gateway_spy,
                                                            .p7_last_req_notifier = notifier_spy,
                                                            .pm_mapper            = std::move(pm_tools.first),
                                                            .part2_mapper         = std::move(uci_tools.first),
                                                            .fapi_logger = ocudulog::fetch_basic_logger("FAPI")})
  {
  }

  /// \brief Returns a data result with one PDU of the given codewords for each kind of PDSCH grant, in the order SIB,
  /// RAR, UE and paging.
  ///
  /// The transport block of each PDU is a single byte holding the position of the PDU in that order, so that the PDUs
  /// can be told apart.
  mac_dl_data_result_test_helper make_data_result(span<const unsigned> si_codewords,
                                                  span<const unsigned> rar_codewords,
                                                  span<const unsigned> ue_codewords,
                                                  span<const unsigned> paging_codewords)
  {
    mac_dl_data_result_test_helper helper;
    helper.result.slot = slot_point(subcarrier_spacing::kHz30, 1, 1);

    unsigned pdu_position = 0;
    auto     add_pdus     = [this, &pdu_position](auto& pdus, span<const unsigned> codewords) {
      for (unsigned cw : codewords) {
        ocudu_assert(pdu_position < tb_payloads.size(), "Not enough transport block payloads for the PDUs");
        uint8_t& payload = tb_payloads[pdu_position];
        payload          = static_cast<uint8_t>(pdu_position);
        pdus.emplace_back(cw, shared_transport_block(span<const uint8_t>(&payload, 1)));
        ++pdu_position;
      }
    };
    add_pdus(helper.result.si_pdus, si_codewords);
    add_pdus(helper.result.rar_pdus, rar_codewords);
    add_pdus(helper.result.ue_pdus, ue_codewords);
    add_pdus(helper.result.paging_pdus, paging_codewords);
    return helper;
  }

  /// Storage of the transport blocks of the data results built by \ref make_data_result.
  std::array<uint8_t, 16>        tb_payloads = {};
  p7_requests_gateway_spy        gateway_spy;
  slot_last_message_notifier_spy notifier_spy;
  precoding_tools pm_tools  = generate_precoding_codebooks(pmi_codebook_one_port{}, antenna_topology::one_port, 0);
  uci_part2_tools uci_tools = generate_uci_part2_correspondence(1);
  mac_to_fapi_fastpath_translator translator;
};

} // namespace

TEST_F(mac_to_fapi_translator_fixture, valid_dl_sched_results_generate_correct_dl_tti_request)
{
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(result_test.result);

  // Four PDCCH, two SSB and one PDSCH PDUs.
  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  const fapi::dl_tti_request& msg = *gateway_spy.dl_tti_msg;
  EXPECT_EQ(4U, msg.pdcch_pdus.size());
  EXPECT_EQ(2U, msg.ssb_pdus.size());
  EXPECT_EQ(1U, msg.pdsch_pdus.size());
  EXPECT_TRUE(msg.csi_rs_pdus.empty());
  EXPECT_TRUE(msg.prs_pdus.empty());
}

TEST_F(mac_to_fapi_translator_fixture, valid_ul_sched_results_generate_correct_ul_tti_request)
{
  mac_ul_sched_result_test_helper result_test = build_valid_mac_ul_sched_result();
  translator.on_new_uplink_scheduler_results(result_test.result);

  // One PRACH, one PUSCH and two PUCCH PDUs.
  ASSERT_TRUE(gateway_spy.ul_tti_msg.has_value());
  const fapi::ul_tti_request& msg = *gateway_spy.ul_tti_msg;
  EXPECT_EQ(1U, msg.prach_pdus.size());
  EXPECT_EQ(1U, msg.pusch_pdus.size());
  EXPECT_EQ(2U, msg.pucch_pdus.size());
  EXPECT_TRUE(msg.srs_pdus.empty());
}

TEST_F(mac_to_fapi_translator_fixture, valid_dl_data_results_generate_correct_tx_data_request)
{
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(result_test.result);
  mac_dl_data_result_test_helper data_result = build_valid_mac_data_result();
  translator.on_new_downlink_data(data_result.result);

  ASSERT_TRUE(gateway_spy.tx_data_msg.has_value());
  EXPECT_EQ(1U, gateway_spy.tx_data_msg->pdus.size());
}

TEST_F(mac_to_fapi_translator_fixture, valid_dl_sched_results_generate_correct_ul_dci_request)
{
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(result_test.result);

  ASSERT_TRUE(gateway_spy.ul_dci_msg.has_value());
  EXPECT_EQ(1U, gateway_spy.ul_dci_msg->pdus.size());
}

TEST_F(mac_to_fapi_translator_fixture, unarmed_fapi_request_seams_emit_no_record)
{
  const auto                      before      = seams::seam_registry::instance().stats(seams::seam_id::fapi_dl_tti);
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result_with_all_supported_pdus();
  translator.on_new_downlink_scheduler_results(result_test.result);
  EXPECT_EQ(seams::seam_registry::instance().stats(seams::seam_id::fapi_dl_tti).hits, before.hits);
}

TEST_F(mac_to_fapi_translator_fixture, dl_tti_seam_emits_one_record_per_pdu_of_the_request)
{
  seams::seam_collector<seams::fapi_dl_tti_record> seam;
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result_with_all_supported_pdus();
  translator.on_new_downlink_scheduler_results(result_test.result);
  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  const fapi::dl_tti_request& msg = *gateway_spy.dl_tti_msg;

  const unsigned total_pdus = msg.pdcch_pdus.size() + msg.pdsch_pdus.size() + msg.csi_rs_pdus.size() +
                              msg.ssb_pdus.size() + msg.prs_pdus.size();
  ASSERT_EQ(seam.drain(), total_pdus);

  auto check_common = [&](unsigned idx, uint8_t pdu_type) {
    const seams::fapi_dl_tti_record& record = seam.records[idx];
    const seams::seam_record_header& header = seam.headers[idx];
    EXPECT_EQ(header.cell, sector_id);
    EXPECT_EQ(header.sfn, msg.slot.sfn());
    EXPECT_EQ(header.slot, msg.slot.slot_index());
    EXPECT_EQ(header.numerology, msg.slot.numerology());
    EXPECT_EQ(record.pdu_index, idx);
    EXPECT_EQ(record.pdu_type, pdu_type);
  };

  unsigned idx = 0;
  for (const fapi::dl_pdcch_pdu& pdcch : msg.pdcch_pdus) {
    check_common(idx, seams::fapi_dl_tti_record::pdu_pdcch);
    const seams::fapi_dl_tti_record& record = seam.records[idx];
    EXPECT_EQ(record.rnti, static_cast<uint16_t>(pdcch.dl_dci.rnti));
    EXPECT_EQ(record.cce_index, pdcch.dl_dci.cce_index);
    EXPECT_EQ(record.aggregation_level, to_nof_cces(pdcch.dl_dci.dci_aggregation_level));
    EXPECT_EQ(record.dci_payload_bits, pdcch.dl_dci.payload.size());
    EXPECT_EQ(record.bwp_start, pdcch.coreset_bwp.start());
    EXPECT_EQ(record.nof_symbols, pdcch.symbols.length());
    ++idx;
  }
  for (const fapi::dl_pdsch_pdu& pdsch : msg.pdsch_pdus) {
    check_common(idx, seams::fapi_dl_tti_record::pdu_pdsch);
    const seams::fapi_dl_tti_record& record = seam.records[idx];
    const seams::seam_record_header& header = seam.headers[idx];
    EXPECT_EQ(record.rnti, static_cast<uint16_t>(pdsch.rnti));
    EXPECT_EQ(header.rnti, static_cast<uint16_t>(pdsch.rnti));
    EXPECT_EQ(record.bwp_start, pdsch.bwp.start());
    EXPECT_EQ(record.bwp_size, pdsch.bwp.length());
    const auto& vrbs = std::get<fapi::resource_allocation_type_1>(pdsch.resource_alloc).vrbs;
    EXPECT_EQ(record.rb_start, vrbs.start());
    EXPECT_EQ(record.nof_rbs, vrbs.length());
    EXPECT_EQ(record.symbol_start, pdsch.symbols.start());
    EXPECT_EQ(record.nof_symbols, pdsch.symbols.length());
    EXPECT_EQ(record.nof_layers, pdsch.num_layers);
    ASSERT_FALSE(pdsch.cws.empty());
    EXPECT_EQ(record.nof_codewords, pdsch.cws.size());
    EXPECT_EQ(record.mcs, pdsch.cws[0].mcs_index.value());
    EXPECT_EQ(record.mcs_table, static_cast<uint8_t>(pdsch.cws[0].mcs_table));
    EXPECT_EQ(record.modulation_bits, get_bits_per_symbol(pdsch.cws[0].qam_mod_order));
    EXPECT_EQ(record.rv, pdsch.cws[0].rv_index);
    EXPECT_EQ(record.tbs_bytes, pdsch.cws[0].tb_size.value());
    ++idx;
  }
  for (unsigned i = 0; i != msg.csi_rs_pdus.size(); ++i, ++idx) {
    check_common(idx, seams::fapi_dl_tti_record::pdu_csi_rs);
    EXPECT_EQ(seam.headers[idx].rnti, seams::seam_point::none);
  }
  for (unsigned i = 0; i != msg.ssb_pdus.size(); ++i, ++idx) {
    check_common(idx, seams::fapi_dl_tti_record::pdu_ssb);
    EXPECT_EQ(seam.headers[idx].rnti, seams::seam_point::none);
  }
  for (unsigned i = 0; i != msg.prs_pdus.size(); ++i, ++idx) {
    check_common(idx, seams::fapi_dl_tti_record::pdu_prs);
    EXPECT_EQ(seam.headers[idx].rnti, seams::seam_point::none);
  }
  EXPECT_EQ(idx, total_pdus);
  EXPECT_FALSE(msg.pdsch_pdus.empty());
  EXPECT_FALSE(msg.pdcch_pdus.empty());
}

TEST_F(mac_to_fapi_translator_fixture, ul_dci_seam_emits_one_record_per_pdcch_of_the_request)
{
  seams::seam_collector<seams::fapi_ul_dci_record> seam;
  mac_dl_sched_result_test_helper                  result_test = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(result_test.result);
  ASSERT_TRUE(gateway_spy.ul_dci_msg.has_value());
  const fapi::ul_dci_request& msg = *gateway_spy.ul_dci_msg;

  ASSERT_EQ(seam.drain(), msg.pdus.size());
  ASSERT_FALSE(msg.pdus.empty());
  for (unsigned i = 0; i != msg.pdus.size(); ++i) {
    const fapi::dl_dci_pdu& dci = msg.pdus[i].pdu.dl_dci;
    EXPECT_EQ(seam.records[i].pdu_index, i);
    EXPECT_EQ(seam.records[i].rnti, static_cast<uint16_t>(dci.rnti));
    EXPECT_EQ(seam.headers[i].rnti, static_cast<uint16_t>(dci.rnti));
    EXPECT_EQ(seam.records[i].cce_index, dci.cce_index);
    EXPECT_EQ(seam.records[i].aggregation_level, to_nof_cces(dci.dci_aggregation_level));
    EXPECT_EQ(seam.records[i].dci_payload_bits, dci.payload.size());
    EXPECT_EQ(seam.headers[i].cell, sector_id);
  }
}

TEST_F(mac_to_fapi_translator_fixture, ul_tti_seam_emits_one_record_per_pdu_of_the_request)
{
  seams::seam_collector<seams::fapi_ul_tti_record> seam;
  mac_ul_sched_result_test_helper result_test = build_valid_mac_ul_sched_result_with_all_supported_pdus();
  translator.on_new_uplink_scheduler_results(result_test.result);
  ASSERT_TRUE(gateway_spy.ul_tti_msg.has_value());
  const fapi::ul_tti_request& msg = *gateway_spy.ul_tti_msg;

  const unsigned total_pdus =
      msg.prach_pdus.size() + msg.pusch_pdus.size() + msg.pucch_pdus.size() + msg.srs_pdus.size();
  ASSERT_EQ(seam.drain(), total_pdus);

  auto check_common = [&](unsigned idx, uint8_t pdu_type) {
    const seams::fapi_ul_tti_record& record = seam.records[idx];
    EXPECT_EQ(seam.headers[idx].cell, sector_id);
    EXPECT_EQ(seam.headers[idx].slot, msg.slot.slot_index());
    EXPECT_EQ(record.pdu_index, idx);
    EXPECT_EQ(record.pdu_type, pdu_type);
    if (pdu_type != seams::fapi_ul_tti_record::pdu_srs) {
      EXPECT_EQ(record.srs_nof_repetitions, 0U) << "Only an SRS PDU states the SRS resource parameters";
      EXPECT_EQ(record.srs_periodicity_slots, 0U);
    }
  };

  unsigned idx = 0;
  for (const fapi::ul_prach_pdu& prach : msg.prach_pdus) {
    check_common(idx, seams::fapi_ul_tti_record::pdu_prach);
    const seams::fapi_ul_tti_record& record = seam.records[idx];
    EXPECT_EQ(record.format, static_cast<uint8_t>(prach.prach_format));
    EXPECT_EQ(record.prach_nof_occasions, prach.num_prach_ocas);
    EXPECT_EQ(record.prach_nof_preambles, prach.preambles.length());
    ++idx;
  }
  for (const fapi::ul_pusch_pdu& pusch : msg.pusch_pdus) {
    check_common(idx, seams::fapi_ul_tti_record::pdu_pusch);
    const seams::fapi_ul_tti_record& record = seam.records[idx];
    EXPECT_EQ(record.rnti, static_cast<uint16_t>(pusch.rnti));
    EXPECT_EQ(seam.headers[idx].rnti, static_cast<uint16_t>(pusch.rnti));
    EXPECT_EQ(record.handle, pusch.handle);
    EXPECT_EQ(record.rb_start, pusch.resource_allocation_1.vrbs.start());
    EXPECT_EQ(record.nof_rbs, pusch.resource_allocation_1.vrbs.length());
    EXPECT_EQ(record.nof_symbols, pusch.symbols.length());
    EXPECT_EQ(record.mcs, pusch.mcs_index);
    EXPECT_EQ(record.nof_layers, pusch.num_layers);
    EXPECT_EQ((record.flags & seams::fapi_ul_tti_record::flag_has_pusch_data) != 0, pusch.pusch_data.has_value());
    if (pusch.pusch_data.has_value()) {
      EXPECT_EQ(record.harq_id, static_cast<uint8_t>(pusch.pusch_data->harq_process_id));
      EXPECT_EQ(record.rv, pusch.pusch_data->rv_index);
      EXPECT_EQ(record.tbs_bytes, pusch.pusch_data->tb_size.value());
      EXPECT_EQ((record.flags & seams::fapi_ul_tti_record::flag_new_data) != 0, pusch.pusch_data->new_data);
    }
    ++idx;
  }
  for (const fapi::ul_pucch_pdu& pucch : msg.pucch_pdus) {
    check_common(idx, seams::fapi_ul_tti_record::pdu_pucch);
    const seams::fapi_ul_tti_record& record = seam.records[idx];
    EXPECT_EQ(record.rnti, static_cast<uint16_t>(pucch.rnti));
    EXPECT_EQ(record.rb_start, pucch.prbs.start());
    EXPECT_EQ(record.nof_rbs, pucch.prbs.length());
    EXPECT_EQ(record.format + 1U, pucch.format.index()) << "The variant holds no format at index zero";
    ++idx;
  }
  for (const fapi::ul_srs_pdu& srs : msg.srs_pdus) {
    check_common(idx, seams::fapi_ul_tti_record::pdu_srs);
    const seams::fapi_ul_tti_record& record = seam.records[idx];
    EXPECT_EQ(record.rnti, static_cast<uint16_t>(srs.rnti));
    EXPECT_EQ(record.nof_symbols, srs.ofdm_symbols.length());
    EXPECT_EQ(record.srs_nof_repetitions, static_cast<uint8_t>(srs.num_repetitions));
    EXPECT_EQ(record.srs_resource_type, static_cast<uint8_t>(srs.resource_type));
    EXPECT_EQ(record.srs_periodicity_slots, static_cast<uint16_t>(srs.t_srs));
    EXPECT_EQ(record.srs_slot_offset, srs.t_offset);
    EXPECT_GT(record.srs_nof_repetitions, 0U);
    ++idx;
  }
  EXPECT_EQ(idx, total_pdus);
  EXPECT_FALSE(msg.pusch_pdus.empty());
  EXPECT_FALSE(msg.pucch_pdus.empty());
  EXPECT_FALSE(msg.srs_pdus.empty());
}

TEST_F(mac_to_fapi_translator_fixture, tx_data_seam_emits_the_size_of_every_transport_block)
{
  seams::seam_collector<seams::fapi_tx_data_record> seam;
  mac_dl_sched_result_test_helper                   result_test = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(result_test.result);
  mac_dl_data_result_test_helper data_result = build_valid_mac_data_result_with_all_supported_pdu();
  translator.on_new_downlink_data(data_result.result);
  ASSERT_TRUE(gateway_spy.tx_data_msg.has_value());
  const fapi::tx_data_request& msg = *gateway_spy.tx_data_msg;

  ASSERT_EQ(seam.drain(), msg.pdus.size());
  ASSERT_FALSE(msg.pdus.empty());
  for (unsigned i = 0; i != msg.pdus.size(); ++i) {
    EXPECT_EQ(seam.records[i].pdu_index, i);
    EXPECT_EQ(seam.records[i].cw_index, msg.pdus[i].cw_index);
    EXPECT_EQ(seam.records[i].tb_bytes, msg.pdus[i].pdu.get_buffer().size());
    EXPECT_EQ(seam.headers[i].cell, sector_id);
    EXPECT_EQ(seam.headers[i].sfn, msg.slot.sfn());
  }
}

TEST_F(mac_to_fapi_translator_fixture, last_message_is_notified)
{
  slot_point slot(1, 1, 1);

  ASSERT_FALSE(notifier_spy.notified_slot.has_value());
  translator.on_cell_results_completion(slot);
  EXPECT_EQ(slot, notifier_spy.notified_slot);
}

TEST_F(mac_to_fapi_translator_fixture, dl_tti_message_with_all_pdus_passes)
{
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result_with_all_supported_pdus();
  translator.on_new_downlink_scheduler_results(result_test.result);

  ASSERT_TRUE(gateway_spy.ul_dci_msg.has_value());
  EXPECT_EQ(MAX_UL_PDCCH_PDUS_PER_SLOT, gateway_spy.ul_dci_msg->pdus.size());
  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  const fapi::dl_tti_request& msg = *gateway_spy.dl_tti_msg;
  EXPECT_EQ(MAX_DL_PDCCH_PDUS_PER_SLOT, msg.pdcch_pdus.size());
  EXPECT_EQ(MAX_SSB_PER_SLOT, msg.ssb_pdus.size());
  EXPECT_EQ(MAX_CSI_RS_PDUS_PER_SLOT, msg.csi_rs_pdus.size());
  EXPECT_EQ(MAX_PRS_PDUS_PER_SLOT, msg.prs_pdus.size());
  EXPECT_EQ(MAX_SI_PDUS_PER_SLOT + MAX_RAR_PDUS_PER_SLOT + MAX_UE_PDUS_PER_SLOT + MAX_PAGING_PDUS_PER_SLOT,
            msg.pdsch_pdus.size());
}

TEST_F(mac_to_fapi_translator_fixture, tx_data_message_with_all_pdus_passes)
{
  mac_dl_sched_result_test_helper result_test = build_valid_mac_dl_sched_result_with_all_supported_pdus();
  translator.on_new_downlink_scheduler_results(result_test.result);
  mac_dl_data_result_test_helper data_result = build_valid_mac_data_result_with_all_supported_pdu();
  translator.on_new_downlink_data(data_result.result);

  ASSERT_TRUE(gateway_spy.tx_data_msg.has_value());
  EXPECT_EQ(MAX_SI_PDUS_PER_SLOT + MAX_RAR_PDUS_PER_SLOT + MAX_UE_PDUS_PER_SLOT + MAX_PAGING_PDUS_PER_SLOT,
            gateway_spy.tx_data_msg->pdus.size());
}

TEST_F(mac_to_fapi_translator_fixture, ul_tti_message_with_all_pdus_passes)
{
  mac_ul_sched_result_test_helper result_test = build_valid_mac_ul_sched_result_with_all_supported_pdus();
  translator.on_new_uplink_scheduler_results(result_test.result);

  ASSERT_TRUE(gateway_spy.ul_tti_msg.has_value());
  const fapi::ul_tti_request& msg = *gateway_spy.ul_tti_msg;
  EXPECT_EQ(MAX_PRACH_OCCASIONS_PER_SLOT, msg.prach_pdus.size());
  EXPECT_EQ(MAX_PUSCH_PDUS_PER_SLOT, msg.pusch_pdus.size());
  EXPECT_EQ(MAX_PUCCH_PDUS_PER_SLOT, msg.pucch_pdus.size());
  EXPECT_EQ(MAX_SRS_PDUS_PER_SLOT, msg.srs_pdus.size());
}

TEST_F(mac_to_fapi_translator_fixture, scheduler_results_slot_is_forwarded_in_every_request)
{
  mac_dl_sched_result_test_helper dl_result_test = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(dl_result_test.result);
  mac_dl_data_result_test_helper data_result_test = build_valid_mac_data_result();
  translator.on_new_downlink_data(data_result_test.result);
  mac_ul_sched_result_test_helper ul_result_test = build_valid_mac_ul_sched_result();
  translator.on_new_uplink_scheduler_results(ul_result_test.result);

  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  ASSERT_TRUE(gateway_spy.ul_dci_msg.has_value());
  ASSERT_TRUE(gateway_spy.tx_data_msg.has_value());
  ASSERT_TRUE(gateway_spy.ul_tti_msg.has_value());
  EXPECT_EQ(dl_result_test.result.slot, gateway_spy.dl_tti_msg->slot);
  EXPECT_EQ(dl_result_test.result.slot, gateway_spy.ul_dci_msg->slot);
  EXPECT_EQ(data_result_test.result.slot, gateway_spy.tx_data_msg->slot);
  EXPECT_EQ(ul_result_test.result.slot, gateway_spy.ul_tti_msg->slot);
}

TEST_F(mac_to_fapi_translator_fixture, ul_dci_request_is_not_sent_when_there_are_no_ul_pdcch_pdus)
{
  mac_dl_sched_result_test_helper result_test;
  result_test.result.slot   = slot_point(subcarrier_spacing::kHz30, 1, 1);
  result_test.result.dl_res = result_test.sched_result;

  translator.on_new_downlink_scheduler_results(result_test.result);

  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  EXPECT_TRUE(gateway_spy.dl_tti_msg->empty());
  EXPECT_FALSE(gateway_spy.ul_dci_msg.has_value());
}

/// Returns the number of CSI-RS PDUs for rate matching of each PDSCH PDU of the given DL_TTI.request.
static std::vector<unsigned> get_nof_csi_pdus_for_rm(const fapi::dl_tti_request& msg)
{
  std::vector<unsigned> nof_csi_pdus;
  for (const auto& pdsch : msg.pdsch_pdus) {
    nof_csi_pdus.push_back(pdsch.nof_csi_pdus_for_rm);
  }
  return nof_csi_pdus;
}

TEST_F(mac_to_fapi_translator_fixture, pdsch_pdus_carry_the_number_of_csi_rs_pdus_of_the_slot)
{
  mac_dl_sched_result_test_helper with_csi_rs = build_valid_mac_dl_sched_result_with_all_supported_pdus();
  translator.on_new_downlink_scheduler_results(with_csi_rs.result);

  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  std::vector<unsigned> nof_csi_pdus = get_nof_csi_pdus_for_rm(*gateway_spy.dl_tti_msg);
  EXPECT_FALSE(nof_csi_pdus.empty());
  EXPECT_EQ(std::vector<unsigned>(nof_csi_pdus.size(), MAX_CSI_RS_PDUS_PER_SLOT), nof_csi_pdus);
}

TEST_F(mac_to_fapi_translator_fixture, pdsch_pdus_carry_no_csi_rs_pdus_when_the_slot_has_none)
{
  mac_dl_sched_result_test_helper without_csi_rs = build_valid_mac_dl_sched_result();
  translator.on_new_downlink_scheduler_results(without_csi_rs.result);

  ASSERT_TRUE(gateway_spy.dl_tti_msg.has_value());
  std::vector<unsigned> nof_csi_pdus = get_nof_csi_pdus_for_rm(*gateway_spy.dl_tti_msg);
  EXPECT_FALSE(nof_csi_pdus.empty());
  EXPECT_EQ(std::vector<unsigned>(nof_csi_pdus.size(), 0U), nof_csi_pdus);
}

TEST_F(mac_to_fapi_translator_fixture, tx_data_pdus_keep_the_order_and_codeword_of_the_mac_pdus)
{
  // One SIB, then a UE grant with two codewords, a UE grant with one codeword and a paging grant.
  static constexpr std::array<unsigned, 1> one_cw    = {0};
  static constexpr std::array<unsigned, 3> ue_grants = {0, 1, 0};

  mac_dl_data_result_test_helper data_result = make_data_result(one_cw, {}, ue_grants, one_cw);
  translator.on_new_downlink_data(data_result.result);

  ASSERT_TRUE(gateway_spy.tx_data_msg.has_value());
  const auto& pdus = gateway_spy.tx_data_msg->pdus;
  ASSERT_EQ(5U, pdus.size());
  static constexpr std::array<unsigned, 5> expected_codewords = {0, 0, 1, 0, 0};
  for (unsigned i = 0, e = pdus.size(); i != e; ++i) {
    SCOPED_TRACE(i);
    // Each transport block holds the position of its PDU in the MAC data result.
    span<const uint8_t> payload = pdus[i].pdu.get_buffer();
    ASSERT_EQ(1U, payload.size());
    EXPECT_EQ(i, payload.front());
    EXPECT_EQ(expected_codewords[i], pdus[i].cw_index);
  }
}

TEST_F(mac_to_fapi_translator_fixture, results_are_dropped_while_the_translator_is_stopped_and_sent_again_once_started)
{
  mac_dl_sched_result_test_helper dl_result_test   = build_valid_mac_dl_sched_result();
  mac_dl_data_result_test_helper  data_result_test = build_valid_mac_data_result();
  mac_ul_sched_result_test_helper ul_result_test   = build_valid_mac_ul_sched_result();

  auto send_results = [&]() {
    translator.on_new_downlink_scheduler_results(dl_result_test.result);
    translator.on_new_downlink_data(data_result_test.result);
    translator.on_new_uplink_scheduler_results(ul_result_test.result);
  };

  translator.stop();
  send_results();

  EXPECT_FALSE(gateway_spy.dl_tti_msg.has_value());
  EXPECT_FALSE(gateway_spy.ul_dci_msg.has_value());
  EXPECT_FALSE(gateway_spy.tx_data_msg.has_value());
  EXPECT_FALSE(gateway_spy.ul_tti_msg.has_value());

  translator.start();
  send_results();

  EXPECT_TRUE(gateway_spy.dl_tti_msg.has_value());
  EXPECT_TRUE(gateway_spy.tx_data_msg.has_value());
  EXPECT_TRUE(gateway_spy.ul_tti_msg.has_value());

  // The translator holds a stop token until the cell results are completed.
  translator.on_cell_results_completion(dl_result_test.result.slot);
}
