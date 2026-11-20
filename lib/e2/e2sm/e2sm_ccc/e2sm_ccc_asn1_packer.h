// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include <optional>
#include <vector>

namespace ocudu {

class e2sm_ccc_asn1_packer : public e2sm_handler
{
public:
  static const std::string short_name;
  static const std::string oid;
  static const std::string func_description;
  static const uint32_t    ran_func_id;
  static const uint32_t    revision;

  /// Creates the packer of a RAN function whose definition announces the cells of a provider, if any.
  explicit e2sm_ccc_asn1_packer(e2sm_ccc_cfg_provider* cfg_provider_ = nullptr);

  /// Receive populated ASN1 struct that needs to be unpacked and forwarded.
  e2sm_action_definition   handle_packed_e2sm_action_definition(const byte_buffer& action_definition) override;
  e2sm_ric_control_request handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req) override;
  e2_ric_control_response  pack_ric_control_response(const e2sm_ric_control_response& e2sm_response) override;

  e2sm_event_trigger_definition
  handle_packed_event_trigger_definition(const byte_buffer& event_trigger_definition) override;

  asn1::unbounded_octstring<true> pack_ran_function_description() override;

  bool add_e2sm_control_service(e2sm_control_service* control_service);

  /// Announces CONTROL Service Style 2 for an attribute of a cell-level structure other than O-RRMPolicyRatio.
  void add_controllable_attribute(const std::string& cfg_structure_name, const std::string& attribute_name);

  /// \brief Returns the revision of the RAN Function Definition.
  ///
  /// The revision counts the changes of the definition that the packer packed since its creation.
  uint16_t get_ran_function_revision() override { return definition_revision; }

  /// \brief Sets the cells of the DU, and whether REPORT style 2 is served for them.
  ///
  /// With at least one cell the definition names these cells instead of a placeholder. With \c reported, the event
  /// triggers of a cell-level configuration change are admitted and advertised.
  void set_report_cells(std::vector<ran_functions::slice_policy_cell> cells, bool reported = true);

private:
  /// Handles an event trigger definition of Event Trigger Style 1, upon a configuration change.
  e2sm_event_trigger_definition handle_change_event_trigger_definition(const byte_buffer& event_trigger_definition);

  /// Returns a cell-level RAN Configuration Structure with the services that each of its attributes supports.
  asn1::e2sm_ccc::ran_cfg_structure_s make_cell_level_cfg_structure(const std::string&              name,
                                                                    const std::vector<std::string>& attributes) const;

  /// Returns a node-level RAN Configuration Structure with the services that each of its attributes supports.
  asn1::e2sm_ccc::ran_cfg_structure_s make_node_level_cfg_structure(const std::string&              name,
                                                                    const std::vector<std::string>& attributes) const;

  ocudulog::basic_logger&                   logger;
  std::map<uint32_t, e2sm_control_service*> control_services;
  /// Cells of the DU, or none when they are not known.
  std::optional<std::vector<ran_functions::slice_policy_cell>> report_cells;
  /// Whether REPORT style 2 is served for the cells.
  bool reported = false;
  e2sm_ccc_cfg_provider*                    cfg_provider;
  /// Attributes of cell-level structures that CONTROL writes, besides those of O-RRMPolicyRatio, by structure.
  std::map<std::string, std::vector<std::string>> controllable_attributes;
  /// Last packed definition, and its revision.
  std::string last_definition;
  uint16_t    definition_revision = 0;
};

} // namespace ocudu
