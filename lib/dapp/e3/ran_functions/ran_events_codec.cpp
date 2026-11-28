// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include "ocudu/ran/plmn_identity.h"

extern "C" {
#include "RanEvents-BearerIdentity.h"
#include "RanEvents-Body.h"
#include "RanEvents-E1apBearer.h"
#include "RanEvents-FapiCrc.h"
#include "RanEvents-FapiDlTtiPdu.h"
#include "RanEvents-FapiRachPreamble.h"
#include "RanEvents-FapiRxData.h"
#include "RanEvents-FapiSrs.h"
#include "RanEvents-FapiTxDataPdu.h"
#include "RanEvents-FapiUci.h"
#include "RanEvents-FapiUlDciPdu.h"
#include "RanEvents-FapiUlTtiPdu.h"
#include "RanEvents-IndicationData.h"
#include "RanEvents-LcgBufferSize.h"
#include "RanEvents-MsgCopy.h"
#include "RanEvents-NgapProcedure.h"
#include "RanEvents-PdcpDl.h"
#include "RanEvents-PdcpEvent.h"
#include "RanEvents-PdcpUl.h"
#include "RanEvents-RadioTime.h"
#include "RanEvents-RanFunctionData.h"
#include "RanEvents-Record.h"
#include "RanEvents-RecordHeader.h"
#include "RanEvents-RlcDl.h"
#include "RanEvents-RlcEvent.h"
#include "RanEvents-RlcUl.h"
#include "RanEvents-RrcProcedure.h"
#include "RanEvents-SNSSAI.h"
#include "RanEvents-SchedHarq.h"
#include "RanEvents-SchedInput.h"
#include "RanEvents-SeamStats.h"
#include "RanEvents-SliceAllocation.h"
#include "RanEvents-SlotClock.h"
#include "RanEvents-SlotControlApplied.h"
#include "RanEvents-SlotSnapshot.h"
#include "RanEvents-SnapshotGrant.h"
#include "RanEvents-SnapshotSlice.h"
#include "RanEvents-SnapshotUe.h"
#include "RanEvents-StreamDescriptor.h"
#include "RanEvents-SubscriptionData.h"
#include "RanEvents-UciPayload.h"
#include "RanEvents-UeIdentity.h"
#include "RanEvents-UeLifecycle.h"
}

#include "../asn1_codec_internal.h"
#include <cmath>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::e3::asn1_detail;

namespace {

constexpr std::size_t maximum_indication_bytes = e3ap_maximum_payload_bytes;

struct stream_entry {
  ran_events_stream stream;
  const char*       name;
  /// Seam that feeds the stream, or \c seams::seam_id::count.
  seams::seam_id seam;
  bool           has_rnti;
};

constexpr stream_entry stream_table[] = {
    {ran_events_stream::ue_identity, "ue.identity", seams::seam_id::ue_identity, true},
    {ran_events_stream::fapi_dl_tti, "fapi.dl_tti", seams::seam_id::fapi_dl_tti, true},
    {ran_events_stream::fapi_ul_tti, "fapi.ul_tti", seams::seam_id::fapi_ul_tti, true},
    {ran_events_stream::fapi_ul_dci, "fapi.ul_dci", seams::seam_id::fapi_ul_dci, true},
    {ran_events_stream::fapi_tx_data, "fapi.tx_data", seams::seam_id::fapi_tx_data, false},
    {ran_events_stream::fapi_crc, "fapi.crc", seams::seam_id::fapi_crc, true},
    {ran_events_stream::fapi_uci, "fapi.uci", seams::seam_id::fapi_uci, true},
    {ran_events_stream::fapi_srs, "fapi.srs", seams::seam_id::fapi_srs, true},
    {ran_events_stream::fapi_rach, "fapi.rach", seams::seam_id::fapi_rach, false},
    {ran_events_stream::fapi_rx_data, "fapi.rx_data", seams::seam_id::fapi_rx_data, true},
    {ran_events_stream::slice_allocation, "slice.allocation", seams::seam_id::slice_allocation, false},
    {ran_events_stream::seam_stats, "seam.stats", seams::seam_id::seam_stats, false},
    {ran_events_stream::slot_snapshot, "slot.snapshot", seams::seam_id::count, true},
    {ran_events_stream::sched_input, "sched.input", seams::seam_id::sched_input, true},
    {ran_events_stream::sched_harq, "sched.harq", seams::seam_id::sched_harq, true},
    {ran_events_stream::ue_lifecycle, "ue.lifecycle", seams::seam_id::ue_lifecycle, true},
    {ran_events_stream::rrc_procedure, "rrc.procedure", seams::seam_id::rrc_procedure, true},
    {ran_events_stream::ngap_procedure, "ngap.procedure", seams::seam_id::ngap_procedure, false},
    {ran_events_stream::e1ap_bearer, "e1ap.bearer", seams::seam_id::e1ap_bearer, false},
    {ran_events_stream::msg_copy, "msg.copy", seams::seam_id::msg_copy, true},
    {ran_events_stream::pdcp_dl, "pdcp.dl", seams::seam_id::pdcp_dl, false},
    {ran_events_stream::pdcp_ul, "pdcp.ul", seams::seam_id::pdcp_ul, false},
    {ran_events_stream::rlc_dl, "rlc.dl", seams::seam_id::rlc_dl, false},
    {ran_events_stream::rlc_ul, "rlc.ul", seams::seam_id::rlc_ul, false},
    {ran_events_stream::pdcp_event, "pdcp.event", seams::seam_id::pdcp_event, false},
    {ran_events_stream::rlc_event, "rlc.event", seams::seam_id::rlc_event, false},
    {ran_events_stream::bearer_identity, "bearer.identity", seams::seam_id::bearer_identity, false},
    {ran_events_stream::slot_clock, "slot.clock", seams::seam_id::slot_clock, false},
    {ran_events_stream::slot_control_applied, "slot.control_applied", seams::seam_id::slot_control_applied, false},
};

// ---------------------------------------------------------------------------
// Field mappers. One description of a record serves both directions: the encoder copies the plain-data record into
// the generated structure and the decoder copies it back.
// ---------------------------------------------------------------------------

struct to_asn {
  template <typename A, typename P>
  void num(A& a, P& p)
  {
    a = static_cast<A>(p);
  }
  template <typename A, typename P>
  void opt(A*& a, P& p, bool present)
  {
    if (present) {
      a  = make_asn<A>();
      *a = static_cast<A>(p);
    }
  }
  template <typename P>
  void opt_real(double*& a, P& p, bool present)
  {
    if (present && std::isfinite(p)) {
      a  = make_asn<double>();
      *a = static_cast<double>(p);
    }
  }
  template <typename P>
  void boolean(BOOLEAN_t& a, P& p)
  {
    a = p ? 1 : 0;
  }
  template <typename M>
  void flag(BOOLEAN_t& a, M& flags, unsigned bit)
  {
    a = (flags & bit) != 0 ? 1 : 0;
  }
  void u64(OCTET_STRING_t& a, uint64_t& p) { set_u64(a, p); }
  void opt_u64(OCTET_STRING_t*& a, uint64_t& p, bool present)
  {
    if (present) {
      a = make_asn<OCTET_STRING_t>();
      set_u64(*a, p);
    }
  }
  void plmn(OCTET_STRING_t& a, uint32_t& bcd)
  {
    // Octets of the PLMN Identity information element, from the BCD form that the RAN keeps.
    const uint16_t mcc      = bcd_helper::bcd_plmn_to_mcc(bcd);
    const uint16_t mnc      = bcd_helper::bcd_plmn_to_mnc(bcd);
    const uint8_t  bytes[3] = {static_cast<uint8_t>(((mcc & 0xf00U) >> 8U) + (mcc & 0xf0U)),
                               static_cast<uint8_t>((mcc & 0xfU) + ((mnc & 0xf00U) >> 4U)),
                               static_cast<uint8_t>(((mnc & 0xfU) << 4U) + ((mnc & 0xf0U) >> 4U))};
    set_octets(a, bytes, sizeof(bytes));
  }
  void opt_plmn(OCTET_STRING_t*& a, uint32_t& bcd, bool present)
  {
    if (present) {
      a = make_asn<OCTET_STRING_t>();
      plmn(*a, bcd);
    }
  }
  template <typename Sst>
  void snssai(RanEvents_SNSSAI_t*& a, Sst& sst, uint32_t& sd)
  {
    a                       = make_asn<RanEvents_SNSSAI_t>();
    const uint8_t sst_octet = static_cast<uint8_t>(sst);
    set_octets(a->sST, &sst_octet, 1);
    if (sd != seams::slice_allocation_record::no_sd) {
      const uint8_t sd_octets[3] = {
          static_cast<uint8_t>(sd >> 16U), static_cast<uint8_t>(sd >> 8U), static_cast<uint8_t>(sd)};
      a->sD = make_asn<OCTET_STRING_t>();
      set_octets(*a->sD, sd_octets, 3);
    }
  }
  /// Returns true: the caller describes the present fields of the plain-data record.
  static constexpr bool encoding = true;
};

struct from_asn {
  template <typename A, typename P>
  void num(A& a, P& p)
  {
    if constexpr (std::is_signed_v<P>) {
      if (static_cast<int64_t>(a) < static_cast<int64_t>(std::numeric_limits<P>::min()) ||
          static_cast<int64_t>(a) > static_cast<int64_t>(std::numeric_limits<P>::max())) {
        throw std::runtime_error("integer field out of range");
      }
    } else if (a < 0 || static_cast<uint64_t>(a) > static_cast<uint64_t>(std::numeric_limits<P>::max())) {
      throw std::runtime_error("integer field out of range");
    }
    p = static_cast<P>(a);
  }
  template <typename A, typename P>
  bool opt(A*& a, P& p, bool)
  {
    if (a == nullptr) {
      return false;
    }
    num(*a, p);
    return true;
  }
  template <typename P>
  bool opt_real(double*& a, P& p, bool)
  {
    if (a == nullptr) {
      return false;
    }
    if (!std::isfinite(*a)) {
      throw std::runtime_error("non-finite real value");
    }
    p = static_cast<P>(*a);
    return true;
  }
  template <typename P>
  void boolean(BOOLEAN_t& a, P& p)
  {
    p = static_cast<P>(a != 0 ? 1 : 0);
  }
  template <typename M>
  void flag(BOOLEAN_t& a, M& flags, unsigned bit)
  {
    if (a != 0) {
      flags = static_cast<M>(flags | bit);
    }
  }
  void u64(OCTET_STRING_t& a, uint64_t& p) { p = read_u64(a); }
  bool opt_u64(OCTET_STRING_t*& a, uint64_t& p, bool)
  {
    if (a == nullptr) {
      return false;
    }
    p = read_u64(*a);
    return true;
  }
  void plmn(OCTET_STRING_t& a, uint32_t& bcd)
  {
    if (a.size != 3 || a.buf == nullptr) {
      throw std::runtime_error("invalid PLMN identity");
    }
    const auto plmn_id = plmn_identity::from_bytes({a.buf[0], a.buf[1], a.buf[2]});
    if (!plmn_id.has_value()) {
      throw std::runtime_error("invalid PLMN identity");
    }
    bcd = plmn_id.value().to_bcd();
  }
  bool opt_plmn(OCTET_STRING_t*& a, uint32_t& bcd, bool)
  {
    if (a == nullptr) {
      return false;
    }
    plmn(*a, bcd);
    return true;
  }
  template <typename Sst>
  void snssai(RanEvents_SNSSAI_t*& a, Sst& sst, uint32_t& sd)
  {
    if (a == nullptr || a->sST.size != 1 || a->sST.buf == nullptr ||
        (a->sD != nullptr && (a->sD->size != 3 || a->sD->buf == nullptr))) {
      throw std::runtime_error("invalid S-NSSAI");
    }
    sst = a->sST.buf[0];
    sd  = a->sD == nullptr ? seams::slice_allocation_record::no_sd
                           : (static_cast<uint32_t>(a->sD->buf[0]) << 16U) |
                                (static_cast<uint32_t>(a->sD->buf[1]) << 8U) | a->sD->buf[2];
  }
  static constexpr bool encoding = false;
};

/// Sets or clears a bit of a mask according to the presence that a mapper reports while decoding.
template <typename M>
void mark(M& mask, unsigned bit, bool present)
{
  if (present) {
    mask = static_cast<M>(mask | bit);
  }
}

// The optional fields of a record are described twice: with the presence that the plain-data record states, used by
// the encoder, and with the bit that the decoder sets when it finds the field.
#define OPT(method, asn_field, pod_field, mask, bit)                                                                   \
  do {                                                                                                                 \
    if constexpr (Op::encoding) {                                                                                      \
      op.method(asn_field, pod_field, ((mask) & (bit)) != 0);                                                          \
    } else {                                                                                                           \
      mark(mask, bit, op.method(asn_field, pod_field, false));                                                         \
    }                                                                                                                  \
  } while (false)

#define OPT_UNLESS(asn_field, pod_field, none)                                                                         \
  do {                                                                                                                 \
    if constexpr (Op::encoding) {                                                                                      \
      op.opt(asn_field, pod_field, (pod_field) != (none));                                                             \
    } else if (!op.opt(asn_field, pod_field, false)) {                                                                 \
      pod_field = none;                                                                                                \
    }                                                                                                                  \
  } while (false)

template <typename Op>
void map(Op& op, RanEvents_UeIdentity_t& a, seams::ue_identity_record& r)
{
  using rec = seams::ue_identity_record;
  op.num(a.source, r.source);
  op.num(a.event, r.event);
  OPT(opt, a.duUeIndex, r.du_ue_index, r.valid, rec::valid_du_ue_index);
  OPT(opt_u64, a.cuCpUeIndex, r.cu_cp_ue_index, r.valid, rec::valid_cu_cp_ue_index);
  OPT(opt, a.cRnti, r.crnti, r.valid, rec::valid_crnti);
  OPT(opt, a.nrPci, r.pci, r.valid, rec::valid_pci);
  OPT(opt_plmn, a.plmnIdentity, r.plmn_bcd, r.valid, rec::valid_plmn);
  OPT(opt_u64, a.nrCellIdentity, r.nci, r.valid, rec::valid_nci);
  OPT(opt, a.tac, r.tac, r.valid, rec::valid_tac);
  OPT(opt_u64, a.gnbDuId, r.gnb_du_id, r.valid, rec::valid_gnb_du_id);
  OPT(opt, a.gnbDuUeF1apId, r.gnb_du_ue_f1ap_id, r.valid, rec::valid_gnb_du_ue_f1ap_id);
  OPT(opt, a.pCellIndex, r.pcell_index, r.valid, rec::valid_pcell_index);
  OPT(opt, a.cuCpDuIndex, r.cu_cp_du_index, r.valid, rec::valid_cu_cp_du_index);
}

template <typename Op>
void map(Op& op, RanEvents_FapiDlTtiPdu_t& a, seams::fapi_dl_tti_record& r)
{
  op.num(a.pduType, r.pdu_type);
  op.num(a.pduIndex, r.pdu_index);
  op.num(a.rnti, r.rnti);
  op.num(a.bwpStart, r.bwp_start);
  op.num(a.bwpSize, r.bwp_size);
  op.num(a.rbStart, r.rb_start);
  op.num(a.rbSize, r.nof_rbs);
  op.flag(a.rbBitmap, r.flags, seams::fapi_dl_tti_record::flag_non_contiguous);
  op.num(a.startSymbolIndex, r.symbol_start);
  op.num(a.nrOfSymbols, r.nof_symbols);
  op.num(a.nrOfLayers, r.nof_layers);
  op.num(a.nrOfCodewords, r.nof_codewords);
  op.num(a.mcsIndex, r.mcs);
  op.num(a.mcsTable, r.mcs_table);
  op.num(a.qamModOrder, r.modulation_bits);
  op.num(a.rvIndex, r.rv);
  op.num(a.tbSize, r.tbs_bytes);
  OPT_UNLESS(a.pmIdx, r.precoding_matrix_index, seams::fapi_record_none);
  op.num(a.prgSize, r.prg_size);
  op.num(a.cceIndex, r.cce_index);
  op.num(a.aggregationLevel, r.aggregation_level);
  op.num(a.payloadSizeBits, r.dci_payload_bits);
}

template <typename Op>
void map(Op& op, RanEvents_FapiUlTtiPdu_t& a, seams::fapi_ul_tti_record& r)
{
  using rec = seams::fapi_ul_tti_record;
  op.num(a.pduType, r.pdu_type);
  op.num(a.pduIndex, r.pdu_index);
  op.num(a.rnti, r.rnti);
  op.num(a.handle, r.handle);
  op.num(a.bwpStart, r.bwp_start);
  op.num(a.bwpSize, r.bwp_size);
  op.num(a.rbStart, r.rb_start);
  op.num(a.rbSize, r.nof_rbs);
  op.num(a.startSymbolIndex, r.symbol_start);
  op.num(a.nrOfSymbols, r.nof_symbols);
  op.num(a.nrOfLayers, r.nof_layers);
  op.num(a.mcsIndex, r.mcs);
  op.num(a.mcsTable, r.mcs_table);
  op.num(a.qamModOrder, r.modulation_bits);
  op.num(a.rvIndex, r.rv);
  op.num(a.harqProcessId, r.harq_id);
  op.flag(a.newData, r.flags, rec::flag_new_data);
  op.flag(a.puschData, r.flags, rec::flag_has_pusch_data);
  op.flag(a.puschUci, r.flags, rec::flag_has_pusch_uci);
  op.num(a.tbSize, r.tbs_bytes);
  op.num(a.formatType, r.format);
  op.flag(a.srFlag, r.flags, rec::flag_sr);
  op.num(a.bitLenHarq, r.harq_ack_bits);
  op.num(a.csiPart1BitLength, r.csi_part1_bits);
  op.num(a.numPrachOcas, r.prach_nof_occasions);
  op.num(a.indexFdRa, r.prach_fd_index);
  op.num(a.prachStartPreamble, r.prach_preamble_start);
  op.num(a.numPreambleIndices, r.prach_nof_preambles);
  const bool is_srs = r.pdu_type == rec::pdu_srs;
  op.opt(a.srsRepetitions, r.srs_nof_repetitions, is_srs);
  op.opt(a.srsResourceType, r.srs_resource_type, is_srs);
  op.opt(a.srsPeriodicitySlots, r.srs_periodicity_slots, is_srs);
  op.opt(a.srsSlotOffset, r.srs_slot_offset, is_srs);
}

template <typename Op>
void map(Op& op, RanEvents_FapiUlDciPdu_t& a, seams::fapi_ul_dci_record& r)
{
  op.num(a.pduIndex, r.pdu_index);
  op.num(a.rnti, r.rnti);
  op.num(a.bwpStart, r.bwp_start);
  op.num(a.bwpSize, r.bwp_size);
  op.num(a.startSymbolIndex, r.symbol_start);
  op.num(a.nrOfSymbols, r.nof_symbols);
  op.num(a.cceIndex, r.cce_index);
  op.num(a.aggregationLevel, r.aggregation_level);
  op.num(a.payloadSizeBits, r.dci_payload_bits);
  OPT_UNLESS(a.pmIdx, r.precoding_matrix_index, seams::fapi_record_none);
}

template <typename Op>
void map(Op& op, RanEvents_FapiTxDataPdu_t& a, seams::fapi_tx_data_record& r)
{
  op.num(a.pduIndex, r.pdu_index);
  op.num(a.cwIndex, r.cw_index);
  op.num(a.tbSize, r.tb_bytes);
}

template <typename Op>
void map(Op& op, RanEvents_FapiCrc_t& a, seams::fapi_crc_record& r)
{
  op.num(a.handle, r.handle);
  op.num(a.rnti, r.rnti);
  op.num(a.harqId, r.harq_id);
  op.boolean(a.tbCrcStatus, r.crc_ok);
  OPT_UNLESS(a.rapId, r.rapid, uint8_t{0xff});
  OPT(opt_real, a.ulSinrMetric, r.sinr_db, r.valid, seams::fapi_valid_sinr);
  OPT(opt, a.timingAdvanceOffsetNs, r.ta_offset_ns, r.valid, seams::fapi_valid_ta);
  OPT(opt_real, a.rssi, r.rssi_dbfs, r.valid, seams::fapi_valid_rssi);
  OPT(opt_real, a.rsrp, r.rsrp_dbfs, r.valid, seams::fapi_valid_rsrp);
}

/// Maps one UCI payload of a record of seam \c fapi.uci.
template <typename Op>
void map_uci_payload(Op&                      op,
                     RanEvents_UciPayload_t*& a,
                     uint8_t&                 flags,
                     unsigned                 present_bit,
                     unsigned                 truncated_bit,
                     uint8_t&                 status,
                     uint16_t&                nof_bits,
                     uint8_t*                 bytes,
                     std::size_t              capacity)
{
  if constexpr (Op::encoding) {
    if ((flags & present_bit) == 0) {
      return;
    }
    a = make_asn<RanEvents_UciPayload_t>();
    op.num(a->status, status);
    op.num(a->bitLen, nof_bits);
    set_octets(a->payload, bytes, std::min<std::size_t>(capacity, (nof_bits + 7U) / 8U));
    op.flag(a->truncated, flags, truncated_bit);
  } else {
    if (a == nullptr) {
      return;
    }
    flags = static_cast<uint8_t>(flags | present_bit);
    op.num(a->status, status);
    op.num(a->bitLen, nof_bits);
    if (a->payload.size > capacity || (a->payload.size != 0 && a->payload.buf == nullptr)) {
      throw std::runtime_error("UCI payload exceeds its bound");
    }
    if (a->payload.size != 0) {
      std::memcpy(bytes, a->payload.buf, a->payload.size);
    }
    op.flag(a->truncated, flags, truncated_bit);
  }
}

template <typename Op>
void map(Op& op, RanEvents_FapiUci_t& a, seams::fapi_uci_record& r)
{
  using rec = seams::fapi_uci_record;
  op.num(a.handle, r.handle);
  op.num(a.rnti, r.rnti);
  op.num(a.pduType, r.pdu_type);
  op.num(a.pucchFormat, r.pucch_format);
  OPT(opt_real, a.ulSinrMetric, r.sinr_db, r.valid, seams::fapi_valid_sinr);
  OPT(opt, a.timingAdvanceOffsetNs, r.ta_offset_ns, r.valid, seams::fapi_valid_ta);
  OPT(opt_real, a.rssi, r.rssi_dbfs, r.valid, seams::fapi_valid_rssi);
  OPT(opt_real, a.rsrp, r.rsrp_dbfs, r.valid, seams::fapi_valid_rsrp);
  if constexpr (Op::encoding) {
    if ((r.flags & rec::flag_sr_present) != 0) {
      a.srIndication  = make_asn<BOOLEAN_t>();
      *a.srIndication = (r.flags & rec::flag_sr_detected) != 0 ? 1 : 0;
    }
  } else if (a.srIndication != nullptr) {
    r.flags = static_cast<uint8_t>(r.flags | rec::flag_sr_present | (*a.srIndication != 0 ? rec::flag_sr_detected : 0));
  }
  op.num(a.srBitLen, r.sr_nof_bits);
  op.num(a.srPayload, r.sr_bits);
  // PUCCH formats 0 and 1 hold one octet per HARQ-ACK bit.
  uint16_t harq_octets = r.harq_nof_bits;
  if constexpr (Op::encoding) {
    if (r.pdu_type == rec::pdu_pucch_f0_f1) {
      a.harq = nullptr;
      if ((r.flags & rec::flag_harq_present) != 0) {
        a.harq = make_asn<RanEvents_UciPayload_t>();
        op.num(a.harq->status, r.harq_status);
        op.num(a.harq->bitLen, r.harq_nof_bits);
        set_octets(a.harq->payload, r.harq, std::min<std::size_t>(seams::fapi_uci_max_harq_bytes, harq_octets));
        op.flag(a.harq->truncated, r.flags, rec::flag_harq_truncated);
      }
    } else {
      map_uci_payload(op,
                      a.harq,
                      r.flags,
                      rec::flag_harq_present,
                      rec::flag_harq_truncated,
                      r.harq_status,
                      r.harq_nof_bits,
                      r.harq,
                      seams::fapi_uci_max_harq_bytes);
    }
  } else {
    map_uci_payload(op,
                    a.harq,
                    r.flags,
                    rec::flag_harq_present,
                    rec::flag_harq_truncated,
                    r.harq_status,
                    r.harq_nof_bits,
                    r.harq,
                    seams::fapi_uci_max_harq_bytes);
  }
  map_uci_payload(op,
                  a.csiPart1,
                  r.flags,
                  rec::flag_csi1_present,
                  rec::flag_csi1_truncated,
                  r.csi1_status,
                  r.csi1_nof_bits,
                  r.csi1,
                  seams::fapi_uci_max_csi_part1_bytes);
  map_uci_payload(op,
                  a.csiPart2,
                  r.flags,
                  rec::flag_csi2_present,
                  rec::flag_csi2_truncated,
                  r.csi2_status,
                  r.csi2_nof_bits,
                  r.csi2,
                  seams::fapi_uci_max_csi_part2_bytes);
}

template <typename Op>
void map(Op& op, RanEvents_FapiSrs_t& a, seams::fapi_srs_record& r)
{
  using rec = seams::fapi_srs_record;
  op.num(a.handle, r.handle);
  op.num(a.rnti, r.rnti);
  OPT(opt, a.timingAdvanceOffsetNs, r.ta_offset_ns, r.valid, seams::fapi_valid_ta);
  op.flag(a.channelMatrix, r.flags, rec::flag_has_matrix);
  op.num(a.numGnbAntennaElements, r.nof_rx_ports);
  op.num(a.numUeSrsPorts, r.nof_tx_ports);
  OPT(opt_real, a.positioningRsrp, r.rsrp_dbfs, r.flags, rec::flag_has_positioning);
}

template <typename Op>
void map(Op& op, RanEvents_FapiRachPreamble_t& a, seams::fapi_rach_record& r)
{
  op.num(a.handle, r.handle);
  op.num(a.symbolIndex, r.symbol_index);
  op.num(a.slotIndex, r.slot_index);
  op.num(a.raIndex, r.ra_index);
  op.num(a.preambleIndex, r.preamble_index);
  OPT(opt, a.timingAdvanceOffsetNs, r.ta_offset_ns, r.valid, seams::fapi_valid_ta);
  OPT(opt_real, a.preamblePwr, r.power_dbfs, r.valid, seams::fapi_valid_rssi);
  OPT(opt_real, a.preambleSnr, r.snr_db, r.valid, seams::fapi_valid_sinr);
  OPT(opt_real, a.avgRssi, r.avg_rssi_dbfs, r.valid, seams::fapi_valid_rsrp);
}

template <typename Op>
void map(Op& op, RanEvents_FapiRxData_t& a, seams::fapi_rx_data_record& r)
{
  op.num(a.handle, r.handle);
  op.num(a.rnti, r.rnti);
  op.num(a.harqId, r.harq_id);
  OPT_UNLESS(a.rapId, r.rapid, uint8_t{0xff});
  op.num(a.pduLength, r.tb_bytes);
}

template <typename Op>
void map(Op& op, RanEvents_SliceAllocation_t& a, seams::slice_allocation_record& r)
{
  op.plmn(a.plmnIdentity, r.plmn_bcd);
  op.snssai(a.sNSSAI, r.sst, r.sd);
  op.num(a.sliceId, r.slice_id);
  op.num(a.priority, r.priority);
  op.num(a.nofSlices, r.nof_slices);
  op.num(a.dedicatedRbs, r.ded_rbs);
  op.num(a.minRbs, r.min_rbs);
  op.num(a.maxRbs, r.max_rbs);
  op.num(a.pdschRbs, r.pdsch_rbs);
  op.num(a.puschRbs, r.pusch_rbs);
  op.num(a.cellNofRbs, r.cell_nof_rbs);
}

template <typename Op>
void map(Op& op, RanEvents_SchedInput_t& a, seams::sched_input_record& r)
{
  using rec = seams::sched_input_record;
  // Fields that each kind of indication carries.
  constexpr unsigned f_bsr = 1U << 0U, f_phr = 1U << 1U, f_lcid = 1U << 2U, f_bytes = 1U << 3U, f_ta = 1U << 4U;
  unsigned           fields = 0;
  if constexpr (Op::encoding) {
    switch (r.kind) {
      case rec::kind_ul_bsr:
        fields = f_bsr;
        break;
      case rec::kind_ul_phr:
        fields = f_phr;
        break;
      case rec::kind_dl_mac_ce:
        fields = f_lcid;
        break;
      case rec::kind_dl_buffer_state:
        fields = f_lcid | f_bytes;
        break;
      case rec::kind_ul_ta_report:
        fields = f_ta;
        break;
      default:
        break;
    }
    for (unsigned lcg = 0; lcg != rec::nof_lcgs; ++lcg) {
      if ((r.lcg_bitmap & (1U << lcg)) != 0) {
        auto& entry      = append_asn<RanEvents_LcgBufferSize_t>(a.lcgBufferSizes);
        entry.lcgId      = lcg;
        entry.bufferSize = r.lcg_buffer_bytes[lcg];
      }
    }
  } else {
    if (a.lcgBufferSizes.list.count > static_cast<int>(rec::nof_lcgs)) {
      throw std::runtime_error("too many LCG buffer sizes");
    }
    for (int i = 0; i != a.lcgBufferSizes.list.count; ++i) {
      const auto& entry = *a.lcgBufferSizes.list.array[i];
      if (entry.lcgId < 0 || entry.lcgId >= static_cast<long>(rec::nof_lcgs)) {
        throw std::runtime_error("invalid LCG identifier");
      }
      r.lcg_bitmap = static_cast<uint8_t>(r.lcg_bitmap | (1U << static_cast<unsigned>(entry.lcgId)));
      op.num(a.lcgBufferSizes.list.array[i]->bufferSize, r.lcg_buffer_bytes[entry.lcgId]);
    }
  }
  op.num(a.kind, r.kind);
  op.num(a.duUeIndex, r.du_ue_index);
  OPT_UNLESS(a.rnti, r.rnti, rec::no_rnti);
  OPT(opt, a.bsrFormat, r.bsr_format, fields, f_bsr);
  OPT(opt, a.phType, r.ph_type, fields, f_phr);
  OPT(opt, a.servCellIndex, r.serv_cell_index, fields, f_phr);
  OPT(opt, a.phEntries, r.nof_ph_entries, fields, f_phr);
  op.flag(a.phTruncated, r.flags, rec::flag_ph_truncated);
  OPT(opt, a.phMin, r.ph_db_min, fields, f_phr);
  OPT(opt, a.phMax, r.ph_db_max, fields, f_phr);
  OPT(opt, a.pCmaxMin, r.p_cmax_dbm_min, r.flags, rec::flag_p_cmax_valid);
  OPT(opt, a.pCmaxMax, r.p_cmax_dbm_max, r.flags, rec::flag_p_cmax_valid);
  OPT(opt, a.lcid, r.lcid, fields, f_lcid);
  OPT(opt, a.dlBufferBytes, r.dl_buffer_bytes, fields, f_bytes);
  OPT(opt, a.ulTaUs, r.ul_ta_us, fields, f_ta);
}

template <typename Op>
void map(Op& op, RanEvents_SchedHarq_t& a, seams::sched_harq_record& r)
{
  using rec = seams::sched_harq_record;
  op.num(a.direction, r.direction);
  op.num(a.event, r.event);
  op.num(a.duUeIndex, r.du_ue_index);
  op.num(a.rnti, r.rnti);
  op.num(a.harqProcessId, r.harq_process_id);
  op.boolean(a.newDataIndicator, r.ndi);
  OPT_UNLESS(a.rvIndex, r.rv, rec::no_rv);
  op.num(a.mcsIndex, r.mcs);
  op.num(a.mcsTable, r.mcs_table);
  op.num(a.nrOfLayers, r.nof_layers);
  op.num(a.tbSize, r.tbs_bytes);
  op.num(a.nofRetxs, r.nof_retxs);
  op.num(a.maxNofRetxs, r.max_nof_harq_retxs);
  OPT_UNLESS(a.harqFeedback, r.feedback, rec::feedback_none);
  op.flag(a.tbDiscarded, r.flags, rec::flag_tb_discarded);
}

template <typename Op>
void map(Op& op, RanEvents_UeLifecycle_t& a, seams::ue_lifecycle_record& r)
{
  using rec = seams::ue_lifecycle_record;
  op.num(a.event, r.event);
  op.num(a.duUeIndex, r.du_ue_index);
  OPT_UNLESS(a.cRnti, r.crnti, rec::no_rnti);
  op.num(a.pCellIndex, r.pcell_index);
  op.flag(a.startsInFallback, r.flags, rec::flag_starts_in_fallback);
  op.flag(a.cfra, r.flags, rec::flag_cfra);
}

template <typename Op>
void map(Op& op, RanEvents_RrcProcedure_t& a, seams::rrc_procedure_record& r)
{
  using rec = seams::rrc_procedure_record;
  // The duration belongs to the completion of a procedure, as the outcome does.
  unsigned completed = Op::encoding && r.event == rec::event_completed ? 1U : 0U;
  op.num(a.procedure, r.procedure);
  op.num(a.event, r.event);
  op.u64(a.cuCpUeIndex, r.cu_cp_ue_index);
  op.num(a.cRnti, r.crnti);
  op.num(a.nrPci, r.pci);
  OPT_UNLESS(a.outcome, r.outcome, rec::outcome_none);
  OPT(opt, a.durationUs, r.duration_us, completed, 1U);
}

template <typename Op>
void map(Op& op, RanEvents_NgapProcedure_t& a, seams::ngap_procedure_record& r)
{
  using rec = seams::ngap_procedure_record;
  // The duration belongs to the completion of a procedure, as the outcome does.
  unsigned completed = Op::encoding && r.event == rec::event_completed ? 1U : 0U;
  op.num(a.procedure, r.procedure);
  op.num(a.event, r.event);
  op.u64(a.cuCpUeIndex, r.cu_cp_ue_index);
  op.u64(a.amfUeNgapId, r.amf_ue_ngap_id);
  op.num(a.ranUeNgapId, r.ran_ue_ngap_id);
  OPT_UNLESS(a.outcome, r.outcome, rec::outcome_none);
  OPT(opt, a.durationUs, r.duration_us, completed, 1U);
}

template <typename Op>
void map(Op& op, RanEvents_E1apBearer_t& a, seams::e1ap_bearer_record& r)
{
  using rec = seams::e1ap_bearer_record;
  // The duration belongs to the completion of a procedure, as the outcome does.
  unsigned completed = Op::encoding && r.event == rec::event_completed ? 1U : 0U;
  op.num(a.procedure, r.procedure);
  op.num(a.event, r.event);
  op.u64(a.cuCpUeIndex, r.cu_cp_ue_index);
  op.num(a.gnbCuCpUeE1apId, r.gnb_cu_cp_ue_e1ap_id);
  OPT(opt, a.gnbCuUpUeE1apId, r.gnb_cu_up_ue_e1ap_id, r.flags, rec::flag_cu_up_ue_e1ap_id_valid);
  OPT_UNLESS(a.outcome, r.outcome, rec::outcome_none);
  OPT(opt, a.durationUs, r.duration_us, completed, 1U);
}

/// Maps the delay histogram of a PDCP or RLC summary record.
template <typename Op, typename List>
void map_delay_histogram(Op& op, List& a, uint32_t (&hist)[seams::nof_l2_delay_buckets])
{
  if constexpr (Op::encoding) {
    for (unsigned i = 0; i != seams::nof_l2_delay_buckets; ++i) {
      append_asn<RanEvents_U32_t>(a) = hist[i];
    }
  } else {
    if (a.list.count != static_cast<int>(seams::nof_l2_delay_buckets)) {
      throw std::runtime_error("invalid delay histogram");
    }
    for (unsigned i = 0; i != seams::nof_l2_delay_buckets; ++i) {
      op.num(*a.list.array[i], hist[i]);
    }
  }
}

template <typename Op>
void map(Op& op, RanEvents_PdcpDl_t& a, seams::pdcp_dl_record& r)
{
  using rec = seams::pdcp_dl_record;
  op.num(a.ueIndex, r.ue_index);
  op.num(a.rbType, r.rb_type);
  op.num(a.rbId, r.rb_id);
  op.num(a.rlcMode, r.mode);
  op.num(a.windowUs, r.window_us);
  OPT_UNLESS(a.discardTimerMs, r.discard_timer_ms, rec::no_discard_timer);
  op.flag(a.reestablished, r.flags, rec::flag_reestablished);
  op.flag(a.stopped, r.flags, rec::flag_stopped);
  op.num(a.nofSdus, r.nof_sdus);
  op.u64(a.sduBytes, r.sdu_bytes);
  op.num(a.nofDroppedSdus, r.nof_dropped_sdus);
  op.num(a.nofPdus, r.nof_pdus);
  op.num(a.nofRetxPdus, r.nof_retx_pdus);
  op.u64(a.pduBytes, r.pdu_bytes);
  op.num(a.nofControlPdus, r.nof_control_pdus);
  op.num(a.nofDiscardedSdus, r.nof_discarded_sdus);
  op.u64(a.discardedBytes, r.discarded_bytes);
  op.num(a.delayMaxUs, r.delay_max_us);
  op.u64(a.delaySumNs, r.delay_sum_ns);
  map_delay_histogram(op, a.delayHistogram, r.delay_hist);
  op.num(a.bufferSdus, r.buffer_sdus);
  op.num(a.bufferBytes, r.buffer_bytes);
  OPT(opt_u64, a.holArrivalNs, r.hol_toa_ns, r.flags, rec::flag_hol_valid);
}

template <typename Op>
void map(Op& op, RanEvents_PdcpUl_t& a, seams::pdcp_ul_record& r)
{
  using rec = seams::pdcp_ul_record;
  op.num(a.ueIndex, r.ue_index);
  op.num(a.rbType, r.rb_type);
  op.num(a.rbId, r.rb_id);
  op.num(a.rlcMode, r.mode);
  op.num(a.windowUs, r.window_us);
  op.flag(a.reestablished, r.flags, rec::flag_reestablished);
  op.flag(a.stopped, r.flags, rec::flag_stopped);
  op.num(a.nofPdus, r.nof_pdus);
  op.num(a.nofControlPdus, r.nof_control_pdus);
  op.u64(a.pduBytes, r.pdu_bytes);
  op.num(a.nofSdus, r.nof_sdus);
  op.u64(a.sduBytes, r.sdu_bytes);
  op.num(a.nofDroppedPdus, r.nof_dropped_pdus);
  op.num(a.nofIntegrityFailures, r.nof_integrity_failures);
  op.num(a.nofLostPdus, r.nof_lost_pdus);
  op.num(a.nofReorderingTimeouts, r.nof_reordering_timeouts);
  op.num(a.delayMaxUs, r.delay_max_us);
  op.u64(a.delaySumNs, r.delay_sum_ns);
  map_delay_histogram(op, a.delayHistogram, r.delay_hist);
}

template <typename Op>
void map(Op& op, RanEvents_RlcDl_t& a, seams::rlc_dl_record& r)
{
  using rec = seams::rlc_dl_record;
  op.num(a.duUeIndex, r.du_ue_index);
  op.num(a.rbType, r.rb_type);
  op.num(a.rbId, r.rb_id);
  op.num(a.rlcMode, r.mode);
  op.num(a.part, r.part);
  op.num(a.windowUs, r.window_us);
  op.flag(a.stopped, r.flags, rec::flag_stopped);
  op.num(a.nofSdus, r.nof_sdus);
  op.num(a.nofDroppedSdus, r.nof_dropped_sdus);
  op.u64(a.sduBytes, r.sdu_bytes);
  op.num(a.nofDiscardedSdus, r.nof_discarded_sdus);
  op.num(a.nofDiscardFailures, r.nof_discard_failures);
  op.num(a.nofPdus, r.nof_pdus);
  op.num(a.nofRetxPdus, r.nof_retx_pdus);
  op.u64(a.pduBytes, r.pdu_bytes);
  op.u64(a.retxBytes, r.retx_bytes);
  op.num(a.nofStatusTx, r.nof_status_tx);
  op.num(a.nofStatusRx, r.nof_status_rx);
  op.num(a.nofSdusSent, r.nof_sdus_sent);
  op.num(a.nofMaxRetx, r.nof_max_retx);
  op.num(a.delayMaxUs, r.delay_max_us);
  op.u64(a.delaySumNs, r.delay_sum_ns);
  map_delay_histogram(op, a.delayHistogram, r.delay_hist);
}

template <typename Op>
void map(Op& op, RanEvents_RlcUl_t& a, seams::rlc_ul_record& r)
{
  using rec = seams::rlc_ul_record;
  op.num(a.duUeIndex, r.du_ue_index);
  op.num(a.rbType, r.rb_type);
  op.num(a.rbId, r.rb_id);
  op.num(a.rlcMode, r.mode);
  op.num(a.windowUs, r.window_us);
  op.flag(a.stopped, r.flags, rec::flag_stopped);
  op.num(a.nofPdus, r.nof_pdus);
  op.num(a.nofControlPdus, r.nof_control_pdus);
  op.u64(a.pduBytes, r.pdu_bytes);
  op.num(a.nofSdus, r.nof_sdus);
  op.u64(a.sduBytes, r.sdu_bytes);
  op.num(a.nofLostPdus, r.nof_lost_pdus);
  op.num(a.nofMalformedPdus, r.nof_malformed_pdus);
  op.num(a.delayMaxUs, r.delay_max_us);
  op.u64(a.delaySumNs, r.delay_sum_ns);
  map_delay_histogram(op, a.delayHistogram, r.delay_hist);
}

template <typename Op>
void map(Op& op, RanEvents_PdcpEvent_t& a, seams::pdcp_event_record& r)
{
  op.num(a.ueIndex, r.ue_index);
  op.num(a.rbType, r.rb_type);
  op.num(a.rbId, r.rb_id);
  op.num(a.direction, r.direction);
  op.num(a.event, r.event);
  op.num(a.count, r.count);
  op.num(a.bytes, r.bytes);
  op.num(a.delayUs, r.delay_us);
  op.num(a.value, r.value);
}

template <typename Op>
void map(Op& op, RanEvents_RlcEvent_t& a, seams::rlc_event_record& r)
{
  using rec = seams::rlc_event_record;
  op.num(a.duUeIndex, r.du_ue_index);
  op.num(a.rbType, r.rb_type);
  op.num(a.rbId, r.rb_id);
  op.num(a.rlcMode, r.mode);
  op.num(a.direction, r.direction);
  op.num(a.event, r.event);
  op.flag(a.firstSegment, r.flags, rec::flag_first_segment);
  op.flag(a.lastSegment, r.flags, rec::flag_last_segment);
  op.num(a.sn, r.sn);
  op.num(a.bytes, r.bytes);
  op.num(a.delayUs, r.delay_us);
  op.num(a.value, r.value);
}

template <typename Op>
void map(Op& op, RanEvents_BearerIdentity_t& a, seams::bearer_identity_record& r)
{
  using rec = seams::bearer_identity_record;
  op.num(a.source, r.source);
  op.num(a.event, r.event);
  op.num(a.ueIndex, r.ue_index);
  op.num(a.drbId, r.drb_id);
  OPT_UNLESS(a.lcid, r.lcid, rec::no_lcid);
  op.num(a.f1uUlTeid, r.f1u_ul_teid);
  OPT_UNLESS(a.f1uDlTeid, r.f1u_dl_teid, rec::no_teid);
  op.num(a.fiveQi, r.five_qi);
  op.snssai(a.sNSSAI, r.sst, r.sd);
}

template <typename Op>
void map(Op& op, RanEvents_SlotClock_t& a, seams::slot_clock_record& r)
{
  op.u64(a.slotCount, r.slot_count);
  op.num(a.hyperFrame, r.hyper_sfn);
  op.u64(a.utc, r.realtime_ns);
  // TAI is stated only for a synchronised clock with a known offset; its presence is the second flag.
  if constexpr (Op::encoding) {
    op.opt_u64(a.tai, r.tai_ns, r.tai_ns != 0);
  } else if (op.opt_u64(a.tai, r.tai_ns, false)) {
    r.sync_flags = static_cast<uint8_t>(r.sync_flags | 2U);
  } else {
    r.tai_ns = 0;
  }
  op.flag(a.synchronised, r.sync_flags, 1U);
  OPT_UNLESS(a.maxErrorUs, r.max_error_us, 0U);
  op.num(a.timingSource, r.timing_source);
}

template <typename Op>
void map(Op& op, RanEvents_SlotControlApplied_t& a, seams::slot_control_applied_record& r)
{
  op.u64(a.requestId, r.request_id);
  op.num(a.result, r.result);
  op.num(a.kind, r.kind);
  op.u64(a.slotCount, r.slot_count);
  op.u64(a.targetSlotCount, r.target_slot_count);
  op.num(a.hyperFrame, r.hyper_sfn);
  OPT_UNLESS(a.client, r.client, 0xffU);
}

template <typename Op>
void map(Op& op, RanEvents_MsgCopy_t& a, ran_events_msg_copy& m)
{
  using rec = seams::msg_copy_record;
  auto& r   = m.fixed;
  op.num(a.interface, r.interface);
  op.num(a.direction, r.direction);
  op.num(a.messageType, r.message_type);
  op.num(a.procedureCode, r.procedure_code);
  op.num(a.messageBytes, r.message_bytes);
  op.flag(a.truncated, r.flags, rec::flag_truncated);
  OPT(opt_u64, a.cuCpUeIndex, r.cu_cp_ue_index, r.valid, rec::valid_cu_cp_ue_index);
  OPT(opt, a.cRnti, r.crnti, r.valid, rec::valid_crnti);
  OPT(opt, a.gnbCuUeF1apId, r.gnb_cu_ue_f1ap_id, r.valid, rec::valid_gnb_cu_ue_f1ap_id);
  OPT(opt, a.gnbDuUeF1apId, r.gnb_du_ue_f1ap_id, r.valid, rec::valid_gnb_du_ue_f1ap_id);
  OPT(opt_u64, a.amfUeNgapId, r.amf_ue_ngap_id, r.valid, rec::valid_amf_ue_ngap_id);
  OPT(opt, a.ranUeNgapId, r.ran_ue_ngap_id, r.valid, rec::valid_ran_ue_ngap_id);
  OPT(opt, a.gnbCuCpUeE1apId, r.gnb_cu_cp_ue_e1ap_id, r.valid, rec::valid_gnb_cu_cp_ue_e1ap_id);
  OPT(opt, a.gnbCuUpUeE1apId, r.gnb_cu_up_ue_e1ap_id, r.valid, rec::valid_gnb_cu_up_ue_e1ap_id);
  OPT(opt, a.srb, r.srb, r.valid, rec::valid_srb);
  if constexpr (Op::encoding) {
    set_octets(a.message, m.octets);
  } else {
    m.octets = read_bytes(a.message, rec::max_message_bytes);
  }
}

template <typename Op>
void map(Op& op, RanEvents_SeamStats_t& a, ran_events_seam_stats& s)
{
  auto& r = s.counters;
  if constexpr (Op::encoding) {
    set_octets(a.name, s.name);
    for (unsigned i = 0; i != seams::nof_copy_time_buckets; ++i) {
      append_asn<RanEvents_U32_t>(a.copyHistogram) = r.copy_hist[i];
    }
  } else {
    s.name = read_string(a.name, 64);
    if (a.copyHistogram.list.count != static_cast<int>(seams::nof_copy_time_buckets)) {
      throw std::runtime_error("invalid copy-time histogram");
    }
    for (unsigned i = 0; i != seams::nof_copy_time_buckets; ++i) {
      op.num(*a.copyHistogram.list.array[i], r.copy_hist[i]);
    }
    if (const auto* descriptor = seams::seam_registry::find(s.name)) {
      r.seam = static_cast<uint16_t>(descriptor->id);
    }
  }
  op.num(a.nofSubscribers, r.nof_subscribers);
  op.u64(a.hits, r.hits);
  op.u64(a.filtered, r.filtered);
  op.u64(a.emitted, r.emitted);
  op.u64(a.dropped, r.dropped);
  op.u64(a.copySamples, r.copy_samples);
  op.u64(a.copySumNs, r.copy_sum_ns);
  op.num(a.copyMaxNs, r.copy_max_ns);
}

template <typename Op>
void map(Op& op, RanEvents_SnapshotSlice_t& a, slot_snapshot_slice& r)
{
  op.plmn(a.plmnIdentity, r.plmn_bcd);
  op.snssai(a.sNSSAI, r.sst, r.sd);
  op.num(a.sliceId, r.slice_id);
  op.num(a.priority, r.priority);
  op.num(a.dedicatedRbs, r.ded_rbs);
  op.num(a.minRbs, r.min_rbs);
  op.num(a.maxRbs, r.max_rbs);
  op.num(a.pdschRbs, r.pdsch_rbs);
  op.num(a.puschRbs, r.pusch_rbs);
}

template <typename Op>
void map(Op& op, RanEvents_SnapshotGrant_t& a, slot_snapshot_grant& r)
{
  op.num(a.rnti, r.rnti);
  op.num(a.ueIndex, r.ue_index);
  op.num(a.rbStart, r.rb_start);
  op.num(a.rbSize, r.nof_rbs);
  op.flag(a.rbBitmap, r.flags, slot_snapshot_grant::flag_non_contiguous);
  op.num(a.startSymbolIndex, r.symbol_start);
  op.num(a.nrOfSymbols, r.nof_symbols);
  op.num(a.mcsIndex, r.mcs);
  op.num(a.mcsTable, r.mcs_table);
  op.num(a.nrOfLayers, r.nof_layers);
  op.num(a.harqProcessId, r.harq_id);
  op.num(a.rvIndex, r.rv);
  op.flag(a.newData, r.flags, slot_snapshot_grant::flag_new_data);
  op.num(a.nofRetxs, r.nof_retxs);
  op.num(a.k, r.k);
  op.num(a.tbSize, r.tbs_bytes);
}

template <typename Op>
void map(Op& op, RanEvents_SnapshotUe_t& a, slot_snapshot_ue& r)
{
  using ue = slot_snapshot_ue;
  op.num(a.ueIndex, r.ue_index);
  op.num(a.rnti, r.rnti);
  op.num(a.dlPendingBytes, r.dl_pending_bytes);
  op.num(a.ulPendingBytes, r.ul_pending_bytes);
  op.num(a.widebandCqi, r.wideband_cqi);
  op.num(a.dlNofLayers, r.dl_nof_layers);
  op.num(a.ulNofLayers, r.ul_nof_layers);
  op.flag(a.pendingSr, r.flags, ue::flag_pending_sr);
  op.flag(a.fallback, r.flags, ue::flag_fallback);
  op.flag(a.dlRetxPending, r.flags, ue::flag_dl_retx_pending);
  op.flag(a.ulRetxPending, r.flags, ue::flag_ul_retx_pending);
  OPT(opt, a.dlMcs, r.dl_mcs, r.flags, ue::flag_dl_mcs_valid);
  OPT(opt, a.ulMcs, r.ul_mcs, r.flags, ue::flag_ul_mcs_valid);
  // The reals without a validity flag are omitted when they are not finite.
  unsigned always = 1;
  OPT(opt_real, a.puschSnr, r.pusch_snr_db, always, 1U);
  OPT(opt_real, a.dlOlla, r.dl_olla_db, always, 1U);
  OPT(opt_real, a.ulOlla, r.ul_olla_db, always, 1U);
  OPT(opt_real, a.powerHeadroom, r.ph_db, r.flags, ue::flag_ph_valid);
}

void set_snapshot(RanEvents_SlotSnapshot_t& a, const ran_events_snapshot& source)
{
  if (source.snapshot == nullptr) {
    throw std::runtime_error("slot snapshot record without a snapshot");
  }
  // The mappers take both sides by reference; the encoder does not write the plain-data side.
  auto&  s = const_cast<slot_snapshot&>(*source.snapshot);
  to_asn op;
  set_u64(a.slotCount, s.clock.slot_count);
  a.decisionNs      = s.decision_ns;
  a.cellNofDlRbs    = s.cell_nof_dl_rbs;
  a.cellNofUlRbs    = s.cell_nof_ul_rbs;
  a.dlRbsUsed       = s.dl_rbs_used;
  a.ulRbsUsed       = s.ul_rbs_used;
  a.grantsTruncated = (s.flags & slot_snapshot::flag_grants_truncated) != 0 ? 1 : 0;
  a.uesTruncated    = (s.flags & slot_snapshot::flag_ues_truncated) != 0 ? 1 : 0;
  if (s.nof_slices > MAX_SLOT_SNAPSHOT_SLICES || s.nof_dl_grants > MAX_SLOT_SNAPSHOT_GRANTS ||
      s.nof_ul_grants > MAX_SLOT_SNAPSHOT_GRANTS || s.nof_ues > MAX_SLOT_SNAPSHOT_UES) {
    throw std::runtime_error("slot snapshot list exceeds its bound");
  }
  for (unsigned i = 0; i != s.nof_slices; ++i) {
    map(op, append_asn<RanEvents_SnapshotSlice_t>(a.slices), s.slices[i]);
  }
  for (unsigned i = 0; i != s.nof_dl_grants; ++i) {
    map(op, append_asn<RanEvents_SnapshotGrant_t>(a.dlGrants), s.dl_grants[i]);
  }
  for (unsigned i = 0; i != s.nof_ul_grants; ++i) {
    map(op, append_asn<RanEvents_SnapshotGrant_t>(a.ulGrants), s.ul_grants[i]);
  }
  if (source.has_ues) {
    a.ues = make_asn<std::remove_pointer_t<decltype(a.ues)>>();
    for (unsigned i = 0; i != s.nof_ues; ++i) {
      map(op, append_asn<RanEvents_SnapshotUe_t>(*a.ues), s.ues[i]);
    }
  }
}

template <typename List, typename Item, typename Pod>
uint16_t read_list(List& list, Pod* out, std::size_t capacity, const char* what)
{
  if (list.list.count < 0 || static_cast<std::size_t>(list.list.count) > capacity) {
    throw std::runtime_error(std::string(what) + " list exceeds its bound");
  }
  from_asn op;
  for (int i = 0; i != list.list.count; ++i) {
    if (list.list.array[i] == nullptr) {
      throw std::runtime_error(std::string(what) + " entry is missing");
    }
    map(op, *static_cast<Item*>(list.list.array[i]), out[i]);
  }
  return static_cast<uint16_t>(list.list.count);
}

ran_events_snapshot read_snapshot(RanEvents_SlotSnapshot_t& a)
{
  auto snapshot = std::make_shared<slot_snapshot>();
  std::memset(static_cast<void*>(snapshot.get()), 0, sizeof(slot_snapshot));
  from_asn op;
  snapshot->clock.slot_count = read_u64(a.slotCount);
  op.num(a.decisionNs, snapshot->decision_ns);
  op.num(a.cellNofDlRbs, snapshot->cell_nof_dl_rbs);
  op.num(a.cellNofUlRbs, snapshot->cell_nof_ul_rbs);
  op.num(a.dlRbsUsed, snapshot->dl_rbs_used);
  op.num(a.ulRbsUsed, snapshot->ul_rbs_used);
  snapshot->flags = (a.grantsTruncated != 0 ? slot_snapshot::flag_grants_truncated : 0U) |
                    (a.uesTruncated != 0 ? slot_snapshot::flag_ues_truncated : 0U);
  snapshot->nof_slices = read_list<decltype(a.slices), RanEvents_SnapshotSlice_t>(
      a.slices, snapshot->slices, MAX_SLOT_SNAPSHOT_SLICES, "slice");
  snapshot->nof_dl_grants = read_list<decltype(a.dlGrants), RanEvents_SnapshotGrant_t>(
      a.dlGrants, snapshot->dl_grants, MAX_SLOT_SNAPSHOT_GRANTS, "downlink grant");
  snapshot->nof_ul_grants = read_list<decltype(a.ulGrants), RanEvents_SnapshotGrant_t>(
      a.ulGrants, snapshot->ul_grants, MAX_SLOT_SNAPSHOT_GRANTS, "uplink grant");
  ran_events_snapshot result;
  if (a.ues != nullptr) {
    snapshot->nof_ues = read_list<std::remove_pointer_t<decltype(a.ues)>, RanEvents_SnapshotUe_t>(
        *a.ues, snapshot->ues, MAX_SLOT_SNAPSHOT_UES, "UE");
    result.has_ues = true;
  }
  result.snapshot = std::move(snapshot);
  return result;
}

// ---------------------------------------------------------------------------
// Record header
// ---------------------------------------------------------------------------

void set_header(RanEvents_RecordHeader_t& a, const ran_events_record_header& header)
{
  if (header.cell) {
    a.cell  = make_asn<RanEvents_U16_t>();
    *a.cell = *header.cell;
  }
  if (header.radio_time) {
    auto& time         = *(a.radioTime = make_asn<RanEvents_RadioTime_t>());
    time.frame         = header.radio_time->frame;
    time.slot          = header.radio_time->slot;
    time.slotsPerFrame = header.radio_time->slots_per_frame;
    if (header.radio_time->hyper_frame) {
      time.hyperFrame  = make_asn<long>();
      *time.hyperFrame = *header.radio_time->hyper_frame;
    }
    if (header.radio_time->utc_ns) {
      time.utc = make_asn<OCTET_STRING_t>();
      set_u64(*time.utc, *header.radio_time->utc_ns);
    }
  }
  set_u64(a.monotonicNs, header.monotonic_ns);
  a.sequence = header.sequence;
  set_u64(a.dropped, header.dropped);
}

ran_events_record_header read_header(const RanEvents_RecordHeader_t& a)
{
  ran_events_record_header header;
  if (a.cell != nullptr) {
    header.cell = static_cast<uint16_t>(read_ranged(*a.cell, 0, 65535, "cell"));
  }
  if (a.radioTime != nullptr) {
    e3ap_radio_time time;
    time.frame           = static_cast<uint16_t>(read_ranged(a.radioTime->frame, 0, 1023, "frame"));
    time.slot            = static_cast<uint16_t>(read_ranged(a.radioTime->slot, 0, 639, "slot"));
    time.slots_per_frame = static_cast<uint16_t>(read_ranged(a.radioTime->slotsPerFrame, 1, 640, "slots per frame"));
    if (a.radioTime->hyperFrame != nullptr) {
      time.hyper_frame = static_cast<uint16_t>(read_ranged(*a.radioTime->hyperFrame, 0, 1023, "hyper frame"));
    }
    if (a.radioTime->utc != nullptr) {
      time.utc_ns = read_u64(*a.radioTime->utc);
    }
    time.cell         = header.cell;
    header.radio_time = time;
  }
  header.monotonic_ns = read_u64(a.monotonicNs);
  header.sequence     = static_cast<uint32_t>(a.sequence);
  header.dropped      = read_u64(a.dropped);
  return header;
}

// ---------------------------------------------------------------------------
// Record body
// ---------------------------------------------------------------------------

template <typename Asn, typename Pod>
void set_choice(Asn*& slot, const Pod& source)
{
  slot = make_asn<Asn>();
  to_asn op;
  // The mappers take both sides by reference; the encoder does not write the plain-data side.
  map(op, *slot, const_cast<Pod&>(source));
}

void set_body(RanEvents_Body_t& a, const ran_events_body& body)
{
  struct visitor {
    RanEvents_Body_t& a;
    void              operator()(const seams::ue_identity_record& r)
    {
      a.present = RanEvents_Body_PR_ueIdentity;
      set_choice(a.choice.ueIdentity, r);
    }
    void operator()(const seams::fapi_dl_tti_record& r)
    {
      a.present = RanEvents_Body_PR_fapiDlTti;
      set_choice(a.choice.fapiDlTti, r);
    }
    void operator()(const seams::fapi_ul_tti_record& r)
    {
      a.present = RanEvents_Body_PR_fapiUlTti;
      set_choice(a.choice.fapiUlTti, r);
    }
    void operator()(const seams::fapi_ul_dci_record& r)
    {
      a.present = RanEvents_Body_PR_fapiUlDci;
      set_choice(a.choice.fapiUlDci, r);
    }
    void operator()(const seams::fapi_tx_data_record& r)
    {
      a.present = RanEvents_Body_PR_fapiTxData;
      set_choice(a.choice.fapiTxData, r);
    }
    void operator()(const seams::fapi_crc_record& r)
    {
      a.present = RanEvents_Body_PR_fapiCrc;
      set_choice(a.choice.fapiCrc, r);
    }
    void operator()(const seams::fapi_uci_record& r)
    {
      a.present = RanEvents_Body_PR_fapiUci;
      set_choice(a.choice.fapiUci, r);
    }
    void operator()(const seams::fapi_srs_record& r)
    {
      a.present = RanEvents_Body_PR_fapiSrs;
      set_choice(a.choice.fapiSrs, r);
    }
    void operator()(const seams::fapi_rach_record& r)
    {
      a.present = RanEvents_Body_PR_fapiRach;
      set_choice(a.choice.fapiRach, r);
    }
    void operator()(const seams::fapi_rx_data_record& r)
    {
      a.present = RanEvents_Body_PR_fapiRxData;
      set_choice(a.choice.fapiRxData, r);
    }
    void operator()(const seams::slice_allocation_record& r)
    {
      a.present = RanEvents_Body_PR_sliceAllocation;
      set_choice(a.choice.sliceAllocation, r);
    }
    void operator()(const ran_events_seam_stats& r)
    {
      a.present = RanEvents_Body_PR_seamStats;
      set_choice(a.choice.seamStats, r);
    }
    void operator()(const ran_events_snapshot& r)
    {
      a.present             = RanEvents_Body_PR_slotSnapshot;
      a.choice.slotSnapshot = make_asn<RanEvents_SlotSnapshot_t>();
      set_snapshot(*a.choice.slotSnapshot, r);
    }
    void operator()(const seams::sched_input_record& r)
    {
      a.present = RanEvents_Body_PR_schedInput;
      set_choice(a.choice.schedInput, r);
    }
    void operator()(const seams::sched_harq_record& r)
    {
      a.present = RanEvents_Body_PR_schedHarq;
      set_choice(a.choice.schedHarq, r);
    }
    void operator()(const seams::ue_lifecycle_record& r)
    {
      a.present = RanEvents_Body_PR_ueLifecycle;
      set_choice(a.choice.ueLifecycle, r);
    }
    void operator()(const seams::rrc_procedure_record& r)
    {
      a.present = RanEvents_Body_PR_rrcProcedure;
      set_choice(a.choice.rrcProcedure, r);
    }
    void operator()(const seams::ngap_procedure_record& r)
    {
      a.present = RanEvents_Body_PR_ngapProcedure;
      set_choice(a.choice.ngapProcedure, r);
    }
    void operator()(const seams::e1ap_bearer_record& r)
    {
      a.present = RanEvents_Body_PR_e1apBearer;
      set_choice(a.choice.e1apBearer, r);
    }
    void operator()(const ran_events_msg_copy& r)
    {
      a.present = RanEvents_Body_PR_msgCopy;
      set_choice(a.choice.msgCopy, r);
    }
    void operator()(const seams::pdcp_dl_record& r)
    {
      a.present = RanEvents_Body_PR_pdcpDl;
      set_choice(a.choice.pdcpDl, r);
    }
    void operator()(const seams::pdcp_ul_record& r)
    {
      a.present = RanEvents_Body_PR_pdcpUl;
      set_choice(a.choice.pdcpUl, r);
    }
    void operator()(const seams::rlc_dl_record& r)
    {
      a.present = RanEvents_Body_PR_rlcDl;
      set_choice(a.choice.rlcDl, r);
    }
    void operator()(const seams::rlc_ul_record& r)
    {
      a.present = RanEvents_Body_PR_rlcUl;
      set_choice(a.choice.rlcUl, r);
    }
    void operator()(const seams::pdcp_event_record& r)
    {
      a.present = RanEvents_Body_PR_pdcpEvent;
      set_choice(a.choice.pdcpEvent, r);
    }
    void operator()(const seams::rlc_event_record& r)
    {
      a.present = RanEvents_Body_PR_rlcEvent;
      set_choice(a.choice.rlcEvent, r);
    }
    void operator()(const seams::bearer_identity_record& r)
    {
      a.present = RanEvents_Body_PR_bearerIdentity;
      set_choice(a.choice.bearerIdentity, r);
    }
    void operator()(const seams::slot_clock_record& r)
    {
      a.present = RanEvents_Body_PR_slotClock;
      set_choice(a.choice.slotClock, r);
    }
    void operator()(const seams::slot_control_applied_record& r)
    {
      a.present = RanEvents_Body_PR_slotControlApplied;
      set_choice(a.choice.slotControlApplied, r);
    }
  };
  std::visit(visitor{a}, body);
}

template <typename Pod, typename Asn>
ran_events_body read_choice(Asn* source)
{
  if (source == nullptr) {
    throw std::runtime_error("record body is missing");
  }
  Pod      result{};
  from_asn op;
  map(op, *source, result);
  return result;
}

ran_events_body read_body(RanEvents_Body_t& a)
{
  switch (a.present) {
    case RanEvents_Body_PR_ueIdentity:
      return read_choice<seams::ue_identity_record>(a.choice.ueIdentity);
    case RanEvents_Body_PR_fapiDlTti:
      return read_choice<seams::fapi_dl_tti_record>(a.choice.fapiDlTti);
    case RanEvents_Body_PR_fapiUlTti:
      return read_choice<seams::fapi_ul_tti_record>(a.choice.fapiUlTti);
    case RanEvents_Body_PR_fapiUlDci:
      return read_choice<seams::fapi_ul_dci_record>(a.choice.fapiUlDci);
    case RanEvents_Body_PR_fapiTxData:
      return read_choice<seams::fapi_tx_data_record>(a.choice.fapiTxData);
    case RanEvents_Body_PR_fapiCrc:
      return read_choice<seams::fapi_crc_record>(a.choice.fapiCrc);
    case RanEvents_Body_PR_fapiUci:
      return read_choice<seams::fapi_uci_record>(a.choice.fapiUci);
    case RanEvents_Body_PR_fapiSrs:
      return read_choice<seams::fapi_srs_record>(a.choice.fapiSrs);
    case RanEvents_Body_PR_fapiRach:
      return read_choice<seams::fapi_rach_record>(a.choice.fapiRach);
    case RanEvents_Body_PR_fapiRxData:
      return read_choice<seams::fapi_rx_data_record>(a.choice.fapiRxData);
    case RanEvents_Body_PR_sliceAllocation:
      return read_choice<seams::slice_allocation_record>(a.choice.sliceAllocation);
    case RanEvents_Body_PR_seamStats:
      return read_choice<ran_events_seam_stats>(a.choice.seamStats);
    case RanEvents_Body_PR_slotSnapshot:
      if (a.choice.slotSnapshot == nullptr) {
        throw std::runtime_error("record body is missing");
      }
      return read_snapshot(*a.choice.slotSnapshot);
    case RanEvents_Body_PR_schedInput:
      return read_choice<seams::sched_input_record>(a.choice.schedInput);
    case RanEvents_Body_PR_schedHarq:
      return read_choice<seams::sched_harq_record>(a.choice.schedHarq);
    case RanEvents_Body_PR_ueLifecycle:
      return read_choice<seams::ue_lifecycle_record>(a.choice.ueLifecycle);
    case RanEvents_Body_PR_rrcProcedure:
      return read_choice<seams::rrc_procedure_record>(a.choice.rrcProcedure);
    case RanEvents_Body_PR_ngapProcedure:
      return read_choice<seams::ngap_procedure_record>(a.choice.ngapProcedure);
    case RanEvents_Body_PR_e1apBearer:
      return read_choice<seams::e1ap_bearer_record>(a.choice.e1apBearer);
    case RanEvents_Body_PR_msgCopy:
      return read_choice<ran_events_msg_copy>(a.choice.msgCopy);
    case RanEvents_Body_PR_pdcpDl:
      return read_choice<seams::pdcp_dl_record>(a.choice.pdcpDl);
    case RanEvents_Body_PR_pdcpUl:
      return read_choice<seams::pdcp_ul_record>(a.choice.pdcpUl);
    case RanEvents_Body_PR_rlcDl:
      return read_choice<seams::rlc_dl_record>(a.choice.rlcDl);
    case RanEvents_Body_PR_rlcUl:
      return read_choice<seams::rlc_ul_record>(a.choice.rlcUl);
    case RanEvents_Body_PR_pdcpEvent:
      return read_choice<seams::pdcp_event_record>(a.choice.pdcpEvent);
    case RanEvents_Body_PR_rlcEvent:
      return read_choice<seams::rlc_event_record>(a.choice.rlcEvent);
    case RanEvents_Body_PR_bearerIdentity:
      return read_choice<seams::bearer_identity_record>(a.choice.bearerIdentity);
    case RanEvents_Body_PR_slotClock:
      return read_choice<seams::slot_clock_record>(a.choice.slotClock);
    case RanEvents_Body_PR_slotControlApplied:
      return read_choice<seams::slot_control_applied_record>(a.choice.slotControlApplied);
    default:
      break;
  }
  throw std::runtime_error("unknown record body");
}

template <typename AsnType, typename Fill>
codec_result<std::vector<uint8_t>>
encode_with(asn_TYPE_descriptor_t& descriptor, std::size_t bound, Fill&& fill) noexcept
{
  try {
    asn_owner<AsnType> value(descriptor, make_asn<AsnType>());
    fill(*value.get());
    return {encode_asn(descriptor, *value.get(), bound), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "APER encoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown APER encoding failure"};
  }
}

template <typename Result, typename AsnType, typename Read>
codec_result<Result> decode_with(asn_TYPE_descriptor_t& descriptor,
                                 span<const uint8_t>    bytes,
                                 std::size_t            bound,
                                 const char*            what,
                                 Read&&                 read) noexcept
{
  try {
    auto owner = decode_asn<AsnType>(descriptor, bytes, bound, what);
    return {read(*owner.get()), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "APER decoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown APER decoding failure"};
  }
}

} // namespace

std::optional<seams::seam_id> ocudu::dapp::e3::ran_events_seam_of(ran_events_stream stream) noexcept
{
  for (const auto& entry : stream_table) {
    if (entry.stream == stream && entry.seam != seams::seam_id::count) {
      return entry.seam;
    }
  }
  return std::nullopt;
}

std::optional<ran_events_stream> ocudu::dapp::e3::ran_events_stream_of(seams::seam_id seam) noexcept
{
  for (const auto& entry : stream_table) {
    if (entry.seam == seam && seam != seams::seam_id::count) {
      return entry.stream;
    }
  }
  return std::nullopt;
}

const char* ocudu::dapp::e3::ran_events_stream_name(uint16_t telemetry_id) noexcept
{
  for (const auto& entry : stream_table) {
    if (static_cast<uint16_t>(entry.stream) == telemetry_id) {
      return entry.name;
    }
  }
  return nullptr;
}

ran_events_stream ocudu::dapp::e3::ran_events_stream_of(const ran_events_body& body) noexcept
{
  // The alternatives of the body are declared in the order of the telemetry identifiers.
  return static_cast<ran_events_stream>(body.index() + 1);
}

std::optional<ran_events_body> ocudu::dapp::e3::ran_events_body_from_seam(seams::seam_id      seam,
                                                                          span<const uint8_t> payload) noexcept
{
  const auto copy = [&payload](auto record) -> std::optional<ran_events_body> {
    if (payload.size() != sizeof(record)) {
      return std::nullopt;
    }
    std::memcpy(&record, payload.data(), sizeof(record));
    return ran_events_body{record};
  };
  switch (seam) {
    case seams::seam_id::ue_identity:
      return copy(seams::ue_identity_record{});
    case seams::seam_id::fapi_dl_tti:
      return copy(seams::fapi_dl_tti_record{});
    case seams::seam_id::fapi_ul_tti:
      return copy(seams::fapi_ul_tti_record{});
    case seams::seam_id::fapi_ul_dci:
      return copy(seams::fapi_ul_dci_record{});
    case seams::seam_id::fapi_tx_data:
      return copy(seams::fapi_tx_data_record{});
    case seams::seam_id::fapi_crc:
      return copy(seams::fapi_crc_record{});
    case seams::seam_id::fapi_uci:
      return copy(seams::fapi_uci_record{});
    case seams::seam_id::fapi_srs:
      return copy(seams::fapi_srs_record{});
    case seams::seam_id::fapi_rach:
      return copy(seams::fapi_rach_record{});
    case seams::seam_id::fapi_rx_data:
      return copy(seams::fapi_rx_data_record{});
    case seams::seam_id::slice_allocation:
      return copy(seams::slice_allocation_record{});
    case seams::seam_id::sched_input:
      return copy(seams::sched_input_record{});
    case seams::seam_id::sched_harq:
      return copy(seams::sched_harq_record{});
    case seams::seam_id::ue_lifecycle:
      return copy(seams::ue_lifecycle_record{});
    case seams::seam_id::rrc_procedure:
      return copy(seams::rrc_procedure_record{});
    case seams::seam_id::ngap_procedure:
      return copy(seams::ngap_procedure_record{});
    case seams::seam_id::e1ap_bearer:
      return copy(seams::e1ap_bearer_record{});
    case seams::seam_id::msg_copy: {
      // The record has the length of its message.
      using rec = seams::msg_copy_record;
      if (payload.size() < rec::fixed_bytes) {
        return std::nullopt;
      }
      rec fixed_part;
      std::memcpy(&fixed_part, payload.data(), rec::fixed_bytes);
      if (payload.size() != rec::fixed_bytes + fixed_part.copied_bytes) {
        return std::nullopt;
      }
      try {
        ran_events_msg_copy record;
        record.fixed = {fixed_part.interface,
                        fixed_part.direction,
                        fixed_part.message_type,
                        fixed_part.flags,
                        fixed_part.procedure_code,
                        fixed_part.valid,
                        fixed_part.crnti,
                        fixed_part.srb,
                        fixed_part.message_bytes,
                        fixed_part.cu_cp_ue_index,
                        fixed_part.gnb_cu_ue_f1ap_id,
                        fixed_part.gnb_du_ue_f1ap_id,
                        fixed_part.amf_ue_ngap_id,
                        fixed_part.ran_ue_ngap_id,
                        fixed_part.gnb_cu_cp_ue_e1ap_id,
                        fixed_part.gnb_cu_up_ue_e1ap_id};
        record.octets.assign(payload.begin() + rec::fixed_bytes, payload.end());
        return ran_events_body{std::move(record)};
      } catch (...) {
        return std::nullopt;
      }
    }
    case seams::seam_id::pdcp_dl:
      return copy(seams::pdcp_dl_record{});
    case seams::seam_id::pdcp_ul:
      return copy(seams::pdcp_ul_record{});
    case seams::seam_id::rlc_dl:
      return copy(seams::rlc_dl_record{});
    case seams::seam_id::rlc_ul:
      return copy(seams::rlc_ul_record{});
    case seams::seam_id::pdcp_event:
      return copy(seams::pdcp_event_record{});
    case seams::seam_id::rlc_event:
      return copy(seams::rlc_event_record{});
    case seams::seam_id::bearer_identity:
      return copy(seams::bearer_identity_record{});
    case seams::seam_id::slot_clock:
      return copy(seams::slot_clock_record{});
    case seams::seam_id::slot_control_applied:
      return copy(seams::slot_control_applied_record{});
    case seams::seam_id::seam_stats: {
      seams::seam_stats_record counters{};
      if (payload.size() != sizeof(counters)) {
        return std::nullopt;
      }
      std::memcpy(&counters, payload.data(), sizeof(counters));
      const auto descriptors = seams::seam_registry::descriptors();
      if (counters.seam >= descriptors.size()) {
        return std::nullopt;
      }
      try {
        return ran_events_body{ran_events_seam_stats{descriptors[counters.seam].name, counters}};
      } catch (...) {
        return std::nullopt;
      }
    }
    default:
      break;
  }
  return std::nullopt;
}

codec_result<std::vector<uint8_t>> ran_events_codec::encode(const ran_events_function_data& data) noexcept
{
  return encode_with<RanEvents_RanFunctionData_t>(
      asn_DEF_RanEvents_RanFunctionData, e3ap_maximum_function_data, [&](RanEvents_RanFunctionData_t& value) {
        for (const auto& stream : data.streams) {
          auto& item       = append_asn<RanEvents_StreamDescriptor_t>(value.streams);
          item.telemetryId = stream.telemetry_id;
          set_octets(item.name, stream.name);
          item.trigger       = stream.trigger;
          item.recordVersion = stream.record_version;
          item.hasRnti       = stream.has_rnti ? 1 : 0;
          item.slotAligned   = stream.slot_aligned ? 1 : 0;
        }
        for (const uint16_t cell : data.cells) {
          append_asn<RanEvents_U16_t>(value.cells) = cell;
        }
        value.maximumRecordsPerIndication = data.maximum_records_per_indication;
        value.queueRecords                = data.queue_records;
      });
}

codec_result<ran_events_function_data> ran_events_codec::decode_function(span<const uint8_t> bytes) noexcept
{
  return decode_with<ran_events_function_data, RanEvents_RanFunctionData_t>(
      asn_DEF_RanEvents_RanFunctionData,
      bytes,
      e3ap_maximum_function_data,
      "RanEvents-RanFunctionData",
      [](const RanEvents_RanFunctionData_t& value) {
        ran_events_function_data data;
        for (int i = 0; i != value.streams.list.count; ++i) {
          const auto&                  item = *value.streams.list.array[i];
          ran_events_stream_descriptor stream;
          stream.telemetry_id = static_cast<uint16_t>(read_ranged(item.telemetryId, 1, 65535, "telemetry identifier"));
          stream.name         = read_string(item.name, 64);
          stream.trigger      = static_cast<uint8_t>(read_ranged(item.trigger, 0, 255, "trigger"));
          stream.record_version = static_cast<uint16_t>(read_ranged(item.recordVersion, 0, 65535, "record version"));
          stream.has_rnti       = item.hasRnti != 0;
          stream.slot_aligned   = item.slotAligned != 0;
          data.streams.push_back(std::move(stream));
        }
        for (int i = 0; i != value.cells.list.count; ++i) {
          data.cells.push_back(static_cast<uint16_t>(read_ranged(*value.cells.list.array[i], 0, 65535, "cell")));
        }
        data.maximum_records_per_indication =
            static_cast<uint16_t>(read_ranged(value.maximumRecordsPerIndication, 1, 256, "records per indication"));
        data.queue_records = static_cast<uint32_t>(read_ranged(value.queueRecords, 1, 65536, "queue records"));
        return data;
      });
}

codec_result<std::vector<uint8_t>> ran_events_codec::encode(const ran_events_subscription_data& data) noexcept
{
  return encode_with<RanEvents_SubscriptionData_t>(
      asn_DEF_RanEvents_SubscriptionData, e3ap_maximum_function_data, [&](RanEvents_SubscriptionData_t& value) {
        if (data.cell) {
          value.cell  = make_asn<RanEvents_U16_t>();
          *value.cell = *data.cell;
        }
        if (!data.rnti_filter.empty()) {
          value.rntiFilter = make_asn<std::remove_pointer_t<decltype(value.rntiFilter)>>();
          for (const uint16_t rnti : data.rnti_filter) {
            append_asn<RanEvents_U16_t>(*value.rntiFilter) = rnti;
          }
        }
        if (data.sample_every_n != 1) {
          value.sampleEveryN  = make_asn<long>();
          *value.sampleEveryN = data.sample_every_n;
        }
        if (data.drop_policy != telemetry_drop_policy::drop_oldest) {
          value.dropPolicy  = make_asn<std::remove_pointer_t<decltype(value.dropPolicy)>>();
          *value.dropPolicy = static_cast<long>(data.drop_policy);
        }
        if (data.maximum_records_per_second != 0) {
          value.maximumRecordsPerSecond  = make_asn<long>();
          *value.maximumRecordsPerSecond = data.maximum_records_per_second;
        }
        if (data.snapshot_ues) {
          value.snapshotUes  = make_asn<BOOLEAN_t>();
          *value.snapshotUes = 1;
        }
      });
}

codec_result<ran_events_subscription_data> ran_events_codec::decode_subscription(span<const uint8_t> bytes) noexcept
{
  return decode_with<ran_events_subscription_data, RanEvents_SubscriptionData_t>(
      asn_DEF_RanEvents_SubscriptionData,
      bytes,
      e3ap_maximum_function_data,
      "RanEvents-SubscriptionData",
      [](const RanEvents_SubscriptionData_t& value) {
        ran_events_subscription_data data;
        if (value.cell != nullptr) {
          data.cell = static_cast<uint16_t>(read_ranged(*value.cell, 0, 65535, "cell"));
        }
        if (value.rntiFilter != nullptr) {
          if (value.rntiFilter->list.count < 1 || value.rntiFilter->list.count > 32) {
            throw std::runtime_error("RNTI filter exceeds its bound");
          }
          for (int i = 0; i != value.rntiFilter->list.count; ++i) {
            data.rnti_filter.push_back(
                static_cast<uint16_t>(read_ranged(*value.rntiFilter->list.array[i], 0, 65535, "RNTI")));
          }
        }
        if (value.sampleEveryN != nullptr) {
          data.sample_every_n = static_cast<uint16_t>(read_ranged(*value.sampleEveryN, 1, 65535, "sampleEveryN"));
        }
        if (value.dropPolicy != nullptr) {
          data.drop_policy = static_cast<telemetry_drop_policy>(read_ranged(*value.dropPolicy, 0, 2, "drop policy"));
        }
        if (value.maximumRecordsPerSecond != nullptr) {
          data.maximum_records_per_second =
              static_cast<uint32_t>(read_ranged(*value.maximumRecordsPerSecond, 1, 1000000, "rate cap"));
        }
        data.snapshot_ues = value.snapshotUes != nullptr && *value.snapshotUes != 0;
        return data;
      });
}

codec_result<std::vector<uint8_t>> ran_events_codec::encode(span<const ran_events_record> records) noexcept
{
  return encode_with<RanEvents_IndicationData_t>(
      asn_DEF_RanEvents_IndicationData, maximum_indication_bytes, [&](RanEvents_IndicationData_t& value) {
        if (records.empty() || records.size() > maximum_records) {
          throw std::runtime_error("record list exceeds its bound");
        }
        for (const auto& record : records) {
          auto& item = append_asn<RanEvents_Record_t>(value.records);
          set_header(*(item.header = make_asn<RanEvents_RecordHeader_t>()), record.header);
          set_body(*(item.body = make_asn<RanEvents_Body_t>()), record.body);
        }
      });
}

codec_result<std::vector<ran_events_record>> ran_events_codec::decode_indication(span<const uint8_t> bytes) noexcept
{
  return decode_with<std::vector<ran_events_record>, RanEvents_IndicationData_t>(
      asn_DEF_RanEvents_IndicationData,
      bytes,
      maximum_indication_bytes,
      "RanEvents-IndicationData",
      [](RanEvents_IndicationData_t& value) {
        std::vector<ran_events_record> records;
        if (value.records.list.count < 1 || static_cast<std::size_t>(value.records.list.count) > maximum_records) {
          throw std::runtime_error("record list exceeds its bound");
        }
        for (int i = 0; i != value.records.list.count; ++i) {
          if (value.records.list.array[i] == nullptr) {
            throw std::runtime_error("record is missing");
          }
          auto& item = *value.records.list.array[i];
          if (item.header == nullptr || item.body == nullptr) {
            throw std::runtime_error("record is incomplete");
          }
          records.push_back(ran_events_record{read_header(*item.header), read_body(*item.body)});
        }
        return records;
      });
}
