// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_kpm_slot_aggregator.h"
#include "ocudu/ran/slot_point.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <algorithm>
#include <cstring>

using namespace ocudu;

e2sm_kpm_slot_aggregator::e2sm_kpm_slot_aggregator(const kpm_function_core_config& config) :
  slot_control(config.slot_control), poll_period(config.snapshot_poll_period)
{
  if (slot_control == nullptr) {
    return;
  }
  for (const kpm_cell_config& cell : config.cells) {
    slot_cell_control* control = slot_control->cell(cell.cell_index);
    if (control != nullptr) {
      cells.push_back(cell_state{cell, control, 0});
    }
  }
  if (not cells.empty()) {
    snapshot = std::make_unique<slot_snapshot>();
  }
}

e2sm_kpm_slot_aggregator::~e2sm_kpm_slot_aggregator()
{
  if (slice_users != 0) {
    slice_users = 1;
    release_slices();
  }
  if (prb_users != 0) {
    prb_users = 1;
    release_prb();
  }
}

bool e2sm_kpm_slot_aggregator::acquire_prb() noexcept
{
  if (not has_prb_source()) {
    return false;
  }
  if (prb_users != 0) {
    ++prb_users;
    return true;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (cell_state& cell : cells) {
      // The measurements need the header of a snapshot only: the scheduler then writes no list.
      cell.control->subscribe_snapshot(slot_snapshot_detail::summary);
      // The snapshots that the cell kept for other readers precede this user.
      cell.next_snapshot = cell.control->nof_snapshots() + 1;
    }
    following = true;
  }
  if (poll_period.count() != 0) {
    try {
      follower = std::thread([this]() { follow_snapshots(); });
    } catch (...) {
      std::lock_guard<std::mutex> lock(mutex);
      following = false;
      for (cell_state& cell : cells) {
        cell.control->unsubscribe_snapshot(slot_snapshot_detail::summary);
      }
      return false;
    }
  }
  prb_users = 1;
  return true;
}

void e2sm_kpm_slot_aggregator::release_prb() noexcept
{
  if (prb_users == 0 or --prb_users != 0) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    following = false;
  }
  wake.notify_all();
  if (follower.joinable()) {
    follower.join();
  }
  std::lock_guard<std::mutex> lock(mutex);
  for (cell_state& cell : cells) {
    cell.control->unsubscribe_snapshot(slot_snapshot_detail::summary);
  }
}

bool e2sm_kpm_slot_aggregator::acquire_slices() noexcept
{
  if (not acquire_prb()) {
    return false;
  }
  if (slice_users++ == 0) {
    std::lock_guard<std::mutex> lock(mutex);
    for (cell_state& cell : cells) {
      cell.control->subscribe_snapshot(slot_snapshot_detail::grants);
    }
    count_slices = true;
  }
  return true;
}

void e2sm_kpm_slot_aggregator::release_slices() noexcept
{
  if (slice_users == 0) {
    return;
  }
  if (--slice_users == 0) {
    std::lock_guard<std::mutex> lock(mutex);
    count_slices = false;
    for (cell_state& cell : cells) {
      cell.control->unsubscribe_snapshot(slot_snapshot_detail::grants);
    }
  }
  release_prb();
}

kpm_slot_counters e2sm_kpm_slot_aggregator::read() noexcept
{
  std::lock_guard<std::mutex> lock(mutex);
  if (following) {
    take_snapshots();
  }
  return counters;
}

kpm_slot_source_stats e2sm_kpm_slot_aggregator::stats() const noexcept
{
  std::lock_guard<std::mutex> lock(mutex);
  kpm_slot_source_stats       result = counters.totals;
  result.reads_snapshots             = following;
  return result;
}

void e2sm_kpm_slot_aggregator::take_snapshots() noexcept
{
  for (cell_state& cell : cells) {
    const uint64_t published = cell.control->nof_snapshots();
    if (published >= cell.next_snapshot + SLOT_SNAPSHOT_HISTORY) {
      // Further behind than the cell keeps snapshots.
      const uint64_t oldest = published - SLOT_SNAPSHOT_HISTORY + 1;
      counters.totals.nof_missed_snapshots += oldest - cell.next_snapshot;
      cell.next_snapshot = oldest;
    }
    for (; cell.next_snapshot <= published; ++cell.next_snapshot) {
      if (not cell.control->read_snapshot(cell.next_snapshot, *snapshot)) {
        ++counters.totals.nof_missed_snapshots;
        continue;
      }
      count_slot(cell, *snapshot);
    }
  }
}

void e2sm_kpm_slot_aggregator::count_slot(const cell_state& cell, const slot_snapshot& slot) noexcept
{
  kpm_slot_source_stats& totals = counters.totals;
  ++totals.nof_snapshots;
  if ((slot.flags & slot_snapshot::flag_grants_truncated) != 0) {
    ++totals.nof_truncated_snapshots;
  }
  const slot_time& when = slot.clock.slot;
  if (not when.valid()) {
    return;
  }
  bool has_dl = true;
  bool has_ul = true;
  if (cell.config.tdd_ul_dl_cfg.has_value()) {
    const tdd_ul_dl_config_common& tdd = *cell.config.tdd_ul_dl_cfg;
    slot_point                     sl(when.numerology, when.sfn, when.slot);
    if (sl.numerology() != to_numerology_value(tdd.ref_scs)) {
      // The pattern counts slots of its reference subcarrier spacing.
      sl = set_slot_numerology(sl, to_numerology_value(tdd.ref_scs));
    }
    has_dl = has_active_tdd_dl_symbols(tdd, sl.count());
    has_ul = has_active_tdd_ul_symbols(tdd, sl.count());
  }
  counters.dl_layer_rbs += slot.dl_layer_rbs;
  counters.ul_layer_rbs += slot.ul_layer_rbs;
  counters.dl_grant_rbs += slot.dl_rbs_used;
  counters.ul_grant_rbs += slot.ul_rbs_used;
  if (slot.dl_max_layers != 0) {
    ++counters.nof_dl_layer_slots;
    counters.dl_max_layers_sum += slot.dl_max_layers;
  }
  if (slot.ul_max_layers != 0) {
    ++counters.nof_ul_layer_slots;
    counters.ul_max_layers_sum += slot.ul_max_layers;
  }
  totals.nof_dl_tbs += slot.nof_dl_tbs;
  totals.nof_dl_initial_tbs += slot.nof_dl_new_tbs;
  totals.nof_ul_tbs += slot.nof_ul_tbs;
  totals.nof_ul_initial_tbs += slot.nof_ul_new_tbs;
  if (has_dl and slot.cell_nof_dl_rbs != 0) {
    const uint64_t used = std::min(slot.dl_rbs_used, slot.cell_nof_dl_rbs);
    ++totals.nof_dl_slots;
    totals.dl_rbs_available += slot.cell_nof_dl_rbs;
    totals.dl_rbs_used += used;
    ++counters.dl_usage_dist[kpm_prb_usage_bin(used, slot.cell_nof_dl_rbs)];
    ++counters.dl_used_rbs_dist[std::min<uint64_t>(used, MAX_NOF_PRBS)];
  }
  if (has_ul and slot.cell_nof_ul_rbs != 0) {
    const uint64_t used = std::min(slot.ul_rbs_used, slot.cell_nof_ul_rbs);
    ++totals.nof_ul_slots;
    totals.ul_rbs_available += slot.cell_nof_ul_rbs;
    totals.ul_rbs_used += used;
    ++counters.ul_usage_dist[kpm_prb_usage_bin(used, slot.cell_nof_ul_rbs)];
    ++counters.ul_used_rbs_dist[std::min<uint64_t>(used, MAX_NOF_PRBS)];
  }
  // The scheduler writes the slice list from the grants level on: a snapshot of the summary level has none.
  if (not count_slices or slot.detail < slot_snapshot_detail::grants) {
    return;
  }
  counters.nof_dl_slice_slots += has_dl ? 1 : 0;
  counters.nof_ul_slice_slots += has_ul ? 1 : 0;
  // Slices 0 and 1 of a cell are the default SRB and DRB slices; the others are its RRM policy members.
  for (unsigned i = 0, e = std::min<unsigned>(slot.nof_slices, MAX_SLOT_SNAPSHOT_SLICES); i != e; ++i) {
    const slot_snapshot_slice& slice = slot.slices[i];
    if (slice.slice_id < 2) {
      continue;
    }
    kpm_slice_counters& out = counters.slices[kpm_slice_key{slice.plmn_bcd, slice.sst, slice.sd}];
    out.dl_rbs += has_dl ? slice.pdsch_rbs : 0;
    out.ul_rbs += has_ul ? slice.pusch_rbs : 0;
  }
}

void e2sm_kpm_slot_aggregator::follow_snapshots() noexcept
{
  std::unique_lock<std::mutex> lock(mutex);
  while (following) {
    take_snapshots();
    wake.wait_for(lock, poll_period, [this]() { return not following; });
  }
}
