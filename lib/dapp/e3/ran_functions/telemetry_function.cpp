// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#include "telemetry_function.h"
#include "radio_clock.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/shared_region.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <limits>
#include <stdexcept>
#include <unordered_map>

using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

uint64_t monotonic_ns() noexcept
{
  const auto value =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  return value > 0 ? static_cast<uint64_t>(value) : 1;
}

/// Partially reassembled published object drained from the store.
struct object_assembly {
  bool active{};
  /// Chunks go straight into a row of the shared region.
  bool direct{};
  /// The object failed its filters at chunk 0; later chunks are ignored silently.
  bool                 skipping{};
  uint64_t             sequence{};
  uint64_t             route_epoch{};
  uint32_t             cell_id{};
  uint32_t             chunk_count{};
  uint32_t             next_index{};
  uint64_t             tensor_size{};
  uint64_t             dropped_objects{};
  uint64_t             started_ns{};
  std::vector<uint8_t> metadata;
  std::vector<uint8_t> tensor;

  void reset() noexcept
  {
    active   = false;
    direct   = false;
    skipping = false;
    metadata.clear();
    tensor.clear();
  }
};

struct stream_feed;

/// One telemetry stream inside one subscription.
struct stream_binding {
  uint16_t                               telemetry_id{};
  uint32_t                               interface_id{};
  management::identifier                 store_id;
  /// Preserve admitted filters, rate and queue policy across store-lease recovery.
  portable_subscription_request          store_request;
  std::vector<uint16_t>                  rnti_filter;
  uint64_t                               minimum_interval_ns{};
  std::unordered_map<uint16_t, uint64_t> last_emission_ns;
  object_assembly                        assembly;
  /// Feed of the bulk ring that the binding reads, for a subscription by reference. Null for a stream that the
  /// subscription takes from a store subscription of its own.
  stream_feed* feed{nullptr};
  /// Objects of the feed that the subscription did not take before the ring passed them.
  uint64_t lost{};
  /// Route epoch and sequence of the last object taken whole from the store.
  std::optional<std::pair<uint64_t, uint64_t>> taken;
  /// Route epoch and sequence up to which the binding this one replaced took objects: the store
  /// handed them to both while the subscription was modified, and this one passes them over.
  std::optional<std::pair<uint64_t, uint64_t>> taken_by_predecessor;
  /// Drop counter of the store subscription at the last poll. The store counts from zero for each subscription.
  uint64_t store_dropped{};
  /// Objects lost by the store subscriptions that this one continues: those of the bindings that a modification
  /// replaced, and its own before a lapse of its lease.
  uint64_t dropped_before{};

  /// True for an object the replaced binding took. The queue is in publication order, so the
  /// first object after those ends the overlap.
  bool taken_before(uint64_t route_epoch, uint64_t sequence) noexcept
  {
    if (!taken_by_predecessor) {
      return false;
    }
    if (route_epoch == taken_by_predecessor->first && sequence <= taken_by_predecessor->second) {
      return true;
    }
    taken_by_predecessor.reset();
    return false;
  }
};

/// \brief One stream of the store that the subscriptions by reference with the same store parameters share.
///
/// The store hands every object of the stream to the feed once, whatever the number of subscriptions.
struct stream_feed {
  uint16_t                      telemetry_id{};
  portable_subscription_request store_request;
  /// By-reference thresholds of the subscriptions that read the feed.
  std::vector<uint32_t> thresholds;
  /// Size from which an object of the feed takes a row: the smallest threshold of its readers.
  uint32_t        minimum_row_bytes{};
  object_assembly                           assembly;
  uint64_t                                  store_dropped{};
  uint64_t                                  dropped_before{};
};

/// One object of the bulk ring.
struct bulk_entry {
  /// Position of the object in the ring, counted from one.
  uint64_t             number{};
  const stream_feed*   feed{};
  uint64_t             sequence{};
  uint64_t             route_epoch{};
  uint32_t             cell_id{};
  uint64_t             dropped_objects{};
  std::vector<uint8_t> metadata;
  /// Row that holds the tensor. Absent for an object below the row threshold of its feed.
  std::optional<e3_shared_region_write> written;
  /// Tensor of an object without a row.
  std::vector<uint8_t> tensor;
};

/// Subscription that reads the bulk ring.
class ring_reader
{
public:
  virtual ~ring_reader() = default;

  /// Counts an object of a feed that the ring passed before the reader took it.
  virtual void lose(const stream_feed& feed) noexcept = 0;

  /// Number of the next entry that the reader takes.
  uint64_t cursor{1};
  /// Monotonic time of the last drain that the reader completed or began.
  uint64_t last_drain_ns{};
  /// True while the association of the reader has no room.
  bool stalled{};
};

/// \brief Objects that the subscriptions by reference of the function share, in one region.
///
/// Each object is taken from the store once and written once, whatever the number of subscriptions that deliver it.
/// A subscription follows the ring with a cursor of its own. A reader that keeps up is never passed: the ring takes
/// no new object while it would overwrite one that such a reader has not been offered. A reader whose association
/// is full, or that has not drained for \c stall_after, loses the objects that the ring passes meanwhile.
class bulk_ring
{
public:
  /// [Implementation-defined] Objects that the ring holds.
  static constexpr std::size_t capacity = 64;
  /// [Implementation-defined] Time without a drain after which the ring stops waiting for a reader.
  static constexpr uint64_t stall_after_ns = 20'000'000;
  /// [Implementation-defined] Time after which an object whose chunks stopped arriving gives up its row.
  static constexpr uint64_t assembly_timeout_ns = 100'000'000;

  bulk_ring(std::shared_ptr<portable_data_store> store_,
            std::shared_ptr<e3_shared_region>    region_,
            uint32_t                             maximum_payload_bytes_) :
    store(std::move(store_)), region(std::move(region_)), maximum_payload_bytes(maximum_payload_bytes_)
  {
    row_owner.assign(region->descriptor().nof_rows, 0);
  }

  ~bulk_ring()
  {
    for (const auto& feed : feeds) {
      static_cast<void>(store->unsubscribe(feed->store_request.subscription_id));
    }
  }

  const std::shared_ptr<e3_shared_region>& shared_region() const noexcept { return region; }
  const std::deque<bulk_entry>&            objects() const noexcept { return entries; }
  uint64_t                                 next() const noexcept { return next_number; }

  /// \brief Returns the feed with the store parameters of \p request, subscribing it to the store if it is new.
  /// \return The feed, or nullptr with the reason in \p detail.
  stream_feed*
  join(uint16_t telemetry_id, portable_subscription_request request, uint32_t threshold, std::string& detail)
  {
    for (const auto& feed : feeds) {
      const auto& held = feed->store_request;
      if (held.interface_id == request.interface_id && held.cell_id == request.cell_id &&
          held.sample_every_n == request.sample_every_n && held.queue_depth_chunks == request.queue_depth_chunks &&
          held.drop_policy == request.drop_policy && held.requested_interval_us == request.requested_interval_us) {
        feed->thresholds.push_back(threshold);
        feed->minimum_row_bytes = *std::min_element(feed->thresholds.begin(), feed->thresholds.end());
        return feed.get();
      }
    }
    auto feed          = std::make_unique<stream_feed>();
    feed->telemetry_id = telemetry_id;
    std::memcpy(request.subscription_id.bytes.data(), "E3FD", 4);
    const uint32_t serial = ++feeds_created;
    std::memcpy(request.subscription_id.bytes.data() + 4, &serial, sizeof(serial));
    std::memcpy(request.subscription_id.bytes.data() + 8, &telemetry_id, sizeof(telemetry_id));
    // The identifier of the ring keeps the feeds of two agents on one store apart.
    const auto ring = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(this) >> 4);
    std::memcpy(request.subscription_id.bytes.data() + 12, &ring, sizeof(ring));
    auto admitted = store->subscribe(request);
    if (!admitted) {
      detail = admitted.detail;
      return nullptr;
    }
    feed->store_request     = request;
    feed->thresholds        = {threshold};
    feed->minimum_row_bytes = threshold;
    feeds.push_back(std::move(feed));
    return feeds.back().get();
  }

  /// Ends the use of a feed by one subscription. A feed without a reader leaves the store.
  void leave(stream_feed* feed, uint32_t threshold) noexcept
  {
    const auto found = std::find(feed->thresholds.begin(), feed->thresholds.end(), threshold);
    if (found != feed->thresholds.end()) {
      feed->thresholds.erase(found);
    }
    if (!feed->thresholds.empty()) {
      feed->minimum_row_bytes = *std::min_element(feed->thresholds.begin(), feed->thresholds.end());
      return;
    }
    if (writer == feed) {
      region->abort();
      writer = nullptr;
    }
    static_cast<void>(store->unsubscribe(feed->store_request.subscription_id));
    // Its objects stay in the ring for no reader: they are told apart by the address of a feed that is gone.
    for (auto& entry : entries) {
      if (entry.feed == feed) {
        entry.feed = nullptr;
      }
    }
    feeds.erase(std::find_if(feeds.begin(), feeds.end(), [feed](const auto& item) { return item.get() == feed; }));
  }

  void attach(ring_reader& reader)
  {
    reader.cursor        = next_number;
    reader.last_drain_ns = monotonic_ns();
    readers.push_back(&reader);
  }

  void detach(ring_reader& reader) noexcept
  {
    readers.erase(std::remove(readers.begin(), readers.end(), &reader), readers.end());
  }

  /// Takes from the store what the ring has room for.
  void pump(e3_indication_sink& sink) noexcept
  {
    const uint64_t now = monotonic_ns();
    // The entry that the slowest reader that keeps up takes next. Nothing at or after it is overwritten.
    uint64_t floor = std::numeric_limits<uint64_t>::max();
    for (const auto* reader : readers) {
      if (!reader->stalled && now - reader->last_drain_ns < stall_after_ns) {
        floor = std::min(floor, reader->cursor);
      }
    }
    if (writer != nullptr && now - writer->assembly.started_ns > assembly_timeout_ns) {
      region->abort();
      writer->assembly.reset();
      writer = nullptr;
      sink.count_dropped();
    }
    for (const auto& feed : feeds) {
      try {
        pump_feed(*feed, floor, now, sink);
      } catch (...) {
        if (writer == feed.get()) {
          region->abort();
          writer = nullptr;
        }
        feed->assembly.reset();
        sink.count_dropped();
      }
    }
  }

private:
  /// Places the chunks that the store hands over: straight into a row, or into the object that is being assembled.
  struct chunk_placer final : portable_chunk_visitor {
    chunk_placer(bulk_ring& ring_, stream_feed& feed_, uint64_t floor_, uint64_t now_, e3_indication_sink& sink_) :
      ring(ring_), feed(feed_), floor(floor_), now(now_), sink(sink_)
    {
    }

    bool on_chunk(const portable_chunk_view& chunk) noexcept override
    {
      try {
        if (chunk.chunk_index != 0) {
          ring.continue_object(feed, chunk, sink);
          return true;
        }
        // An object that has no room yet stays in the queue of the store, under the drop policy of the feed.
        waiting = !ring.begin_object(feed, chunk, floor, now, sink);
        return !waiting;
      } catch (...) {
        ring.abandon(feed);
        sink.count_dropped();
        return true;
      }
    }

    bulk_ring&          ring;
    stream_feed&        feed;
    uint64_t            floor;
    uint64_t            now;
    e3_indication_sink& sink;
    /// True once the ring declined an object.
    bool waiting{false};
  };

  void pump_feed(stream_feed& feed, uint64_t floor, uint64_t now, e3_indication_sink& sink)
  {
    chunk_placer placer(*this, feed, floor, now, sink);
    // The ring takes at most its capacity of objects of a feed in one call.
    for (unsigned round = 0; round != 4 * capacity; ++round) {
      const auto taken = store->take(feed.store_request.subscription_id, 8, placer);
      if (!taken) {
        if (taken.code == portable_subscription_code::not_found) {
          // The lease lapsed while no reader drained; renew. The store counts the drops of the renewed subscription
          // from zero: the count of the stream goes on.
          static_cast<void>(store->subscribe(feed.store_request));
          abandon(feed);
          feed.dropped_before += feed.store_dropped;
          feed.store_dropped = 0;
        }
        return;
      }
      feed.store_dropped = taken.dropped_objects;
      // Fewer chunks than asked for: the queue is empty, or the ring has no room for the next object.
      if (taken.taken < 8 || placer.waiting) {
        return;
      }
    }
  }

  void abandon(stream_feed& feed) noexcept
  {
    if (writer == &feed) {
      region->abort();
      writer = nullptr;
    }
    feed.assembly.reset();
  }

  /// Starts the object of a first chunk. Returns false if the ring has no room for it yet.
  bool begin_object(stream_feed&               feed,
                    const portable_chunk_view& chunk,
                    uint64_t                   floor,
                    uint64_t                   now,
                    e3_indication_sink&        sink)
  {
    auto& assembly = feed.assembly;
    abandon(feed);
    if (chunk.tensor_size > maximum_payload_bytes || chunk.chunk_count == 0) {
      // The remaining chunks of the object are passed over.
      assembly.skipping    = true;
      assembly.sequence    = chunk.publication_sequence;
      assembly.route_epoch = chunk.route_epoch;
      assembly.chunk_count = std::max<uint32_t>(1, chunk.chunk_count);
      assembly.next_index  = 1;
      sink.count_dropped();
      return true;
    }
    if (entries.size() >= capacity && entries.front().number >= floor) {
      return false;
    }
    const bool takes_row = chunk.tensor_size >= feed.minimum_row_bytes;
    if (takes_row) {
      const uint16_t row = region->next_row_index();
      if (writer != nullptr || !region->next_row_free() || row_owner[row] >= floor) {
        return false;
      }
      row_owner[row] = 0;
      if (!region->begin(chunk.publication_sequence,
                         chunk.route_epoch,
                         feed.telemetry_id,
                         static_cast<uint16_t>(chunk.cell_id),
                         chunk.tensor_size)) {
        sink.count_dropped();
        return true;
      }
      writer          = &feed;
      assembly.direct = true;
    } else {
      assembly.tensor.reserve(static_cast<std::size_t>(chunk.tensor_size));
    }
    assembly.active          = true;
    assembly.sequence        = chunk.publication_sequence;
    assembly.route_epoch     = chunk.route_epoch;
    assembly.cell_id         = chunk.cell_id;
    assembly.chunk_count     = chunk.chunk_count;
    assembly.next_index      = 0;
    assembly.tensor_size     = chunk.tensor_size;
    assembly.dropped_objects = chunk.dropped_objects;
    assembly.started_ns      = now;
    assembly.metadata.assign(chunk.metadata.begin(), chunk.metadata.end());
    continue_object(feed, chunk, sink);
    return true;
  }

  void continue_object(stream_feed& feed, const portable_chunk_view& chunk, e3_indication_sink& sink)
  {
    auto& assembly = feed.assembly;
    if (assembly.skipping && chunk.publication_sequence == assembly.sequence &&
        chunk.route_epoch == assembly.route_epoch) {
      if (++assembly.next_index >= assembly.chunk_count) {
        assembly.reset();
      }
      return;
    }
    if (!assembly.active || chunk.chunk_index != assembly.next_index || chunk.chunk_count != assembly.chunk_count ||
        chunk.publication_sequence != assembly.sequence || chunk.route_epoch != assembly.route_epoch ||
        chunk.tensor_size != assembly.tensor_size ||
        (assembly.direct ? !region->append(chunk.tensor_chunk)
                         : assembly.tensor.size() + chunk.tensor_chunk.size() > assembly.tensor_size)) {
      abandon(feed);
      sink.count_dropped();
      return;
    }
    if (!assembly.direct) {
      assembly.tensor.insert(assembly.tensor.end(), chunk.tensor_chunk.begin(), chunk.tensor_chunk.end());
    }
    if (++assembly.next_index != assembly.chunk_count) {
      return;
    }
    bulk_entry entry;
    entry.feed            = &feed;
    entry.sequence        = assembly.sequence;
    entry.route_epoch     = assembly.route_epoch;
    entry.cell_id         = assembly.cell_id;
    entry.dropped_objects = assembly.dropped_objects + feed.dropped_before;
    entry.metadata        = std::move(assembly.metadata);
    if (assembly.direct) {
      writer        = nullptr;
      entry.written = region->commit();
      if (!entry.written) {
        assembly.reset();
        sink.count_dropped();
        return;
      }
    } else {
      if (assembly.tensor.size() != assembly.tensor_size) {
        assembly.reset();
        sink.count_dropped();
        return;
      }
      entry.tensor = std::move(assembly.tensor);
    }
    assembly.reset();
    if (entries.size() >= capacity) {
      pass(entries.front());
      entries.pop_front();
    }
    entry.number = next_number++;
    if (entry.written) {
      row_owner[entry.written->row_index] = entry.number;
    }
    entries.push_back(std::move(entry));
  }

  /// Tells the readers that have not taken an entry that it leaves the ring.
  void pass(const bulk_entry& entry) noexcept
  {
    if (entry.feed == nullptr) {
      return;
    }
    for (auto* reader : readers) {
      if (reader->cursor <= entry.number) {
        reader->lose(*entry.feed);
      }
    }
  }

  std::shared_ptr<portable_data_store>      store;
  std::shared_ptr<e3_shared_region>         region;
  uint32_t                                  maximum_payload_bytes;
  std::vector<std::unique_ptr<stream_feed>> feeds;
  uint32_t                                  feeds_created{0};
  /// Objects of the ring, oldest first.
  std::deque<bulk_entry> entries;
  uint64_t               next_number{1};
  /// Number of the entry whose tensor each row holds, or zero.
  std::vector<uint64_t> row_owner;
  /// Feed that is writing a row.
  stream_feed*              writer{nullptr};
  std::vector<ring_reader*> readers;
};

/// Element type of the bulk field of each telemetry record kind, when known.
std::optional<e3ap_element_type> element_type_of(uint32_t interface_id) noexcept
{
  const auto kind = telemetry_kind_of(interface_id);
  if (!kind) {
    return std::nullopt;
  }
  switch (*kind) {
    case telemetry_kind::pusch_symbols:
    case telemetry_kind::srs_channel:
    case telemetry_kind::pusch_dmrs_channel:
    case telemetry_kind::pusch_grid:
      return e3ap_element_type::complex_fp32;
    case telemetry_kind::pusch_crc:
    case telemetry_kind::gnb_metrics_json:
      return e3ap_element_type::uint8;
  }
  return std::nullopt;
}

std::optional<uint16_t> record_rnti(uint32_t interface_id, ocudu::span<const uint8_t> metadata) noexcept
{
  const auto kind = telemetry_kind_of(interface_id);
  if (!kind || metadata.size() < sizeof(telemetry_metadata_header) + sizeof(uint16_t)) {
    return std::nullopt;
  }
  switch (*kind) {
    case telemetry_kind::pusch_symbols:
    case telemetry_kind::pusch_crc:
    case telemetry_kind::srs_channel:
    case telemetry_kind::pusch_dmrs_channel:
    case telemetry_kind::pusch_grid: {
      // Every per-UE record places the RNTI directly after the common header.
      uint16_t rnti = 0;
      std::memcpy(&rnti, metadata.data() + sizeof(telemetry_metadata_header), sizeof(rnti));
      return rnti;
    }
    case telemetry_kind::gnb_metrics_json:
      return std::nullopt;
  }
  return std::nullopt;
}

portable_drop_policy to_store_policy(telemetry_drop_policy policy) noexcept
{
  switch (policy) {
    case telemetry_drop_policy::drop_newest:
      return portable_drop_policy::drop_newest;
    case telemetry_drop_policy::drop_oldest:
      return portable_drop_policy::drop_oldest;
    case telemetry_drop_policy::coalesce_latest:
      return portable_drop_policy::coalesce_latest;
  }
  return portable_drop_policy::coalesce_latest;
}

/// Reads the slot of a telemetry record, when its kind has one.
struct radio_slot_reader {
  template <typename Record>
  auto operator()(const Record& record) const -> decltype(std::optional<telemetry_radio_slot_value>(record.radio_slot))
  {
    return record.radio_slot;
  }
  std::optional<telemetry_radio_slot_value> operator()(const gnb_metrics_json_record&) const { return std::nullopt; }
  std::optional<telemetry_radio_slot_value> operator()(const class_c_portable_record&) const { return std::nullopt; }
};

/// Streams of the portable data store that one subscription holds.
class telemetry_subscription final : public e3_subscription, private ring_reader
{
public:
  telemetry_subscription(std::shared_ptr<portable_data_store> store_,
                         uint32_t                             maximum_payload_bytes_,
                         const radio_clock&                   clock_) :
    store(std::move(store_)), maximum_payload_bytes(maximum_payload_bytes_), clock(clock_)
  {
  }

  ~telemetry_subscription() override
  {
    for (const auto& binding : streams) {
      if (binding.feed != nullptr) {
        ring->leave(binding.feed, minimum_by_reference_bytes);
      } else {
        static_cast<void>(store->unsubscribe(binding.store_id));
      }
    }
    if (ring) {
      ring->detach(*this);
    }
  }

  std::optional<std::chrono::microseconds> granted_interval() const noexcept override
  {
    return streams.empty() ? std::nullopt : std::optional<std::chrono::microseconds>(interval);
  }

  std::vector<std::shared_ptr<e3_shared_region>> regions() const override
  {
    return ring ? std::vector<std::shared_ptr<e3_shared_region>>{ring->shared_region()}
                : std::vector<std::shared_ptr<e3_shared_region>>{};
  }

  bool drain(e3_indication_sink& sink) noexcept override
  {
    if (ring && !drain_ring(sink)) {
      return false;
    }
    for (auto& binding : streams) {
      if (binding.feed != nullptr) {
        continue;
      }
      for (unsigned round = 0; round != 8; ++round) {
        if (!sink.ready()) {
          return false;
        }
        auto polled = store->poll(binding.store_id, 8);
        if (!polled) {
          if (polled.code == portable_subscription_code::not_found) {
            // The lease lapsed (for example while the association was stalled); renew. The store counts the drops of
            // the renewed subscription from zero: the count of the stream goes on.
            static_cast<void>(store->subscribe(binding.store_request));
            binding.assembly.reset();
            binding.dropped_before += binding.store_dropped;
            binding.store_dropped = 0;
          }
          break;
        }
        if (polled.subscription) {
          binding.store_dropped = polled.subscription->dropped_objects;
        }
        if (polled.chunks.empty()) {
          break;
        }
        for (const auto& chunk : polled.chunks) {
          assemble(sink, binding, chunk);
        }
        if (polled.chunks.size() < 8) {
          break;
        }
      }
    }
    return true;
  }

  void succeed(const e3_subscription& predecessor) noexcept override
  {
    // From the admission on the store hands every object to the old streams and to the new ones. Each new stream
    // starts after the last object its predecessor took: none is lost in between, none sent twice.
    const auto& previous = static_cast<const telemetry_subscription&>(predecessor);
    for (auto& binding : streams) {
      for (const auto& old : previous.streams) {
        if (old.telemetry_id == binding.telemetry_id) {
          binding.taken_by_predecessor = old.taken;
          // The drop count that the records state goes on from that of the predecessor. An object that only one of
          // the two store subscriptions dropped while both were live is counted although it was delivered.
          binding.dropped_before = old.dropped_before + old.store_dropped + old.lost;
        }
      }
    }
    if (ring && previous.ring == ring) {
      // Both follow the same ring: the new one goes on where the old one stopped.
      cursor = previous.cursor;
    }
  }

  /// Makes the subscription a reader of the bulk ring. Its streams added afterwards may join feeds of the ring.
  void follow(std::shared_ptr<bulk_ring> ring_, uint32_t minimum_by_reference_bytes_)
  {
    ring                       = std::move(ring_);
    minimum_by_reference_bytes = minimum_by_reference_bytes_;
    ring->attach(*this);
  }

  const std::shared_ptr<bulk_ring>& followed() const noexcept { return ring; }

  std::vector<stream_binding> streams;
  /// The interval the RAN applies, after the stream floors.
  std::chrono::microseconds interval{0};

private:
  void lose(const stream_feed& feed) noexcept override
  {
    for (auto& binding : streams) {
      if (binding.feed == &feed) {
        ++binding.lost;
        ++uncounted_losses;
      }
    }
  }

  /// Delivers the objects of the ring that the subscription has not taken. Returns false if the association is full.
  bool drain_ring(e3_indication_sink& sink) noexcept
  {
    last_drain_ns = monotonic_ns();
    for (; uncounted_losses != 0; --uncounted_losses) {
      sink.count_dropped();
    }
    if (!sink.ready()) {
      stalled = true;
      return false;
    }
    ring->pump(sink);
    const auto& entries = ring->objects();
    if (!entries.empty() && cursor < entries.front().number) {
      // The objects in between left the ring; lose() counted those of this subscription.
      cursor = entries.front().number;
    }
    for (; uncounted_losses != 0; --uncounted_losses) {
      sink.count_dropped();
    }
    while (cursor < ring->next()) {
      if (!sink.ready()) {
        stalled = true;
        return false;
      }
      const auto& entry = entries[static_cast<std::size_t>(cursor - entries.front().number)];
      ++cursor;
      for (auto& binding : streams) {
        if (binding.feed != nullptr && binding.feed == entry.feed) {
          deliver(sink, binding, entry);
          break;
        }
      }
    }
    stalled = false;
    return true;
  }

  void deliver(e3_indication_sink& sink, stream_binding& binding, const bulk_entry& entry) noexcept
  {
    if (binding.taken_before(entry.route_epoch, entry.sequence)) {
      return;
    }
    binding.taken                     = {entry.route_epoch, entry.sequence};
    auto&                      region = *ring->shared_region();
    ocudu::span<const uint8_t> tensor = entry.tensor;
    if (entry.written) {
      tensor = region.bytes_of(*entry.written);
      if (tensor.size() != entry.written->byte_length) {
        // The row was taken by a later object while the association of this subscription was full.
        ++binding.lost;
        sink.count_dropped();
        return;
      }
    }
    if (!passes_filters(binding, entry.metadata)) {
      sink.count_filtered();
      return;
    }
    const bool by_reference = entry.written && entry.written->byte_length >= minimum_by_reference_bytes;
    send_object(sink,
                binding,
                entry.cell_id,
                entry.sequence,
                entry.route_epoch,
                entry.dropped_objects + binding.dropped_before + binding.lost,
                entry.metadata,
                tensor,
                by_reference ? &*entry.written : nullptr);
  }

  void assemble(e3_indication_sink& sink, stream_binding& binding, const portable_publication_chunk& chunk) noexcept
  {
    auto& assembly = binding.assembly;
    if (chunk.chunk_index == 0) {
      assembly.reset();
      assembly.active          = true;
      assembly.sequence        = chunk.publication_sequence;
      assembly.route_epoch     = chunk.route_epoch;
      assembly.cell_id         = chunk.cell_id;
      assembly.chunk_count     = chunk.chunk_count;
      assembly.next_index      = 0;
      assembly.tensor_size     = chunk.tensor_size;
      assembly.dropped_objects = chunk.dropped_objects;
      assembly.metadata        = chunk.metadata;
      if (binding.taken_before(chunk.route_epoch, chunk.publication_sequence)) {
        assembly.active   = false;
        assembly.skipping = true;
        return;
      }
      if (chunk.tensor_size > maximum_payload_bytes) {
        binding.taken = {chunk.route_epoch, chunk.publication_sequence};
        assembly.reset();
        sink.count_dropped();
        return;
      }
      assembly.tensor.reserve(static_cast<std::size_t>(chunk.tensor_size));
    } else if (assembly.skipping && chunk.publication_sequence == assembly.sequence &&
               chunk.route_epoch == assembly.route_epoch) {
      return;
    }
    if (!assembly.active || chunk.chunk_index != assembly.next_index || chunk.chunk_count != assembly.chunk_count ||
        chunk.publication_sequence != assembly.sequence || chunk.route_epoch != assembly.route_epoch ||
        chunk.tensor_size != assembly.tensor_size ||
        assembly.tensor.size() + chunk.tensor_chunk.size() > assembly.tensor_size) {
      assembly.reset();
      sink.count_dropped();
      return;
    }
    assembly.tensor.insert(assembly.tensor.end(), chunk.tensor_chunk.begin(), chunk.tensor_chunk.end());
    ++assembly.next_index;
    if (assembly.next_index != assembly.chunk_count) {
      return;
    }
    binding.taken = {assembly.route_epoch, assembly.sequence};
    if (assembly.tensor.size() != assembly.tensor_size) {
      assembly.reset();
      sink.count_dropped();
      return;
    }
    if (!passes_filters(binding, assembly.metadata)) {
      sink.count_filtered();
    } else {
      send_object(sink,
                  binding,
                  assembly.cell_id,
                  assembly.sequence,
                  assembly.route_epoch,
                  assembly.dropped_objects + binding.dropped_before,
                  assembly.metadata,
                  assembly.tensor,
                  nullptr);
    }
    assembly.reset();
  }

  bool passes_filters(stream_binding& binding, ocudu::span<const uint8_t> metadata) noexcept
  {
    if (binding.rnti_filter.empty() && binding.minimum_interval_ns == 0) {
      return true;
    }
    const auto rnti = record_rnti(binding.interface_id, metadata);
    if (!binding.rnti_filter.empty()) {
      if (!rnti ||
          std::find(binding.rnti_filter.begin(), binding.rnti_filter.end(), *rnti) == binding.rnti_filter.end()) {
        return false;
      }
    }
    if (binding.minimum_interval_ns != 0) {
      const uint16_t key  = rnti.value_or(0);
      const uint64_t now  = monotonic_ns();
      auto&          last = binding.last_emission_ns[key];
      if (last != 0 && now - last < binding.minimum_interval_ns) {
        return false;
      }
      last = now;
      if (binding.last_emission_ns.size() > 4096) {
        binding.last_emission_ns.clear();
      }
    }
    return true;
  }

  /// Encodes one object and hands it to the sink. With \p row the tensor stays in that row of the shared region: the
  /// record is built without its bulk field, validated against the row bytes, and the indication carries the
  /// descriptor of the row.
  void send_object(e3_indication_sink&           sink,
                   stream_binding&               binding,
                   uint32_t                      cell_id,
                   uint64_t                      sequence,
                   uint64_t                      route_epoch,
                   uint64_t                      dropped_objects,
                   ocudu::span<const uint8_t>    metadata,
                   ocudu::span<const uint8_t>    tensor,
                   const e3_shared_region_write* row) noexcept
  {
    auto record = e3ap_codec::from_publication(
        binding.interface_id, cell_id, sequence, route_epoch, dropped_objects, metadata, tensor, row == nullptr);
    if (!record) {
      sink.count_dropped();
      return;
    }
    e3_indication indication;
    if (row != nullptr) {
      e3ap_posix_shared_location location;
      location.region_name = ring->shared_region()->name();
      location.row_index   = row->row_index;
      location.byte_offset = row->byte_offset;
      e3ap_tensor_descriptor descriptor;
      descriptor.memory_domain   = e3ap_memory_domain::shared_fd;
      descriptor.location        = location;
      descriptor.byte_length     = row->byte_length;
      descriptor.generation      = row->generation;
      descriptor.element_type    = element_type_of(binding.interface_id);
      descriptor.lease_expiry_ns = row->lease_expiry_ns;
      indication.by_reference    = std::move(descriptor);
    }
    auto encoded = e3ap_codec::encode(*record.value);
    if (!encoded) {
      sink.count_dropped();
      return;
    }
    indication.telemetry_id = binding.telemetry_id;
    if (clock.available()) {
      // The records of the PHY carry the slot of the reception; it becomes the radio time of the indication.
      if (const auto slot = std::visit(radio_slot_reader{}, record.value->object)) {
        indication.radio_time = clock.at(cell_id, slot->sfn, slot->slot, slot->numerology);
      }
    }
    indication.payload = *encoded.value;
    static_cast<void>(sink.send(indication));
  }

  std::shared_ptr<portable_data_store> store;
  /// Largest object that the function delivers.
  uint32_t    maximum_payload_bytes;
  radio_clock clock;
  /// Ring that a subscription by reference follows.
  std::shared_ptr<bulk_ring> ring;
  /// Size from which the subscription takes an object by reference.
  uint32_t minimum_by_reference_bytes{};
  /// Objects that the ring passed and that the agent has not counted as dropped yet.
  uint64_t uncounted_losses{};
};

class telemetry_function final : public e3_ran_function
{
public:
  telemetry_function(std::shared_ptr<portable_data_store> store_, telemetry_function_config config_) :
    store(std::move(store_)), config(std::move(config_)), clock(config.slot_control)
  {
    telemetry_ran_function_data data;
    data.streams               = config.streams;
    data.maximum_object_bytes  = config.maximum_payload_bytes;
    data.maximum_subscriptions = config.maximum_subscriptions;
    for (auto& stream : data.streams) {
      if (stream.cell_ids.empty()) {
        stream.cell_ids = config.cell_ids;
      }
    }
    auto encoded = e3ap_codec::encode(data);
    if (!encoded) {
      throw std::runtime_error("cannot encode the telemetry RAN function data: " + encoded.detail);
    }
    function.ran_function_identifier = e3ap_ran_function_telemetry;
    for (const auto& stream : config.streams) {
      function.telemetry_identifiers.push_back(stream.telemetry_id);
    }
    function.ran_function_data    = std::move(*encoded.value);
    function.ran_function_name    = "E3SM-OCUDU-PHY-DATA";
    function.ran_function_version = "1.0.0";
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    if (request.time_alignment) {
      return e3_subscription_admission::refuse(e3ap_cause::invalid_request,
                                               "the streams of this RAN function follow the events of the PHY and "
                                               "cannot be slot aligned");
    }
    telemetry_subscription_data data;
    if (!request.subscription_data.empty()) {
      auto decoded = e3ap_codec::decode_subscription(request.subscription_data);
      if (!decoded) {
        return e3_subscription_admission::refuse(
            e3ap_cause::invalid_request, "subscriptionData is not Telemetry-SubscriptionData: " + decoded.detail);
      }
      data = std::move(*decoded.value);
    }

    // The destructor of a subscription that is refused half way returns its streams to the store.
    auto     created    = std::make_unique<telemetry_subscription>(store, config.maximum_payload_bytes, clock);
    uint64_t granted_us = 0;
    if (context.regions != nullptr) {
      // Every subscription by reference follows the one ring of the function, whose region the agent lends.
      auto shared = ring.lock();
      if (!shared) {
        std::string detail;
        auto        region = context.regions->create_region(config.maximum_payload_bytes, detail);
        if (!region) {
          return e3_subscription_admission::refuse(e3ap_cause::resource_exhausted, std::move(detail));
        }
        shared = std::make_shared<bulk_ring>(store, std::move(region), config.maximum_payload_bytes);
        ring   = shared;
      }
      created->follow(std::move(shared), context.minimum_by_reference_bytes);
    }
    for (const uint16_t telemetry_id : request.telemetry_identifiers) {
      const auto* record    = stream_record(telemetry_id);
      const auto  interface = telemetry_interface_for(telemetry_id);
      if (record == nullptr || !interface) {
        return e3_subscription_admission::refuse(
            e3ap_cause::unsupported_identifier, "unknown telemetry identifier " + std::to_string(telemetry_id));
      }
      if (std::any_of(created->streams.begin(), created->streams.end(), [&](const auto& item) {
            return item.telemetry_id == telemetry_id;
          })) {
        return e3_subscription_admission::refuse(e3ap_cause::unsupported_identifier, "telemetry identifier repeated");
      }
      telemetry_subscription_config config_for;
      config_for.telemetry_id = telemetry_id;
      for (const auto& candidate : data.configs) {
        if (candidate.telemetry_id == telemetry_id) {
          config_for = candidate;
        }
      }
      stream_binding binding;
      binding.telemetry_id = telemetry_id;
      binding.interface_id = *interface;
      binding.store_id     = store_identifier(context, telemetry_id);
      binding.rnti_filter  = config_for.rnti_filter;
      // The subscriber's request (per-telemetry config first, then the
      // procedure-level periodicity) becomes the producer's capture demand;
      // an unspecified request keeps the advertised default floor. The
      // carrier thins this subscription back to its own interval when another
      // subscriber drives the producer faster, with 10 % slack so capture
      // jitter never halves the rate.
      auto requested_interval = request.periodicity;
      if (config_for.minimum_interval_ms) {
        requested_interval = std::chrono::milliseconds(*config_for.minimum_interval_ms);
      }
      uint64_t effective_us = requested_interval ? static_cast<uint64_t>(requested_interval->count())
                                                 : record->minimum_interval_us.value_or(0);
      // Enforce the advertised hardFloorIntervalUs at admission: it "bounds what
      // any subscriber may request", so a faster request must not drive the
      // store's demand signal below the operator's floor.
      effective_us                = std::max(effective_us, record->hard_floor_interval_us.value_or(0));
      binding.minimum_interval_ns = effective_us * 1000ULL - effective_us * 100ULL;
      granted_us                  = std::max(granted_us, effective_us);

      portable_subscription_request store_request;
      store_request.subscription_id = binding.store_id;
      store_request.interface_id    = binding.interface_id;
      store_request.cell_id         = config_for.cell_id ? std::optional<uint32_t>(*config_for.cell_id) : std::nullopt;
      store_request.sample_every_n  = config_for.sample_every_n;
      store_request.queue_depth_chunks    = telemetry_queue_depth(telemetry_id, config.queue_depth_chunks);
      store_request.maximum_chunk_bytes   = 64 * 1024;
      store_request.lease_us              = config.lease_us;
      store_request.drop_policy           = to_store_policy(config_for.drop_policy);
      store_request.requested_interval_us = effective_us;
      if (created->followed()) {
        std::string detail;
        binding.feed =
            created->followed()->join(telemetry_id, store_request, context.minimum_by_reference_bytes, detail);
        if (binding.feed == nullptr) {
          return e3_subscription_admission::refuse(e3ap_cause::resource_exhausted,
                                                   "store rejected telemetry " + std::to_string(telemetry_id) + ": " +
                                                       detail);
        }
      } else {
        auto admitted = store->subscribe(store_request);
        if (!admitted) {
          return e3_subscription_admission::refuse(e3ap_cause::resource_exhausted,
                                                   "store rejected telemetry " + std::to_string(telemetry_id) + ": " +
                                                       admitted.detail);
        }
      }
      binding.store_request = store_request;
      created->streams.push_back(std::move(binding));
    }
    // One interval describes the subscription: the slowest of its streams after their floors.
    created->interval = std::chrono::microseconds(granted_us);
    return {std::move(created), e3ap_cause::unspecified, {}};
  }

private:
  const telemetry_stream_record* stream_record(uint16_t telemetry_id) const noexcept
  {
    for (const auto& stream : config.streams) {
      if (stream.telemetry_id == telemetry_id) {
        return &stream;
      }
    }
    return nullptr;
  }

  static management::identifier store_identifier(const e3_subscription_context& context, uint16_t telemetry_id) noexcept
  {
    management::identifier id;
    std::memcpy(id.bytes.data(), "E3AP", 4);
    const auto association = static_cast<uint32_t>(context.peer.association_id);
    std::memcpy(id.bytes.data() + 4, &association, sizeof(association));
    std::memcpy(id.bytes.data() + 8, &context.subscription_id, sizeof(context.subscription_id));
    std::memcpy(id.bytes.data() + 10, &telemetry_id, sizeof(telemetry_id));
    id.bytes[12] = static_cast<uint8_t>(context.peer.dapp_id >> 8);
    id.bytes[13] = static_cast<uint8_t>(context.peer.dapp_id);
    id.bytes[14] = context.generation;
    return id;
  }

  std::shared_ptr<portable_data_store> store;
  telemetry_function_config            config;
  radio_clock                          clock;
  e3ap_ran_function_definition         function;
  /// Ring of the subscriptions by reference. It lives while one of them does.
  std::weak_ptr<bulk_ring> ring;
};

} // namespace

std::unique_ptr<e3_ran_function> ocudu::dapp::e3::create_telemetry_function(std::shared_ptr<portable_data_store> store,
                                                                            telemetry_function_config config)
{
  return std::make_unique<telemetry_function>(std::move(store), std::move(config));
}
