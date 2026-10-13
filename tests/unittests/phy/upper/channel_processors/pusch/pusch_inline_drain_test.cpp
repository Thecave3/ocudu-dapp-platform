// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "pusch_inline_drain.h"
#include <gtest/gtest.h>
#include <vector>

using namespace ocudu;

TEST(pusch_inline_drain, drains_every_distinct_stream_and_retains_failure)
{
  for (unsigned failed = 0; failed != 8; ++failed) {
    std::vector<unsigned> calls;
    const bool            complete = drain_inline_streams(std::array<unsigned, 3>{1, 2, 3}, [&](unsigned stream) {
      calls.push_back(stream);
      return (failed & (1U << (stream - 1))) == 0;
    });
    EXPECT_EQ(calls, (std::vector<unsigned>{1, 2, 3}));
    EXPECT_EQ(complete, failed == 0);
  }
  unsigned calls = 0;
  EXPECT_TRUE(drain_inline_streams(std::array<unsigned, 3>{1, 0, 1}, [&](unsigned stream) {
    EXPECT_EQ(stream, 1U);
    ++calls;
    return true;
  }));
  EXPECT_EQ(calls, 1U);
}
