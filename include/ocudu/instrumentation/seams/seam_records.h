// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam.h"
#include <cstdint>

namespace ocudu {
namespace seams {

/// \brief Header that the registry prepends to every record.
///
/// Records are plain data with a versioned layout, see \c seam_descriptor::record_version. They never hold pointers nor
/// types of the RAN, thus a refactor of the RAN does not change them.
struct seam_record_header {
  /// Flag of \c flags: the record holds a valid SFN, slot and numerology.
  static constexpr uint8_t flag_has_slot = 1U << 0U;

  /// Monotonic time at which the record was taken, in nanoseconds.
  uint64_t monotonic_ns;
  /// Position of the record in its seam, starting at zero. It wraps at 2^32.
  uint32_t sequence;
  /// Value of the \c seam_id.
  uint16_t seam;
  /// Size of the payload that follows in bytes.
  uint16_t payload_bytes;
  /// Cell index within the DU, or \c seam_point::none.
  uint16_t cell;
  /// RNTI that the record refers to, or \c seam_point::none.
  uint16_t rnti;
  uint16_t sfn;
  uint16_t slot;
  uint8_t  numerology;
  uint8_t  flags;
  uint8_t  reserved[6];
};
static_assert(sizeof(seam_record_header) == 32, "Unexpected seam record header layout");

/// Number of buckets of the copy-time histogram of a seam.
constexpr unsigned nof_copy_time_buckets = 8;

/// \brief Upper bounds in nanoseconds of the first buckets of the copy-time histogram. The last bucket is unbounded.
constexpr uint32_t copy_time_bucket_bounds_ns[nof_copy_time_buckets - 1] = {32, 64, 128, 256, 512, 1024, 4096};

/// \brief Record of seam \c seam.stats: counters of one seam since the process started.
///
/// Counterpart of the periodic statistics report of the hook frameworks that inspired the seam catalogue.
struct seam_stats_record {
  static constexpr seam_id id = seam_id::seam_stats;

  /// Value of the \c seam_id that the counters belong to.
  uint16_t seam;
  /// Number of consumers that subscribe to the seam.
  uint16_t nof_subscribers;
  uint32_t reserved;
  /// Records offered by the call site while the seam was armed.
  uint64_t hits;
  /// Records rejected by the filter of the seam.
  uint64_t filtered;
  /// Records copied into the ring.
  uint64_t emitted;
  /// Records lost because the ring was full.
  uint64_t dropped;
  /// Number of copies whose duration was sampled.
  uint64_t copy_samples;
  /// Sum of the sampled copy durations in nanoseconds.
  uint64_t copy_sum_ns;
  /// Longest sampled copy in nanoseconds.
  uint32_t copy_max_ns;
  /// Histogram of the sampled copy durations, see \c copy_time_bucket_bounds_ns.
  uint32_t copy_hist[nof_copy_time_buckets];
};

/// \brief Record of seam \c slot.clock: the scheduler of a cell starts to decide a slot.
///
/// The slot is ahead of the slot on the air by the processing delay of the cell.
struct slot_clock_record {
  static constexpr seam_id id = seam_id::slot_clock;

  /// Number of slots that the scheduler ran or skipped for the cell before this one. It never wraps.
  uint64_t slot_count;
  /// Monotonic time at the start of the decision, in nanoseconds.
  uint64_t monotonic_ns;
  /// Wall-clock time at the start of the decision, in nanoseconds since the Unix epoch.
  uint64_t realtime_ns;
  uint16_t hyper_sfn;
  uint16_t sfn;
  uint16_t slot;
  uint8_t  numerology;
  uint8_t  reserved;
};

/// \brief Record of seam \c slot.control_applied: the scheduler of a cell acted on a slot-targeted control.
///
/// The header of the record carries the cell and the slot at which the scheduler acted.
struct slot_control_applied_record {
  static constexpr seam_id id = seam_id::slot_control_applied;

  /// Identifier that the submitter gave the control.
  uint64_t request_id;
  /// Count of the slot at which the scheduler acted, as in \c slot_clock_record::slot_count.
  uint64_t slot_count;
  /// Count of the slot that the control targeted.
  uint64_t target_slot_count;
  /// Monotonic time of the start of the decision of the slot, in nanoseconds.
  uint64_t monotonic_ns;
  /// Result: 0 applied, 1 applied partially, 2 target slot missed, 3 reverted, 4 superseded, 5 discarded.
  uint8_t result;
  /// Kind of the control: 1 slice allocation.
  uint8_t kind;
  /// Handle of the submitter, or 0xff.
  uint8_t  client;
  uint8_t  reserved;
  uint16_t hyper_sfn;
  uint16_t reserved2;
};

} // namespace seams
} // namespace ocudu
