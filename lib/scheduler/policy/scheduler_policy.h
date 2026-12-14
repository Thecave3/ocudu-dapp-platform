// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/interval.h"
#include "ocudu/ran/beamforming/beam_identifier.h"
#include "ocudu/ran/resource_allocation/rb_interval.h"
#include "ocudu/ran/sch/sch_mcs.h"
#include "ocudu/scheduler/config/logical_channel_config.h"
#include "ocudu/scheduler/result/pdsch_info.h"
#include "ocudu/scheduler/result/pusch_info.h"
#include "ocudu/scheduler/result/sched_result_grid.h"
#include "ocudu/support/units.h"
#include <optional>

namespace ocudu {

class slice_ue;
class ue_cell;

/// Type used to represent a UE priority.
using ue_sched_priority = double;

/// Priority value used to represent that the UE must not be scheduled.
const ue_sched_priority forbid_sched_priority = std::numeric_limits<ue_sched_priority>::lowest();

/// Lowest priority possible
const ue_sched_priority lowest_sched_priority = forbid_sched_priority + std::numeric_limits<ue_sched_priority>::min();

/// Maximum priority possible
constexpr ue_sched_priority max_sched_priority = std::numeric_limits<ue_sched_priority>::max();

/// Overrides that a dApp policy sets on the newTx grant of a UE candidate.
struct ue_newtx_dapp_overrides {
  std::optional<sch_mcs_index> mcs;
  std::optional<sch_mcs_index> max_mcs;
  /// Minimum and maximum number of PRBs.
  std::optional<interval<unsigned>> prb_limits;
  /// PRBs that the grant must take.
  std::optional<vrb_interval> prb_assign;
  /// PRBs that the grant prefers.
  std::optional<vrb_interval> prb_pref;
  /// TPC command, from 0 to 3.
  std::optional<uint8_t> tpc;
  /// Number of DL layers.
  std::optional<uint8_t> layers;
  /// Downlink beam identifier for UE-specific single-beam PDSCH precoding.
  std::optional<beam_identifier> beam_id;
};

/// UE candidate for DL or UL scheduling.
struct ue_newtx_candidate {
  const slice_ue*   ue;
  ue_sched_priority priority;
  units::bytes      pending_bytes;
  /// Restrictions the transport block carries, as selected for the pending bytes. Open for a UL candidate.
  dl_transport_block_restrictions dl_restrictions;
  /// Restrictions the grant satisfies, as selected for the pending bytes. Open for a DL candidate.
  ul_grant_restrictions ul_restrictions;
  /// Class-B overrides of the grant, or null when the host policy decides alone. The policy that sets them keeps them
  /// unchanged until the newTx grants of the slice are allocated.
  const ue_newtx_dapp_overrides* dapp_overrides = nullptr;
};

/// Interface of data scheduler that is used to allocate UE DL and UL grants in a given slot
/// The data_scheduler object will be common to all cells and slots.
class scheduler_policy
{
public:
  virtual ~scheduler_policy() = default;

  virtual void add_ue(du_ue_index_t ue_index) = 0;

  virtual void rem_ue(du_ue_index_t ue_index) = 0;

  /// \brief Compute UE candidate priorities for DL scheduling.
  ///
  /// This function is only called in DL slots and only when there are UE candidates with new HARQ transmissions to be
  /// scheduled.
  /// \param[in] pdcch_slot PDCCH slot.
  /// \param[in] pdsch_slot PDSCH slot.
  /// \param[in] ue_candidates UE candidates with new HARQ transmissions to be scheduled.
  virtual void
  compute_ue_dl_priorities(slot_point pdcch_slot, slot_point pdsch_slot, span<ue_newtx_candidate> ue_candidates) = 0;

  /// \brief Compute UE candidate priorities for UL scheduling.
  ///
  /// This function is only called in UL slots and only when there are UE candidates with new HARQ transmissions to be
  /// scheduled.
  /// \param[in] pdcch_slot PDCCH slot.
  /// \param[in] pusch_slot PUSCH slot.
  /// \param[in] ue_candidates UE candidates with new HARQ transmissions to be scheduled.
  virtual void
  compute_ue_ul_priorities(slot_point pdcch_slot, slot_point pusch_slot, span<ue_newtx_candidate> ue_candidates) = 0;

  /// Optional PRB mask applied only to new UL transmissions after retransmissions are scheduled.
  virtual span<const uint8_t> get_ul_newtx_avoid_prbs(slot_point) const { return {}; }

  /// \brief Whether the policy reads the free-for-newTx PRB snapshot.
  ///
  /// The scheduler builds the snapshot in every slot and slice only for a policy that reads it, so that the default
  /// policies do not pay for it.
  virtual bool wants_newtx_free_prb_snapshot() const { return false; }

  /// Optional free-for-newTx PRB snapshot (1 = free) after retransmissions, for Class-B packing.
  /// remaining_slice_prbs is the host slice budget for this opportunity.
  virtual void set_newtx_free_prb_snapshot(slot_point /*tx_slot*/,
                                           span<const uint8_t> /*free_prbs*/,
                                           uint16_t /*remaining_slice_prbs*/)
  {
  }

  /// Save UE DL newtx grants.
  virtual void save_dl_newtx_grants(pdu_span<dl_msg_alloc> dl_grants) = 0;

  /// Save UE UL newtx grants.
  virtual void save_ul_newtx_grants(pdu_span<ul_sched_info> ul_grants) = 0;
};

} // namespace ocudu
