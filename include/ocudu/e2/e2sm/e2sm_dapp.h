// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief E3 side of the E2SM-DAPP service model, as the E2 agent sees it.
///
/// E2SM-DAPP relays dApp reports to xApps and xApp controls to dApps. The E2 agent reaches the E3 agent only through
/// e2sm_dapp_e3_bridge, which the owner of the E3 endpoint implements.

#pragma once

#include "ocudu/adt/span.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {

/// dApp report received over E3.
struct e2sm_dapp_e3_report {
  /// dApp that sent the report.
  uint32_t dapp_id = 0;
  /// E3 RAN function of the report.
  uint32_t ran_function_id = 0;
  /// Correlation identifier of the report, if the dApp assigned one.
  std::optional<uint32_t> sequence_id;
  /// Report payload of the E3 service model. It is valid during the call only.
  span<const uint8_t> data;
};

/// E3 RAN functions that one connected dApp has subscribed to.
struct e2sm_dapp_e3_subscription {
  uint32_t              dapp_id = 0;
  std::vector<uint32_t> ran_function_ids;

  bool operator==(const e2sm_dapp_e3_subscription& other) const
  {
    return dapp_id == other.dapp_id and ran_function_ids == other.ran_function_ids;
  }
  bool operator!=(const e2sm_dapp_e3_subscription& other) const { return not(*this == other); }
};

/// xApp control to relay to a dApp as an E3-XAppControlAction.
struct e2sm_dapp_e3_control {
  uint16_t dapp_id         = 0;
  uint16_t ran_function_id = 0;
  /// Correlation identifier that the xApp echoed from the report, if any.
  std::optional<uint32_t> sequence_id;
  /// Control payload of the E3 service model.
  std::vector<uint8_t> data;
  /// Whether the xApp asked for an acknowledge. The dApp is asked for its answer only then.
  bool ack_requested = true;
  /// Time for which the answer of the dApp is of use. A later one is dropped.
  std::chrono::milliseconds answer_wait{150};
};

/// What became of an xApp control on the E3 side.
enum class e2sm_dapp_e3_control_result : uint8_t {
  /// The control was handed to the E3 agent for a dApp that is connected, and its xApp asked for no acknowledge.
  relayed,
  /// The dApp answered that it executed the control.
  applied,
  /// The dApp answered that it refused or failed the control.
  rejected,
  /// The dApp is not connected, or it disconnected before it answered.
  dapp_not_connected,
  /// The E3 side could not take the control.
  overloaded,
  /// No answer arrived in time.
  timeout
};

/// Outcome of an xApp control on the E3 side.
struct e2sm_dapp_e3_control_outcome {
  e2sm_dapp_e3_control_result result = e2sm_dapp_e3_control_result::relayed;
  /// Account of the E3 service model on applying or refusing the control, if the dApp gave one.
  std::vector<uint8_t> outcome_data;
  /// Cause and text of a refusal, for the log of the node.
  std::string detail;
};

/// Receiver of the E3 events that E2SM-DAPP reports to xApps.
class e2sm_dapp_e3_observer
{
public:
  virtual ~e2sm_dapp_e3_observer() = default;

  /// \brief Handles a dApp report.
  ///
  /// Callable from any thread other than a real-time one. It does not block and costs one atomic load when no xApp is
  /// subscribed.
  virtual void on_dapp_report(const e2sm_dapp_e3_report& report) = 0;

  /// Handles a change of the connected dApps or of their E3 subscriptions. Callable from any thread.
  virtual void on_dapp_set_changed() = 0;
};

/// E3 agent as E2SM-DAPP uses it.
class e2sm_dapp_e3_bridge
{
public:
  /// Completion of an xApp control. It is invoked once, from any thread and possibly within send_xapp_control().
  using control_completion = std::function<void(e2sm_dapp_e3_control_outcome)>;

  virtual ~e2sm_dapp_e3_bridge() = default;

  /// Registers the receiver of the E3 events. The bridge calls it until remove_observer() returns.
  virtual void add_observer(e2sm_dapp_e3_observer& observer) = 0;

  /// Removes a receiver. No call to it is in progress or starts once this returns.
  virtual void remove_observer(e2sm_dapp_e3_observer& observer) = 0;

  /// Returns the connected dApps that have at least one subscribed E3 RAN function, ordered by dApp identifier.
  virtual std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() = 0;

  /// \brief Relays an xApp control to its dApp.
  /// \param[in] control     Control to relay.
  /// \param[in] on_complete Receives the outcome. With \c ack_requested it is the answer of the dApp, or the reason
  ///                        there is none. Without, it is \c relayed or the reason the control was not taken, at once.
  ///                        The caller runs the timer: an outcome may arrive after \c answer_wait or never.
  virtual void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) = 0;
};

/// Configuration of the E2SM-DAPP service model.
struct e2sm_dapp_config {
  /// [Implementation-defined] Longest wait for the answer of the dApp to a control.
  std::chrono::milliseconds control_timeout{150};
};

} // namespace ocudu
