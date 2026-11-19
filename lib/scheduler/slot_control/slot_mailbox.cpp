// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "slot_cell_control_impl.h"
#include "ocudu/instrumentation/seams/seam_records.h"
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
    default:
      return false;
  }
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
  revert_state&         revert    = reverts[static_cast<unsigned>(actuation.kind)];

  if (revert.active) {
    // The actuation in force will not be reverted on its own: this one replaces it.
    report(revert.client,
           revert.request_id,
           actuation.kind,
           slot_actuation_result::superseded,
           revert.target_count,
           now_count,
           monotonic_ns);
  }
  if (actuation.validity_slots != 0) {
    if (not revert.active) {
      // The state to restore is the one that precedes the first timed actuation.
      handler.capture(actuation.kind, revert.baseline);
      revert.active = true;
    }
    revert.due_count    = now_count + actuation.validity_slots;
    revert.request_id   = actuation.request_id;
    revert.target_count = entry.target_count;
    revert.client       = entry.client;
  } else {
    revert.active = false;
  }

  const slot_actuation_result result = handler.apply(actuation);
  report(entry.client, actuation.request_id, actuation.kind, result, entry.target_count, now_count, monotonic_ns);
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
      insert_pending(entry, now_count, monotonic_ns);
    }
  }

  // Restore what the expired timed actuations replaced, before the actuations of this slot apply.
  bool revert_active = false;
  for (revert_state& revert : reverts) {
    if (not revert.active) {
      continue;
    }
    if (now_count >= revert.due_count) {
      handler.apply(revert.baseline);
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
  const bool waiting = nof_pending != 0 or revert_active;
  if (waiting != ((reasons & attention_waiting) != 0)) {
    if (waiting) {
      attention.fetch_or(attention_waiting, std::memory_order_relaxed);
    } else {
      attention.fetch_and(~attention_waiting, std::memory_order_relaxed);
    }
  }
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
