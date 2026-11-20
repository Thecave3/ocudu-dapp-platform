// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_msg_copy.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include <atomic>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace ocudu;
using namespace seams;

namespace {

/// Tap that keeps a copy of every record.
struct recording_tap final : seam_tap {
  struct entry {
    seam_record_header   header;
    std::vector<uint8_t> payload;
  };

  void on_record(const seam_record_header& header, span<const uint8_t> payload) noexcept override
  {
    records.push_back({header, std::vector<uint8_t>(payload.begin(), payload.end())});
  }

  template <typename Record>
  Record as(size_t index) const
  {
    Record out{};
    EXPECT_EQ(records[index].payload.size(), sizeof(Record));
    std::memcpy(&out, records[index].payload.data(), std::min(sizeof(Record), records[index].payload.size()));
    return out;
  }

  std::vector<entry> records;
};

/// The registry is a process-wide object, thus every test starts from a drained and unfiltered seam.
class seam_registry_test : public ::testing::Test
{
protected:
  static constexpr seam_id probe = seam_id::seam_stats;

  void SetUp() override
  {
    ASSERT_EQ(registry.nof_subscribers(probe), 0U);
    registry.set_filter(probe, {});
    recording_tap discard;
    registry.drain(probe, discard);
    before = registry.stats(probe);
  }

  static seam_stats_record make_record(uint64_t value)
  {
    seam_stats_record record{};
    record.hits = value;
    return record;
  }

  seam_registry&    registry = seam_registry::instance();
  seam_stats_record before{};
};

TEST_F(seam_registry_test, descriptor_table_is_indexed_by_id_and_names_are_unique)
{
  const auto descriptors = seam_registry::descriptors();
  ASSERT_EQ(descriptors.size(), nof_seams);
  std::set<std::string> names;
  for (size_t i = 0; i != descriptors.size(); ++i) {
    const seam_descriptor& desc = descriptors[i];
    EXPECT_EQ(static_cast<size_t>(desc.id), i);
    EXPECT_TRUE(names.insert(desc.name).second) << desc.name;
    EXPECT_GT(desc.record_bytes, 0U);
    // Only the message copies have a variable length, above the size of the typed records.
    EXPECT_LE(desc.record_bytes,
              desc.id == seam_id::msg_copy ? max_variable_record_payload_bytes : max_record_payload_bytes);
    EXPECT_NE(desc.ring_capacity, 0U);
    EXPECT_EQ(desc.ring_capacity & (desc.ring_capacity - 1), 0U) << "Ring capacity is not a power of two";
    EXPECT_EQ(seam_registry::find(desc.name), &desc);
  }
  EXPECT_EQ(seam_registry::find("no.such.seam"), nullptr);
}

TEST_F(seam_registry_test, unarmed_seam_evaluates_nothing)
{
  unsigned evaluations = 0;
  OCUDU_SEAM(seam_stats, ++evaluations);
  EXPECT_EQ(evaluations, 0U);
  EXPECT_FALSE(armed(probe));
  EXPECT_EQ(registry.stats(probe).hits, before.hits);
}

TEST_F(seam_registry_test, armed_seam_delivers_records_in_order_with_their_origin)
{
  ASSERT_TRUE(registry.arm(probe));
  EXPECT_TRUE(armed(probe));

  seam_point where;
  where.cell       = 3;
  where.rnti       = 0x4601;
  where.sfn        = 511;
  where.slot       = 19;
  where.numerology = 1;
  for (uint64_t i = 0; i != 5; ++i) {
    OCUDU_SEAM(seam_stats, emit(make_record(i), where));
  }
  // A record without origin.
  emit(make_record(5));

  recording_tap tap;
  EXPECT_EQ(registry.drain(probe, tap, 4), 4U);
  EXPECT_EQ(registry.drain(probe, tap), 2U);
  EXPECT_EQ(registry.drain(probe, tap), 0U);
  ASSERT_EQ(tap.records.size(), 6U);
  for (size_t i = 0; i != 6; ++i) {
    const seam_record_header& hdr = tap.records[i].header;
    EXPECT_EQ(tap.as<seam_stats_record>(i).hits, i);
    EXPECT_EQ(hdr.seam, static_cast<uint16_t>(probe));
    EXPECT_EQ(hdr.sequence, static_cast<uint32_t>(before.emitted + i));
    EXPECT_NE(hdr.monotonic_ns, 0U);
    if (i != 0) {
      EXPECT_GE(hdr.monotonic_ns, tap.records[i - 1].header.monotonic_ns);
    }
  }
  EXPECT_EQ(tap.records[0].header.cell, 3U);
  EXPECT_EQ(tap.records[0].header.rnti, 0x4601U);
  EXPECT_EQ(tap.records[0].header.sfn, 511U);
  EXPECT_EQ(tap.records[0].header.slot, 19U);
  EXPECT_EQ(tap.records[0].header.numerology, 1U);
  EXPECT_EQ(tap.records[0].header.flags, seam_record_header::flag_has_slot);
  EXPECT_EQ(tap.records[5].header.cell, seam_point::none);
  EXPECT_EQ(tap.records[5].header.flags, 0U);

  registry.disarm(probe);
  EXPECT_FALSE(armed(probe));
  const seam_stats_record after = registry.stats(probe);
  EXPECT_EQ(after.hits - before.hits, 6U);
  EXPECT_EQ(after.emitted - before.emitted, 6U);
  EXPECT_EQ(after.dropped, before.dropped);
}

TEST_F(seam_registry_test, subscriptions_are_counted)
{
  ASSERT_TRUE(registry.arm(probe));
  ASSERT_TRUE(registry.arm(probe));
  EXPECT_EQ(registry.nof_subscribers(probe), 2U);
  registry.disarm(probe);
  EXPECT_TRUE(armed(probe));
  registry.disarm(probe);
  EXPECT_FALSE(armed(probe));
  // An unbalanced release is ignored.
  registry.disarm(probe);
  EXPECT_EQ(registry.nof_subscribers(probe), 0U);
}

TEST_F(seam_registry_test, full_ring_drops_and_counts_without_blocking)
{
  const uint32_t capacity = seam_registry::descriptors()[static_cast<size_t>(probe)].ring_capacity;
  ASSERT_TRUE(registry.arm(probe));
  for (uint64_t i = 0; i != capacity + 10; ++i) {
    emit(make_record(i));
  }
  seam_stats_record after = registry.stats(probe);
  EXPECT_EQ(after.emitted - before.emitted, capacity);
  EXPECT_EQ(after.dropped - before.dropped, 10U);
  EXPECT_EQ(after.hits - before.hits, capacity + 10U);

  // The oldest records are kept and the ring accepts records again once drained.
  recording_tap tap;
  EXPECT_EQ(registry.drain(probe, tap), capacity);
  EXPECT_EQ(tap.as<seam_stats_record>(0).hits, 0U);
  EXPECT_EQ(tap.as<seam_stats_record>(capacity - 1).hits, capacity - 1U);
  emit(make_record(77));
  tap.records.clear();
  EXPECT_EQ(registry.drain(probe, tap), 1U);
  EXPECT_EQ(tap.as<seam_stats_record>(0).hits, 77U);
  registry.disarm(probe);
}

TEST_F(seam_registry_test, filter_selects_cell_rnti_and_decimation)
{
  ASSERT_TRUE(registry.arm(probe));
  seam_filter filter;
  filter.cell = 1;
  filter.rnti = 0x4602;
  registry.set_filter(probe, filter);

  seam_point where;
  where.cell = 1;
  where.rnti = 0x4602;
  emit(make_record(1), where);
  where.rnti = 0x4603;
  emit(make_record(2), where);
  where.cell = 0;
  where.rnti = 0x4602;
  emit(make_record(3), where);
  emit(make_record(4));

  recording_tap tap;
  EXPECT_EQ(registry.drain(probe, tap), 1U);
  EXPECT_EQ(tap.as<seam_stats_record>(0).hits, 1U);
  seam_stats_record after = registry.stats(probe);
  EXPECT_EQ(after.filtered - before.filtered, 3U);
  EXPECT_EQ(after.hits - before.hits, 4U);

  filter         = {};
  filter.every_n = 4;
  registry.set_filter(probe, filter);
  for (uint64_t i = 0; i != 40; ++i) {
    emit(make_record(i));
  }
  tap.records.clear();
  EXPECT_EQ(registry.drain(probe, tap), 10U);
  registry.disarm(probe);
}

TEST_F(seam_registry_test, copy_time_is_sampled)
{
  ASSERT_TRUE(registry.arm(probe));
  recording_tap tap;
  for (unsigned round = 0; round != 8; ++round) {
    for (uint64_t i = 0; i != 64; ++i) {
      emit(make_record(i));
    }
    registry.drain(probe, tap);
  }
  registry.disarm(probe);
  const seam_stats_record after = registry.stats(probe);
  EXPECT_EQ(after.copy_samples - before.copy_samples, 8U);
  EXPECT_GT(after.copy_sum_ns, before.copy_sum_ns);
  EXPECT_GT(after.copy_max_ns, 0U);
  uint64_t in_hist = 0, in_hist_before = 0;
  for (unsigned i = 0; i != nof_copy_time_buckets; ++i) {
    in_hist += after.copy_hist[i];
    in_hist_before += before.copy_hist[i];
  }
  EXPECT_EQ(in_hist - in_hist_before, 8U);
}

// A bucket of the copy-time histogram counts past 32 bits without wrapping: its 32-bit record saturates. At 100k
// records per second, one sampled out of 64, a bucket passes 2^32 in about a month.
TEST_F(seam_registry_test, a_copy_time_bucket_saturates_instead_of_wrapping)
{
  // Copies of 1 ns fall in the first bucket.
  const uint64_t to_saturation = uint64_t{std::numeric_limits<uint32_t>::max()} - before.copy_hist[0];
  seams::detail::add_copy_time_samples(probe, 1, to_saturation);
  EXPECT_EQ(registry.stats(probe).copy_hist[0], std::numeric_limits<uint32_t>::max());
  seams::detail::add_copy_time_samples(probe, 1, 5);
  const seam_stats_record after = registry.stats(probe);
  EXPECT_EQ(after.copy_hist[0], std::numeric_limits<uint32_t>::max());
  // The number of samples is 64-bit and counts them all.
  EXPECT_EQ(after.copy_samples - before.copy_samples, to_saturation + 5);
}

TEST_F(seam_registry_test, concurrent_producers_keep_their_own_order_and_every_record_is_accounted)
{
  static constexpr unsigned nof_producers = 4;
  static constexpr uint64_t per_producer  = 20000;
  ASSERT_TRUE(registry.arm(probe));

  std::atomic<unsigned>    running{nof_producers};
  std::vector<std::thread> producers;
  for (unsigned p = 0; p != nof_producers; ++p) {
    producers.emplace_back([p, &running]() {
      seam_point where;
      where.cell = static_cast<uint16_t>(p);
      for (uint64_t i = 0; i != per_producer; ++i) {
        OCUDU_SEAM(seam_stats, emit(make_record(i), where));
      }
      running.fetch_sub(1);
    });
  }

  /// Checks that the records of each producer arrive in the order of their emission.
  struct order_checker final : seam_record_visitor {
    void on_record(const seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      seam_stats_record record;
      std::memcpy(&record, payload.data(), sizeof(record));
      ASSERT_LT(header.cell, nof_producers);
      if (seen[header.cell] != 0) {
        EXPECT_GT(record.hits, last[header.cell]);
      }
      last[header.cell] = record.hits;
      ++seen[header.cell];
      ++total;
    }
    uint64_t last[nof_producers] = {};
    uint64_t seen[nof_producers] = {};
    uint64_t total               = 0;
  } checker;

  while (running.load() != 0) {
    registry.drain(probe, checker);
  }
  for (auto& producer : producers) {
    producer.join();
  }
  registry.drain(probe, checker);
  registry.disarm(probe);

  const seam_stats_record after = registry.stats(probe);
  EXPECT_EQ(after.hits - before.hits, nof_producers * per_producer);
  EXPECT_EQ(after.emitted - before.emitted, checker.total);
  EXPECT_EQ((after.emitted - before.emitted) + (after.dropped - before.dropped), nof_producers * per_producer);
}

TEST_F(seam_registry_test, drain_worker_fans_out_and_reports_seam_stats)
{
  recording_tap     first;
  recording_tap     second;
  seam_drain_worker worker;
  const seam_id     ids[] = {probe};
  ASSERT_TRUE(worker.add_tap(first, ids));
  ASSERT_TRUE(worker.add_tap(second, ids));
  EXPECT_FALSE(worker.add_tap(second, ids)) << "A tap subscribes once";
  EXPECT_EQ(registry.nof_subscribers(probe), 2U);

  // Statistics are due at once: one record per seam that has subscribers or has fired.
  worker.set_stats_period(std::chrono::milliseconds(1));
  const size_t nof_stats = worker.run_once();
  ASSERT_GE(nof_stats, 1U);
  ASSERT_EQ(first.records.size(), nof_stats);
  ASSERT_EQ(second.records.size(), nof_stats);
  unsigned nof_probe_stats = 0;
  for (size_t i = 0; i != nof_stats; ++i) {
    const auto stats = first.as<seam_stats_record>(i);
    if (stats.seam == static_cast<uint16_t>(probe)) {
      ++nof_probe_stats;
      EXPECT_EQ(stats.nof_subscribers, 2U);
      EXPECT_EQ(stats.emitted, before.emitted);
    }
  }
  EXPECT_EQ(nof_probe_stats, 1U);

  worker.set_stats_period(std::chrono::milliseconds(0));
  worker.remove_tap(second);
  emit(make_record(9));
  EXPECT_EQ(worker.run_once(), 1U);
  EXPECT_EQ(first.records.size(), nof_stats + 1);
  EXPECT_EQ(second.records.size(), nof_stats);

  // The thread of the worker drains without an explicit call.
  worker.start(std::chrono::microseconds(200));
  emit(make_record(10));
  for (unsigned i = 0; i != 2000 && registry.stats(probe).emitted - before.emitted != nof_stats + 2; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  worker.stop();
  worker.run_once();
  EXPECT_EQ(first.records.size(), nof_stats + 2);

  worker.remove_tap(first);
  EXPECT_FALSE(armed(probe));
}

TEST_F(seam_registry_test, records_left_when_the_last_tap_leaves_do_not_reach_the_next_tap)
{
  seam_drain_worker worker;
  worker.set_stats_period(std::chrono::milliseconds(0));
  const seam_id ids[] = {probe};
  recording_tap first;
  ASSERT_TRUE(worker.add_tap(first, ids));
  emit(make_record(21));
  // The tap leaves before the worker ran.
  worker.remove_tap(first);
  EXPECT_FALSE(armed(probe));

  recording_tap second;
  ASSERT_TRUE(worker.add_tap(second, ids));
  EXPECT_EQ(worker.run_once(), 0U);
  emit(make_record(22));
  EXPECT_EQ(worker.run_once(), 1U);
  ASSERT_EQ(second.records.size(), 1U);
  EXPECT_EQ(second.as<seam_stats_record>(0).hits, 22U);
  EXPECT_TRUE(first.records.empty());
  worker.remove_tap(second);
}

TEST_F(seam_registry_test, drain_worker_thread_sleeps_without_taps_and_drains_once_a_tap_subscribes)
{
  // The thread of the worker calls this tap, so it only counts.
  struct counting_tap final : seam_tap {
    void on_record(const seam_record_header&, span<const uint8_t>) noexcept override
    {
      count.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<unsigned> count{0};
  } tap;

  seam_drain_worker worker;
  worker.set_stats_period(std::chrono::milliseconds(0));
  worker.start(std::chrono::microseconds(200));
  // Long enough for the thread to find that it has no tap.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));

  const seam_id ids[] = {probe};
  ASSERT_TRUE(worker.add_tap(tap, ids));
  emit(make_record(11));
  for (unsigned i = 0; i != 2000 && tap.count.load() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(tap.count.load(), 1U) << "The thread did not wake when the tap subscribed";

  // The thread stops while it sleeps without a tap.
  worker.remove_tap(tap);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  worker.stop();
  EXPECT_FALSE(armed(probe));
}

TEST_F(seam_registry_test, quiet_seams_are_polled_as_rarely_as_their_taps_tolerate)
{
  struct counting_tap final : seam_tap {
    void on_record(const seam_record_header&, span<const uint8_t>) noexcept override
    {
      count.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<unsigned> count{0};
  };
  seam_drain_worker worker;
  // Rounds of the worker thread while the test thread sleeps.
  auto rounds_while_sleeping = [&worker](std::chrono::milliseconds window) {
    const uint64_t before_window = worker.nof_rounds();
    std::this_thread::sleep_for(window);
    return worker.nof_rounds() - before_window;
  };
  worker.set_stats_period(std::chrono::milliseconds(0));
  worker.start(std::chrono::milliseconds(1));

  // A tap of rare records alone: the worker backs off to its tolerated delay instead of waking every millisecond.
  counting_tap rare;
  rare.tolerated_delay = std::chrono::milliseconds(100);
  const seam_id ids[]  = {probe};
  ASSERT_TRUE(worker.add_tap(rare, ids));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_LT(rounds_while_sleeping(std::chrono::milliseconds(500)), 20U) << "The worker polls a quiet seam too often";

  // A record still arrives within the tolerated delay, and the worker is back to its poll period after it.
  const auto sent = std::chrono::steady_clock::now();
  emit(make_record(31));
  while (rare.count.load() == 0 && std::chrono::steady_clock::now() - sent < std::chrono::seconds(2)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(rare.count.load(), 1U);
  EXPECT_LT(std::chrono::steady_clock::now() - sent, std::chrono::milliseconds(250));

  // A tap that tolerates no delay brings the worker back to every poll period.
  counting_tap prompt;
  ASSERT_TRUE(worker.add_tap(prompt, ids));
  EXPECT_GT(rounds_while_sleeping(std::chrono::milliseconds(500)), 200U) << "The worker does not poll every period";

  worker.remove_tap(prompt);
  worker.remove_tap(rare);
  worker.stop();
  EXPECT_FALSE(armed(probe));
}

} // namespace

// Seam msg.copy: a record holds the fixed part and the octets of the message only, and a message longer than the
// record is truncated, flagged, and keeps its length.
TEST_F(seam_registry_test, message_copies_have_the_length_of_their_message_and_long_messages_are_truncated)
{
  const seam_descriptor* desc = seam_registry::find("msg.copy");
  ASSERT_NE(desc, nullptr);
  EXPECT_EQ(desc->id, seam_id::msg_copy);
  EXPECT_EQ(desc->record_bytes, sizeof(msg_copy_record));
  EXPECT_EQ(desc->layer, seam_layer::cu_cp);
  ASSERT_TRUE(registry.arm(seam_id::msg_copy));
  recording_tap discard;
  registry.drain(seam_id::msg_copy, discard);

  auto record = std::make_unique<msg_copy_record>();
  reset_msg_copy(*record, msg_copy_record::interface_ngap, msg_copy_record::direction_outgoing);
  std::vector<uint8_t> octets(37);
  for (size_t i = 0; i != octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(i * 7);
  }
  auto short_message = byte_buffer::create(octets);
  ASSERT_TRUE(short_message.has_value());
  set_msg_copy_octets(*record, short_message.value());
  OCUDU_SEAM(msg_copy, emit(*record));

  std::vector<uint8_t> long_octets(msg_copy_record::max_message_bytes + 100, 0xa5);
  auto                 long_message = byte_buffer::create(long_octets);
  ASSERT_TRUE(long_message.has_value());
  reset_msg_copy(*record, msg_copy_record::interface_rrc, msg_copy_record::direction_incoming);
  set_msg_copy_octets(*record, long_message.value());
  OCUDU_SEAM(msg_copy, emit(*record));

  recording_tap tap;
  ASSERT_EQ(registry.drain(seam_id::msg_copy, tap), 2U);
  registry.disarm(seam_id::msg_copy);

  ASSERT_EQ(tap.records[0].payload.size(), msg_copy_record::fixed_bytes + octets.size());
  EXPECT_EQ(tap.records[0].header.payload_bytes, msg_copy_record::fixed_bytes + octets.size());
  msg_copy_record first;
  std::memcpy(&first, tap.records[0].payload.data(), msg_copy_record::fixed_bytes);
  EXPECT_EQ(first.interface, msg_copy_record::interface_ngap);
  EXPECT_EQ(first.direction, msg_copy_record::direction_outgoing);
  EXPECT_EQ(first.message_bytes, octets.size());
  EXPECT_EQ(first.copied_bytes, octets.size());
  EXPECT_EQ(first.flags & msg_copy_record::flag_truncated, 0U);
  EXPECT_TRUE(std::equal(octets.begin(), octets.end(), tap.records[0].payload.begin() + msg_copy_record::fixed_bytes));

  ASSERT_EQ(tap.records[1].payload.size(), sizeof(msg_copy_record));
  msg_copy_record second;
  std::memcpy(&second, tap.records[1].payload.data(), msg_copy_record::fixed_bytes);
  EXPECT_EQ(second.message_bytes, long_octets.size());
  EXPECT_EQ(second.copied_bytes, msg_copy_record::max_message_bytes);
  EXPECT_NE(second.flags & msg_copy_record::flag_truncated, 0U);
}
