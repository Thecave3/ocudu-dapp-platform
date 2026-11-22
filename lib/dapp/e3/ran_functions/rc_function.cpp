// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#include "rc_function.h"
#include "radio_clock.h"
#include "ocudu/dapp/e3/e3sm_rc.h"
#include "ocudu/ran/plmn_identity.h"
#include <chrono>
#include <map>
#include <stdexcept>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

class rc_function final : public e3_ran_function
{
public:
  rc_function(std::shared_ptr<slot_control_plane> slot_control,
              const e3ap_rc_control_config&       config,
              uint16_t                            ran_function_id) :
    clock(std::move(slot_control))
  {
    if (!clock.available()) {
      throw std::runtime_error("the E3SM-RC function needs the slot control plane");
    }
    if (config.cells.empty()) {
      throw std::runtime_error("the E3SM-RC function needs the cells that it controls");
    }
    e3rc_function_data data;
    data.actions.push_back({e3rc_control_slice_prb_quota,
                            e3rc_style_radio_resource_allocation,
                            e3rc_action_slice_level_prb_quota,
                            "Slice-level PRB quota",
                            true});
    for (const auto& item : config.cells) {
      auto* control = clock.cell(item.cell);
      if (control == nullptr || item.nof_prbs == 0 || item.nof_prbs > 275) {
        throw std::runtime_error("invalid cell of the E3SM-RC function");
      }
      cell_state state;
      state.control  = control;
      state.nof_prbs = item.nof_prbs;
      state.client   = control->open_mailbox_client();
      if (state.client == no_slot_mailbox_client) {
        throw std::runtime_error("the slot mailbox of a cell has no client handle left");
      }
      // The lead covers the time between the arrival of a control and its submission. It is never lowered: other
      // submitters of the cell may need more.
      if (control->minimum_lead_slots() < config.minimum_lead_slots) {
        control->set_minimum_lead_slots(config.minimum_lead_slots);
      }
      data.cells.push_back({item.cell, item.nof_prbs, static_cast<uint16_t>(control->minimum_lead_slots())});
      cells.emplace(item.cell, state);
    }
    auto encoded = e3rc_codec::encode(data);
    if (!encoded) {
      throw std::runtime_error("cannot encode the E3SM-RC function data: " + encoded.detail);
    }
    function.ran_function_identifier = ran_function_id;
    function.control_identifiers     = {e3rc_control_slice_prb_quota};
    function.ran_function_data       = std::move(*encoded.value);
    function.ran_function_name       = "E3SM-RC";
    function.ran_function_version    = "1.0.0";
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.timed_controls = true;
    return result;
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    const auto refuse = [](e3ap_cause cause, std::string detail) {
      return e3_control_outcome::refuse(cause, std::move(detail));
    };
    auto decoded = e3rc_codec::decode_control(request.data);
    if (!decoded) {
      return e3_control_outcome::refuse(
          e3ap_cause::invalid_request, "actionData is not an E3RC-ControlMessage: " + decoded.detail, true);
    }
    const e3rc_control_message& message = *decoded.value;
    if (message.ric_style_type != e3rc_style_radio_resource_allocation ||
        message.ric_control_action_id != e3rc_action_slice_level_prb_quota) {
      return refuse(e3ap_cause::unsupported_identifier,
                    "the function serves E2SM-RC control style 2, action 6 (slice-level PRB quota) only");
    }
    if (!message.cell && cells.size() != 1) {
      return refuse(e3ap_cause::invalid_request, "the DU has several cells: the control header names one");
    }
    const auto found = message.cell ? cells.find(*message.cell) : cells.begin();
    if (found == cells.end()) {
      std::string controlled;
      for (const auto& item : cells) {
        controlled += (controlled.empty() ? "" : ", ") + std::to_string(item.first);
      }
      return refuse(e3ap_cause::invalid_request,
                    "the control header names cell " + std::to_string(*message.cell) +
                        ", which the function does not control (cells: " + controlled + ")");
    }
    const uint16_t cell_index = found->first;
    cell_state&    cell       = found->second;

    // The ratios become RB limits of the cell, as the DU does for O-RRMPolicyRatio.
    slot_actuation actuation;
    actuation.request_id = request.token;
    actuation.kind       = slot_actuation_kind::slice_allocation;
    for (const auto& group : message.rrm_policy_ratio_list) {
      if (group.dedicated_prb_policy_ratio > group.min_prb_policy_ratio ||
          group.min_prb_policy_ratio > group.max_prb_policy_ratio) {
        return refuse(e3ap_cause::invalid_request,
                      "the ratios of a group satisfy dedicated <= minimum <= maximum: the minimum includes the "
                      "dedicated share and the maximum includes both");
      }
      for (const auto& member : group.members) {
        if (actuation.slice_allocation.nof_slices == MAX_SLICE_ALLOCATION_ENTRIES) {
          return refuse(e3ap_cause::invalid_request, "a control names at most 16 RRM policy members");
        }
        const auto plmn = plmn_identity::from_bytes(member.plmn_identity);
        if (!plmn.has_value()) {
          return refuse(e3ap_cause::invalid_request, "a PLMN identity of the control is not valid");
        }
        auto& entry    = actuation.slice_allocation.slices[actuation.slice_allocation.nof_slices++];
        entry.plmn_bcd = plmn.value().to_bcd();
        entry.sst      = member.sst;
        entry.sd       = member.sd.value_or(slice_allocation_entry::no_sd);
        entry.ded_rbs  = to_rbs(group.dedicated_prb_policy_ratio, cell.nof_prbs);
        entry.min_rbs  = to_rbs(group.min_prb_policy_ratio, cell.nof_prbs);
        entry.max_rbs  = to_rbs(group.max_prb_policy_ratio, cell.nof_prbs);
      }
    }
    actuation.validity_slots = request.validity_slots.value_or(0);

    // The target of the dApp becomes the target of the mailbox, on the slot grid of the cell.
    if (request.target_time) {
      if (const auto* relative = std::get_if<e3ap_relative_slots>(&*request.target_time)) {
        actuation.target = slot_target::after(relative->slots);
      } else if (const auto* absolute = std::get_if<e3ap_radio_time>(&*request.target_time)) {
        slot_clock_reading now;
        if (!cell.control->read_clock(now) || !now.slot.valid()) {
          return refuse(e3ap_cause::unspecified, "the scheduler of the cell has not run a slot yet");
        }
        if (absolute->slots_per_frame != radio_clock::slots_per_frame(now.slot.numerology) ||
            absolute->slot >= absolute->slots_per_frame) {
          return refuse(e3ap_cause::invalid_request, "the target does not lie on the slot grid of the cell");
        }
        if (absolute->cell && *absolute->cell != cell_index) {
          return refuse(e3ap_cause::invalid_request, "the target and the control header name different cells");
        }
        actuation.target = absolute->hyper_frame
                               ? slot_target::at(*absolute->hyper_frame, absolute->frame, absolute->slot)
                               : slot_target::at(absolute->frame, absolute->slot);
      }
    }

    const slot_submit_result result = cell.control->submit(cell.client, actuation);
    switch (result.status) {
      case slot_submit_status::queued:
        break;
      case slot_submit_status::invalid:
        return refuse(e3ap_cause::invalid_request, "the slot mailbox refused the allocation as malformed");
      case slot_submit_status::target_slot_missed: {
        auto missed = refuse(e3ap_cause::target_time_missed,
                             "the target is closer than the minimum lead of the cell (" +
                                 std::to_string(cell.control->minimum_lead_slots()) + " slots) or has passed");
        if (result.slot_seen.valid()) {
          missed.applied_time = clock.at(cell_index, result.slot_seen);
        }
        return missed;
      }
      case slot_submit_status::mailbox_full:
        return refuse(e3ap_cause::resource_exhausted, "the slot mailbox of the cell is full");
      case slot_submit_status::no_slot_clock:
        return refuse(e3ap_cause::unspecified, "the scheduler of the cell has not run a slot yet");
    }

    // The scheduler answers at the target slot. The deadline covers a scheduler that never reaches it.
    pending_control pending;
    pending.cell       = cell_index;
    uint64_t wait_ns   = outcome_grace_ns;
    if (result.target_slot_count > result.slot_seen_count && result.slot_seen.valid()) {
      wait_ns += (result.target_slot_count - result.slot_seen_count) * (1'000'000ULL >> result.slot_seen.numerology);
    }
    pending.deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(wait_ns);
    try {
      waiting.emplace(request.token, pending);
    } catch (...) {
      // The actuation is queued and its outcome will find no control to answer.
      return refuse(e3ap_cause::resource_exhausted, "out of memory");
    }
    return std::nullopt;
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    slot_actuation_outcome outcomes[16];
    for (auto& [cell_index, cell] : cells) {
      while (true) {
        const size_t count = cell.control->poll_outcomes(cell.client, outcomes);
        for (size_t i = 0; i != count; ++i) {
          complete(completer, cell_index, outcomes[i]);
        }
        if (count < std::size(outcomes)) {
          break;
        }
      }
    }
    if (waiting.empty()) {
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto it = waiting.begin(); it != waiting.end();) {
      if (now >= it->second.deadline) {
        completer.complete(it->first,
                           e3_control_outcome::refuse(e3ap_cause::unspecified, "the scheduler reported no outcome"));
        it = waiting.erase(it);
      } else {
        ++it;
      }
    }
  }

  bool has_deferred_controls() const noexcept override { return !waiting.empty(); }

private:
  /// [Implementation-defined] Time that the scheduler has to report an outcome after the target slot.
  static constexpr uint64_t outcome_grace_ns = 2'000'000'000ULL;

  struct cell_state {
    slot_cell_control*     control{nullptr};
    uint16_t               nof_prbs{0};
    slot_mailbox_client_id client{no_slot_mailbox_client};
  };

  struct pending_control {
    uint16_t                              cell{0};
    std::chrono::steady_clock::time_point deadline;
  };

  static uint16_t to_rbs(uint8_t ratio, uint16_t nof_prbs) noexcept
  {
    return static_cast<uint16_t>(static_cast<int>((1.0 * ratio / 100) * nof_prbs));
  }

  void complete(e3_control_completer& completer, uint16_t cell_index, const slot_actuation_outcome& outcome) noexcept
  {
    // The expiry of a validity and a supersession report on a control that was answered when it was applied.
    const auto found = waiting.find(outcome.request_id);
    if (found == waiting.end()) {
      return;
    }
    e3_control_outcome result;
    try {
      switch (outcome.result) {
        case slot_actuation_result::applied:
        case slot_actuation_result::applied_partially: {
          e3rc_control_outcome body;
          body.applied_partially = outcome.result == slot_actuation_result::applied_partially;
          body.slot_count        = outcome.slot_count;
          auto encoded           = e3rc_codec::encode(body);
          result.positive        = true;
          if (encoded) {
            result.outcome = std::move(*encoded.value);
          }
          result.applied_time = clock.at(cell_index, outcome.slot, outcome.monotonic_ns);
          break;
        }
        case slot_actuation_result::target_slot_missed:
          result = e3_control_outcome::refuse(e3ap_cause::target_time_missed,
                                              "the target slot had passed when the scheduler saw the control");
          result.applied_time = clock.at(cell_index, outcome.slot, outcome.monotonic_ns);
          break;
        case slot_actuation_result::discarded:
          result = e3_control_outcome::refuse(e3ap_cause::resource_exhausted,
                                              "the scheduler discarded the control: too many wait, or the cell stopped");
          break;
        case slot_actuation_result::reverted:
        case slot_actuation_result::superseded:
          return;
      }
    } catch (...) {
      result          = {};
      result.positive = false;
    }
    const uint64_t token = found->first;
    waiting.erase(found);
    completer.complete(token, std::move(result));
  }

  radio_clock                         clock;
  e3ap_ran_function_definition        function;
  std::map<uint16_t, cell_state>      cells;
  std::map<uint64_t, pending_control> waiting;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::dapp::e3::create_rc_function(std::shared_ptr<slot_control_plane> slot_control,
                                                                     const e3ap_rc_control_config&       config,
                                                                     uint16_t ran_function_id)
{
  return std::make_shared<rc_function>(std::move(slot_control), config, ran_function_id);
}
