// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/portable_data_store.h"
#include "ocudu/dapp/e3/telemetry_types.h"
#include "ocudu/dapp/use_cases/v1/spectrum.h"
#include <atomic>
#include <chrono>
#include <gtest/gtest.h>
#include <numeric>
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

management::identifier make_id(uint8_t suffix)
{
  management::identifier result;
  result.bytes[0]  = 0xa5;
  result.bytes[15] = suffix;
  return result;
}

portable_data_store_config test_config()
{
  portable_data_store_config config;
  config.maximum_subscriptions  = 4;
  config.maximum_retained_bytes = 1024 * 1024;
  config.maximum_object_bytes   = 2048;
  config.maximum_metadata_bytes = 1024;
  config.minimum_chunk_bytes    = 1024;
  config.maximum_chunk_bytes    = 1024;
  config.minimum_lease_us       = 1;
  config.maximum_lease_us       = 1'000'000;
  return config;
}

portable_subscription_request request(uint8_t suffix, portable_drop_policy policy = portable_drop_policy::drop_newest)
{
  portable_subscription_request result;
  result.subscription_id     = make_id(suffix);
  result.interface_id        = OCUDU_DAPP_INTERFACE_SPECTRUM_V1;
  result.queue_depth_chunks  = 2;
  result.maximum_chunk_bytes = 1024;
  result.lease_us            = 1'000'000;
  result.drop_policy         = policy;
  return result;
}

portable_publication_source publication(uint64_t                    sequence,
                                        const std::vector<uint8_t>& metadata,
                                        const std::vector<uint8_t>& tensor,
                                        uint32_t                    cell_id = 0)
{
  return {OCUDU_DAPP_INTERFACE_SPECTRUM_V1, cell_id, sequence, 17, metadata, tensor};
}

} // namespace

TEST(portable_data_store_test, fanout_copy_budget_drops_whole_objects_and_rotates_admission)
{
  auto config                           = test_config();
  config.maximum_publication_copy_bytes = 1040;
  auto [store, detail]                  = portable_data_store::create(config);
  ASSERT_NE(store, nullptr) << detail;
  ASSERT_TRUE(store->subscribe(request(1)));
  ASSERT_TRUE(store->subscribe(request(2)));
  const std::vector<uint8_t> metadata(16, 7), tensor(1024, 9);
  EXPECT_EQ(store->publish(publication(1, metadata, tensor)), portable_publish_result::published);
  auto first  = store->poll(make_id(1), 8);
  auto second = store->poll(make_id(2), 8);
  ASSERT_EQ(first.chunks.size(), 1U);
  EXPECT_TRUE(second.chunks.empty());
  EXPECT_EQ(first.chunks[0].tensor_chunk, tensor);
  EXPECT_EQ(store->publish(publication(2, metadata, tensor)), portable_publish_result::published);
  EXPECT_TRUE(store->poll(make_id(1), 8).chunks.empty());
  EXPECT_EQ(store->poll(make_id(2), 8).chunks.size(), 1U);
}

TEST(portable_data_store_test, concurrent_removal_and_replacement_do_not_reclaim_a_borrowed_producer_slot)
{
  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  ASSERT_TRUE(store->subscribe(request(1)));
  const std::vector<uint8_t> metadata(16, 1), tensor(1024, 2);
  std::atomic<bool>          stop{false};
  std::thread                producer([&, &producer_store = store] {
    uint64_t sequence = 1;
    while (!stop.load(std::memory_order_relaxed)) {
      producer_store->publish(publication(sequence++, metadata, tensor));
    }
                 });
  for (unsigned iteration = 0; iteration != 200; ++iteration) {
    EXPECT_TRUE(store->unsubscribe(make_id(1)));
    EXPECT_TRUE(store->subscribe(request(1)));
  }
  stop.store(true, std::memory_order_relaxed);
  producer.join();
  EXPECT_TRUE(store->unsubscribe(make_id(1)));
  EXPECT_FALSE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));
}

TEST(portable_data_store_test, rejects_invalid_bounds_and_subscriptions)
{
  auto invalid                  = test_config();
  invalid.maximum_subscriptions = 0;
  EXPECT_FALSE(portable_data_store::create(invalid).first);

  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  auto invalid_request            = request(1);
  invalid_request.subscription_id = {};
  EXPECT_EQ(store->subscribe(invalid_request).code, portable_subscription_code::invalid_request);
  invalid_request              = request(1);
  invalid_request.interface_id = 0x1234;
  EXPECT_EQ(store->subscribe(invalid_request).code, portable_subscription_code::invalid_request);
  invalid_request                    = request(1);
  invalid_request.queue_depth_chunks = 0;
  EXPECT_EQ(store->subscribe(invalid_request).code, portable_subscription_code::invalid_request);

  // A one-chunk queue is admitted; objects that need more chunks are dropped
  // as too large rather than refused at subscription time.
  auto shallow               = request(2);
  shallow.queue_depth_chunks = 1;
  ASSERT_TRUE(store->subscribe(shallow));
  const std::vector<uint8_t> metadata(16, 0x11);
  const std::vector<uint8_t> small(512, 0x22);
  const std::vector<uint8_t> large(2048, 0x33);
  EXPECT_EQ(store->publish(publication(1, metadata, small)), portable_publish_result::published);
  EXPECT_EQ(store->publish(publication(2, metadata, large)), portable_publish_result::object_too_large);
  auto polled = store->poll(make_id(2), 8);
  ASSERT_TRUE(polled);
  ASSERT_EQ(polled.chunks.size(), 1U);
  EXPECT_EQ(polled.chunks[0].tensor_chunk, small);
}

TEST(portable_data_store_test, chunks_and_reassembles_one_complete_publication)
{
  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  ASSERT_TRUE(store->subscribe(request(1)));
  EXPECT_TRUE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));

  std::vector<uint8_t> metadata{1, 2, 3, 4};
  std::vector<uint8_t> tensor(1536);
  std::iota(tensor.begin(), tensor.end(), uint8_t{});
  EXPECT_EQ(store->publish(publication(9, metadata, tensor)), portable_publish_result::published);

  auto polled = store->poll(make_id(1), 8);
  ASSERT_TRUE(polled) << polled.detail;
  ASSERT_EQ(polled.chunks.size(), 2U);
  EXPECT_EQ(polled.chunks[0].metadata, metadata);
  EXPECT_TRUE(polled.chunks[1].metadata.empty());
  EXPECT_EQ(polled.chunks[0].chunk_index, 0U);
  EXPECT_EQ(polled.chunks[1].chunk_index, 1U);
  EXPECT_EQ(polled.chunks[0].chunk_count, 2U);
  EXPECT_EQ(polled.chunks[0].tensor_size, tensor.size());
  std::vector<uint8_t> restored = polled.chunks[0].tensor_chunk;
  restored.insert(restored.end(), polled.chunks[1].tensor_chunk.begin(), polled.chunks[1].tensor_chunk.end());
  EXPECT_EQ(restored, tensor);
  ASSERT_TRUE(polled.subscription);
  EXPECT_EQ(polled.subscription->published_objects, 1U);
  EXPECT_EQ(polled.subscription->published_tensor_bytes, tensor.size());
  EXPECT_EQ(polled.subscription->queued_chunks, 0U);
}

TEST(portable_data_store_test, take_hands_chunks_over_in_place_and_leaves_what_the_visitor_declines)
{
  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  auto subscription               = request(1);
  subscription.queue_depth_chunks = 4;
  ASSERT_TRUE(store->subscribe(subscription));
  const std::vector<uint8_t> metadata(16, 7);
  std::vector<uint8_t>       first(2048), second(100, 9);
  for (std::size_t index = 0; index != first.size(); ++index) {
    first[index] = static_cast<uint8_t>(index);
  }
  EXPECT_EQ(store->publish(publication(1, metadata, first)), portable_publish_result::published);
  EXPECT_EQ(store->publish(publication(2, metadata, second)), portable_publish_result::published);

  /// Takes the chunks of the publications up to a limit and reassembles them.
  struct collector final : portable_chunk_visitor {
    bool on_chunk(const portable_chunk_view& chunk) noexcept override
    {
      if (chunk.publication_sequence > last_wanted) {
        return false;
      }
      EXPECT_EQ(chunk.chunk_index, next_index);
      next_index = chunk.chunk_index + 1 == chunk.chunk_count ? 0 : chunk.chunk_index + 1;
      if (chunk.chunk_index == 0) {
        seen_metadata.assign(chunk.metadata.begin(), chunk.metadata.end());
        tensor.clear();
      }
      EXPECT_EQ(chunk.tensor_size, expected_size);
      tensor.insert(tensor.end(), chunk.tensor_chunk.begin(), chunk.tensor_chunk.end());
      return true;
    }
    uint64_t             last_wanted{};
    uint64_t             expected_size{};
    uint32_t             next_index{};
    std::vector<uint8_t> seen_metadata;
    std::vector<uint8_t> tensor;
  } visitor;

  // The first object only: its two chunks are taken, the chunk of the second stays.
  visitor.last_wanted   = 1;
  visitor.expected_size = first.size();
  auto taken            = store->take(make_id(1), 8, visitor);
  ASSERT_TRUE(taken);
  EXPECT_EQ(taken.taken, 2U);
  EXPECT_EQ(visitor.tensor, first);
  EXPECT_EQ(visitor.seen_metadata, metadata);
  EXPECT_EQ(store->subscriptions().subscriptions[0].queued_chunks, 1U);
  // Declining again takes nothing and loses nothing.
  taken = store->take(make_id(1), 8, visitor);
  ASSERT_TRUE(taken);
  EXPECT_EQ(taken.taken, 0U);
  // What was left is what poll() or a later take() delivers.
  visitor.last_wanted   = 2;
  visitor.expected_size = second.size();
  taken                 = store->take(make_id(1), 8, visitor);
  ASSERT_TRUE(taken);
  EXPECT_EQ(taken.taken, 1U);
  EXPECT_EQ(visitor.tensor, second);
  EXPECT_TRUE(store->poll(make_id(1), 8).chunks.empty());
  EXPECT_EQ(store->take(make_id(1), 8, visitor).taken, 0U);

  EXPECT_EQ(store->take(make_id(1), 0, visitor).code, portable_subscription_code::invalid_request);
  EXPECT_EQ(store->take(make_id(1), 9, visitor).code, portable_subscription_code::invalid_request);
  EXPECT_EQ(store->take(make_id(9), 8, visitor).code, portable_subscription_code::not_found);
  ASSERT_TRUE(store->unsubscribe(make_id(1)));
  EXPECT_EQ(store->take(make_id(1), 8, visitor).code, portable_subscription_code::not_found);
}

TEST(portable_data_store_test, sampling_and_cell_filter_do_not_enqueue)
{
  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  auto selected           = request(2);
  selected.cell_id        = 3;
  selected.sample_every_n = 2;
  ASSERT_TRUE(store->subscribe(selected));
  const std::vector<uint8_t> metadata{1};
  const std::vector<uint8_t> tensor(1024, 7);

  EXPECT_EQ(store->publish(publication(1, metadata, tensor, 2)), portable_publish_result::no_subscription);
  EXPECT_EQ(store->publish(publication(2, metadata, tensor, 3)), portable_publish_result::published);
  EXPECT_EQ(store->publish(publication(3, metadata, tensor, 3)), portable_publish_result::sampled);
  auto polled = store->poll(make_id(2), 8);
  ASSERT_TRUE(polled);
  ASSERT_EQ(polled.chunks.size(), 1U);
  EXPECT_EQ(polled.chunks.front().publication_sequence, 2U);
  EXPECT_EQ(polled.subscription->sampled_objects, 1U);
}

TEST(portable_data_store_test, claims_sample_before_the_producer_reads_and_publish_only_to_the_claimed)
{
  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  // Every third object for one subscriber, every object for the other, a third on another cell.
  auto sparse           = request(1);
  sparse.sample_every_n = 3;
  auto other_cell       = request(3);
  other_cell.cell_id    = 5;
  ASSERT_TRUE(store->subscribe(sparse));
  ASSERT_TRUE(store->subscribe(request(2)));
  ASSERT_TRUE(store->subscribe(other_cell));
  const std::vector<uint8_t> metadata{1};
  const std::vector<uint8_t> tensor(512, 3);

  // Six claims on cell 0: the sparse subscriber takes objects 0 and 3, the full one all six, the cell-5 one none.
  unsigned sparse_taken = 0;
  for (uint64_t sequence = 1; sequence <= 6; ++sequence) {
    const auto claim = store->claim(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, 0);
    ASSERT_FALSE(claim.empty());
    EXPECT_EQ(store->publish(publication(sequence, metadata, tensor), claim), portable_publish_result::published);
    sparse_taken += store->poll(make_id(1), 8).chunks.size();
    // Polled every time, so that the shallow queue never fills.
    EXPECT_EQ(store->poll(make_id(2), 8).chunks.size(), 1U);
  }
  EXPECT_EQ(sparse_taken, 2U);
  auto polled = store->poll(make_id(3), 8);
  ASSERT_TRUE(polled);
  EXPECT_TRUE(polled.chunks.empty());
  EXPECT_EQ(polled.subscription->sampled_objects, 0U);

  // With the sparse subscriber alone, the claims of the objects it skips are empty: the producer does not read
  // them, and they still advance its sampling, so it takes every third object as before (6 and 9, not 7 and 8).
  ASSERT_TRUE(store->unsubscribe(make_id(2)));
  const auto take = [&claimer = store] { return !claimer->claim(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, 0).empty(); };
  // object 6
  EXPECT_TRUE(take());
  // object 7
  EXPECT_FALSE(take());
  // object 8
  EXPECT_FALSE(take());
  const auto ninth = store->claim(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, 0);
  ASSERT_FALSE(ninth.empty());
  EXPECT_EQ(store->publish(publication(9, metadata, tensor), ninth), portable_publish_result::published);
  polled = store->poll(make_id(1), 8);
  ASSERT_TRUE(polled);
  ASSERT_EQ(polled.chunks.size(), 1U);
  EXPECT_EQ(polled.chunks.front().publication_sequence, 9U);
  EXPECT_EQ(polled.subscription->sampled_objects, 6U);
  // Nobody subscribes to the SRS-ISAC interface.
  EXPECT_TRUE(store->claim(0x00010002, 0).empty());
}

TEST(portable_data_store_test, drop_policies_preserve_whole_object_boundaries)
{
  const std::vector<uint8_t> metadata{1};
  const std::vector<uint8_t> tensor(1024, 7);
  for (const auto policy :
       {portable_drop_policy::drop_newest, portable_drop_policy::drop_oldest, portable_drop_policy::coalesce_latest}) {
    auto [store, detail] = portable_data_store::create(test_config());
    ASSERT_NE(store, nullptr) << detail;
    ASSERT_TRUE(store->subscribe(request(3, policy)));
    EXPECT_EQ(store->publish(publication(1, metadata, tensor)), portable_publish_result::published);
    EXPECT_EQ(store->publish(publication(2, metadata, tensor)), portable_publish_result::published);
    const auto third = store->publish(publication(3, metadata, tensor));
    EXPECT_EQ(third,
              policy == portable_drop_policy::drop_newest ? portable_publish_result::full
                                                          : portable_publish_result::published);
    auto polled = store->poll(make_id(3), 8);
    ASSERT_TRUE(polled);
    if (policy == portable_drop_policy::coalesce_latest) {
      ASSERT_EQ(polled.chunks.size(), 1U);
      EXPECT_EQ(polled.chunks[0].publication_sequence, 3U);
    } else if (policy == portable_drop_policy::drop_newest) {
      ASSERT_EQ(polled.chunks.size(), 2U);
      EXPECT_EQ(polled.chunks[0].publication_sequence, 1U);
      EXPECT_EQ(polled.chunks[1].publication_sequence, 2U);
    } else {
      ASSERT_EQ(polled.chunks.size(), 2U);
      EXPECT_EQ(polled.chunks[0].publication_sequence, 2U);
      EXPECT_EQ(polled.chunks[1].publication_sequence, 3U);
    }
    EXPECT_EQ(polled.subscription->dropped_objects, policy == portable_drop_policy::coalesce_latest ? 2U : 1U);
  }
}

TEST(portable_data_store_test, unsubscribe_and_expiry_disable_the_fast_predicate)
{
  auto [store, detail] = portable_data_store::create(test_config());
  ASSERT_NE(store, nullptr) << detail;
  auto short_lived     = request(4);
  short_lived.lease_us = 1;
  ASSERT_TRUE(store->subscribe(short_lived));
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  const std::vector<uint8_t> metadata{1};
  const std::vector<uint8_t> tensor(1024, 7);
  EXPECT_EQ(store->publish(publication(1, metadata, tensor)), portable_publish_result::no_subscription);
  EXPECT_FALSE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));

  ASSERT_TRUE(store->unsubscribe(make_id(4)));
  short_lived.lease_us = 1'000'000;
  ASSERT_TRUE(store->subscribe(short_lived));
  EXPECT_TRUE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));
  EXPECT_TRUE(store->unsubscribe(make_id(4)));
  EXPECT_FALSE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));
  EXPECT_EQ(store->poll(make_id(4), 1).code, portable_subscription_code::not_found);
}

TEST(portable_data_store_test, a_new_subscription_reclaims_an_expired_slot)
{
  auto config                  = test_config();
  config.maximum_subscriptions = 1;
  auto [store, detail]         = portable_data_store::create(config);
  ASSERT_NE(store, nullptr) << detail;
  auto short_lived     = request(7);
  short_lived.lease_us = 1;
  ASSERT_TRUE(store->subscribe(short_lived));
  std::this_thread::sleep_for(std::chrono::milliseconds(2));

  auto replacement     = request(8);
  replacement.lease_us = 1'000'000;
  ASSERT_TRUE(store->subscribe(replacement));
  EXPECT_EQ(store->poll(make_id(7), 1).code, portable_subscription_code::not_found);
  EXPECT_TRUE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));
}

TEST(portable_data_store_test, concurrent_producer_and_poller_never_expose_partial_chunks)
{
  auto config                 = test_config();
  config.maximum_object_bytes = 1024;
  auto  created               = portable_data_store::create(config);
  auto& store                 = created.first;
  auto& detail                = created.second;
  ASSERT_NE(store, nullptr) << detail;
  auto subscribed               = request(5, portable_drop_policy::drop_oldest);
  subscribed.queue_depth_chunks = 8;
  ASSERT_TRUE(store->subscribe(subscribed));
  const std::vector<uint8_t> metadata{9, 8, 7};
  const std::vector<uint8_t> tensor(1024, 0x5a);
  std::atomic<bool>          done{};
  std::thread                producer([&] {
    for (uint64_t sequence = 1; sequence != 1001; ++sequence) {
      static_cast<void>(store->publish(publication(sequence, metadata, tensor)));
    }
    done.store(true, std::memory_order_release);
  });
  uint64_t                   last{};
  do {
    auto polled = store->poll(make_id(5), 8);
    if (!polled) {
      EXPECT_EQ(polled.code, portable_subscription_code::busy);
      continue;
    }
    for (const auto& chunk : polled.chunks) {
      EXPECT_EQ(chunk.chunk_index, 0U);
      EXPECT_EQ(chunk.chunk_count, 1U);
      EXPECT_EQ(chunk.metadata, metadata);
      EXPECT_EQ(chunk.tensor_chunk, tensor);
      EXPECT_GT(chunk.publication_sequence, last);
      last = chunk.publication_sequence;
    }
  } while (!done.load(std::memory_order_acquire));
  producer.join();
}

TEST(portable_data_store_test, concurrent_expiry_renewal_and_removal_preserve_the_active_count)
{
  auto config                 = test_config();
  config.maximum_object_bytes = 1024;
  auto  created               = portable_data_store::create(config);
  auto& store                 = created.first;
  auto& detail                = created.second;
  ASSERT_NE(store, nullptr) << detail;
  auto short_lived               = request(6);
  short_lived.queue_depth_chunks = 4;
  short_lived.lease_us           = 1;
  ASSERT_TRUE(store->subscribe(short_lived));
  const std::vector<uint8_t> metadata{1};
  const std::vector<uint8_t> tensor(1024, 7);

  std::thread renewer([&] {
    for (unsigned count = 0; count != 1000; ++count) {
      EXPECT_TRUE(store->subscribe(short_lived));
    }
  });
  std::thread expirer([&] {
    for (uint64_t sequence = 1; sequence != 1001; ++sequence) {
      static_cast<void>(store->publish(publication(sequence, metadata, tensor)));
    }
  });
  renewer.join();
  expirer.join();

  ASSERT_TRUE(store->unsubscribe(make_id(6)));
  EXPECT_FALSE(store->has_active(OCUDU_DAPP_INTERFACE_SPECTRUM_V1));
}

TEST(dapp_portable_data_store, tracks_every_telemetry_interface_including_the_newest)
{
  // Regression: the per-interface tables were sized to the first five telemetry
  // streams, so a pusch.grid subscription indexed past the end of the arrays.
  auto created = portable_data_store::create(test_config());
  ASSERT_TRUE(created.first) << created.second;
  auto& store = *created.first;
  for (uint32_t interface :
       {telemetry_stream_pusch_symbols, telemetry_stream_pusch_grid, telemetry_stream_gnb_metrics_json}) {
    auto request                      = ::request(1, portable_drop_policy::drop_oldest);
    request.subscription_id.bytes[15] = static_cast<uint8_t>(interface & 0xff);
    request.interface_id              = interface;
    request.requested_interval_us     = 5'000;
    ASSERT_TRUE(store.subscribe(request)) << "interface " << interface;
    EXPECT_TRUE(store.has_active(interface));
    const auto demand = store.demand(interface);
    EXPECT_EQ(demand.active, 1U);
    EXPECT_EQ(demand.unspecified, 0U);
    EXPECT_EQ(demand.fastest_requested_us, 5'000U);
  }
  EXPECT_FALSE(store.has_active(telemetry_stream_pusch_crc));
  EXPECT_EQ(store.demand(telemetry_stream_pusch_crc).active, 0U);
}
