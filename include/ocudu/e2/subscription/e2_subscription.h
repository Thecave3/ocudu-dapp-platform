// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/ran_functions/function_counters.h"
#include "ocudu/support/async/eager_async_task.h"
#include "ocudu/support/timers.h"
#include <chrono>
#include <optional>

namespace ocudu {

/// This defines the RIC action struct.
struct ric_action_t {
  byte_buffer                          action_definition;
  uint16_t                             ric_action_id;
  asn1::e2ap::ric_action_type_e        ric_action_type;
  std::unique_ptr<e2sm_report_service> report_service;
  /// Set if the report service sends its indications itself, on events of the E2 node.
  bool event_driven = false;
  /// \brief Smallest indication message to deliver by reference, when the RIC asked for delivery by reference
  /// (OCUDU-BulkActionDefinition). \c action_definition is then that of the service model inside it.
  std::optional<uint32_t> bulk_minimum_bytes;
};

/// Here we define a subscription struct.
struct e2_subscription_info_t {
  asn1::e2ap::ric_request_id_s request_id;
  uint16_t                     ran_function_id;
  std::vector<ric_action_t>    action_list;
  std::chrono::milliseconds    report_period;
  /// RIC Event Trigger Definition of the subscription, as received.
  byte_buffer event_trigger_definition;
  /// Indications sent and dropped, in the counters of the RAN functions of the node. Opened when the subscription
  /// starts.
  std::shared_ptr<ran_functions::subscription_counter> counter;
  /// Set when the report period changed and the indication procedure restarts its wait instead of ending.
  bool reschedule = false;
  /// \brief Whether the event trigger is enabled.
  ///
  /// False until the RIC Subscription Start Time, as per O-RAN.WG3.TS.E2AP, Section 8.2.1.2.
  bool active = true;
};

struct e2_subscription_t {
  e2_subscription_info_t subscription_info;
  eager_async_task<void> indication_task;
  /// RIC Subscription Start Time and End Time, in nanoseconds of UTC since the Unix epoch, if the RIC set them.
  std::optional<int64_t> start_utc_ns;
  std::optional<int64_t> end_utc_ns;
  /// Timers of the start and of the end of the subscription.
  unique_timer start_timer;
  unique_timer end_timer;
  /// Sender of the indications and events of the agent, which the reports that start at the start time use.
  e2_message_notifier* notifier = nullptr;
  e2_event_manager*    events   = nullptr;
};

/// A subscription as the E2 node holds it, for the RIC Subscription Audit procedure.
struct e2_subscription_record {
  asn1::e2ap::ric_request_id_s request_id;
  uint16_t                     ran_function_id = 0;
  /// Actions of the subscription that the node serves.
  std::vector<uint16_t> action_ids;
};

/// Receiver of the ends of the actions that a service model can no longer serve.
class e2_subscription_end_notifier
{
public:
  virtual ~e2_subscription_end_notifier() = default;

  /// Notifies that the report service of an action ended. Safe from any thread.
  virtual void on_action_ended(const asn1::e2ap::ric_request_id_s& ric_request_id,
                               uint16_t                            ric_action_id,
                               const asn1::e2ap::cause_c&          cause) = 0;

  /// Hands over the message that the node owes the RIC about subscriptions it ended itself. Called from the executor
  /// of the agent.
  virtual void on_subscription_required(const e2_subscription_required_message& required) {}
};

class e2_subscription_proc
{
public:
  virtual ~e2_subscription_proc() = default;
  /// \brief Handle the incoming subscription message.
  virtual e2_subscribe_reponse_message handle_subscription_setup(const asn1::e2ap::ric_sub_request_s& msg) = 0;
  /// \brief Handle the incoming subscription delete message.
  virtual e2_subscribe_delete_response_message
  handle_subscription_delete(const asn1::e2ap::ric_sub_delete_request_s& msg) = 0;
  /// \brief start the subscription request
  virtual bool start_subscription(const asn1::e2ap::ric_request_id_s& ric_request_id,
                                  uint16_t                            ran_func_id,
                                  e2_event_manager&                   ev_mng,
                                  e2_message_notifier&                tx_pdu_notifier,
                                  timer_factory                       timers) = 0;
  /// \brief void stop the subscription request
  virtual void stop_subscription(const asn1::e2ap::ric_request_id_s&         ric_request_id,
                                 e2_event_manager&                           ev_mng,
                                 const asn1::e2ap::ric_sub_delete_request_s& msg) = 0;
  /// Removes every subscription and its reports without sending any message, as on a reset of the E2 interface.
  virtual void remove_all_subscriptions(e2_event_manager& ev_mng) {}
  /// \brief Applies a RIC SUBSCRIPTION MODIFICATION REQUEST, as per O-RAN.WG3.TS.E2AP, Section 8.2.
  ///
  /// The default refuses it: the subscription is not known.
  virtual e2_subscription_modification_outcome
  handle_subscription_modification(const asn1::e2ap::ric_sub_mod_request_s& msg,
                                   e2_event_manager&                        ev_mng,
                                   e2_message_notifier&                     tx_pdu_notifier)
  {
    e2_subscription_modification_outcome outcome;
    outcome.failure->ric_request_id                = msg->ric_request_id;
    outcome.failure->ran_function_id               = msg->ran_function_id;
    outcome.failure->cause.set_ric_request().value = asn1::e2ap::cause_ric_request_opts::request_id_unknown;
    return outcome;
  }
  /// Sets the receiver of the ends of actions, which the report services of later subscriptions notify.
  virtual void set_end_notifier(e2_subscription_end_notifier* notifier) {}
  /// Returns the subscriptions that the node holds, including those that wait to be deleted, ordered by RIC request
  /// identifier.
  virtual std::vector<e2_subscription_record> list_subscriptions() const { return {}; }
  /// \brief Removes an action that its service model can no longer serve.
  /// \return The RIC SUBSCRIPTION MODIFICATION REQUIRED of the action, or the RIC SUBSCRIPTION DELETE REQUIRED of its
  /// subscription if no action is left. No message if the action is not known.
  virtual e2_subscription_required_message handle_action_ended(const asn1::e2ap::ric_request_id_s& ric_request_id,
                                                               uint16_t                            ric_action_id,
                                                               const asn1::e2ap::cause_c&          cause)
  {
    return {};
  }
  /// \brief Stops the reports of the subscriptions of a RAN function, or of one subscription if a RIC request
  /// identifier is given, and keeps them until the RIC deletes them.
  /// \return The RIC SUBSCRIPTION DELETE REQUIRED of the subscriptions, or no message if there is none.
  virtual e2_subscription_required_message
  withdraw_subscriptions(uint16_t                                           ran_function_id,
                         const std::optional<asn1::e2ap::ric_request_id_s>& ric_request_id,
                         const asn1::e2ap::cause_c&                         cause)
  {
    return {};
  }
};

class e2_subscriber_mgmt
{
public:
  virtual ~e2_subscriber_mgmt() = default;
  /// \brief  adds e2sm service to the subscriber
  /// \param oid The oid of the e2sm service
  /// \param e2sm_iface pointer to the e2sm interface
  virtual void add_e2sm_service(std::string oid, std::unique_ptr<e2sm_interface> e2sm_iface) = 0;

  virtual e2sm_interface* get_e2sm_interface(const std::string oid) = 0;

  virtual void add_ran_function_oid(uint16_t ran_func_id, std::string oid) = 0;

  virtual void stop() = 0;
};

class e2_subscription_manager : public e2_subscription_proc, public e2_subscriber_mgmt
{
public:
  virtual ~e2_subscription_manager() = default;
};

} // namespace ocudu
