// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_registry.h"
#include <algorithm>
#include <cstring>
#include <gtest/gtest.h>
#include <memory>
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

/// \brief Arms seam msg.copy for the life of the object and collects its records, whose length varies.
///
/// A record keeps its fixed part and the octets that the registry copied; the rest of \c message is zero.
class msg_copy_collector final : public seam_record_visitor
{
public:
  msg_copy_collector()
  {
    drain();
    headers.clear();
    records.clear();
    EXPECT_TRUE(seam_registry::instance().arm(seam_id::msg_copy));
  }

  ~msg_copy_collector() override { seam_registry::instance().disarm(seam_id::msg_copy); }

  /// Moves the pending records of the seam into \c records and returns their number.
  size_t drain() { return seam_registry::instance().drain(seam_id::msg_copy, *this); }

  void on_record(const seam_record_header& header, span<const uint8_t> payload) noexcept override
  {
    ASSERT_GE(payload.size(), msg_copy_record::fixed_bytes);
    auto record = std::make_unique<msg_copy_record>();
    std::memset(record.get(), 0, sizeof(msg_copy_record));
    std::memcpy(record.get(), payload.data(), payload.size());
    EXPECT_EQ(payload.size(), msg_copy_record::fixed_bytes + record->copied_bytes);
    headers.push_back(header);
    records.push_back(std::move(record));
  }

  /// Returns the octets of a record.
  static std::vector<uint8_t> octets(const msg_copy_record& record)
  {
    return {record.message, record.message + record.copied_bytes};
  }

  /// Returns the records of one interface.
  std::vector<const msg_copy_record*> of_interface(uint8_t interface) const
  {
    std::vector<const msg_copy_record*> result;
    for (const auto& record : records) {
      if (record->interface == interface) {
        result.push_back(record.get());
      }
    }
    return result;
  }

  std::vector<seam_record_header>               headers;
  std::vector<std::unique_ptr<msg_copy_record>> records;
};

} // namespace seams
} // namespace ocudu
