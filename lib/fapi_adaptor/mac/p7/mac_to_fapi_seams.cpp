// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "mac_to_fapi_seams.h"
#include "ocudu/fapi/p7/messages/dl_tti_request.h"
#include "ocudu/fapi/p7/messages/tx_data_request.h"
#include "ocudu/fapi/p7/messages/ul_dci_request.h"
#include "ocudu/fapi/p7/messages/ul_tti_request.h"
#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"

using namespace ocudu;
using namespace fapi_adaptor;

namespace {

/// Returns the precoding matrix index of the first PRG of a PDU, or \c fapi_record_none if it carries none.
uint16_t first_precoding_matrix_index(const fapi::tx_precoding_and_beamforming_pdu& pdu)
{
  if (const auto* index = std::get_if<fapi::precoding_matrix_index>(&pdu.prg.precoding)) {
    return *index;
  }
  return seams::fapi_record_none;
}

seams::fapi_dl_tti_record make_dl_record(uint8_t pdu_type, unsigned pdu_index)
{
  seams::fapi_dl_tti_record record{};
  record.pdu_type               = pdu_type;
  record.pdu_index              = static_cast<uint8_t>(pdu_index);
  record.precoding_matrix_index = seams::fapi_record_none;
  return record;
}

void fill_pdcch(seams::fapi_dl_tti_record& record, const fapi::dl_pdcch_pdu& pdu)
{
  record.rnti                   = static_cast<uint16_t>(pdu.dl_dci.rnti);
  record.bwp_start              = static_cast<uint16_t>(pdu.coreset_bwp.start());
  record.bwp_size               = static_cast<uint16_t>(pdu.coreset_bwp.length());
  record.symbol_start           = static_cast<uint8_t>(pdu.symbols.start());
  record.nof_symbols            = static_cast<uint8_t>(pdu.symbols.length());
  record.cce_index              = pdu.dl_dci.cce_index;
  record.aggregation_level      = static_cast<uint8_t>(to_nof_cces(pdu.dl_dci.dci_aggregation_level));
  record.dci_payload_bits       = static_cast<uint16_t>(pdu.dl_dci.payload.size());
  record.precoding_matrix_index = first_precoding_matrix_index(pdu.dl_dci.precoding_and_beamforming);
  record.prg_size               = pdu.dl_dci.precoding_and_beamforming.prg_size;
}

void fill_pdsch(seams::fapi_dl_tti_record& record, const fapi::dl_pdsch_pdu& pdu)
{
  record.rnti      = static_cast<uint16_t>(pdu.rnti);
  record.bwp_start = static_cast<uint16_t>(pdu.bwp.start());
  record.bwp_size  = static_cast<uint16_t>(pdu.bwp.length());
  if (const auto* type1 = std::get_if<fapi::resource_allocation_type_1>(&pdu.resource_alloc)) {
    record.rb_start = static_cast<uint16_t>(type1->vrbs.start());
    record.nof_rbs  = static_cast<uint16_t>(type1->vrbs.length());
  } else if (const auto* type0 = std::get_if<fapi::resource_allocation_type_0>(&pdu.resource_alloc)) {
    const int first = type0->vrbs.find_lowest();
    record.rb_start = static_cast<uint16_t>(first < 0 ? 0 : first);
    record.nof_rbs  = static_cast<uint16_t>(type0->vrbs.count());
    record.flags |= seams::fapi_dl_tti_record::flag_non_contiguous;
  }
  record.symbol_start  = static_cast<uint8_t>(pdu.symbols.start());
  record.nof_symbols   = static_cast<uint8_t>(pdu.symbols.length());
  record.nof_layers    = pdu.num_layers;
  record.nof_codewords = static_cast<uint8_t>(pdu.cws.size());
  if (not pdu.cws.empty()) {
    const fapi::dl_pdsch_codeword& cw = pdu.cws[0];
    record.mcs                        = static_cast<uint8_t>(cw.mcs_index.value());
    record.mcs_table                  = static_cast<uint8_t>(cw.mcs_table);
    record.modulation_bits            = static_cast<uint8_t>(get_bits_per_symbol(cw.qam_mod_order));
    record.rv                         = cw.rv_index;
    record.tbs_bytes                  = static_cast<uint32_t>(cw.tb_size.value());
  }
  record.precoding_matrix_index = first_precoding_matrix_index(pdu.precoding_and_beamforming);
  record.prg_size               = pdu.precoding_and_beamforming.prg_size;
}

} // namespace

void fapi_adaptor::emit_dl_tti_seam(unsigned sector_id, const fapi::dl_tti_request& msg) noexcept
{
  unsigned pdu_index = 0;
  for (const fapi::dl_pdcch_pdu& pdcch : msg.pdcch_pdus) {
    seams::fapi_dl_tti_record record = make_dl_record(seams::fapi_dl_tti_record::pdu_pdcch, pdu_index++);
    fill_pdcch(record, pdcch);
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (const fapi::dl_pdsch_pdu& pdsch : msg.pdsch_pdus) {
    seams::fapi_dl_tti_record record = make_dl_record(seams::fapi_dl_tti_record::pdu_pdsch, pdu_index++);
    fill_pdsch(record, pdsch);
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (unsigned i = 0, e = msg.csi_rs_pdus.size(); i != e; ++i) {
    seams::fapi_dl_tti_record record = make_dl_record(seams::fapi_dl_tti_record::pdu_csi_rs, pdu_index++);
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (unsigned i = 0, e = msg.ssb_pdus.size(); i != e; ++i) {
    seams::fapi_dl_tti_record record = make_dl_record(seams::fapi_dl_tti_record::pdu_ssb, pdu_index++);
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (unsigned i = 0, e = msg.prs_pdus.size(); i != e; ++i) {
    seams::fapi_dl_tti_record record = make_dl_record(seams::fapi_dl_tti_record::pdu_prs, pdu_index++);
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
}

void fapi_adaptor::emit_ul_tti_seam(unsigned sector_id, const fapi::ul_tti_request& msg) noexcept
{
  unsigned pdu_index = 0;
  for (const fapi::ul_prach_pdu& prach : msg.prach_pdus) {
    seams::fapi_ul_tti_record record{};
    record.pdu_index            = static_cast<uint8_t>(pdu_index++);
    record.harq_id              = 0xff;
    record.pdu_type             = seams::fapi_ul_tti_record::pdu_prach;
    record.handle               = prach.handle;
    record.format               = static_cast<uint8_t>(prach.prach_format);
    record.symbol_start         = prach.prach_start_symbol;
    record.prach_nof_occasions  = prach.num_prach_ocas;
    record.prach_fd_index       = prach.index_fd_ra;
    record.prach_preamble_start = prach.preambles.start();
    record.prach_nof_preambles  = static_cast<uint8_t>(prach.preambles.length());
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (const fapi::ul_pusch_pdu& pusch : msg.pusch_pdus) {
    seams::fapi_ul_tti_record record{};
    record.pdu_index       = static_cast<uint8_t>(pdu_index++);
    record.harq_id         = 0xff;
    record.pdu_type        = seams::fapi_ul_tti_record::pdu_pusch;
    record.rnti            = static_cast<uint16_t>(pusch.rnti);
    record.handle          = pusch.handle;
    record.bwp_start       = static_cast<uint16_t>(pusch.bwp.start());
    record.bwp_size        = static_cast<uint16_t>(pusch.bwp.length());
    record.rb_start        = static_cast<uint16_t>(pusch.resource_allocation_1.vrbs.start());
    record.nof_rbs         = static_cast<uint16_t>(pusch.resource_allocation_1.vrbs.length());
    record.symbol_start    = static_cast<uint8_t>(pusch.symbols.start());
    record.nof_symbols     = static_cast<uint8_t>(pusch.symbols.length());
    record.nof_layers      = pusch.num_layers;
    record.mcs             = pusch.mcs_index;
    record.mcs_table       = static_cast<uint8_t>(pusch.mcs_table);
    record.modulation_bits = static_cast<uint8_t>(get_bits_per_symbol(pusch.qam_mod_order));
    if (pusch.pusch_data.has_value()) {
      record.rv        = pusch.pusch_data->rv_index;
      record.harq_id   = static_cast<uint8_t>(pusch.pusch_data->harq_process_id);
      record.tbs_bytes = static_cast<uint32_t>(pusch.pusch_data->tb_size.value());
      record.flags |= seams::fapi_ul_tti_record::flag_has_pusch_data;
      if (pusch.pusch_data->new_data) {
        record.flags |= seams::fapi_ul_tti_record::flag_new_data;
      }
    }
    if (pusch.pusch_uci.has_value()) {
      record.harq_ack_bits  = static_cast<uint16_t>(pusch.pusch_uci->harq_ack_bit.value());
      record.csi_part1_bits = static_cast<uint16_t>(pusch.pusch_uci->csi_part1_bit.value());
      record.flags |= seams::fapi_ul_tti_record::flag_has_pusch_uci;
    }
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (const fapi::ul_pucch_pdu& pucch : msg.pucch_pdus) {
    seams::fapi_ul_tti_record record{};
    record.pdu_index    = static_cast<uint8_t>(pdu_index++);
    record.harq_id      = 0xff;
    record.pdu_type     = seams::fapi_ul_tti_record::pdu_pucch;
    record.rnti         = static_cast<uint16_t>(pucch.rnti);
    record.handle       = pucch.handle;
    record.bwp_start    = static_cast<uint16_t>(pucch.bwp.start());
    record.bwp_size     = static_cast<uint16_t>(pucch.bwp.length());
    record.rb_start     = static_cast<uint16_t>(pucch.prbs.start());
    record.nof_rbs      = static_cast<uint16_t>(pucch.prbs.length());
    record.symbol_start = static_cast<uint8_t>(pucch.symbols.start());
    record.nof_symbols  = static_cast<uint8_t>(pucch.symbols.length());
    if (const auto* f0 = std::get_if<fapi::ul_pucch_pdu_format_0>(&pucch.format)) {
      record.format        = 0;
      record.harq_ack_bits = static_cast<uint16_t>(f0->bit_len_harq.value());
      record.flags |= f0->sr_present ? seams::fapi_ul_tti_record::flag_sr : 0;
    } else if (const auto* f1 = std::get_if<fapi::ul_pucch_pdu_format_1>(&pucch.format)) {
      record.format        = 1;
      record.harq_ack_bits = static_cast<uint16_t>(f1->bit_len_harq.value());
      record.flags |= f1->sr_present ? seams::fapi_ul_tti_record::flag_sr : 0;
    } else if (const auto* f2 = std::get_if<fapi::ul_pucch_pdu_format_2>(&pucch.format)) {
      record.format         = 2;
      record.harq_ack_bits  = static_cast<uint16_t>(f2->bit_len_harq.value());
      record.csi_part1_bits = static_cast<uint16_t>(f2->csi_part1_bit_length.value());
      record.flags |= f2->sr_bit_len != sr_nof_bits::no_sr ? seams::fapi_ul_tti_record::flag_sr : 0;
    } else if (const auto* f3 = std::get_if<fapi::ul_pucch_pdu_format_3>(&pucch.format)) {
      record.format         = 3;
      record.harq_ack_bits  = static_cast<uint16_t>(f3->bit_len_harq.value());
      record.csi_part1_bits = static_cast<uint16_t>(f3->csi_part1_bit_length.value());
      record.flags |= f3->sr_bit_len != sr_nof_bits::no_sr ? seams::fapi_ul_tti_record::flag_sr : 0;
    } else if (const auto* f4 = std::get_if<fapi::ul_pucch_pdu_format_4>(&pucch.format)) {
      record.format         = 4;
      record.harq_ack_bits  = static_cast<uint16_t>(f4->bit_len_harq.value());
      record.csi_part1_bits = static_cast<uint16_t>(f4->csi_part1_bit_length.value());
      record.flags |= f4->sr_bit_len != sr_nof_bits::no_sr ? seams::fapi_ul_tti_record::flag_sr : 0;
    }
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
  for (const fapi::ul_srs_pdu& srs : msg.srs_pdus) {
    seams::fapi_ul_tti_record record{};
    record.pdu_index             = static_cast<uint8_t>(pdu_index++);
    record.harq_id               = 0xff;
    record.pdu_type              = seams::fapi_ul_tti_record::pdu_srs;
    record.rnti                  = static_cast<uint16_t>(srs.rnti);
    record.handle                = srs.handle;
    record.bwp_start             = static_cast<uint16_t>(srs.bwp.start());
    record.bwp_size              = static_cast<uint16_t>(srs.bwp.length());
    record.symbol_start          = static_cast<uint8_t>(srs.ofdm_symbols.start());
    record.nof_symbols           = static_cast<uint8_t>(srs.ofdm_symbols.length());
    record.srs_nof_repetitions   = static_cast<uint8_t>(srs.num_repetitions);
    record.srs_resource_type     = static_cast<uint8_t>(srs.resource_type);
    record.srs_periodicity_slots = static_cast<uint16_t>(srs.t_srs);
    record.srs_slot_offset       = srs.t_offset;
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
  }
}

void fapi_adaptor::emit_ul_dci_seam(unsigned sector_id, const fapi::ul_dci_request& msg) noexcept
{
  for (unsigned i = 0, e = msg.pdus.size(); i != e; ++i) {
    const fapi::dl_pdcch_pdu& pdu = msg.pdus[i].pdu;
    seams::fapi_ul_dci_record record{};
    record.pdu_index              = static_cast<uint8_t>(i);
    record.cce_index              = pdu.dl_dci.cce_index;
    record.rnti                   = static_cast<uint16_t>(pdu.dl_dci.rnti);
    record.bwp_start              = static_cast<uint16_t>(pdu.coreset_bwp.start());
    record.bwp_size               = static_cast<uint16_t>(pdu.coreset_bwp.length());
    record.symbol_start           = static_cast<uint8_t>(pdu.symbols.start());
    record.nof_symbols            = static_cast<uint8_t>(pdu.symbols.length());
    record.aggregation_level      = static_cast<uint8_t>(to_nof_cces(pdu.dl_dci.dci_aggregation_level));
    record.dci_payload_bits       = static_cast<uint16_t>(pdu.dl_dci.payload.size());
    record.precoding_matrix_index = first_precoding_matrix_index(pdu.dl_dci.precoding_and_beamforming);
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot, pdu.dl_dci.rnti));
  }
}

void fapi_adaptor::emit_tx_data_seam(unsigned sector_id, const fapi::tx_data_request& msg) noexcept
{
  for (unsigned i = 0, e = msg.pdus.size(); i != e; ++i) {
    const fapi::tx_data_req_pdu& pdu = msg.pdus[i];
    seams::fapi_tx_data_record   record{};
    record.pdu_index = static_cast<uint16_t>(i);
    record.cw_index  = pdu.cw_index;
    record.tb_bytes  = static_cast<uint32_t>(pdu.pdu.get_buffer().size());
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot));
  }
}
