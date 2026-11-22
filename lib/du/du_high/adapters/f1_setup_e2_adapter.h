// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/du/du_high/du_manager/du_f1_setup_notifier.h"
#include "ocudu/e2/e2_node_component_config_collector.h"
#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include <memory>

namespace ocudu::odu {

/// Adapter that forwards F1 setup completion to the E2 node-component-config collector.
class f1_setup_e2_adapter final : public du_f1_setup_complete_notifier
{
public:
  explicit f1_setup_e2_adapter(e2_node_component_config_collector&       collector_,
                               std::shared_ptr<e2sm_rc_node_info_source> node_info_ = nullptr) :
    collector(collector_), node_info(std::move(node_info_))
  {
  }

  void on_f1_setup_complete(byte_buffer req, byte_buffer resp, gnb_du_id_t gnb_du_id) override
  {
    if (node_info != nullptr) {
      node_info->update_from_f1_setup_request(req);
    }
    collector.deliver(
        e2_node_component_interface_type::f1, std::move(req), std::move(resp), e2_node_component_id{gnb_du_id});
  }

  void on_f1_connection_lost(gnb_du_id_t gnb_du_id) override
  {
    collector.remove(e2_node_component_interface_type::f1, e2_node_component_id{gnb_du_id});
  }

private:
  e2_node_component_config_collector& collector;
  /// Served cells that E2SM-RC reports, or null.
  std::shared_ptr<e2sm_rc_node_info_source> node_info;
};

} // namespace ocudu::odu
