// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../ue_context/e1ap_ue_ids.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <chrono>

namespace ocudu {
namespace ocucp {

/// \brief Start and completion of an E1AP bearer context procedure in the CU-CP, as records of seam \c e1ap.bearer.
///
/// A procedure holds one object. It calls \c started() behind \c OCUDU_SEAM when it begins and \c completed() where
/// it knows its outcome. A procedure that ends on another path is reported as failed when it is destroyed. The object
/// copies the identifiers of the UE at the start, so it reads nothing of the UE afterwards.
class e1ap_bearer_seam
{
public:
  explicit e1ap_bearer_seam(uint8_t procedure_) noexcept { record.procedure = procedure_; }
  e1ap_bearer_seam(const e1ap_bearer_seam&)            = delete;
  e1ap_bearer_seam& operator=(const e1ap_bearer_seam&) = delete;
  ~e1ap_bearer_seam() { completed(false); }

  /// Emits the record of the start of the procedure. Call it behind \c OCUDU_SEAM only.
  void started(const e1ap_ue_ids& ue_ids) noexcept
  {
    record.cu_cp_ue_index       = static_cast<uint64_t>(ue_ids.ue_index);
    record.gnb_cu_cp_ue_e1ap_id = static_cast<uint32_t>(ue_ids.cu_cp_ue_e1ap_id);
    record.flags                = 0;
    record.gnb_cu_up_ue_e1ap_id = 0;
    if (ue_ids.cu_up_ue_e1ap_id != gnb_cu_up_ue_e1ap_id_t::invalid) {
      record.flags |= seams::e1ap_bearer_record::flag_cu_up_ue_e1ap_id_valid;
      record.gnb_cu_up_ue_e1ap_id = static_cast<uint32_t>(ue_ids.cu_up_ue_e1ap_id);
    }
    record.event       = seams::e1ap_bearer_record::event_started;
    record.outcome     = seams::e1ap_bearer_record::outcome_none;
    record.duration_us = 0;
    start              = std::chrono::steady_clock::now();
    active             = true;
    seams::emit(record);
  }

  /// Emits the record of the end of a procedure whose start was reported. It does nothing otherwise.
  void completed(bool success) noexcept
  {
    if (OCUDU_UNLIKELY(active)) {
      active       = false;
      record.event = seams::e1ap_bearer_record::event_completed;
      record.outcome =
          success ? seams::e1ap_bearer_record::outcome_success : seams::e1ap_bearer_record::outcome_failure;
      record.duration_us = static_cast<uint32_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
      if (seams::armed(seams::seam_id::e1ap_bearer)) {
        seams::emit(record);
      }
    }
  }

private:
  seams::e1ap_bearer_record             record{};
  std::chrono::steady_clock::time_point start;
  bool                                  active = false;
};

} // namespace ocucp
} // namespace ocudu
