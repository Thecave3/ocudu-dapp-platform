// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Micro-benchmark of the slot control work that the scheduler thread does at the start of every slot.

#include "lib/scheduler/slot_control/host_time_sync.h"
#include "lib/scheduler/slot_control/slot_cell_control_impl.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include <memory>
#include <vector>

using namespace ocudu;

namespace {

/// Handler that does the least possible work, so that the measurement shows the cost of the mailbox itself.
struct counting_handler final : slot_actuation_handler {
  slot_actuation_result apply(const slot_actuation& actuation) noexcept override
  {
    sum += actuation.slice_allocation.slices[0].min_rbs;
    return slot_actuation_result::applied;
  }
  void capture(slot_actuation_kind kind, slot_actuation& baseline) noexcept override
  {
    baseline                             = slot_actuation{};
    baseline.kind                        = kind;
    baseline.slice_allocation.nof_slices = 1;
  }
  uint64_t sum = 0;
};

slot_actuation make_actuation(uint64_t request_id)
{
  slot_actuation actuation;
  actuation.request_id                         = request_id;
  actuation.slice_allocation.nof_slices        = 1;
  actuation.slice_allocation.slices[0].min_rbs = 1;
  actuation.slice_allocation.slices[0].max_rbs = 10;
  return actuation;
}

/// Runs \c nof_slots slot starts with \c per_slot next-slot actuations each, and returns the best time per slot in
/// nanoseconds over a few runs. The time covers the submission, the slot start and the poll of the outcomes: the
/// clock of the host is too coarse to time one slot start on its own.
double measure(uint64_t nof_slots, unsigned per_slot)
{
  double best = 1e30;
  for (unsigned run = 0; run != 5; ++run) {
    auto                         control = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
    counting_handler             handler;
    const slot_mailbox_client_id client = control->open_mailbox_client();
    slot_point_extended          slot{slot_point{1, 0, 0}, 0};
    slot_actuation_outcome       outcomes[64];
    const auto                   start = std::chrono::steady_clock::now();
    for (uint64_t n = 0; n != nof_slots; ++n) {
      for (unsigned i = 0; i != per_slot; ++i) {
        control->submit(client, make_actuation(n * 64 + i));
      }
      control->on_slot_start(slot, start, handler);
      ++slot;
      if (per_slot != 0) {
        control->poll_outcomes(client, outcomes);
      }
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (handler.sum != nof_slots * per_slot) {
      std::printf("Unexpected number of applied actuations\n");
      std::exit(1);
    }
    best = std::min(best, std::chrono::duration<double, std::nano>(elapsed).count() / static_cast<double>(nof_slots));
  }
  return best;
}

/// \brief Runs \c nof_slots slot starts, each followed by the question that the scheduler policy asks for an uplink
/// slot: which RBs do slot actuations keep quiet? Returns the best time per slot in nanoseconds over a few runs.
/// \param[in] quiet_rbs RBs of a quiet window without an end that is applied before the measurement, or zero for a
///                      cell that never saw a sensing actuation.
/// \param[in] renew     Submits, applies and polls one quiet-window actuation in every slot.
double measure_quiet(uint64_t nof_slots, unsigned quiet_rbs, bool renew)
{
  double best = 1e30;
  for (unsigned run = 0; run != 5; ++run) {
    auto                              control = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
    counting_handler                  handler;
    const slot_mailbox_client_id      client = control->open_mailbox_client();
    slot_point_extended               slot{slot_point{1, 0, 0}, 0};
    slot_actuation_outcome            outcomes[64];
    const dapp::sensing_slot_schedule configured;
    std::vector<uint8_t>              mask(273);
    slot_actuation                    window;
    window.kind                    = slot_actuation_kind::quiet_window;
    window.quiet_window            = {};
    window.quiet_window.nof_ranges = quiet_rbs != 0 ? 1 : 0;
    window.quiet_window.ranges[0]  = {40, static_cast<uint16_t>(quiet_rbs)};
    const auto start               = std::chrono::steady_clock::now();
    if (quiet_rbs != 0) {
      control->submit(client, window);
      control->on_slot_start(slot, start, handler);
      ++slot;
      control->poll_outcomes(client, outcomes);
    }
    uint64_t   marked = 0;
    const auto begin  = std::chrono::steady_clock::now();
    for (uint64_t n = 0; n != nof_slots; ++n) {
      if (renew) {
        window.request_id = n;
        control->submit(client, window);
      }
      control->on_slot_start(slot, start, handler);
      marked += control->mark_quiet_prbs(slot.without_hyper_sfn() + 4, configured, false, mask) ? 1 : 0;
      ++slot;
      if (renew) {
        control->poll_outcomes(client, outcomes);
      }
    }
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    if (marked != (quiet_rbs != 0 ? nof_slots : 0)) {
      std::printf("Unexpected number of slots with quiet RBs\n");
      std::exit(1);
    }
    best = std::min(best, std::chrono::duration<double, std::nano>(elapsed).count() / static_cast<double>(nof_slots));
  }
  return best;
}

/// Writes \c nof_slots snapshots with \c nof_ues UEs and as many grants as fit, and returns the best time per
/// snapshot in nanoseconds over a few runs. The scheduler does this work at the end of a slot while the cell has a
/// snapshot reader, and none of it otherwise.
double measure_snapshot(uint64_t nof_slots, unsigned nof_ues)
{
  double best = 1e30;
  for (unsigned run = 0; run != 5; ++run) {
    auto           control    = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
    const unsigned nof_grants = std::min<unsigned>(nof_ues, MAX_SLOT_SNAPSHOT_GRANTS);
    uint64_t       sum        = 0;
    const auto     start      = std::chrono::steady_clock::now();
    for (uint64_t n = 0; n != nof_slots; ++n) {
      slot_snapshot& snapshot   = control->begin_snapshot();
      snapshot.clock.slot_count = n;
      snapshot.nof_slices       = 2;
      snapshot.slices[0]        = {};
      snapshot.slices[1]        = {};
      snapshot.nof_dl_grants    = static_cast<uint16_t>(nof_grants);
      snapshot.nof_ul_grants    = static_cast<uint16_t>(nof_grants);
      snapshot.nof_ues          = static_cast<uint16_t>(nof_ues);
      for (unsigned i = 0; i != nof_grants; ++i) {
        snapshot.dl_grants[i]           = {};
        snapshot.dl_grants[i].tbs_bytes = static_cast<uint32_t>(n + i);
        snapshot.ul_grants[i]           = {};
      }
      for (unsigned i = 0; i != nof_ues; ++i) {
        snapshot.ues[i]                  = {};
        snapshot.ues[i].dl_pending_bytes = static_cast<uint32_t>(n + i);
      }
      control->commit_snapshot();
      sum += control->last_snapshot()->clock.slot_count;
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (sum != nof_slots * (nof_slots - 1) / 2) {
      std::printf("Unexpected snapshots\n");
      std::exit(1);
    }
    best = std::min(best, std::chrono::duration<double, std::nano>(elapsed).count() / static_cast<double>(nof_slots));
  }
  return best;
}

/// Visitor that only counts the records of a seam.
struct counting_visitor final : seams::seam_record_visitor {
  void     on_record(const seams::seam_record_header&, span<const uint8_t>) noexcept override { ++count; }
  uint64_t count = 0;
};

/// \brief Runs \c nof_slots slot starts with seam \c slot.clock armed and returns the best time per slot in
/// nanoseconds over a few runs. The record of every slot is built, with the TAI of a synchronised host clock, and
/// copied; the ring is drained every 512 slots, which the time includes.
double measure_clock_armed(uint64_t nof_slots)
{
  seams::seam_registry& registry = seams::seam_registry::instance();
  if (not registry.arm(seams::seam_id::slot_clock)) {
    std::printf("Cannot arm seam slot.clock\n");
    std::exit(1);
  }
  host_time_sync::set_for_test(host_time_sync_state{true, true, 37, 10});
  double best = 1e30;
  for (unsigned run = 0; run != 5; ++run) {
    auto                control = std::make_unique<slot_cell_control_impl>(to_du_cell_index(0));
    counting_handler    handler;
    counting_visitor    drained;
    slot_point_extended slot{slot_point{1, 0, 0}, 0};
    const auto          start = std::chrono::steady_clock::now();
    for (uint64_t n = 0; n != nof_slots; ++n) {
      control->on_slot_start(slot, start, handler);
      ++slot;
      if ((n & 511U) == 511U) {
        registry.drain(seams::seam_id::slot_clock, drained);
      }
    }
    registry.drain(seams::seam_id::slot_clock, drained);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    if (drained.count != nof_slots) {
      std::printf("Unexpected number of slot.clock records: %lu\n", static_cast<unsigned long>(drained.count));
      std::exit(1);
    }
    best = std::min(best, std::chrono::duration<double, std::nano>(elapsed).count() / static_cast<double>(nof_slots));
  }
  registry.disarm(seams::seam_id::slot_clock);
  host_time_sync::clear_test_state();
  return best;
}

} // namespace

int main(int argc, char** argv)
{
  uint64_t nof_slots = 1000000;
  int      opt       = 0;
  while ((opt = getopt(argc, argv, "R:h")) != -1) {
    switch (opt) {
      case 'R':
        nof_slots = std::strtoull(optarg, nullptr, 10);
        break;
      default:
        std::printf("Usage: %s [-R slots]\n", argv[0]);
        return 0;
    }
  }

  std::printf("Slot control per slot, best of 5 runs of %lu slots, nanoseconds per slot\n", nof_slots);
  std::printf("  slot start: clock, empty mailbox                  : %8.1f\n", measure(nof_slots, 0));
  std::printf("  slot start with seam slot.clock armed             : %8.1f\n", measure_clock_armed(nof_slots));
  std::printf("  submit, apply and poll 1 actuation per slot       : %8.1f\n", measure(nof_slots, 1));
  std::printf("  submit, apply and poll 64 actuations per slot     : %8.1f\n", measure(nof_slots / 16, 64));
  std::printf("  slot start and quiet-RB check, no sensing actuation : %8.1f\n", measure_quiet(nof_slots, 0, false));
  std::printf("  slot start and quiet-RB check, 16 RBs quiet        : %8.1f\n", measure_quiet(nof_slots, 16, false));
  std::printf("  the same, a new quiet window applied in every slot : %8.1f\n", measure_quiet(nof_slots, 16, true));
  std::printf("Slot control memory of one cell: %zu bytes, of which two slot snapshots of %zu bytes each\n",
              sizeof(slot_cell_control_impl),
              sizeof(slot_snapshot));
  std::printf("  snapshot of a slot, 1 UE                          : %8.1f\n", measure_snapshot(nof_slots, 1));
  std::printf("  snapshot of a slot, 64 UEs                        : %8.1f\n", measure_snapshot(nof_slots, 64));
  std::printf("  snapshot of a slot, 1024 UEs                      : %8.1f\n", measure_snapshot(nof_slots / 16, 1024));
  return 0;
}
