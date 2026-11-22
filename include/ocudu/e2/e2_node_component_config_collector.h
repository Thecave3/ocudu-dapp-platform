// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2_node_component_config_provider.h"
#include "ocudu/support/async/manual_event.h"
#include "ocudu/support/executors/task_executor.h"
#include <vector>

namespace ocudu {

/// Aggregates node-component-config pairs from one or more protocol setup procedures.
///
/// - Owns the manual_event used internally to signal completion.
/// - Counts expected pairs (across all protocol types); fires the event once all arrive.
/// - If on_timeout() is called first, fires with whatever partial set was collected.
/// - All methods that touch internal state must be called from the E2 executor thread.
class e2_node_component_config_collector : public e2_node_component_config_provider
{
public:
  /// \param e2_exec_        E2 task executor: deliver() dispatches to this before touching state.
  /// \param total_expected_ Total number of req/resp pairs expected (across all protocols).
  e2_node_component_config_collector(task_executor& e2_exec_, size_t total_expected_);

  async_task<std::vector<e2_node_component_config>> get_configs() override;
  void                                              on_timeout() override;
  void                                              set_update_handler(update_handler handler_) override;
  void                                              set_removal_handler(removal_handler handler_) override;

  /// \brief Called by protocol adapters (from any thread); dispatches to e2_exec before storing.
  ///
  /// A configuration delivered after the collection completed replaces the configuration of the same component, or
  /// adds the component, for later E2 Setups, and goes to the update handler.
  /// \param iface_type    Protocol interface that completed setup.
  /// \param req           Packed setup-request PDU bytes.
  /// \param resp          Packed setup-response PDU bytes.
  /// \param component_id  Typed protocol-specific identifier; defaults to monostate (not set).
  void deliver(e2_node_component_interface_type iface_type,
               byte_buffer                      req,
               byte_buffer                      resp,
               e2_node_component_id             component_id = {});

  /// \brief Called by protocol adapters (from any thread) when a node component is gone: the TNL association of an F1,
  /// E1, NG or Xn interface was removed or lost. Dispatches to e2_exec before touching state.
  ///
  /// The configuration of the component is no longer part of later E2 Setups. After the first E2 Setup the removal
  /// goes to the removal handler, which sends it in an E2 Node Configuration Update. A component that the collector
  /// does not know is ignored.
  void remove(e2_node_component_interface_type iface_type, e2_node_component_id component_id);

private:
  task_executor& e2_exec;
  size_t         expected;

  /// Stores a configuration delivered after the collection completed.
  void handle_late_config(e2_node_component_config cfg);

  // Only accessed on e2_exec thread.
  std::vector<e2_node_component_config>               collected;
  /// Configurations in force, one per component.
  std::vector<e2_node_component_config>               current;
  update_handler                                      handler;
  removal_handler                                     on_removal;
  manual_event<std::vector<e2_node_component_config>> event;
};

} // namespace ocudu
