// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "dapp_e2sm_bridge.h"
#include "ocudu/dapp/e3/e3_connection_registry.h"
#include "ocudu/ocudulog/ocudulog.h"
#include <algorithm>

using namespace ocudu;
using namespace ocudu::app_services;

std::shared_ptr<dapp_e2sm_bridge>
dapp_e2sm_bridge::create(dapp::e3::e3ap_sctp_server&                       server,
                         std::shared_ptr<dapp::e3::e3_connection_registry> connections)
{
  // The server and the registry take one consumer each. A bridge clears only the handlers that it set: a bridge that
  // was refused leaves those of the bridge before it.
  struct registrations {
    bool report      = false;
    bool control_end = false;
    bool connections = false;
  };
  auto owned = std::make_shared<registrations>();
  auto set   = [](bool& registered, bool setting, auto&& apply, const char* what) {
    if (not setting) {
      if (registered) {
        apply();
        registered = false;
      }
      return;
    }
    registered = apply();
    if (not registered) {
      ocudulog::fetch_basic_logger("DAPP").error("E2SM-DAPP bridge: the {} handler is taken by another consumer", what);
    }
  };

  dapp_e2sm_bridge_ports ports;
  ports.set_report_handler = [&server, owned, set](
                                 std::function<void(const dapp::e3::e3ap_dapp_report_event&)> handler) {
    const bool setting = static_cast<bool>(handler);
    set(owned->report, setting, [&]() { return server.set_dapp_report_handler(std::move(handler)); }, "dApp report");
  };
  ports.set_control_end_handler =
      [&server, owned, set](std::function<void(const dapp::e3::e3ap_xapp_control_response_event&)> handler) {
        const bool setting = static_cast<bool>(handler);
        set(
            owned->control_end,
            setting,
            [&]() { return server.set_xapp_control_response_handler(std::move(handler)); },
            "xApp control end");
      };
  ports.submit_xapp_control = [&server](dapp::e3::e3ap_xapp_control_request request) {
    return server.submit_xapp_control(std::move(request));
  };
  ports.connections = [connections]() {
    return connections != nullptr ? connections->snapshot() : std::vector<dapp::e3::e3_connection_record>{};
  };
  ports.set_connections_change_handler = [connections, owned, set](std::function<void()> handler) {
    if (connections == nullptr) {
      return;
    }
    const bool setting = static_cast<bool>(handler);
    set(
        owned->connections,
        setting,
        [&]() { return connections->set_change_handler(std::move(handler)); },
        "dApp set change");
  };
  return create(std::move(ports));
}

std::shared_ptr<dapp_e2sm_bridge> dapp_e2sm_bridge::create(dapp_e2sm_bridge_ports ports)
{
  std::shared_ptr<dapp_e2sm_bridge> bridge(new dapp_e2sm_bridge(std::move(ports)));
  bridge->start();
  return bridge;
}

dapp_e2sm_bridge::dapp_e2sm_bridge(dapp_e2sm_bridge_ports ports_) : ports(std::move(ports_))
{
  pending.reserve(maximum_pending_controls);
}

dapp_e2sm_bridge::~dapp_e2sm_bridge()
{
  detach();
}

void dapp_e2sm_bridge::start()
{
  // An event that is in its handler while the bridge is destroyed finds it gone.
  ports.set_report_handler([weak = weak_from_this()](const dapp::e3::e3ap_dapp_report_event& event) {
    if (std::shared_ptr<dapp_e2sm_bridge> bridge = weak.lock()) {
      bridge->handle_report(event);
    }
  });
  ports.set_control_end_handler([weak = weak_from_this()](const dapp::e3::e3ap_xapp_control_response_event& event) {
    if (std::shared_ptr<dapp_e2sm_bridge> bridge = weak.lock()) {
      bridge->handle_control_end(event);
    }
  });
  // The change signal is set before the first map is read, so that no change falls between the two.
  ports.set_connections_change_handler([weak = weak_from_this()]() {
    if (std::shared_ptr<dapp_e2sm_bridge> bridge = weak.lock()) {
      bridge->handle_connections_change();
    }
  });
  std::vector<e2sm_dapp_e3_subscription> map = make_subscription_map(ports.connections());
  std::lock_guard<std::mutex>            lock(map_mutex);
  last_map = std::move(map);
}

void dapp_e2sm_bridge::detach() noexcept
{
  {
    std::lock_guard<std::mutex> lock(ports_mutex);
    if (attached) {
      attached = false;
      ports.set_connections_change_handler({});
      ports.set_control_end_handler({});
      ports.set_report_handler({});
    }
  }
  // No answer reaches the controls that wait.
  std::vector<pending_control> orphans;
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    orphans.swap(pending);
  }
  for (pending_control& orphan : orphans) {
    controls_lost.fetch_add(1, std::memory_order_relaxed);
    orphan.on_complete({e2sm_dapp_e3_control_result::dapp_not_connected, {}, {}});
  }
}

void dapp_e2sm_bridge::add_observer(e2sm_dapp_e3_observer& observer)
{
  std::lock_guard<std::mutex> lock(observers_mutex);
  observers.push_back(&observer);
}

void dapp_e2sm_bridge::remove_observer(e2sm_dapp_e3_observer& observer)
{
  std::lock_guard<std::mutex> lock(observers_mutex);
  observers.erase(std::remove(observers.begin(), observers.end(), &observer), observers.end());
}

std::vector<e2sm_dapp_e3_subscription>
dapp_e2sm_bridge::make_subscription_map(const std::vector<dapp::e3::e3_connection_record>& connections)
{
  std::vector<e2sm_dapp_e3_subscription> map;
  for (const dapp::e3::e3_connection_record& record : connections) {
    if (not record.setup_complete or not record.dapp_id.has_value()) {
      continue;
    }
    e2sm_dapp_e3_subscription item;
    item.dapp_id = *record.dapp_id;
    for (const auto& subscription : record.subscriptions) {
      item.ran_function_ids.push_back(subscription.ran_function_id);
    }
    std::sort(item.ran_function_ids.begin(), item.ran_function_ids.end());
    item.ran_function_ids.erase(std::unique(item.ran_function_ids.begin(), item.ran_function_ids.end()),
                                item.ran_function_ids.end());
    // The map lists the dApps that have subscribed to an E3 RAN function.
    if (not item.ran_function_ids.empty()) {
      map.push_back(std::move(item));
    }
  }
  std::sort(map.begin(), map.end(), [](const e2sm_dapp_e3_subscription& lhs, const e2sm_dapp_e3_subscription& rhs) {
    return lhs.dapp_id < rhs.dapp_id;
  });
  return map;
}

std::vector<e2sm_dapp_e3_subscription> dapp_e2sm_bridge::get_dapp_subscriptions()
{
  std::lock_guard<std::mutex> lock(ports_mutex);
  if (not attached) {
    return {};
  }
  return make_subscription_map(ports.connections());
}

dapp_e2sm_bridge_metrics dapp_e2sm_bridge::get_metrics() const
{
  dapp_e2sm_bridge_metrics metrics;
  metrics.controls_relayed  = controls_relayed.load(std::memory_order_relaxed);
  metrics.controls_applied  = controls_applied.load(std::memory_order_relaxed);
  metrics.controls_rejected = controls_rejected.load(std::memory_order_relaxed);
  metrics.controls_refused  = controls_refused.load(std::memory_order_relaxed);
  metrics.controls_lost     = controls_lost.load(std::memory_order_relaxed);
  metrics.controls_expired  = controls_expired.load(std::memory_order_relaxed);
  metrics.late_answers      = late_answers.load(std::memory_order_relaxed);
  metrics.map_changes       = map_changes.load(std::memory_order_relaxed);
  std::lock_guard<std::mutex> lock(pending_mutex);
  metrics.controls_pending = static_cast<uint32_t>(pending.size());
  return metrics;
}

void dapp_e2sm_bridge::take_expired(std::chrono::steady_clock::time_point now, std::vector<control_completion>& expired)
{
  for (auto it = pending.begin(); it != pending.end();) {
    if (now >= it->deadline) {
      expired.push_back(std::move(it->on_complete));
      it = pending.erase(it);
    } else {
      ++it;
    }
  }
}

void dapp_e2sm_bridge::send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete)
{
  if (not on_complete) {
    on_complete = [](e2sm_dapp_e3_control_outcome) {};
  }

  dapp::e3::e3ap_xapp_control_request request;
  request.dapp_identifier         = control.dapp_id;
  request.ran_function_identifier = control.ran_function_id;
  request.data                    = std::move(control.data);
  request.sequence_identifier     = control.sequence_id;
  request.request_ack             = control.ack_requested;

  // The control enters the table before the agent has it: its answer may arrive before the agent returns.
  std::vector<control_completion> expired;
  bool                            table_full = false;
  if (control.ack_requested) {
    const auto                  now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(pending_mutex);
    take_expired(now, expired);
    if (pending.size() >= maximum_pending_controls) {
      table_full = true;
    } else {
      request.token = next_token++;
      pending.push_back({request.token, now + control.answer_wait, std::move(on_complete)});
    }
  }
  for (control_completion& completion : expired) {
    controls_expired.fetch_add(1, std::memory_order_relaxed);
    completion({e2sm_dapp_e3_control_result::timeout, {}, {}});
  }
  if (table_full) {
    controls_refused.fetch_add(1, std::memory_order_relaxed);
    on_complete({e2sm_dapp_e3_control_result::overloaded, {}, {}});
    return;
  }

  const uint64_t                        token     = request.token;
  dapp::e3::e3ap_xapp_control_admission admission = dapp::e3::e3ap_xapp_control_admission::dapp_not_connected;
  {
    std::lock_guard<std::mutex> lock(ports_mutex);
    if (attached) {
      admission = ports.submit_xapp_control(std::move(request));
    }
  }
  if (admission == dapp::e3::e3ap_xapp_control_admission::queued) {
    if (not control.ack_requested) {
      // No answer of the dApp is asked for, so the relay is all there is to tell.
      controls_relayed.fetch_add(1, std::memory_order_relaxed);
      on_complete({e2sm_dapp_e3_control_result::relayed, {}, {}});
    }
    return;
  }

  if (control.ack_requested) {
    // The agent did not take the control, so no event of it follows. detach() may have completed it meanwhile.
    std::lock_guard<std::mutex> lock(pending_mutex);
    auto                        it = std::find_if(
        pending.begin(), pending.end(), [token](const pending_control& item) { return item.token == token; });
    if (it == pending.end()) {
      return;
    }
    on_complete = std::move(it->on_complete);
    pending.erase(it);
  }
  controls_refused.fetch_add(1, std::memory_order_relaxed);
  e2sm_dapp_e3_control_outcome outcome;
  switch (admission) {
    case dapp::e3::e3ap_xapp_control_admission::overloaded:
      outcome.result = e2sm_dapp_e3_control_result::overloaded;
      break;
    case dapp::e3::e3ap_xapp_control_admission::invalid:
      outcome.result = e2sm_dapp_e3_control_result::rejected;
      outcome.detail = "E3AP cannot carry the control payload";
      break;
    default:
      outcome.result = e2sm_dapp_e3_control_result::dapp_not_connected;
      break;
  }
  on_complete(std::move(outcome));
}

void dapp_e2sm_bridge::handle_control_end(const dapp::e3::e3ap_xapp_control_response_event& event)
{
  using dapp::e3::e3ap_xapp_control_status;

  const auto         now = std::chrono::steady_clock::now();
  control_completion on_complete;
  bool               in_time = false;
  {
    std::lock_guard<std::mutex> lock(pending_mutex);
    auto                        it = std::find_if(
        pending.begin(), pending.end(), [&event](const pending_control& item) { return item.token == event.token; });
    if (it != pending.end()) {
      in_time     = now < it->deadline;
      on_complete = std::move(it->on_complete);
      pending.erase(it);
    }
  }
  if (not on_complete) {
    // The control asked for no answer and was lost, or its wait is over and the table has let it go.
    if (event.status == e3ap_xapp_control_status::answered) {
      late_answers.fetch_add(1, std::memory_order_relaxed);
    } else if (event.token == 0) {
      controls_lost.fetch_add(1, std::memory_order_relaxed);
    }
    return;
  }

  e2sm_dapp_e3_control_outcome outcome;
  switch (event.status) {
    case e3ap_xapp_control_status::answered:
      if (not in_time) {
        // What the dApp did is no longer of use to the xApp, which has its answer.
        late_answers.fetch_add(1, std::memory_order_relaxed);
        outcome.result = e2sm_dapp_e3_control_result::timeout;
        break;
      }
      // An account in fragments, or one that the E2AP PDU cannot hold, is left out: the answer still says what the
      // dApp did.
      if (event.response.fragment_count == 1 and event.response.control_outcome.size() <= maximum_outcome_bytes) {
        outcome.outcome_data = event.response.control_outcome;
      }
      if (event.response.response_code == dapp::e3::e3ap_response_code::positive) {
        controls_applied.fetch_add(1, std::memory_order_relaxed);
        outcome.result = e2sm_dapp_e3_control_result::applied;
      } else {
        controls_rejected.fetch_add(1, std::memory_order_relaxed);
        outcome.result = e2sm_dapp_e3_control_result::rejected;
        outcome.detail = dapp::e3::to_string(event.response.cause.value_or(dapp::e3::e3ap_cause::unspecified));
        if (not event.response.detail.empty()) {
          outcome.detail += ": " + event.response.detail;
        }
      }
      break;
    case e3ap_xapp_control_status::not_delivered:
    case e3ap_xapp_control_status::dapp_disconnected:
      controls_lost.fetch_add(1, std::memory_order_relaxed);
      outcome.result = e2sm_dapp_e3_control_result::dapp_not_connected;
      break;
    case e3ap_xapp_control_status::unanswered:
      controls_expired.fetch_add(1, std::memory_order_relaxed);
      outcome.result = e2sm_dapp_e3_control_result::timeout;
      break;
  }
  on_complete(std::move(outcome));
}

void dapp_e2sm_bridge::handle_report(const dapp::e3::e3ap_dapp_report_event& event)
{
  e2sm_dapp_e3_report report;
  report.dapp_id         = event.dapp_identifier;
  report.ran_function_id = event.ran_function_identifier;
  report.sequence_id     = event.sequence_identifier;
  report.data            = event.report_data;
  std::lock_guard<std::mutex> lock(observers_mutex);
  for (e2sm_dapp_e3_observer* observer : observers) {
    observer->on_dapp_report(report);
  }
}

void dapp_e2sm_bridge::handle_connections_change()
{
  // The registry signals every change of a dApp or of its functions. The map leaves out the dApps without a
  // function, so some of these changes leave it as it is.
  std::vector<e2sm_dapp_e3_subscription> map = make_subscription_map(ports.connections());
  {
    std::lock_guard<std::mutex> lock(map_mutex);
    if (map == last_map) {
      return;
    }
    last_map = std::move(map);
  }
  map_changes.fetch_add(1, std::memory_order_relaxed);
  std::lock_guard<std::mutex> lock(observers_mutex);
  for (e2sm_dapp_e3_observer* observer : observers) {
    observer->on_dapp_set_changed();
  }
}
