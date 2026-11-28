// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.
#include "pusch_inline_replacement.h"
#include <gtest/gtest.h>

using namespace ocudu;

TEST(pusch_inline_replacement, overwrite_permission_is_independent_of_status)
{
  for (auto status : {OCUDU_DAPP_OK_V1,
                      OCUDU_DAPP_BYPASS_V1,
                      OCUDU_DAPP_UNSUPPORTED_V1,
                      OCUDU_DAPP_INVALID_INPUT_V1,
                      OCUDU_DAPP_RESOURCE_V1,
                      OCUDU_DAPP_DEVICE_ERROR_V1,
                      OCUDU_DAPP_EXCEPTION_V1}) {
    for (bool fallback : {false, true}) {
      pusch_inline_replacement state;
      state.invoked({status, fallback});
      EXPECT_EQ(state.must_discard(), status != OCUDU_DAPP_OK_V1 && !fallback);
    }
  }
}

TEST(pusch_inline_replacement, selected_continuation_failure_forbids_overwrite)
{
  pusch_inline_replacement selected;
  selected.invoked({OCUDU_DAPP_OK_V1, false});
  EXPECT_FALSE(selected.must_discard());
  selected.continuation_failed();
  EXPECT_TRUE(selected.must_discard());
  pusch_inline_replacement declined;
  declined.invoked({OCUDU_DAPP_BYPASS_V1, true});
  declined.continuation_failed();
  EXPECT_FALSE(declined.must_discard());
  pusch_inline_replacement uncertain;
  uncertain.invoked({OCUDU_DAPP_DEVICE_ERROR_V1, false});
  uncertain.continuation_failed();
  EXPECT_TRUE(uncertain.must_discard());
}
