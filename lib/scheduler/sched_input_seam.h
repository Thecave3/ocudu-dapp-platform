// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/scheduler/scheduler_configurator.h"
#include "ocudu/scheduler/scheduler_dl_buffer_state_indication_handler.h"
#include "ocudu/scheduler/scheduler_feedback_handler.h"

namespace ocudu {

// Emitters of the seams at the entry points of the scheduler. Those of seam \c sched.input, one per indication that the
// MAC hands to the scheduler. They run on the thread of the caller, build the record on the stack and copy it. Call
// them behind \c OCUDU_SEAM only.

inline void emit_sched_input_seam(const ul_bsr_indication_message& bsr) noexcept
{
  seams::sched_input_record record{};
  record.du_ue_index = static_cast<uint16_t>(bsr.ue_index);
  record.rnti        = static_cast<uint16_t>(bsr.crnti);
  record.kind        = seams::sched_input_record::kind_ul_bsr;
  record.bsr_format  = static_cast<uint8_t>(bsr.type);
  // At most one report per logical channel group.
  for (const ul_bsr_lcg_report& lcg : bsr.reported_lcgs) {
    if (lcg.lcg_id < seams::sched_input_record::nof_lcgs) {
      record.lcg_bitmap |= static_cast<uint8_t>(1U << lcg.lcg_id);
      record.lcg_buffer_bytes[lcg.lcg_id] = lcg.nof_bytes;
    }
  }
  seams::emit(record, seams::make_seam_point(bsr.cell_index, {}, bsr.crnti));
}

inline void emit_sched_input_seam(const ul_phr_indication_message& phr_ind) noexcept
{
  seams::sched_input_record record{};
  record.du_ue_index                       = static_cast<uint16_t>(phr_ind.ue_index);
  record.rnti                              = static_cast<uint16_t>(phr_ind.rnti);
  record.kind                              = seams::sched_input_record::kind_ul_phr;
  const span<const cell_ph_report> entries = phr_ind.phr.get_phr();
  record.nof_ph_entries                    = static_cast<uint8_t>(entries.size());
  if (not entries.empty()) {
    const cell_ph_report& first = entries.front();
    record.ph_type              = static_cast<uint8_t>(first.ph_type);
    record.serv_cell_index      = static_cast<uint8_t>(first.serv_cell_id);
    record.ph_db_min            = static_cast<int8_t>(first.ph.start());
    record.ph_db_max            = static_cast<int8_t>(first.ph.stop());
    if (first.p_cmax.has_value()) {
      record.flags |= seams::sched_input_record::flag_p_cmax_valid;
      record.p_cmax_dbm_min = static_cast<int8_t>(first.p_cmax->start());
      record.p_cmax_dbm_max = static_cast<int8_t>(first.p_cmax->stop());
    }
    if (entries.size() > 1) {
      record.flags |= seams::sched_input_record::flag_ph_truncated;
    }
  }
  seams::emit(record, seams::make_seam_point(phr_ind.cell_index, phr_ind.slot_rx, phr_ind.rnti));
}

inline void emit_sched_input_seam(const ul_ta_report_indication_message& ta_report) noexcept
{
  seams::sched_input_record record{};
  record.du_ue_index = static_cast<uint16_t>(ta_report.ue_index);
  record.rnti        = static_cast<uint16_t>(ta_report.rnti);
  record.kind        = seams::sched_input_record::kind_ul_ta_report;
  record.ul_ta_us    = static_cast<uint32_t>(ta_report.ul_ta.count());
  seams::emit(record, seams::make_seam_point(ta_report.cell_index, ta_report.slot_rx, ta_report.rnti));
}

inline void emit_sched_input_seam(du_cell_index_t pcell_index, const dl_buffer_state_indication_message& bs) noexcept
{
  seams::sched_input_record record{};
  record.du_ue_index     = static_cast<uint16_t>(bs.ue_index);
  record.rnti            = seams::sched_input_record::no_rnti;
  record.kind            = seams::sched_input_record::kind_dl_buffer_state;
  record.lcid            = static_cast<uint8_t>(bs.lcid);
  record.dl_buffer_bytes = bs.bs;
  seams::emit(record, seams::make_seam_point(pcell_index, {}));
}

inline void emit_sched_input_seam(du_cell_index_t pcell_index, const dl_mac_ce_indication& mac_ce) noexcept
{
  seams::sched_input_record record{};
  record.du_ue_index = static_cast<uint16_t>(mac_ce.ue_index);
  record.rnti        = seams::sched_input_record::no_rnti;
  record.kind        = seams::sched_input_record::kind_dl_mac_ce;
  record.lcid        = static_cast<uint8_t>(mac_ce.ce_lcid.value());
  seams::emit(record, seams::make_seam_point(pcell_index, {}));
}

inline void emit_sched_input_seam(du_cell_index_t pcell_index, du_ue_index_t ue_index) noexcept
{
  seams::sched_input_record record{};
  record.du_ue_index = static_cast<uint16_t>(ue_index);
  record.rnti        = seams::sched_input_record::no_rnti;
  record.kind        = seams::sched_input_record::kind_crnti_ce;
  seams::emit(record, seams::make_seam_point(pcell_index, {}));
}

// Emitters of seam \c ue.lifecycle, for the requests that the scheduler accepted.

inline void emit_ue_lifecycle_seam(uint8_t         event,
                                   du_cell_index_t pcell_index,
                                   du_ue_index_t   ue_index,
                                   rnti_t          crnti = rnti_t::INVALID_RNTI,
                                   uint8_t         flags = 0) noexcept
{
  seams::ue_lifecycle_record record{};
  record.du_ue_index = static_cast<uint16_t>(ue_index);
  record.crnti = crnti != rnti_t::INVALID_RNTI ? static_cast<uint16_t>(crnti) : seams::ue_lifecycle_record::no_rnti;
  record.pcell_index = static_cast<uint16_t>(pcell_index);
  record.event       = event;
  record.flags       = flags;
  seams::emit(record, seams::make_seam_point(pcell_index, {}, crnti));
}

inline void emit_ue_lifecycle_seam(du_cell_index_t pcell_index, const sched_ue_creation_request_message& req) noexcept
{
  using rec           = seams::ue_lifecycle_record;
  const uint8_t flags = static_cast<uint8_t>((req.starts_in_fallback ? rec::flag_starts_in_fallback : 0U) |
                                             (req.cfra_enabled ? rec::flag_cfra : 0U));
  emit_ue_lifecycle_seam(rec::event_creation, pcell_index, req.ue_index, req.crnti, flags);
}

inline void emit_ue_lifecycle_seam(du_cell_index_t pcell_index, const sched_ue_reconfiguration_message& req) noexcept
{
  emit_ue_lifecycle_seam(seams::ue_lifecycle_record::event_reconfiguration, pcell_index, req.ue_index, req.crnti);
}

} // namespace ocudu
