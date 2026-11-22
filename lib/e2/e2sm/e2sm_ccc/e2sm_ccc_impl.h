// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_ccc_report_service.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include <map>

namespace ocudu {
class e2sm_ccc_impl : public e2sm_interface
{
public:
  /// \brief Creates the service model, which reports the RAN Configuration Structures of a provider, if any.
  ///
  /// The service model uses \c owned_cfg_provider_ when it is given one, a view of the provider of the node for the
  /// Near-RT RIC of the agent; otherwise \c cfg_provider_, which outlives it.
  e2sm_ccc_impl(ocudulog::basic_logger&                logger_,
                e2sm_handler&                          e2sm_packer_,
                e2sm_ccc_cfg_provider*                 cfg_provider_       = nullptr,
                std::unique_ptr<e2sm_ccc_cfg_provider> owned_cfg_provider_ = nullptr);

  /// Stops the provider from calling the receiver of the RAN Function Definition updates, which goes with this object.
  ~e2sm_ccc_impl() override;

  e2sm_handler& get_e2sm_packer() override;

  bool action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action) override;

  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const ocudu::byte_buffer& action_definition) override;

  bool action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action,
                        const ocudu::byte_buffer&                        event_trigger_definition) override;
  std::unique_ptr<e2sm_report_service>
  get_e2sm_report_service(const ocudu::byte_buffer& action_definition,
                          const ocudu::byte_buffer& event_trigger_definition) override;

  /// Sets the source of the REPORT service. Without one the module serves no REPORT.
  void                                 set_report_source(e2sm_ccc_report_source source);
  e2sm_control_service*                get_e2sm_control_service(const e2sm_ric_control_request& request) override;

  bool add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service) override;

  /// The controls of the function run in order, beside the procedures of the agent.
  bool has_ordered_controls() const override { return ordered_controls; }
  /// Sets whether the controls of the function run in order beside the procedures of the agent.
  void set_ordered_controls(bool value) { ordered_controls = value; }

  // See interface for documentation.
  void set_ran_function_update_notifier(e2sm_ran_function_update_notifier* notifier) override;

private:
  /// Checks if the provider holds the cells, structures and attributes that an action definition asks for.
  bool can_report(const asn1::e2sm_ccc::ric_action_definition_s& definition) const;
  /// Checks if the provider holds the node-level structures and attributes that an action definition asks for.
  bool can_report_node(const asn1::e2sm_ccc::ric_action_definition_s& definition) const;
  /// Reads the event trigger and the action definition of a REPORT upon change, or gives the reason in \c detail.
  std::optional<e2sm_ccc_report_request> read_change_request(const byte_buffer& action_definition,
                                                             const byte_buffer& event_trigger_definition,
                                                             std::string&       detail) const;
  /// Returns the cells of the slice policy core of the REPORT upon change, if any.
  std::vector<ran_functions::slice_policy_cell> core_cells() const;

  ocudulog::basic_logger&                                   logger;
  e2sm_handler&                                             e2sm_packer;
  /// Provider that the service model owns, if any.
  std::unique_ptr<e2sm_ccc_cfg_provider>                    owned_cfg_provider;
  e2sm_ccc_cfg_provider*                                    cfg_provider;
  /// Identifier of the receiver of the changes of the definition at the provider, zero without one.
  uint64_t                                                  definition_listener_id = 0;
  std::map<uint32_t, std::unique_ptr<e2sm_control_service>> control_services;
  std::optional<e2sm_ccc_report_source>                     report_source;
  bool                                                      ordered_controls = false;
};

} // namespace ocudu
