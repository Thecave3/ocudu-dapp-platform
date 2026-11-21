// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/instrumentation/seams/seam_records.h"
#include <map>
#include <optional>
#include <unordered_map>

namespace ocudu {
namespace seams {

/// \brief Join of the DRBs of the CU-UP with those of the DU, built from the records of seam \c bearer.identity.
///
/// The CU-UP and the DU name a DRB by the F1-U UL GTP-TEID that the CU-UP allocates. The join holds only in a process
/// that hosts both, and only for the DRBs set up while the seam was armed. Not thread-safe.
class bearer_identity_map
{
public:
  /// DRB as the DU knows it.
  struct du_bearer {
    uint16_t du_ue_index;
    uint8_t  lcid;
    uint8_t  drb_id;
  };

  /// Applies one record of seam \c bearer.identity.
  void on_record(const bearer_identity_record& r)
  {
    if (r.source == bearer_identity_record::source_cu_up) {
      const uint64_t key = cu_up_key(r.ue_index, r.drb_id);
      if (r.event == bearer_identity_record::event_removal) {
        cu_up.erase(key);
      } else {
        cu_up[key] = r.f1u_ul_teid;
      }
      return;
    }
    if (r.event == bearer_identity_record::event_removal) {
      auto it = du.find(r.f1u_ul_teid);
      if (it != du.end() and it->second.du_ue_index == r.ue_index and it->second.drb_id == r.drb_id) {
        du.erase(it);
      }
      return;
    }
    du[r.f1u_ul_teid] = du_bearer{static_cast<uint16_t>(r.ue_index), r.lcid, r.drb_id};
  }

  /// Returns the DRB of the DU that carries a DRB of the CU-UP, if both sides reported it.
  std::optional<du_bearer> find(uint32_t cu_up_ue_index, uint8_t drb_id) const
  {
    auto it = cu_up.find(cu_up_key(cu_up_ue_index, drb_id));
    if (it == cu_up.end()) {
      return std::nullopt;
    }
    auto du_it = du.find(it->second);
    if (du_it == du.end()) {
      return std::nullopt;
    }
    return du_it->second;
  }

  /// Number of DRBs known to the CU-UP side and to the DU side.
  size_t nof_cu_up_bearers() const { return cu_up.size(); }
  size_t nof_du_bearers() const { return du.size(); }

private:
  static uint64_t cu_up_key(uint32_t ue_index, uint8_t drb_id) { return (uint64_t{ue_index} << 8U) | drb_id; }

  /// F1-U UL TEID of each DRB of the CU-UP, by CU-UP UE index and DRB.
  std::map<uint64_t, uint32_t> cu_up;
  /// DRB of the DU of each F1-U UL TEID.
  std::unordered_map<uint32_t, du_bearer> du;
};

} // namespace seams
} // namespace ocudu
