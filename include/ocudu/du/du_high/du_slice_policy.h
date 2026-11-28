// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/du/du_cell_config.h"
#include "ocudu/du/du_high/du_manager/du_configurator.h"
#include "ocudu/ran/band_helper.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"

namespace ocudu {
namespace odu {

/// Returns the cells of a DU as the slice policy core needs them: index, identity and downlink RBs.
inline std::vector<ran_functions::slice_policy_cell> make_slice_policy_cells(span<const du_cell_config> cells)
{
  std::vector<ran_functions::slice_policy_cell> result;
  for (unsigned i = 0, e = cells.size(); i != e; ++i) {
    ran_functions::slice_policy_cell cell;
    cell.cell_index = to_du_cell_index(i);
    cell.nr_cgi     = cells[i].nr_cgi;
    cell.nof_prbs   = static_cast<uint16_t>(
        band_helper::get_n_rbs_from_bw(cells[i].ran.dl_carrier.carrier_bw,
                                       cells[i].ran.dl_cfg_common.init_dl_bwp.generic_params.scs,
                                       band_helper::get_freq_range(cells[i].ran.dl_carrier.band)));
    for (const slice_rrm_policy_config& member : cells[i].rrm_policy_members) {
      cell.configured.push_back({member.rrc_member, member.rbs});
    }
    result.push_back(cell);
  }
  return result;
}

/// Stored slice configuration of a DU, as its DU manager keeps it.
class du_slice_policy_store final : public ran_functions::slice_policy_store
{
public:
  explicit du_slice_policy_store(du_configurator& configurator_) : configurator(configurator_) {}

  void commit(du_cell_index_t cell_index, const std::vector<ran_functions::slice_policy_limits>& limits) override
  {
    configurator.handle_rrm_policy_commit(cell_index, limits);
  }

  std::vector<ran_functions::slice_policy_limits> read(du_cell_index_t cell_index) override
  {
    return configurator.get_rrm_policies(cell_index);
  }

private:
  du_configurator& configurator;
};

} // namespace odu
} // namespace ocudu
