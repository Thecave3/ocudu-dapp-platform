// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/management_protocol.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>

namespace ocudu {

namespace dapp::e3 {
class e3_connection_registry;
}

namespace app_services {

/// Functions of the E3 agent that the E3 side of E2SM-DAPP uses.
struct dapp_e2sm_bridge_ports {
  /// Sets the consumer of the dApp reports, or clears it with an empty one.
  std::function<void(std::function<void(const dapp::e3::e3ap_dapp_report_event&)>)> set_report_handler;
  /// Sets the consumer of the ends of the xApp controls, or clears it with an empty one.
  std::function<void(std::function<void(const dapp::e3::e3ap_xapp_control_response_event&)>)> set_control_end_handler;
  /// Hands an E3-XAppControlAction to the agent.
  std::function<dapp::e3::e3ap_xapp_control_admission(dapp::e3::e3ap_xapp_control_request)> submit_xapp_control;
  /// Returns the E3 associations and their subscriptions.
  std::function<std::vector<dapp::e3::e3_connection_record>()> connections;
  /// Sets the receiver of the changes of the dApps and of their subscribed RAN functions, or clears it.
  std::function<void(std::function<void()>)> set_connections_change_handler;
};

/// Counters of the E3 side of E2SM-DAPP.
struct dapp_e2sm_bridge_metrics {
  /// Controls relayed for xApps that asked for no acknowledge.
  uint64_t controls_relayed = 0;
  /// Controls that their dApp answered in time, positively and negatively.
  uint64_t controls_applied  = 0;
  uint64_t controls_rejected = 0;
  /// Controls that the E3 agent did not take: no such dApp, a full queue, or a full table of the bridge.
  uint64_t controls_refused = 0;
  /// Controls whose dApp left before the control or before its answer.
  uint64_t controls_lost = 0;
  /// Controls dropped from the table at the end of their wait, without an answer.
  uint64_t controls_expired = 0;
  /// Answers of dApps that came after the wait of their control, or for a control the bridge no longer holds.
  uint64_t late_answers = 0;
  /// Changes of the dApp E3 subscription map told to the observers.
  uint64_t map_changes = 0;
  /// Controls that wait for the answer of their dApp.
  uint32_t controls_pending = 0;
};

/// \brief E3 side of E2SM-DAPP on the E3AP endpoint of the dApp service.
///
/// It hands the dApp reports of the endpoint to the E2 agents and tells them when the dApp E3 subscription map changes,
/// as the registry of E3 associations signals it. It relays their xApp controls, and completes each one that asks for
/// an acknowledge with the answer of its dApp. It owns no thread: every event runs on the thread of the E3 agent.
class dapp_e2sm_bridge final : public e2sm_dapp_e3_bridge, public std::enable_shared_from_this<dapp_e2sm_bridge>
{
public:
  /// [Implementation-defined] Controls that may wait for the answer of their dApp at one time.
  static constexpr std::size_t maximum_pending_controls = 128;
  /// [Implementation-defined] Largest account of a dApp that the control outcome carries, so that the answer fits the
  /// E2AP PDU that the SCTP gateway sends. A larger one is left out.
  static constexpr std::size_t maximum_outcome_bytes = 8192;

  /// Creates the bridge of an E3AP endpoint and starts it.
  static std::shared_ptr<dapp_e2sm_bridge> create(dapp::e3::e3ap_sctp_server&                       server,
                                                  std::shared_ptr<dapp::e3::e3_connection_registry> connections);

  /// Creates the bridge of the given functions of an E3 agent and starts it.
  static std::shared_ptr<dapp_e2sm_bridge> create(dapp_e2sm_bridge_ports ports);

  ~dapp_e2sm_bridge() override;

  /// Stops the bridge. It no longer uses the E3 agent once this returns, answers as if no dApp were connected, and
  /// has completed the controls that waited.
  void detach() noexcept;

  // See interface for documentation.
  void                                   add_observer(e2sm_dapp_e3_observer& observer) override;
  void                                   remove_observer(e2sm_dapp_e3_observer& observer) override;
  std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() override;
  void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) override;

  /// Returns the counters of the bridge. Callable from any thread.
  dapp_e2sm_bridge_metrics get_metrics() const;

  /// Builds the dApp E3 subscription map from the E3 associations.
  static std::vector<e2sm_dapp_e3_subscription>
  make_subscription_map(const std::vector<dapp::e3::e3_connection_record>& connections);

private:
  /// Control that waits for the answer of its dApp.
  struct pending_control {
    uint64_t                              token = 0;
    std::chrono::steady_clock::time_point deadline;
    control_completion                    on_complete;
  };

  explicit dapp_e2sm_bridge(dapp_e2sm_bridge_ports ports_);

  void start();
  void handle_report(const dapp::e3::e3ap_dapp_report_event& event);
  void handle_control_end(const dapp::e3::e3ap_xapp_control_response_event& event);
  void handle_connections_change();
  /// Moves the controls whose wait is over out of the table. The caller holds \c pending_mutex.
  void take_expired(std::chrono::steady_clock::time_point now, std::vector<control_completion>& expired);

  dapp_e2sm_bridge_ports ports;

  /// Guards the use of the E3 agent against detach().
  std::mutex ports_mutex;
  bool       attached = true;

  /// Guards the observers. It is held while they are called, so that a removed observer is not in a call.
  std::mutex                          observers_mutex;
  std::vector<e2sm_dapp_e3_observer*> observers;

  /// Guards the map of the last announcement.
  std::mutex                             map_mutex;
  std::vector<e2sm_dapp_e3_subscription> last_map;

  /// Guards the controls in flight. No completion runs under it.
  mutable std::mutex           pending_mutex;
  std::vector<pending_control> pending;
  uint64_t                     next_token = 1;

  std::atomic<uint64_t> controls_relayed{0};
  std::atomic<uint64_t> controls_applied{0};
  std::atomic<uint64_t> controls_rejected{0};
  std::atomic<uint64_t> controls_refused{0};
  std::atomic<uint64_t> controls_lost{0};
  std::atomic<uint64_t> controls_expired{0};
  std::atomic<uint64_t> late_answers{0};
  std::atomic<uint64_t> map_changes{0};
};

} // namespace app_services
} // namespace ocudu
