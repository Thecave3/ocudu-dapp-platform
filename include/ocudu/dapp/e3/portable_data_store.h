// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "portable_data_types.h"
#include "ocudu/adt/span.h"
#include <memory>
#include <string>

namespace ocudu::dapp::e3 {

struct portable_data_store_config {
  uint32_t maximum_subscriptions{32};
  uint64_t maximum_retained_bytes{128ULL * 1024 * 1024};
  uint32_t maximum_object_bytes{4 * 1024 * 1024};
  uint32_t maximum_metadata_bytes{64 * 1024};
  uint32_t minimum_chunk_bytes{4 * 1024};
  uint32_t maximum_chunk_bytes{64 * 1024};
  uint64_t minimum_lease_us{100'000};
  uint64_t maximum_lease_us{10'000'000};
  /// Total metadata + tensor bytes copied across all subscribers by one
  /// producer call. Whole objects beyond this budget are dropped (full).
  uint64_t maximum_publication_copy_bytes{8ULL * 1024 * 1024};
};

struct portable_interface_demand {
  uint32_t active{};
  uint32_t unspecified{};
  uint64_t fastest_requested_us{portable_interval_unspecified};
};

struct portable_publication_source {
  uint32_t                   interface_id{};
  uint32_t                   cell_id{};
  uint64_t                   publication_sequence{};
  uint64_t                   route_epoch{};
  ocudu::span<const uint8_t> metadata;
  ocudu::span<const uint8_t> tensor;
};

/// The subscriptions that take one publication, decided before the producer reads its data
/// (portable_data_store::claim).
struct portable_publication_claim {
  /// One bit per subscription slot of the store.
  uint64_t subscriptions{};

  bool empty() const noexcept { return subscriptions == 0; }
};

enum class portable_publish_result : uint8_t {
  published,
  no_subscription,
  sampled,
  full,
  busy,
  invalid,
  object_too_large
};

/// Chunk of a queued publication as the store holds it. The spans are valid during the call that hands the view over.
struct portable_chunk_view {
  uint32_t interface_id{};
  uint32_t cell_id{};
  uint64_t publication_sequence{};
  uint64_t route_epoch{};
  uint32_t chunk_index{};
  uint32_t chunk_count{};
  /// Complete tensor size in bytes.
  uint64_t tensor_size{};
  /// Cumulative drop counter of the subscription at publication time.
  uint64_t                   dropped_objects{};
  ocudu::span<const uint8_t> metadata;
  ocudu::span<const uint8_t> tensor_chunk;
};

/// Receives the queued chunks of a subscription, oldest first.
class portable_chunk_visitor
{
public:
  virtual ~portable_chunk_visitor() = default;

  /// \brief Takes one chunk.
  /// \return False to leave the chunk and those behind it in the queue.
  virtual bool on_chunk(const portable_chunk_view& chunk) noexcept = 0;
};

/// Outcome of portable_data_store::take().
struct portable_take_result {
  portable_subscription_code code{portable_subscription_code::invalid_request};
  /// Chunks that the visitor took. They left the queue.
  uint32_t taken{};
  /// Drop counter of the subscription.
  uint64_t dropped_objects{};
  explicit operator bool() const noexcept { return code == portable_subscription_code::ok; }
};

/// Bounded low-rate Class-C publication store shared by E3 transport adapters.
/// Radio producers never allocate, wait for a lock, or invoke a codec here.
class portable_data_store
{
public:
  static std::pair<std::shared_ptr<portable_data_store>, std::string>
  create(portable_data_store_config config) noexcept;

  ~portable_data_store();
  portable_data_store(const portable_data_store&)            = delete;
  portable_data_store& operator=(const portable_data_store&) = delete;

  portable_subscription_result subscribe(const portable_subscription_request& request) noexcept;
  portable_subscription_result unsubscribe(const management::identifier& subscription_id) noexcept;
  portable_subscription_result subscriptions() const noexcept;
  portable_poll_result         poll(const management::identifier& subscription_id, uint32_t maximum_chunks) noexcept;
  /// \brief Hands up to \c maximum_chunks queued chunks of a subscription to a visitor without copying them.
  ///
  /// The consumer writes each chunk where it belongs, with one copy instead of the two that \c poll() costs. The queue
  /// of the subscription is held during the call, as during \c poll(): a producer that publishes meanwhile finds it
  /// busy. Renews the lease of the subscription.
  portable_take_result take(const management::identifier& subscription_id,
                            uint32_t                      maximum_chunks,
                            portable_chunk_visitor&       visitor) noexcept;

  /// Constant-time disabled-path predicate used by immutable radio routing.
  bool has_active(uint32_t interface_id) const noexcept;

  /// Active-subscriber demand for one interface: how many subscribers are live,
  /// how many left the capture interval unspecified, and the fastest interval
  /// requested. Reads cached atomics; never scans shared ownership on the producer.
  portable_interface_demand demand(uint32_t interface_id) const noexcept;

  /// Copies one already-encoded metadata/tensor snapshot into each admitted subscriber queue.
  portable_publish_result publish(const portable_publication_source& source) noexcept;

  /// \brief Advances the sampling of every live subscription to \p interface_id and \p cell_id by one publication
  /// and returns the subscriptions that take it.
  ///
  /// For a producer whose data is expensive to read, such as a resource grid in GPU memory: it claims first, reads
  /// and encodes the object only when the claim is not empty, then publishes it with the claim. A subscription that
  /// samples every Nth object then costs the producer one read in N, not one per object. Never allocates or waits.
  portable_publication_claim claim(uint32_t interface_id, uint32_t cell_id) noexcept;

  /// Copies a claimed publication into the claimed subscriptions only, without sampling it again.
  portable_publish_result publish(const portable_publication_source& source,
                                  const portable_publication_claim&  claim) noexcept;

private:
  struct implementation;
  explicit portable_data_store(std::unique_ptr<implementation> state_);
  std::unique_ptr<implementation> state;
};

const char* to_string(portable_publish_result result) noexcept;

} // namespace ocudu::dapp::e3
