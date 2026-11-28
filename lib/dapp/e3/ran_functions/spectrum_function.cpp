// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "spectrum_function.h"
#include "isac_tasks.h"
#include "ocudu/dapp/ipc/class_c_metadata.h"
#include "ocudu/dapp/use_cases/v1/spectrum.h"
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
#include "Spectrum-ApplyOutcomeData.h"
#include "Spectrum-ApplyOutcomePayload.h"
#include "Spectrum-CellConfigIndication.h"
#include "Spectrum-DAppControlData.h"
#include "Spectrum-DAppControlPayload.h"
#include "Spectrum-Indication.h"
#include "Spectrum-PRBBlacklistControl.h"
#include "Spectrum-PRBBlockApplyOutcome.h"
#include "Spectrum-RanFunctionData.h"
#include "Spectrum-SensingIndication.h"
#include "Spectrum-SensingPolicyControl.h"
}

#include "../asn1_codec_internal.h"

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::e3::asn1_detail;

namespace {

/// Layout of the sensing ring, as per clause 6 of the specification of the service model (E3SM-SPEC, version 1).
constexpr uint32_t ring_version    = 1;
constexpr uint32_t ring_slot_count = 256;
constexpr uint32_t ring_max_ranges = 128;

struct ring_header {
  uint32_t version;
  uint32_t slot_count;
  uint32_t slot_stride;
  uint32_t max_ranges;
  uint32_t range_size;
  uint32_t reserved[11];
};

struct ring_range {
  int32_t start_symbol;
  int32_t num_symbols;
  int32_t rb_start;
  int32_t rb_size;
};

struct ring_slot {
  uint16_t   sfn;
  uint16_t   slot;
  uint16_t   beam;
  uint16_t   n_ranges;
  uint64_t   timestamp_ns;
  uint32_t   seq;
  uint32_t   pad;
  ring_range ranges[ring_max_ranges];
};

static_assert(sizeof(ring_header) == 64, "The header of the sensing ring has 64 octets");
static_assert(sizeof(ring_range) == 16, "A sensing range has 16 octets");
static_assert(sizeof(ring_slot) == 2072, "A slot of the sensing ring has 2072 octets");

constexpr std::size_t ring_bytes = sizeof(ring_header) + ring_slot_count * sizeof(ring_slot);

uint64_t monotonic_ns() noexcept
{
  timespec now{};
  ::clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(now.tv_nsec);
}

uint64_t realtime_ns() noexcept
{
  timespec now{};
  ::clock_gettime(CLOCK_REALTIME, &now);
  return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(now.tv_nsec);
}

/// \brief The sensing ring: a POSIX shared memory object that this process alone writes.
///
/// Several subscriptions see the same uplink slot; it is written once.
class sensing_ring
{
public:
  sensing_ring()
  {
    // The object is created anew: a ring that a process left behind holds slots of a dead session.
    ::shm_unlink(spectrum_sensing_ring_name);
    const int fd = ::shm_open(spectrum_sensing_ring_name, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(ring_bytes)) != 0) {
      if (fd >= 0) {
        ::close(fd);
        ::shm_unlink(spectrum_sensing_ring_name);
      }
      throw std::runtime_error("cannot create the sensing ring of the Spectrum service model");
    }
    void* mapped = ::mmap(nullptr, ring_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (mapped == MAP_FAILED) {
      ::shm_unlink(spectrum_sensing_ring_name);
      throw std::runtime_error("cannot map the sensing ring of the Spectrum service model");
    }
    base = static_cast<uint8_t*>(mapped);
    std::memset(base, 0, ring_bytes);
    ring_header header{};
    header.version     = ring_version;
    header.slot_count  = ring_slot_count;
    header.slot_stride = sizeof(ring_slot);
    header.max_ranges  = ring_max_ranges;
    header.range_size  = sizeof(ring_range);
    std::memcpy(base, &header, sizeof(header));
  }

  ~sensing_ring()
  {
    ::munmap(base, ring_bytes);
    ::shm_unlink(spectrum_sensing_ring_name);
  }

  sensing_ring(const sensing_ring&)            = delete;
  sensing_ring& operator=(const sensing_ring&) = delete;

  /// \brief Writes the ranges of one uplink slot, unless the slot of that publication is already in the ring.
  /// \return The index of the ring slot and the time of its write.
  std::pair<uint16_t, uint64_t>
  write(uint64_t publication, uint16_t sfn, uint16_t slot, const std::vector<ring_range>& ranges) noexcept
  {
    if (publication == last_publication && sequence != 0) {
      return {last_index, last_timestamp};
    }
    const uint16_t index  = static_cast<uint16_t>(sequence % ring_slot_count);
    auto*          target = reinterpret_cast<ring_slot*>(base + sizeof(ring_header) + index * sizeof(ring_slot));
    const uint64_t now    = monotonic_ns();
    // A reader compares the frame and the slot with those of its indication: they are written last, and cleared
    // first, so that a slot that is being rewritten matches no indication.
    target->sfn          = 0xffff;
    target->slot         = 0xffff;
    target->beam         = 0;
    target->n_ranges     = static_cast<uint16_t>(ranges.size());
    target->timestamp_ns = now;
    target->seq          = static_cast<uint32_t>(++sequence);
    target->pad          = 0;
    std::memcpy(target->ranges, ranges.data(), ranges.size() * sizeof(ring_range));
    target->slot     = slot;
    target->sfn      = sfn;
    last_publication = publication;
    last_index       = index;
    last_timestamp   = now;
    return {index, now};
  }

private:
  uint8_t* base             = nullptr;
  uint64_t sequence         = 0;
  uint64_t last_publication = ~uint64_t{0};
  uint16_t last_index       = 0;
  uint64_t last_timestamp   = 0;
};

/// \brief Turns the plan of the scheduler for a slot into sensing ranges: rectangles of symbols and RBs in which
/// nothing is planned.
///
/// Consecutive symbols with the same free RBs share their rectangles. At most \c ring_max_ranges are returned.
std::vector<ring_range> sensing_ranges(span<const uint8_t> use, unsigned nof_symbols, unsigned nof_blocks)
{
  std::vector<ring_range> ranges;
  const auto              free_at = [&](unsigned symbol, unsigned block) {
    const uint8_t value = use[static_cast<std::size_t>(symbol) * nof_blocks + block];
    return value == OCUDU_DAPP_UL_USE_PLANNED_EMPTY_V1 || value == OCUDU_DAPP_UL_USE_RESERVED_QUIET_V1;
  };
  unsigned first_symbol = 0;
  while (first_symbol != nof_symbols) {
    unsigned end_symbol = first_symbol + 1;
    while (end_symbol != nof_symbols) {
      bool same = true;
      for (unsigned block = 0; block != nof_blocks && same; ++block) {
        same = free_at(end_symbol, block) == free_at(first_symbol, block);
      }
      if (!same) {
        break;
      }
      ++end_symbol;
    }
    for (unsigned block = 0; block != nof_blocks;) {
      if (!free_at(first_symbol, block)) {
        ++block;
        continue;
      }
      unsigned end_block = block;
      while (end_block != nof_blocks && free_at(first_symbol, end_block)) {
        ++end_block;
      }
      if (ranges.size() == ring_max_ranges) {
        return ranges;
      }
      ranges.push_back({static_cast<int32_t>(first_symbol),
                        static_cast<int32_t>(end_symbol - first_symbol),
                        static_cast<int32_t>(block),
                        static_cast<int32_t>(end_block - block)});
      block = end_block;
    }
    first_symbol = end_symbol;
  }
  return ranges;
}

template <typename AsnType, typename Fill>
std::vector<uint8_t> encode_with(asn_TYPE_descriptor_t& descriptor, Fill&& fill)
{
  asn_owner<AsnType> value(descriptor, make_asn<AsnType>());
  fill(*value.get());
  return encode_asn(descriptor, *value.get(), e3ap_maximum_fragment_bytes);
}

long* make_long(long value)
{
  long* out = make_asn<long>();
  *out      = value;
  return out;
}

/// State that the subscriptions share with their function.
struct spectrum_state {
  std::shared_ptr<portable_data_store> store;
  isac_function_config                 config;
  radio_clock                          clock;
  sensing_ring                         ring;

  spectrum_state(std::shared_ptr<portable_data_store> store_, isac_function_config config_) :
    store(std::move(store_)), config(std::move(config_)), clock(config.slot_control)
  {
  }
};

class spectrum_subscription final : public e3_subscription
{
public:
  spectrum_subscription(std::shared_ptr<spectrum_state> state_,
                        management::identifier          store_id_,
                        uint64_t                        interval_us) :
    state(std::move(state_)), store_id(store_id_), interval(interval_us)
  {
  }

  ~spectrum_subscription() override { static_cast<void>(state->store->unsubscribe(store_id)); }

  std::optional<std::chrono::microseconds> granted_interval() const noexcept override { return interval; }

  bool drain(e3_indication_sink& sink) noexcept override
  {
    try {
      // The configuration of the uplink carrier, about once a second.
      const uint64_t now = monotonic_ns();
      if (cell_config_ns == 0 || now - cell_config_ns >= 1'000'000'000ULL) {
        for (const auto& cell : state->config.isac.cells) {
          if (!sink.ready()) {
            return false;
          }
          send(sink, cell_config(cell, now), cell.cell, std::nullopt);
        }
        cell_config_ns = now;
      }
      for (unsigned round = 0; round != 8; ++round) {
        if (!sink.ready()) {
          return false;
        }
        auto polled = state->store->poll(store_id, 8);
        if (!polled) {
          if (polled.code == portable_subscription_code::not_found) {
            static_cast<void>(state->store->subscribe(store_request));
          }
          break;
        }
        if (polled.chunks.empty()) {
          break;
        }
        for (const auto& chunk : polled.chunks) {
          // The plan of the scheduler travels in the metadata, which the first chunk of an object carries. The grid
          // itself is of no use to this service model.
          if (chunk.chunk_index == 0) {
            on_publication(sink, chunk);
          }
        }
        if (polled.chunks.size() < 8) {
          break;
        }
      }
    } catch (...) {
      sink.count_dropped();
    }
    return true;
  }

  portable_subscription_request store_request;

private:
  std::vector<uint8_t> cell_config(const e3ap_isac_config::cell_config& cell, uint64_t now) const
  {
    return encode_with<Spectrum_Indication_t>(asn_DEF_Spectrum_Indication, [&](Spectrum_Indication_t& value) {
      value.present          = Spectrum_Indication_PR_cellConfigIndication;
      auto& body             = *(value.choice.cellConfigIndication = make_asn<Spectrum_CellConfigIndication_t>());
      body.timestamp         = static_cast<long>(now);
      body.ulCarrierPRBs     = std::clamp<long>(cell.nof_prbs, 1, 273);
      body.ulOffsetToCarrier = std::min<long>(cell.ul_offset_to_carrier, 272);
      uint32_t numerology    = 0;
      while ((15000U << numerology) < cell.subcarrier_spacing_hz && numerology != 3) {
        ++numerology;
      }
      body.ulSubcarrierSpacing = numerology;
      body.ulArfcnPointA       = std::min<long>(cell.ul_point_a_arfcn, 3279165);
      body.slotsPerFrame       = 10L << numerology;
      if (!cell.tdd_pattern.empty() && cell.tdd_pattern.size() <= 160) {
        body.tddSlotPattern = make_asn<OCTET_STRING_t>();
        set_octets(*body.tddSlotPattern, cell.tdd_pattern.data(), cell.tdd_pattern.size());
      }
      if (cell.pci) {
        body.nrPci = make_long(*cell.pci);
      }
    });
  }

  void on_publication(e3_indication_sink& sink, const portable_publication_chunk& chunk)
  {
    ipc::class_c_spectrum_view view;
    if (!ipc::read_class_c_spectrum(chunk.metadata, view)) {
      sink.count_dropped();
      return;
    }
    const unsigned nof_blocks = view.subcarriers / 12;
    // Without the plan of the scheduler no part of the slot is known to be free: the indication has no range.
    std::vector<ring_range> ranges;
    if (view.expected_use.size() == static_cast<std::size_t>(view.symbols) * nof_blocks && nof_blocks != 0) {
      ranges = sensing_ranges(view.expected_use, view.symbols, nof_blocks);
    }
    const auto written = state->ring.write(
        (chunk.route_epoch << 20U) ^ chunk.publication_sequence, view.observation.sfn, view.observation.slot, ranges);
    auto encoded = encode_with<Spectrum_Indication_t>(asn_DEF_Spectrum_Indication, [&](Spectrum_Indication_t& value) {
      value.present    = Spectrum_Indication_PR_sensingIndication;
      auto& body       = *(value.choice.sensingIndication = make_asn<Spectrum_SensingIndication_t>());
      body.timestamp   = static_cast<long>(written.second);
      body.sfn         = view.observation.sfn;
      body.slot        = view.observation.slot;
      body.beam        = make_long(0);
      body.shmWriteIdx = written.first;
      body.nRanges     = static_cast<long>(ranges.size());
      set_octets(body.shmName, spectrum_sensing_ring_name, std::strlen(spectrum_sensing_ring_name));
    });
    std::optional<e3ap_radio_time> time;
    if (state->clock.available()) {
      time = state->clock.at(chunk.cell_id, view.observation.sfn, view.observation.slot, view.observation.numerology);
    }
    send(sink, encoded, static_cast<uint16_t>(chunk.cell_id), time);
  }

  static void send(e3_indication_sink&                   sink,
                   const std::vector<uint8_t>&           payload,
                   uint16_t                              cell,
                   const std::optional<e3ap_radio_time>& time)
  {
    static_cast<void>(cell);
    e3_indication out;
    // The service model sends all of its telemetry in the one indication; it is numbered as the sensing ranges.
    out.telemetry_id = 1;
    out.payload      = payload;
    out.radio_time   = time;
    static_cast<void>(sink.send(out));
  }

  std::shared_ptr<spectrum_state> state;
  management::identifier          store_id;
  std::chrono::microseconds       interval;
  uint64_t                        cell_config_ns = 0;
};

class spectrum_function final : public e3_ran_function
{
public:
  /// The octets of the service model are APER. A dApp of the framework reads and writes them in the encoding of its
  /// session, so a Protobuf session would misread every one.
  static constexpr const char* aper_only =
      "the Spectrum service model is served in ASN.1 APER only; this session is Protobuf";

  spectrum_function(std::shared_ptr<portable_data_store> store, isac_function_config config) :
    state(std::make_shared<spectrum_state>(std::move(store), std::move(config)))
  {
    const auto& isac = state->config.isac;
    if (state->store == nullptr || !isac.spectrum_source || isac.cells.empty()) {
      throw std::runtime_error("the Spectrum compatibility function needs the uplink grid source and the cells of "
                               "E3SM-ISAC");
    }
    if (isac.tasks_enabled) {
      tasks = std::make_unique<isac_task_executor>(isac, state->config.slot_control);
    }
    function.ran_function_identifier = state->config.ran_function_id;
    function.telemetry_identifiers   = {1, 2, 3, 4, 5};
    // The service model registers both controls. Without the authority to set sensing tasks each is refused.
    function.control_identifiers  = {1, 2};
    function.ran_function_name    = "spectrum_sm";
    function.ran_function_version = "1";
    function.ran_function_data    = encode_with<Spectrum_RanFunctionData_t>(
        asn_DEF_Spectrum_RanFunctionData, [](Spectrum_RanFunctionData_t& value) {
          static constexpr const char* name        = "spectrum_sm";
          static constexpr const char* description = "Spectrum service model for sensing range indication, PRB block "
                                                        "and sensing policy control";
          set_octets(value.name, name, std::strlen(name));
          value.version = 1;
          set_octets(value.description, description, std::strlen(description));
        });
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    if (context.peer.encoding != e3_peer_encoding::aper) {
      return e3_subscription_admission::refuse(e3ap_cause::unsupported_ran_function, aper_only);
    }
    if (request.time_alignment) {
      return e3_subscription_admission::refuse(e3ap_cause::invalid_request,
                                               "the sensing indications follow the uplink slots of the receiver");
    }
    if (!request.subscription_data.empty()) {
      return e3_subscription_admission::refuse(e3ap_cause::invalid_request,
                                               "the Spectrum service model has no subscription data");
    }
    const auto& isac        = state->config.isac;
    uint64_t    interval_us = request.periodicity ? static_cast<uint64_t>(request.periodicity->count())
                                                  : static_cast<uint64_t>(isac.default_interval.count());
    interval_us             = std::max<uint64_t>(interval_us, isac.hard_floor_interval.count());
    management::identifier id;
    std::memcpy(id.bytes.data(), "SPEC", 4);
    const auto association = static_cast<uint32_t>(context.peer.association_id);
    std::memcpy(id.bytes.data() + 4, &association, sizeof(association));
    std::memcpy(id.bytes.data() + 8, &context.subscription_id, sizeof(context.subscription_id));
    id.bytes[12]                          = static_cast<uint8_t>(context.peer.dapp_id >> 8);
    id.bytes[13]                          = static_cast<uint8_t>(context.peer.dapp_id);
    id.bytes[14]                          = context.generation;
    auto                          created = std::make_unique<spectrum_subscription>(state, id, interval_us);
    portable_subscription_request store_request;
    store_request.subscription_id       = id;
    store_request.interface_id          = OCUDU_DAPP_INTERFACE_SPECTRUM_V1;
    store_request.queue_depth_chunks    = state->config.queue_depth_chunks;
    store_request.maximum_chunk_bytes   = 64 * 1024;
    store_request.lease_us              = state->config.lease_us;
    store_request.drop_policy           = portable_drop_policy::drop_oldest;
    store_request.requested_interval_us = interval_us;
    auto admitted                       = state->store->subscribe(store_request);
    if (!admitted) {
      return e3_subscription_admission::refuse(e3ap_cause::resource_exhausted,
                                               "the store rejected the sensing source: " + admitted.detail);
    }
    created->store_request = store_request;
    return {std::move(created), e3ap_cause::unspecified, {}};
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    if (request.peer.encoding != e3_peer_encoding::aper) {
      return e3_control_outcome::refuse(e3ap_cause::unsupported_ran_function, aper_only);
    }
    if (!tasks) {
      return e3_control_outcome::refuse(e3ap_cause::authorization_rejected,
                                        "the RAN does not let dApps set sensing tasks (isac_tasks)");
    }
    try {
      auto owner = decode_asn<Spectrum_DAppControlData_t>(
          asn_DEF_Spectrum_DAppControlData, request.data, e3ap_maximum_fragment_bytes, "Spectrum-DAppControlData");
      const auto* payload = owner.get()->controlPayload;
      if (payload == nullptr) {
        throw std::runtime_error("the control has no payload");
      }
      const auto& cell = state->config.isac.cells.front();
      // The service model states a validity in milliseconds; a slot lasts 1 ms / 2^numerology.
      const auto to_slots = [&cell](const long* milliseconds) -> uint32_t {
        if (milliseconds == nullptr) {
          return 0;
        }
        const uint64_t slots =
            static_cast<uint64_t>(*milliseconds) * std::max<uint32_t>(cell.subcarrier_spacing_hz, 15000) / 15000;
        return static_cast<uint32_t>(std::min<uint64_t>(slots, slot_target::max_relative_slots * 16ULL));
      };
      isac_task_request task;
      task.cell         = cell.cell;
      uint32_t validity = 0;
      if (payload->present == Spectrum_DAppControlPayload_PR_prbBlacklistControl && request.control_id == 1 &&
          payload->choice.prbBlacklistControl != nullptr) {
        // The complete list of blocked RBs, as ranges. An RB that is listed twice is blocked once.
        const auto&       list = payload->choice.prbBlacklistControl->blacklistedPRBs.list;
        std::vector<bool> blocked(274, false);
        for (int i = 0; i != list.count; ++i) {
          blocked[static_cast<std::size_t>(read_ranged(*list.array[i], 0, 272, "PRB"))] = true;
        }
        isac_quiet_window window;
        for (uint16_t prb = 0; prb != 273;) {
          if (!blocked[prb]) {
            ++prb;
            continue;
          }
          uint16_t end = prb;
          while (blocked[end]) {
            ++end;
          }
          window.prb_ranges.push_back({prb, static_cast<uint16_t>(end - prb)});
          prb = end;
        }
        if (window.prb_ranges.size() > MAX_QUIET_WINDOW_RANGES) {
          return e3_control_outcome::refuse(e3ap_cause::invalid_request,
                                            "the RAN keeps at most 16 ranges of resource blocks quiet");
        }
        task.task = std::move(window);
        validity  = to_slots(payload->choice.prbBlacklistControl->validityPeriod);
      } else if (payload->present == Spectrum_DAppControlPayload_PR_sensingPolicyControl && request.control_id == 2 &&
                 payload->choice.sensingPolicyControl != nullptr) {
        const auto& policy     = *payload->choice.sensingPolicyControl;
        const auto& masks      = policy.maskPerSlot.list;
        const bool  deactivate = policy.deactivate != 0;
        const auto& configured = state->config.isac.configured_schedule;
        // Clearing the policy returns to the schedule of the configuration.
        isac_sensing_schedule schedule{static_cast<uint16_t>(configured.period_slots),
                                       static_cast<uint16_t>(configured.slot_offset),
                                       static_cast<uint16_t>(std::max<uint32_t>(configured.duration_slots, 1)),
                                       isac_quietness::no_new_uplink_data};
        if (!deactivate) {
          const int slots_per_frame =
              static_cast<int>(10U * std::max<uint32_t>(cell.subcarrier_spacing_hz, 15000) / 15000);
          if (masks.count != slots_per_frame) {
            return e3_control_outcome::refuse(e3ap_cause::invalid_request,
                                              "the policy has one mask for each of the " +
                                                  std::to_string(slots_per_frame) + " slots of a frame");
          }
          // The RAN keeps whole slots for sensing, in one run per frame. A mask of some symbols has no counterpart.
          int first = -1;
          int count = 0;
          for (int i = 0; i != masks.count; ++i) {
            const long mask = *masks.array[i];
            if (mask == 0) {
              continue;
            }
            if (mask != 16383 || (first >= 0 && i != first + count)) {
              return e3_control_outcome::refuse(e3ap_cause::invalid_request,
                                                "the RAN keeps whole slots free for sensing, in one run of slots per "
                                                "frame: a mask of some symbols, or two runs, are not served");
            }
            first = first < 0 ? i : first;
            ++count;
          }
          schedule = first < 0 ? isac_sensing_schedule{0, 0, 1, isac_quietness::no_new_uplink_data}
                               : isac_sensing_schedule{static_cast<uint16_t>(slots_per_frame),
                                                       static_cast<uint16_t>(first),
                                                       static_cast<uint16_t>(count),
                                                       isac_quietness::no_new_uplink_data};
        }
        task.task = schedule;
        validity  = to_slots(policy.validityPeriod);
      } else {
        return e3_control_outcome::refuse(
            e3ap_cause::invalid_request, "the control payload does not match the control identifier", true);
      }
      installed_ns[request.token] = realtime_ns();
      auto answer = tasks->submit(request.token, request.peer.dapp_id, task, request.target_time, validity);
      if (answer) {
        installed_ns.erase(request.token);
        return to_outcome(*answer, 0);
      }
      return std::nullopt;
    } catch (const std::exception& error) {
      return e3_control_outcome::refuse(e3ap_cause::invalid_request,
                                        std::string("actionData is not a Spectrum-DAppControlData: ") + error.what(),
                                        true);
    }
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    if (tasks) {
      tasks->poll([this, &completer](uint64_t token, isac_task_answer answer) {
        uint64_t installed = 0;
        if (const auto found = installed_ns.find(token); found != installed_ns.end()) {
          installed = found->second;
          installed_ns.erase(found);
        }
        try {
          completer.complete(token, to_outcome(answer, installed));
        } catch (...) {
          completer.complete(token, {});
        }
      });
    }
  }

  bool has_deferred_controls() const noexcept override { return tasks && tasks->pending(); }

private:
  /// The answer of the executor in the terms of the service model: its apply outcome for a control that took effect.
  static e3_control_outcome to_outcome(const isac_task_answer& answer, uint64_t installed)
  {
    e3_control_outcome outcome;
    outcome.positive     = answer.positive;
    outcome.cause        = answer.cause;
    outcome.detail       = answer.detail;
    outcome.applied_time = answer.applied_time;
    if (!answer.positive) {
      return outcome;
    }
    outcome.outcome = encode_with<Spectrum_ApplyOutcomeData_t>(
        asn_DEF_Spectrum_ApplyOutcomeData, [&](Spectrum_ApplyOutcomeData_t& value) {
          value.timestamp = make_long(static_cast<long>(realtime_ns()));
          auto& payload   = *(value.applyOutcomePayload = make_asn<Spectrum_ApplyOutcomePayload_t>());
          payload.present = Spectrum_ApplyOutcomePayload_PR_prbBlockApplyOutcome;
          auto& body      = *(payload.choice.prbBlockApplyOutcome = make_asn<Spectrum_PRBBlockApplyOutcome_t>());
          if (installed != 0) {
            body.installedTimestamp = make_long(static_cast<long>(installed));
          }
          // The first slot on the air that the control covers.
          if (answer.applied_time) {
            if (answer.applied_time->utc_ns) {
              body.onAirTimestamp = make_long(static_cast<long>(*answer.applied_time->utc_ns));
            }
            body.sfn  = make_long(answer.applied_time->frame);
            body.slot = make_long(answer.applied_time->slot);
          }
        });
    return outcome;
  }

  std::shared_ptr<spectrum_state>     state;
  e3ap_ran_function_definition        function;
  std::unique_ptr<isac_task_executor> tasks;
  /// Wall-clock time at which each pending control was handed to the scheduler.
  std::map<uint64_t, uint64_t> installed_ns;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::dapp::e3::create_spectrum_function(std::shared_ptr<portable_data_store> store,
                                                                           isac_function_config                 config)
{
  return std::make_shared<spectrum_function>(std::move(store), std::move(config));
}
