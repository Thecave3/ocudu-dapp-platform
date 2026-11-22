// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../procedures/e2ap_error_indication.h"
#include "../procedures/e2ap_ric_control_procedure.h"
#include "../procedures/e2ap_subscription_delete_procedure.h"
#include "../procedures/e2ap_subscription_modification_required_procedure.h"
#include "../procedures/e2ap_subscription_setup_procedure.h"
#include "e2_association_set.h"
#include "e2_bulk_link.h"
#include "e2_connection_handler.h"
#include "e2_ric_authority.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_manager.h"
#include "ocudu/support/async/async_event_source.h"
#include "ocudu/support/async/fifo_async_task_scheduler.h"
#include "ocudu/support/executors/task_executor.h"
#include <map>
#include <memory>

namespace ocudu {

class e2_event_manager;

/// E2 implementation dependencies.
struct e2_impl_dependencies {
  ocudulog::basic_logger&  logger;
  e2ap_e2agent_notifier&   agent_notifier;
  timer_factory            timers;
  e2_connection_client&    e2_client;
  e2_subscription_manager& subscription_mngr;
  e2sm_manager&            e2sm_mngr;
  task_executor&           task_exec;
  /// Authority of the Near-RT RIC, which outlives the agent. Null: the RIC holds every RAN function.
  const e2_ric_authority* authority = nullptr;
  /// Link to the bulk plane of the node, which outlives the agent, or nullptr.
  e2_bulk_link* bulk_link = nullptr;
};

/// E2 implementation.
class e2_impl final : public e2_interface, public e2_subscription_end_notifier
{
public:
  explicit e2_impl(const e2_impl_dependencies& dependencies);
  ~e2_impl() override;

  // See interface for documentation.
  void on_action_ended(const asn1::e2ap::ric_request_id_s& ric_request_id,
                       uint16_t                            ric_action_id,
                       const asn1::e2ap::cause_c&          cause) override;

  // See interface for documentation.
  void on_subscription_required(const e2_subscription_required_message& required) override
  {
    send_subscription_required(required);
  }

  // See interface for documentation.
  void start() override {}

  // See interface for documentation.
  void stop() override
  {
    cancel_event.set(false);
    // An E2 Setup that awaits the answer of the RIC ends without a further attempt.
    events->e2_setup_outcome.stop();
  }

  // See interface for documentation.
  bool handle_e2_tnl_connection_request() override;

  // See interface for documentation.
  async_task<void> handle_e2_node_initiated_removal_request() override;

  // See interface for documentation.
  async_task<void> handle_e2_disconnection_request() override;

  // See interface for documentation.
  async_task<e2_setup_response_message> handle_e2_setup_request(const e2_setup_request_message& request) override;

  // See interface for documentation.
  async_task<bool> handle_ric_service_update_request(const e2_ric_service_update_message& request) override;

  // See interface for documentation.
  async_task<bool> handle_e2_node_initiated_reset(const asn1::e2ap::cause_c& cause) override;

  // See interface for documentation.
  async_task<bool> handle_e2_node_configuration_update(const e2_node_configuration_update_message& request) override;

  /// Takes the associations beyond the first, and the session of the bulk plane, down with the first one.
  void handle_connection_loss() override;

  // See interface for documentation.
  void handle_message(const e2_message& msg) override;

  // See interface for documentation.
  void handle_undecodable_message() override;

private:
  /// \brief Notify about the reception of an initiating message.
  /// \param[in] pdu The received PDU, an initiating message.
  void handle_initiating_message(const asn1::e2ap::e2ap_pdu_c& pdu);

  /// \brief Notify about the reception of a successful outcome.
  /// \param[in] pdu The received PDU, a successful outcome.
  void handle_successful_outcome(const asn1::e2ap::e2ap_pdu_c& pdu);

  /// \brief Notify about the reception of an unsuccessful outcome.
  /// \param[in] pdu The received PDU, an unsuccessful outcome.
  void handle_unsuccessful_outcome(const asn1::e2ap::e2ap_pdu_c& pdu);

  /// \brief Notify about the reception of a ric subscription request message.
  /// \param[in] msg The received ric subscription request message.
  void handle_ric_subscription_request(const asn1::e2ap::ric_sub_request_s& msg);

  /// \brief Notify about the reception of a ric control request message.
  /// \param[in] msg The received ric control request message.
  /// \return The ric control response message.
  void handle_ric_control_request(const asn1::e2ap::ric_ctrl_request_s msg);

  /// \brief Notify about the reception of a ric subscription delete request message.
  /// \param[in] msg The received ric subscription delete request message.
  void handle_ric_subscription_delete_request(const asn1::e2ap::ric_sub_delete_request_s& msg);

  /// \brief Notify about the reception of a E2 Connection Update message.
  /// \param[in] msg The received E2 Connection Update message.
  void handle_e2_connection_update(const asn1::e2ap::e2conn_upd_s& msg);

  /// Serves a RIC SUBSCRIPTION MODIFICATION REQUEST in the queue of the subscription procedures.
  void handle_ric_subscription_modification_request(const asn1::e2ap::ric_sub_mod_request_s& msg);

  /// Sends the RIC SUBSCRIPTION MODIFICATION REQUIRED or DELETE REQUIRED that the node owes the RIC.
  void send_subscription_required(const e2_subscription_required_message& required);

  /// Hands the answer of the RIC to a RIC SUBSCRIPTION MODIFICATION REQUIRED to its procedure. Returns false if no
  /// procedure waits for it.
  template <typename Answer>
  bool set_modification_required_outcome(const Answer& answer);

  /// \brief Serves a RESET REQUEST of the RIC, as per O-RAN.WG3.TS.E2AP, Section 8.3.2.
  ///
  /// Aborts the procedures of the node that wait for the RIC, removes every subscription and answers with RESET
  /// RESPONSE.
  void handle_reset_request(const asn1::e2ap::reset_request_s& msg);

  /// Logs a received ERROR INDICATION, as per O-RAN.WG3.TS.E2AP, Section 8.3.3.
  void handle_error_indication(const asn1::e2ap::error_ind_s& msg);

  /// \brief Serves an E2 REMOVAL REQUEST of the RIC, as per O-RAN.WG3.TS.E2AP, Section 8.3.7.
  ///
  /// Answers with E2 REMOVAL RESPONSE, removes every subscription and tears the TNL association down.
  void handle_e2_removal_request(const asn1::e2ap::e2_removal_request_s& msg);

  /// Hands a RIC SERVICE QUERY to the agent, which answers with a RIC SERVICE UPDATE, as per O-RAN.WG3.TS.E2AP,
  /// Section 8.3.
  void handle_ric_service_query(const asn1::e2ap::ric_service_query_s& msg);

  /// \brief Serves a RIC QUERY REQUEST, as per O-RAN.WG3.TS.E2AP.
  ///
  /// The service model of the RAN function answers it, if the role of the RIC grants the function; the node answers
  /// with RIC QUERY RESPONSE or RIC QUERY FAILURE.
  void handle_ric_query_request(const asn1::e2ap::ric_query_request_s& msg);

  /// Sends RIC QUERY RESPONSE with the outcome, or RIC QUERY FAILURE with the cause when there is no outcome.
  void send_ric_query_answer(const asn1::e2ap::ric_request_id_s& request_id,
                             uint16_t                            ran_function_id,
                             const asn1::e2ap::cause_c&          cause,
                             const std::vector<uint8_t>*         outcome);

  /// \brief Answers a RIC SUBSCRIPTION AUDIT REQUEST with the subscriptions that the node holds for the RIC, as per
  /// O-RAN.WG3.TS.E2AP, Section 8.2.
  ///
  /// The confirmed list names the subscriptions that the RIC listed and the node holds, with their actions; the
  /// unknown list those that the RIC listed and the node does not hold; the missing list those that the node holds
  /// and the RIC did not list, unless the RIC asked for its listed records only. The node changes no subscription.
  void handle_ric_subscription_audit_request(const asn1::e2ap::ric_sub_audit_request_s& msg);

  /// Answers a received message of a procedure that the node does not serve, as per O-RAN.WG3.TS.E2AP, Section 10.
  void handle_unserved_message(const asn1::e2ap::e2ap_pdu_c& pdu, asn1::e2ap::cause_protocol_e::options cause);

  /// Tells the RIC, with an E2 Node Configuration Update, that an association beyond the first is gone.
  void report_lost_association(const asn1::e2ap::tnl_info_s& ric_endpoint);

  /// Sends an ERROR INDICATION, if the TNL association is up.
  void send_error_indication(const e2ap_error_indication_info& info);

  ocudulog::basic_logger&           logger;
  timer_factory                     timers;
  task_executor&                    ctrl_exec;
  async_event_source<bool>          cancel_event;
  e2_subscription_proc&             subscription_proc;
  const e2_ric_authority&           authority;
  e2sm_manager&                     e2sm_mngr;
  e2ap_e2agent_notifier&            agent_notifier;
  std::unique_ptr<e2_event_manager> events;
  fifo_async_task_scheduler         async_tasks;
  /// Procedures that the node initiates about subscriptions and that wait for the RIC.
  fifo_async_task_scheduler node_subscription_tasks;
  /// E2 Node Configuration Updates that the agent starts itself, for the associations that it loses.
  fifo_async_task_scheduler node_config_tasks;
  /// [Implementation-defined] Number of RIC Control procedures that run at a time for the service models whose
  /// controls wait for the scheduler, and number of controls that wait behind each.
  static constexpr unsigned nof_concurrent_control_lanes = 32;
  static constexpr size_t   concurrent_control_lane_size = 4;
  /// Lanes of those procedures, created with the first such control.
  std::vector<std::unique_ptr<fifo_async_task_scheduler>> concurrent_control_tasks;
  unsigned                                                next_control_lane = 0;
  /// [Implementation-defined] Number of controls that wait behind the one in progress in the lane of a service model
  /// whose controls keep their order.
  static constexpr size_t ordered_control_lane_size = 16;
  /// Lane of each RAN function whose controls wait for the scheduler and keep their order, by RAN function identifier.
  std::map<uint16_t, std::unique_ptr<fifo_async_task_scheduler>> ordered_control_tasks;

  e2_connection_handler connection_handler;
  /// Associations to the RIC beyond the first, which E2 Connection Update sets up.
  e2_association_set associations;
  /// Link to the bulk plane, or nullptr.
  e2_bulk_link* bulk_link;
  /// Connection to the RIC, which states the E2 node endpoint of the associations.
  e2_connection_client& client;
  /// Sender to the RIC: the first association, and the others by the usage of each.
  std::unique_ptr<e2_message_notifier> tx_pdu_notifier;
  /// Largest PDU that the connection to the RIC sends, which E2 SETUP REQUEST and RIC SERVICE UPDATE are checked
  /// against.
  const uint32_t max_pdu_length;

  /// Set while the agent exists. The ends of actions that are dispatched to the E2 executor hold it.
  std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);

  /// Transaction identifier of the next procedure that the E2 node initiates.
  uint8_t next_transaction_id = 0;
};

} // namespace ocudu
