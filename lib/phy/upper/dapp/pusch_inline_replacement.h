// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.
#pragma once

#include "ocudu/dapp/runtime/native_worker.h"

namespace ocudu {
/// Tracks the selected replacement's overwrite permission, independently of whether usable output exists.
class pusch_inline_replacement
{
public:
  void invoked(const dapp::native_invocation_result& result) noexcept
  {
    selected  = result.status == OCUDU_DAPP_OK_V1 && !result.invoke_fallback;
    forbidden = !selected && !result.invoke_fallback;
  }
  void continuation_failed() noexcept
  {
    // A selected module may already be writing symbols/LLRs or feeding a diagnostic side stream.
    forbidden = forbidden || selected;
  }
  bool must_discard() const noexcept { return forbidden; }

private:
  bool selected{}, forbidden{};
};

} // namespace ocudu
