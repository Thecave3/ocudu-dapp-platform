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
///
/// For the Lower Layers Control reports it also stands where the MAC and the RLC stand, with two synthetic UEs (DU
/// UE index 0 and 1, C-RNTI 0x4601 and 0x4602) that have one data radio bearer each (LCID 4, packet delay budget
/// 300 ms). None of their numbers comes from a radio: the buffer of a UE is a sawtooth that falls by 1500 bytes per
/// slot from \c synthetic_buffer_bytes, the age of its head-of-line packet is the slot count modulo 40, its HARQ
/// counters grow by one positive report per slot, one negative every 10 slots and one undetected every 100, and
/// every 20 slots each UE "sends" a CSI report of 7 bits on PUCCH (report configuration 0) whose bits are the low
/// bits of the slot count.
class synthetic_slot_cell final : private slot_actuation_handler
{
public:
  static constexpr unsigned nof_slices   = 2;
  static constexpr uint16_t cell_nof_rbs = 51;
  /// Synthetic UEs of the Lower Layers Control reports.
  static constexpr unsigned nof_llc_ues                = 2;
  static constexpr uint16_t first_rnti             = 0x4601;
  static constexpr uint32_t synthetic_buffer_bytes = 60000;
  static constexpr uint16_t synthetic_pdb_ms       = 300;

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
    const auto                start = std::chrono::steady_clock::now();
    control.on_slot_start(slot, start, *this);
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
    run_synthetic_lower_layers(slot, start, where);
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
  /// Writes the synthetic lower layers snapshot of a slot that is due and emits the synthetic CSI reports.
  void run_synthetic_lower_layers(slot_point_extended                   slot,
                                  std::chrono::steady_clock::time_point start,
                                  const seams::seam_point&              where)
  {
    const uint64_t count = control.current_slot_count();
    for (unsigned i = 0; i != nof_llc_ues; ++i) {
      ++harq_acks[i];
      harq_nacks[i] += (count + i) % 10 == 0 ? 1 : 0;
      harq_dtxs[i] += (count + i) % 100 == 0 ? 1 : 0;
    }
    if (control.lower_layers_snapshot_due()) {
      slot_lower_layers_snapshot& snapshot = control.begin_lower_layers_snapshot();
      snapshot.clock.slot                  = to_slot_time(slot);
      snapshot.clock.slot_count            = count;
      // The start of the slot, as the scheduler stamps its snapshot.
      snapshot.clock.monotonic_ns = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count());
      snapshot.cell_index = static_cast<uint16_t>(cell_index);
      snapshot.nof_ues    = nof_llc_ues;
      snapshot.nof_lcs    = nof_llc_ues;
      for (unsigned i = 0; i != nof_llc_ues; ++i) {
        slot_lower_layers_ue& ue = snapshot.ues[i];
        ue                       = {};
        ue.ue_index              = static_cast<uint16_t>(i);
        ue.rnti                  = static_cast<uint16_t>(first_rnti + i);
        ue.first_lc              = static_cast<uint16_t>(i);
        ue.nof_lcs               = 1;
        ue.dl_harq_acks          = harq_acks[i];
        ue.dl_harq_nacks         = harq_nacks[i];
        ue.dl_harq_dtxs          = harq_dtxs[i];
        slot_lower_layers_lc& lc = snapshot.lcs[i];
        lc                       = {};
        lc.lcid                  = 4;
        lc.flags      = slot_lower_layers_lc::flag_pdb_valid | slot_lower_layers_lc::flag_hol_age_valid;
        lc.pdb_ms     = synthetic_pdb_ms;
        lc.pending_bytes = synthetic_buffer_bytes - static_cast<uint32_t>((count + 20 * i) % 40) * 1500U;
        lc.hol_age_slots = static_cast<uint32_t>((count + 20 * i) % 40);
      }
      control.commit_lower_layers_snapshot();
    }
    if (count % 20 == 0) {
      OCUDU_SEAM(uci_csi_raw, emit_synthetic_csi(count, where));
    }
  }

  void emit_synthetic_csi(uint64_t count, const seams::seam_point& where) const noexcept
  {
    for (unsigned i = 0; i != nof_llc_ues; ++i) {
      seams::uci_csi_raw_record record{};
      record.du_ue_index    = static_cast<uint16_t>(i);
      record.rnti           = static_cast<uint16_t>(first_rnti + i);
      record.report_cfg_id  = 0;
      record.channel        = seams::uci_csi_raw_record::channel_pucch;
      record.part1_nof_bits = 7;
      record.part1[0]       = static_cast<uint8_t>(((count / 20 + i) & 0x7fU) << 1U);
      seams::seam_point at  = where;
      at.rnti               = record.rnti;
      seams::emit(record, at);
    }
  }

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
  /// Synthetic HARQ feedback counters of the UEs.
  uint32_t harq_acks[nof_llc_ues]  = {};
  uint32_t harq_nacks[nof_llc_ues] = {};
  uint32_t harq_dtxs[nof_llc_ues]  = {};
};

} // namespace ocudu
