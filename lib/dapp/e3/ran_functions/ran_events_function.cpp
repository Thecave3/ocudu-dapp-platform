// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ran_events_function.h"
#include "radio_clock.h"
#include "region_holders.h"
#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

uint64_t monotonic_ns() noexcept
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

/// Copy of one seam record, as the drain worker hands it over.
struct queued_record {
  seams::seam_record_header header;
  /// Records that the subscription had lost on this stream when the record was queued.
  uint64_t dropped;
  uint8_t  payload[seams::max_record_payload_bytes];
  /// Payload of a record longer than \c payload: a message copy.
  std::vector<uint8_t> large;

  span<const uint8_t> bytes() const noexcept
  {
    return large.empty() ? span<const uint8_t>(payload, header.payload_bytes) : span<const uint8_t>(large);
  }
};

/// Slot snapshot that waits for the agent.
struct queued_snapshot {
  std::shared_ptr<const slot_snapshot> snapshot;
  /// Snapshots that the subscription had lost when this one was queued.
  uint64_t dropped;
};

/// One stream of one subscription.
struct stream_state {
  ran_events_stream stream;
  /// Seam that feeds the stream, or \c seams::seam_id::count for the slot snapshot.
  seams::seam_id            seam{seams::seam_id::count};
  std::deque<queued_record> queue;
  /// Records that the subscription lost: full queue, rate cap.
  uint64_t dropped{0};
  /// Records that the subscriptions which this one replaced in a modification lost.
  uint64_t dropped_before{0};
  /// Records that the ring of the seam had lost when the subscription started.
  uint64_t seam_dropped_base{0};
  uint32_t sample_counter{0};
  uint64_t last_sent_ns{0};
  /// Position in the seam of the last record handed to the agent.
  std::optional<uint32_t> last_taken;
  /// Position in the seam of the first record that the stream was offered, whether or not it kept it.
  std::optional<uint32_t> first_offered;

  // Slot snapshot stream.
  std::deque<queued_snapshot> snapshots;
  /// Count of the first and of the last snapshot that the sampler examined for the subscription.
  std::optional<uint64_t> first_seen_count;
  std::optional<uint64_t> last_seen_count;
  /// Count of the last snapshot handed to the agent.
  std::optional<uint64_t> last_taken_count;
};

/// Floor of the division of two integers, the divisor being positive.
int64_t floor_div(int64_t value, int64_t divisor) noexcept
{
  return value >= 0 ? value / divisor : -((-value + divisor - 1) / divisor);
}

class ran_events_function;

/// Returns the level of the slot snapshots that a subscription needs: the UE rows only with \c snapshotUes.
slot_snapshot_detail snapshot_detail_of(const ran_events_subscription_data& data) noexcept
{
  return data.snapshot_ues ? slot_snapshot_detail::full : slot_snapshot_detail::grants;
}

class ran_events_subscription final : public e3_subscription
{
public:
  explicit ran_events_subscription(ran_events_function& owner_) : owner(owner_) {}
  ~ran_events_subscription() override;

  std::optional<std::chrono::microseconds> granted_interval() const noexcept override { return interval; }
  bool                                     drain(e3_indication_sink& sink) noexcept override;
  void                                     succeed(const e3_subscription& predecessor) noexcept override;

  /// Offers a seam record to the streams of the subscription. Called with the mutex of the function held.
  void offer(seams::seam_id id, const seams::seam_record_header& header, span<const uint8_t> payload) noexcept;

  /// Returns true if the subscription delivers the snapshot of the given cell and slot. Called with the mutex of the
  /// function held.
  bool selects_snapshot(unsigned cell, const slot_clock_reading& taken) const noexcept;

  /// \brief Offers the snapshot of a slot to the subscription. Called with the mutex of the function held.
  ///
  /// Counts the slots of the grid that produced no snapshot since the last one offered.
  /// \return True if the subscription wants a copy of the snapshot.
  bool wants_snapshot(unsigned cell, const slot_clock_reading& taken) noexcept;
  void push_snapshot(std::shared_ptr<const slot_snapshot> snapshot) noexcept;

  /// Counts a snapshot that the subscription wanted and the sampler could not copy. Called with the mutex of the
  /// function held.
  void lose_snapshot() noexcept { ++streams.front().dropped; }

  bool passes_rnti(uint16_t rnti) const noexcept
  {
    return data.rnti_filter.empty() ||
           std::find(data.rnti_filter.begin(), data.rnti_filter.end(), rnti) != data.rnti_filter.end();
  }

  ran_events_function&         owner;
  ran_events_subscription_data data;
  std::vector<stream_state>    streams;
  std::chrono::microseconds    interval{0};
  /// Slot alignment and cell of the slot snapshot stream.
  std::optional<e3ap_time_alignment> alignment;
  uint16_t                           snapshot_cell{0};
  /// Count of the slot that the scheduler had last started when the subscription was admitted. The plane keeps the
  /// last snapshot written for an earlier reader; snapshots of slots before this one are not for this subscription.
  std::optional<uint64_t> first_snapshot_count;
  /// Token bucket of the rate cap, in records, and the time of its last refill.
  double   tokens{0};
  uint64_t tokens_ns{0};
  /// True once the subscription is registered with the function.
  bool registered{false};

  /// Region of the slot snapshots that the subscription delivers by reference. Null when it delivers in band.
  std::shared_ptr<e3_shared_region> region;
  /// Size from which a snapshot goes by reference.
  uint32_t minimum_by_reference_bytes{};

  std::vector<std::shared_ptr<e3_shared_region>> regions() const override
  {
    return region ? std::vector<std::shared_ptr<e3_shared_region>>{region}
                  : std::vector<std::shared_ptr<e3_shared_region>>{};
  }

private:
  bool drain_records(e3_indication_sink& sink, stream_state& stream) noexcept;
  bool drain_snapshots(e3_indication_sink& sink, stream_state& stream) noexcept;
  /// \brief Writes a slot snapshot into a row and sends its indication with the descriptor of the row.
  /// \return False if the snapshot goes in band: it is small, it does not fit a row, or no row is free.
  bool send_by_reference(e3_indication_sink& sink, stream_state& stream, const ran_events_record& record);
  bool send(e3_indication_sink& sink, stream_state& stream, span<const ran_events_record> records) noexcept;
  /// Moves into a stream the records, or the snapshots, that the stream it replaces captured before this subscription
  /// was admitted and did not deliver. Called with the mutex of the function held.
  void inherit_records(stream_state& stream, const stream_state& old) noexcept;
  void inherit_snapshots(stream_state& stream, const stream_state& old) noexcept;
};

class ran_events_function final : public e3_ran_function
{
public:
  explicit ran_events_function(ran_events_function_config config_) :
    config(std::move(config_)), clock(config.slot_control)
  {
    ran_events_function_data data;
    const auto               descriptors = seams::seam_registry::descriptors();
    for (uint16_t id = 1; ran_events_stream_name(id) != nullptr; ++id) {
      const auto                   stream = static_cast<ran_events_stream>(id);
      ran_events_stream_descriptor descriptor;
      descriptor.telemetry_id = id;
      descriptor.name         = ran_events_stream_name(id);
      if (const auto seam = ran_events_seam_of(stream)) {
        if (config.seams == nullptr || (*seam == seams::seam_id::msg_copy && !config.message_copy)) {
          continue;
        }
        const auto& source        = descriptors[static_cast<size_t>(*seam)];
        descriptor.trigger        = static_cast<uint8_t>(source.trigger);
        descriptor.record_version = source.record_version;
        descriptor.has_rnti = stream != ran_events_stream::fapi_tx_data && stream != ran_events_stream::fapi_rach &&
                              stream != ran_events_stream::slice_allocation &&
                              stream != ran_events_stream::seam_stats && stream != ran_events_stream::ngap_procedure &&
                              stream != ran_events_stream::e1ap_bearer && stream < ran_events_stream::pdcp_dl;
        if (stream == ran_events_stream::msg_copy) {
          // Copies of the application protocols carry no RNTI and pass the filter.
          descriptor.has_rnti = true;
        }
      } else {
        if (!clock.available()) {
          continue;
        }
        descriptor.trigger        = 1;
        descriptor.record_version = 1;
        descriptor.has_rnti       = true;
        descriptor.slot_aligned   = true;
      }
      function.telemetry_identifiers.push_back(id);
      data.streams.push_back(std::move(descriptor));
    }
    if (data.streams.empty()) {
      throw std::runtime_error("the RAN events function needs the seam drain worker or the slot control plane");
    }
    config.maximum_records_per_indication = std::clamp<uint16_t>(config.maximum_records_per_indication, 1, 256);
    config.queue_records                  = std::clamp<uint32_t>(config.queue_records, 1, 65536);
    config.queue_snapshots                = std::clamp<uint32_t>(config.queue_snapshots, 1, 1024);
    config.queue_message_copies           = std::clamp<uint32_t>(config.queue_message_copies, 1, config.queue_records);
    data.cells                            = config.cell_ids;
    data.maximum_records_per_indication   = config.maximum_records_per_indication;
    data.queue_records                    = config.queue_records;
    auto encoded                          = ran_events_codec::encode(data);
    if (!encoded) {
      throw std::runtime_error("cannot encode the RAN events function data: " + encoded.detail);
    }
    function.ran_function_identifier = config.ran_function_id;
    function.ran_function_data       = std::move(*encoded.value);
    function.ran_function_name       = "E3SM-OCUDU-RAN-EVENTS";
    function.ran_function_version    = "1.0.0";
    for (size_t i = 0; i != taps.size(); ++i) {
      taps[i].owner = this;
      taps[i].id    = static_cast<seams::seam_id>(i);
    }
  }

  ~ran_events_function() override { stop_sampler(); }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override;

  /// Removes a subscription from the function and releases the seams and the snapshots that it held.
  void remove(ran_events_subscription& subscription) noexcept;

  /// Hands a seam record to the subscriptions. Called by the seam drain worker.
  void on_seam_record(seams::seam_id id, const seams::seam_record_header& header, span<const uint8_t> payload) noexcept
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto* subscription : subscriptions) {
      subscription->offer(id, header, payload);
    }
  }

  ran_events_function_config config;
  radio_clock                clock;
  /// Protects the subscription list and the queues of the subscriptions.
  std::mutex mutex;

private:
  struct tap final : seams::seam_tap {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      owner->on_seam_record(id, header, payload);
    }
    ran_events_function* owner{nullptr};
    seams::seam_id       id{seams::seam_id::count};
    /// Number of subscription streams that the seam feeds. Touched by the worker of the agent only.
    unsigned users{0};
  };

  bool arm(seams::seam_id id) noexcept
  {
    auto& entry = taps[static_cast<size_t>(id)];
    if (entry.users == 0) {
      const seams::seam_id ids[] = {id};
      if (!config.seams->add_tap(entry, ids)) {
        return false;
      }
    }
    ++entry.users;
    return true;
  }

  void disarm(seams::seam_id id) noexcept
  {
    auto& entry = taps[static_cast<size_t>(id)];
    if (entry.users != 0 && --entry.users == 0) {
      config.seams->remove_tap(entry);
    }
  }

  void start_sampler();
  void stop_sampler() noexcept;
  void sampler_loop() noexcept;
  /// Hands one snapshot of a cell to the subscriptions that want it. Called by the sampler without the mutex.
  void sample(unsigned cell, const slot_cell_control& control, uint64_t number) noexcept;

  e3ap_ran_function_definition          function;
  std::array<tap, seams::nof_seams>     taps;
  std::vector<ran_events_subscription*> subscriptions;
  /// Number of subscriptions to the slot snapshot stream. Touched by the worker of the agent only.
  unsigned snapshot_users{0};
  /// Region of the slot snapshots delivered by reference. It lives while a subscription uses it. Touched by the
  /// worker of the agent only.
  region_holders<e3_shared_region> snapshot_regions;
  std::thread                      sampler;
  std::condition_variable          sampler_wake;
  bool                             sampler_stop{false};
};

// ---------------------------------------------------------------------------
// Subscription
// ---------------------------------------------------------------------------

ran_events_subscription::~ran_events_subscription()
{
  owner.remove(*this);
}

void ran_events_subscription::offer(seams::seam_id                   id,
                                    const seams::seam_record_header& header,
                                    span<const uint8_t>              payload) noexcept
{
  for (auto& stream : streams) {
    if (stream.seam != id) {
      continue;
    }
    if (!stream.first_offered) {
      stream.first_offered = header.sequence;
    }
    if (data.cell && header.cell != seams::seam_point::none && header.cell != *data.cell) {
      continue;
    }
    if (header.rnti != seams::seam_point::none && !passes_rnti(header.rnti)) {
      continue;
    }
    if (data.sample_every_n > 1 && (stream.sample_counter++ % data.sample_every_n) != 0) {
      continue;
    }
    if (data.maximum_records_per_second != 0) {
      // Token bucket of one second of records, on the clock of the records.
      const double rate = static_cast<double>(data.maximum_records_per_second);
      if (header.monotonic_ns > tokens_ns) {
        tokens    = std::min(rate, tokens + static_cast<double>(header.monotonic_ns - tokens_ns) * rate * 1e-9);
        tokens_ns = header.monotonic_ns;
      }
      if (tokens < 1.0) {
        ++stream.dropped;
        continue;
      }
      tokens -= 1.0;
    }
    // A message copy holds up to 8 KiB: its queue is shorter.
    const size_t limit =
        stream.seam == seams::seam_id::msg_copy ? owner.config.queue_message_copies : owner.config.queue_records;
    if (data.drop_policy == telemetry_drop_policy::coalesce_latest) {
      stream.queue.clear();
    } else if (stream.queue.size() >= limit) {
      ++stream.dropped;
      if (data.drop_policy == telemetry_drop_policy::drop_newest) {
        continue;
      }
      stream.queue.pop_front();
    }
    if (payload.size() > sizeof(queued_record::payload) && stream.seam != seams::seam_id::msg_copy) {
      ++stream.dropped;
      continue;
    }
    try {
      stream.queue.emplace_back();
      if (payload.size() > sizeof(queued_record::payload)) {
        stream.queue.back().large.assign(payload.begin(), payload.end());
      }
    } catch (...) {
      if (!stream.queue.empty() && stream.queue.back().large.empty() &&
          payload.size() > sizeof(queued_record::payload)) {
        stream.queue.pop_back();
      }
      ++stream.dropped;
      continue;
    }
    auto& record   = stream.queue.back();
    record.header  = header;
    record.dropped = stream.dropped;
    if (record.large.empty()) {
      std::memcpy(record.payload, payload.data(), payload.size());
    }
  }
}

bool ran_events_subscription::selects_snapshot(unsigned cell, const slot_clock_reading& taken) const noexcept
{
  if (!alignment || cell != snapshot_cell) {
    return false;
  }
  if (first_snapshot_count && taken.slot_count < *first_snapshot_count) {
    return false;
  }
  return radio_clock::slot_index(taken.slot) % alignment->every_n_slots == alignment->phase;
}

bool ran_events_subscription::wants_snapshot(unsigned cell, const slot_clock_reading& taken) noexcept
{
  if (!alignment || cell != snapshot_cell) {
    return false;
  }
  auto&          stream = streams.front();
  const int64_t  every  = alignment->every_n_slots;
  const int64_t  phase  = alignment->phase;
  const int64_t  index  = static_cast<int64_t>(radio_clock::slot_index(taken.slot));
  const uint64_t count  = taken.slot_count;
  if (first_snapshot_count && count < *first_snapshot_count) {
    return false;
  }
  // The count starts at the slot of the admission: its snapshot may have been decided before the cell had a reader.
  const std::optional<uint64_t> previous = stream.last_seen_count ? stream.last_seen_count : first_snapshot_count;
  if (previous && count > *previous) {
    // Aligned slots between the previous snapshot and this one that produced none: the scheduler skipped them, or
    // the sampler was further behind than the cell keeps snapshots.
    const int64_t gap   = static_cast<int64_t>(count - *previous);
    const int64_t first = index - gap;
    stream.dropped += static_cast<uint64_t>(floor_div(index - 1 - phase, every) - floor_div(first - phase, every));
  }
  if (!stream.first_seen_count) {
    stream.first_seen_count = count;
  }
  stream.last_seen_count = count;
  return (index % every) == phase;
}

void ran_events_subscription::push_snapshot(std::shared_ptr<const slot_snapshot> snapshot) noexcept
{
  auto& stream = streams.front();
  if (stream.snapshots.size() >= owner.config.queue_snapshots) {
    stream.snapshots.pop_front();
    ++stream.dropped;
  }
  try {
    stream.snapshots.push_back({std::move(snapshot), stream.dropped});
  } catch (...) {
    ++stream.dropped;
  }
}

bool ran_events_subscription::send(e3_indication_sink&           sink,
                                   stream_state&                 stream,
                                   span<const ran_events_record> records) noexcept
{
  auto encoded = ran_events_codec::encode(records);
  if (!encoded) {
    if (records.size() == 1) {
      sink.count_dropped();
      return true;
    }
    // One record that cannot be encoded does not take its batch with it.
    for (const auto& record : records) {
      send(sink, stream, span<const ran_events_record>(&record, 1));
    }
    return true;
  }
  e3_indication indication;
  indication.telemetry_id = static_cast<uint16_t>(stream.stream);
  indication.payload      = *encoded.value;
  // The indication states the slot of its first record that has one.
  for (const auto& record : records) {
    if (record.header.radio_time) {
      indication.radio_time = record.header.radio_time;
      break;
    }
  }
  static_cast<void>(sink.send(indication));
  return true;
}

bool ran_events_subscription::send_by_reference(e3_indication_sink&      sink,
                                                stream_state&            stream,
                                                const ran_events_record& record)
{
  if (!region || !region->next_row_free()) {
    return false;
  }
  const auto* body    = std::get_if<ran_events_snapshot>(&record.body);
  auto        encoded = ran_events_codec::encode(span<const ran_events_record>(&record, 1));
  if (body == nullptr || !encoded || encoded.value->size() < minimum_by_reference_bytes) {
    return false;
  }
  // The row takes the whole record. The indication carries the same record without its UE list, which is what makes
  // a snapshot large: a dApp reads the header and the grants at once, and the UEs from the row.
  ran_events_record abridged = record;
  abridged.body              = ran_events_snapshot{body->snapshot, false};
  auto summary               = ran_events_codec::encode(span<const ran_events_record>(&abridged, 1));
  if (!summary) {
    return false;
  }
  const auto written = region->write(
      record.header.sequence, 0, static_cast<uint16_t>(stream.stream), record.header.cell.value_or(0), *encoded.value);
  if (!written) {
    return false;
  }
  e3ap_posix_shared_location location;
  location.region_name = region->name();
  location.row_index   = written->row_index;
  location.byte_offset = written->byte_offset;
  e3ap_tensor_descriptor descriptor;
  descriptor.memory_domain   = e3ap_memory_domain::shared_fd;
  descriptor.location        = location;
  descriptor.byte_length     = written->byte_length;
  descriptor.generation      = written->generation;
  descriptor.element_type    = e3ap_element_type::uint8;
  descriptor.layout_id       = ran_events_layout_complete_indication;
  descriptor.lease_expiry_ns = written->lease_expiry_ns;
  e3_indication indication;
  indication.telemetry_id = static_cast<uint16_t>(stream.stream);
  indication.payload      = *summary.value;
  indication.by_reference = std::move(descriptor);
  indication.radio_time   = record.header.radio_time;
  static_cast<void>(sink.send(indication));
  return true;
}

bool ran_events_subscription::drain_records(e3_indication_sink& sink, stream_state& stream) noexcept
{
  // [Implementation-defined] Indications of one stream per turn of the agent.
  static constexpr unsigned max_batches = 16;
  const uint64_t            now         = monotonic_ns();
  if (interval.count() > 0 && stream.last_sent_ns != 0 &&
      now - stream.last_sent_ns < static_cast<uint64_t>(interval.count()) * 1000U) {
    return true;
  }
  const uint64_t seam_dropped = seams::seam_registry::instance().stats(stream.seam).dropped;
  const uint64_t ring_dropped = seam_dropped >= stream.seam_dropped_base ? seam_dropped - stream.seam_dropped_base : 0;
  std::vector<queued_record>     taken;
  std::vector<ran_events_record> records;
  for (unsigned batch = 0; batch != max_batches; ++batch) {
    if (!sink.ready()) {
      return false;
    }
    taken.clear();
    {
      std::lock_guard<std::mutex> lock(owner.mutex);
      const size_t count = std::min<size_t>(stream.queue.size(), owner.config.maximum_records_per_indication);
      try {
        taken.assign(stream.queue.begin(), stream.queue.begin() + static_cast<std::ptrdiff_t>(count));
      } catch (...) {
        return true;
      }
      stream.queue.erase(stream.queue.begin(), stream.queue.begin() + static_cast<std::ptrdiff_t>(count));
    }
    if (taken.empty()) {
      break;
    }
    records.clear();
    try {
      for (const auto& item : taken) {
        auto body = ran_events_body_from_seam(stream.seam, item.bytes());
        if (!body) {
          sink.count_dropped();
          continue;
        }
        ran_events_record record;
        if (item.header.cell != seams::seam_point::none) {
          record.header.cell = item.header.cell;
        }
        if ((item.header.flags & seams::seam_record_header::flag_has_slot) != 0) {
          record.header.radio_time = owner.clock.at(item.header.cell == seams::seam_point::none ? 0U : item.header.cell,
                                                    item.header.sfn,
                                                    item.header.slot,
                                                    item.header.numerology);
        }
        record.header.monotonic_ns = item.header.monotonic_ns;
        record.header.sequence     = item.header.sequence;
        record.header.dropped      = item.dropped + stream.dropped_before + ring_dropped;
        record.body                = std::move(*body);
        records.push_back(std::move(record));
      }
    } catch (...) {
      sink.count_dropped();
      continue;
    }
    stream.last_taken = taken.back().header.sequence;
    if (!records.empty()) {
      send(sink, stream, records);
      stream.last_sent_ns = now;
    }
    if (taken.size() < owner.config.maximum_records_per_indication) {
      break;
    }
  }
  return true;
}

bool ran_events_subscription::drain_snapshots(e3_indication_sink& sink, stream_state& stream) noexcept
{
  while (true) {
    if (!sink.ready()) {
      return false;
    }
    std::shared_ptr<const slot_snapshot> snapshot;
    uint64_t                             dropped = 0;
    {
      std::lock_guard<std::mutex> lock(owner.mutex);
      if (stream.snapshots.empty()) {
        return true;
      }
      snapshot = std::move(stream.snapshots.front().snapshot);
      dropped  = stream.snapshots.front().dropped + stream.dropped_before;
      stream.snapshots.pop_front();
    }
    stream.last_taken_count = snapshot->clock.slot_count;
    try {
      if (!data.rnti_filter.empty()) {
        // The filter selects the grants and the UEs of the snapshot.
        auto       filtered = std::make_shared<slot_snapshot>(*snapshot);
        const auto select   = [this](auto* list, uint16_t& count) {
          uint16_t kept = 0;
          for (uint16_t i = 0; i != count; ++i) {
            if (passes_rnti(list[i].rnti)) {
              list[kept++] = list[i];
            }
          }
          count = kept;
        };
        select(filtered->dl_grants, filtered->nof_dl_grants);
        select(filtered->ul_grants, filtered->nof_ul_grants);
        select(filtered->ues, filtered->nof_ues);
        snapshot = std::move(filtered);
      }
      ran_events_record record;
      record.header.cell = snapshot->cell_index;
      record.header.radio_time =
          owner.clock.at(snapshot->cell_index, snapshot->clock.slot, snapshot->clock.monotonic_ns);
      record.header.monotonic_ns = snapshot->clock.monotonic_ns;
      record.header.sequence     = static_cast<uint32_t>(snapshot->clock.slot_count);
      record.header.dropped      = dropped;
      record.body                = ran_events_snapshot{std::move(snapshot), data.snapshot_ues};
      if (!send_by_reference(sink, stream, record)) {
        send(sink, stream, span<const ran_events_record>(&record, 1));
      }
    } catch (...) {
      sink.count_dropped();
    }
  }
}

bool ran_events_subscription::drain(e3_indication_sink& sink) noexcept
{
  for (auto& stream : streams) {
    const bool more =
        stream.stream == ran_events_stream::slot_snapshot ? drain_snapshots(sink, stream) : drain_records(sink, stream);
    if (!more) {
      return false;
    }
  }
  return true;
}

void ran_events_subscription::succeed(const e3_subscription& predecessor) noexcept
{
  // Both subscriptions queued the records that arrived since this one was admitted. The predecessor delivered what
  // its parameters let it deliver; this one starts after the last of them, and takes over what the predecessor still
  // holds from before the admission: the batch that waited for the interval of the predecessor, and what the
  // association had no room for. Those records were captured under the parameters of the predecessor.
  const auto&                 previous = static_cast<const ran_events_subscription&>(predecessor);
  std::lock_guard<std::mutex> lock(owner.mutex);
  for (auto& stream : streams) {
    for (const auto& old : previous.streams) {
      if (old.stream != stream.stream) {
        continue;
      }
      // The loss count that the records state goes on from that of the predecessor: its own losses, and the losses
      // of the ring of the seam since the first subscription. A record that only one of the two lost while both were
      // registered is counted although it was delivered.
      stream.dropped_before    = old.dropped_before + old.dropped;
      stream.seam_dropped_base = old.seam_dropped_base;
      if (old.last_taken) {
        while (!stream.queue.empty() &&
               static_cast<int32_t>(stream.queue.front().header.sequence - *old.last_taken) <= 0) {
          stream.queue.pop_front();
        }
      }
      if (old.last_taken_count) {
        while (!stream.snapshots.empty() &&
               stream.snapshots.front().snapshot->clock.slot_count <= *old.last_taken_count) {
          stream.snapshots.pop_front();
        }
      }
      inherit_records(stream, old);
      inherit_snapshots(stream, old);
    }
  }
}

void ran_events_subscription::inherit_records(stream_state& stream, const stream_state& old) noexcept
{
  // The records of the predecessor that precede the first record offered to this stream. Later ones were offered to
  // both, and this stream kept those that its own parameters select.
  size_t count = old.queue.size();
  if (stream.first_offered) {
    count = 0;
    while (count != old.queue.size() &&
           static_cast<int32_t>(old.queue[count].header.sequence - *stream.first_offered) < 0) {
      ++count;
    }
  }
  if (count == 0) {
    return;
  }
  if (data.drop_policy == telemetry_drop_policy::coalesce_latest) {
    // The stream keeps one record, the latest: its own if it has one.
    if (!stream.queue.empty()) {
      return;
    }
    count = 1;
  }
  const auto first =
      data.drop_policy == telemetry_drop_policy::coalesce_latest ? old.queue.end() - 1 : old.queue.begin();
  size_t taken = 0;
  try {
    stream.queue.insert(stream.queue.begin(), first, first + static_cast<std::ptrdiff_t>(count));
    taken = count;
  } catch (...) {
    // Out of memory: the records are lost, and counted below.
  }
  // The loss count of this stream starts where that of the predecessor ended: an inherited record states that count.
  for (size_t i = 0; i != taken; ++i) {
    stream.queue[i].dropped = 0;
  }
  // The queue bound holds across the modification. What exceeds it leaves oldest first and is counted.
  while (stream.queue.size() > owner.config.queue_records) {
    stream.queue.pop_front();
    ++stream.dropped;
  }
  stream.dropped += count - taken;
}

void ran_events_subscription::inherit_snapshots(stream_state& stream, const stream_state& old) noexcept
{
  if (old.snapshots.empty()) {
    return;
  }
  // The snapshots of the predecessor of the slots before the first slot that the sampler examined for this stream.
  // Later ones were offered to both, and this stream kept those on its own grid.
  const uint64_t before = stream.first_seen_count.value_or(UINT64_MAX);
  size_t         count  = 0;
  while (count != old.snapshots.size() && old.snapshots[count].snapshot->clock.slot_count < before) {
    ++count;
  }
  size_t taken = 0;
  try {
    stream.snapshots.insert(
        stream.snapshots.begin(), old.snapshots.begin(), old.snapshots.begin() + static_cast<std::ptrdiff_t>(count));
    taken = count;
  } catch (...) {
  }
  for (size_t i = 0; i != taken; ++i) {
    stream.snapshots[i].dropped = 0;
  }
  while (stream.snapshots.size() > owner.config.queue_snapshots) {
    stream.snapshots.pop_front();
    ++stream.dropped;
  }
  stream.dropped += count - taken;
}

// ---------------------------------------------------------------------------
// Function
// ---------------------------------------------------------------------------

e3_subscription_admission ran_events_function::admit(const e3_subscription_context&   context,
                                                     const e3ap_subscription_request& request)
{
  const auto refuse = [](e3ap_cause cause, std::string detail) {
    return e3_subscription_admission::refuse(cause, std::move(detail));
  };
  auto created = std::make_unique<ran_events_subscription>(*this);
  if (!request.subscription_data.empty()) {
    auto decoded = ran_events_codec::decode_subscription(request.subscription_data);
    if (!decoded) {
      return refuse(e3ap_cause::invalid_request,
                    "subscriptionData is not RanEvents-SubscriptionData: " + decoded.detail);
    }
    created->data = std::move(*decoded.value);
  }
  created->interval = request.periodicity.value_or(std::chrono::microseconds(0));

  // A cell that the function does not serve has no record and no snapshot: the subscription would deliver nothing.
  const auto unserved = [this](uint16_t cell) {
    return !config.cell_ids.empty() &&
           std::find(config.cell_ids.begin(), config.cell_ids.end(), cell) == config.cell_ids.end();
  };
  const auto refuse_cell = [this, &refuse](const char* field, uint16_t cell) {
    std::string served;
    for (const uint16_t id : config.cell_ids) {
      served += (served.empty() ? "" : ", ") + std::to_string(id);
    }
    return refuse(e3ap_cause::invalid_request,
                  std::string(field) + " names cell " + std::to_string(cell) +
                      ", which this RAN function does not serve (cells: " + served + ")");
  };
  if (created->data.cell && unserved(*created->data.cell)) {
    return refuse_cell("the cell of RanEvents-SubscriptionData", *created->data.cell);
  }
  if (request.time_alignment && request.time_alignment->cell) {
    if (unserved(*request.time_alignment->cell)) {
      return refuse_cell("timeAlignment", *request.time_alignment->cell);
    }
    if (created->data.cell && *created->data.cell != *request.time_alignment->cell) {
      return refuse(e3ap_cause::invalid_request, "timeAlignment and RanEvents-SubscriptionData name different cells");
    }
  }

  bool has_snapshot = false;
  for (const uint16_t telemetry_id : request.telemetry_identifiers) {
    const auto stream = static_cast<ran_events_stream>(telemetry_id);
    if (std::any_of(created->streams.begin(), created->streams.end(), [stream](const stream_state& item) {
          return item.stream == stream;
        })) {
      return refuse(e3ap_cause::unsupported_identifier, "telemetry identifier repeated");
    }
    if (std::find(function.telemetry_identifiers.begin(), function.telemetry_identifiers.end(), telemetry_id) ==
        function.telemetry_identifiers.end()) {
      return refuse(e3ap_cause::unsupported_identifier,
                    "telemetry identifier " + std::to_string(telemetry_id) + " is not offered by the function");
    }
    stream_state state;
    state.stream = stream;
    if (const auto seam = ran_events_seam_of(stream)) {
      state.seam = *seam;
    } else {
      has_snapshot = true;
    }
    created->streams.push_back(std::move(state));
  }

  if (request.time_alignment) {
    if (!has_snapshot || created->streams.size() != 1) {
      return refuse(e3ap_cause::invalid_request,
                    "timeAlignment applies to slot.snapshot alone: the other streams follow the events of the RAN "
                    "and cannot be slot aligned");
    }
    if (request.time_alignment->phase >= request.time_alignment->every_n_slots) {
      return refuse(e3ap_cause::invalid_request, "the phase of timeAlignment is below everyNSlots");
    }
    const uint16_t cell = request.time_alignment->cell.value_or(
        created->data.cell.value_or(config.cell_ids.empty() ? uint16_t{0} : config.cell_ids.front()));
    auto* control = clock.cell(cell);
    if (control == nullptr) {
      return refuse(e3ap_cause::invalid_request, "timeAlignment names a cell that the DU does not have");
    }
    created->alignment     = request.time_alignment;
    created->snapshot_cell = cell;
    // The response states the interval in microseconds once the numerology of the cell is known.
    slot_clock_reading now;
    if (control->read_clock(now) && now.slot.valid()) {
      created->interval =
          std::chrono::microseconds((1000LL >> now.slot.numerology) * request.time_alignment->every_n_slots);
      created->first_snapshot_count = now.slot_count;
    }
  } else if (has_snapshot) {
    return refuse(e3ap_cause::invalid_request, "slot.snapshot is delivered on the slot grid and needs timeAlignment");
  }
  if (has_snapshot && context.regions != nullptr) {
    // The subscriptions by reference to the slot snapshot write their records into one region. The records of the
    // seams are small and stay in band.
    created->region = snapshot_regions.find(context.region_owner);
    if (!created->region) {
      std::string detail;
      // More rows than the other regions have: a snapshot per slot goes round eight rows in four milliseconds.
      created->region =
          context.regions->create_region(ran_events_maximum_snapshot_bytes, ran_events_snapshot_region_rows, detail);
      if (!created->region) {
        return refuse(e3ap_cause::resource_exhausted, std::move(detail));
      }
      snapshot_regions.set(context.region_owner, created->region);
    }
    created->minimum_by_reference_bytes = context.minimum_by_reference_bytes;
  }

  // Arm what the subscription names. A refusal half way releases what was armed through the destructor.
  for (auto& stream : created->streams) {
    if (stream.seam == seams::seam_id::count) {
      continue;
    }
    stream.seam_dropped_base = seams::seam_registry::instance().stats(stream.seam).dropped;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    try {
      subscriptions.push_back(created.get());
    } catch (...) {
      return refuse(e3ap_cause::resource_exhausted, "out of memory");
    }
    created->registered = true;
  }
  size_t nof_armed = 0;
  for (; nof_armed != created->streams.size(); ++nof_armed) {
    const auto& stream = created->streams[nof_armed];
    if (stream.seam != seams::seam_id::count && !arm(stream.seam)) {
      break;
    }
  }
  if (nof_armed != created->streams.size()) {
    // Only the seams armed so far are released with the subscription. The drain worker may be reading the streams.
    {
      std::lock_guard<std::mutex> lock(mutex);
      created->streams.resize(nof_armed);
    }
    return refuse(e3ap_cause::resource_exhausted, "a seam of the request cannot be armed");
  }
  if (created->alignment) {
    // The per-UE rows are written only while a subscription asks for them.
    clock.cell(created->snapshot_cell)->subscribe_snapshot(snapshot_detail_of(created->data));
    if (snapshot_users++ == 0) {
      try {
        start_sampler();
      } catch (...) {
        // The destructor of the subscription undoes the count and the snapshot reader.
        return refuse(e3ap_cause::resource_exhausted, "cannot start the slot snapshot sampler");
      }
    } else {
      sampler_wake.notify_all();
    }
  }
  return {std::move(created), e3ap_cause::unspecified, {}};
}

void ran_events_function::remove(ran_events_subscription& subscription) noexcept
{
  if (!subscription.registered) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    subscriptions.erase(std::remove(subscriptions.begin(), subscriptions.end(), &subscription), subscriptions.end());
  }
  // The taps are removed without the mutex: the drain worker may hold a record for this function.
  for (const auto& stream : subscription.streams) {
    if (stream.seam != seams::seam_id::count) {
      disarm(stream.seam);
    }
  }
  if (subscription.alignment) {
    clock.cell(subscription.snapshot_cell)->unsubscribe_snapshot(snapshot_detail_of(subscription.data));
    if (snapshot_users != 0 && --snapshot_users == 0) {
      stop_sampler();
    }
  }
}

void ran_events_function::start_sampler()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    sampler_stop = false;
  }
  sampler = std::thread([this]() { sampler_loop(); });
}

void ran_events_function::stop_sampler() noexcept
{
  if (!sampler.joinable()) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    sampler_stop = true;
  }
  sampler_wake.notify_all();
  sampler.join();
}

void ran_events_function::sample(unsigned cell, const slot_cell_control& control, uint64_t number) noexcept
{
  // The clock of the snapshot says whether a subscription wants it. Most snapshots are of slots that nobody wants.
  slot_clock_reading taken;
  if (!control.read_snapshot_clock(number, taken)) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (std::none_of(subscriptions.begin(), subscriptions.end(), [cell, &taken](const auto* subscription) {
          return subscription->selects_snapshot(cell, taken);
        })) {
      return;
    }
  }
  // Copied without the mutex: the agent and the seam drain worker do not wait for it.
  std::shared_ptr<slot_snapshot> copy;
  try {
    copy = std::make_shared<slot_snapshot>();
  } catch (...) {
  }
  if (copy != nullptr && (!control.read_snapshot(number, *copy) || copy->clock.slot_count != taken.slot_count)) {
    copy = nullptr;
  }
  std::lock_guard<std::mutex> lock(mutex);
  for (auto* subscription : subscriptions) {
    if (!subscription->wants_snapshot(cell, taken)) {
      continue;
    }
    if (copy != nullptr) {
      subscription->push_snapshot(copy);
    } else {
      subscription->lose_snapshot();
    }
  }
}

void ran_events_function::sampler_loop() noexcept
{
  // [Implementation-defined] Period at which the sampler looks for the snapshot of a new slot, and its longest sleep.
  static constexpr std::chrono::microseconds poll_period{100};
  static constexpr std::chrono::microseconds longest_sleep{5000};

  // Number of the next snapshot of each cell to look at. Zero while no subscription wants the cell.
  std::array<uint64_t, MAX_NOF_DU_CELLS> next_number{};
  std::array<bool, MAX_NOF_DU_CELLS>     wanted{};

  std::unique_lock<std::mutex> lock(mutex);
  while (!sampler_stop) {
    wanted.fill(false);
    for (const auto* subscription : subscriptions) {
      if (subscription->alignment) {
        wanted[subscription->snapshot_cell] = true;
      }
    }
    lock.unlock();

    // Slots until the next snapshot that a subscription wants, when all of them are far.
    int64_t  idle_slots = INT64_MAX;
    unsigned numerology = 0;
    for (unsigned cell = 0; cell != MAX_NOF_DU_CELLS; ++cell) {
      if (!wanted[cell]) {
        next_number[cell] = 0;
        continue;
      }
      auto*              control = clock.cell(cell);
      slot_clock_reading now;
      if (control == nullptr || !control->read_clock(now)) {
        idle_slots = 0;
        continue;
      }
      numerology = now.slot.numerology;
      // The cell keeps its last snapshots. The sampler takes every one that it has not seen: a scheduler that decides
      // several slots in a row, or a sampler that wakes late, does not cost a subscription its snapshot.
      const uint64_t published = control->nof_snapshots();
      if (next_number[cell] == 0) {
        // First look at the cell: the oldest snapshot that it keeps. The scheduler may have decided slots since the
        // subscription was admitted, before this thread first ran; a subscription does not select the snapshots of the
        // slots before its admission.
        next_number[cell] = published >= SLOT_SNAPSHOT_HISTORY ? published - SLOT_SNAPSHOT_HISTORY + 1 : 1;
      }
      if (published >= next_number[cell] + SLOT_SNAPSHOT_HISTORY) {
        // Further behind than the cell keeps snapshots. The subscriptions count the slots in between as lost.
        next_number[cell] = published - SLOT_SNAPSHOT_HISTORY + 1;
      }
      for (; next_number[cell] <= published; ++next_number[cell]) {
        sample(cell, *control, next_number[cell]);
      }
      lock.lock();
      const int64_t index = static_cast<int64_t>(radio_clock::slot_index(now.slot));
      for (const auto* subscription : subscriptions) {
        if (subscription->alignment && subscription->snapshot_cell == cell) {
          const int64_t every = subscription->alignment->every_n_slots;
          const int64_t ahead = ((subscription->alignment->phase - index) % every + every) % every;
          idle_slots          = std::min(idle_slots, ahead);
        }
      }
      lock.unlock();
    }

    // Sleep through the slots that nobody wants, and wake one slot ahead of the next wanted one.
    std::chrono::microseconds sleep = poll_period;
    if (idle_slots != INT64_MAX && idle_slots > 2) {
      sleep = std::min<std::chrono::microseconds>(longest_sleep,
                                                  std::chrono::microseconds((idle_slots - 1) * (1000LL >> numerology)));
    }
    lock.lock();
    sampler_wake.wait_for(lock, sleep, [this]() { return sampler_stop; });
  }
}

} // namespace

std::shared_ptr<e3_ran_function> ocudu::dapp::e3::create_ran_events_function(ran_events_function_config config)
{
  return std::make_shared<ran_events_function>(std::move(config));
}
