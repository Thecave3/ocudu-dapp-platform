// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace ocudu {
namespace llc {

/// \brief Slot control of one cell that a test scripts: the test publishes the slot clock and the lower layers
/// snapshots that a scheduler would.
class scripted_cell_control final : public slot_cell_control
{
public:
  bool read_clock(slot_clock_reading& reading) const noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (not has_clock) {
      return false;
    }
    reading = clock;
    return true;
  }
  using slot_cell_control::subscribe_snapshot;
  using slot_cell_control::unsubscribe_snapshot;
  void     subscribe_snapshot() noexcept override {}
  void     unsubscribe_snapshot() noexcept override {}
  bool     read_snapshot(slot_snapshot&) const noexcept override { return false; }
  uint64_t nof_snapshots() const noexcept override { return 0; }
  bool     read_snapshot(uint64_t, slot_snapshot&) const noexcept override { return false; }
  bool     read_snapshot_clock(uint64_t, slot_clock_reading&) const noexcept override { return false; }

  bool set_lower_layers_snapshot_period(uint32_t nof_slots) noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (fail_allocation and nof_slots != 0) {
      return false;
    }
    period = nof_slots;
    periods.push_back(nof_slots);
    return true;
  }
  uint64_t nof_lower_layers_snapshots() const noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    return snapshots.size();
  }
  bool read_lower_layers_snapshot(uint64_t number, slot_lower_layers_snapshot& snapshot) const noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (number == 0 or number > snapshots.size() or snapshots.size() - number >= SLOT_LOWER_LAYERS_HISTORY) {
      return false;
    }
    snapshot = *snapshots[number - 1];
    return true;
  }

  unsigned               minimum_lead_slots() const noexcept override { return 1; }
  void                   set_minimum_lead_slots(unsigned) noexcept override {}
  slot_mailbox_client_id open_mailbox_client() noexcept override { return no_slot_mailbox_client; }
  slot_submit_result     submit(slot_mailbox_client_id, const slot_actuation&) noexcept override { return {}; }
  size_t   poll_outcomes(slot_mailbox_client_id, span<slot_actuation_outcome>) noexcept override { return 0; }
  uint64_t nof_lost_outcomes(slot_mailbox_client_id) const noexcept override { return 0; }
  bool     read_sensing_state(slot_sensing_state&) const noexcept override { return false; }
  bool     mark_quiet_prbs(slot_point, const dapp::sensing_slot_schedule&, bool, span<uint8_t>) const noexcept override
  {
    return false;
  }
  bool             set_actor(slot_actor&, const slot_actor_config&) noexcept override { return false; }
  void             clear_actor() noexcept override {}
  slot_actor_stats actor_stats() const noexcept override { return {}; }

  /// Returns the period that the core set last.
  uint32_t current_period() const
  {
    std::lock_guard<std::mutex> lock(mutex);
    return period;
  }

  /// \brief Moves the slot clock to the slot with the given index of numerology 1.
  ///
  /// The slot is decided now, or, for a paced cell, at the time that the slot would be decided at if the slots of 0.5
  /// ms followed each other in real time from the first slot that the test started.
  slot_clock_reading start_slot(uint64_t index)
  {
    const auto mono = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    const auto real = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    if (not paced) {
      return start_slot_at(index, index, mono, real);
    }
    if (not pace_origin.has_value()) {
      pace_origin = {index, mono, real};
    }
    const int64_t shift = (static_cast<int64_t>(index) - static_cast<int64_t>(pace_origin->index)) * 500'000;
    return start_slot_at(index,
                         index,
                         static_cast<uint64_t>(static_cast<int64_t>(pace_origin->monotonic_ns) + shift),
                         static_cast<uint64_t>(static_cast<int64_t>(pace_origin->realtime_ns) + shift));
  }

  /// Moves the slot clock to the slot with the given index of numerology 1, decided at the given times.
  slot_clock_reading start_slot_at(uint64_t           index,
                                   uint64_t           count,
                                   uint64_t           monotonic_ns,
                                   uint64_t           realtime_ns,
                                   slot_timing_source source = slot_timing_source::radio)
  {
    std::lock_guard<std::mutex> lock(mutex);
    clock.slot.numerology = 1;
    clock.slot.hyper_sfn  = static_cast<uint16_t>((index / (1024U * 20U)) % 1024U);
    clock.slot.sfn        = static_cast<uint16_t>((index / 20U) % 1024U);
    clock.slot.slot       = static_cast<uint16_t>(index % 20U);
    clock.slot_count      = count;
    clock.monotonic_ns    = monotonic_ns;
    clock.realtime_ns     = realtime_ns;
    clock.timing_source   = source;
    has_clock             = true;
    return clock;
  }

  /// Whether the slots that \c start_slot starts follow each other in real time.
  bool paced = false;

  /// Publishes the lower layers snapshot of the slot that the clock is at.
  void publish(const slot_lower_layers_snapshot& content)
  {
    auto                        copy = std::make_unique<slot_lower_layers_snapshot>(content);
    std::lock_guard<std::mutex> lock(mutex);
    copy->clock = clock;
    snapshots.push_back(std::move(copy));
  }

  bool fail_allocation = false;
  /// Every period that the core set.
  std::vector<uint32_t> periods;

private:
  mutable std::mutex mutex;
  bool               has_clock = false;
  struct pace_point {
    uint64_t index;
    uint64_t monotonic_ns;
    uint64_t realtime_ns;
  };
  std::optional<pace_point>                                pace_origin;
  slot_clock_reading                                       clock;
  uint32_t                                                 period = 0;
  std::vector<std::unique_ptr<slot_lower_layers_snapshot>> snapshots;
};

/// Slot control plane of scripted cells.
class scripted_control_plane final : public slot_control_plane
{
public:
  slot_cell_control* cell(du_cell_index_t cell_index) noexcept override
  {
    return cell_index < cells.size() ? &cells[cell_index] : nullptr;
  }

  std::array<scripted_cell_control, 2> cells;
};

/// UE identifiers that a test states.
class scripted_ue_ids final : public ue_id_resolver
{
public:
  std::optional<uint64_t> gnb_cu_ue_f1ap_id(du_ue_index_t ue_index) override
  {
    ++nof_lookups;
    auto it = ids.find(ue_index);
    return it != ids.end() ? std::optional<uint64_t>(it->second) : std::nullopt;
  }

  std::optional<du_ue_index_t> ue_index(uint64_t gnb_cu_ue_f1ap_id) override
  {
    for (const auto& [index, id] : ids) {
      if (id == gnb_cu_ue_f1ap_id) {
        return index;
      }
    }
    return std::nullopt;
  }

  std::map<du_ue_index_t, uint64_t> ids;
  std::atomic<unsigned>             nof_lookups{0};
};

/// Indication that a sink received, with copies of its octets.
struct received_report {
  report_style         style;
  std::vector<uint8_t> header;
  std::vector<uint8_t> message;
  du_cell_index_t      cell_index;
  slot_time            slot;
  uint64_t             utc_ns;
};

/// Sink that keeps what it receives.
class collecting_sink final : public report_sink
{
public:
  void on_report(const report& indication) noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    reports.push_back({indication.style,
                       {indication.indication_header.begin(), indication.indication_header.end()},
                       {indication.indication_message.begin(), indication.indication_message.end()},
                       indication.cell_index,
                       indication.slot,
                       indication.utc_ns});
    changed.notify_all();
  }

  /// Waits until the sink holds the given number of reports.
  bool wait_for(size_t count, std::chrono::milliseconds timeout = std::chrono::milliseconds(2000))
  {
    std::unique_lock<std::mutex> lock(mutex);
    return changed.wait_for(lock, timeout, [this, count]() { return reports.size() >= count; });
  }

  std::vector<received_report> take()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return std::move(reports);
  }

  size_t size()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return reports.size();
  }

private:
  std::mutex                   mutex;
  std::condition_variable      changed;
  std::vector<received_report> reports;
};

template <class T>
std::vector<uint8_t> pack_llc(const T& value)
{
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (value.pack(bref) != asn1::OCUDUASN_SUCCESS) {
    return {};
  }
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

template <class T>
bool unpack_llc(T& value, const std::vector<uint8_t>& octets)
{
  auto buffer = byte_buffer::create(octets);
  if (not buffer.has_value()) {
    return false;
  }
  asn1::cbit_ref bref(buffer.value());
  return value.unpack(bref) == asn1::OCUDUASN_SUCCESS;
}

/// UEID of a UE of a gNB-DU.
inline asn1::e2sm::ue_id_c du_ue_id(uint64_t id)
{
  asn1::e2sm::ue_id_c ue_id;
  ue_id.set(asn1::e2sm::ue_id_c::types::gnb_du_ue_id);
  ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id = id;
  return ue_id;
}

/// Encoded periodic event trigger, with the UEs it is for when any is given.
inline std::vector<uint8_t> periodic_trigger(uint32_t period_ms, const std::vector<uint64_t>& ues = {})
{
  asn1::e2sm_llc::e2sm_llc_event_trigger_s trigger;
  auto& format         = trigger.ric_event_trigger_formats.emplace<asn1::e2sm_llc::e2sm_llc_event_trigger_format2_s>();
  format.report_period = period_ms;
  if (not ues.empty()) {
    auto& list = format.associated_ue_info.emplace().ue_info_list;
    for (size_t i = 0; i != ues.size(); ++i) {
      asn1::e2sm_llc::event_trigger_ue_info_item_s item;
      item.event_trigger_ue_id = static_cast<uint32_t>(i + 1);
      item.ue_type             = du_ue_id(ues[i]);
      item.logical_or          = asn1::e2sm_llc::logical_or_e::true_value;
      list.push_back(std::move(item));
    }
  }
  return pack_llc(trigger);
}

/// Encoded action definition of REPORT style 2 for the given measurements.
inline std::vector<uint8_t> measurements_action(std::vector<asn1::e2sm_llc::lower_layers_meas_type_e> types)
{
  asn1::e2sm_llc::e2sm_llc_action_definition_s action;
  action.ric_style_type = 2;
  action.ric_action_definition_formats.emplace<asn1::e2sm_llc::e2sm_llc_action_definition_format2_s>()
      .meas_to_report_list = std::move(types);
  return pack_llc(action);
}

/// Encoded event trigger for the arrival of CSI of any UE, under the given condition.
inline std::vector<uint8_t> csi_trigger(uint32_t condition_id = 1)
{
  asn1::e2sm_llc::e2sm_llc_event_trigger_s trigger;
  auto& format = trigger.ric_event_trigger_formats.emplace<asn1::e2sm_llc::e2sm_llc_event_trigger_format1_s>();
  format.msg_list.push_back({condition_id, asn1::e2sm_llc::lower_layers_info_type_e::csi, std::nullopt, std::nullopt});
  return pack_llc(trigger);
}

/// Encoded action definition of REPORT style 1 for the given information.
inline std::vector<uint8_t>
copy_action(asn1::e2sm_llc::lower_layers_info_type_e type = asn1::e2sm_llc::lower_layers_info_type_e::csi)
{
  asn1::e2sm_llc::e2sm_llc_action_definition_s action;
  action.ric_style_type = 1;
  action.ric_action_definition_formats.emplace<asn1::e2sm_llc::e2sm_llc_action_definition_format1_s>()
      .lower_layers_info_type = type;
  return pack_llc(action);
}

} // namespace llc
} // namespace ocudu
