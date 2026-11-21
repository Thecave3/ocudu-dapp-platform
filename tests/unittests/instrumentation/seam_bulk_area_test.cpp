// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include <atomic>
#include <cstring>
#include <gtest/gtest.h>
#include <thread>
#include <vector>

using namespace ocudu;
using namespace ocudu::seams;

// A slot goes from the producer to the consumer and back.
TEST(seam_bulk_area, a_slot_travels_from_the_producer_to_the_consumer)
{
  seam_bulk_area area(4, 100);
  ASSERT_TRUE(area.valid());
  EXPECT_EQ(area.slot_bytes(), 128U);
  auto held = area.acquire(100);
  ASSERT_TRUE(held.has_value());
  EXPECT_EQ(held->bytes.size(), 100U);
  std::memset(held->bytes.data(), 0x5a, held->bytes.size());
  // Not published: the consumer cannot open it.
  EXPECT_TRUE(area.open(held->slot, held->generation, 100).empty());
  area.publish(*held);
  // Another generation names nothing.
  EXPECT_TRUE(area.open(held->slot, held->generation + 1, 100).empty());
  span<const uint8_t> got = area.open(held->slot, held->generation, 100);
  ASSERT_EQ(got.size(), 100U);
  EXPECT_EQ(got[0], 0x5a);
  EXPECT_EQ(got[99], 0x5a);
  // An open slot is not opened twice.
  EXPECT_TRUE(area.open(held->slot, held->generation, 100).empty());
  EXPECT_EQ(area.nof_busy(), 1U);
  area.close(held->slot, held->generation);
  EXPECT_EQ(area.nof_busy(), 0U);
  EXPECT_EQ(area.stats().expired, 3U);
}

// The producers take every slot, then fail; too large a payload is refused.
TEST(seam_bulk_area, acquisition_is_bounded)
{
  seam_bulk_area area(3, 64);
  EXPECT_FALSE(area.acquire(65).has_value());
  EXPECT_EQ(area.stats().too_large, 1U);
  std::vector<seam_bulk_area::lease> held;
  for (unsigned i = 0; i != 3; ++i) {
    auto lease = area.acquire(64);
    ASSERT_TRUE(lease.has_value());
    held.push_back(*lease);
  }
  EXPECT_FALSE(area.acquire(1).has_value());
  EXPECT_EQ(area.stats().exhausted, 1U);
  // A cancelled slot, published or not, is free again.
  area.publish(held[0]);
  area.cancel(held[0]);
  area.cancel(held[1]);
  EXPECT_EQ(area.nof_busy(), 1U);
  EXPECT_TRUE(area.acquire(64).has_value());
}

// A published slot that nobody opens within the lease goes back to the producers, and its consumer finds it gone.
TEST(seam_bulk_area, an_unread_slot_is_taken_back_after_its_lease)
{
  seam_bulk_area area(1, 64);
  area.set_lease(std::chrono::milliseconds(5));
  auto first = area.acquire(64);
  ASSERT_TRUE(first.has_value());
  area.publish(*first);
  // Within the lease.
  EXPECT_FALSE(area.acquire(64).has_value());
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  auto second = area.acquire(64);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->slot, first->slot);
  EXPECT_NE(second->generation, first->generation);
  EXPECT_EQ(area.stats().reclaimed, 1U);
  EXPECT_TRUE(area.open(first->slot, first->generation, 64).empty());
  // An open slot is never taken back.
  area.publish(*second);
  ASSERT_FALSE(area.open(second->slot, second->generation, 64).empty());
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_FALSE(area.acquire(64).has_value());
  area.close(second->slot, second->generation);
  EXPECT_TRUE(area.acquire(64).has_value());
}

// Producers on several threads and one consumer: every octet that the consumer reads is the one its producer wrote.
TEST(seam_bulk_area, concurrent_producers_and_a_consumer_never_share_a_slot)
{
  seam_bulk_area area(8, 256);
  struct published {
    std::atomic<uint64_t> word{0};
  };
  constexpr unsigned     nof_producers = 4;
  constexpr unsigned     per_producer  = 20000;
  std::vector<published> mailbox(8);
  std::atomic<bool>      done{false};
  std::atomic<uint64_t>  consumed{0};
  std::atomic<uint64_t>  torn{0};

  std::thread              consumer([&]() {
    while (not done.load() or consumed.load() == 0) {
      for (unsigned i = 0; i != mailbox.size(); ++i) {
        const uint64_t word = mailbox[i].word.exchange(0);
        if (word == 0) {
          continue;
        }
        const uint32_t      generation = static_cast<uint32_t>(word >> 8U);
        const uint8_t       fill       = static_cast<uint8_t>(word);
        span<const uint8_t> got        = area.open(i, generation, 256);
        if (got.empty()) {
          continue;
        }
        for (uint8_t octet : got) {
          torn += octet != fill ? 1 : 0;
        }
        area.close(i, generation);
        ++consumed;
      }
    }
  });
  std::vector<std::thread> producers;
  for (unsigned p = 0; p != nof_producers; ++p) {
    producers.emplace_back([&, p]() {
      for (unsigned n = 0; n != per_producer; ++n) {
        auto held = area.acquire(256);
        if (not held.has_value()) {
          continue;
        }
        const uint8_t fill = static_cast<uint8_t>(1 + (p * 31 + n) % 250);
        std::memset(held->bytes.data(), fill, 256);
        area.publish(*held);
        uint64_t expected = 0;
        if (not mailbox[held->slot].word.compare_exchange_strong(expected, (uint64_t{held->generation} << 8U) | fill)) {
          area.cancel(*held);
        }
      }
    });
  }
  for (auto& producer : producers) {
    producer.join();
  }
  done = true;
  consumer.join();
  EXPECT_GT(consumed.load(), 0U);
  EXPECT_EQ(torn.load(), 0U);
}

// The area of a seam is reserved once and found by its producers.
TEST(seam_bulk_area, the_area_of_a_seam_is_reserved_once)
{
  EXPECT_EQ(seam_bulk_area::reserve(seam_id::seam_stats, 0, 64), nullptr);
  seam_bulk_area* area = seam_bulk_area::reserve(seam_id::seam_stats, 2, 64);
  ASSERT_NE(area, nullptr);
  EXPECT_EQ(seam_bulk_area::of(seam_id::seam_stats), area);
  EXPECT_EQ(seam_bulk_area::reserve(seam_id::seam_stats, 2, 32), area);
  EXPECT_EQ(seam_bulk_area::reserve(seam_id::seam_stats, 3, 64), nullptr);
  EXPECT_EQ(seam_bulk_area::of(seam_id::fapi_crc), nullptr);
}
