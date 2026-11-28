// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "isac_function.h"
#include "isac_processing.h"
#include "isac_tasks.h"
#include "radio_clock.h"
#include "region_holders.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/dapp/ipc/class_c_metadata.h"
#include "ocudu/dapp/use_cases/v1/spectrum.h"
#include "ocudu/dapp/use_cases/v1/srs_isac.h"
#include "ocudu/scheduler/dapp/quiet_reservation.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <stdexcept>
#include <unordered_map>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

/// [Implementation-defined] Bounds of the parameters of a subscription.
constexpr uint16_t maximum_delay_bins   = 4096;
constexpr uint16_t maximum_doppler_bins = 64;
constexpr uint16_t maximum_angle_bins   = 721;
constexpr uint16_t default_doppler_bins = 16;
constexpr uint16_t default_angle_bins   = 181;
constexpr double   default_threshold_db = 10.0;
/// [Implementation-defined] Sounding histories that one delay-Doppler product keeps, one per UE and resource.
constexpr std::size_t maximum_histories = 64;

uint64_t monotonic_ns() noexcept
{
  const auto value =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  return value > 0 ? static_cast<uint64_t>(value) : 1;
}

/// Source of a product in the portable data store. Zero: the product has none.
uint32_t source_of(uint16_t telemetry_id, const isac_product_config& config, bool spectrum_available) noexcept
{
  switch (telemetry_id) {
    case isac_product_iq_grid:
    case isac_product_power_spectrum:
      return OCUDU_DAPP_INTERFACE_SPECTRUM_V1;
    case isac_product_channel_frequency_response:
    case isac_product_channel_impulse_response:
    case isac_product_delay_doppler_map:
    case isac_product_angle_spectrum:
      return OCUDU_DAPP_INTERFACE_SRS_ISAC_V1;
    case isac_product_detections: {
      const auto source = config.detection_source.value_or(
          spectrum_available ? isac_detection_source::power_spectrum : isac_detection_source::channel_impulse_response);
      return source == isac_detection_source::power_spectrum ? OCUDU_DAPP_INTERFACE_SPECTRUM_V1
                                                             : OCUDU_DAPP_INTERFACE_SRS_ISAC_V1;
    }
    default:
      return 0;
  }
}

std::vector<uint8_t> to_bytes(const std::vector<float>& values)
{
  std::vector<uint8_t> out(values.size() * sizeof(float));
  if (!out.empty()) {
    std::memcpy(out.data(), values.data(), out.size());
  }
  return out;
}

std::vector<uint8_t> to_bytes(const std::vector<isac_processing::cf_t>& values)
{
  std::vector<uint8_t> out(values.size() * sizeof(isac_processing::cf_t));
  if (!out.empty()) {
    std::memcpy(out.data(), values.data(), out.size());
  }
  return out;
}

/// Soundings of one UE on one resource, for the delay-Doppler map.
struct sounding_history {
  std::deque<std::vector<isac_processing::cf_t>> responses;
  /// Slot of the last sounding, counted within the hyper frame.
  uint32_t last_slot{};
  /// Slots between the soundings of the history. Zero: one sounding so far.
  uint32_t gap_slots{};
  unsigned nof_pairs{};
  unsigned nof_delay_bins{};
  uint64_t last_use_ns{};
};

/// One product inside one subscription.
struct product_binding {
  uint16_t            telemetry_id{};
  uint32_t            source{};
  isac_product_config config;
  uint64_t            minimum_interval_ns{};
  /// Time of the last record per UE.
  std::unordered_map<uint32_t, uint64_t> last_emission_ns;
  uint64_t                               admitted{};
  std::map<uint64_t, sounding_history>   histories;
};

/// One interface of the store inside one subscription, and the object that is being put together from its chunks.
struct source_binding {
  uint32_t                      interface_id{};
  management::identifier        store_id;
  portable_subscription_request store_request;
  bool                          active{};
  bool                          skipping{};
  uint64_t                      sequence{};
  uint64_t                      route_epoch{};
  uint32_t                      cell_id{};
  uint32_t                      chunk_count{};
  uint32_t                      next_index{};
  uint64_t                      tensor_size{};
  uint64_t                      dropped_objects{};
  std::vector<uint8_t>          metadata;
  std::vector<uint8_t>          tensor;
  /// Route epoch and sequence of the last object taken whole from the store.
  std::optional<std::pair<uint64_t, uint64_t>> taken;
  /// Route epoch and sequence up to which the source that this one replaces took objects.
  std::optional<std::pair<uint64_t, uint64_t>> taken_by_predecessor;
  /// Drop counter of the store subscription at the last poll.
  uint64_t store_dropped{};
  /// Objects lost by the store subscriptions that this one continues.
  uint64_t dropped_before{};

  bool taken_before(uint64_t epoch, uint64_t number) noexcept
  {
    if (!taken_by_predecessor) {
      return false;
    }
    if (epoch == taken_by_predecessor->first && number <= taken_by_predecessor->second) {
      return true;
    }
    taken_by_predecessor.reset();
    return false;
  }
};

/// What the function knows of a cell.
struct cell_view {
  e3ap_isac_config::cell_config                config;
  std::optional<isac_processing::linear_array> array;
  /// Slot control of the cell, for its sensing state. Null without a slot control plane.
  slot_cell_control* control{nullptr};
};

/// State that the subscriptions share with their function.
struct function_state {
  std::shared_ptr<portable_data_store> store;
  isac_function_config                 config;
  radio_clock                          clock;
  std::map<uint16_t, cell_view>        cells;

  function_state(std::shared_ptr<portable_data_store> store_, isac_function_config config_) :
    store(std::move(store_)), config(std::move(config_)), clock(config.slot_control)
  {
  }

  const cell_view* cell(uint32_t cell_id) const noexcept
  {
    const auto found = cells.find(static_cast<uint16_t>(cell_id));
    return found != cells.end() ? &found->second : nullptr;
  }

  /// \brief Marks, in the plan of an uplink grid, the resource blocks that the sensing tasks of the cell and the
  /// sensing-slot schedule kept quiet in the slot of the grid.
  ///
  /// The plan comes from the receiver, which knows what was transmitted in the slot and nothing of what was withheld.
  /// The sensing state of the cell is read here, on the worker of the agent, when a record is made: nothing is added
  /// to the radio threads. The state remembers the windows that are over, so a grid that is read after the end of
  /// its window is still marked.
  void mark_reserved_quiet(uint32_t                        cell_id,
                           const ipc::class_c_observation& observation,
                           unsigned                        nof_blocks,
                           span<uint8_t>                   use) const noexcept
  {
    const cell_view* view = cell(cell_id);
    if (view == nullptr || view->control == nullptr || observation.numerology > 4) {
      return;
    }
    slot_clock_reading now;
    if (!view->control->read_clock(now) || !now.slot.valid() || now.slot.numerology != observation.numerology) {
      return;
    }
    // The slot of the grid is the occurrence of its frame and slot closest to the slot that the scheduler decides.
    const int64_t per_frame = radio_clock::slots_per_frame(observation.numerology);
    const int64_t period    = 1024 * per_frame;
    if (observation.sfn >= 1024 || observation.slot >= per_frame) {
      return;
    }
    int64_t distance = (static_cast<int64_t>(observation.sfn) * per_frame + observation.slot) -
                       (static_cast<int64_t>(now.slot.sfn) * per_frame + now.slot.slot);
    if (distance > period / 2) {
      distance -= period;
    } else if (distance < -period / 2) {
      distance += period;
    }
    if (distance < 0 && static_cast<uint64_t>(-distance) > now.slot_count) {
      return;
    }
    const uint64_t   slot_count = now.slot_count + static_cast<uint64_t>(distance);
    const slot_point slot{
        observation.numerology, static_cast<uint32_t>(observation.sfn), static_cast<uint32_t>(observation.slot)};
    // A copy of some kilobytes per grid record.
    if (!view->control->read_sensing_state(sensing_scratch)) {
      return;
    }
    static_cast<void>(
        isac_mark_reserved_quiet(sensing_scratch, config.isac.configured_schedule, slot_count, slot, nof_blocks, use));
  }

  /// Copy of the sensing state of the cell of the grid in hand. Touched by the worker of the agent only.
  mutable slot_sensing_state sensing_scratch;

  /// \brief Describes the sensing tasks of a cell: the schedule, the quiet window and the host reservations.
  /// \param[out] signature Value that changes when the description does.
  bool task_state(uint16_t cell_id, isac_task_state& out, e3ap_radio_time& time, uint64_t& signature) const
  {
    const cell_view* view = cell(cell_id);
    if (view == nullptr) {
      return false;
    }
    out      = {};
    out.cell = cell_id;
    slot_clock_reading now;
    slot_sensing_state sensing;
    const bool         running = view->control != nullptr && view->control->read_clock(now) && now.slot.valid() &&
                         view->control->read_sensing_state(sensing);
    out.monotonic_ns     = running ? now.monotonic_ns : 0;
    const auto& isac     = config.isac;
    auto        schedule = isac.configured_schedule;
    auto        origin   = isac_task_origin::configuration;
    unsigned    muted    = 0;
    if (running) {
      time = clock.at(cell_id, now.slot);
      if (sensing.schedule[0].valid && sensing.schedule[0].end_slot_count > now.slot_count) {
        schedule = sensing.schedule[0].schedule;
        origin   = isac_task_origin::e3_task;
      }
      for (const auto& window : sensing.quiet) {
        if (window.nof_ranges == 0 || window.end_slot_count <= now.slot_count ||
            window.end_slot_count <= window.first_slot_count) {
          continue;
        }
        isac_quiet_window_state entry;
        entry.origin          = isac_task_origin::e3_task;
        entry.dapp_identifier = window.owner;
        for (unsigned i = 0; i != window.nof_ranges; ++i) {
          entry.prb_ranges.push_back({window.ranges[i].first_prb, window.ranges[i].nof_prbs});
        }
        const auto first =
            to_slot_point_extended(now.slot) +
            static_cast<int>(static_cast<int64_t>(window.first_slot_count) - static_cast<int64_t>(now.slot_count));
        entry.start_frame = static_cast<uint16_t>(first.sfn());
        entry.start_slot  = static_cast<uint16_t>(first.slot_index());
        uint64_t length   = isac.budget_window_slots;
        if (window.end_slot_count != slot_sensing_no_end) {
          length               = window.end_slot_count - window.first_slot_count;
          entry.duration_slots = static_cast<uint32_t>(std::min<uint64_t>(length, 1048575));
          entry.remaining_slots =
              static_cast<uint32_t>(std::min<uint64_t>(window.end_slot_count - now.slot_count, 1048575));
        }
        if (&window == &sensing.quiet[0]) {
          muted += isac_window_permille(isac_nof_prbs(window), length, view->config.nof_prbs, isac.budget_window_slots);
        }
        out.quiet_windows.push_back(std::move(entry));
      }
      out.generation = sensing.generation;
    }
    if (schedule.enabled()) {
      out.sensing_schedule = isac_sensing_schedule{static_cast<uint16_t>(schedule.period_slots),
                                                   static_cast<uint16_t>(schedule.slot_offset),
                                                   static_cast<uint16_t>(schedule.duration_slots),
                                                   isac_quietness::no_new_uplink_data};
      out.schedule_origin  = origin;
      muted += isac_schedule_permille(schedule);
    }
    out.muted_permille = static_cast<uint16_t>(std::min(muted, 1000U));
    // The reservations that the host granted to the applications that run inside it.
    uint64_t reserved = 0;
    if (isac.reservations) {
      std::array<ocudu_dapp_quiet_period_reservation_v1, quiet_reservation_max_records> records{};
      const auto snapshot = isac.reservations->query(cell_id, monotonic_ns(), records);
      reserved            = snapshot.generation;
      for (uint32_t i = 0; i != snapshot.count && out.quiet_windows.size() < 64; ++i) {
        const auto& record = records[i];
        if (record.nof_prbs == 0 || (record.status != OCUDU_DAPP_RESERVATION_ACCEPTED_V1 &&
                                     record.status != OCUDU_DAPP_RESERVATION_CLAMPED_V1)) {
          continue;
        }
        isac_quiet_window_state entry;
        entry.origin         = isac_task_origin::host_application;
        entry.prb_ranges     = {{record.first_prb, record.nof_prbs}};
        entry.quietness      = static_cast<isac_quietness>(std::min<unsigned>(record.achieved_level, 3));
        entry.start_frame    = record.start.sfn;
        entry.start_slot     = record.start.slot;
        entry.duration_slots = std::max<uint32_t>(record.duration_slots, 1);
        if (record.repeat_count > 1 && record.repeat_period_slots != 0) {
          entry.repeat_period_slots = record.repeat_period_slots;
          entry.repeat_count        = record.repeat_count;
        }
        out.quiet_windows.push_back(std::move(entry));
      }
    }
    signature = (out.generation << 20U) ^ (reserved << 1U) ^ (out.quiet_windows.size() << 8U) ^ (running ? 1U : 0U);
    return true;
  }
};

/// The sensing tasks product of a subscription: its parameters, and what was last sent for each cell. Defined before
/// isac_subscription, which holds it in a std::optional: a class nested in isac_subscription with a default member
/// initializer is not default constructible before isac_subscription is complete, so clang rejects emplace().
struct isac_task_binding {
  isac_product_config          config;
  std::chrono::nanoseconds     interval{0};
  std::map<uint16_t, uint64_t> signature;
  std::map<uint16_t, uint64_t> sent_ns;
};

class isac_subscription final : public e3_subscription
{
public:
  explicit isac_subscription(std::shared_ptr<const function_state> state_) : state(std::move(state_)) {}

  ~isac_subscription() override
  {
    for (const auto& source : sources) {
      static_cast<void>(state->store->unsubscribe(source.store_id));
    }
  }

  std::optional<std::chrono::microseconds> granted_interval() const noexcept override
  {
    return products.empty() && !task_stream ? std::nullopt : std::optional<std::chrono::microseconds>(interval);
  }

  bool drain(e3_indication_sink& sink) noexcept override
  {
    if (task_stream && !drain_tasks(sink)) {
      return false;
    }
    for (auto& source : sources) {
      for (unsigned round = 0; round != 8; ++round) {
        if (!sink.ready()) {
          return false;
        }
        auto polled = state->store->poll(source.store_id, 8);
        if (!polled) {
          if (polled.code == portable_subscription_code::not_found) {
            // The lease lapsed. The store counts the drops of the renewed subscription from zero.
            static_cast<void>(state->store->subscribe(source.store_request));
            source.active = false;
            source.dropped_before += source.store_dropped;
            source.store_dropped = 0;
          }
          break;
        }
        if (polled.subscription) {
          source.store_dropped = polled.subscription->dropped_objects;
        }
        if (polled.chunks.empty()) {
          break;
        }
        for (const auto& chunk : polled.chunks) {
          assemble(sink, source, chunk);
        }
        if (polled.chunks.size() < 8) {
          break;
        }
      }
    }
    return true;
  }

  std::vector<std::shared_ptr<e3_shared_region>> regions() const override
  {
    return region ? std::vector<std::shared_ptr<e3_shared_region>>{region}
                  : std::vector<std::shared_ptr<e3_shared_region>>{};
  }

  /// Region of the function into whose rows the subscription writes its large tensors. Null: everything in band.
  std::shared_ptr<e3_shared_region> region;
  /// Size below which a tensor stays in band.
  uint32_t minimum_by_reference_bytes{};

  void succeed(const e3_subscription& predecessor) noexcept override
  {
    // The store hands every object to the old sources and to the new ones while the subscription is modified. Each
    // new source starts after the last object that its predecessor took.
    const auto& previous = static_cast<const isac_subscription&>(predecessor);
    for (auto& source : sources) {
      for (const auto& old : previous.sources) {
        if (old.interface_id == source.interface_id) {
          source.taken_by_predecessor = old.taken;
          source.dropped_before       = old.dropped_before + old.store_dropped;
        }
      }
    }
  }

  using task_binding = isac_task_binding;
  std::optional<task_binding> task_stream;

  std::vector<source_binding>  sources;
  std::vector<product_binding> products;
  /// Interval that the RAN applies: the slowest of the products.
  std::chrono::microseconds interval{0};

private:
  /// Sends the sensing tasks of each cell when they changed, and once per interval otherwise.
  bool drain_tasks(e3_indication_sink& sink) noexcept
  {
    try {
      const uint64_t now = monotonic_ns();
      for (const auto& [cell_id, view] : state->cells) {
        if (task_stream->config.cell && *task_stream->config.cell != cell_id) {
          continue;
        }
        isac_task_state record;
        e3ap_radio_time time;
        uint64_t        signature = 0;
        if (!state->task_state(cell_id, record, time, signature)) {
          continue;
        }
        const auto known   = task_stream->signature.find(cell_id);
        const bool changed = known == task_stream->signature.end() || known->second != signature;
        if (!changed && now - task_stream->sent_ns[cell_id] < static_cast<uint64_t>(task_stream->interval.count())) {
          continue;
        }
        if (!sink.ready()) {
          return false;
        }
        isac_indication indication{isac_product_kind::sensing_tasks, std::move(record)};
        auto            encoded = isac_codec::encode(indication);
        if (!encoded) {
          sink.count_dropped();
          continue;
        }
        e3_indication out;
        out.telemetry_id = isac_product_sensing_tasks;
        if (state->clock.available() && time.slots_per_frame != 0) {
          out.radio_time = time;
        }
        out.payload = *encoded.value;
        static_cast<void>(sink.send(out));
        task_stream->signature[cell_id] = signature;
        task_stream->sent_ns[cell_id]   = now;
      }
    } catch (...) {
      sink.count_dropped();
    }
    return true;
  }

  void assemble(e3_indication_sink& sink, source_binding& source, const portable_publication_chunk& chunk) noexcept
  {
    try {
      if (chunk.chunk_index == 0) {
        source.active          = true;
        source.skipping        = false;
        source.sequence        = chunk.publication_sequence;
        source.route_epoch     = chunk.route_epoch;
        source.cell_id         = chunk.cell_id;
        source.chunk_count     = chunk.chunk_count;
        source.next_index      = 0;
        source.tensor_size     = chunk.tensor_size;
        source.dropped_objects = chunk.dropped_objects;
        source.metadata        = chunk.metadata;
        source.tensor.clear();
        if (source.taken_before(chunk.route_epoch, chunk.publication_sequence)) {
          source.active   = false;
          source.skipping = true;
          return;
        }
        if (chunk.tensor_size > state->config.maximum_payload_bytes) {
          source.taken  = {chunk.route_epoch, chunk.publication_sequence};
          source.active = false;
          sink.count_dropped();
          return;
        }
        source.tensor.reserve(static_cast<std::size_t>(chunk.tensor_size));
      } else if (source.skipping && chunk.publication_sequence == source.sequence &&
                 chunk.route_epoch == source.route_epoch) {
        return;
      }
      if (!source.active || chunk.chunk_index != source.next_index || chunk.chunk_count != source.chunk_count ||
          chunk.publication_sequence != source.sequence || chunk.route_epoch != source.route_epoch ||
          chunk.tensor_size != source.tensor_size ||
          source.tensor.size() + chunk.tensor_chunk.size() > source.tensor_size) {
        source.active = false;
        sink.count_dropped();
        return;
      }
      source.tensor.insert(source.tensor.end(), chunk.tensor_chunk.begin(), chunk.tensor_chunk.end());
      if (++source.next_index != source.chunk_count) {
        return;
      }
      source.taken  = {source.route_epoch, source.sequence};
      source.active = false;
      if (source.tensor.size() != source.tensor_size) {
        sink.count_dropped();
        return;
      }
      if (source.interface_id == OCUDU_DAPP_INTERFACE_SPECTRUM_V1) {
        on_grid(sink, source);
      } else {
        on_sounding(sink, source);
      }
    } catch (...) {
      // Out of memory, or a product that cannot be encoded: the object is lost to this subscription.
      source.active = false;
      sink.count_dropped();
    }
  }

  /// Applies the cell and UE filters, the sampling and the rate of a product to one observation.
  bool admits(product_binding& product, uint32_t cell_id, std::optional<uint16_t> ue)
  {
    const auto& config = product.config;
    if (config.cell && *config.cell != cell_id) {
      return false;
    }
    if (!config.ue_filter.empty() &&
        (!ue || std::find(config.ue_filter.begin(), config.ue_filter.end(), *ue) == config.ue_filter.end())) {
      return false;
    }
    return true;
  }

  /// Applies the sampling and the rate of a product to a record that is ready to leave.
  bool paces(product_binding& product, std::optional<uint16_t> ue)
  {
    if (product.admitted++ % product.config.sample_every_n != 0) {
      return false;
    }
    if (product.minimum_interval_ns != 0) {
      const uint64_t now  = monotonic_ns();
      auto&          last = product.last_emission_ns[ue.value_or(0)];
      if (last != 0 && now - last < product.minimum_interval_ns) {
        return false;
      }
      last = now;
      if (product.last_emission_ns.size() > 4096) {
        product.last_emission_ns.clear();
      }
    }
    return true;
  }

  isac_product_header make_header(const source_binding&           source,
                                  const ipc::class_c_observation& observation,
                                  uint32_t                        subcarrier_spacing_hz,
                                  uint64_t                        observed_bandwidth_hz) const
  {
    isac_product_header header;
    header.cell              = static_cast<uint16_t>(source.cell_id);
    header.source_sequence   = source.sequence;
    header.dropped           = source.dropped_objects + source.dropped_before;
    header.monotonic_ns      = observation.observation_time_ns;
    const cell_view* cell    = state->cell(source.cell_id);
    uint64_t         carrier = observation.reference_frequency_hz;
    if (carrier == 0 && cell != nullptr) {
      carrier = cell->config.carrier_frequency_hz;
    }
    if (carrier != 0) {
      header.carrier_frequency_hz = carrier;
    }
    header.subcarrier_spacing_hz = std::max<uint32_t>(subcarrier_spacing_hz, 1);
    uint64_t bandwidth           = observed_bandwidth_hz;
    if (cell != nullptr && cell->config.nof_prbs != 0) {
      bandwidth = static_cast<uint64_t>(cell->config.nof_prbs) * 12U * header.subcarrier_spacing_hz;
    }
    header.bandwidth_hz = static_cast<uint32_t>(std::clamp<uint64_t>(bandwidth, 1, 4294967295U));
    // No receive chain of the RAN is calibrated: levels are relative to full scale.
    header.calibration.state = isac_calibration_state::uncalibrated;
    header.array_generation  = 1;
    return header;
  }

  /// Sends one record. A tensor of the size that the subscription asked for goes into the shared region.
  void send(e3_indication_sink&             sink,
            const product_binding&          product,
            const source_binding&           source,
            const ipc::class_c_observation& observation,
            isac_indication&                indication,
            isac_tensor*                    tensor)
  {
    e3_indication out;
    // A row that is still within its retention is not taken from the dApp that may be reading it: the record then
    // travels in band, as does a tensor that no row holds.
    const auto written = tensor != nullptr && region != nullptr && !tensor->data.empty() &&
                                 tensor->data.size() >= minimum_by_reference_bytes && region->next_row_free()
                             ? region->write(source.sequence,
                                             source.route_epoch,
                                             product.telemetry_id,
                                             static_cast<uint16_t>(source.cell_id),
                                             tensor->data)
                             : std::nullopt;
    if (written) {
      e3ap_posix_shared_location location;
      location.region_name = region->name();
      location.row_index   = written->row_index;
      location.byte_offset = written->byte_offset;
      e3ap_tensor_descriptor descriptor;
      descriptor.memory_domain   = e3ap_memory_domain::shared_fd;
      descriptor.location        = location;
      descriptor.byte_length     = written->byte_length;
      descriptor.generation      = written->generation;
      descriptor.element_type    = tensor->element_type;
      descriptor.lease_expiry_ns = written->lease_expiry_ns;
      for (const auto& axis : tensor->axes) {
        descriptor.dimensions.push_back(axis.size);
      }
      out.by_reference = std::move(descriptor);
      tensor->data.clear();
    }
    auto encoded = isac_codec::encode(indication);
    if (!encoded) {
      sink.count_dropped();
      return;
    }
    out.telemetry_id = product.telemetry_id;
    if (state->clock.available()) {
      out.radio_time = state->clock.at(source.cell_id, observation.sfn, observation.slot, observation.numerology);
    }
    out.payload = *encoded.value;
    static_cast<void>(sink.send(out));
  }

  void on_grid(e3_indication_sink& sink, source_binding& source)
  {
    ipc::class_c_spectrum_view view;
    if (!ipc::read_class_c_spectrum(source.metadata, view) || view.subcarriers == 0 || view.symbols == 0 ||
        view.rx_ports == 0) {
      sink.count_dropped();
      return;
    }
    const auto     element_type = static_cast<e3ap_element_type>(view.observation.element_type);
    const uint32_t spacing      = static_cast<uint32_t>(view.bandwidth_hz / view.subcarriers);
    const unsigned nof_blocks   = view.subcarriers / 12;

    isac_grid_product record;
    record.header                           = make_header(source, view.observation, spacing, view.bandwidth_hz);
    record.header.resource.first_symbol     = 0;
    record.header.resource.nof_symbols      = view.symbols;
    record.header.resource.first_subcarrier = 0;
    record.header.resource.subcarrier_step  = 1;
    record.header.resource.nof_subcarriers  = static_cast<uint16_t>(std::min<uint32_t>(view.subcarriers, 65535));
    record.nof_receive_ports                = view.rx_ports;
    if (!view.expected_use.empty() && view.expected_use.size() == static_cast<std::size_t>(view.symbols) * nof_blocks) {
      isac_expected_use use;
      use.nof_symbols         = view.symbols;
      use.nof_resource_blocks = static_cast<uint16_t>(nof_blocks);
      use.use.assign(view.expected_use.begin(), view.expected_use.end());
      use.complete = view.expected_use_complete;
      // The receiver states what was transmitted. What was kept quiet is the knowledge of the scheduler.
      state->mark_reserved_quiet(source.cell_id, view.observation, nof_blocks, use.use);
      record.expected_use = std::move(use);
    }
    // The centre of the carrier is subcarrier N/2 of the grid.
    const double first_offset = -0.5 * static_cast<double>(view.subcarriers) * spacing;

    std::vector<float> block_power;
    for (auto& product : products) {
      if (product.source != source.interface_id || !admits(product, source.cell_id, std::nullopt)) {
        continue;
      }
      if (product.telemetry_id == isac_product_iq_grid) {
        if (!paces(product, std::nullopt)) {
          sink.count_filtered();
          continue;
        }
        isac_grid_product out   = record;
        out.tensor.element_type = element_type;
        out.tensor.axes         = {{isac_axis_kind::receive_port, view.rx_ports, std::nullopt, std::nullopt},
                                   {isac_axis_kind::symbol, view.symbols, std::nullopt, std::nullopt},
                                   {isac_axis_kind::subcarrier, view.subcarriers, first_offset, double(spacing)}};
        out.tensor.unit         = isac_unit::amplitude;
        if (view.scale != 1.0F) {
          out.tensor.scale = view.scale;
        }
        out.tensor.data = source.tensor;
        isac_indication indication{isac_product_kind::iq_grid, std::move(out)};
        send(sink,
             product,
             source,
             view.observation,
             indication,
             &std::get<isac_grid_product>(indication.product).tensor);
        continue;
      }
      const bool by_block = product.telemetry_id == isac_product_detections ||
                            product.config.frequency_resolution == isac_frequency_resolution::resource_block;
      std::vector<float>  power;
      std::vector<float>& values = by_block ? block_power : power;
      if (values.empty() && !isac_processing::power_spectrum(source.tensor,
                                                             element_type,
                                                             view.scale,
                                                             view.rx_ports,
                                                             view.symbols,
                                                             view.subcarriers,
                                                             by_block ? 12 : 1,
                                                             values)) {
        sink.count_dropped();
        continue;
      }
      if (product.telemetry_id == isac_product_power_spectrum) {
        if (!paces(product, std::nullopt)) {
          sink.count_filtered();
          continue;
        }
        isac_grid_product out   = record;
        out.tensor.element_type = e3ap_element_type::fp32;
        out.tensor.axes         = {
            {isac_axis_kind::symbol, view.symbols, std::nullopt, std::nullopt},
            by_block
                        ? isac_axis{isac_axis_kind::resource_block, nof_blocks, first_offset + 6.0 * spacing, 12.0 * spacing}
                        : isac_axis{isac_axis_kind::subcarrier, view.subcarriers, first_offset, double(spacing)}};
        out.tensor.unit = isac_unit::power;
        out.tensor.data = to_bytes(values);
        isac_indication indication{isac_product_kind::power_spectrum, std::move(out)};
        send(sink,
             product,
             source,
             view.observation,
             indication,
             &std::get<isac_grid_product>(indication.product).tensor);
        continue;
      }
      // Emitters: energy on the blocks where the scheduler planned nothing.
      if (!paces(product, std::nullopt)) {
        sink.count_filtered();
        continue;
      }
      isac_detection_list list;
      list.header       = record.header;
      list.source       = isac_detection_source::power_spectrum;
      list.threshold_db = product.config.threshold_db.value_or(default_threshold_db);
      isac_processing::detect_emitters(values,
                                       view.symbols,
                                       nof_blocks,
                                       record.expected_use ? span<const uint8_t>(record.expected_use->use)
                                                           : span<const uint8_t>(),
                                       12.0 * spacing,
                                       *list.threshold_db,
                                       list.detections);
      isac_indication indication{isac_product_kind::detections, std::move(list)};
      send(sink, product, source, view.observation, indication, nullptr);
    }
  }

  void on_sounding(e3_indication_sink& sink, source_binding& source)
  {
    using isac_processing::cf_t;
    ipc::class_c_srs_view view;
    if (!ipc::read_class_c_srs(source.metadata, view) ||
        static_cast<e3ap_element_type>(view.observation.element_type) != e3ap_element_type::complex_fp32) {
      sink.count_dropped();
      return;
    }
    const unsigned nof_pairs = static_cast<unsigned>(view.rx_ports) * view.tx_ports;
    const unsigned nof_tones = view.frequency_points;
    if (nof_pairs == 0 || nof_tones == 0 ||
        source.tensor.size() != static_cast<std::size_t>(nof_pairs) * nof_tones * sizeof(cf_t)) {
      sink.count_dropped();
      return;
    }
    const std::optional<uint16_t> ue    = view.rnti != 0 ? std::optional<uint16_t>(view.rnti) : std::nullopt;
    const cell_view*              cell  = state->cell(source.cell_id);
    const auto*                   array = cell != nullptr && cell->array ? &*cell->array : nullptr;

    isac_product_header header = make_header(source, view.observation, view.subcarrier_spacing_hz, 0);
    // The publication does not state the symbols of the sounding within its slot.
    header.resource.first_symbol     = 0;
    header.resource.nof_symbols      = 14;
    header.resource.first_subcarrier = static_cast<uint16_t>(std::min<uint32_t>(view.first_subcarrier, 65535));
    header.resource.subcarrier_step  = view.comb_size;
    header.resource.nof_subcarriers  = static_cast<uint16_t>(std::min<uint32_t>(nof_tones, 65535));
    isac_sounding sounding;
    sounding.signal              = isac_sounding_signal::uplink_sounding;
    sounding.ue                  = ue;
    sounding.resource_identifier = view.srs_resource_id;
    sounding.nof_transmit_ports  = static_cast<uint8_t>(std::clamp<unsigned>(view.tx_ports, 1, 64));
    // A quantity that the estimator did not measure for this occasion is absent, never zero.
    const auto measured = [](float value) {
      return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    };
    sounding.noise_variance     = measured(view.noise_variance);
    sounding.reference_power_db = measured(view.rsrp_db);
    sounding.received_power_db  = measured(view.epre_db);
    // The estimate keeps the delay of the sounding: the estimator measures it and leaves it in the channel.
    if (view.timing_advance_ns != ipc::class_c_srs_ta_not_measured) {
      sounding.measured_delay_ns = view.timing_advance_ns;
    }

    const double tone_hz = static_cast<double>(view.comb_size) * view.subcarrier_spacing_hz;
    const double grid_hz =
        cell != nullptr && cell->config.nof_prbs != 0 ? 12.0 * cell->config.nof_prbs * view.subcarrier_spacing_hz : 0.0;
    const double first_offset = static_cast<double>(view.first_subcarrier) * view.subcarrier_spacing_hz - 0.5 * grid_hz;
    const unsigned         nof_fft    = isac_processing::transform_size(nof_tones);
    const double           delay_step = 1.0 / (static_cast<double>(nof_fft) * tone_hz);
    const double           wavelength = header.carrier_frequency_hz
                                            ? isac_processing::speed_of_light / static_cast<double>(*header.carrier_frequency_hz)
                                            : 0.0;
    const span<const cf_t> response(reinterpret_cast<const cf_t*>(source.tensor.data()),
                                    static_cast<std::size_t>(nof_pairs) * nof_tones);
    const auto             port_axes = [&view]() {
      return std::vector<isac_axis>{{isac_axis_kind::receive_port, view.rx_ports, std::nullopt, std::nullopt},
                                    {isac_axis_kind::transmit_port, view.tx_ports, std::nullopt, std::nullopt}};
    };

    // The windowed impulse response serves the detector and the delay-Doppler map; it is computed once.
    std::vector<cf_t> windowed;
    unsigned          windowed_bins     = 0;
    const auto        windowed_response = [&](unsigned bins) -> const std::vector<cf_t>& {
      if (windowed.empty() || windowed_bins != bins) {
        isac_processing::impulse_response(response, nof_pairs, nof_tones, nof_fft, bins, true, windowed);
        windowed_bins = bins;
      }
      return windowed;
    };

    for (auto& product : products) {
      if (product.source != source.interface_id || !admits(product, source.cell_id, ue)) {
        continue;
      }
      const unsigned delay_bins = std::min<unsigned>(product.config.nof_delay_bins.value_or(nof_fft), nof_fft);
      switch (product.telemetry_id) {
        case isac_product_channel_frequency_response: {
          if (!paces(product, ue)) {
            sink.count_filtered();
            break;
          }
          isac_channel_product out{header, sounding, {}};
          out.tensor.element_type = e3ap_element_type::complex_fp32;
          out.tensor.axes         = port_axes();
          out.tensor.axes.push_back({isac_axis_kind::subcarrier, nof_tones, first_offset, tone_hz});
          out.tensor.unit = isac_unit::channel_gain;
          out.tensor.data = source.tensor;
          isac_indication indication{isac_product_kind::channel_frequency_response, std::move(out)};
          send(sink,
               product,
               source,
               view.observation,
               indication,
               &std::get<isac_channel_product>(indication.product).tensor);
          break;
        }
        case isac_product_channel_impulse_response: {
          if (!paces(product, ue)) {
            sink.count_filtered();
            break;
          }
          std::vector<cf_t> taps;
          isac_processing::impulse_response(response, nof_pairs, nof_tones, nof_fft, delay_bins, false, taps);
          isac_channel_product out{header, sounding, {}};
          out.tensor.element_type = e3ap_element_type::complex_fp32;
          out.tensor.axes         = port_axes();
          out.tensor.axes.push_back({isac_axis_kind::delay, delay_bins, 0.0, delay_step});
          out.tensor.unit = isac_unit::channel_gain;
          out.tensor.data = to_bytes(taps);
          isac_indication indication{isac_product_kind::channel_impulse_response, std::move(out)};
          send(sink,
               product,
               source,
               view.observation,
               indication,
               &std::get<isac_channel_product>(indication.product).tensor);
          break;
        }
        case isac_product_angle_spectrum: {
          if (array == nullptr || !paces(product, ue)) {
            sink.count_filtered();
            break;
          }
          // The snapshots of a receive port are its tones towards every transmit port.
          isac_map_product   out{header, sounding, 1, std::nullopt, {}};
          const unsigned     bins = product.config.nof_angle_bins.value_or(default_angle_bins);
          std::vector<float> spectrum;
          isac_processing::angle_spectrum(response, view.rx_ports, view.tx_ports * nof_tones, *array, bins, spectrum);
          out.tensor.element_type = e3ap_element_type::fp32;
          out.tensor.axes         = {{isac_axis_kind::angle, bins, -90.0, 180.0 / (bins - 1)}};
          out.tensor.unit         = isac_unit::channel_power;
          out.tensor.data         = to_bytes(spectrum);
          isac_indication indication{isac_product_kind::angle_spectrum, std::move(out)};
          send(sink,
               product,
               source,
               view.observation,
               indication,
               &std::get<isac_map_product>(indication.product).tensor);
          break;
        }
        case isac_product_delay_doppler_map:
        case isac_product_detections: {
          const bool moving = product.telemetry_id == isac_product_delay_doppler_map ||
                              product.config.detection_source == isac_detection_source::delay_doppler_map;
          const double threshold = product.config.threshold_db.value_or(default_threshold_db);
          if (!moving) {
            if (!paces(product, ue)) {
              sink.count_filtered();
              break;
            }
            isac_detection_list list;
            list.header       = header;
            list.source       = isac_detection_source::channel_impulse_response;
            list.threshold_db = threshold;
            isac_processing::detect_paths(windowed_response(delay_bins),
                                          view.rx_ports,
                                          view.tx_ports,
                                          delay_bins,
                                          delay_step,
                                          threshold,
                                          array,
                                          delay_bins == nof_fft,
                                          list.detections);
            for (auto& detection : list.detections) {
              detection.ue = ue;
            }
            isac_indication indication{isac_product_kind::detections, std::move(list)};
            send(sink, product, source, view.observation, indication, nullptr);
            break;
          }
          // Every sounding enters the history, whatever the rate of the product: the Doppler axis needs them all.
          const unsigned nof_doppler = product.config.nof_doppler_bins.value_or(default_doppler_bins);
          const uint64_t key         = (static_cast<uint64_t>(source.cell_id) << 32U) |
                               (static_cast<uint64_t>(view.rnti) << 16U) | view.srs_resource_id;
          const uint32_t slots_per_frame = 10U << view.observation.numerology;
          const uint32_t period          = 1024U * slots_per_frame;
          const uint32_t slot            = (view.observation.sfn * slots_per_frame + view.observation.slot) % period;
          if (product.histories.size() >= maximum_histories && product.histories.count(key) == 0) {
            auto oldest = product.histories.begin();
            for (auto it = product.histories.begin(); it != product.histories.end(); ++it) {
              if (it->second.last_use_ns < oldest->second.last_use_ns) {
                oldest = it;
              }
            }
            product.histories.erase(oldest);
          }
          auto&          history = product.histories[key];
          const uint32_t gap     = (slot + period - history.last_slot) % period;
          // The Doppler transform needs soundings at one interval: another interval, or another shape, starts over.
          if (!history.responses.empty() && (history.nof_pairs != nof_pairs || history.nof_delay_bins != delay_bins ||
                                             gap == 0 || (history.gap_slots != 0 && gap != history.gap_slots))) {
            history.responses.clear();
            history.gap_slots = 0;
          } else if (!history.responses.empty()) {
            history.gap_slots = gap;
          }
          history.last_slot      = slot;
          history.nof_pairs      = nof_pairs;
          history.nof_delay_bins = delay_bins;
          history.last_use_ns    = monotonic_ns();
          history.responses.push_back(windowed_response(delay_bins));
          while (history.responses.size() > nof_doppler) {
            history.responses.pop_front();
          }
          if (history.responses.size() != nof_doppler) {
            break;
          }
          if (!paces(product, ue)) {
            sink.count_filtered();
            break;
          }
          const double interval_s   = history.gap_slots * 1e-3 / (1U << view.observation.numerology);
          const double doppler_step = 1.0 / (nof_doppler * interval_s);
          const std::vector<std::vector<cf_t>> observations(history.responses.begin(), history.responses.end());
          std::vector<float>                   map;
          std::vector<cf_t>                    spectra;
          isac_processing::delay_doppler_map(
              observations, nof_pairs, delay_bins, map, moving && array ? &spectra : nullptr);
          if (product.telemetry_id == isac_product_delay_doppler_map) {
            isac_map_product out{header, sounding, static_cast<uint16_t>(nof_doppler), interval_s, {}};
            out.tensor.element_type = e3ap_element_type::fp32;
            out.tensor.axes = {{isac_axis_kind::doppler, nof_doppler, -0.5 * nof_doppler * doppler_step, doppler_step},
                               {isac_axis_kind::delay, delay_bins, 0.0, delay_step}};
            out.tensor.unit = isac_unit::channel_power;
            out.tensor.data = to_bytes(map);
            isac_indication indication{isac_product_kind::delay_doppler_map, std::move(out)};
            send(sink,
                 product,
                 source,
                 view.observation,
                 indication,
                 &std::get<isac_map_product>(indication.product).tensor);
            break;
          }
          isac_detection_list list;
          list.header       = header;
          list.source       = isac_detection_source::delay_doppler_map;
          list.threshold_db = threshold;
          isac_processing::detect_moving_paths(map,
                                               spectra,
                                               view.rx_ports,
                                               view.tx_ports,
                                               nof_doppler,
                                               delay_bins,
                                               delay_step,
                                               doppler_step,
                                               wavelength,
                                               threshold,
                                               array,
                                               delay_bins == nof_fft,
                                               list.detections);
          for (auto& detection : list.detections) {
            detection.ue = ue;
          }
          isac_indication indication{isac_product_kind::detections, std::move(list)};
          send(sink, product, source, view.observation, indication, nullptr);
          break;
        }
        default:
          break;
      }
    }
  }

  std::shared_ptr<const function_state> state;
};

class isac_function final : public e3_ran_function
{
public:
  isac_function(std::shared_ptr<portable_data_store> store, isac_function_config config) :
    state(std::make_shared<function_state>(std::move(store), std::move(config)))
  {
    const auto& isac = state->config.isac;
    if (state->store == nullptr) {
      throw std::runtime_error("the E3SM-ISAC function needs the portable data store");
    }
    if (isac.tasks_enabled) {
      tasks = std::make_unique<isac_task_executor>(isac, state->config.slot_control);
    }
    isac_function_data& data        = advertised;
    bool                array_known = false;
    for (const auto& item : isac.cells) {
      if (item.nof_rx_ports == 0 || item.nof_rx_ports > 256 || item.nof_prbs > 275) {
        throw std::runtime_error("invalid cell of the E3SM-ISAC function");
      }
      cell_view view;
      view.config = item;
      isac_cell_context context;
      context.cell             = item.cell;
      context.physical_cell_id = item.pci;
      if (item.carrier_frequency_hz != 0) {
        context.carrier_frequency_hz = item.carrier_frequency_hz;
      }
      if (item.nof_prbs != 0) {
        context.nof_resource_blocks = item.nof_prbs;
      }
      if (item.subcarrier_spacing_hz != 0) {
        context.subcarrier_spacing_hz = item.subcarrier_spacing_hz;
        if (item.nof_prbs != 0) {
          context.bandwidth_hz = 12U * item.nof_prbs * item.subcarrier_spacing_hz;
        }
      }
      // The array is described as far as the configuration of the RAN goes: nothing is assumed.
      context.array.generation = 1;
      const bool linear = item.element_spacing_wavelengths.has_value() && *item.element_spacing_wavelengths > 0 &&
                          (!item.cross_polarised || item.nof_rx_ports % 2 == 0);
      if (linear) {
        context.array.layout                      = isac_array_layout::uniform_linear;
        context.array.element_spacing_wavelengths = *item.element_spacing_wavelengths;
        view.array  = isac_processing::linear_array{*item.element_spacing_wavelengths, item.cross_polarised};
        array_known = true;
      }
      for (unsigned port = 0; port != item.nof_rx_ports; ++port) {
        isac_array_port entry;
        entry.port = static_cast<uint8_t>(port);
        if (linear && item.carrier_frequency_hz != 0) {
          const unsigned element = item.cross_polarised ? port / 2 : port;
          entry.position = isac_position{element * *item.element_spacing_wavelengths * isac_processing::speed_of_light /
                                             static_cast<double>(item.carrier_frequency_hz),
                                         0.0,
                                         0.0};
        }
        if (linear && item.cross_polarised) {
          entry.polarisation =
              port % 2 == 0 ? isac_polarisation::orthogonal_first : isac_polarisation::orthogonal_second;
        }
        context.array.ports.push_back(entry);
      }
      if (state->clock.available()) {
        view.control = state->clock.cell(item.cell);
      }
      if (tasks) {
        context.minimum_lead_slots = tasks->minimum_lead_slots(item.cell);
        context.budget             = isac_task_budget{isac.budget_window_slots,
                                          isac.maximum_muted_permille,
                                          std::min<uint16_t>(isac.maximum_quiet_prbs, item.nof_prbs)};
      }
      data.cells.push_back(std::move(context));
      state->cells.emplace(item.cell, std::move(view));
    }

    const auto interval = [](std::chrono::microseconds value) {
      return value.count() > 0 ? std::optional<uint32_t>(static_cast<uint32_t>(value.count())) : std::nullopt;
    };
    const auto add = [&](uint16_t id, isac_product_kind kind, const char* name, std::optional<e3ap_element_type> type) {
      isac_product_descriptor product;
      product.telemetry_id           = id;
      product.kind                   = kind;
      product.name                   = name;
      product.element_type           = type;
      product.minimum_interval_us    = interval(isac.default_interval);
      product.hard_floor_interval_us = interval(isac.hard_floor_interval);
      product.maximum_tensor_bytes   = type ? state->config.maximum_payload_bytes : 0;
      product.by_reference           = type.has_value();
      data.products.push_back(std::move(product));
      function.telemetry_identifiers.push_back(id);
      return &data.products.back();
    };
    // A product is advertised when its source exists, and an angle when the array is known.
    if (isac.spectrum_source) {
      add(isac_product_iq_grid, isac_product_kind::iq_grid, "iqGrid", std::nullopt)->by_reference = true;
      data.products.back().maximum_tensor_bytes = state->config.maximum_payload_bytes;
      add(isac_product_power_spectrum, isac_product_kind::power_spectrum, "powerSpectrum", e3ap_element_type::fp32);
    }
    if (isac.srs_source) {
      add(isac_product_channel_frequency_response,
          isac_product_kind::channel_frequency_response,
          "channelFrequencyResponse",
          e3ap_element_type::complex_fp32);
      add(isac_product_channel_impulse_response,
          isac_product_kind::channel_impulse_response,
          "channelImpulseResponse",
          e3ap_element_type::complex_fp32)
          ->maximum_delay_bins  = maximum_delay_bins;
      auto* map                 = add(isac_product_delay_doppler_map,
                      isac_product_kind::delay_doppler_map,
                      "delayDopplerMap",
                      e3ap_element_type::fp32);
      map->maximum_delay_bins   = maximum_delay_bins;
      map->maximum_doppler_bins = maximum_doppler_bins;
      if (array_known) {
        add(isac_product_angle_spectrum, isac_product_kind::angle_spectrum, "angleSpectrum", e3ap_element_type::fp32)
            ->maximum_angle_bins = maximum_angle_bins;
      }
    }
    if (isac.spectrum_source || isac.srs_source) {
      auto* detections = add(isac_product_detections, isac_product_kind::detections, "detections", std::nullopt);
      if (isac.srs_source) {
        detections->maximum_delay_bins   = maximum_delay_bins;
        detections->maximum_doppler_bins = maximum_doppler_bins;
      }
    }
    add(isac_product_sensing_tasks, isac_product_kind::sensing_tasks, "sensingTasks", std::nullopt)
        ->minimum_interval_us                   = 1'000'000;
    data.products.back().hard_floor_interval_us = 1000;
    if (tasks) {
      // The scheduler keeps a quiet resource free of new uplink data; it enforces no stricter level.
      data.tasks.push_back({isac_task_sensing_schedule,
                            isac_task_kind::sensing_schedule,
                            "sensingSchedule",
                            true,
                            {isac_quietness::no_new_uplink_data}});
      data.tasks.push_back({isac_task_quiet_window,
                            isac_task_kind::quiet_window,
                            "quietWindow",
                            true,
                            {isac_quietness::no_new_uplink_data}});
      function.control_identifiers = {isac_task_sensing_schedule, isac_task_quiet_window};
    }
    data.maximum_subscriptions = static_cast<uint16_t>(std::min<uint32_t>(state->config.maximum_subscriptions, 1024));

    auto encoded = isac_codec::encode(data);
    if (!encoded) {
      throw std::runtime_error("cannot encode the E3SM-ISAC function data: " + encoded.detail);
    }
    function.ran_function_identifier = state->config.ran_function_id;
    function.ran_function_data       = std::move(*encoded.value);
    function.ran_function_name       = "E3SM-ISAC";
    function.ran_function_version    = "1.0.0";
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    const auto refuse = [](std::string detail) {
      return e3_subscription_admission::refuse(e3ap_cause::invalid_request, std::move(detail));
    };
    if (request.time_alignment) {
      return refuse("the products of this RAN function follow the observations of the receiver and cannot be slot "
                    "aligned");
    }
    isac_subscription_data data;
    if (!request.subscription_data.empty()) {
      auto decoded = isac_codec::decode_subscription(request.subscription_data);
      if (!decoded) {
        return refuse("subscriptionData is not ISAC-SubscriptionData: " + decoded.detail);
      }
      data = std::move(*decoded.value);
    }
    const auto& isac = state->config.isac;
    for (const auto& item : data.configs) {
      if (std::find(request.telemetry_identifiers.begin(), request.telemetry_identifiers.end(), item.telemetry_id) ==
          request.telemetry_identifiers.end()) {
        return refuse("subscriptionData configures product " + std::to_string(item.telemetry_id) +
                      ", which the request does not name");
      }
    }

    // The destructor of a subscription that is refused half way returns its sources to the store.
    auto                         created    = std::make_unique<isac_subscription>(state);
    uint64_t                     granted_us = 0;
    std::map<uint32_t, uint64_t> demand_us;
    for (const uint16_t telemetry_id : request.telemetry_identifiers) {
      if (std::any_of(created->products.begin(), created->products.end(), [&](const auto& item) {
            return item.telemetry_id == telemetry_id;
          })) {
        return e3_subscription_admission::refuse(e3ap_cause::unsupported_identifier, "telemetry identifier repeated");
      }
      product_binding product;
      product.telemetry_id        = telemetry_id;
      product.config.telemetry_id = telemetry_id;
      for (const auto& candidate : data.configs) {
        if (candidate.telemetry_id == telemetry_id) {
          product.config = candidate;
        }
      }
      if (telemetry_id == isac_product_sensing_tasks) {
        if (created->task_stream) {
          return e3_subscription_admission::refuse(e3ap_cause::unsupported_identifier, "telemetry identifier repeated");
        }
        if (product.config.cell && state->cell(*product.config.cell) == nullptr) {
          return refuse("the function does not serve cell " + std::to_string(*product.config.cell));
        }
        // The state is sent when it changes; the interval is the time between two records of a state that does not.
        const uint64_t repeat_us = product.config.minimum_interval_us ? *product.config.minimum_interval_us
                                   : request.periodicity && request.periodicity->count() > 0
                                       ? static_cast<uint64_t>(request.periodicity->count())
                                       : 1'000'000ULL;
        created->task_stream.emplace();
        created->task_stream->config   = product.config;
        created->task_stream->interval = std::chrono::microseconds(std::max<uint64_t>(repeat_us, 1000));
        granted_us                     = std::max<uint64_t>(granted_us, std::max<uint64_t>(repeat_us, 1000));
        continue;
      }
      const auto& config = product.config;
      product.source     = source_of(telemetry_id, config, isac.spectrum_source);
      if (product.source == 0 || (product.source == OCUDU_DAPP_INTERFACE_SPECTRUM_V1 && !isac.spectrum_source) ||
          (product.source == OCUDU_DAPP_INTERFACE_SRS_ISAC_V1 && !isac.srs_source)) {
        return e3_subscription_admission::refuse(e3ap_cause::unsupported_identifier,
                                                 "the RAN has no source for product " + std::to_string(telemetry_id) +
                                                     " as the subscription configures it");
      }
      if (config.cell && state->cell(*config.cell) == nullptr) {
        return refuse("the function does not serve cell " + std::to_string(*config.cell));
      }
      if (config.nof_delay_bins && *config.nof_delay_bins > maximum_delay_bins) {
        return refuse("nofDelayBins exceeds the advertised bound");
      }
      if (config.nof_doppler_bins && (*config.nof_doppler_bins > maximum_doppler_bins ||
                                      (*config.nof_doppler_bins & (*config.nof_doppler_bins - 1)) != 0)) {
        return refuse("nofDopplerBins is a power of two up to " + std::to_string(maximum_doppler_bins));
      }
      if (config.nof_angle_bins && *config.nof_angle_bins > maximum_angle_bins) {
        return refuse("nofAngleBins exceeds the advertised bound");
      }
      if (config.threshold_db && (*config.threshold_db < 0.0 || *config.threshold_db > 100.0)) {
        return refuse("thresholdDb lies between 0 and 100");
      }
      if (config.detection_source == isac_detection_source::application) {
        return refuse("the RAN has no detections of an application");
      }
      // The request of the subscriber becomes the capture demand of the producer; the product is thinned back to
      // its own interval when another product drives the producer faster, with 10 % slack against capture jitter.
      uint64_t effective_us       = config.minimum_interval_us ? *config.minimum_interval_us
                                    : request.periodicity      ? static_cast<uint64_t>(request.periodicity->count())
                                                               : static_cast<uint64_t>(isac.default_interval.count());
      effective_us                = std::max<uint64_t>(effective_us, isac.hard_floor_interval.count());
      product.minimum_interval_ns = effective_us * 1000ULL - effective_us * 100ULL;
      granted_us                  = std::max(granted_us, effective_us);
      // A delay-Doppler map needs every sounding of its window, whatever the rate of its records.
      const bool every_observation = telemetry_id == isac_product_delay_doppler_map ||
                                     (telemetry_id == isac_product_detections &&
                                      config.detection_source == isac_detection_source::delay_doppler_map);
      const uint64_t demand =
          every_observation ? std::max<uint64_t>(isac.hard_floor_interval.count(), 0) : effective_us;
      // The products of one source share its queue in the store, thus its drop policy.
      for (const auto& other : created->products) {
        if (other.source == product.source && other.config.drop_policy != config.drop_policy) {
          return refuse("the products of one source state one drop policy");
        }
      }
      const auto found          = demand_us.find(product.source);
      demand_us[product.source] = found == demand_us.end() ? demand : std::min(found->second, demand);
      created->products.push_back(std::move(product));
    }
    const bool has_tensor = std::any_of(created->products.begin(), created->products.end(), [](const auto& product) {
      return product.telemetry_id != isac_product_detections;
    });
    if (context.regions != nullptr && has_tensor) {
      // The subscriptions by reference of the function write their tensors into the rows of one region, which the
      // agent lends. Detections and the task state have no tensor and stay in band.
      created->region = bulk_regions.find(context.region_owner);
      if (!created->region) {
        std::string detail;
        created->region = context.regions->create_region(row_payload_bytes(), detail);
        if (!created->region) {
          return e3_subscription_admission::refuse(e3ap_cause::resource_exhausted, std::move(detail));
        }
        bulk_regions.set(context.region_owner, created->region);
      }
      created->minimum_by_reference_bytes = context.minimum_by_reference_bytes;
    }
    for (const auto& [interface_id, interval_us] : demand_us) {
      source_binding source;
      source.interface_id = interface_id;
      source.store_id     = store_identifier(context, interface_id);
      portable_subscription_request store_request;
      store_request.subscription_id     = source.store_id;
      store_request.interface_id        = interface_id;
      store_request.queue_depth_chunks  = state->config.queue_depth_chunks;
      store_request.maximum_chunk_bytes = 64 * 1024;
      store_request.lease_us            = state->config.lease_us;
      for (const auto& product : created->products) {
        if (product.source == interface_id) {
          store_request.drop_policy =
              product.config.drop_policy == isac_drop_policy::drop_newest   ? portable_drop_policy::drop_newest
              : product.config.drop_policy == isac_drop_policy::drop_oldest ? portable_drop_policy::drop_oldest
                                                                            : portable_drop_policy::coalesce_latest;
          // A delay-Doppler map needs the soundings in a row: the newest alone is of no use to it.
          if (product.telemetry_id == isac_product_delay_doppler_map ||
              product.config.detection_source == isac_detection_source::delay_doppler_map) {
            store_request.drop_policy = portable_drop_policy::drop_oldest;
            break;
          }
        }
      }
      store_request.requested_interval_us = interval_us;
      auto admitted                       = state->store->subscribe(store_request);
      if (!admitted) {
        return e3_subscription_admission::refuse(e3ap_cause::resource_exhausted,
                                                 "the store rejected a sensing source: " + admitted.detail);
      }
      source.store_request = store_request;
      created->sources.push_back(std::move(source));
    }
    created->interval = std::chrono::microseconds(granted_us);
    return {std::move(created), e3ap_cause::unspecified, {}};
  }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.timed_controls = tasks != nullptr;
    return result;
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    if (!tasks) {
      return e3_control_outcome::refuse(e3ap_cause::unsupported_ran_function, "the RAN does not accept sensing tasks");
    }
    auto decoded = isac_codec::decode_task(request.data);
    if (!decoded) {
      return e3_control_outcome::refuse(
          e3ap_cause::invalid_request, "actionData is not an ISAC-TaskRequest: " + decoded.detail, true);
    }
    const isac_task_request& task = *decoded.value;
    const uint16_t expected = std::holds_alternative<isac_sensing_schedule>(task.task) ? isac_task_sensing_schedule
                              : std::holds_alternative<isac_quiet_window>(task.task)   ? isac_task_quiet_window
                                                                                       : isac_task_sounding_request;
    if (expected != request.control_id) {
      isac_task_answer answer;
      answer.cause       = e3ap_cause::invalid_request;
      answer.detail      = "the task does not match the control identifier of the action";
      answer.body.result = isac_task_result::not_applied;
      return to_outcome(answer);
    }
    auto answer = tasks->submit(
        request.token, request.peer.dapp_id, task, request.target_time, request.validity_slots.value_or(0));
    return answer ? std::optional<e3_control_outcome>(to_outcome(*answer)) : std::nullopt;
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    if (tasks) {
      refresh_minimum_lead();
      tasks->poll([&completer](uint64_t token, isac_task_answer answer) {
        try {
          completer.complete(token, to_outcome(answer));
        } catch (...) {
          completer.complete(token, {});
        }
      });
    }
  }

  bool has_deferred_controls() const noexcept override { return tasks && tasks->pending(); }

private:
  /// \brief States again the minimum lead of the tasks of each cell when it changed.
  ///
  /// The lead follows the distance between an uplink grant and its slot on the air, which the scheduler of a cell
  /// states when the cell is created: that may be after the function was. A dApp that sets up from then on reads the
  /// lead that the RAN applies.
  void refresh_minimum_lead() noexcept
  {
    bool changed = false;
    for (auto& context : advertised.cells) {
      const uint16_t lead = tasks->minimum_lead_slots(context.cell);
      if (context.minimum_lead_slots != std::optional<uint16_t>(lead)) {
        context.minimum_lead_slots = lead;
        changed                    = true;
      }
    }
    if (!changed) {
      return;
    }
    try {
      if (auto encoded = isac_codec::encode(advertised)) {
        function.ran_function_data = std::move(*encoded.value);
      }
    } catch (...) {
      // Out of memory: the function data keeps the lead that it stated.
    }
  }

  /// The answer of the executor as a control outcome. The body says which rule of the service model refused a task.
  static e3_control_outcome to_outcome(const isac_task_answer& answer)
  {
    e3_control_outcome outcome;
    outcome.positive     = answer.positive;
    outcome.cause        = answer.cause;
    outcome.detail       = answer.detail;
    outcome.applied_time = answer.applied_time;
    if (auto encoded = isac_codec::encode(answer.body)) {
      outcome.outcome = std::move(*encoded.value);
    }
    return outcome;
  }

  /// \brief Returns the size of a row of the region: the largest tensor of the cells that the function describes.
  ///
  /// That is the uplink grid of one slot of the widest cell in 32-bit complex floats. Every other product is smaller.
  /// A region costs its rows whether they are used or not, and the agent counts it against the budget of the dApp, so
  /// a row is not sized for the largest payload of the agent unless the cells are not known.
  uint64_t row_payload_bytes() const noexcept
  {
    const uint64_t limit   = state->config.maximum_payload_bytes;
    uint64_t       largest = 0;
    for (const auto& cell : state->config.isac.cells) {
      if (cell.nof_prbs == 0) {
        return limit;
      }
      const uint64_t ports = std::max<uint64_t>(cell.nof_rx_ports, 1);
      largest = std::max<uint64_t>(largest, ports * 14U * cell.nof_prbs * 12U * sizeof(isac_processing::cf_t));
    }
    // Whole multiples of 64 KiB, so that a small change of a cell does not change the geometry of the region.
    const uint64_t rounded = (largest + 65535U) / 65536U * 65536U;
    return largest == 0 ? limit : std::min(rounded, limit);
  }

  static management::identifier store_identifier(const e3_subscription_context& context, uint32_t interface_id) noexcept
  {
    management::identifier id;
    std::memcpy(id.bytes.data(), "ISAC", 4);
    const auto association = static_cast<uint32_t>(context.peer.association_id);
    std::memcpy(id.bytes.data() + 4, &association, sizeof(association));
    std::memcpy(id.bytes.data() + 8, &context.subscription_id, sizeof(context.subscription_id));
    const auto interface = static_cast<uint16_t>(interface_id);
    std::memcpy(id.bytes.data() + 10, &interface, sizeof(interface));
    id.bytes[12] = static_cast<uint8_t>(context.peer.dapp_id >> 8);
    id.bytes[13] = static_cast<uint8_t>(context.peer.dapp_id);
    id.bytes[14] = context.generation;
    return id;
  }

  std::shared_ptr<function_state> state;
  e3ap_ran_function_definition    function;
  /// The function data as last encoded into \c function.
  isac_function_data                  advertised;
  std::unique_ptr<isac_task_executor> tasks;
  /// Region that the subscriptions by reference share. It lives while one of them holds it.
  region_holders<e3_shared_region> bulk_regions;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::dapp::e3::create_isac_function(std::shared_ptr<portable_data_store> store,
                                                                       isac_function_config                 config)
{
  return std::make_shared<isac_function>(std::move(store), std::move(config));
}
