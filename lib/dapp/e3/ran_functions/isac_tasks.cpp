// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "isac_tasks.h"
#include <algorithm>
#include <stdexcept>
#include <vector>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

unsigned ocudu::dapp::e3::isac_schedule_permille(const dapp::sensing_slot_schedule& schedule) noexcept
{
  return schedule.enabled() ? static_cast<unsigned>((1000ULL * schedule.duration_slots + schedule.period_slots - 1) /
                                                    schedule.period_slots)
                            : 0U;
}

unsigned ocudu::dapp::e3::isac_window_permille(unsigned nof_quiet_prbs,
                                               uint64_t nof_slots,
                                               unsigned nof_prbs,
                                               unsigned budget_slots) noexcept
{
  if (nof_prbs == 0 || budget_slots == 0) {
    return 1000;
  }
  const uint64_t slots = std::min<uint64_t>(nof_slots, budget_slots);
  return static_cast<unsigned>((1000ULL * nof_quiet_prbs * slots + static_cast<uint64_t>(nof_prbs) * budget_slots - 1) /
                               (static_cast<uint64_t>(nof_prbs) * budget_slots));
}

unsigned ocudu::dapp::e3::isac_nof_prbs(const slot_quiet_window& window) noexcept
{
  unsigned count = 0;
  for (unsigned i = 0; i != window.nof_ranges; ++i) {
    count += window.ranges[i].nof_prbs;
  }
  return count;
}

dapp::sensing_slot_schedule ocudu::dapp::e3::isac_schedule_in_force(const slot_sensing_state&          sensing,
                                                                    const dapp::sensing_slot_schedule& configured,
                                                                    uint64_t slot_count) noexcept
{
  const auto& latest = sensing.schedule[0];
  return latest.valid && latest.end_slot_count > slot_count ? latest.schedule : configured;
}

unsigned ocudu::dapp::e3::isac_mark_reserved_quiet(const slot_sensing_state&          sensing,
                                                   const dapp::sensing_slot_schedule& configured,
                                                   uint64_t                           slot_count,
                                                   slot_point                         slot,
                                                   unsigned                           nof_blocks,
                                                   span<uint8_t>                      use) noexcept
{
  if (nof_blocks == 0 || use.size() % nof_blocks != 0) {
    return 0;
  }
  const unsigned nof_symbols = static_cast<unsigned>(use.size() / nof_blocks);
  unsigned       changed     = 0;
  const auto     mark        = [&](unsigned first, unsigned end) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      uint8_t* row = use.data() + static_cast<std::size_t>(symbol) * nof_blocks;
      for (unsigned block = first; block < end; ++block) {
        if (row[block] == isac_expected_use_planned_empty) {
          row[block] = isac_expected_use_reserved_quiet;
          ++changed;
        }
      }
    }
  };
  // A sensing slot keeps every resource block quiet. The schedule of a task replaces that of the configuration.
  const slot_sensing_schedule* set      = sensing.schedule_at(slot_count);
  const auto&                  schedule = set != nullptr ? set->schedule : configured;
  if (schedule.contains(slot)) {
    mark(0, nof_blocks);
    return changed;
  }
  if (const slot_quiet_window* window = sensing.quiet_at(slot_count)) {
    for (unsigned i = 0; i != window->nof_ranges; ++i) {
      const unsigned first = window->ranges[i].first_prb;
      mark(first, std::min<unsigned>(first + window->ranges[i].nof_prbs, nof_blocks));
    }
  }
  return changed;
}

isac_task_executor::isac_task_executor(const e3ap_isac_config&             config_,
                                       std::shared_ptr<slot_control_plane> slot_control) :
  config(config_), clock(std::move(slot_control))
{
  if (!clock.available()) {
    throw std::runtime_error("sensing tasks need the slot control plane");
  }
  if (config.budget_window_slots == 0 || config.maximum_muted_permille > 1000 || config.air_lead_slots > 1024 ||
      config.minimum_lead_slots == 0) {
    throw std::runtime_error("invalid budget of the sensing tasks");
  }
  for (const auto& item : config.cells) {
    cell_state state;
    state.control  = clock.cell(item.cell);
    state.nof_prbs = item.nof_prbs;
    if (state.control == nullptr || item.nof_prbs == 0 || item.nof_prbs > 275) {
      throw std::runtime_error("sensing tasks need the slot control and the bandwidth of every cell");
    }
    state.client = state.control->open_mailbox_client();
    if (state.client == no_slot_mailbox_client) {
      throw std::runtime_error("the slot mailbox of a cell has no client handle left");
    }
    // The lead of the mailbox covers the time between the arrival of a task and its submission. It is never
    // lowered: other submitters of the cell may need more.
    if (state.control->minimum_lead_slots() < config.minimum_lead_slots) {
      state.control->set_minimum_lead_slots(config.minimum_lead_slots);
    }
    cells.emplace(item.cell, state);
  }
}

uint16_t isac_task_executor::minimum_lead_slots(uint16_t cell) const noexcept
{
  const auto found = cells.find(cell);
  if (found == cells.end()) {
    return 0;
  }
  return static_cast<uint16_t>(
      std::min<unsigned>(found->second.control->minimum_lead_slots() + air_lead_of(found->second), 20480));
}

unsigned isac_task_executor::air_lead_slots(uint16_t cell) const noexcept
{
  const auto found = cells.find(cell);
  return found != cells.end() ? air_lead_of(found->second) : config.air_lead_slots;
}

unsigned isac_task_executor::air_lead_of(const cell_state& cell) const noexcept
{
  // [Implementation-defined] 1024 slots bound the lead, as they bound its configuration.
  return std::min<unsigned>(std::max<unsigned>(config.air_lead_slots, cell.control->ul_grant_lead_slots()), 1024);
}

std::optional<isac_task_answer> isac_task_executor::submit(uint64_t                               token,
                                                           uint16_t                               dapp_id,
                                                           const isac_task_request&               task,
                                                           const std::optional<e3ap_time_target>& target_time,
                                                           uint32_t                               validity)
{
  const auto refuse = [](e3ap_cause cause, isac_task_result result, std::string detail, isac_task_outcome body = {}) {
    isac_task_answer answer;
    answer.cause       = cause;
    answer.detail      = std::move(detail);
    answer.body        = body;
    answer.body.result = result;
    return answer;
  };
  if (!task.cell && cells.size() != 1) {
    return refuse(
        e3ap_cause::invalid_request, isac_task_result::not_applied, "the RAN has several cells: the task names one");
  }
  const auto found = task.cell ? cells.find(*task.cell) : cells.begin();
  if (found == cells.end()) {
    return refuse(e3ap_cause::invalid_request,
                  isac_task_result::not_applied,
                  "the function does not serve cell " + std::to_string(*task.cell));
  }
  const uint16_t    cell_index = found->first;
  const cell_state& cell       = found->second;
  const unsigned    nof_prbs   = cell.nof_prbs;
  // The scheduler takes the task up this many slots before its first slot on the air: no uplink grant is out for
  // that slot or a later one at that time.
  const unsigned air_lead = air_lead_of(cell);

  slot_clock_reading now;
  slot_sensing_state sensing;
  if (!cell.control->read_clock(now) || !now.slot.valid() || !cell.control->read_sensing_state(sensing)) {
    return refuse(
        e3ap_cause::unspecified, isac_task_result::not_applied, "the scheduler of the cell has not run a slot yet");
  }
  if (validity > slot_target::max_relative_slots * 16ULL) {
    return refuse(e3ap_cause::invalid_request, isac_task_result::unsupported, "validitySlots exceeds 327680");
  }

  // The task is checked against the budget of the cell here, on the calling thread: the scheduler receives a record
  // that it applies without looking at it.
  slot_actuation    actuation;
  isac_task_outcome body;
  body.budget_permille     = config.maximum_muted_permille;
  actuation.request_id     = token;
  const uint64_t in_window = validity != 0 ? validity : config.budget_window_slots;
  if (const auto* window = std::get_if<isac_quiet_window>(&task.task)) {
    if (window->quietness != isac_quietness::no_new_uplink_data) {
      return refuse(e3ap_cause::invalid_request,
                    isac_task_result::unsupported,
                    "the RAN keeps quiet resources free of new uplink data only (noNewUplinkData)");
    }
    if (window->prb_ranges.size() > MAX_QUIET_WINDOW_RANGES) {
      return refuse(e3ap_cause::invalid_request, isac_task_result::unsupported, "more than 16 resource block ranges");
    }
    std::vector<bool> mask(nof_prbs, false);
    for (const auto& range : window->prb_ranges) {
      if (range.nof_prbs == 0 || static_cast<unsigned>(range.first_prb) + range.nof_prbs > nof_prbs) {
        return refuse(e3ap_cause::invalid_request,
                      isac_task_result::unsupported,
                      "a resource block range exceeds the " + std::to_string(nof_prbs) + " blocks of the cell");
      }
      std::fill(mask.begin() + range.first_prb, mask.begin() + range.first_prb + range.nof_prbs, true);
    }
    const unsigned muted_prbs = static_cast<unsigned>(std::count(mask.begin(), mask.end(), true));
    const unsigned muted =
        isac_window_permille(muted_prbs, in_window, nof_prbs, config.budget_window_slots) +
        isac_schedule_permille(isac_schedule_in_force(sensing, config.configured_schedule, now.slot_count));
    body.muted_prbs     = static_cast<uint16_t>(muted_prbs);
    body.muted_permille = static_cast<uint16_t>(std::min(muted, 1000U));
    if (muted_prbs > config.maximum_quiet_prbs) {
      return refuse(e3ap_cause::resource_exhausted,
                    isac_task_result::budget_exceeded,
                    "the window mutes " + std::to_string(muted_prbs) + " resource blocks per slot, the RAN allows " +
                        std::to_string(config.maximum_quiet_prbs),
                    body);
    }
    if (muted > config.maximum_muted_permille) {
      return refuse(e3ap_cause::resource_exhausted,
                    isac_task_result::budget_exceeded,
                    "the tasks of the cell would mute " + std::to_string(muted) + " thousandths of a window of " +
                        std::to_string(config.budget_window_slots) + " slots, the RAN allows " +
                        std::to_string(config.maximum_muted_permille),
                    body);
    }
    actuation.kind                          = slot_actuation_kind::quiet_window;
    actuation.quiet_window                  = {};
    actuation.quiet_window.nof_ranges       = static_cast<uint32_t>(window->prb_ranges.size());
    actuation.quiet_window.air_offset_slots = static_cast<uint16_t>(air_lead);
    actuation.quiet_window.owner            = dapp_id;
    for (std::size_t i = 0; i != window->prb_ranges.size(); ++i) {
      actuation.quiet_window.ranges[i] = {window->prb_ranges[i].first_prb, window->prb_ranges[i].nof_prbs};
    }
  } else if (const auto* schedule = std::get_if<isac_sensing_schedule>(&task.task)) {
    if (schedule->quietness != isac_quietness::no_new_uplink_data) {
      return refuse(e3ap_cause::invalid_request,
                    isac_task_result::unsupported,
                    "the RAN keeps sensing slots free of new uplink data only (noNewUplinkData)");
    }
    if (schedule->period_slots != 0 && (schedule->offset_slots >= schedule->period_slots ||
                                        schedule->duration_slots > schedule->period_slots - schedule->offset_slots)) {
      return refuse(e3ap_cause::invalid_request,
                    isac_task_result::unsupported,
                    "the sensing slots of a period lie within the period");
    }
    const dapp::sensing_slot_schedule wanted{schedule->period_slots, schedule->offset_slots, schedule->duration_slots};
    unsigned                          muted  = isac_schedule_permille(wanted);
    const auto&                       active = sensing.quiet[0];
    if (active.nof_ranges != 0 && active.end_slot_count > now.slot_count) {
      const uint64_t length = active.end_slot_count == slot_sensing_no_end
                                  ? config.budget_window_slots
                                  : active.end_slot_count - active.first_slot_count;
      muted += isac_window_permille(isac_nof_prbs(active), length, nof_prbs, config.budget_window_slots);
    }
    body.muted_permille = static_cast<uint16_t>(std::min(muted, 1000U));
    if (muted > config.maximum_muted_permille) {
      return refuse(e3ap_cause::resource_exhausted,
                    isac_task_result::budget_exceeded,
                    "the tasks of the cell would mute " + std::to_string(muted) +
                        " thousandths of the uplink, the RAN allows " + std::to_string(config.maximum_muted_permille),
                    body);
    }
    actuation.kind                              = slot_actuation_kind::sensing_schedule;
    actuation.sensing_schedule                  = {};
    actuation.sensing_schedule.period_slots     = wanted.period_slots;
    actuation.sensing_schedule.slot_offset      = wanted.slot_offset;
    actuation.sensing_schedule.duration_slots   = wanted.duration_slots;
    actuation.sensing_schedule.air_offset_slots = static_cast<uint16_t>(air_lead);
    actuation.sensing_schedule.owner            = dapp_id;
  } else {
    return refuse(
        e3ap_cause::unsupported_identifier, isac_task_result::unsupported, "the RAN does not serve sounding requests");
  }
  // The validity of the scheduler record runs from the slot at which the scheduler takes it up.
  actuation.validity_slots = validity != 0 ? static_cast<uint32_t>(validity + air_lead) : 0;

  // The target of the task is a slot on the air. The scheduler takes the record up air_lead slots earlier, when it
  // has not yet decided any uplink slot from the target on.
  const slot_point_extended seen = to_slot_point_extended(now.slot);
  const int                 lead = static_cast<int>(air_lead + cell.control->minimum_lead_slots());
  slot_point_extended       air  = seen + lead;
  if (target_time) {
    if (const auto* relative = std::get_if<e3ap_relative_slots>(&*target_time)) {
      air = seen + static_cast<int>(relative->slots);
    } else if (const auto* absolute = std::get_if<e3ap_radio_time>(&*target_time)) {
      if (absolute->slots_per_frame != radio_clock::slots_per_frame(now.slot.numerology) ||
          absolute->slot >= absolute->slots_per_frame) {
        return refuse(e3ap_cause::invalid_request,
                      isac_task_result::not_applied,
                      "the target does not lie on the slot grid of the cell");
      }
      if (absolute->cell && *absolute->cell != cell_index) {
        return refuse(
            e3ap_cause::invalid_request, isac_task_result::not_applied, "the target and the task name different cells");
      }
      const slot_point at{seen.numerology(), absolute->frame, absolute->slot};
      // Without a hyper frame: the next occurrence of the frame and slot, at most half a hyper frame ahead.
      air = absolute->hyper_frame ? slot_point_extended{at, *absolute->hyper_frame}
                                  : seen + (at - seen.without_hyper_sfn());
    }
  }
  const auto missed = [&](slot_time slot_seen) {
    auto answer = refuse(e3ap_cause::target_time_missed,
                         isac_task_result::not_applied,
                         "the target is closer than the minimum lead of the cell (" + std::to_string(lead) +
                             " slots) or has passed",
                         body);
    if (slot_seen.valid()) {
      answer.applied_time = clock.at(cell_index, slot_seen);
    }
    return answer;
  };
  if (air - seen < lead) {
    return missed(now.slot);
  }
  slot_point_extended decision = air - static_cast<int>(air_lead);
  actuation.target             = slot_target::at(decision.hyper_sfn(), decision.sfn(), decision.slot_index());

  slot_submit_result result = cell.control->submit(cell.client, actuation);
  // A task without a target asks for the first slot that the cell can serve. The cell may have moved on a slot since
  // its clock was read: the task then takes the first slot from the one that the mailbox saw, instead of failing.
  for (unsigned attempt = 0; attempt != 4 && !target_time && result.status == slot_submit_status::target_slot_missed &&
                             result.slot_seen.valid();
       ++attempt) {
    decision = to_slot_point_extended(result.slot_seen) + static_cast<int>(cell.control->minimum_lead_slots()) + 1;
    actuation.target = slot_target::at(decision.hyper_sfn(), decision.sfn(), decision.slot_index());
    result           = cell.control->submit(cell.client, actuation);
  }
  switch (result.status) {
    case slot_submit_status::queued:
      break;
    case slot_submit_status::invalid:
      return refuse(e3ap_cause::invalid_request,
                    isac_task_result::not_applied,
                    "the slot mailbox refused the task as malformed",
                    body);
    case slot_submit_status::target_slot_missed:
      return missed(result.slot_seen);
    case slot_submit_status::mailbox_full:
      return refuse(
          e3ap_cause::resource_exhausted, isac_task_result::not_applied, "the slot mailbox of the cell is full", body);
    case slot_submit_status::no_slot_clock:
      return refuse(e3ap_cause::unspecified,
                    isac_task_result::not_applied,
                    "the scheduler of the cell has not run a slot yet",
                    body);
  }
  pending_task pending;
  pending.cell     = cell_index;
  pending.air_lead = air_lead;
  pending.body     = body;
  uint64_t wait_ns = outcome_grace_ns;
  if (result.target_slot_count > result.slot_seen_count) {
    wait_ns += (result.target_slot_count - result.slot_seen_count) * (1'000'000ULL >> now.slot.numerology);
  }
  pending.deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(wait_ns);
  waiting.emplace(token, pending);
  return std::nullopt;
}

void isac_task_executor::poll(const std::function<void(uint64_t, isac_task_answer)>& done) noexcept
{
  try {
    slot_actuation_outcome outcomes[16];
    for (const auto& [cell_index, cell] : cells) {
      while (true) {
        const size_t count = cell.control->poll_outcomes(cell.client, outcomes);
        for (size_t i = 0; i != count; ++i) {
          const slot_actuation_outcome& outcome = outcomes[i];
          // The expiry of a validity and a supersession report on a task that was answered when it was applied.
          const auto found = waiting.find(outcome.request_id);
          if (found == waiting.end() || outcome.result == slot_actuation_result::reverted ||
              outcome.result == slot_actuation_result::superseded) {
            continue;
          }
          isac_task_answer answer;
          answer.body = found->second.body;
          switch (outcome.result) {
            case slot_actuation_result::applied:
            case slot_actuation_result::applied_partially:
              // The scheduler acts the air lead of the task before the slot on the air that the answer names.
              answer.positive             = true;
              answer.body.result          = isac_task_result::applied;
              answer.applied_monotonic_ns = outcome.monotonic_ns;
              answer.applied_time         = clock.at(
                  cell_index,
                  to_slot_time(to_slot_point_extended(outcome.slot) + static_cast<int>(found->second.air_lead)));
              break;
            case slot_actuation_result::target_slot_missed:
              answer.cause        = e3ap_cause::target_time_missed;
              answer.detail       = "the target slot had passed when the scheduler saw the task";
              answer.body.result  = isac_task_result::not_applied;
              answer.applied_time = clock.at(cell_index, outcome.slot, outcome.monotonic_ns);
              break;
            default:
              answer.cause       = e3ap_cause::resource_exhausted;
              answer.detail      = "the scheduler discarded the task: too many wait, or the cell stopped";
              answer.body.result = isac_task_result::not_applied;
              break;
          }
          const uint64_t token = found->first;
          waiting.erase(found);
          done(token, std::move(answer));
        }
        if (count < std::size(outcomes)) {
          break;
        }
      }
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto it = waiting.begin(); it != waiting.end();) {
      if (now >= it->second.deadline) {
        isac_task_answer answer;
        answer.detail        = "the scheduler reported no outcome";
        answer.body          = it->second.body;
        answer.body.result   = isac_task_result::not_applied;
        const uint64_t token = it->first;
        it                   = waiting.erase(it);
        done(token, std::move(answer));
      } else {
        ++it;
      }
    }
  } catch (...) {
    // Out of memory while an answer was built: the task stays unanswered until its deadline.
  }
}
