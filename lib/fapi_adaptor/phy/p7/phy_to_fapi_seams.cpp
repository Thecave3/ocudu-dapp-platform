// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "phy_to_fapi_seams.h"
#include "ocudu/fapi/p7/messages/crc_indication.h"
#include "ocudu/fapi/p7/messages/rach_indication.h"
#include "ocudu/fapi/p7/messages/rx_data_indication.h"
#include "ocudu/fapi/p7/messages/srs_indication.h"
#include "ocudu/fapi/p7/messages/uci_indication.h"
#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <cmath>

using namespace ocudu;
using namespace fapi_adaptor;

namespace {

int32_t to_ns(phy_time_unit time)
{
  return static_cast<int32_t>(std::lround(time.to_seconds() * 1e9));
}

/// Fills the channel measurements that every uplink indication shares.
template <typename Record, typename Pdu>
void fill_measurements(Record& record, const Pdu& pdu)
{
  if (pdu.ul_sinr_metric_dB.has_value()) {
    record.sinr_db = *pdu.ul_sinr_metric_dB;
    record.valid |= seams::fapi_valid_sinr;
  }
  if (pdu.timing_advance_offset.has_value()) {
    record.ta_offset_ns = to_ns(*pdu.timing_advance_offset);
    record.valid |= seams::fapi_valid_ta;
  }
  if (pdu.rssi.has_value()) {
    record.rssi_dbfs = pdu.rssi->to_dBFS();
    record.valid |= seams::fapi_valid_rssi;
  }
  if (pdu.rsrp.has_value()) {
    record.rsrp_dbfs = pdu.rsrp->to_dBFS();
    record.valid |= seams::fapi_valid_rsrp;
  }
}

/// \brief Packs the first bits of a UCI payload into bytes, most significant bit first.
/// \return True if the payload holds more bits than the destination.
bool pack_bits(uint8_t* out, unsigned max_bytes, const uci_payload_type& payload)
{
  const unsigned nof_bits = std::min<unsigned>(payload.size(), max_bytes * 8);
  for (unsigned i = 0; i != nof_bits; ++i) {
    if (payload.test(i)) {
      out[i / 8] |= static_cast<uint8_t>(0x80U >> (i % 8));
    }
  }
  return payload.size() > nof_bits;
}

void fill_harq(seams::fapi_uci_record& record, const fapi::uci_harq_pdu& harq)
{
  record.flags |= seams::fapi_uci_record::flag_harq_present;
  record.harq_status   = static_cast<uint8_t>(harq.detection_status);
  record.harq_nof_bits = static_cast<uint16_t>(harq.payload.size());
  if (pack_bits(record.harq, seams::fapi_uci_max_harq_bytes, harq.payload)) {
    record.flags |= seams::fapi_uci_record::flag_harq_truncated;
  }
}

void fill_csi1(seams::fapi_uci_record& record, const fapi::uci_csi_part1& csi)
{
  record.flags |= seams::fapi_uci_record::flag_csi1_present;
  record.csi1_status   = static_cast<uint8_t>(csi.detection_status);
  record.csi1_nof_bits = static_cast<uint16_t>(csi.payload.size());
  if (pack_bits(record.csi1, seams::fapi_uci_max_csi_part1_bytes, csi.payload)) {
    record.flags |= seams::fapi_uci_record::flag_csi1_truncated;
  }
}

void fill_csi2(seams::fapi_uci_record& record, const fapi::uci_csi_part2& csi)
{
  record.flags |= seams::fapi_uci_record::flag_csi2_present;
  record.csi2_status   = static_cast<uint8_t>(csi.detection_status);
  record.csi2_nof_bits = static_cast<uint16_t>(csi.payload.size());
  if (pack_bits(record.csi2, seams::fapi_uci_max_csi_part2_bytes, csi.payload)) {
    record.flags |= seams::fapi_uci_record::flag_csi2_truncated;
  }
}

} // namespace

void fapi_adaptor::emit_crc_seam(unsigned sector_id, const fapi::crc_indication& msg) noexcept
{
  const fapi::crc_ind_pdu& pdu = msg.pdu;
  seams::fapi_crc_record   record{};
  record.handle  = pdu.handle;
  record.rnti    = static_cast<uint16_t>(pdu.rnti);
  record.harq_id = static_cast<uint8_t>(pdu.harq_id);
  record.crc_ok  = pdu.tb_crc_status_ok ? 1 : 0;
  record.rapid   = pdu.rapid.value_or(0xff);
  fill_measurements(record, pdu);
  seams::emit(record, seams::make_seam_point(sector_id, msg.slot, pdu.rnti));
}

void fapi_adaptor::emit_uci_seam(unsigned sector_id, const fapi::uci_indication& msg) noexcept
{
  seams::fapi_uci_record record{};
  if (const auto* pusch = std::get_if<fapi::uci_pusch_pdu>(&msg.pdu)) {
    record.pdu_type = seams::fapi_uci_record::pdu_pusch;
    record.handle   = pusch->handle;
    record.rnti     = static_cast<uint16_t>(pusch->rnti);
    fill_measurements(record, *pusch);
    if (pusch->harq.has_value()) {
      fill_harq(record, *pusch->harq);
    }
    if (pusch->csi_part1.has_value()) {
      fill_csi1(record, *pusch->csi_part1);
    }
    if (pusch->csi_part2.has_value()) {
      fill_csi2(record, *pusch->csi_part2);
    }
  } else if (const auto* f01 = std::get_if<fapi::uci_pucch_pdu_format_0_1>(&msg.pdu)) {
    record.pdu_type     = seams::fapi_uci_record::pdu_pucch_f0_f1;
    record.handle       = f01->handle;
    record.rnti         = static_cast<uint16_t>(f01->rnti);
    record.pucch_format = f01->pucch_format == fapi::uci_pucch_pdu_format_0_1::format_type::format_0 ? 0 : 1;
    fill_measurements(record, *f01);
    if (f01->sr.has_value()) {
      record.flags |= seams::fapi_uci_record::flag_sr_present;
      if (f01->sr->sr_detected) {
        record.flags |= seams::fapi_uci_record::flag_sr_detected;
      }
    }
    if (f01->harq.has_value()) {
      record.flags |= seams::fapi_uci_record::flag_harq_present;
      record.harq_nof_bits = static_cast<uint16_t>(f01->harq->harq_values.size());
      // One value per bit: NACK, ACK or DTX.
      for (unsigned i = 0, e = f01->harq->harq_values.size(); i != e; ++i) {
        record.harq[i] = static_cast<uint8_t>(f01->harq->harq_values[i]);
      }
    }
  } else if (const auto* f234 = std::get_if<fapi::uci_pucch_pdu_format_2_3_4>(&msg.pdu)) {
    record.pdu_type     = seams::fapi_uci_record::pdu_pucch_f2_f4;
    record.handle       = f234->handle;
    record.rnti         = static_cast<uint16_t>(f234->rnti);
    record.pucch_format = static_cast<uint8_t>(2U + static_cast<unsigned>(f234->pucch_format));
    fill_measurements(record, *f234);
    if (f234->sr.has_value()) {
      record.flags |= seams::fapi_uci_record::flag_sr_present;
      record.sr_nof_bits = static_cast<uint8_t>(f234->sr->sr_payload.size());
      for (unsigned i = 0, e = f234->sr->sr_payload.size(); i != e; ++i) {
        if (f234->sr->sr_payload.test(i)) {
          record.sr_bits |= static_cast<uint8_t>(1U << i);
          record.flags |= seams::fapi_uci_record::flag_sr_detected;
        }
      }
    }
    if (f234->harq.has_value()) {
      fill_harq(record, *f234->harq);
    }
    if (f234->csi_part1.has_value()) {
      fill_csi1(record, *f234->csi_part1);
    }
    if (f234->csi_part2.has_value()) {
      fill_csi2(record, *f234->csi_part2);
    }
  } else {
    return;
  }
  seams::emit(record, seams::make_seam_point(sector_id, msg.slot, to_rnti(record.rnti)));
}

void fapi_adaptor::emit_srs_seam(unsigned sector_id, const fapi::srs_indication& msg) noexcept
{
  const fapi::srs_indication_pdu& pdu = msg.pdu;
  seams::fapi_srs_record          record{};
  record.handle = pdu.handle;
  record.rnti   = static_cast<uint16_t>(pdu.rnti);
  if (pdu.timing_advance_offset.has_value()) {
    record.ta_offset_ns = to_ns(*pdu.timing_advance_offset);
    record.valid |= seams::fapi_valid_ta;
  }
  if (pdu.matrix.has_value()) {
    record.flags |= seams::fapi_srs_record::flag_has_matrix;
    record.nof_rx_ports = static_cast<uint8_t>(pdu.matrix->get_nof_rx_ports());
    record.nof_tx_ports = static_cast<uint8_t>(pdu.matrix->get_nof_tx_ports());
  }
  if (pdu.positioning.has_value()) {
    record.flags |= seams::fapi_srs_record::flag_has_positioning;
    if (pdu.positioning->rsrp.has_value()) {
      record.rsrp_dbfs = pdu.positioning->rsrp->to_dBFS();
      record.valid |= seams::fapi_valid_rsrp;
    }
  }
  seams::emit(record, seams::make_seam_point(sector_id, msg.slot, pdu.rnti));
}

void fapi_adaptor::emit_rach_seam(unsigned sector_id, const fapi::rach_indication& msg) noexcept
{
  const fapi::rach_indication_pdu& pdu = msg.pdu;
  // The occasion bounds the loop to its 64 preambles.
  for (const fapi::rach_indication_pdu_preamble& preamble : pdu.preambles) {
    seams::fapi_rach_record record{};
    record.handle         = pdu.handle;
    record.symbol_index   = pdu.symbol_index;
    record.slot_index     = pdu.slot_index;
    record.ra_index       = pdu.ra_index;
    record.preamble_index = preamble.preamble_index;
    if (preamble.timing_advance_offset.has_value()) {
      record.ta_offset_ns = to_ns(*preamble.timing_advance_offset);
      record.valid |= seams::fapi_valid_ta;
    }
    if (preamble.preamble_pwr.has_value()) {
      record.power_dbfs = preamble.preamble_pwr->to_dBFS();
      record.valid |= seams::fapi_valid_rssi;
    }
    if (preamble.preamble_snr_dB.has_value()) {
      record.snr_db = *preamble.preamble_snr_dB;
      record.valid |= seams::fapi_valid_sinr;
    }
    if (pdu.avg_rssi.has_value()) {
      record.avg_rssi_dbfs = pdu.avg_rssi->to_dBFS();
      record.valid |= seams::fapi_valid_rsrp;
    }
    seams::emit(record, seams::make_seam_point(sector_id, msg.slot));
  }
}

void fapi_adaptor::emit_rx_data_seam(unsigned sector_id, const fapi::rx_data_indication& msg) noexcept
{
  const fapi::rx_data_indication_pdu& pdu = msg.pdu;
  seams::fapi_rx_data_record          record{};
  record.handle   = pdu.handle;
  record.rnti     = static_cast<uint16_t>(pdu.rnti);
  record.harq_id  = static_cast<uint8_t>(pdu.harq_id);
  record.rapid    = pdu.rapid.value_or(0xff);
  record.tb_bytes = static_cast<uint32_t>(pdu.transport_block.size());
  seams::emit(record, seams::make_seam_point(sector_id, msg.slot, pdu.rnti));
}
