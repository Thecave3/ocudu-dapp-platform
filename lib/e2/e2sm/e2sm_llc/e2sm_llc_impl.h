// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_llc_asn1_packer.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/support/executors/task_executor.h"

namespace ocudu {

/// \brief E2SM-LLC service model: the E2 adapter of the Lower Layers Control core.
///
/// It serves the REPORT services that the core offers and, when the node gives the Near-RT RIC the authority, the
/// CONTROL services that the core executes.
class e2sm_llc_impl final : public e2sm_interface
{
public:
  /// Controller of the first Near-RT RIC of the node, as the core knows it: the owner of the logical channels that it
  /// delegates.
  static constexpr uint64_t ric_controller = 1;

  /// \brief Returns the controller of the Near-RT RIC of the given index among the RICs of the node.
  ///
  /// The controllers of the E3 agent lie at 2^32 and above: the two never meet.
  static constexpr uint64_t controller_of(unsigned ric_index) { return ric_controller + ric_index; }

  e2sm_llc_impl(ocudulog::basic_logger&           logger_,
                e2sm_llc_asn1_packer&             packer_,
                std::shared_ptr<llc::llc_service> service_,
                task_executor&                    e2_exec_,
                bool                              control_enabled_ = false,
                unsigned                          ric_index_       = 0);

  // See interface for documentation.
  e2sm_handler& get_e2sm_packer() override;
  bool          action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action) override;
  bool          action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action,
                                 const byte_buffer&                               event_trigger_definition) override;
  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const byte_buffer& action_definition) override;
  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const byte_buffer& action_definition,
                                                               const byte_buffer& event_trigger_definition) override;
  bool                  add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service) override;
  e2sm_control_service* get_e2sm_control_service(const e2sm_ric_control_request& req) override;
  /// Without the authority over the scheduler the function serves no control.
  bool serves_controls() const override { return control_service != nullptr; }
  bool has_concurrent_controls() const override { return control_service != nullptr; }
  void on_ric_disconnected() override;

private:
  ocudulog::basic_logger&           logger;
  e2sm_llc_asn1_packer&             packer;
  std::shared_ptr<llc::llc_service> service;
  task_executor&                    e2_exec;
  /// Control service of the function, or nullptr when the function accepts no control.
  std::unique_ptr<e2sm_control_service> control_service;
  /// Index of the Near-RT RIC of the agent.
  const unsigned ric_index;
};

} // namespace ocudu
