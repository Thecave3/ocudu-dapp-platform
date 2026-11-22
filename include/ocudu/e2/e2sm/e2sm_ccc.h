// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/du/du_high/du_manager/du_param_report_notifier.h"
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

/// Level of a RAN Configuration Structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 8.2.
enum class e2sm_ccc_cfg_level { node, cell };


/// Change of an instance of a RAN Configuration Structure, as per O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, Section 9.2.1.4.
struct e2sm_ccc_cfg_change {
  enum class type_t { modification, addition, deletion };

  /// Cell of the instance, or none for a node-level structure.
  std::optional<asn1::e2sm_ccc::cell_global_id_c> cell;
  /// Name of the structure.
  std::string cfg_structure_name;
  type_t      type = type_t::modification;
  /// Values before the change. Absent for an addition.
  std::optional<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c> old_values;
  /// Values after the change. Absent for a deletion.
  std::optional<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c> new_values;
  /// Names of the attributes whose values differ, as the JSON schema spells them.
  std::vector<std::string> changed_attributes;
};

/// Receiver of the changes of the RAN Configuration Structures of the E2 node, called from the E2 executor.
using e2sm_ccc_cfg_change_listener = std::function<void(const std::vector<e2sm_ccc_cfg_change>&)>;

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

  /// \brief Gets the instances of a node-level RAN Configuration Structure.
  /// \return True if the E2 node holds at least one instance of the structure.
  virtual bool get_node_cfg_structures(const std::string&                                         cfg_structure_name,
                                       std::vector<asn1::e2sm_ccc::e2sm_ccc_ran_cfg_structure_c>& values)
  {
    return false;
  }

  /// \brief Adds a receiver of the changes of the structures that the provider builds from the parameters of the node.
  ///
  /// The changes of O-RRMPolicyRatio come from the slice policy core and are not given to the receiver.
  /// \return Identifier of the receiver, or zero if the provider reports no change.
  virtual uint64_t add_change_listener(e2sm_ccc_cfg_change_listener listener) { return 0; }

  /// Removes a receiver of the changes.
  virtual void remove_change_listener(uint64_t listener_id) {}

  /// \brief Adds a receiver of the changes of the cells or of the structures that the E2 node holds, which change the
  /// RAN Function Definition. It is called from the E2 executor.
  ///
  /// The agent of each Near-RT RIC adds its own.
  /// \return Identifier of the receiver, or zero if the provider reports no change of the definition.
  virtual uint64_t add_definition_change_listener(std::function<void()> listener) { return 0; }

  /// Removes a receiver of the changes of the definition. Once it returns, the receiver is not called any more.
  virtual void remove_definition_change_listener(uint64_t listener_id) {}
};

/// Provider of the RAN Configuration Structures of a DU, which takes them from the parameters that the DU notifies.
class e2sm_ccc_du_cfg_provider : public e2sm_ccc_cfg_provider, public odu::du_param_report_notifier
{};

} // namespace ocudu
