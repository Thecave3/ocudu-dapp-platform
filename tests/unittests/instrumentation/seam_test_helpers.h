// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_registry.h"
#include <cstring>
#include <gtest/gtest.h>
#include <vector>

namespace ocudu {
namespace seams {

/// \brief Arms one seam for the life of the object and collects its typed records.
///
/// The registry is a process-wide object, thus the constructor drops the records that earlier tests left.
template <typename Record>
class seam_collector final : public seam_record_visitor
{
public:
  seam_collector()
  {
    drain();
    headers.clear();
    records.clear();
    EXPECT_TRUE(seam_registry::instance().arm(Record::id));
  }

  ~seam_collector() override { seam_registry::instance().disarm(Record::id); }

  /// Moves the pending records of the seam into \c records and returns their number.
  size_t drain() { return seam_registry::instance().drain(Record::id, *this); }

  void on_record(const seam_record_header& header, span<const uint8_t> payload) noexcept override
  {
    Record record;
    ASSERT_EQ(payload.size(), sizeof(Record));
    std::memcpy(&record, payload.data(), sizeof(Record));
    headers.push_back(header);
    records.push_back(record);
  }

  std::vector<seam_record_header> headers;
  std::vector<Record>             records;
};

} // namespace seams
} // namespace ocudu
