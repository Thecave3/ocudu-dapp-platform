// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include <array>

namespace ocudu {

/// Exceptional path only. Drain every distinct producer/transfer stream, even if an earlier drain failed.
/// False does NOT authorize buffer release, pool reuse or a conventional overwrite.
template <typename Stream, typename Drain>
bool drain_inline_streams(const std::array<Stream, 3>& streams, Drain&& drain)
{
  bool complete = true;
  for (unsigned i = 0; i != streams.size(); ++i) {
    if (streams[i] == Stream{}) {
      continue;
    }
    bool duplicate = false;
    for (unsigned j = 0; j != i; ++j) {
      duplicate = duplicate || streams[j] == streams[i];
    }
    if (!duplicate) {
      complete = drain(streams[i]) && complete;
    }
  }
  return complete;
}
} // namespace ocudu
