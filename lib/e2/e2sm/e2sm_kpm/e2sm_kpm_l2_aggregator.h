// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief PDCP source of the E2SM-KPM measurements of a DU in a gNB that hosts the CU-UP: the summaries of the PDCP
/// entities (seams \c pdcp.dl and \c pdcp.ul), attributed to the UEs of the DU through seam \c bearer.identity.

#pragma once

#include "e2sm_kpm_utils.h"
#include "ocudu/instrumentation/seams/bearer_identity_map.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <array>
#include <map>
#include <memory>
#include <mutex>

namespace ocudu {

/// Cumulative PDCP counters of the DRBs of a UE or of the node.
struct kpm_l2_counters {
  /// DL: SDUs received from the core network, their bytes, the SDUs dropped before the F1-U, and the delays of the
  /// SDUs submitted to the F1-U.
  uint64_t dl_sdus         = 0;
  uint64_t dl_sdu_bytes    = 0;
  uint64_t dl_dropped_sdus = 0;
  uint64_t dl_delay_count  = 0;
  uint64_t dl_delay_sum_ns = 0;
  /// Delays of the SDUs submitted to the F1-U, per bin of \c seams::l2_delay_bucket_bounds_us.
  std::array<uint64_t, seams::nof_l2_delay_buckets> dl_delay_hist{};
  /// UL: data PDUs received, SDUs delivered to the core network and their bytes, and COUNTs lost.
  uint64_t ul_pdus      = 0;
  uint64_t ul_sdus      = 0;
  uint64_t ul_sdu_bytes = 0;
  uint64_t ul_lost_pdus = 0;
};

/// Returns the counters of \c now since \c before.
kpm_l2_counters operator-(const kpm_l2_counters& now, const kpm_l2_counters& before);
/// Adds counters to counters.
kpm_l2_counters& operator+=(kpm_l2_counters& lhs, const kpm_l2_counters& rhs);

/// Counters of the node and of each UE of the DU, by DU UE index.
struct kpm_l2_snapshot {
  kpm_l2_counters                     node;
  std::map<uint16_t, kpm_l2_counters> ues;
  /// PDCP summaries of DRBs that no UE of the DU carries, counted in \c node only.
  uint64_t nof_unattributed = 0;
  /// Counters of the node per class (5QI and S-NSSAI) of DRB, from the records of the CU-UP on seam bearer.identity.
  std::map<kpm_drb_class, kpm_l2_counters> classes;
  /// Counters of each UE of the DU per class of DRB, by DU UE index.
  std::map<std::pair<uint16_t, kpm_drb_class>, kpm_l2_counters> ue_classes;
  /// PDCP summaries of DRBs whose class the CU-UP did not report, counted in \c node and \c ues only.
  uint64_t nof_unclassified = 0;
};

/// Class of each DRB of the DU, by <tt>(DU UE index << 8) | DRB ID</tt>.
using kpm_du_drb_classes = std::map<uint32_t, kpm_drb_class>;

/// Returns the key of a DRB of the DU in \c kpm_du_drb_classes.
constexpr uint32_t kpm_du_drb_key(uint16_t du_ue_index, uint8_t drb_id)
{
  return (uint32_t{du_ue_index} << 8U) | drb_id;
}

class e2sm_kpm_l2_aggregator
{
public:
  /// Arms seam \c bearer.identity, so that the DRBs set up from here on can be attributed to a UE.
  explicit e2sm_kpm_l2_aggregator(std::shared_ptr<seams::seam_drain_worker> worker);
  ~e2sm_kpm_l2_aggregator();

  /// Adds one user of the PDCP counters. The first one arms the PDCP summary seams. Serialised by the caller.
  bool acquire() noexcept;
  /// Removes one user. The last one disarms the PDCP summary seams.
  void release() noexcept;

  /// Returns the counters.
  kpm_l2_snapshot read() const;

  /// \brief Returns the class of each DRB that the DU set up while the aggregator existed, and has not removed.
  ///
  /// From the records of the DU on seam bearer.identity, which the aggregator follows for its whole life.
  kpm_du_drb_classes read_du_drbs() const;

private:
  void on_identity(const seams::bearer_identity_record& r);
  void on_pdcp_dl(const seams::pdcp_dl_record& r);
  void on_pdcp_ul(const seams::pdcp_ul_record& r);
  /// Counters that a PDCP summary of a DRB of the CU-UP adds to, besides those of the node.
  struct drb_targets {
    kpm_l2_counters* ue       = nullptr;
    kpm_l2_counters* cls      = nullptr;
    kpm_l2_counters* ue_class = nullptr;
  };
  drb_targets targets_of(uint32_t cu_up_ue_index, uint8_t rb_id);

  struct tap final : seams::seam_tap {
    explicit tap(e2sm_kpm_l2_aggregator& parent_) : parent(parent_) {}
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override;
    e2sm_kpm_l2_aggregator& parent;
  };

  /// [Implementation-defined] How long a record of seam bearer.identity may wait before the aggregator reads it.
  static constexpr std::chrono::milliseconds bearer_identity_tolerated_delay{100};

  std::shared_ptr<seams::seam_drain_worker> worker;
  tap                                       identity_tap{*this};
  tap                                       pdcp_tap{*this};
  unsigned                                  nof_users = 0;

  mutable std::mutex         mutex;
  seams::bearer_identity_map bearers;
  kpm_l2_snapshot            counters;
  /// Class of each DRB of the CU-UP, by <tt>(CU-UP UE index << 8) | DRB ID</tt>. A removed DRB keeps its class, for
  /// the last summaries of its PDCP entities.
  std::map<uint64_t, kpm_drb_class> cu_up_classes;
  kpm_du_drb_classes                du_classes;
};

} // namespace ocudu
