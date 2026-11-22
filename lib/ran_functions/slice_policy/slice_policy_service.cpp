// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include "fmt/format.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <utility>

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

/// Converts a percentage of the RBs of a cell into RBs, as the DU does for its configured RRM policy ratios.
uint16_t to_rbs(unsigned ratio, uint16_t nof_prbs)
{
  return static_cast<uint16_t>(static_cast<int>((1.0 * ratio / 100) * nof_prbs));
}

void merge(std::vector<slice_policy_limits>& into, const std::vector<slice_policy_limits>& from)
{
  for (const slice_policy_limits& item : from) {
    auto found = std::find_if(
        into.begin(), into.end(), [&item](const auto& other) { return other.rrc_member == item.rrc_member; });
    if (found != into.end()) {
      found->rbs = item.rbs;
    } else {
      into.push_back(item);
    }
  }
}

class slice_policy_service_impl final : public slice_policy_service
{
public:
  explicit slice_policy_service_impl(slice_policy_config config_) : config(std::move(config_))
  {
    for (const slice_policy_cell& item : config.cells) {
      cell_state state;
      state.info    = item;
      state.control = config.slot_control->cell(item.cell_index);
      state.client  = state.control->open_mailbox_client();
      // The lead covers the time between the arrival of a control and its submission. It is never lowered: other
      // submitters of the cell may need more.
      if (state.control->minimum_lead_slots() < config.minimum_lead_slots) {
        state.control->set_minimum_lead_slots(config.minimum_lead_slots);
      }
      has_clients = has_clients and state.client != no_slot_mailbox_client;
      state.reported = item.configured;
      infos.push_back(item);
      cell_states.push_back(std::move(state));
    }
  }

  /// Returns false if the mailbox of a cell had no client handle left.
  bool valid() const noexcept { return has_clients; }

  const std::vector<slice_policy_cell>& cells() const noexcept override { return infos; }

  unsigned minimum_lead_slots(du_cell_index_t cell_index) const noexcept override
  {
    for (const cell_state& cell : cell_states) {
      if (cell.info.cell_index == cell_index) {
        return cell.control->minimum_lead_slots();
      }
    }
    return config.minimum_lead_slots;
  }

  bool authorises(const control_origin& origin) const noexcept override
  {
    switch (origin.interface) {
      case control_interface::e2:
        return config.e2_authorised;
      case control_interface::e3:
        return config.e3_authorised;
      case control_interface::local:
        return config.local_authorised;
    }
    return false;
  }

  void execute(const slice_policy_request& request, slice_policy_completion on_outcome) override
  {
    slice_policy_outcome refused;
    const auto           refuse = [&](control_status status, std::string detail) {
      refused.status = status;
      refused.detail = std::move(detail);
      nof_refused.fetch_add(1, std::memory_order_relaxed);
      on_outcome(refused);
    };

    if (not authorises(request.origin)) {
      refuse(control_status::not_authorised, "the slice-level PRB quota is not open to this interface");
      return;
    }
    std::string detail;
    if (not validate(request, detail)) {
      refuse(control_status::invalid_request, std::move(detail));
      return;
    }
    std::vector<cell_state*> targets = resolve_cells(request, detail);
    if (targets.empty()) {
      refuse(control_status::invalid_request, std::move(detail));
      return;
    }
    refused.cell = targets.front()->info.cell_index;

    pending_request pending;
    pending.origin       = request.origin;
    pending.completion   = std::move(on_outcome);
    pending.validity     = request.validity_slots;
    for (const rrm_policy_ratio_group& group : request.groups) {
      const slice_policy_ratios ratios{static_cast<uint8_t>(group.dedicated_ratio.value_or(0)),
                                       static_cast<uint8_t>(*group.minimum_ratio),
                                       static_cast<uint8_t>(*group.maximum_ratio)};
      for (const rrm_policy_member& member : group.policy_members_list) {
        pending.ratios.push_back({member, ratios});
      }
    }
    pending.outcome.cell = targets.front()->info.cell_index;
    // One millisecond bounds the duration of a slot of any numerology.
    std::chrono::milliseconds wait = config.outcome_grace;
    if (request.target.has_value()) {
      wait += std::chrono::milliseconds(request.target->kind == slot_target::kind_t::relative
                                            ? request.target->relative_slots
                                            : slot_target::max_relative_slots);
    }
    pending.deadline = std::chrono::steady_clock::now() + wait;

    slice_policy_completion completion;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const uint64_t              id = next_request_id++;
      for (cell_state* cell : targets) {
        slot_actuation actuation;
        actuation.request_id     = id;
        actuation.kind           = slot_actuation_kind::slice_allocation;
        actuation.validity_slots = request.validity_slots;
        if (request.target.has_value()) {
          actuation.target = *request.target;
        }
        std::vector<slice_policy_limits> limits = to_limits(request, cell->info.nof_prbs);
        for (const slice_policy_limits& item : limits) {
          slice_allocation_entry& entry = actuation.slice_allocation.slices[actuation.slice_allocation.nof_slices++];
          entry.plmn_bcd                = item.rrc_member.plmn_id.to_bcd();
          entry.sst                     = item.rrc_member.s_nssai.sst.value();
          entry.sd =
              item.rrc_member.s_nssai.sd.is_set() ? item.rrc_member.s_nssai.sd.value() : slice_allocation_entry::no_sd;
          entry.ded_rbs = static_cast<uint16_t>(item.rbs.dedicated());
          entry.min_rbs = static_cast<uint16_t>(item.rbs.min());
          entry.max_rbs = static_cast<uint16_t>(item.rbs.max());
        }
        const slot_submit_result result = cell->control->submit(cell->client, actuation);
        if (result.status == slot_submit_status::queued) {
          pending.limits.emplace(cell->info.cell_index, std::move(limits));
          ++pending.outstanding;
          continue;
        }
        // A cell that refuses decides the outcome. The cells that queued the request before it apply it.
        if (not pending.refused) {
          pending.refused        = true;
          pending.outcome.cell   = cell->info.cell_index;
          pending.outcome.slot   = result.slot_seen;
          pending.outcome.utc_ns = 0;
          switch (result.status) {
            case slot_submit_status::target_slot_missed:
              pending.outcome.status     = control_status::target_slot_missed;
              pending.outcome.slot_count = result.slot_seen_count;
              pending.outcome.detail     = "the target is closer than the minimum lead of the cell (" +
                                       std::to_string(cell->control->minimum_lead_slots()) + " slots) or has passed";
              break;
            case slot_submit_status::mailbox_full:
              pending.outcome.status = control_status::resources_unavailable;
              pending.outcome.detail = "the slot mailbox of the cell is full";
              break;
            case slot_submit_status::no_slot_clock:
              pending.outcome.status = control_status::failed;
              pending.outcome.detail = "the scheduler of the cell has not run a slot yet";
              break;
            default:
              pending.outcome.status = control_status::invalid_request;
              pending.outcome.detail = "the slot mailbox refused the allocation as malformed";
              break;
          }
        }
      }
      if (pending.outstanding != 0) {
        waiting.emplace(id, std::move(pending));
        return;
      }
      completion = std::move(pending.completion);
    }
    count(pending.outcome.status);
    completion(pending.outcome);
  }

  void poll() noexcept override
  {
    std::vector<std::pair<slice_policy_completion, slice_policy_outcome>> done;
    std::vector<slice_policy_change>                                      changes;
    try {
      std::lock_guard<std::mutex> lock(mutex);
      slot_actuation_outcome      outcomes[16];
      for (cell_state& cell : cell_states) {
        bool                   polled = false;
        slot_actuation_outcome last;
        while (true) {
          const size_t count = cell.control->poll_outcomes(cell.client, outcomes);
          for (size_t i = 0; i != count; ++i) {
            handle(cell, outcomes[i], done);
            polled = true;
            last   = outcomes[i];
          }
          if (count < std::size(outcomes)) {
            break;
          }
        }
        // The outcomes of one poll form one change, so that a request that replaces another in the same slot is not
        // reported as a return to the limits that preceded both.
        if (polled and has_listeners.load(std::memory_order_relaxed)) {
          find_change(cell, last, changes);
        }
      }
      if (not waiting.empty()) {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = waiting.begin(); it != waiting.end();) {
          if (now >= it->second.deadline) {
            it->second.outcome.status = control_status::failed;
            it->second.outcome.detail = "the scheduler reported no outcome";
            done.emplace_back(std::move(it->second.completion), it->second.outcome);
            it = waiting.erase(it);
          } else {
            ++it;
          }
        }
      }
    } catch (...) {
      // Out of memory: the requests that could not be completed are completed at their deadline.
    }
    for (auto& item : done) {
      count(item.second.status);
      item.first(item.second);
    }
    if (not changes.empty()) {
      std::lock_guard<std::mutex> lock(listener_mutex);
      for (const slice_policy_change& change : changes) {
        for (const auto& listener : listeners) {
          listener.second(change);
        }
      }
    }
  }

  bool reports_changes() const noexcept override { return true; }

  uint64_t add_change_listener(slice_policy_change_listener listener) override
  {
    if (not listener) {
      return 0;
    }
    std::lock_guard<std::mutex> lock(listener_mutex);
    const uint64_t              id = next_listener_id++;
    listeners.emplace_back(id, std::move(listener));
    has_listeners.store(true, std::memory_order_relaxed);
    if (listeners.size() == 1) {
      // The limits in force as the scheduler has them now are the reference of the first change reported.
      std::lock_guard<std::mutex> state_lock(mutex);
      for (cell_state& cell : cell_states) {
        cell.reported        = in_force(cell);
        cell.reported_ratios = cell.applied_ratios;
        merge_ratios(cell.reported_ratios, cell.override_ratios);
      }
    }
    return id;
  }

  void remove_change_listener(uint64_t listener_id) override
  {
    std::lock_guard<std::mutex> lock(listener_mutex);
    listeners.erase(std::remove_if(listeners.begin(),
                                   listeners.end(),
                                   [listener_id](const auto& item) { return item.first == listener_id; }),
                    listeners.end());
    has_listeners.store(not listeners.empty(), std::memory_order_relaxed);
  }

  bool has_pending() const noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    return not waiting.empty();
  }

  void set_store(slice_policy_store* store_) noexcept override
  {
    std::lock_guard<std::mutex> lock(mutex);
    std::lock_guard<std::mutex> store_lock(store_mutex);
    store = store_;
  }

  bool read(du_cell_index_t cell_index, slice_policy_state& state) override
  {
    state = {};
    {
      std::lock_guard<std::mutex> store_lock(store_mutex);
      if (store != nullptr) {
        state.stored = store->read(cell_index);
      }
    }
    std::lock_guard<std::mutex> lock(mutex);
    for (const cell_state& cell : cell_states) {
      if (cell.info.cell_index == cell_index) {
        state.applied                 = cell.applied;
        state.override_limits         = cell.override_limits;
        state.last_applied_slot       = cell.last_slot;
        state.last_applied_slot_count = cell.last_slot_count;
        return true;
      }
    }
    return false;
  }

  slice_policy_stats stats() const noexcept override
  {
    slice_policy_stats result;
    result.nof_executed = nof_executed.load(std::memory_order_relaxed);
    result.nof_refused  = nof_refused.load(std::memory_order_relaxed);
    result.nof_missed   = nof_missed.load(std::memory_order_relaxed);
    result.nof_commits  = nof_commits.load(std::memory_order_relaxed);
    return result;
  }

private:
  /// Ratios of one member.
  struct member_ratios {
    rrm_policy_member   member;
    slice_policy_ratios ratios;
  };

  /// Last request applied to a member.
  struct member_writer {
    rrm_policy_member member;
    control_origin    origin;
    slot_time         slot;
  };

  static bool same_origin(const control_origin& lhs, const control_origin& rhs)
  {
    return lhs.interface == rhs.interface and lhs.peer == rhs.peer;
  }

  struct cell_state {
    slice_policy_cell      info;
    slot_cell_control*     control = nullptr;
    slot_mailbox_client_id client  = no_slot_mailbox_client;
    /// Limits applied without a validity, by member.
    std::vector<slice_policy_limits> applied;
    /// Limits of the request with a validity that is in force, and its identifier.
    std::vector<slice_policy_limits> override_limits;
    uint64_t                         override_request = 0;
    slot_time                        last_slot;
    uint64_t                         last_slot_count = 0;
    /// Limits in force as the last change reported them, or as configured.
    std::vector<slice_policy_limits> reported;
    /// Ratios of the requests whose limits are applied, in force, and reported.
    std::vector<member_ratios> applied_ratios;
    std::vector<member_ratios> override_ratios;
    std::vector<member_ratios> reported_ratios;
    /// Origin and slot of the last request applied to each member.
    std::vector<member_writer> writers;
    /// Origin of the last request applied since the last change was reported.
    std::optional<control_origin> last_origin;
  };

  static void merge_ratios(std::vector<member_ratios>& into, const std::vector<member_ratios>& from)
  {
    for (const member_ratios& item : from) {
      auto found =
          std::find_if(into.begin(), into.end(), [&item](const auto& other) { return other.member == item.member; });
      if (found != into.end()) {
        found->ratios = item.ratios;
      } else {
        into.push_back(item);
      }
    }
  }

  static std::optional<slice_policy_ratios> ratios_of(const std::vector<member_ratios>& list,
                                                      const rrm_policy_member&          member)
  {
    auto found = std::find_if(list.begin(), list.end(), [&member](const auto& item) { return item.member == member; });
    return found != list.end() ? std::optional<slice_policy_ratios>(found->ratios) : std::nullopt;
  }

  /// Returns the limits that the scheduler of a cell has in force. Called with the mutex held.
  static std::vector<slice_policy_limits> in_force(const cell_state& cell)
  {
    std::vector<slice_policy_limits> result = cell.info.configured;
    merge(result, cell.applied);
    merge(result, cell.override_limits);
    return result;
  }

  static bool same_limits(const rrm_policy_ratio_rb_limits& lhs, const rrm_policy_ratio_rb_limits& rhs)
  {
    return lhs.min() == rhs.min() and lhs.max() == rhs.max() and lhs.dedicated() == rhs.dedicated();
  }

  /// Adds the change of the limits in force of a cell since the last one reported, if any. Called with the mutex held.
  void find_change(cell_state& cell, const slot_actuation_outcome& last, std::vector<slice_policy_change>& changes)
  {
    std::vector<slice_policy_limits> now        = in_force(cell);
    std::vector<member_ratios>       now_ratios = cell.applied_ratios;
    merge_ratios(now_ratios, cell.override_ratios);
    slice_policy_change change;
    for (const slice_policy_limits& item : now) {
      // A cell without the slice of a member ignores its limits: the configured members are those that it has.
      const bool configured = std::any_of(cell.info.configured.begin(),
                                          cell.info.configured.end(),
                                          [&item](const auto& other) { return other.rrc_member == item.rrc_member; });
      if (not cell.info.configured.empty() and not configured) {
        continue;
      }
      const auto previous = std::find_if(cell.reported.begin(), cell.reported.end(), [&item](const auto& other) {
        return other.rrc_member == item.rrc_member;
      });
      if (previous != cell.reported.end() and same_limits(previous->rbs, item.rbs)) {
        continue;
      }
      slice_policy_member_change member;
      member.member = item.rrc_member;
      if (previous != cell.reported.end()) {
        member.before        = previous->rbs;
        member.before_ratios = ratios_of(cell.reported_ratios, item.rrc_member);
      }
      member.after        = item.rbs;
      member.after_ratios = ratios_of(now_ratios, item.rrc_member);
      change.members.push_back(std::move(member));
    }
    cell.reported        = std::move(now);
    cell.reported_ratios = std::move(now_ratios);
    // A change without a request since the last one is the end of a validity.
    std::optional<control_origin> origin = std::exchange(cell.last_origin, std::nullopt);
    if (change.members.empty()) {
      return;
    }
    change.cell_index        = cell.info.cell_index;
    change.nr_cgi            = cell.info.nr_cgi;
    change.nof_prbs          = cell.info.nof_prbs;
    change.override_in_force = not cell.override_limits.empty();
    change.origin            = origin;
    change.slot              = last.slot;
    change.slot_count        = last.slot_count;
    change.utc_ns            = utc_of(cell, last.monotonic_ns);
    changes.push_back(std::move(change));
  }

  struct pending_request {
    control_origin          origin;
    slice_policy_completion completion;
    /// Cells whose scheduler has not answered yet.
    unsigned outstanding = 0;
    uint32_t validity    = 0;
    /// Whether a cell refused or missed the request, which then decides the outcome.
    bool refused = false;
    /// Whether a cell applied the request.
    bool applied = false;
    /// Limits submitted to each cell.
    std::map<du_cell_index_t, std::vector<slice_policy_limits>> limits;
    /// Ratios of the request, by member.
    std::vector<member_ratios>                                  ratios;
    slice_policy_outcome                                        outcome;
    std::chrono::steady_clock::time_point                       deadline;
  };

  /// Records the origin of a request applied to a cell and lists the members whose limits another origin had set.
  /// Called with the mutex held.
  static void record_writers(cell_state&                         cell,
                             const pending_request&              pending,
                             const slot_time&                    slot,
                             std::vector<slice_policy_override>* overrides)
  {
    for (const member_ratios& item : pending.ratios) {
      auto writer = std::find_if(cell.writers.begin(), cell.writers.end(), [&item](const member_writer& other) {
        return other.member == item.member;
      });
      if (writer == cell.writers.end()) {
        cell.writers.push_back({item.member, pending.origin, slot});
        continue;
      }
      if (overrides != nullptr and not same_origin(writer->origin, pending.origin)) {
        overrides->push_back({item.member, writer->origin, writer->slot});
      }
      writer->origin = pending.origin;
      writer->slot   = slot;
    }
    cell.last_origin = pending.origin;
  }

  static bool validate(const slice_policy_request& request, std::string& detail)
  {
    if (request.groups.empty()) {
      detail = "the request names no RRM policy ratio group";
      return false;
    }
    unsigned nof_members = 0;
    for (const rrm_policy_ratio_group& group : request.groups) {
      if (group.policy_members_list.empty()) {
        detail = "an RRM policy ratio group names no member";
        return false;
      }
      if (not group.minimum_ratio.has_value() or not group.maximum_ratio.has_value()) {
        detail = "an RRM policy ratio group states the minimum and the maximum ratio";
        return false;
      }
      const unsigned dedicated = group.dedicated_ratio.value_or(0);
      if (*group.maximum_ratio > 100 or dedicated > *group.minimum_ratio or
          *group.minimum_ratio > *group.maximum_ratio) {
        detail = "the ratios of a group satisfy dedicated <= minimum <= maximum <= 100: the minimum includes the "
                 "dedicated share and the maximum includes both";
        return false;
      }
      nof_members += group.policy_members_list.size();
    }
    if (nof_members > MAX_SLICE_ALLOCATION_ENTRIES) {
      detail = "a request names at most 16 RRM policy members";
      return false;
    }
    return true;
  }

  static std::vector<slice_policy_limits> to_limits(const slice_policy_request& request, uint16_t nof_prbs)
  {
    std::vector<slice_policy_limits> limits;
    for (const rrm_policy_ratio_group& group : request.groups) {
      const rrm_policy_ratio_rb_limits rbs(to_rbs(group.dedicated_ratio.value_or(0), nof_prbs),
                                           to_rbs(*group.minimum_ratio, nof_prbs),
                                           to_rbs(*group.maximum_ratio, nof_prbs));
      for (const rrm_policy_member& member : group.policy_members_list) {
        limits.push_back({member, rbs});
      }
    }
    return limits;
  }

  std::vector<cell_state*> resolve_cells(const slice_policy_request& request, std::string& detail)
  {
    std::vector<cell_state*> targets;
    for (cell_state& cell : cell_states) {
      if (request.cell.has_value() and cell.info.cell_index != *request.cell) {
        continue;
      }
      if (request.nr_cgi.has_value() and not(cell.info.nr_cgi == *request.nr_cgi)) {
        continue;
      }
      targets.push_back(&cell);
    }
    if (targets.empty()) {
      std::string controlled;
      for (const cell_state& cell : cell_states) {
        controlled += (controlled.empty() ? "" : ", ") + std::to_string(cell.info.cell_index);
      }
      detail = (request.cell.has_value() ? "the request names cell " + std::to_string(*request.cell)
                                         : std::string("the request names a cell identity")) +
               ", which the DU does not control (cells: " + controlled + ")";
    }
    return targets;
  }

  /// Returns the wall-clock time of a slot decision from its monotonic time and the slot clock of the cell.
  static uint64_t utc_of(const cell_state& cell, uint64_t monotonic_ns)
  {
    slot_clock_reading now;
    if (monotonic_ns == 0 or not cell.control->read_clock(now) or now.realtime_ns == 0) {
      return 0;
    }
    return static_cast<uint64_t>(static_cast<int64_t>(now.realtime_ns) -
                                 (static_cast<int64_t>(now.monotonic_ns) - static_cast<int64_t>(monotonic_ns)));
  }

  /// Handles one outcome of the scheduler of a cell. Called with the mutex held.
  void handle(cell_state&                                                            cell,
              const slot_actuation_outcome&                                          outcome,
              std::vector<std::pair<slice_policy_completion, slice_policy_outcome>>& done)
  {
    if (outcome.result == slot_actuation_result::reverted or outcome.result == slot_actuation_result::superseded) {
      // The validity of a request expired, or a later request replaced it. Its submitter was answered when it was
      // applied.
      if (outcome.request_id == cell.override_request) {
        cell.override_limits.clear();
        cell.override_ratios.clear();
        cell.override_request = 0;
      }
      return;
    }
    const auto found = waiting.find(outcome.request_id);
    if (found == waiting.end()) {
      return;
    }
    pending_request& pending = found->second;
    switch (outcome.result) {
      case slot_actuation_result::applied:
      case slot_actuation_result::applied_partially: {
        const auto limits = pending.limits.find(cell.info.cell_index);
        if (limits != pending.limits.end()) {
          if (pending.validity == 0) {
            merge(cell.applied, limits->second);
            merge_ratios(cell.applied_ratios, pending.ratios);
            cell.override_limits.clear();
            cell.override_ratios.clear();
            cell.override_request = 0;
            // The scheduler has the limits: the stored configuration follows.
            std::lock_guard<std::mutex> store_lock(store_mutex);
            if (store != nullptr) {
              store->commit(cell.info.cell_index, limits->second);
              nof_commits.fetch_add(1, std::memory_order_relaxed);
            }
          } else {
            cell.override_limits  = limits->second;
            cell.override_ratios  = pending.ratios;
            cell.override_request = outcome.request_id;
          }
        }
        cell.last_slot       = outcome.slot;
        cell.last_slot_count = outcome.slot_count;
        // The last request applied to a member holds it, whichever origin sent it. The outcome of the first cell of
        // the request names the origins that it overrode.
        record_writers(cell,
                       pending,
                       outcome.slot,
                       pending.outcome.cell == cell.info.cell_index ? &pending.outcome.overrides : nullptr);
        if (not pending.refused) {
          if (outcome.result == slot_actuation_result::applied_partially or not pending.applied) {
            pending.outcome.status = outcome.result == slot_actuation_result::applied_partially
                                         ? control_status::applied_partially
                                         : control_status::applied;
          }
          if (outcome.result == slot_actuation_result::applied_partially) {
            pending.outcome.detail = "the cell has no slice for some members of the request";
          }
        }
        pending.applied = true;
        break;
      }
      case slot_actuation_result::target_slot_missed:
        if (not pending.refused) {
          pending.refused        = true;
          pending.outcome.cell   = cell.info.cell_index;
          pending.outcome.status = control_status::target_slot_missed;
          pending.outcome.detail = "the target slot had passed when the scheduler saw the control";
        }
        break;
      default:
        if (not pending.refused) {
          pending.refused        = true;
          pending.outcome.cell   = cell.info.cell_index;
          pending.outcome.status = control_status::resources_unavailable;
          pending.outcome.detail = "the scheduler discarded the control: too many wait, or the cell stopped";
        }
        break;
    }
    // The slot of the outcome is that of the first cell of the request, or of the cell that refused it.
    if (pending.outcome.cell == cell.info.cell_index) {
      pending.outcome.slot       = outcome.slot;
      pending.outcome.slot_count = outcome.slot_count;
      pending.outcome.utc_ns     = utc_of(cell, outcome.monotonic_ns);
    }
    if (--pending.outstanding == 0) {
      done.emplace_back(std::move(pending.completion), pending.outcome);
      waiting.erase(found);
    }
  }

  void count(control_status status) noexcept
  {
    if (is_applied(status)) {
      nof_executed.fetch_add(1, std::memory_order_relaxed);
    } else if (status == control_status::target_slot_missed) {
      nof_missed.fetch_add(1, std::memory_order_relaxed);
    } else {
      nof_refused.fetch_add(1, std::memory_order_relaxed);
    }
  }

  const slice_policy_config      config;
  std::vector<slice_policy_cell> infos;
  bool                           has_clients = true;

  mutable std::mutex                  mutex;
  std::vector<cell_state>             cell_states;
  std::map<uint64_t, pending_request> waiting;
  uint64_t                            next_request_id = 1;

  /// Guards the store during its calls, so that it is not reset under one.
  std::mutex          store_mutex;
  slice_policy_store* store = nullptr;

  /// Receivers of the changes. The mutex is held while they are called, so that one removed is not called after.
  std::mutex                                                     listener_mutex;
  std::vector<std::pair<uint64_t, slice_policy_change_listener>> listeners;
  uint64_t                                                       next_listener_id = 1;
  std::atomic<bool>                                              has_listeners{false};

  std::atomic<uint64_t> nof_executed{0};
  std::atomic<uint64_t> nof_refused{0};
  std::atomic<uint64_t> nof_missed{0};
  std::atomic<uint64_t> nof_commits{0};
};

} // namespace

std::shared_ptr<slice_policy_service> ocudu::ran_functions::create_slice_policy_service(slice_policy_config config,
                                                                                        std::string*        detail)
{
  const auto fail = [detail](const char* text) -> std::shared_ptr<slice_policy_service> {
    if (detail != nullptr) {
      *detail = text;
    }
    return nullptr;
  };
  if (config.slot_control == nullptr) {
    return fail("the slice policy core needs the slot control plane");
  }
  if (config.cells.empty()) {
    return fail("the slice policy core needs the cells that it controls");
  }
  for (const slice_policy_cell& cell : config.cells) {
    if (config.slot_control->cell(cell.cell_index) == nullptr or cell.nof_prbs == 0 or cell.nof_prbs > 275) {
      return fail("invalid cell of the slice policy core");
    }
  }
  auto service = std::make_shared<slice_policy_service_impl>(std::move(config));
  if (not service->valid()) {
    return fail("the slot mailbox of a cell has no client handle left");
  }
  return service;
}

std::string ocudu::ran_functions::describe_origin(const control_origin& origin)
{
  switch (origin.interface) {
    case control_interface::e2:
      return "E2 RIC " + std::to_string(origin.peer);
    case control_interface::e3:
      return "E3 dApp " + std::to_string(origin.peer);
    case control_interface::local:
    default:
      return "local";
  }
}

std::string ocudu::ran_functions::describe_overrides(const std::vector<slice_policy_override>& overrides)
{
  std::string text;
  for (const slice_policy_override& item : overrides) {
    text += text.empty() ? "overrides " : "; ";
    text += fmt::format("the limits of SST {}{} that {} set at {}.{}",
                        item.member.s_nssai.sst.value(),
                        item.member.s_nssai.sd.is_set() ? fmt::format(" SD {}", item.member.s_nssai.sd.value()) : "",
                        describe_origin(item.overridden),
                        item.slot.sfn,
                        item.slot.slot);
  }
  return text;
}
