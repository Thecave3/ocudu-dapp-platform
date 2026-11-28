// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_cfg_provider_view.h"
#include "e2sm_ccc_cfg_defs.h"
#include "e2sm_ccc_utils.h"
#include <algorithm>

using namespace ocudu;

namespace {

bool is_rrm_policy_ratio(std::string_view name)
{
  return is_same_e2sm_ccc_name(name, E2SM_CCC_RRM_POLICY_RATIO_NAME);
}

class e2sm_ccc_rrm_policy_ratio_view final : public e2sm_ccc_cfg_provider
{
public:
  explicit e2sm_ccc_rrm_policy_ratio_view(e2sm_ccc_cfg_provider& base_) : base(base_) {}

  std::vector<std::string> get_supported_cfg_structure_names(e2sm_ccc_cfg_level level) override
  {
    std::vector<std::string> names = base.get_supported_cfg_structure_names(level);
    names.erase(std::remove_if(
                    names.begin(), names.end(), [](const std::string& name) { return not is_rrm_policy_ratio(name); }),
                names.end());
    return names;
  }

  std::vector<std::string> get_supported_attribute_names(const std::string& cfg_structure_name) override
  {
    if (not is_rrm_policy_ratio(cfg_structure_name)) {
      return {};
    }
    return base.get_supported_attribute_names(cfg_structure_name);
  }

  std::vector<asn1::e2sm_ccc::cell_global_id_c> get_cells() override { return base.get_cells(); }

  bool get_cell_cfg_structures(const asn1::e2sm_ccc::cell_global_id_c&                    cell,
                               const std::string&                                         cfg_structure_name,
                               std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values) override
  {
    if (not is_rrm_policy_ratio(cfg_structure_name)) {
      values.clear();
      return false;
    }
    return base.get_cell_cfg_structures(cell, cfg_structure_name, values);
  }

  bool get_node_cfg_structures(const std::string&                                         cfg_structure_name,
                               std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values) override
  {
    // O-GNBDUFunction is a structure that the node builds from the parameters of the DU, as the cell-level ones.
    values.clear();
    return false;
  }

  // The changes that the base reports are those of the structures that it builds from the parameters of the DU; the
  // changes of O-RRMPolicyRatio come from the slice policy core.
  uint64_t add_change_listener(e2sm_ccc_cfg_change_listener listener) override { return 0; }

  uint64_t add_definition_change_listener(std::function<void()> listener) override
  {
    return base.add_definition_change_listener(std::move(listener));
  }

  void remove_definition_change_listener(uint64_t listener_id) override
  {
    base.remove_definition_change_listener(listener_id);
  }

private:
  e2sm_ccc_cfg_provider& base;
};

} // namespace

std::unique_ptr<e2sm_ccc_cfg_provider> ocudu::create_e2sm_ccc_rrm_policy_ratio_view(e2sm_ccc_cfg_provider& base)
{
  return std::make_unique<e2sm_ccc_rrm_policy_ratio_view>(base);
}
