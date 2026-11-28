// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/scheduler/slot_control/host_time_sync.h"
#include "lib/scheduler/slot_control/slot_control_plane_impl.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include <cstring>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

using namespace ocudu;

namespace {

std::chrono::steady_clock::time_point now()
{
  return std::chrono::steady_clock::now();
}

/// Handler of a cell that receives no actuation.
struct no_actuation_handler final : slot_actuation_handler {
  slot_actuation_result apply(const slot_actuation&) noexcept override { return slot_actuation_result::applied; }
  void                  capture(slot_actuation_kind, slot_actuation&) noexcept override {}
} no_actuation;

struct clock_record_collector final : seams::seam_record_visitor {
  void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
  {
    seams::slot_clock_record record;
    ASSERT_EQ(payload.size(), sizeof(record));
    std::memcpy(&record, payload.data(), sizeof(record));
    headers.push_back(header);
    records.push_back(record);
  }
  std::vector<seams::seam_record_header> headers;
  std::vector<seams::slot_clock_record>  records;
};

TEST(slot_control_plane_test, cells_are_created_on_first_use_and_kept)
{
  auto plane = create_slot_control_plane();
  ASSERT_NE(plane, nullptr);
  slot_cell_control* first = plane->cell(to_du_cell_index(0));
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(plane->cell(to_du_cell_index(0)), first);
  EXPECT_NE(plane->cell(to_du_cell_index(1)), first);
  EXPECT_EQ(plane->cell(INVALID_DU_CELL_INDEX), nullptr);
}

TEST(slot_cell_control_test, clock_is_unavailable_before_the_first_slot)
{
  slot_cell_control_impl control(to_du_cell_index(0));
  slot_clock_reading     reading;
  EXPECT_FALSE(control.read_clock(reading));
}

TEST(slot_cell_control_test, clock_follows_the_scheduler_and_counts_skipped_slots)
{
  slot_cell_control_impl control(to_du_cell_index(2));
  slot_point_extended    slot{slot_point{1, 1023, 18}, 5};

  const auto start = now();
  control.on_slot_start(slot, start, no_actuation);
  slot_clock_reading reading;
  ASSERT_TRUE(control.read_clock(reading));
  EXPECT_EQ(reading.slot.hyper_sfn, 5U);
  EXPECT_EQ(reading.slot.sfn, 1023U);
  EXPECT_EQ(reading.slot.slot, 18U);
  EXPECT_EQ(reading.slot.numerology, 1U);
  EXPECT_EQ(reading.slot_count, 0U);
  EXPECT_EQ(reading.monotonic_ns, static_cast<uint64_t>(start.time_since_epoch().count()));
  EXPECT_EQ(to_slot_point_extended(reading.slot), slot);

  // The wall-clock time of the slot is within a second of the wall clock read now.
  const uint64_t wall_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  EXPECT_LE(reading.realtime_ns, wall_ns);
  EXPECT_GT(reading.realtime_ns + 1000000000ULL, wall_ns);

  // The next slot wraps the SFN into the next hyper frame.
  ++slot;
  ++slot;
  control.on_slot_start(slot, now(), no_actuation);
  ASSERT_TRUE(control.read_clock(reading));
  EXPECT_EQ(reading.slot.hyper_sfn, 6U);
  EXPECT_EQ(reading.slot.sfn, 0U);
  EXPECT_EQ(reading.slot.slot, 0U);
  EXPECT_EQ(reading.slot_count, 2U);

  // Three slots skipped.
  slot += 4;
  control.on_slot_start(slot, now(), no_actuation);
  ASSERT_TRUE(control.read_clock(reading));
  EXPECT_EQ(reading.slot_count, 6U);
}

TEST(slot_cell_control_test, slot_clock_seam_emits_one_record_per_slot_while_armed)
{
  seams::seam_registry&  registry = seams::seam_registry::instance();
  clock_record_collector collector;
  registry.drain(seams::seam_id::slot_clock, collector);
  collector = {};

  slot_cell_control_impl control(to_du_cell_index(3));
  slot_point_extended    slot{slot_point{1, 10, 0}, 0};
  control.on_slot_start(slot, now(), no_actuation);
  EXPECT_EQ(registry.drain(seams::seam_id::slot_clock, collector), 0U) << "An unarmed seam emits nothing";

  ASSERT_TRUE(registry.arm(seams::seam_id::slot_clock));
  for (unsigned i = 0; i != 3; ++i) {
    ++slot;
    control.on_slot_start(slot, now(), no_actuation);
  }
  registry.disarm(seams::seam_id::slot_clock);
  ++slot;
  control.on_slot_start(slot, now(), no_actuation);

  ASSERT_EQ(registry.drain(seams::seam_id::slot_clock, collector), 3U);
  for (unsigned i = 0; i != 3; ++i) {
    EXPECT_EQ(collector.headers[i].cell, 3U);
    EXPECT_EQ(collector.headers[i].sfn, 10U);
    EXPECT_EQ(collector.headers[i].slot, i + 1);
    EXPECT_EQ(collector.headers[i].flags, seams::seam_record_header::flag_has_slot);
    EXPECT_EQ(collector.records[i].slot_count, i + 1);
    EXPECT_EQ(collector.records[i].sfn, 10U);
    EXPECT_EQ(collector.records[i].slot, i + 1);
    EXPECT_EQ(collector.records[i].numerology, 1U);
    EXPECT_NE(collector.records[i].realtime_ns, 0U);
  }
}

TEST(slot_cell_control_test, an_unsynchronised_host_clock_gives_no_tai)
{
  host_time_sync::set_for_test(host_time_sync_state{false, true, 37, 0});
  slot_cell_control_impl control(to_du_cell_index(0));
  control.on_slot_start(slot_point_extended{slot_point{1, 3, 4}, 0}, now(), no_actuation);
  slot_clock_reading reading;
  ASSERT_TRUE(control.read_clock(reading));
  EXPECT_EQ(reading.sync_flags, slot_clock_sync::tai_known);
  EXPECT_EQ(reading.tai_ns, 0U) << "TAI is stated only for a synchronised clock";
  EXPECT_EQ(reading.timing_source, slot_timing_source::radio);
  EXPECT_NE(reading.realtime_ns, 0U);

  // A synchronised clock without a known TAI offset is flagged as such and has no TAI either.
  host_time_sync::set_for_test(host_time_sync_state{true, false, 0, 120});
  ASSERT_TRUE(control.read_clock(reading));
  EXPECT_EQ(reading.sync_flags, slot_clock_sync::synchronised);
  EXPECT_EQ(reading.tai_ns, 0U);
  EXPECT_EQ(reading.max_error_us, 120U);
  host_time_sync::clear_test_state();
}

TEST(slot_cell_control_test, a_synchronised_host_clock_states_tai_and_the_timing_source)
{
  host_time_sync::set_for_test(host_time_sync_state{true, true, 37, 5});
  slot_cell_control_impl control(to_du_cell_index(1));
  control.set_timing_source(slot_timing_source::host_clock_gps_epoch);
  control.on_slot_start(slot_point_extended{slot_point{1, 3, 4}, 0}, now(), no_actuation);
  slot_clock_reading reading;
  ASSERT_TRUE(control.read_clock(reading));
  EXPECT_EQ(reading.sync_flags, slot_clock_sync::synchronised | slot_clock_sync::tai_known);
  EXPECT_EQ(reading.tai_ns, reading.realtime_ns + 37'000'000'000ULL);
  EXPECT_EQ(reading.max_error_us, 5U);
  EXPECT_EQ(reading.timing_source, slot_timing_source::host_clock_gps_epoch);

  // The seam record carries the same time reference.
  seams::seam_registry&  registry = seams::seam_registry::instance();
  clock_record_collector collector;
  registry.drain(seams::seam_id::slot_clock, collector);
  collector = {};
  ASSERT_TRUE(registry.arm(seams::seam_id::slot_clock));
  control.on_slot_start(slot_point_extended{slot_point{1, 3, 5}, 0}, now(), no_actuation);
  registry.disarm(seams::seam_id::slot_clock);
  ASSERT_EQ(registry.drain(seams::seam_id::slot_clock, collector), 1U);
  const seams::slot_clock_record& record = collector.records[0];
  EXPECT_EQ(record.sync_flags, 3U);
  EXPECT_EQ(record.tai_ns, record.realtime_ns + 37'000'000'000ULL);
  EXPECT_EQ(record.max_error_us, 5U);
  EXPECT_EQ(record.timing_source, 1U);
  host_time_sync::clear_test_state();
}

TEST(slot_cell_control_test, the_kernel_states_no_tai_offset_or_a_plausible_one)
{
  host_time_sync::clear_test_state();
  host_time_sync::refresh();
  const host_time_sync_state kernel = host_time_sync::load();
  // Whatever the host, a TAI offset is either unknown or a plausible number of leap seconds.
  if (kernel.tai_known) {
    EXPECT_GE(kernel.tai_offset_s, 10);
    EXPECT_LT(kernel.tai_offset_s, 100);
  } else {
    EXPECT_EQ(kernel.tai_offset_s, 0);
  }
  host_time_sync::clear_test_state();
}

TEST(slot_cell_control_test, snapshot_readers_arm_the_writer)
{
  slot_cell_control_impl control(to_du_cell_index(0));
  EXPECT_FALSE(control.snapshot_armed());
  control.subscribe_snapshot();
  control.subscribe_snapshot();
  EXPECT_TRUE(control.snapshot_armed());
  control.unsubscribe_snapshot();
  EXPECT_TRUE(control.snapshot_armed());
  control.unsubscribe_snapshot();
  EXPECT_FALSE(control.snapshot_armed());
  // An unbalanced release is ignored.
  control.unsubscribe_snapshot();
  EXPECT_FALSE(control.snapshot_armed());
}

TEST(slot_cell_control_test, the_writer_writes_the_highest_level_that_a_reader_needs)
{
  slot_cell_control_impl control(to_du_cell_index(0));
  control.subscribe_snapshot(slot_snapshot_detail::summary);
  EXPECT_TRUE(control.snapshot_armed());
  EXPECT_EQ(control.snapshot_detail(), slot_snapshot_detail::summary);
  control.subscribe_snapshot(slot_snapshot_detail::grants);
  EXPECT_EQ(control.snapshot_detail(), slot_snapshot_detail::grants);
  // A reader without a level needs the full snapshot.
  control.subscribe_snapshot();
  EXPECT_EQ(control.snapshot_detail(), slot_snapshot_detail::full);
  control.unsubscribe_snapshot();
  EXPECT_EQ(control.snapshot_detail(), slot_snapshot_detail::grants);
  control.unsubscribe_snapshot(slot_snapshot_detail::grants);
  EXPECT_EQ(control.snapshot_detail(), slot_snapshot_detail::summary);
  EXPECT_TRUE(control.snapshot_armed());
  control.unsubscribe_snapshot(slot_snapshot_detail::summary);
  EXPECT_FALSE(control.snapshot_armed());
  // An unbalanced release of a level is ignored.
  control.unsubscribe_snapshot(slot_snapshot_detail::grants);
  EXPECT_FALSE(control.snapshot_armed());
  control.subscribe_snapshot(slot_snapshot_detail::summary);
  EXPECT_EQ(control.snapshot_detail(), slot_snapshot_detail::summary);
}

// A reader subscribes on its own thread while the scheduler checks every slot whether the snapshot is armed: the
// first snapshot that the scheduler writes for the reader has the level that the reader asked for.
TEST(slot_cell_control_test, the_writer_sees_the_level_of_a_reader_from_its_first_snapshot)
{
  slot_cell_control_impl control(to_du_cell_index(0));
  std::atomic<unsigned>  acknowledged{0};
  std::atomic<bool>      stop{false};
  std::thread            subscriber([&]() {
    for (unsigned round = 1; not stop.load(std::memory_order_relaxed); ++round) {
      control.subscribe_snapshot(slot_snapshot_detail::full);
      while (acknowledged.load(std::memory_order_acquire) != 2 * round - 1 and not stop.load()) {
      }
      control.unsubscribe_snapshot(slot_snapshot_detail::full);
      while (acknowledged.load(std::memory_order_acquire) != 2 * round and not stop.load()) {
      }
    }
  });

  uint64_t   nof_rounds = 0;
  uint64_t   nof_lower  = 0;
  const auto deadline   = now() + std::chrono::milliseconds(300);
  while (now() < deadline) {
    // The slots of the scheduler, which looks at the level only when the snapshot is armed.
    while (not control.snapshot_armed() and now() < deadline) {
    }
    if (not control.snapshot_armed()) {
      break;
    }
    nof_lower += control.snapshot_detail() != slot_snapshot_detail::full ? 1 : 0;
    acknowledged.fetch_add(1, std::memory_order_release);
    while (control.snapshot_armed() and now() < deadline) {
    }
    acknowledged.fetch_add(1, std::memory_order_release);
    ++nof_rounds;
  }
  stop.store(true);
  subscriber.join();

  EXPECT_GE(nof_rounds, 100U);
  EXPECT_EQ(nof_lower, 0U);
}

TEST(slot_cell_control_test, reader_gets_the_last_committed_snapshot)
{
  auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  slot_cell_control_impl& control = *owner;
  auto                    out     = std::make_unique<slot_snapshot>();
  EXPECT_FALSE(control.read_snapshot(*out));
  EXPECT_EQ(control.last_snapshot(), nullptr);

  for (unsigned n = 1; n != 6; ++n) {
    slot_snapshot& snapshot   = control.begin_snapshot();
    snapshot.clock.slot_count = n;
    snapshot.nof_ues          = static_cast<uint16_t>(n);
    for (unsigned i = 0; i != n; ++i) {
      snapshot.ues[i]          = {};
      snapshot.ues[i].ue_index = static_cast<uint16_t>(n * 100 + i);
    }
    // A snapshot that is being written is not visible.
    if (n > 1) {
      ASSERT_TRUE(control.read_snapshot(*out));
      EXPECT_EQ(out->clock.slot_count, n - 1);
    }
    control.commit_snapshot();

    ASSERT_TRUE(control.read_snapshot(*out));
    EXPECT_EQ(out->clock.slot_count, n);
    ASSERT_EQ(out->nof_ues, n);
    for (unsigned i = 0; i != n; ++i) {
      EXPECT_EQ(out->ues[i].ue_index, n * 100 + i);
    }
    ASSERT_NE(control.last_snapshot(), nullptr);
    EXPECT_EQ(control.last_snapshot()->clock.slot_count, n);
  }
}

TEST(slot_cell_control_test, reader_gets_each_of_the_last_snapshots_by_its_number)
{
  auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  slot_cell_control_impl& control = *owner;
  auto                    out     = std::make_unique<slot_snapshot>();
  slot_clock_reading      clock;
  EXPECT_EQ(control.nof_snapshots(), 0U);
  EXPECT_FALSE(control.read_snapshot(1, *out));
  EXPECT_FALSE(control.read_snapshot_clock(1, clock));

  const unsigned nof_published = 3 * SLOT_SNAPSHOT_HISTORY + 2;
  for (unsigned n = 1; n <= nof_published; ++n) {
    slot_snapshot& snapshot   = control.begin_snapshot();
    snapshot.clock.slot_count = 1000 + n;
    snapshot.clock.slot.slot  = static_cast<uint16_t>(n % 20);
    snapshot.nof_ues          = 1;
    snapshot.ues[0]           = {};
    snapshot.ues[0].ue_index  = static_cast<uint16_t>(n);
    // The snapshot that is being written is not there yet, and the entry that it takes is gone.
    EXPECT_EQ(control.nof_snapshots(), n - 1);
    EXPECT_FALSE(control.read_snapshot(n, *out));
    if (n > SLOT_SNAPSHOT_HISTORY) {
      EXPECT_TRUE(control.read_snapshot(n - SLOT_SNAPSHOT_HISTORY, *out));
    }
    if (n > SLOT_SNAPSHOT_HISTORY + 1) {
      EXPECT_FALSE(control.read_snapshot(n - SLOT_SNAPSHOT_HISTORY - 1, *out));
    }
    control.commit_snapshot();
    ASSERT_EQ(control.nof_snapshots(), n);

    // The last SLOT_SNAPSHOT_HISTORY snapshots are readable, each under its number, and nothing older.
    for (unsigned number = 0; number <= n + 1; ++number) {
      const bool kept = number >= 1 and number <= n and n - number < SLOT_SNAPSHOT_HISTORY;
      ASSERT_EQ(control.read_snapshot(number, *out), kept) << "snapshot " << number << " after " << n;
      ASSERT_EQ(control.read_snapshot_clock(number, clock), kept) << "snapshot " << number << " after " << n;
      if (kept) {
        EXPECT_EQ(out->clock.slot_count, 1000 + number);
        EXPECT_EQ(out->ues[0].ue_index, number);
        EXPECT_EQ(clock.slot_count, 1000 + number);
        EXPECT_EQ(clock.slot.slot, number % 20);
      }
    }
    ASSERT_TRUE(control.read_snapshot(*out));
    EXPECT_EQ(out->clock.slot_count, 1000 + n);
    EXPECT_EQ(control.last_snapshot()->clock.slot_count, 1000 + n);
  }
}

TEST(slot_cell_control_test, reader_that_follows_the_numbers_never_sees_a_torn_or_a_wrong_snapshot)
{
  auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  slot_cell_control_impl& control = *owner;
  std::atomic<bool>       stop{false};
  std::atomic<uint64_t>   nof_reads{0};
  std::atomic<uint64_t>   nof_wrong{0};

  // Snapshot number n has the slot count n and lists that derive from it.
  std::thread reader([&]() {
    auto     out  = std::make_unique<slot_snapshot>();
    uint64_t next = 1;
    while (not stop.load(std::memory_order_relaxed)) {
      const uint64_t published = control.nof_snapshots();
      if (published >= next + SLOT_SNAPSHOT_HISTORY) {
        next = published - SLOT_SNAPSHOT_HISTORY + 1;
      }
      for (; next <= published; ++next) {
        slot_clock_reading clock;
        if (control.read_snapshot_clock(next, clock) and clock.slot_count != next) {
          nof_wrong.fetch_add(1);
        }
        if (not control.read_snapshot(next, *out)) {
          continue;
        }
        bool wrong = out->clock.slot_count != next or out->nof_ues != 1 + next % 64;
        for (unsigned i = 0; i < out->nof_ues and not wrong; ++i) {
          wrong = out->ues[i].dl_pending_bytes != static_cast<uint32_t>(next + i);
        }
        if (wrong) {
          nof_wrong.fetch_add(1);
        }
        nof_reads.fetch_add(1, std::memory_order_relaxed);
      }
    }
  });

  const auto deadline = now() + std::chrono::milliseconds(300);
  uint64_t   n        = 0;
  while (now() < deadline or nof_reads.load() < 100) {
    ++n;
    slot_snapshot& snapshot   = control.begin_snapshot();
    snapshot.clock.slot_count = n;
    snapshot.nof_ues          = static_cast<uint16_t>(1 + n % 64);
    for (unsigned i = 0; i != snapshot.nof_ues; ++i) {
      snapshot.ues[i].dl_pending_bytes = static_cast<uint32_t>(n + i);
    }
    control.commit_snapshot();
    if (n % 8 == 0) {
      // Bursts of eight snapshots, as a scheduler that catches up produces them.
      std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
  }
  stop.store(true);
  reader.join();

  EXPECT_GE(nof_reads.load(), 100U);
  EXPECT_EQ(nof_wrong.load(), 0U);
}

TEST(slot_cell_control_test, reader_at_full_speed_never_sees_a_torn_snapshot)
{
  auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  slot_cell_control_impl& control = *owner;
  std::atomic<bool>       stop{false};
  std::atomic<uint64_t>   nof_reads{0};
  std::atomic<uint64_t>   nof_torn{0};
  std::atomic<uint64_t>   nof_backwards{0};

  // Every field of a snapshot derives from its slot count, so a mix of two snapshots is detectable.
  std::thread reader([&]() {
    auto     out  = std::make_unique<slot_snapshot>();
    uint64_t last = 0;
    while (not stop.load(std::memory_order_relaxed)) {
      if (not control.read_snapshot(*out)) {
        continue;
      }
      const uint64_t n       = out->clock.slot_count;
      const uint16_t nof_ues = static_cast<uint16_t>(1 + n % MAX_SLOT_SNAPSHOT_UES);
      bool           torn    = out->nof_ues != nof_ues or out->nof_dl_grants != n % MAX_SLOT_SNAPSHOT_GRANTS;
      for (unsigned i = 0; i < out->nof_ues and not torn; ++i) {
        torn = out->ues[i].dl_pending_bytes != static_cast<uint32_t>(n + i);
      }
      for (unsigned i = 0; i < out->nof_dl_grants and not torn; ++i) {
        torn = out->dl_grants[i].tbs_bytes != static_cast<uint32_t>(n ^ i);
      }
      if (torn) {
        nof_torn.fetch_add(1);
      }
      if (n < last) {
        nof_backwards.fetch_add(1);
      }
      last = n;
      nof_reads.fetch_add(1, std::memory_order_relaxed);
    }
  });

  // The writer publishes far faster than one snapshot per slot, which stresses the reader more than a live cell.
  const auto deadline = now() + std::chrono::milliseconds(300);
  uint64_t   n        = 0;
  while (now() < deadline or nof_reads.load() < 100) {
    ++n;
    slot_snapshot& snapshot   = control.begin_snapshot();
    snapshot.clock.slot_count = n;
    snapshot.nof_ues          = static_cast<uint16_t>(1 + n % MAX_SLOT_SNAPSHOT_UES);
    snapshot.nof_dl_grants    = static_cast<uint16_t>(n % MAX_SLOT_SNAPSHOT_GRANTS);
    for (unsigned i = 0; i != snapshot.nof_ues; ++i) {
      snapshot.ues[i].dl_pending_bytes = static_cast<uint32_t>(n + i);
    }
    for (unsigned i = 0; i != snapshot.nof_dl_grants; ++i) {
      snapshot.dl_grants[i].tbs_bytes = static_cast<uint32_t>(n ^ i);
    }
    control.commit_snapshot();
    if (n % 64 == 0) {
      // Leave the reader a window, as the 500 us between two slots do.
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  }
  stop.store(true);
  reader.join();

  EXPECT_GE(nof_reads.load(), 100U);
  EXPECT_EQ(nof_torn.load(), 0U);
  EXPECT_EQ(nof_backwards.load(), 0U);
}

// The owner of the period creates the ring of the lower layers snapshots on its own thread while the scheduler runs
// its slots: the scheduler writes its first snapshot into the ring as constructed, and the owner reads it back.
TEST(slot_cell_control_test, lower_layers_ring_that_another_thread_creates_is_visible_to_the_scheduler)
{
  for (unsigned round = 0; round != 50; ++round) {
    auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
    slot_cell_control_impl& control = *owner;
    slot_point_extended     slot{slot_point{1, 0, 0}, 0};
    control.on_slot_start(slot, now(), no_actuation);

    std::thread subscriber([&control]() { ASSERT_TRUE(control.set_lower_layers_snapshot_period(1)); });
    const auto  deadline = now() + std::chrono::seconds(5);
    while (control.nof_lower_layers_snapshots() == 0 and now() < deadline) {
      slot += 1;
      control.on_slot_start(slot, now(), no_actuation);
      if (control.lower_layers_snapshot_due()) {
        slot_lower_layers_snapshot& snapshot = control.begin_lower_layers_snapshot();
        snapshot.clock.slot_count            = control.current_slot_count();
        snapshot.nof_ues                     = 1;
        snapshot.ues[0].ue_index             = static_cast<uint16_t>(round);
        control.commit_lower_layers_snapshot();
      }
    }
    subscriber.join();

    auto snapshot = std::make_unique<slot_lower_layers_snapshot>();
    ASSERT_TRUE(control.read_lower_layers_snapshot(1, *snapshot));
    EXPECT_EQ(snapshot->nof_ues, 1U);
    EXPECT_EQ(snapshot->ues[0].ue_index, round);
  }
}

// The scheduler starts slots back to back while a reader on another thread reads the clock: every reading that the
// reader accepts is one slot, never the slot of one start with the count or the time of another.
TEST(slot_cell_control_test, clock_reader_on_another_thread_never_sees_a_torn_reading)
{
  auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  slot_cell_control_impl& control = *owner;
  std::atomic<bool>       stop{false};
  std::atomic<uint64_t>   nof_reads{0};
  std::atomic<uint64_t>   nof_torn{0};

  // Start n is slot n of numerology 1 with count n, at n microseconds of the steady clock.
  const std::chrono::steady_clock::time_point origin{};
  const slot_point_extended                   first{slot_point{1, 0, 0}, 0};
  std::thread                                 reader([&]() {
    while (not stop.load(std::memory_order_relaxed)) {
      slot_clock_reading reading;
      if (not control.read_clock(reading)) {
        continue;
      }
      const uint64_t n = reading.slot_count;
      if (to_slot_point_extended(reading.slot) != first + static_cast<int>(n) or reading.monotonic_ns != n * 1000) {
        nof_torn.fetch_add(1, std::memory_order_relaxed);
      }
      nof_reads.fetch_add(1, std::memory_order_relaxed);
    }
  });

  // The scheduler starts far more than one slot per 500 us, which stresses the reader more than a live cell.
  const auto deadline = now() + std::chrono::milliseconds(300);
  uint64_t   n        = 0;
  while (now() < deadline or nof_reads.load() < 100) {
    control.on_slot_start(first + static_cast<int>(n), origin + std::chrono::microseconds(n), no_actuation);
    ++n;
  }
  stop.store(true);
  reader.join();

  EXPECT_GE(nof_reads.load(), 100U);
  EXPECT_EQ(nof_torn.load(), 0U);
}

// The scheduler writes lower layers snapshots back to back while a reader on another thread copies the oldest one
// that it may still read, whose entry the scheduler overwrites next: every copy that the reader accepts is one
// snapshot.
TEST(slot_cell_control_test, lower_layers_reader_of_the_oldest_snapshot_never_sees_a_torn_snapshot)
{
  auto                    owner   = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
  slot_cell_control_impl& control = *owner;
  ASSERT_TRUE(control.set_lower_layers_snapshot_period(1));
  std::atomic<bool>     stop{false};
  std::atomic<uint64_t> nof_reads{0};
  std::atomic<uint64_t> nof_torn{0};

  // Every field of snapshot n derives from n.
  std::thread reader([&]() {
    auto snapshot = std::make_unique<slot_lower_layers_snapshot>();
    while (not stop.load(std::memory_order_relaxed)) {
      const uint64_t last = control.nof_lower_layers_snapshots();
      if (last < SLOT_LOWER_LAYERS_HISTORY) {
        continue;
      }
      const uint64_t number = last - SLOT_LOWER_LAYERS_HISTORY + 1;
      if (not control.read_lower_layers_snapshot(number, *snapshot)) {
        continue;
      }
      bool torn = snapshot->clock.slot_count != number or snapshot->flags != static_cast<uint32_t>(number) or
                  snapshot->nof_ues != 1 + number % MAX_SLOT_LOWER_LAYERS_UES;
      for (unsigned i = 0; i < snapshot->nof_ues and not torn; ++i) {
        torn = snapshot->ues[i].dl_harq_acks != static_cast<uint32_t>(number + i);
      }
      if (torn) {
        nof_torn.fetch_add(1, std::memory_order_relaxed);
      }
      nof_reads.fetch_add(1, std::memory_order_relaxed);
    }
  });

  const auto deadline = now() + std::chrono::milliseconds(300);
  uint64_t   n        = 0;
  while (now() < deadline or nof_reads.load() < 100) {
    ++n;
    slot_lower_layers_snapshot& snapshot = control.begin_lower_layers_snapshot();
    snapshot.clock.slot_count            = n;
    snapshot.flags                       = static_cast<uint32_t>(n);
    snapshot.nof_ues                     = static_cast<uint16_t>(1 + n % MAX_SLOT_LOWER_LAYERS_UES);
    for (unsigned i = 0; i != snapshot.nof_ues; ++i) {
      snapshot.ues[i].dl_harq_acks = static_cast<uint32_t>(n + i);
    }
    control.commit_lower_layers_snapshot();
  }
  stop.store(true);
  reader.join();

  EXPECT_GE(nof_reads.load(), 100U);
  EXPECT_EQ(nof_torn.load(), 0U);
}

} // namespace
