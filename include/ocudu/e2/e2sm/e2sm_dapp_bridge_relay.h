// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include <memory>
#include <mutex>

namespace ocudu {

/// \brief E3 side of E2SM-DAPP for an E2 agent that is created before the E3 agent of its node.
///
/// Until the E3 side is attached, the relay answers as a node without dApps. Attaching and detaching tell the
/// observers that the dApp set changed.
///
/// The observers are told with the lock of the relay held, so that an observer removed meanwhile is never called. An
/// observer must therefore not call back into the relay from \c on_dapp_set_changed: it defers the work instead, as the
/// E2SM-DAPP service does on the E2 executor.
class e2sm_dapp_e3_bridge_relay final : public e2sm_dapp_e3_bridge
{
public:
  /// Attaches the E3 side that the relay forwards to, in place of a previous one.
  void attach(std::shared_ptr<e2sm_dapp_e3_bridge> target_);

  /// Detaches the E3 side.
  void detach();

  // See interface for documentation.
  void                                   add_observer(e2sm_dapp_e3_observer& observer) override;
  void                                   remove_observer(e2sm_dapp_e3_observer& observer) override;
  std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() override;
  void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) override;

private:
  void set_target(std::shared_ptr<e2sm_dapp_e3_bridge> new_target);

  std::mutex                           mutex;
  std::shared_ptr<e2sm_dapp_e3_bridge> target;
  std::vector<e2sm_dapp_e3_observer*>  observers;
};

} // namespace ocudu
