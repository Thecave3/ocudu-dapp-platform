// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/scheduler/config/scheduler_expert_config.h"
#include "ocudu/scheduler/scheduler_configurator.h"
#include <memory>

namespace ocudu {

class scheduler_dapp_hook_provider;
class slot_control_plane;

/// \brief Configuration used to create a scheduler instance.
struct scheduler_config {
  const scheduler_expert_config&                expert_params;
  sched_configuration_notifier&                 config_notifier;
  std::shared_ptr<scheduler_dapp_hook_provider> dapp_hooks;
  /// Slot control plane shared with the consumers of the slot clock, snapshots and mailbox. The scheduler creates a
  /// private one if it is null.
  std::shared_ptr<slot_control_plane> slot_control;
};

} // namespace ocudu
