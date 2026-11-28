// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief E2 agent of a node that connects to several Near-RT RICs.
///
/// The node runs one agent per RIC: its own TNL association, E2 Setup, subscriptions, role, transmit queue and
/// counters. The agents share the RAN function cores, whose reports fan out to the subscribers of every RIC, and
/// the node component configurations of the node.

#pragma once

#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_node_component_config_provider.h"
#include "ocudu/e2/e2ap_config.h"
#include <memory>
#include <vector>

namespace ocudu {

/// \brief Shares the node component configurations of the node among the agents of several Near-RT RICs.
///
/// Each agent gets a view. Every view waits for the same collection, and every view receives every update and
/// removal after the first E2 Setup, so that each RIC is told of them over its own association. Every method runs on
/// the E2 executor.
class e2_node_component_config_fanout
{
public:
  explicit e2_node_component_config_fanout(std::unique_ptr<e2_node_component_config_provider> source_);
  ~e2_node_component_config_fanout();

  /// Returns a provider for the agent of one RIC. The fanout outlives it.
  std::unique_ptr<e2_node_component_config_provider> make_view();

private:
  class view;

  std::unique_ptr<e2_node_component_config_provider> source;
  std::vector<view*>                                 views;
};

/// \brief E2 agent of several Near-RT RICs: one agent per RIC, started and stopped together.
class e2_multi_ric_agent final : public e2_agent
{
public:
  e2_multi_ric_agent(std::unique_ptr<e2_node_component_config_fanout> fanout_,
                     std::vector<std::unique_ptr<e2_agent>>           agents_);
  ~e2_multi_ric_agent() override;

  /// The E2 interface of the first RIC. The interface of the others is that of \c ric_agent().
  e2_interface& get_e2_interface() override { return agents.front()->get_e2_interface(); }
  void          start() override;
  void          stop() override;
  bool          is_ric_connected() const override;
  unsigned      nof_rics() const override { return static_cast<unsigned>(agents.size()); }
  e2_agent&     ric_agent(unsigned index) override { return *agents.at(index); }

  /// Each RIC has its own association: the agent of each RIC handles its own loss.
  void on_e2_disconnection() override {}

private:
  /// Destroyed after the agents, which hold its views.
  std::unique_ptr<e2_node_component_config_fanout> fanout;
  std::vector<std::unique_ptr<e2_agent>>           agents;
};

/// Returns the configuration of the agent of the Near-RT RIC of the given index among \c nof_rics RICs.
e2ap_config make_ric_config(const e2ap_config& cfg, unsigned index, unsigned nof_rics);

/// \brief Returns the logger of the agent of the Near-RT RIC of the given index.
///
/// The first RIC logs with the given logger. Another RIC logs with a logger named after it and the RIC index, at the
/// level of the given logger.
ocudulog::basic_logger& ric_logger(ocudulog::basic_logger& base, unsigned index);

} // namespace ocudu
