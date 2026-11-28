// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_multi_ric_agent.h"
#include <algorithm>

using namespace ocudu;

/// Provider of the agent of one RIC.
class e2_node_component_config_fanout::view final : public e2_node_component_config_provider
{
public:
  explicit view(e2_node_component_config_fanout& parent_) : parent(parent_) { parent.views.push_back(this); }
  ~view() override
  {
    parent.views.erase(std::remove(parent.views.begin(), parent.views.end(), this), parent.views.end());
  }

  async_task<std::vector<e2_node_component_config>> get_configs() override { return parent.source->get_configs(); }

  // The collection completes once, for every RIC: a later timeout finds it complete.
  void on_timeout() override { parent.source->on_timeout(); }

  void set_update_handler(update_handler handler_) override { on_update = std::move(handler_); }
  void set_removal_handler(removal_handler handler_) override { on_removal = std::move(handler_); }

  update_handler  on_update;
  removal_handler on_removal;

private:
  e2_node_component_config_fanout& parent;
};

e2_node_component_config_fanout::e2_node_component_config_fanout(
    std::unique_ptr<e2_node_component_config_provider> source_) :
  source(std::move(source_))
{
  source->set_update_handler([this](e2_node_component_config cfg, bool is_update) {
    for (view* item : views) {
      if (item->on_update) {
        // The octets are shared, not copied.
        item->on_update(
            e2_node_component_config{
                cfg.interface_type, cfg.request_part.copy(), cfg.response_part.copy(), cfg.component_id},
            is_update);
      }
    }
  });
  source->set_removal_handler([this](e2_node_component_interface_type interface_type, e2_node_component_id id) {
    for (view* item : views) {
      if (item->on_removal) {
        item->on_removal(interface_type, id);
      }
    }
  });
}

e2_node_component_config_fanout::~e2_node_component_config_fanout()
{
  source->set_update_handler({});
  source->set_removal_handler({});
}

std::unique_ptr<e2_node_component_config_provider> e2_node_component_config_fanout::make_view()
{
  return std::make_unique<view>(*this);
}

e2_multi_ric_agent::e2_multi_ric_agent(std::unique_ptr<e2_node_component_config_fanout> fanout_,
                                       std::vector<std::unique_ptr<e2_agent>>           agents_) :
  fanout(std::move(fanout_)), agents(std::move(agents_))
{
  report_error_if_not(not agents.empty(), "An E2 agent of several Near-RT RICs needs at least one");
}

e2_multi_ric_agent::~e2_multi_ric_agent()
{
  agents.clear();
}

void e2_multi_ric_agent::start()
{
  for (auto& agent : agents) {
    agent->start();
  }
}

void e2_multi_ric_agent::stop()
{
  for (auto& agent : agents) {
    agent->stop();
  }
}

bool e2_multi_ric_agent::is_ric_connected() const
{
  return std::any_of(agents.begin(), agents.end(), [](const auto& agent) { return agent->is_ric_connected(); });
}

e2ap_config ocudu::make_ric_config(const e2ap_config& cfg, unsigned index, unsigned nof_rics)
{
  e2ap_config out = cfg;
  out.ric_index   = index;
  if (index < cfg.ric_identities.size()) {
    out.ric_identity = cfg.ric_identities[index];
  }
  if (index < cfg.ric_offers.size()) {
    out.ric_offer = cfg.ric_offers[index];
  }
  // Every RIC of the node has an identity, which the audit names with the RIC index.
  out.ric_identities.resize(std::max<size_t>(nof_rics, out.ric_identities.size()), cfg.ric_identity);
  return out;
}

ocudulog::basic_logger& ocudu::ric_logger(ocudulog::basic_logger& base, unsigned index)
{
  if (index == 0) {
    return base;
  }
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger(fmt::format("{}#{}", base.id(), index));
  ocudulog::basic_levels  level  = ocudulog::basic_levels::none;
  if (base.debug.enabled()) {
    level = ocudulog::basic_levels::debug;
  } else if (base.info.enabled()) {
    level = ocudulog::basic_levels::info;
  } else if (base.warning.enabled()) {
    level = ocudulog::basic_levels::warning;
  } else if (base.error.enabled()) {
    level = ocudulog::basic_levels::error;
  }
  logger.set_level(level);
  return logger;
}
