// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2_messages.h"
#include "ocudu/support/async/async_task.h"

namespace ocudu {

/// This interface is used to push E2 messages to the E2 interface.
class e2_message_handler
{
public:
  virtual ~e2_message_handler() = default;

  /// Handle the incoming E2 message.
  virtual void handle_message(const e2_message& msg) = 0;

  /// Handle an E2AP PDU that was received and could not be decoded (transfer syntax error).
  virtual void handle_undecodable_message() {}
};

/// Interface used by E2 to inform about events.
class e2_event_handler
{
public:
  virtual ~e2_event_handler()           = default;
  virtual void handle_connection_loss() = 0;
};

/// This interface notifies the reception of new E2 messages over the E2 interface.
class e2_message_notifier
{
public:
  virtual ~e2_message_notifier() = default;

  /// This callback is invoked on each received E2 message.
  virtual void on_new_message(const e2_message& msg) = 0;

  /// This callback is invoked on each received E2AP PDU that could not be decoded.
  virtual void on_undecodable_message() {}
};

class e2_connection_manager
{
public:
  virtual ~e2_connection_manager() = default;

  /// \brief Request a new TNL association to the Near-RT RIC.
  virtual bool handle_e2_tnl_connection_request() = 0;

  /// \brief Request the E2 handler to disconnect from the RIC.
  /// Tear down the TNL association without an E2AP handshake.
  virtual async_task<void> handle_e2_disconnection_request() = 0;

  /// \brief Transmit the pre-built E2 Setup Request and await the RIC response.
  /// Called by e2_setup_routine after building the request from node config + E2SM modules.
  virtual async_task<e2_setup_response_message> handle_e2_setup_request(const e2_setup_request_message& request) = 0;

  /// \brief Send E2 REMOVAL REQUEST and await the RIC response.
  virtual async_task<void> handle_e2_node_initiated_removal_request() = 0;
};

/// Combined entry point for E2 handling.
class e2_interface : public e2_message_handler, public e2_event_handler, public e2_connection_manager
{
public:
  virtual ~e2_interface() = default;
  virtual void start()    = 0;
  virtual void stop()     = 0;

  /// \brief Sends a RIC SERVICE UPDATE with the added, modified and deleted RAN functions and awaits the answer of the
  /// RIC. The RAN functions that the RIC accepts serve subscriptions; the deleted ones no longer do.
  /// \return Returns true if the RIC acknowledged the update.
  virtual async_task<bool> handle_ric_service_update_request(const e2_ric_service_update_message& request) = 0;

  /// \brief Removes every subscription, sends a RESET REQUEST and awaits the answer of the RIC.
  /// \return Returns true if the RIC answered with a RESET RESPONSE.
  virtual async_task<bool> handle_e2_node_initiated_reset(const asn1::e2ap::cause_c& cause) = 0;

  /// \brief Sends an E2 NODE CONFIGURATION UPDATE and awaits the answer of the RIC.
  /// \return Returns true if the RIC acknowledged the update.
  virtual async_task<bool> handle_e2_node_configuration_update(const e2_node_configuration_update_message& request) = 0;
};

/// E2AP notifier to the E2 Agent.
class e2ap_e2agent_notifier
{
public:
  virtual ~e2ap_e2agent_notifier() = default;

  /// \brief Notify that the TNL connection to the RIC was lost.
  virtual void on_e2_disconnection() = 0;

  /// \brief Notifies a RIC SERVICE QUERY: the E2 node answers with a RIC SERVICE UPDATE of the differences between
  /// its RAN functions and the given RAN functions that the RIC has accepted.
  virtual void on_ric_service_query(const std::vector<e2_ran_function_id_revision>& accepted) {}

  /// \brief Notifies that the RIC removed the E2 interface: the node does not connect to the RIC again by itself.
  virtual void on_e2_removal_by_ric() {}
};

/// \brief Public interface for a E2 Agent instance.
class e2_agent : public e2ap_e2agent_notifier
{
public:
  virtual ~e2_agent() = default;

  /// \brief Get handler of the E2 interface of the E2 Agent.
  virtual e2_interface& get_e2_interface() = 0;

  /// \brief Initiate RIC TNL connection and run E2 Setup Procedure.
  ///
  /// This function blocks until the procedure is complete. Once completed, the E2 Agent is in operational state.
  /// \return Returns true if the connection to the RIC and E2 setup procedure were successful. False, otherwise.
  virtual void start() = 0;

  /// \brief Stop the E2 Agent operation.
  virtual void stop() = 0;

  /// \brief Returns true if E2 Setup has completed successfully and the RIC connection is up. An agent of several
  /// RICs returns true while one of them is connected.
  virtual bool is_ric_connected() const = 0;

  /// Returns the number of Near-RT RICs that the agent connects to.
  virtual unsigned nof_rics() const { return 1; }

  /// \brief Returns the agent of the Near-RT RIC of the given index, from zero to \c nof_rics() - 1.
  ///
  /// Each RIC has its own TNL association, E2 Setup, subscriptions, role and counters. An agent of one RIC is its own.
  virtual e2_agent& ric_agent(unsigned index) { return *this; }
};

} // namespace ocudu
