// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/du/du_high/du_manager/du_param_report_notifier.h"
#include <string>
#include <vector>

namespace ocudu {

/// Level of a RAN Configuration Structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.2.
enum class e2sm_ccc_cfg_level { node, cell };

/// Provider of the RAN Configuration Structures that the E2 node holds.
class e2sm_ccc_cfg_provider
{
public:
  virtual ~e2sm_ccc_cfg_provider() = default;

  /// Returns the names of the RAN Configuration Structures of a level that the E2 node holds.
  virtual std::vector<std::string> get_supported_cfg_structure_names(e2sm_ccc_cfg_level level) = 0;

  /// Returns the names of the attributes of a RAN Configuration Structure that the E2 node holds.
  virtual std::vector<std::string> get_supported_attribute_names(const std::string& cfg_structure_name) = 0;

  /// Returns the global IDs of the cells of the E2 node.
  virtual std::vector<asn1::e2sm_ccc::cell_global_id_c> get_cells() = 0;

  /// \brief Gets the instances of a cell-level RAN Configuration Structure.
  /// \param[in] cell Global ID of the cell.
  /// \param[in] cfg_structure_name Name of the structure.
  /// \param[out] values Instances of the structure in the cell, with the attributes that the E2 node holds.
  /// \return True if the cell holds at least one instance of the structure.
  virtual bool get_cell_cfg_structures(const asn1::e2sm_ccc::cell_global_id_c&                    cell,
                                       const std::string&                                         cfg_structure_name,
                                       std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values) = 0;
};

/// Provider of the RAN Configuration Structures of a DU, which takes them from the parameters that the DU notifies.
class e2sm_ccc_du_cfg_provider : public e2sm_ccc_cfg_provider, public odu::du_param_report_notifier
{};

} // namespace ocudu
