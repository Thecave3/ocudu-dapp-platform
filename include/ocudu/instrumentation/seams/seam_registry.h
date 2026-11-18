// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <string_view>

namespace ocudu {
namespace seams {

/// \brief Host-side filter of a seam, evaluated before the copy.
///
/// A seam has one filter. Consumers that need different views filter the drained records further.
struct seam_filter {
  /// Cell to keep, or \c seam_point::none to keep all cells.
  uint16_t cell = seam_point::none;
  /// RNTI to keep, or \c seam_point::none to keep all RNTIs.
  uint16_t rnti = seam_point::none;
  /// Keeps one record out of this many. One keeps all records.
  uint32_t every_n = 1;
};

/// Visitor of the records drained from a seam. The header and the payload are valid during the call only.
class seam_record_visitor
{
public:
  virtual ~seam_record_visitor() = default;

  virtual void on_record(const seam_record_header& header, span<const uint8_t> payload) noexcept = 0;
};

/// \brief Process-wide registry of the seams.
///
/// The call sites of the seams are spread across the RAN, thus the registry is a process-wide object, as the loggers
/// and the tracers are. Every method is safe to call from any non-real-time thread.
class seam_registry
{
public:
  /// Returns the registry of the process.
  static seam_registry& instance() noexcept;

  /// Returns the static table of the seams, indexed by \c seam_id.
  static span<const seam_descriptor> descriptors() noexcept;

  /// Returns the descriptor of the seam with the given name, or nullptr if there is none.
  static const seam_descriptor* find(std::string_view name) noexcept;

  /// \brief Adds one subscriber to the seam and arms it.
  ///
  /// The first subscription allocates the ring of the seam. Returns false if the allocation fails.
  bool arm(seam_id id) noexcept;

  /// Removes one subscriber from the seam, and disarms it when none is left.
  void disarm(seam_id id) noexcept;

  /// Returns the number of subscribers of the seam.
  unsigned nof_subscribers(seam_id id) const noexcept;

  /// Sets the filter of the seam.
  void set_filter(seam_id id, const seam_filter& filter) noexcept;

  /// \brief Hands the pending records of the seam to the visitor, oldest first.
  ///
  /// A seam has one consumer at a time: a concurrent call for the same seam returns zero.
  /// \return The number of records visited.
  size_t drain(seam_id id, seam_record_visitor& visitor, size_t max_records = SIZE_MAX) noexcept;

  /// Returns the counters of the seam.
  seam_stats_record stats(seam_id id) const noexcept;

private:
  seam_registry()  = default;
  ~seam_registry() = default;
};

} // namespace seams
} // namespace ocudu
