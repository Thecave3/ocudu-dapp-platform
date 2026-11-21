// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include "ocudu/support/executors/task_executor.h"
#include <map>
#include <memory>

namespace ocudu {
class e2sm_rc_impl : public e2sm_interface
{
public:
  e2sm_rc_impl(ocudulog::basic_logger& logger_, e2sm_handler& e2sm_packer_);

  e2sm_handler& get_e2sm_packer() override;

  bool action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action) override;

  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const ocudu::byte_buffer& action_definition) override;
  e2sm_control_service*                get_e2sm_control_service(const e2sm_ric_control_request& request) override;

  bool add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service) override;

  bool has_ordered_controls() const override { return slot_controls; }

  /// Sets whether the controls of the function wait for the scheduler, as those of the DU do.
  void set_slot_controls(bool value) { slot_controls = value; }

  bool action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action,
                        const ocudu::byte_buffer&                        event_trigger_definition) override;
  std::unique_ptr<e2sm_report_service>
  get_e2sm_report_service(const ocudu::byte_buffer& action_definition,
                          const ocudu::byte_buffer& event_trigger_definition) override;

  /// Sets the core of the REPORT services and the executor from which their indications leave.
  void set_report_core(std::shared_ptr<ran_functions::ran_function_core> core, task_executor& e2_exec);
  /// Serves REPORT style 3, E2 Node Information, of the cells of a source, sending from the given executor.
  void set_node_info_source(std::shared_ptr<e2sm_rc_node_info_source> source, task_executor& exec);

  /// Serves the E2 Node Information query from the source of REPORT style 3.
  void set_node_info_query(bool value) { node_info_query = value; }

  bool serves_queries() const override;
  void handle_ric_query(span<const uint8_t>   header,
                        span<const uint8_t>   definition,
                        e2sm_query_completion on_answer) override;

private:
  std::shared_ptr<ran_functions::ran_function_core>         report_core;
  task_executor*                                            report_exec = nullptr;
  ocudulog::basic_logger&                                   logger;
  e2sm_handler&                                             e2sm_packer;
  std::map<uint32_t, std::unique_ptr<e2sm_control_service>> control_services;
  /// True if the controls wait for the slot that they target.
  bool slot_controls = false;
  /// Source and executor of REPORT style 3, or null.
  std::shared_ptr<e2sm_rc_node_info_source> node_info;
  task_executor*                            node_info_exec = nullptr;
  /// True if the E2 Node Information query is served.
  bool node_info_query = false;
};
} // namespace ocudu
