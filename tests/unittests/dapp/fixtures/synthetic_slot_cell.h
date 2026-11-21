// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear

#pragma once

#include "lib/scheduler/slot_control/slot_cell_control_impl.h"
#include "lib/scheduler/slot_control/slot_control_plane_impl.h"
#include "ocudu/instrumentation/seams/seam.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/ran/plmn_identity.h"
#include <chrono>
#include <cstring>

namespace ocudu {

/// \brief Synthetic cell of a slot control plane, for tests and fixtures that run without a scheduler.
///
/// It stands where the scheduler of a cell stands: every call of \c run_slot() publishes the slot clock, applies the
/// slot mailbox to two synthetic slices, emits their \c slice.allocation records and writes the slot snapshot. It
/// schedules nothing. Slices: {PLMN 001/01, SST 1, SD 1} and {PLMN 001/01, SST 1, SD 2} of a cell of 51 RBs.
class synthetic_slot_cell final : private slot_actuation_handler
{
public:
  static constexpr unsigned nof_slices   = 2;
  static constexpr uint16_t cell_nof_rbs = 51;

  synthetic_slot_cell(slot_control_plane& plane, du_cell_index_t cell_index_, slot_point first_slot) :
    control(*slot_control_plane_impl::from(plane).cell_impl(cell_index_)),
    cell_index(cell_index_),
    next(slot_point_extended{first_slot, 0})
  {
    for (unsigned i = 0; i != nof_slices; ++i) {
      slices[i].plmn_bcd = plmn_identity::test_value().to_bcd();
      slices[i].sst      = 1;
      slices[i].sd       = i + 1;
      slices[i].ded_rbs  = 0;
      slices[i].min_rbs  = i == 0 ? 10 : 0;
      slices[i].max_rbs  = i == 0 ? 20 : cell_nof_rbs;
    }
  }

  /// Runs the slot boundary of the next slot and returns that slot.
  slot_point_extended run_slot()
  {
    const slot_point_extended slot = next;
    control.on_slot_start(slot, std::chrono::steady_clock::now(), *this);
    seams::seam_point where;
    where.cell       = static_cast<uint16_t>(cell_index);
    where.sfn        = static_cast<uint16_t>(slot.sfn());
    where.slot       = static_cast<uint16_t>(slot.slot_index());
    where.numerology = static_cast<uint8_t>(slot.numerology());
    for (unsigned i = 0; i != nof_slices; ++i) {
      OCUDU_SEAM(slice_allocation, emit_slice(i, where));
    }
    if (control.snapshot_armed()) {
      slot_snapshot& snapshot = control.begin_snapshot();
      snapshot.clock.slot       = to_slot_time(slot);
      snapshot.clock.slot_count = control.current_slot_count();
      snapshot.clock.monotonic_ns = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count());
      snapshot.cell_index      = static_cast<uint16_t>(cell_index);
      snapshot.cell_nof_dl_rbs = cell_nof_rbs;
      snapshot.cell_nof_ul_rbs = cell_nof_rbs;
      snapshot.nof_slices      = nof_slices;
      for (unsigned i = 0; i != nof_slices; ++i) {
        slot_snapshot_slice& out = snapshot.slices[i];
        std::memset(&out, 0, sizeof(out));
        out.plmn_bcd = slices[i].plmn_bcd;
        out.sd       = slices[i].sd;
        out.sst      = slices[i].sst;
        out.slice_id = static_cast<uint8_t>(i + 2);
        out.ded_rbs  = slices[i].ded_rbs;
        out.min_rbs  = slices[i].min_rbs;
        out.max_rbs  = slices[i].max_rbs;
      }
      snapshot.nof_ues = static_cast<uint16_t>(nof_ues);
      for (unsigned i = 0; i != nof_ues; ++i) {
        snapshot.ues[i]          = {};
        snapshot.ues[i].rnti     = static_cast<uint16_t>(0x4601 + i);
        snapshot.ues[i].ue_index = static_cast<uint16_t>(i);
      }
      control.commit_snapshot();
    }
    next += 1;
    return slot;
  }

  /// Skips slots without running them, as a scheduler that falls behind does.
  void skip_slots(unsigned nof_slots) { next += nof_slots; }

  /// RB limits of the synthetic slices.
  slice_allocation_entry slices[nof_slices] = {};
  /// Number of UEs that the snapshots list.
  unsigned nof_ues = 0;

private:
  slot_actuation_result apply(const slot_actuation& actuation) noexcept override
  {
    unsigned nof_found = 0;
    for (unsigned i = 0; i != actuation.slice_allocation.nof_slices; ++i) {
      const slice_allocation_entry& entry = actuation.slice_allocation.slices[i];
      for (auto& slice : slices) {
        if (slice.plmn_bcd == entry.plmn_bcd && slice.sst == entry.sst && slice.sd == entry.sd) {
          slice.ded_rbs = entry.ded_rbs;
          slice.min_rbs = entry.min_rbs;
          slice.max_rbs = entry.max_rbs;
          ++nof_found;
        }
      }
    }
    return nof_found == actuation.slice_allocation.nof_slices ? slot_actuation_result::applied
                                                              : slot_actuation_result::applied_partially;
  }

  void capture(slot_actuation_kind kind, slot_actuation& baseline) noexcept override
  {
    baseline                             = slot_actuation{};
    baseline.kind                        = kind;
    baseline.slice_allocation.nof_slices = nof_slices;
    for (unsigned i = 0; i != nof_slices; ++i) {
      baseline.slice_allocation.slices[i] = slices[i];
    }
  }

  void emit_slice(unsigned index, const seams::seam_point& where) const noexcept
  {
    seams::slice_allocation_record record{};
    record.plmn_bcd     = slices[index].plmn_bcd;
    record.sd           = slices[index].sd;
    record.sst          = slices[index].sst;
    record.slice_id     = static_cast<uint8_t>(index + 2);
    record.nof_slices   = nof_slices;
    record.ded_rbs      = slices[index].ded_rbs;
    record.min_rbs      = slices[index].min_rbs;
    record.max_rbs      = slices[index].max_rbs;
    record.cell_nof_rbs = cell_nof_rbs;
    seams::emit(record, where);
  }

  slot_cell_control_impl& control;
  du_cell_index_t         cell_index;
  slot_point_extended     next;
};

} // namespace ocudu
