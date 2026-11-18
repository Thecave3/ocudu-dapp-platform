// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#include "telemetry_function.h"
#include "ocudu/dapp/e3/e3ap_codec.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/shared_region.h"
#include <algorithm>
#include <chrono>
#include <cstring>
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
  /// Chunks go straight into the shared-region row (by-reference delivery).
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
  /// Route epoch and sequence of the last object taken whole from the store.
  std::optional<std::pair<uint64_t, uint64_t>> taken;
  /// Route epoch and sequence up to which the binding this one replaced took objects: the store
  /// handed them to both while the subscription was modified, and this one passes them over.
  std::optional<std::pair<uint64_t, uint64_t>> taken_by_predecessor;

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

/// Streams of the portable data store that one subscription holds.
class telemetry_subscription final : public e3_subscription
{
public:
  telemetry_subscription(std::shared_ptr<portable_data_store> store_, uint32_t maximum_payload_bytes_) :
    store(std::move(store_)), maximum_payload_bytes(maximum_payload_bytes_)
  {
  }

  ~telemetry_subscription() override
  {
    for (const auto& binding : streams) {
      static_cast<void>(store->unsubscribe(binding.store_id));
    }
  }

  std::optional<std::chrono::microseconds> granted_interval() const noexcept override
  {
    return streams.empty() ? std::nullopt : std::optional<std::chrono::microseconds>(interval);
  }

  bool drain(e3_indication_sink& sink) noexcept override
  {
    for (auto& binding : streams) {
      for (unsigned round = 0; round != 8; ++round) {
        if (!sink.ready()) {
          return false;
        }
        auto polled = store->poll(binding.store_id, 8);
        if (!polled) {
          if (polled.code == portable_subscription_code::not_found) {
            // The lease lapsed (for example while the association was stalled); renew.
            static_cast<void>(store->subscribe(binding.store_request));
            binding.assembly.reset();
          }
          break;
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
        }
      }
    }
  }

  std::vector<stream_binding> streams;
  /// The interval the RAN applies, after the stream floors.
  std::chrono::microseconds interval{0};

private:
  void assemble(e3_indication_sink& sink, stream_binding& binding, const portable_publication_chunk& chunk) noexcept
  {
    auto& assembly = binding.assembly;
    auto* region   = sink.region();
    if (chunk.chunk_index == 0) {
      if (assembly.direct && region != nullptr) {
        region->abort();
      }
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
      // By reference: decide at chunk 0 (filters only need the metadata) and
      // stream the chunks straight into the shared-region row, so the tensor
      // is copied exactly once on this thread and never assembled in between.
      if (region != nullptr && chunk.tensor_size >= sink.minimum_by_reference_bytes()) {
        if (!passes_filters(binding, assembly)) {
          sink.count_filtered();
          binding.taken     = {chunk.route_epoch, chunk.publication_sequence};
          assembly.active   = false;
          assembly.skipping = true;
          return;
        }
        if (!region->begin(chunk.publication_sequence,
                           chunk.route_epoch,
                           binding.telemetry_id,
                           static_cast<uint16_t>(chunk.cell_id),
                           chunk.tensor_size)) {
          assembly.reset();
          sink.count_dropped();
          return;
        }
        assembly.direct = true;
      } else {
        assembly.tensor.reserve(static_cast<std::size_t>(chunk.tensor_size));
      }
    } else if (assembly.skipping && chunk.publication_sequence == assembly.sequence &&
               chunk.route_epoch == assembly.route_epoch) {
      return;
    }
    if (!assembly.active || chunk.chunk_index != assembly.next_index || chunk.chunk_count != assembly.chunk_count ||
        chunk.publication_sequence != assembly.sequence || chunk.route_epoch != assembly.route_epoch ||
        chunk.tensor_size != assembly.tensor_size ||
        (assembly.direct ? false : assembly.tensor.size() + chunk.tensor_chunk.size() > assembly.tensor_size)) {
      if (assembly.direct && region != nullptr) {
        region->abort();
      }
      assembly.reset();
      sink.count_dropped();
      return;
    }
    if (assembly.direct) {
      if (!region->append(chunk.tensor_chunk)) {
        region->abort();
        assembly.reset();
        sink.count_dropped();
        return;
      }
    } else {
      assembly.tensor.insert(assembly.tensor.end(), chunk.tensor_chunk.begin(), chunk.tensor_chunk.end());
    }
    ++assembly.next_index;
    if (assembly.next_index != assembly.chunk_count) {
      return;
    }
    binding.taken = {assembly.route_epoch, assembly.sequence};
    if (assembly.direct) {
      auto written = region->commit();
      if (!written) {
        assembly.reset();
        sink.count_dropped();
        return;
      }
      publish_object(sink, binding, written);
    } else {
      if (assembly.tensor.size() != assembly.tensor_size) {
        assembly.reset();
        sink.count_dropped();
        return;
      }
      publish_object(sink, binding, std::nullopt);
    }
    assembly.reset();
  }

  bool passes_filters(stream_binding& binding, const object_assembly& assembly) noexcept
  {
    if (binding.rnti_filter.empty() && binding.minimum_interval_ns == 0) {
      return true;
    }
    const auto rnti = record_rnti(binding.interface_id, assembly.metadata);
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

  void publish_object(e3_indication_sink&                          sink,
                      stream_binding&                              binding,
                      const std::optional<e3_shared_region_write>& written) noexcept
  {
    auto& assembly = binding.assembly;
    // In-band objects are filtered here; by-reference objects were filtered at chunk 0.
    if (!written && !passes_filters(binding, assembly)) {
      sink.count_filtered();
      return;
    }
    // By reference the tensor already sits in the row: the record is built
    // without its bulk field (validated against the row bytes, no copy) and
    // the indication carries the descriptor.
    auto*                            region = sink.region();
    const ocudu::span<const uint8_t> tensor_view =
        written ? region->bytes_of(*written) : ocudu::span<const uint8_t>(assembly.tensor);
    auto record = e3ap_codec::from_publication(binding.interface_id,
                                               assembly.cell_id,
                                               assembly.sequence,
                                               assembly.route_epoch,
                                               assembly.dropped_objects,
                                               assembly.metadata,
                                               tensor_view,
                                               !written.has_value());
    if (!record) {
      sink.count_dropped();
      return;
    }
    e3_indication indication;
    if (written) {
      e3ap_posix_shared_location location;
      location.region_name = region->name();
      location.row_index   = written->row_index;
      location.byte_offset = written->byte_offset;
      e3ap_tensor_descriptor descriptor;
      descriptor.memory_domain = e3ap_memory_domain::posix_shared;
      descriptor.location      = location;
      descriptor.byte_length   = written->byte_length;
      descriptor.generation    = written->generation;
      descriptor.element_type  = element_type_of(binding.interface_id);
      indication.by_reference  = std::move(descriptor);
    }
    auto encoded = e3ap_codec::encode(*record.value);
    if (!encoded) {
      sink.count_dropped();
      return;
    }
    indication.telemetry_id = binding.telemetry_id;
    indication.sequence     = assembly.sequence;
    indication.payload      = *encoded.value;
    static_cast<void>(sink.send(indication));
  }

  std::shared_ptr<portable_data_store> store;
  /// Largest object that the function delivers.
  uint32_t maximum_payload_bytes;
};

class telemetry_function final : public e3_ran_function
{
public:
  telemetry_function(std::shared_ptr<portable_data_store> store_, telemetry_function_config config_) :
    store(std::move(store_)), config(std::move(config_))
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
    auto     created    = std::make_unique<telemetry_subscription>(store, config.maximum_payload_bytes);
    uint64_t granted_us = 0;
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
      auto admitted                       = store->subscribe(store_request);
      if (!admitted) {
        return e3_subscription_admission::refuse(
            e3ap_cause::resource_exhausted,
            "store rejected telemetry " + std::to_string(telemetry_id) + ": " + admitted.detail);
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
  e3ap_ran_function_definition         function;
};

} // namespace

std::unique_ptr<e3_ran_function> ocudu::dapp::e3::create_telemetry_function(std::shared_ptr<portable_data_store> store,
                                                                            telemetry_function_config config)
{
  return std::make_unique<telemetry_function>(std::move(store), std::move(config));
}
