// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu::dapp::e3 {

struct e3_shared_region_config {
  /// Key of the region on the data channel: 1 to 63 characters of [A-Za-z0-9_.-].
  std::string name;
  /// Largest tensor one row can hold.
  uint64_t row_payload_bytes{};
  uint16_t nof_rows{4};
  /// Shortest time for which a committed row keeps its bytes. Zero gives no such guarantee.
  std::chrono::microseconds row_retention{0};
};

/// Where one written tensor landed.
struct e3_shared_region_write {
  uint16_t row_index{};
  uint64_t byte_offset{};
  uint64_t generation{};
  uint64_t byte_length{};
  /// Realtime clock value in nanoseconds until which the row keeps these bytes. Absent without a row retention.
  std::optional<uint64_t> lease_expiry_ns;
};

/// \brief Writer side of a by-reference E3AP region (see shared_region_layout.h).
///
/// The region is an anonymous memory file. It is sealed against resizing and against new writable mappings once the
/// writer has mapped it, so that a consumer that holds its descriptor can read it and nothing else. Single writer; rows
/// are used round-robin. Reads never block the writer.
class e3_shared_region
{
public:
  static std::pair<std::unique_ptr<e3_shared_region>, std::string>
  create(const e3_shared_region_config& config) noexcept;

  ~e3_shared_region();
  e3_shared_region(const e3_shared_region&)            = delete;
  e3_shared_region& operator=(const e3_shared_region&) = delete;

  /// Copies one tensor into the next row and publishes it. Returns nothing when
  /// the tensor does not fit a row.
  std::optional<e3_shared_region_write> write(uint64_t                   sequence,
                                              uint64_t                   route_epoch,
                                              uint16_t                   telemetry_id,
                                              uint16_t                   cell_id,
                                              ocudu::span<const uint8_t> tensor) noexcept;

  /// Incremental write: \ref begin claims the next row for \c byte_length
  /// bytes (false when it does not fit), \ref append copies chunks straight
  /// into it as they arrive from the store, \ref commit publishes the row once
  /// every byte is in place, and \ref abort releases a partially written row.
  bool                                  begin(uint64_t sequence,
                                              uint64_t route_epoch,
                                              uint16_t telemetry_id,
                                              uint16_t cell_id,
                                              uint64_t byte_length) noexcept;
  bool                                  append(ocudu::span<const uint8_t> bytes) noexcept;
  std::optional<e3_shared_region_write> commit() noexcept;
  void                                  abort() noexcept;
  bool                                  writing() const noexcept { return in_progress; }

  /// The bytes of a committed row (valid until the row is reused).
  ocudu::span<const uint8_t> bytes_of(const e3_shared_region_write& written) const noexcept;

  /// Descriptor advertised in the subscription response.
  e3ap_shared_region descriptor() const noexcept;
  const std::string& name() const noexcept { return config.name; }
  /// Size of the region in bytes.
  uint64_t size() const noexcept { return bytes; }

  /// \brief Returns the descriptor of the region that consumers receive.
  ///
  /// It is open for reading only and the seals of the region refuse a writable mapping of it. The region owns it.
  int consumer_descriptor() const noexcept;

  /// Returns the index of the row that the next write takes.
  uint16_t next_row_index() const noexcept { return next_row; }

  /// Returns false while the row that the next write takes is within its retention.
  bool next_row_free() const noexcept;

  /// \brief Ends the region for its readers.
  ///
  /// Every row takes a generation that names no object and stays odd, so a reader that still maps the region discards
  /// whatever it copies. Nothing can be written afterwards.
  void retire() noexcept;

private:
  e3_shared_region(e3_shared_region_config config_, int fd_, void* base_, uint64_t bytes_) noexcept;

  e3_shared_region_config config;
  int                     fd{-1};
  uint8_t*                base{};
  uint64_t                bytes{};
  uint64_t                row_bytes{};
  uint16_t                next_row{};
  uint64_t                generation{};
  bool                    in_progress{};
  uint16_t                writing_row{};
  uint64_t                writing_length{};
  uint64_t                cursor{};
  bool                    retired{};
  /// Monotonic time of the last commit of each row, in nanoseconds.
  std::vector<uint64_t> committed_ns;
};

} // namespace ocudu::dapp::e3
