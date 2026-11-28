// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/cu_cp/cu_cp_types.h"
#include "ocudu/instrumentation/seams/seam_records.h"

namespace ocudu {
namespace ocucp {

/// Checks the two records that a completed NGAP procedure leaves in seam ngap.procedure.
inline void expect_ngap_procedure_records(const std::vector<seams::ngap_procedure_record>& records,
                                          size_t                                           first,
                                          uint8_t                                          procedure,
                                          uint8_t                                          outcome,
                                          cu_cp_ue_index_t                                 ue_index,
                                          uint64_t                                         amf_ue_id,
                                          uint64_t                                         ran_ue_id)
{
  using rec = seams::ngap_procedure_record;
  ASSERT_GE(records.size(), first + 2);
  EXPECT_EQ(records[first].procedure, procedure);
  EXPECT_EQ(records[first].event, rec::event_started);
  EXPECT_EQ(records[first].outcome, rec::outcome_none);
  EXPECT_EQ(records[first + 1].procedure, procedure);
  EXPECT_EQ(records[first + 1].event, rec::event_completed);
  EXPECT_EQ(records[first + 1].outcome, outcome);
  for (size_t i = first; i != first + 2; ++i) {
    EXPECT_EQ(records[i].cu_cp_ue_index, static_cast<uint64_t>(ue_index));
    EXPECT_EQ(records[i].amf_ue_ngap_id, amf_ue_id);
    EXPECT_EQ(records[i].ran_ue_ngap_id, ran_ue_id);
  }
}

} // namespace ocucp
} // namespace ocudu
