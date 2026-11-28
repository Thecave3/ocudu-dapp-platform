// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../rrc_ue_context.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <chrono>

namespace ocudu {
namespace ocucp {

/// \brief Start and completion of an RRC procedure of a UE, as records of seam \c rrc.procedure.
///
/// A procedure holds one object. It calls \c started() behind \c OCUDU_SEAM when it begins and \c completed() where
/// it knows its outcome. A procedure that ends on another path is reported as failed when it is destroyed. The object
/// copies the identity of the UE at the start, so it reads nothing of the UE afterwards.
class rrc_procedure_seam
{
public:
  explicit rrc_procedure_seam(uint8_t procedure_) noexcept { record.procedure = procedure_; }
  rrc_procedure_seam(const rrc_procedure_seam&)            = delete;
  rrc_procedure_seam& operator=(const rrc_procedure_seam&) = delete;
  ~rrc_procedure_seam() { completed(false); }

  /// Emits the record of the start of the procedure. Call it behind \c OCUDU_SEAM only.
  void started(const rrc_ue_context_t& context) noexcept
  {
    record.cu_cp_ue_index = static_cast<uint64_t>(context.ue_index);
    record.crnti          = static_cast<uint16_t>(context.c_rnti);
    record.pci            = static_cast<uint16_t>(context.cell.pci);
    record.event          = seams::rrc_procedure_record::event_started;
    record.outcome        = seams::rrc_procedure_record::outcome_none;
    record.duration_us    = 0;
    start                 = std::chrono::steady_clock::now();
    active                = true;
    seams::emit(record, where());
  }

  /// Emits the record of the end of a procedure whose start was reported. It does nothing otherwise.
  void completed(bool success) noexcept
  {
    if (OCUDU_UNLIKELY(active)) {
      active       = false;
      record.event = seams::rrc_procedure_record::event_completed;
      record.outcome =
          success ? seams::rrc_procedure_record::outcome_success : seams::rrc_procedure_record::outcome_failure;
      record.duration_us = static_cast<uint32_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
      if (seams::armed(seams::seam_id::rrc_procedure)) {
        seams::emit(record, where());
      }
    }
  }

private:
  seams::seam_point where() const noexcept
  {
    seams::seam_point point;
    point.rnti = record.crnti;
    return point;
  }

  seams::rrc_procedure_record           record{};
  std::chrono::steady_clock::time_point start;
  bool                                  active = false;
};

/// Emits the record of an RRC Release message of seam \c rrc.procedure. Call it behind \c OCUDU_SEAM only.
inline void emit_rrc_release_seam(const rrc_ue_context_t& context) noexcept
{
  rrc_procedure_seam release(seams::rrc_procedure_record::procedure_release);
  release.started(context);
  release.completed(true);
}

} // namespace ocucp
} // namespace ocudu
