// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Slot-granularity source of the E2SM-KPM measurements of a DU: PRB usage and transport block counts from the
/// summary of the slot snapshots of the scheduler.
///
/// The aggregator keeps cumulative counters. It reads the slot snapshots only while a user holds them, from its own
/// thread. It asks the scheduler for the summary level of the snapshots, which holds no list.

#pragma once

#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/ran/resource_block.h"
#include <array>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace ocudu {

class slot_cell_control;
struct slot_snapshot;

/// [Implementation-defined] Number of bins of a distribution of the PRB usage. Bin n, from 1, counts the slots whose
/// usage is at least 10 * (n - 1) % and less than 10 * n %. The last bin also counts the slots with a usage of 100 %.
constexpr unsigned kpm_prb_usage_nof_bins = 10;

/// Slice of a cell, as the slot snapshots name it: PLMN identity in BCD form, SST and SD.
struct kpm_slice_key {
  uint32_t plmn_bcd = 0;
  uint8_t  sst      = 0;
  uint32_t sd       = 0;

  bool operator<(const kpm_slice_key& rhs) const
  {
    return plmn_bcd != rhs.plmn_bcd ? plmn_bcd < rhs.plmn_bcd : (sst != rhs.sst ? sst < rhs.sst : sd < rhs.sd);
  }
};

/// RBs of the PDSCHs and of the PUSCHs that a slice held, summed over slots.
struct kpm_slice_counters {
  uint64_t dl_rbs = 0;
  uint64_t ul_rbs = 0;
};

/// Cumulative counters of the aggregator.
struct kpm_slot_counters {
  kpm_slot_source_stats totals;
  /// Slots with downlink and with uplink symbols per bin of their PRB usage.
  std::array<uint64_t, kpm_prb_usage_nof_bins> dl_usage_dist{};
  std::array<uint64_t, kpm_prb_usage_nof_bins> ul_usage_dist{};
  /// Slots with downlink and with uplink symbols whose snapshot held the slice list, over the cells.
  uint64_t nof_dl_slice_slots = 0;
  uint64_t nof_ul_slice_slots = 0;
  /// RBs of each slice of an RRM policy member of a cell, in those slots. The default SRB and DRB slices are not
  /// listed.
  std::map<kpm_slice_key, kpm_slice_counters> slices;
  /// Sums over the slots of the RBs times the layers of the PDSCHs and of the PUSCHs with UE data, and of their RBs.
  uint64_t dl_layer_rbs = 0;
  uint64_t ul_layer_rbs = 0;
  uint64_t dl_grant_rbs = 0;
  uint64_t ul_grant_rbs = 0;
  /// Slots with a PDSCH and with a PUSCH with UE data, and the sums of their largest numbers of layers.
  uint64_t nof_dl_layer_slots = 0;
  uint64_t nof_ul_layer_slots = 0;
  uint64_t dl_max_layers_sum  = 0;
  uint64_t ul_max_layers_sum  = 0;
  /// Slots with downlink and with uplink symbols per number of RBs used by UE data, from 0 to \c MAX_NOF_PRBS.
  std::array<uint64_t, MAX_NOF_PRBS + 1> dl_used_rbs_dist{};
  std::array<uint64_t, MAX_NOF_PRBS + 1> ul_used_rbs_dist{};
};

/// Returns the index, from zero, of the bin of a slot with the given used and available RBs.
constexpr unsigned kpm_prb_usage_bin(uint64_t used_rbs, uint64_t available_rbs)
{
  const uint64_t bin = available_rbs == 0 ? 0 : (used_rbs * kpm_prb_usage_nof_bins) / available_rbs;
  return static_cast<unsigned>(bin < kpm_prb_usage_nof_bins ? bin : kpm_prb_usage_nof_bins - 1);
}

class e2sm_kpm_slot_aggregator final
{
public:
  explicit e2sm_kpm_slot_aggregator(const kpm_function_core_config& config);
  ~e2sm_kpm_slot_aggregator();

  /// Returns whether the node has slot snapshots to measure the PRB usage from.
  bool has_prb_source() const noexcept { return not cells.empty(); }
  /// Returns whether the node has slot snapshots to count the transport blocks from.
  bool has_tb_source() const noexcept { return has_prb_source(); }

  /// \brief Adds one user of the PRB usage. The first one makes the aggregator a reader of the slot snapshots.
  ///
  /// The calls that add and remove users are serialised by the caller.
  /// \return False if the aggregator has no slot snapshots or cannot start to read them.
  bool acquire_prb() noexcept;
  /// Removes one user of the PRB usage. The last one ends the reading of the slot snapshots.
  void release_prb() noexcept;
  /// \brief Adds one user of the transport block counts. They come from the slot snapshots, as the PRB usage does.
  /// \return False if the aggregator has no slot snapshots or cannot start to read them.
  bool acquire_tb() noexcept { return acquire_prb(); }
  /// Removes one user of the transport block counts.
  void release_tb() noexcept { release_prb(); }

  /// \brief Adds one user of the RBs per slice. The first one asks the scheduler for the slice list of the snapshots.
  ///
  /// The slice list comes with the grant lists of the snapshots: the scheduler writes them only while such a user
  /// exists.
  /// \return False if the aggregator has no slot snapshots or cannot start to read them.
  bool acquire_slices() noexcept;
  /// Removes one user of the RBs per slice.
  void release_slices() noexcept;

  /// Takes the slot snapshots that the cells published and returns the counters.
  kpm_slot_counters read() noexcept;

  /// Returns the state of the sources and the counters, without a look at the cells.
  kpm_slot_source_stats stats() const noexcept;

private:
  struct cell_state {
    kpm_cell_config    config;
    slot_cell_control* control = nullptr;
    /// Number of the next slot snapshot to take.
    uint64_t next_snapshot = 0;
  };

  /// Takes the slot snapshots that the cells published. Called with the mutex.
  void take_snapshots() noexcept;
  /// Counts one slot of a cell. Called with the mutex.
  void count_slot(const cell_state& cell, const slot_snapshot& snapshot) noexcept;
  void follow_snapshots() noexcept;

  std::shared_ptr<slot_control_plane> slot_control;
  const std::chrono::microseconds     poll_period;
  /// Users of the slot snapshots, and those of them that need the slice list. Touched by the serialised calls that
  /// add and remove users.
  unsigned prb_users   = 0;
  unsigned slice_users = 0;

  /// Guards the members below.
  mutable std::mutex             mutex;
  std::vector<cell_state>        cells;
  std::unique_ptr<slot_snapshot> snapshot;
  kpm_slot_counters              counters;
  bool                           following = false;
  /// Whether the slices of the snapshots are counted.
  bool                    count_slices = false;
  std::condition_variable wake;
  std::thread             follower;
};

} // namespace ocudu
