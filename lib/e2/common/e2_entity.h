// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2_bulk_link.h"
#include "e2_ric_authority.h"
#include "ocudu/e2/e2_agent_dependencies.h"
#include "ocudu/e2/e2_node_component_config_provider.h"
#include "ocudu/e2/e2ap_config.h"
#include "ocudu/e2/e2sm/e2sm_manager.h"
#include "ocudu/e2/subscription/e2_subscription.h"
#include "ocudu/support/async/fifo_async_task_scheduler.h"
#include "ocudu/support/timers.h"
#include <atomic>

namespace ocudu {

/// Wrapper for the E2 interface that puts function calls into its own task executor
class e2_entity final : public e2_agent, public e2sm_ran_function_update_notifier
{
public:
  e2_entity(const e2ap_config& cfg_, e2_agent_dependencies dependencies);
  ~e2_entity() override;

  // E2 Agent interface.
  void          start() override;
  void          stop() override;
  e2_interface& get_e2_interface() override { return *e2ap; }
  bool          is_ric_connected() const override { return ric_connected.load(); }

  void on_e2_disconnection() override;

  // See interface for documentation.
  void on_ran_function_definition_update(const std::string& oid) override;

  // See interface for documentation.
  void on_e2_removal_by_ric() override;

  // See interface for documentation.
  void on_ric_service_query(const std::vector<e2_ran_function_id_revision>& accepted) override;

private:
  /// Resolves the authority of the Near-RT RIC from the configuration.
  void resolve_ric_authority();

  async_task<void> disconnect_ric();
  /// Sends an E2 Node Configuration Update of a node component configuration that changed after the E2 Setup.
  void on_node_component_config_change(e2_node_component_config cfg, bool is_update);
  /// Sends an E2 Node Configuration Update of a node component that is gone after the E2 Setup.
  void on_node_component_removal(e2_node_component_interface_type interface_type, e2_node_component_id id);
  /// Tells the service models that what the RIC held through its controls returns to the node.
  void release_ric_controls();
  /// Builds the RIC Service Update of the differences between the RAN functions of the node and those that the RIC
  /// has accepted.
  e2_ric_service_update_message make_service_update(const std::vector<e2_ran_function_id_revision>& accepted);
  void                          reconnect_to_ric();

  ocudulog::basic_logger& logger;
  const e2ap_config       cfg;

  // Handler for E2AP tasks.
  task_executor&            task_exec;
  timer_factory             timers;
  fifo_async_task_scheduler main_ctrl_loop;

  // Timeout timer that triggers on_timeout() on the aggregator, ensuring the setup coroutine does not block
  // indefinitely if interface-setup bytes are delayed or missing.
  unique_timer                                       node_cfg_timeout;
  std::unique_ptr<e2_node_component_config_provider> node_component_config_provider;

  /// Link to the bulk plane of the node. It outlives the subscriptions and the E2 interface that use it.
  std::unique_ptr<e2_bulk_link>              bulk_link         = nullptr;
  std::unique_ptr<e2sm_manager>              e2sm_mngr         = nullptr;
  std::unique_ptr<e2_subscription_manager>   subscription_mngr = nullptr;
  std::unique_ptr<e2_interface>              e2ap              = nullptr;
  std::vector<std::unique_ptr<e2sm_handler>> e2sm_handlers;

  // Set to true by stop() before the disconnect coroutine is dispatched.
  // Both ric_connection_setup_routine and ric_reconnection_routine check this flag at
  // each loop iteration to exit promptly when stop() is called.
  std::atomic<bool> stopped{false};

  // Set to true once E2 Setup succeeds; cleared on disconnection.
  // Used to decide whether to send E2 REMOVAL REQUEST during graceful shutdown.
  std::atomic<bool> ric_connected{false};

  /// Authority of the Near-RT RIC over the RAN functions of the node.
  e2_ric_authority ric_authority;

  /// RAN functions of the node, as identifier and OID.
  std::vector<std::pair<uint16_t, std::string>> node_ran_functions;

  /// OIDs of the RAN functions whose RIC Service Update is scheduled and has not started.
  std::vector<std::string> scheduled_service_updates;
};

} // namespace ocudu
