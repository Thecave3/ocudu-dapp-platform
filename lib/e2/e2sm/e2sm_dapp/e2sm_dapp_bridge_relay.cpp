// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2sm/e2sm_dapp_bridge_relay.h"
#include <algorithm>

using namespace ocudu;

void e2sm_dapp_e3_bridge_relay::attach(std::shared_ptr<e2sm_dapp_e3_bridge> target_)
{
  set_target(std::move(target_));
}

void e2sm_dapp_e3_bridge_relay::detach()
{
  set_target(nullptr);
}

void e2sm_dapp_e3_bridge_relay::set_target(std::shared_ptr<e2sm_dapp_e3_bridge> new_target)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (target != nullptr) {
    for (e2sm_dapp_e3_observer* observer : observers) {
      target->remove_observer(*observer);
    }
  }
  target = std::move(new_target);
  for (e2sm_dapp_e3_observer* observer : observers) {
    if (target != nullptr) {
      target->add_observer(*observer);
    }
    // The dApps that the observer sees are those of the new E3 side.
    observer->on_dapp_set_changed();
  }
}

void e2sm_dapp_e3_bridge_relay::add_observer(e2sm_dapp_e3_observer& observer)
{
  std::lock_guard<std::mutex> lock(mutex);
  observers.push_back(&observer);
  if (target != nullptr) {
    target->add_observer(observer);
  }
}

void e2sm_dapp_e3_bridge_relay::remove_observer(e2sm_dapp_e3_observer& observer)
{
  std::lock_guard<std::mutex> lock(mutex);
  observers.erase(std::remove(observers.begin(), observers.end(), &observer), observers.end());
  if (target != nullptr) {
    target->remove_observer(observer);
  }
}

std::vector<e2sm_dapp_e3_subscription> e2sm_dapp_e3_bridge_relay::get_dapp_subscriptions()
{
  std::shared_ptr<e2sm_dapp_e3_bridge> current;
  {
    std::lock_guard<std::mutex> lock(mutex);
    current = target;
  }
  return current != nullptr ? current->get_dapp_subscriptions() : std::vector<e2sm_dapp_e3_subscription>{};
}

void e2sm_dapp_e3_bridge_relay::send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete)
{
  std::shared_ptr<e2sm_dapp_e3_bridge> current;
  {
    std::lock_guard<std::mutex> lock(mutex);
    current = target;
  }
  if (current != nullptr) {
    current->send_xapp_control(std::move(control), std::move(on_complete));
  } else if (on_complete) {
    on_complete({e2sm_dapp_e3_control_result::dapp_not_connected, {}});
  }
}
