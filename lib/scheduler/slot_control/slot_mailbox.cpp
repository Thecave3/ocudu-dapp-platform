// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "slot_cell_control_impl.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ran/du_types.h"
#include "ocudu/ran/resource_block.h"
#include <thread>

using namespace ocudu;

namespace {

/// Checks an actuation against the limits that do not depend on the state of the cell.
bool is_well_formed(const slot_actuation& actuation) noexcept
{
  const slot_target& target = actuation.target;
  switch (target.kind) {
    case slot_target::kind_t::next_slot:
      break;
    case slot_target::kind_t::absolute:
      if (target.sfn >= NOF_SFNS or (target.has_hyper_sfn and target.hyper_sfn >= NOF_HYPER_SFNS)) {
        return false;
      }
      break;
    case slot_target::kind_t::relative:
      if (target.relative_slots == 0 or target.relative_slots > slot_target::max_relative_slots) {
        return false;
      }
      break;
    default:
      return false;
  }

  switch (actuation.kind) {
    case slot_actuation_kind::slice_allocation: {
      const slice_allocation_actuation& alloc = actuation.slice_allocation;
      if (alloc.nof_slices == 0 or alloc.nof_slices > MAX_SLICE_ALLOCATION_ENTRIES) {
        return false;
      }
      for (unsigned i = 0; i != alloc.nof_slices; ++i) {
        const slice_allocation_entry& entry = alloc.slices[i];
        if (entry.ded_rbs > entry.min_rbs or entry.min_rbs > entry.max_rbs or entry.max_rbs > MAX_NOF_PRBS or
            entry.sd > slice_allocation_entry::no_sd) {
          return false;
        }
      }
      return true;
    }
    case slot_actuation_kind::quiet_window: {
      const quiet_window_actuation& window = actuation.quiet_window;
      if (window.nof_ranges > MAX_QUIET_WINDOW_RANGES or window.air_offset_slots > slot_target::max_relative_slots or
          (actuation.validity_slots != 0 and actuation.validity_slots <= window.air_offset_slots)) {
        return false;
      }
      for (unsigned i = 0; i != window.nof_ranges; ++i) {
        if (window.ranges[i].nof_prbs == 0 or window.ranges[i].first_prb + window.ranges[i].nof_prbs > MAX_NOF_PRBS) {
          return false;
        }
      }
      return true;
    }
    case slot_actuation_kind::sensing_schedule: {
      const sensing_schedule_actuation& schedule = actuation.sensing_schedule;
      if (schedule.air_offset_slots > slot_target::max_relative_slots or
          (actuation.validity_slots != 0 and actuation.validity_slots <= schedule.air_offset_slots)) {
        return false;
      }
      return schedule.period_slots == 0 or (schedule.period_slots <= 10240 and schedule.duration_slots != 0 and
                                            schedule.slot_offset < schedule.period_slots and
                                            schedule.duration_slots <= schedule.period_slots - schedule.slot_offset);
    }
    case slot_actuation_kind::lc_delegation: {
      const lc_delegation_actuation& delegation = actuation.lc_delegation;
      if (delegation.nof_ues > MAX_LC_DELEGATION_UES or (delegation.nof_ues == 0 and delegation.release_others == 0)) {
        return false;
      }
      for (unsigned i = 0; i != delegation.nof_ues; ++i) {
        // An SRB, and thus LCID 0, is never delegated.
        const lc_delegation_entry& entry = delegation.ues[i];
        if (entry.ue_index >= MAX_NOF_DU_UES or (entry.dl_lcids_to_add | entry.dl_lcids_to_release) == 0 or
            ((entry.dl_lcids_to_add | entry.dl_lcids_to_release) & ~lc_delegation_entry::delegable_lcids) != 0 or
            (entry.dl_lcids_to_add & entry.dl_lcids_to_release) != 0) {
          return false;
        }
      }
      return true;
    }
    case slot_actuation_kind::dl_grant_set: {
      const dl_grant_set_actuation& set = actuation.dl_grant_set;
      // The grants of a slot are kept by its count: the target states the slot without a doubt, and no validity.
      if (set.nof_grants == 0 or set.nof_grants > MAX_SLOT_DL_GRANTS or actuation.validity_slots != 0 or
          (target.kind == slot_target::kind_t::absolute and not target.has_hyper_sfn) or
          (target.kind == slot_target::kind_t::relative and target.relative_slots >= SLOT_DL_GRANT_HORIZON)) {
        return false;
      }
      for (unsigned i = 0; i != set.nof_grants; ++i) {
        const slot_dl_grant& grant = set.grants[i];
        if (grant.ue_index >= MAX_NOF_DU_UES or grant.dci_format > slot_dl_grant::format_1_1 or grant.mcs > 31 or
            grant.rv > 3 or grant.time_resource > 15 or grant.nof_freq_resource_bits > 32 or grant.nof_lcs == 0 or
            grant.nof_lcs > MAX_SLOT_DL_GRANT_LCS) {
          return false;
        }
        for (unsigned lc = 0; lc != grant.nof_lcs; ++lc) {
          // Only data radio bearers are delegated.
          if (((lc_delegation_entry::delegable_lcids >> grant.lcs[lc].lcid) & 1U) == 0 or grant.lcs[lc].lcid > 32) {
            return false;
          }
        }
      }
      return true;
    }
    default:
      return false;
  }
}

bool is_sensing_kind(slot_actuation_kind kind) noexcept
{
  return kind == slot_actuation_kind::quiet_window or kind == slot_actuation_kind::sensing_schedule;
}

} // namespace

/// Sink handed to the slot actor. It queues straight into the pending list of the scheduler thread.
class slot_cell_control_impl::actor_sink final : public slot_actuation_sink
{
public:
  actor_sink(slot_cell_control_impl& parent_, uint64_t now_count_, uint64_t monotonic_ns_) :
    parent(parent_), now_count(now_count_), monotonic_ns(monotonic_ns_)
  {
  }

  bool push(const slot_actuation& actuation) noexcept override
  {
    if (not is_well_formed(actuation)) {
      return false;
    }
    queued_actuation entry;
    entry.actuation = actuation;
    entry.client    = parent.actor_client.load(std::memory_order_relaxed);
    int64_t lead    = 0;
    if (not resolve_target(actuation.target, parent.current_slot(), now_count, lead)) {
      return false;
    }
    entry.target_count = now_count + static_cast<uint64_t>(lead > 0 ? lead : 0);
    if (lead < 0) {
      parent.report(entry.client,
                    actuation.request_id,
                    actuation.kind,
                    slot_actuation_result::target_slot_missed,
                    now_count,
                    now_count,
                    monotonic_ns);
      return false;
    }
    return parent.insert_pending(entry, now_count, monotonic_ns);
  }

private:
  slot_cell_control_impl& parent;
  uint64_t                now_count;
  uint64_t                monotonic_ns;
};

bool slot_cell_control_impl::resolve_target(const slot_target&  target,
                                            slot_point_extended now,
                                            uint64_t            now_count,
                                            int64_t&            lead) noexcept
{
  switch (target.kind) {
    case slot_target::kind_t::next_slot:
      lead = 0;
      return true;
    case slot_target::kind_t::relative:
      lead = target.relative_slots;
      return true;
    case slot_target::kind_t::absolute: {
      const slot_point now_sfn = now.without_hyper_sfn();
      if (target.slot >= now_sfn.nof_slots_per_frame()) {
        return false;
      }
      const slot_point at{now_sfn.numerology(), target.sfn, target.slot};
      if (target.has_hyper_sfn) {
        lead = slot_point_extended{at, target.hyper_sfn} - now;
      } else {
        // The next occurrence of the SFN and slot, at most half a hyper frame ahead.
        lead = at - now_sfn;
      }
      return true;
    }
    default:
      return false;
  }
}

unsigned slot_cell_control_impl::minimum_lead_slots() const noexcept
{
  return min_lead_slots.load(std::memory_order_relaxed);
}

void slot_cell_control_impl::set_minimum_lead_slots(unsigned nof_slots) noexcept
{
  min_lead_slots.store(std::min<unsigned>(std::max(nof_slots, 1U), slot_target::max_relative_slots),
                       std::memory_order_relaxed);
}

slot_mailbox_client_id slot_cell_control_impl::open_mailbox_client() noexcept
{
  uint32_t count = nof_clients.load(std::memory_order_relaxed);
  while (count < max_clients) {
    if (nof_clients.compare_exchange_weak(count, count + 1, std::memory_order_relaxed)) {
      return static_cast<slot_mailbox_client_id>(count);
    }
  }
  return no_slot_mailbox_client;
}

slot_submit_result slot_cell_control_impl::submit(slot_mailbox_client_id client,
                                                  const slot_actuation&  actuation) noexcept
{
  slot_submit_result result;
  if (not is_well_formed(actuation) or
      (client != no_slot_mailbox_client and client >= nof_clients.load(std::memory_order_relaxed))) {
    result.status = slot_submit_status::invalid;
    return result;
  }

  if (actuation.kind == slot_actuation_kind::dl_grant_set and dl_grants.load(std::memory_order_acquire) == nullptr) {
    // The first grant set of the cell: its submitter, which is no radio thread, allocates the table of the grants.
    std::lock_guard<std::mutex> lock(dl_grants_mutex);
    if (dl_grants_storage == nullptr) {
      try {
        dl_grants_storage = std::make_unique<grant_table>();
      } catch (...) {
        result.status = slot_submit_status::mailbox_full;
        return result;
      }
      dl_grants.store(dl_grants_storage.get(), std::memory_order_release);
    }
  }

  queued_actuation entry;
  entry.actuation = actuation;
  entry.client    = client;

  slot_clock_reading now;
  const bool         has_clock = read_clock_without_realtime(now);
  if (has_clock) {
    result.slot_seen       = now.slot;
    result.slot_seen_count = now.slot_count;
  }
  if (actuation.target.kind != slot_target::kind_t::next_slot) {
    if (not has_clock) {
      result.status = slot_submit_status::no_slot_clock;
      return result;
    }
    int64_t lead = 0;
    if (not resolve_target(actuation.target, to_slot_point_extended(now.slot), now.slot_count, lead)) {
      result.status = slot_submit_status::invalid;
      return result;
    }
    if (lead < static_cast<int64_t>(min_lead_slots.load(std::memory_order_relaxed))) {
      result.status = slot_submit_status::target_slot_missed;
      return result;
    }
    if (actuation.kind == slot_actuation_kind::dl_grant_set and lead >= static_cast<int64_t>(SLOT_DL_GRANT_HORIZON)) {
      result.status = slot_submit_status::invalid;
      return result;
    }
    entry.target_count       = now.slot_count + static_cast<uint64_t>(lead);
    result.target_slot_count = entry.target_count;
  }

  if (not submitted.try_push(entry)) {
    result.status = slot_submit_status::mailbox_full;
    return result;
  }
  attention.fetch_or(attention_submitted, std::memory_order_release);
  result.status = slot_submit_status::queued;
  return result;
}

size_t slot_cell_control_impl::poll_outcomes(slot_mailbox_client_id       client,
                                             span<slot_actuation_outcome> outcomes) noexcept
{
  if (client >= nof_clients.load(std::memory_order_relaxed)) {
    return 0;
  }
  size_t count = 0;
  while (count != outcomes.size() and clients[client].outcomes.try_pop(outcomes[count])) {
    ++count;
  }
  return count;
}

uint64_t slot_cell_control_impl::nof_lost_outcomes(slot_mailbox_client_id client) const noexcept
{
  return client < max_clients ? clients[client].nof_lost.load(std::memory_order_relaxed) : 0;
}

bool slot_cell_control_impl::set_actor(slot_actor& new_actor, const slot_actor_config& config) noexcept
{
  std::lock_guard<std::mutex> lock(actor_mutex);
  if (actor.load() != nullptr) {
    return false;
  }
  actor_budget_ns.store(config.budget.count(), std::memory_order_relaxed);
  actor_max_overruns.store(std::max(config.max_consecutive_overruns, 1U), std::memory_order_relaxed);
  actor_client.store(config.client, std::memory_order_relaxed);
  actor_calls.store(0, std::memory_order_relaxed);
  actor_overruns.store(0, std::memory_order_relaxed);
  actor_max_call_ns.store(0, std::memory_order_relaxed);
  actor_tripped.store(false, std::memory_order_relaxed);
  if (config.needs_snapshot) {
    subscribe_snapshot();
  }
  actor_needs_snapshot.store(config.needs_snapshot, std::memory_order_relaxed);
  actor.store(&new_actor);
  attention.fetch_or(attention_actor, std::memory_order_release);
  return true;
}

void slot_cell_control_impl::clear_actor() noexcept
{
  std::lock_guard<std::mutex> lock(actor_mutex);
  if (actor.exchange(nullptr) == nullptr) {
    return;
  }
  attention.fetch_and(~attention_actor, std::memory_order_release);
  // The scheduler raises the flag before it loads the actor, thus a clear flag means that it will not call it.
  while (actor_running.load()) {
    std::this_thread::yield();
  }
  if (actor_needs_snapshot.exchange(false, std::memory_order_relaxed)) {
    unsubscribe_snapshot();
  }
}

slot_actor_stats slot_cell_control_impl::actor_stats() const noexcept
{
  slot_actor_stats stats;
  stats.nof_calls    = actor_calls.load(std::memory_order_relaxed);
  stats.nof_overruns = actor_overruns.load(std::memory_order_relaxed);
  stats.max_call_ns  = actor_max_call_ns.load(std::memory_order_relaxed);
  stats.tripped      = actor_tripped.load(std::memory_order_relaxed);
  return stats;
}

void slot_cell_control_impl::run_actor(uint64_t monotonic_ns) noexcept
{
  actor_running.store(true);
  slot_actor* current = actor.load();
  if (current != nullptr and not actor_tripped.load(std::memory_order_relaxed)) {
    const uint64_t     now_count = current_slot_count();
    slot_clock_reading now;
    now.slot         = to_slot_time(current_slot());
    now.slot_count   = now_count;
    now.monotonic_ns = monotonic_ns;
    actor_sink sink(*this, now_count, monotonic_ns);

    const auto start = std::chrono::steady_clock::now();
    current->on_slot(now, actor_needs_snapshot.load(std::memory_order_relaxed) ? last_snapshot() : nullptr, sink);
    const int64_t elapsed_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();

    actor_calls.fetch_add(1, std::memory_order_relaxed);
    if (static_cast<uint64_t>(elapsed_ns) > actor_max_call_ns.load(std::memory_order_relaxed)) {
      actor_max_call_ns.store(static_cast<uint64_t>(elapsed_ns), std::memory_order_relaxed);
    }
    if (elapsed_ns > actor_budget_ns.load(std::memory_order_relaxed)) {
      actor_overruns.fetch_add(1, std::memory_order_relaxed);
      if (++actor_consecutive_overruns >= actor_max_overruns.load(std::memory_order_relaxed)) {
        // Circuit breaker: an actor that keeps exceeding its budget no longer runs on the scheduler thread.
        actor_tripped.store(true, std::memory_order_relaxed);
        attention.fetch_and(~attention_actor, std::memory_order_release);
        actor_consecutive_overruns = 0;
      }
    } else {
      actor_consecutive_overruns = 0;
    }
  }
  actor_running.store(false);
}

bool slot_cell_control_impl::insert_pending(const queued_actuation& entry,
                                            uint64_t                now_count,
                                            uint64_t                monotonic_ns) noexcept
{
  if (pending_free == 0) {
    report(entry.client,
           entry.actuation.request_id,
           entry.actuation.kind,
           slot_actuation_result::discarded,
           entry.target_count,
           now_count,
           monotonic_ns);
    return false;
  }
  const unsigned index = static_cast<unsigned>(__builtin_ctzll(pending_free));
  pending_free &= ~(uint64_t{1} << index);
  pending[index] = entry;

  // Keep the list ordered by target slot, and by arrival among equal targets.
  unsigned position = nof_pending;
  while (position != 0 and pending[pending_order[position - 1]].target_count > entry.target_count) {
    pending_order[position] = pending_order[position - 1];
    --position;
  }
  pending_order[position] = static_cast<uint8_t>(index);
  ++nof_pending;
  return true;
}

void slot_cell_control_impl::apply(const queued_actuation& entry,
                                   uint64_t                now_count,
                                   uint64_t                monotonic_ns,
                                   slot_actuation_handler& handler) noexcept
{
  const slot_actuation& actuation = entry.actuation;
  if (actuation.kind == slot_actuation_kind::lc_delegation) {
    // The validity of a delegation belongs to the channels that it adds, and the scheduler keeps it with them: the
    // state of the cell is not restored as a whole, which would undo the delegations of other UEs.
    report(entry.client,
           actuation.request_id,
           actuation.kind,
           handler.apply(actuation),
           entry.target_count,
           now_count,
           monotonic_ns);
    return;
  }
  revert_state& revert = reverts[static_cast<unsigned>(actuation.kind)];

  // The actuation in force will not be reverted on its own: this one replaces it. Its client learns it once the
  // replacement is applied, so that a poll in between does not take the state that it replaced as the one in force.
  const bool                   supersedes         = revert.active;
  const slot_mailbox_client_id superseded_client  = revert.client;
  const uint64_t               superseded_request = revert.request_id;
  const uint64_t               superseded_target  = revert.target_count;
  if (actuation.validity_slots != 0) {
    if (not revert.active) {
      // The state to restore is the one that precedes the first timed actuation.
      if (actuation.kind == slot_actuation_kind::quiet_window) {
        quiet_baseline = sensing.quiet[0];
      } else if (actuation.kind == slot_actuation_kind::sensing_schedule) {
        schedule_baseline = sensing.schedule[0];
      } else {
        handler.capture(actuation.kind, revert.baseline);
      }
      revert.baseline.kind = actuation.kind;
      revert.active        = true;
    }
    revert.due_count    = now_count + actuation.validity_slots;
    revert.request_id   = actuation.request_id;
    revert.target_count = entry.target_count;
    revert.client       = entry.client;
  } else {
    if (revert.active and actuation.kind == slot_actuation_kind::slice_allocation) {
      // A slice allocation without a validity ends the timed one in force: the limits that the timed one replaced
      // return first, so that the slices that this actuation does not name are back at their configured limits.
      handler.apply(revert.baseline);
    }
    revert.active = false;
  }

  slot_actuation_result result = slot_actuation_result::applied;
  if (is_sensing_kind(actuation.kind)) {
    apply_sensing(actuation, now_count);
  } else {
    result = handler.apply(actuation);
  }
  if (supersedes) {
    report(superseded_client,
           superseded_request,
           actuation.kind,
           slot_actuation_result::superseded,
           superseded_target,
           now_count,
           monotonic_ns);
  }
  report(entry.client, actuation.request_id, actuation.kind, result, entry.target_count, now_count, monotonic_ns);
}

/// Keeps an entry that leaves the pair of a sensing state, when its range of slots is not empty.
template <typename Entry>
static void remember_sensing(Entry* past, uint32_t& nof_past, const Entry& entry) noexcept
{
  if (entry.end_slot_count > entry.first_slot_count) {
    past[nof_past++ % SLOT_SENSING_HISTORY] = entry;
  }
}

void slot_cell_control_impl::apply_sensing(const slot_actuation& actuation, uint64_t now_count) noexcept
{
  const bool     timed     = actuation.validity_slots != 0;
  const uint64_t end_count = timed ? now_count + actuation.validity_slots : slot_sensing_no_end;
  if (actuation.kind == slot_actuation_kind::quiet_window) {
    const quiet_window_actuation& source = actuation.quiet_window;
    change_sensing([&](slot_sensing_state& state) {
      // The window that this one replaces holds for the transmission slots before this one begins.
      remember_sensing(state.quiet_past, state.nof_quiet_past, state.quiet[1]);
      state.quiet[1]                = state.quiet[0];
      slot_quiet_window& window     = state.quiet[0];
      window.first_slot_count       = now_count + source.air_offset_slots;
      window.end_slot_count         = end_count;
      window.nof_ranges             = source.nof_ranges;
      window.owner                  = source.owner;
      window.applied                = state.generation + 1;
      state.quiet[1].end_slot_count = std::min(state.quiet[1].end_slot_count, window.first_slot_count);
      for (unsigned i = 0; i != source.nof_ranges; ++i) {
        window.ranges[i] = source.ranges[i];
      }
      // The window that is restored at the end of this one holds from that end on: the scheduler allocates the
      // first transmission slots after the end before it restores the window.
      state.quiet_resumed = {};
      if (timed) {
        state.quiet_resumed                  = quiet_baseline;
        state.quiet_resumed.first_slot_count = std::max(quiet_baseline.first_slot_count, end_count);
      }
    });
    return;
  }
  const sensing_schedule_actuation& source = actuation.sensing_schedule;
  change_sensing([&](slot_sensing_state& state) {
    remember_sensing(state.schedule_past, state.nof_schedule_past, state.schedule[1]);
    state.schedule[1]                = state.schedule[0];
    slot_sensing_schedule& schedule  = state.schedule[0];
    schedule.valid                   = true;
    schedule.first_slot_count        = now_count + source.air_offset_slots;
    schedule.end_slot_count          = end_count;
    schedule.schedule                = {source.period_slots, source.slot_offset, source.duration_slots};
    schedule.owner                   = source.owner;
    schedule.applied                 = state.generation + 1;
    state.schedule[1].end_slot_count = std::min(state.schedule[1].end_slot_count, schedule.first_slot_count);
    state.schedule_resumed           = {};
    if (timed) {
      state.schedule_resumed                  = schedule_baseline;
      state.schedule_resumed.first_slot_count = std::max(schedule_baseline.first_slot_count, end_count);
    }
  });
}

bool slot_cell_control_impl::open_lc_control_records() noexcept
{
  if (lc_records.load(std::memory_order_acquire) != nullptr) {
    return true;
  }
  try {
    lc_records_storage = std::make_unique<lc_record_ring>();
  } catch (...) {
    return false;
  }
  lc_records.store(lc_records_storage.get(), std::memory_order_release);
  return true;
}

size_t slot_cell_control_impl::poll_lc_control_records(span<slot_lc_control_record> records) noexcept
{
  lc_record_ring* ring = lc_records.load(std::memory_order_acquire);
  if (ring == nullptr) {
    return 0;
  }
  size_t count = 0;
  while (count != records.size() and ring->try_pop(records[count])) {
    ++count;
  }
  return count;
}

void slot_cell_control_impl::push_lc_control_record(slot_lc_control_record& record) noexcept
{
  lc_record_ring* ring = lc_records.load(std::memory_order_acquire);
  if (ring == nullptr) {
    return;
  }
  const uint32_t seq  = clock_seq.load(std::memory_order_relaxed);
  record.slot         = to_slot_time(current_slot());
  record.slot_count   = current_slot_count();
  record.monotonic_ns = clock[seq & 1U].monotonic_ns.load(std::memory_order_relaxed);
  if (not ring->try_push(record)) {
    lc_records_lost.fetch_add(1, std::memory_order_relaxed);
  }
}

bool slot_cell_control_impl::mark_quiet_prbs(slot_point                         transmission_slot,
                                             const dapp::sensing_slot_schedule& configured,
                                             bool                               merge,
                                             span<uint8_t>                      quiet_prbs) const noexcept
{
  if (OCUDU_LIKELY(sensing_in_use.load(std::memory_order_relaxed) == 0)) {
    if (configured.contains(transmission_slot)) {
      std::fill(quiet_prbs.begin(), quiet_prbs.end(), uint8_t{1});
      return true;
    }
    return false;
  }
  return mark_quiet_prbs_in_use(transmission_slot, configured, merge, quiet_prbs);
}

bool slot_cell_control_impl::mark_quiet_prbs_in_use(slot_point                         transmission_slot,
                                                    const dapp::sensing_slot_schedule& configured,
                                                    bool                               merge,
                                                    span<uint8_t>                      quiet_prbs) const noexcept
{
  // Count of the transmission slot: the scheduler allocates it while it decides the slot of the clock.
  const uint64_t now_count = current_slot_count();
  const int      ahead     = transmission_slot - current_slot().without_hyper_sfn();
  const uint64_t tx_count  = now_count + static_cast<uint64_t>(ahead > 0 ? ahead : 0);
  if (now_count >= sensing_busy_until) {
    // Nothing that an actuation set holds from this slot on: the next slots take the short path again.
    sensing_in_use.store(0, std::memory_order_relaxed);
  }

  const dapp::sensing_slot_schedule* schedule = &configured;
  if (const slot_sensing_schedule* set = sensing.schedule_at(tx_count)) {
    schedule = &set->schedule;
  }
  if (schedule->contains(transmission_slot)) {
    std::fill(quiet_prbs.begin(), quiet_prbs.end(), uint8_t{1});
    return true;
  }
  const slot_quiet_window* window = sensing.quiet_at(tx_count);
  if (window == nullptr) {
    return false;
  }
  if (not merge) {
    std::fill(quiet_prbs.begin(), quiet_prbs.end(), uint8_t{0});
  }
  bool marked = false;
  for (unsigned i = 0; i != window->nof_ranges; ++i) {
    const size_t first = window->ranges[i].first_prb;
    const size_t end   = std::min<size_t>(first + window->ranges[i].nof_prbs, quiet_prbs.size());
    for (size_t prb = first; prb < end; ++prb) {
      quiet_prbs[prb] = 1;
      marked          = true;
    }
  }
  return marked;
}

void slot_cell_control_impl::run_mailbox(uint64_t monotonic_ns, slot_actuation_handler& handler) noexcept
{
  const uint64_t now_count = current_slot_count();
  const uint32_t reasons   = attention.load(std::memory_order_relaxed);

  if ((reasons & attention_actor) != 0) {
    run_actor(monotonic_ns);
  }

  if ((reasons & attention_submitted) != 0) {
    // Clear the flag before the queue is read: a submitter that pushes later raises it again.
    attention.fetch_and(~attention_submitted, std::memory_order_acquire);
    queued_actuation entry;
    // One slot takes at most one queue of actuations, whatever the submitters push meanwhile.
    for (size_t i = 0; i != submit_ring_size and submitted.try_pop(entry); ++i) {
      if (entry.actuation.target.kind == slot_target::kind_t::next_slot) {
        entry.target_count = now_count;
      }
      if (entry.target_count < now_count) {
        report(entry.client,
               entry.actuation.request_id,
               entry.actuation.kind,
               slot_actuation_result::target_slot_missed,
               entry.target_count,
               now_count,
               monotonic_ns);
        continue;
      }
      if (entry.actuation.kind == slot_actuation_kind::dl_grant_set) {
        store_dl_grants(entry, now_count, monotonic_ns);
        continue;
      }
      insert_pending(entry, now_count, monotonic_ns);
    }
  }

  if (nof_grant_slots != 0) {
    run_dl_grants(now_count, monotonic_ns, handler);
  }

  // Restore what the expired timed actuations replaced, before the actuations of this slot apply.
  bool revert_active = false;
  for (revert_state& revert : reverts) {
    if (not revert.active) {
      continue;
    }
    if (now_count >= revert.due_count) {
      if (revert.baseline.kind == slot_actuation_kind::quiet_window) {
        // The window that ended stays on record as the one that the restored window replaces.
        change_sensing([this](slot_sensing_state& state) {
          remember_sensing(state.quiet_past, state.nof_quiet_past, state.quiet[1]);
          state.quiet[1]      = state.quiet[0];
          state.quiet[0]      = quiet_baseline;
          state.quiet_resumed = {};
        });
      } else if (revert.baseline.kind == slot_actuation_kind::sensing_schedule) {
        change_sensing([this](slot_sensing_state& state) {
          remember_sensing(state.schedule_past, state.nof_schedule_past, state.schedule[1]);
          state.schedule[1]      = state.schedule[0];
          state.schedule[0]      = schedule_baseline;
          state.schedule_resumed = {};
        });
      } else {
        handler.apply(revert.baseline);
      }
      revert.active = false;
      report(revert.client,
             revert.request_id,
             revert.baseline.kind,
             slot_actuation_result::reverted,
             revert.target_count,
             now_count,
             monotonic_ns);
    } else {
      revert_active = true;
    }
  }

  // Apply the actuations whose target is this slot. A target that fell in a skipped slot is missed.
  unsigned nof_done = 0;
  while (nof_done != nof_pending and pending[pending_order[nof_done]].target_count <= now_count) {
    const unsigned          index = pending_order[nof_done];
    const queued_actuation& entry = pending[index];
    if (entry.target_count == now_count) {
      apply(entry, now_count, monotonic_ns, handler);
      revert_active = revert_active or reverts[static_cast<unsigned>(entry.actuation.kind)].active;
    } else {
      report(entry.client,
             entry.actuation.request_id,
             entry.actuation.kind,
             slot_actuation_result::target_slot_missed,
             entry.target_count,
             now_count,
             monotonic_ns);
    }
    pending_free |= uint64_t{1} << index;
    ++nof_done;
  }
  if (nof_done != 0) {
    for (unsigned i = nof_done; i != nof_pending; ++i) {
      pending_order[i - nof_done] = pending_order[i];
    }
    nof_pending -= nof_done;
  }

  // Keep the scheduler coming back while something waits for a later slot.
  const bool waiting = nof_pending != 0 or revert_active or nof_grant_slots != 0;
  if (waiting != ((reasons & attention_waiting) != 0)) {
    if (waiting) {
      attention.fetch_or(attention_waiting, std::memory_order_relaxed);
    } else {
      attention.fetch_and(~attention_waiting, std::memory_order_relaxed);
    }
  }
}

void slot_cell_control_impl::store_dl_grants(const queued_actuation& entry,
                                             uint64_t                now_count,
                                             uint64_t                monotonic_ns) noexcept
{
  const dl_grant_set_actuation& set    = entry.actuation.dl_grant_set;
  grant_table*                  table  = dl_grants.load(std::memory_order_relaxed);
  const auto                    refuse = [&](slot_actuation_result result) {
    report(entry.client,
           entry.actuation.request_id,
           entry.actuation.kind,
           result,
           entry.target_count,
           now_count,
           monotonic_ns);
  };
  if (table == nullptr or entry.target_count - now_count >= SLOT_DL_GRANT_HORIZON) {
    refuse(slot_actuation_result::discarded);
    return;
  }
  if (nof_grant_slots == 0) {
    // No earlier slot holds grants.
    grant_checked_count = now_count == 0 ? 0 : now_count - 1;
  }
  grant_slot& slot = (*table)[entry.target_count % SLOT_DL_GRANT_HORIZON];
  if (slot.slot_count != entry.target_count) {
    slot.slot_count       = entry.target_count;
    slot.nof_sets         = 0;
    slot.batch.nof_grants = 0;
    ++nof_grant_slots;
  }
  // A set joins the grants of its slot in full or not at all.
  if (slot.batch.nof_grants + set.nof_grants > MAX_SLOT_DL_GRANTS) {
    refuse(slot_actuation_result::discarded);
    return;
  }
  slot.sets[slot.nof_sets++] = {entry.actuation.request_id, entry.client};
  for (unsigned i = 0; i != set.nof_grants; ++i) {
    slot_dl_grant_batch::entry& out = slot.batch.grants[slot.batch.nof_grants++];
    out.grant                       = set.grants[i];
    out.request_id                  = entry.actuation.request_id;
    out.retx_grace_slots            = set.retx_grace_slots;
  }
}

void slot_cell_control_impl::finish_grant_slot(grant_slot&           slot,
                                               slot_actuation_result result,
                                               uint64_t              now_count,
                                               uint64_t              monotonic_ns) noexcept
{
  for (unsigned i = 0; i != slot.nof_sets; ++i) {
    report(slot.sets[i].client,
           slot.sets[i].request_id,
           slot_actuation_kind::dl_grant_set,
           result,
           slot.slot_count,
           now_count,
           monotonic_ns);
  }
  slot.slot_count = grant_slot::no_slot;
  slot.nof_sets   = 0;
  --nof_grant_slots;
}

void slot_cell_control_impl::run_dl_grants(uint64_t                now_count,
                                           uint64_t                monotonic_ns,
                                           slot_actuation_handler& handler) noexcept
{
  grant_table& table = *dl_grants.load(std::memory_order_relaxed);
  // The grants of a slot that the scheduler skipped are late. At most the slots of the horizon hold any.
  uint64_t count = grant_checked_count + 1;
  if (now_count - count > SLOT_DL_GRANT_HORIZON) {
    count = now_count - SLOT_DL_GRANT_HORIZON;
  }
  for (; count < now_count; ++count) {
    grant_slot& skipped = table[count % SLOT_DL_GRANT_HORIZON];
    if (skipped.slot_count == count) {
      finish_grant_slot(skipped, slot_actuation_result::target_slot_missed, now_count, monotonic_ns);
    }
  }
  grant_checked_count = now_count;

  grant_slot& slot = table[now_count % SLOT_DL_GRANT_HORIZON];
  if (slot.slot_count != now_count) {
    return;
  }
  // The scheduler takes the grants up in the decision of this slot. The batch stays in the table meanwhile: no set of
  // a later slot uses this entry before the horizon has passed.
  handler.apply_dl_grants(slot.batch);
  finish_grant_slot(slot, slot_actuation_result::applied, now_count, monotonic_ns);
}

void slot_cell_control_impl::on_cell_stop() noexcept
{
  if (clock_seq.load(std::memory_order_relaxed) == 0) {
    return;
  }
  const uint64_t now_count = current_slot_count();
  const uint64_t monotonic_ns =
      clock[clock_seq.load(std::memory_order_relaxed) & 1U].monotonic_ns.load(std::memory_order_relaxed);

  attention.fetch_and(~attention_submitted, std::memory_order_acquire);
  queued_actuation entry;
  for (size_t i = 0; i != submit_ring_size and submitted.try_pop(entry); ++i) {
    report(entry.client,
           entry.actuation.request_id,
           entry.actuation.kind,
           slot_actuation_result::discarded,
           entry.target_count,
           now_count,
           monotonic_ns);
  }
  for (unsigned i = 0; i != nof_pending; ++i) {
    const queued_actuation& waiting = pending[pending_order[i]];
    report(waiting.client,
           waiting.actuation.request_id,
           waiting.actuation.kind,
           slot_actuation_result::discarded,
           waiting.target_count,
           now_count,
           monotonic_ns);
  }
  nof_pending  = 0;
  pending_free = ~uint64_t{0};
  if (nof_grant_slots != 0) {
    for (grant_slot& slot : *dl_grants.load(std::memory_order_relaxed)) {
      if (slot.slot_count != grant_slot::no_slot) {
        finish_grant_slot(slot, slot_actuation_result::discarded, now_count, monotonic_ns);
      }
    }
  }

  // A pending restoration stays armed: it runs at the first slot after the cell restarts.
  bool revert_active = false;
  for (const revert_state& revert : reverts) {
    revert_active = revert_active or revert.active;
  }
  if (not revert_active) {
    attention.fetch_and(~attention_waiting, std::memory_order_relaxed);
  }
}

void slot_cell_control_impl::report_refused(slot_mailbox_client_id    client,
                                            const slot_actuation&     actuation,
                                            const slot_submit_result& result) noexcept
{
  if (clock_seq.load(std::memory_order_relaxed) == 0) {
    // No slot to report against. The client learns nothing before the cell runs.
    return;
  }
  const uint64_t monotonic_ns =
      clock[clock_seq.load(std::memory_order_relaxed) & 1U].monotonic_ns.load(std::memory_order_relaxed);
  report(client,
         actuation.request_id,
         actuation.kind,
         result.status == slot_submit_status::target_slot_missed ? slot_actuation_result::target_slot_missed
                                                                 : slot_actuation_result::discarded,
         result.target_slot_count,
         current_slot_count(),
         monotonic_ns);
}

void slot_cell_control_impl::report(slot_mailbox_client_id client,
                                    uint64_t               request_id,
                                    slot_actuation_kind    kind,
                                    slot_actuation_result  result,
                                    uint64_t               target_count,
                                    uint64_t               now_count,
                                    uint64_t               monotonic_ns) noexcept
{
  slot_actuation_outcome outcome;
  outcome.request_id        = request_id;
  outcome.result            = result;
  outcome.kind              = kind;
  outcome.slot              = to_slot_time(current_slot());
  outcome.slot_count        = now_count;
  outcome.target_slot_count = target_count;
  outcome.monotonic_ns      = monotonic_ns;

  if (client < max_clients and not clients[client].outcomes.try_push(outcome)) {
    clients[client].nof_lost.fetch_add(1, std::memory_order_relaxed);
  }
  OCUDU_SEAM(slot_control_applied, emit_outcome_record(outcome, client));
}

void slot_cell_control_impl::emit_outcome_record(const slot_actuation_outcome& outcome,
                                                 slot_mailbox_client_id        client) const noexcept
{
  seams::slot_control_applied_record record{};
  record.request_id        = outcome.request_id;
  record.slot_count        = outcome.slot_count;
  record.target_slot_count = outcome.target_slot_count;
  record.monotonic_ns      = outcome.monotonic_ns;
  record.result            = static_cast<uint8_t>(outcome.result);
  record.kind              = static_cast<uint8_t>(outcome.kind);
  record.client            = client;
  record.hyper_sfn         = outcome.slot.hyper_sfn;

  seams::seam_point where;
  where.cell       = static_cast<uint16_t>(cell_idx);
  where.sfn        = outcome.slot.sfn;
  where.slot       = outcome.slot.slot;
  where.numerology = outcome.slot.numerology;
  seams::emit(record, where);
}
