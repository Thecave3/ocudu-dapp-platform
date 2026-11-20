// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ran/gtpu/gtpu_teid.h"
#include "ocudu/ran/qos/five_qi.h"
#include "ocudu/ran/rb_id.h"
#include "ocudu/ran/s_nssai.h"

namespace ocudu {
namespace seams {

/// Emits a record of seam \c bearer.identity. Call it behind \c OCUDU_SEAM(bearer_identity, ...).
inline void emit_bearer_identity(uint8_t          source,
                                 uint8_t          event,
                                 uint32_t         ue_index,
                                 drb_id_t         drb_id,
                                 uint8_t          lcid,
                                 gtpu_teid_t      f1u_ul_teid,
                                 uint32_t         f1u_dl_teid,
                                 five_qi_t        five_qi,
                                 const s_nssai_t& s_nssai) noexcept
{
  bearer_identity_record record = {};
  record.source                 = source;
  record.event                  = event;
  record.drb_id                 = static_cast<uint8_t>(drb_id);
  record.lcid                   = lcid;
  record.ue_index               = ue_index;
  record.f1u_ul_teid            = f1u_ul_teid.value();
  record.f1u_dl_teid            = f1u_dl_teid;
  record.five_qi                = static_cast<uint16_t>(five_qi);
  record.sst                    = s_nssai.sst.value();
  record.sd                     = s_nssai.sd.value();
  emit(record);
}

} // namespace seams
} // namespace ocudu
