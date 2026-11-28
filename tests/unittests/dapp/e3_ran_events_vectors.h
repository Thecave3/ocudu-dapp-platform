// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/ran/plmn_identity.h"
#include <cstring>

/// Records with every field set to a distinct value, shared by the codec tests.
namespace ocudu::dapp::e3::ran_events_vectors {

inline ran_events_record_header header()
{
  ran_events_record_header result;
  result.cell = 2;
  e3ap_radio_time time;
  time.frame           = 513;
  time.slot            = 17;
  time.slots_per_frame = 20;
  time.hyper_frame     = 4;
  time.utc_ns          = 1'756'800'000'123'456'789ULL;
  time.cell            = 2;
  result.radio_time    = time;
  result.monotonic_ns  = 987'654'321'000ULL;
  result.sequence      = 4'000'000'001U;
  result.dropped       = 12;
  return result;
}

inline seams::ue_identity_record ue_identity()
{
  using rec = seams::ue_identity_record;
  rec r{};
  r.source = rec::source_du;
  r.event  = rec::event_update;
  r.valid  = rec::valid_du_ue_index | rec::valid_cu_cp_ue_index | rec::valid_crnti | rec::valid_pci | rec::valid_plmn |
            rec::valid_nci | rec::valid_tac | rec::valid_gnb_du_id | rec::valid_gnb_du_ue_f1ap_id |
            rec::valid_pcell_index | rec::valid_cu_cp_du_index;
  r.du_ue_index       = 5;
  r.cu_cp_ue_index    = 0x100000002ULL;
  r.crnti             = 0x4601;
  r.pci               = 501;
  r.pcell_index       = 1;
  r.cu_cp_du_index    = 3;
  r.plmn_bcd          = plmn_identity::test_value().to_bcd();
  r.tac               = 7;
  r.nci               = 0x19b0ULL;
  r.gnb_du_id         = 411;
  r.gnb_du_ue_f1ap_id = 77;
  return r;
}

inline seams::fapi_dl_tti_record dl_tti()
{
  seams::fapi_dl_tti_record r{};
  r.pdu_type               = seams::fapi_dl_tti_record::pdu_pdsch;
  r.pdu_index              = 2;
  r.rnti                   = 0x4601;
  r.bwp_start              = 0;
  r.bwp_size               = 51;
  r.rb_start               = 4;
  r.nof_rbs                = 20;
  r.symbol_start           = 2;
  r.nof_symbols            = 12;
  r.nof_layers             = 2;
  r.nof_codewords          = 1;
  r.mcs                    = 27;
  r.mcs_table              = 1;
  r.modulation_bits        = 8;
  r.rv                     = 3;
  r.tbs_bytes              = 3001;
  r.precoding_matrix_index = 9;
  r.prg_size               = 51;
  r.cce_index              = 8;
  r.aggregation_level      = 4;
  r.dci_payload_bits       = 41;
  r.flags                  = seams::fapi_dl_tti_record::flag_non_contiguous;
  return r;
}

/// An SRS PDU of UL_TTI.request: the only PDU type that carries the SRS resource parameters.
inline seams::fapi_ul_tti_record ul_tti_srs()
{
  using rec = seams::fapi_ul_tti_record;
  rec r{};
  r.pdu_type              = rec::pdu_srs;
  r.pdu_index             = 2;
  r.rnti                  = 0x4602;
  r.handle                = 7;
  r.bwp_start             = 0;
  r.bwp_size              = 52;
  r.symbol_start          = 13;
  r.nof_symbols           = 1;
  r.srs_nof_repetitions   = 1;
  r.srs_resource_type     = 2;
  r.srs_periodicity_slots = 40;
  r.srs_slot_offset       = 7;
  return r;
}

inline seams::fapi_ul_tti_record ul_tti()
{
  using rec = seams::fapi_ul_tti_record;
  rec r{};
  r.pdu_type             = rec::pdu_pusch;
  r.pdu_index            = 1;
  r.rnti                 = 0x4602;
  r.handle               = 0xabcdef01U;
  r.bwp_start            = 1;
  r.bwp_size             = 50;
  r.rb_start             = 10;
  r.nof_rbs              = 16;
  r.symbol_start         = 0;
  r.nof_symbols          = 14;
  r.nof_layers           = 1;
  r.mcs                  = 20;
  r.mcs_table            = 0;
  r.modulation_bits      = 6;
  r.rv                   = 2;
  r.harq_id              = 7;
  r.tbs_bytes            = 1500;
  r.format               = 2;
  r.flags                = rec::flag_new_data | rec::flag_has_pusch_data | rec::flag_has_pusch_uci | rec::flag_sr;
  r.harq_ack_bits        = 3;
  r.csi_part1_bits       = 11;
  r.prach_nof_occasions  = 1;
  r.prach_fd_index       = 2;
  r.prach_preamble_start = 3;
  r.prach_nof_preambles  = 64;
  return r;
}

inline seams::fapi_ul_dci_record ul_dci()
{
  seams::fapi_ul_dci_record r{};
  r.pdu_index              = 1;
  r.cce_index              = 12;
  r.rnti                   = 0x4601;
  r.bwp_start              = 0;
  r.bwp_size               = 48;
  r.symbol_start           = 0;
  r.nof_symbols            = 2;
  r.aggregation_level      = 8;
  r.dci_payload_bits       = 44;
  r.precoding_matrix_index = seams::fapi_record_none;
  return r;
}

inline seams::fapi_tx_data_record tx_data()
{
  seams::fapi_tx_data_record r{};
  r.pdu_index = 300;
  r.cw_index  = 1;
  r.tb_bytes  = 123456;
  return r;
}

inline seams::fapi_crc_record crc()
{
  seams::fapi_crc_record r{};
  r.handle       = 99;
  r.rnti         = 0x4601;
  r.harq_id      = 5;
  r.crc_ok       = 1;
  r.valid        = seams::fapi_valid_sinr | seams::fapi_valid_ta | seams::fapi_valid_rssi | seams::fapi_valid_rsrp;
  r.rapid        = 33;
  r.sinr_db      = 21.5F;
  r.ta_offset_ns = -130;
  r.rssi_dbfs    = -40.25F;
  r.rsrp_dbfs    = -62.5F;
  return r;
}

inline seams::fapi_uci_record uci_pucch_f2()
{
  using rec = seams::fapi_uci_record;
  rec r{};
  r.handle        = 7;
  r.rnti          = 0x4601;
  r.pdu_type      = rec::pdu_pucch_f2_f4;
  r.pucch_format  = 2;
  r.valid         = seams::fapi_valid_sinr | seams::fapi_valid_ta;
  r.flags         = rec::flag_harq_present | rec::flag_csi1_present | rec::flag_csi2_present | rec::flag_csi2_truncated;
  r.sr_bits       = 1;
  r.sr_nof_bits   = 1;
  r.sinr_db       = 12.25F;
  r.ta_offset_ns  = 65;
  r.harq_status   = 1;
  r.csi1_status   = 1;
  r.csi2_status   = 2;
  r.harq_nof_bits = 2;
  r.csi1_nof_bits = 11;
  r.csi2_nof_bits = 800;
  r.harq[0]       = 0xc0;
  r.csi1[0]       = 0xa5;
  r.csi1[1]       = 0x60;
  for (unsigned i = 0; i != seams::fapi_uci_max_csi_part2_bytes; ++i) {
    r.csi2[i] = static_cast<uint8_t>(i + 1);
  }
  return r;
}

inline seams::fapi_uci_record uci_pucch_f1()
{
  using rec = seams::fapi_uci_record;
  rec r{};
  r.handle        = 8;
  r.rnti          = 0x4602;
  r.pdu_type      = rec::pdu_pucch_f0_f1;
  r.pucch_format  = 1;
  r.flags         = rec::flag_sr_present | rec::flag_sr_detected | rec::flag_harq_present;
  r.harq_nof_bits = 2;
  // One octet per bit: ACK, DTX.
  r.harq[0] = 1;
  r.harq[1] = 2;
  return r;
}

inline seams::fapi_srs_record srs()
{
  seams::fapi_srs_record r{};
  r.handle       = 3;
  r.rnti         = 0x4601;
  r.valid        = seams::fapi_valid_ta;
  r.flags        = seams::fapi_srs_record::flag_has_matrix | seams::fapi_srs_record::flag_has_positioning;
  r.ta_offset_ns = 32;
  r.nof_rx_ports = 4;
  r.nof_tx_ports = 2;
  r.rsrp_dbfs    = -70.5F;
  return r;
}

inline seams::fapi_rach_record rach()
{
  seams::fapi_rach_record r{};
  r.handle         = 1;
  r.symbol_index   = 2;
  r.slot_index     = 19;
  r.ra_index       = 1;
  r.preamble_index = 42;
  r.valid          = seams::fapi_valid_ta | seams::fapi_valid_rssi | seams::fapi_valid_sinr | seams::fapi_valid_rsrp;
  r.ta_offset_ns   = 2600;
  r.power_dbfs     = -30.5F;
  r.snr_db         = 18.75F;
  r.avg_rssi_dbfs  = -45.0F;
  return r;
}

inline seams::fapi_rx_data_record rx_data()
{
  seams::fapi_rx_data_record r{};
  r.handle   = 11;
  r.rnti     = 0x4601;
  r.harq_id  = 3;
  r.rapid    = 0xff;
  r.tb_bytes = 4242;
  return r;
}

inline seams::slice_allocation_record slice()
{
  seams::slice_allocation_record r{};
  r.plmn_bcd     = plmn_identity::test_value().to_bcd();
  r.sd           = 0x0000ab;
  r.sst          = 1;
  r.slice_id     = 2;
  r.priority     = 9;
  r.nof_slices   = 4;
  r.ded_rbs      = 2;
  r.min_rbs      = 10;
  r.max_rbs      = 40;
  r.pdsch_rbs    = 12;
  r.pusch_rbs    = 7;
  r.cell_nof_rbs = 51;
  return r;
}

inline ran_events_seam_stats stats()
{
  ran_events_seam_stats s;
  s.name                     = "fapi.crc";
  s.counters.seam            = static_cast<uint16_t>(seams::seam_id::fapi_crc);
  s.counters.nof_subscribers = 2;
  s.counters.hits            = 1000;
  s.counters.filtered        = 100;
  s.counters.emitted         = 890;
  s.counters.dropped         = 10;
  s.counters.copy_samples    = 14;
  s.counters.copy_sum_ns     = 560;
  s.counters.copy_max_ns     = 96;
  for (unsigned i = 0; i != seams::nof_copy_time_buckets; ++i) {
    s.counters.copy_hist[i] = i + 1;
  }
  return s;
}

inline std::shared_ptr<const slot_snapshot> snapshot()
{
  auto s = std::make_shared<slot_snapshot>();
  std::memset(static_cast<void*>(s.get()), 0, sizeof(slot_snapshot));
  s->clock.slot_count = 123456;
  s->decision_ns      = 15800;
  s->flags            = slot_snapshot::flag_ues_truncated;
  s->cell_index       = 2;
  s->cell_nof_dl_rbs  = 51;
  s->cell_nof_ul_rbs  = 51;
  s->dl_rbs_used      = 20;
  s->ul_rbs_used      = 16;
  s->nof_slices       = 2;
  s->nof_dl_grants    = 1;
  s->nof_ul_grants    = 1;
  s->nof_ues          = 2;
  for (unsigned i = 0; i != 2; ++i) {
    auto& slice     = s->slices[i];
    slice.plmn_bcd  = plmn_identity::test_value().to_bcd();
    slice.sd        = i == 0 ? 1 : slot_snapshot_slice::no_sd;
    slice.sst       = 1;
    slice.slice_id  = static_cast<uint8_t>(i + 2);
    slice.priority  = static_cast<uint8_t>(i);
    slice.ded_rbs   = 1;
    slice.min_rbs   = 10;
    slice.max_rbs   = static_cast<uint16_t>(20 + i);
    slice.pdsch_rbs = 20;
    slice.pusch_rbs = 16;
  }
  auto& dl        = s->dl_grants[0];
  dl.rnti         = 0x4601;
  dl.ue_index     = 0;
  dl.rb_start     = 4;
  dl.nof_rbs      = 20;
  dl.symbol_start = 2;
  dl.nof_symbols  = 12;
  dl.mcs          = 27;
  dl.mcs_table    = 1;
  dl.nof_layers   = 2;
  dl.harq_id      = 3;
  dl.rv           = 0;
  dl.nof_retxs    = 1;
  dl.k            = 4;
  dl.flags        = slot_snapshot_grant::flag_new_data;
  dl.tbs_bytes    = 3001;
  auto& ul        = s->ul_grants[0];
  ul              = dl;
  ul.rnti         = 0x4602;
  ul.ue_index     = 1;
  ul.flags        = slot_snapshot_grant::flag_non_contiguous;
  for (unsigned i = 0; i != 2; ++i) {
    auto& ue            = s->ues[i];
    ue.ue_index         = static_cast<uint16_t>(i);
    ue.rnti             = static_cast<uint16_t>(0x4601 + i);
    ue.dl_pending_bytes = 100000;
    ue.ul_pending_bytes = 2000;
    ue.wideband_cqi     = 15;
    ue.dl_nof_layers    = 2;
    ue.ul_nof_layers    = 1;
    ue.flags            = i == 0 ? (slot_snapshot_ue::flag_pending_sr | slot_snapshot_ue::flag_ph_valid |
                         slot_snapshot_ue::flag_dl_mcs_valid | slot_snapshot_ue::flag_ul_mcs_valid)
                                 : (slot_snapshot_ue::flag_fallback | slot_snapshot_ue::flag_dl_retx_pending |
                         slot_snapshot_ue::flag_ul_retx_pending);
    ue.dl_mcs           = i == 0 ? 27 : 0;
    ue.ul_mcs           = i == 0 ? 20 : 0;
    ue.pusch_snr_db     = 21.5F;
    ue.dl_olla_db       = -0.25F;
    ue.ul_olla_db       = 0.5F;
    ue.ph_db            = i == 0 ? 12.0F : 0.0F;
  }
  return s;
}

inline seams::sched_input_record sched_input_bsr()
{
  seams::sched_input_record r{};
  r.du_ue_index         = 3;
  r.rnti                = 0x4601;
  r.kind                = seams::sched_input_record::kind_ul_bsr;
  r.bsr_format          = 1;
  r.lcg_bitmap          = 0x85;
  r.lcg_buffer_bytes[0] = 120;
  r.lcg_buffer_bytes[2] = 150000;
  r.lcg_buffer_bytes[7] = 0;
  return r;
}

inline seams::sched_input_record sched_input_phr()
{
  seams::sched_input_record r{};
  r.du_ue_index     = 3;
  r.rnti            = 0x4601;
  r.kind            = seams::sched_input_record::kind_ul_phr;
  r.flags           = seams::sched_input_record::flag_p_cmax_valid;
  r.ph_type         = 0;
  r.serv_cell_index = 0;
  r.nof_ph_entries  = 1;
  r.ph_db_min       = -5;
  r.ph_db_max       = -4;
  r.p_cmax_dbm_min  = 22;
  r.p_cmax_dbm_max  = 23;
  return r;
}

inline seams::sched_input_record sched_input_dl_buffer_state()
{
  seams::sched_input_record r{};
  r.du_ue_index     = 3;
  r.rnti            = seams::sched_input_record::no_rnti;
  r.kind            = seams::sched_input_record::kind_dl_buffer_state;
  r.lcid            = 4;
  r.dl_buffer_bytes = 987654;
  return r;
}

inline seams::sched_input_record sched_input_ta_report()
{
  seams::sched_input_record r{};
  r.du_ue_index = 3;
  r.rnti        = 0x4601;
  r.kind        = seams::sched_input_record::kind_ul_ta_report;
  r.ul_ta_us    = 1000;
  return r;
}

inline seams::sched_harq_record sched_harq_retx()
{
  seams::sched_harq_record r{};
  r.du_ue_index        = 3;
  r.rnti               = 0x4601;
  r.direction          = seams::sched_harq_record::direction_dl;
  r.event              = seams::sched_harq_record::event_retx;
  r.harq_process_id    = 5;
  r.ndi                = 1;
  r.rv                 = 2;
  r.mcs                = 27;
  r.mcs_table          = 1;
  r.nof_layers         = 2;
  r.nof_retxs          = 1;
  r.max_nof_harq_retxs = 4;
  r.feedback           = seams::sched_harq_record::feedback_none;
  r.tbs_bytes          = 3001;
  return r;
}

inline seams::sched_harq_record sched_harq_feedback()
{
  seams::sched_harq_record r = sched_harq_retx();
  r.direction                = seams::sched_harq_record::direction_ul;
  r.event                    = seams::sched_harq_record::event_feedback;
  r.rv                       = seams::sched_harq_record::no_rv;
  r.nof_retxs                = 4;
  r.feedback                 = seams::sched_harq_record::feedback_nack;
  r.flags                    = seams::sched_harq_record::flag_tb_discarded;
  return r;
}

inline seams::ue_lifecycle_record ue_lifecycle_creation()
{
  seams::ue_lifecycle_record r{};
  r.du_ue_index = 3;
  r.crnti       = 0x4601;
  r.pcell_index = 2;
  r.event       = seams::ue_lifecycle_record::event_creation;
  r.flags       = seams::ue_lifecycle_record::flag_starts_in_fallback;
  return r;
}

inline seams::ue_lifecycle_record ue_lifecycle_removal()
{
  seams::ue_lifecycle_record r{};
  r.du_ue_index = 3;
  r.crnti       = seams::ue_lifecycle_record::no_rnti;
  r.pcell_index = 2;
  r.event       = seams::ue_lifecycle_record::event_removal;
  return r;
}

inline seams::rrc_procedure_record rrc_procedure_started()
{
  seams::rrc_procedure_record r{};
  r.cu_cp_ue_index = 0x100000002;
  r.crnti          = 0x4601;
  r.pci            = 501;
  r.procedure      = seams::rrc_procedure_record::procedure_setup;
  r.event          = seams::rrc_procedure_record::event_started;
  r.outcome        = seams::rrc_procedure_record::outcome_none;
  return r;
}

inline seams::rrc_procedure_record rrc_procedure_completed()
{
  seams::rrc_procedure_record r = rrc_procedure_started();
  r.procedure                   = seams::rrc_procedure_record::procedure_reconfiguration;
  r.event                       = seams::rrc_procedure_record::event_completed;
  r.outcome                     = seams::rrc_procedure_record::outcome_failure;
  r.duration_us                 = 1234567;
  return r;
}

inline seams::ngap_procedure_record ngap_procedure_started()
{
  seams::ngap_procedure_record r{};
  r.cu_cp_ue_index = 0x100000002;
  r.amf_ue_ngap_id = 0x0123456789;
  r.ran_ue_ngap_id = 77;
  r.procedure      = seams::ngap_procedure_record::procedure_pdu_session_resource_setup;
  r.event          = seams::ngap_procedure_record::event_started;
  r.outcome        = seams::ngap_procedure_record::outcome_none;
  return r;
}

inline seams::ngap_procedure_record ngap_procedure_completed()
{
  seams::ngap_procedure_record r = ngap_procedure_started();
  r.event                        = seams::ngap_procedure_record::event_completed;
  r.outcome                      = seams::ngap_procedure_record::outcome_success;
  r.duration_us                  = 2500;
  return r;
}

inline seams::e1ap_bearer_record e1ap_bearer_started()
{
  seams::e1ap_bearer_record r{};
  r.cu_cp_ue_index       = 0x100000002;
  r.gnb_cu_cp_ue_e1ap_id = 41;
  r.procedure            = seams::e1ap_bearer_record::procedure_bearer_context_setup;
  r.event                = seams::e1ap_bearer_record::event_started;
  r.outcome              = seams::e1ap_bearer_record::outcome_none;
  return r;
}

inline seams::e1ap_bearer_record e1ap_bearer_completed()
{
  seams::e1ap_bearer_record r = e1ap_bearer_started();
  r.procedure                 = seams::e1ap_bearer_record::procedure_bearer_context_modification;
  r.gnb_cu_up_ue_e1ap_id      = 4000000000;
  r.flags                     = seams::e1ap_bearer_record::flag_cu_up_ue_e1ap_id_valid;
  r.event                     = seams::e1ap_bearer_record::event_completed;
  r.outcome                   = seams::e1ap_bearer_record::outcome_success;
  r.duration_us               = 800;
  return r;
}

/// Copy of an RRC message: an RRC Setup Request on UL-CCCH, with the identifiers that the RRC knows.
inline ran_events_msg_copy msg_copy_rrc()
{
  using rec = seams::msg_copy_record;
  ran_events_msg_copy m;
  m.fixed.interface      = rec::interface_rrc;
  m.fixed.direction      = rec::direction_incoming;
  m.fixed.message_type   = rec::rrc_ul_ccch;
  m.fixed.procedure_code = 0;
  m.fixed.valid          = rec::valid_cu_cp_ue_index | rec::valid_crnti | rec::valid_srb;
  m.fixed.crnti          = 0x4601;
  m.fixed.srb            = 0;
  m.fixed.message_bytes  = 6;
  m.fixed.cu_cp_ue_index = 0x100000002;
  m.octets               = {0x1d, 0xec, 0x89, 0xd0, 0x57, 0x66};
  return m;
}

/// Copy of an NGAP message, truncated, with every identifier of the application protocols.
inline ran_events_msg_copy msg_copy_ngap_truncated()
{
  using rec = seams::msg_copy_record;
  ran_events_msg_copy m;
  m.fixed.interface      = rec::interface_ngap;
  m.fixed.direction      = rec::direction_outgoing;
  m.fixed.message_type   = rec::message_successful;
  m.fixed.procedure_code = 14;
  m.fixed.flags          = rec::flag_truncated;
  m.fixed.valid          = rec::valid_cu_cp_ue_index | rec::valid_gnb_cu_ue_f1ap_id | rec::valid_gnb_du_ue_f1ap_id |
                  rec::valid_amf_ue_ngap_id | rec::valid_ran_ue_ngap_id | rec::valid_gnb_cu_cp_ue_e1ap_id |
                  rec::valid_gnb_cu_up_ue_e1ap_id;
  m.fixed.message_bytes        = 9000;
  m.fixed.cu_cp_ue_index       = 0x100000002;
  m.fixed.gnb_cu_ue_f1ap_id    = 3;
  m.fixed.gnb_du_ue_f1ap_id    = 4000000001;
  m.fixed.amf_ue_ngap_id       = 0x0123456789;
  m.fixed.ran_ue_ngap_id       = 77;
  m.fixed.gnb_cu_cp_ue_e1ap_id = 41;
  m.fixed.gnb_cu_up_ue_e1ap_id = 4000000000;
  m.octets                     = {0x20, 0x0e, 0x00, 0x0f};
  return m;
}

/// Records of stream 20, which the Python decoder test reads back field by field.
inline std::vector<ran_events_record> golden_msg_copy_records()
{
  return {{header(), msg_copy_rrc()}, {header(), msg_copy_ngap_truncated()}};
}

constexpr const char* golden_msg_copy_hex =
    "00013000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c861b604005000000060000"
    "0000010000000246010000061dec89d057663000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b280100"
    "0000000000000c862f5f8901000e4023288000000001000000020003c0ee6b28010000000123456789004d0029c0ee6b28000004"
    "200e000f";

inline seams::pdcp_dl_record pdcp_dl_summary()
{
  seams::pdcp_dl_record r{};
  r.ue_index           = 70000;
  r.rb_id              = 2;
  r.rb_type            = seams::l2_rb_drb;
  r.mode               = seams::l2_mode_am;
  r.flags              = seams::pdcp_dl_record::flag_hol_valid | seams::pdcp_dl_record::flag_reestablished;
  r.window_us          = 10250;
  r.discard_timer_ms   = 100;
  r.nof_sdus           = 812;
  r.nof_dropped_sdus   = 3;
  r.sdu_bytes          = 1218000;
  r.nof_pdus           = 809;
  r.nof_retx_pdus      = 4;
  r.pdu_bytes          = 1222000;
  r.nof_control_pdus   = 1;
  r.nof_discarded_sdus = 5;
  r.discarded_bytes    = 7500;
  r.delay_max_us       = 2100;
  r.delay_sum_ns       = 48540000;
  r.delay_hist[0]      = 700;
  r.delay_hist[1]      = 100;
  r.delay_hist[5]      = 9;
  r.buffer_sdus        = 31;
  r.buffer_bytes       = 46500;
  r.hol_toa_ns         = 0x123456789abc;
  return r;
}

inline seams::pdcp_ul_record pdcp_ul_summary()
{
  seams::pdcp_ul_record r{};
  r.ue_index                = 70000;
  r.rb_id                   = 2;
  r.rb_type                 = seams::l2_rb_drb;
  r.mode                    = seams::l2_mode_um;
  r.flags                   = seams::pdcp_ul_record::flag_stopped;
  r.window_us               = 10100;
  r.nof_pdus                = 120;
  r.nof_control_pdus        = 2;
  r.pdu_bytes               = 60000;
  r.nof_sdus                = 118;
  r.sdu_bytes               = 59000;
  r.nof_dropped_pdus        = 1;
  r.nof_integrity_failures  = 0;
  r.nof_lost_pdus           = 1;
  r.nof_reordering_timeouts = 1;
  r.delay_max_us            = 20500;
  r.delay_sum_ns            = 31000000;
  r.delay_hist[0]           = 117;
  r.delay_hist[7]           = 1;
  return r;
}

inline seams::rlc_dl_record rlc_dl_lower_summary()
{
  seams::rlc_dl_record r{};
  r.du_ue_index   = 3;
  r.rb_id         = 1;
  r.rb_type       = seams::l2_rb_drb;
  r.mode          = seams::l2_mode_am;
  r.part          = seams::rlc_dl_record::part_lower;
  r.window_us     = 10020;
  r.nof_pdus      = 400;
  r.nof_retx_pdus = 6;
  r.pdu_bytes     = 610000;
  r.retx_bytes    = 9000;
  r.nof_status_tx = 2;
  r.nof_status_rx = 5;
  r.nof_sdus_sent = 398;
  r.nof_max_retx  = 0;
  r.delay_max_us  = 4800;
  r.delay_sum_ns  = 398000000;
  r.delay_hist[3] = 300;
  r.delay_hist[4] = 98;
  return r;
}

inline seams::rlc_ul_record rlc_ul_summary()
{
  seams::rlc_ul_record r{};
  r.du_ue_index        = 3;
  r.rb_id              = 1;
  r.rb_type            = seams::l2_rb_drb;
  r.mode               = seams::l2_mode_um;
  r.window_us          = 10003;
  r.nof_pdus           = 64;
  r.nof_control_pdus   = 0;
  r.pdu_bytes          = 32000;
  r.nof_sdus           = 60;
  r.sdu_bytes          = 31000;
  r.nof_lost_pdus      = 2;
  r.nof_malformed_pdus = 1;
  r.delay_max_us       = 900;
  r.delay_sum_ns       = 6000000;
  r.delay_hist[2]      = 60;
  return r;
}

inline seams::pdcp_event_record pdcp_event_discard()
{
  seams::pdcp_event_record r{};
  r.ue_index  = 70000;
  r.rb_id     = 2;
  r.rb_type   = seams::l2_rb_drb;
  r.direction = seams::pdcp_event_record::direction_dl;
  r.event     = seams::pdcp_event_record::event_discard;
  r.count     = 262150;
  r.bytes     = 4500;
  r.delay_us  = 100250;
  r.value     = 3;
  return r;
}

inline seams::rlc_event_record rlc_event_retx()
{
  seams::rlc_event_record r{};
  r.du_ue_index = 3;
  r.rb_id       = 1;
  r.rb_type     = seams::l2_rb_drb;
  r.mode        = seams::l2_mode_am;
  r.direction   = seams::rlc_event_record::direction_dl;
  r.event       = seams::rlc_event_record::event_pdu_retx;
  r.flags       = seams::rlc_event_record::flag_first_segment;
  r.sn          = 1029;
  r.bytes       = 1507;
  r.value       = 2;
  return r;
}

inline seams::bearer_identity_record bearer_identity_du_setup()
{
  seams::bearer_identity_record r{};
  r.source      = seams::bearer_identity_record::source_du;
  r.event       = seams::bearer_identity_record::event_setup;
  r.ue_index    = 3;
  r.drb_id      = 1;
  r.lcid        = 4;
  r.f1u_ul_teid = 0x10002;
  r.f1u_dl_teid = 0x20001;
  r.five_qi     = 9;
  r.sst         = 1;
  r.sd          = 0x123456;
  return r;
}

inline seams::bearer_identity_record bearer_identity_cu_up_setup()
{
  seams::bearer_identity_record r{};
  r.source      = seams::bearer_identity_record::source_cu_up;
  r.event       = seams::bearer_identity_record::event_setup;
  r.ue_index    = 70000;
  r.drb_id      = 1;
  r.lcid        = seams::bearer_identity_record::no_lcid;
  r.f1u_ul_teid = 0x10002;
  r.f1u_dl_teid = seams::bearer_identity_record::no_teid;
  r.five_qi     = 9;
  r.sst         = 1;
  r.sd          = seams::bearer_identity_record::no_sd;
  return r;
}

/// Slot clock of a cell on a synchronised host with a known TAI offset. The record header carries the slot and the
/// monotonic time, thus the body leaves them out.
inline seams::slot_clock_record slot_clock_synchronised()
{
  seams::slot_clock_record r{};
  r.slot_count    = 0x123456789;
  r.realtime_ns   = 1763000000123456789ULL;
  r.hyper_sfn     = 7;
  r.sync_flags    = 3;
  r.tai_ns        = 1763000037123456789ULL;
  r.max_error_us  = 12;
  r.timing_source = 1;
  return r;
}

/// Slot clock of a cell on a host whose clock no discipline holds.
inline seams::slot_clock_record slot_clock_free_running()
{
  seams::slot_clock_record r{};
  r.slot_count  = 20;
  r.realtime_ns = 1763000000000000000ULL;
  r.hyper_sfn   = 0;
  return r;
}

/// A slice allocation applied two slots after its target.
inline seams::slot_control_applied_record slot_control_missed()
{
  seams::slot_control_applied_record r{};
  r.request_id        = 0x0102030405060708ULL;
  r.slot_count        = 1002;
  r.target_slot_count = 1000;
  r.result            = 2;
  r.kind              = 1;
  r.client            = 3;
  r.hyper_sfn         = 5;
  return r;
}

/// A quiet window applied at its target by a submitter without a mailbox client.
inline seams::slot_control_applied_record slot_control_applied_quiet_window()
{
  seams::slot_control_applied_record r{};
  r.request_id        = 77;
  r.slot_count        = 4000;
  r.target_slot_count = 4000;
  r.result            = 0;
  r.kind              = 2;
  r.client            = 0xff;
  r.hyper_sfn         = 1;
  return r;
}

/// Records of streams 28 and 29, which the Python decoder test reads back field by field.
inline std::vector<ran_events_record> golden_slot_records()
{
  return {{header(), slot_clock_synchronised()},
          {header(), slot_clock_free_running()},
          {header(), slot_control_missed()},
          {header(), slot_control_applied_quiet_window()}};
}

constexpr const char* golden_slot_hex =
    "00033000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8e1e6000000001"
    "23456789000718776f28ca5f4d1518776f3167be7f15800c403000026002010011001300041861684accc3cd15000000e5f4"
    "c8f368c0ee6b2801000000000000000c8e14000000000000000014000018776f28c303800000300002600201001100130004"
    "1861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8f1d4001020304050607082000000000000003ea00"
    "000000000003e80005033000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b280100000000000000"
    "0c8f1c00000000000000004d010000000000000fa00000000000000fa00001";

/// Records of the streams from 14 on, which the Python decoder test reads back field by field. The octets of
/// \c golden_indication_hex do not change when a stream is appended.
inline std::vector<ran_events_record> golden_appended_records()
{
  return {{header(), sched_input_bsr()},
          {header(), sched_input_phr()},
          {header(), sched_input_dl_buffer_state()},
          {header(), sched_harq_retx()},
          {header(), sched_harq_feedback()},
          {header(), ue_lifecycle_creation()},
          {header(), ue_lifecycle_removal()},
          {header(), rrc_procedure_started()},
          {header(), rrc_procedure_completed()},
          {header(), ngap_procedure_started()},
          {header(), ngap_procedure_completed()},
          {header(), e1ap_bearer_started()},
          {header(), e1ap_bearer_completed()},
          {header(), pdcp_dl_summary()},
          {header(), pdcp_ul_summary()},
          {header(), rlc_dl_lower_summary()},
          {header(), rlc_ul_summary()},
          {header(), pdcp_event_discard()},
          {header(), rlc_event_retx()},
          {header(), bearer_identity_du_setup()},
          {header(), bearer_identity_cu_up_setup()}};
}

constexpr const char* golden_appended_hex =
    "00143000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c80116000000003"
    "4601260078280249f07000003000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b28010000000000"
    "00000c800f5fc08000034601000001007b7c96973000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee"
    "6b2801000000000000000c800b00318000030004800f12063000026002010011001300041861684accc3cd15000000e5f4c8"
    "f368c0ee6b2801000000000000000c811141000346010580021b0102400bb90104003000026002010011001300041861684a"
    "ccc3cd15000000e5f4c8f368c0ee6b2801000000000000000c81102a0003460105801b0102400bb904040830000260020100"
    "11001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c82084000034601000280300002600201"
    "0011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c820618000300020030000260020100"
    "11001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c830d000000000100000002460101f530"
    "00026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c83116500000001000000"
    "02460101f56012d6873000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c"
    "8414040000000001000000020000000123456789004d3000026002010011001300041861684accc3cd15000000e5f4c8f368"
    "c0ee6b2801000000000000000c8417648000000001000000020000000123456789004d1009c4300002600201001100130004"
    "1861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c850c00000000000100000002002930000260020100"
    "11001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8514728000000001000000020029c0ee"
    "6b28001003203000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c875a70"
    "011170400248280a006490032c00000000001295d000034003290004000000000012a570000100050000000000001d4c4008"
    "340000000002e4a9604002bc0064000000000000000900000000001f40b5a40000123456789abc3000026002010011001300"
    "041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8842400111704002282774407800020000000000"
    "00ea600076000000000000e67800010000000100014050140000000001d905c0007500000000000000000000000000013000"
    "026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c895200000340014a272400"
    "00000000000000000000000000000040019000060000000000094ed000000000000023280002000540018e00004012c00000"
    "000017b8ff8000000000000040012c00620000000000003000026002010011001300041861684accc3cd15000000e5f4c8f3"
    "68c0ee6b2801000000000000000c8a3d0000034001282713004000000000000000007d00003c000000000000791800020001"
    "40038400000000005b8d8000000000003c000000000000000000003000026002010011001300041861684accc3cd15000000"
    "e5f4c8f368c0ee6b2801000000000000000c8b144001117040020d000400064011948001879a000330000260020100110013"
    "00041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8c100000034001412404054005e30000000230"
    "00026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8d146800030104800100"
    "0280020001000980801234563000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b28010000000000"
    "00000c8d0e0080011170018001000200090080";

/// Indication that the Python decoder test reads back field by field.
inline std::vector<ran_events_record> golden_records()
{
  ran_events_record_header plain;
  plain.monotonic_ns = 5;
  plain.sequence     = 6;
  return {{header(), slice()},
          {header(), crc()},
          {plain, ue_identity()},
          {header(), ran_events_snapshot{snapshot(), true}}};
}

constexpr const char* golden_indication_hex =
    "00033000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c5000f110808000"
    "00ab0209040002000a0028000c000700333000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801"
    "000000000000000c2be06346010580210480ff002bc07fffff7e04c0fe00a104c0ff007d0000000000000000050006000000"
    "000000000003ff84050000000100000002460101f500f11000000000000019b00007000000000000019b004d000100033000"
    "026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c62000000000001e240403d"
    "b800330033001400104400f110808000000102000001000a0014001400100000f110008003010001000a0015001400100246"
    "0100000004001400020c1b01020300800104400bb902460200010004001480020c1b01020300000104400bb900027e000046"
    "01800186a04007d00f0201801b140480ff002b03c0fe010380ff01038002031c00014602800186a04007d00f0201700480ff"
    "002b03c0fe010380ff01";
constexpr const char* golden_subscription_hex = "7e000000460100014801f380";

} // namespace ocudu::dapp::e3::ran_events_vectors
