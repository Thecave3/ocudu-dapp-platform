// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/asn1/e2sm/e2sm_dapp.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2_messages.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include "ocudu/support/async/async_task.h"
#include <functional>
#include <map>
#include <optional>
#include <variant>

namespace ocudu {

enum e2sm_service_model_t { KPM, RC, CCC, DAPP, LLC, UNKNOWN_SM };

struct e2sm_event_trigger_definition {
  enum e2sm_ric_service_type_t { REPORT, INSERT, POLICY, UNKNOWN };
  e2sm_ric_service_type_t ric_service_type;
  uint64_t                report_period;
  /// Set if the reports follow events of the E2 node and no report period applies.
  bool event_driven = false;
};

struct e2sm_action_definition {
  e2sm_service_model_t service_model;
  std::variant<asn1::e2sm::e2sm_kpm_action_definition_s,
               asn1::e2sm::e2sm_rc_action_definition_s,
               asn1::e2sm_ccc::ric_action_definition_s>
      action_definition;
};

struct e2sm_ric_control_request {
  e2sm_service_model_t service_model                = e2sm_service_model_t::UNKNOWN_SM;
  bool                 ric_call_process_id_present  = false;
  bool                 ric_ctrl_ack_request_present = false;
  uint64_t             ric_call_process_id;
  std::variant<asn1::e2sm::e2sm_rc_ctrl_hdr_s, asn1::e2sm_ccc::ric_ctrl_hdr_s, asn1::e2sm_dapp::e2sm_dapp_ctrl_hdr_s>
      request_ctrl_hdr;
  std::variant<asn1::e2sm::e2sm_rc_ctrl_msg_s, asn1::e2sm_ccc::ric_ctrl_msg_s, asn1::e2sm_dapp::e2sm_dapp_ctrl_msg_s>
       request_ctrl_msg;
  bool ric_ctrl_ack_request;
  /// Encoded RIC Control Header, for a service model whose core decodes it.
  std::vector<uint8_t> ctrl_hdr_octets;
  /// Encoded RIC Control Message, for a service model whose core decodes it.
  std::vector<uint8_t> ctrl_msg_octets;
  /// \brief Index of the Near-RT RIC that sent the control, among the RICs of the node.
  ///
  /// The RIC Control procedure sets it. An executor names the RIC with it in the control that it hands to a core, so
  /// that the core tells the controls of several RICs apart (\c ran_functions::control_origin::peer).
  unsigned ric_index = 0;
  /// \brief False when the service model could not decode the header or the message of the request.
  ///
  /// The RIC Control procedure refuses such a request before it selects a control service, so that no part of a
  /// partly decoded header or message is acted upon.
  bool decoded = true;
};

struct e2sm_ric_control_response {
  e2sm_service_model_t service_model = e2sm_service_model_t::RC;
  bool                 success;
  bool                 ric_call_process_id_present = false;
  bool                 ric_ctrl_outcome_present    = false;
  uint64_t             ric_call_process_id;
  std::variant<asn1::e2sm::e2sm_rc_ctrl_outcome_s,
               asn1::e2sm_ccc::ctrl_outcome_format_c,
               asn1::e2sm_dapp::e2sm_dapp_ctrl_outcome_s>
                      ric_ctrl_outcome;
  asn1::e2ap::cause_c cause;
  /// Encoded RIC Control Outcome, for a service model whose core encodes it.
  std::vector<uint8_t> ctrl_outcome_octets;
  /// Slot at which the control took effect, for a service model that applies its controls at a slot.
  std::optional<slot_time> applied_slot;
  /// \brief What the core said of the outcome, for the audit log: the reason of a refusal, or the controls of other
  /// peers that the control overrode or that hold what it named. Empty: nothing to add.
  std::string detail;
};

/// Answer of a service model to a RIC Query.
struct e2sm_query_answer {
  bool success = false;
  /// Encoded RIC Query Outcome, when the query is answered.
  std::vector<uint8_t> outcome;
  /// Cause of the RIC QUERY FAILURE, when the query is refused.
  asn1::e2ap::cause_c cause;
  /// Reason of a refusal, for the log.
  std::string detail;
};

/// \brief Receiver of the answer to one RIC Query.
///
/// The service model calls it exactly once, during \c e2sm_interface::handle_ric_query() or later from any thread.
using e2sm_query_completion = std::function<void(e2sm_query_answer)>;

/// RIC control action executor maps an control action request to the proper stack functions.
class e2sm_control_action_executor
{
public:
  virtual ~e2sm_control_action_executor() = default;
  /// \brief get action id associated with the control action executor.
  /// \return Returns action id.
  virtual uint32_t get_action_id() = 0;
  /// \brief get action name associated with the control action executor.
  /// \return Returns action name.
  virtual std::string get_action_name() = 0;
  /// \brief get control action definition to be used in RAN Function Description.
  /// \return Returns ran function definition ctrl action item.
  virtual asn1::e2sm::ran_function_definition_ctrl_action_item_s get_control_action_definition() = 0;
  /// \brief check if the requested RIC control action is supported.
  /// \param req is a RIC control action request (with control header and message).
  /// \return Returns true if action supported by control action executor.
  virtual bool ric_control_action_supported(const e2sm_ric_control_request& req) = 0;
  /// \brief trigger execution of the RIC control action.
  /// \param req is a RIC control action request (with control header and message).
  /// \return Returns RIC control response.
  virtual async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) = 0;

  template <typename T, typename Func>
  void parse_ran_parameter_value(const asn1::e2sm::ran_param_value_type_c& ran_param,
                                 uint64_t                                  ran_param_id,
                                 uint64_t                                  ue_id,
                                 T&                                        ctrl_cfg,
                                 Func                                      parse_action_ran_parameter_value)
  {
    parse_action_ran_parameter_value(ran_param, ran_param_id, ue_id, ctrl_cfg);

    if (ran_param.type() == asn1::e2sm::ran_param_value_type_c::types_opts::ran_p_choice_list) {
      for (auto& ran_p_list : ran_param.ran_p_choice_list().ran_param_list.list_of_ran_param) {
        for (auto& ran_p : ran_p_list.seq_of_ran_params) {
          if (action_params.find(ran_p.ran_param_id) != action_params.end()) {
            parse_ran_parameter_value(
                ran_p.ran_param_value_type, ran_p.ran_param_id, ue_id, ctrl_cfg, parse_action_ran_parameter_value);
          }
        }
      }
    } else if (ran_param.type() == asn1::e2sm::ran_param_value_type_c::types_opts::ran_p_choice_structure) {
      for (auto& ran_seq : ran_param.ran_p_choice_structure().ran_param_structure.seq_of_ran_params) {
        if (action_params.find(ran_seq.ran_param_id) != action_params.end()) {
          parse_ran_parameter_value(
              ran_seq.ran_param_value_type, ran_seq.ran_param_id, ue_id, ctrl_cfg, parse_action_ran_parameter_value);
        }
      }
    }
  }

  /// Returns the RAN parameters that the executor fills in the control outcome, by identifier.
  const std::map<uint32_t, std::string>& get_outcome_params() const { return outcome_params; }

protected:
  std::map<uint32_t, std::string> action_params;
  std::map<uint32_t, std::string> outcome_params;
};

/// \brief [Implementation-defined] Largest indication header and message, in octets together, that a REPORT action
/// sends in one RIC Indication.
///
/// The SCTP gateway of the E2 interface sends PDUs of up to 65535 octets; the RIC Indication around the header and the
/// message takes less than the remainder.
constexpr size_t e2sm_maximum_report_bytes = 65535 - 512;

/// What became of one report of an action that asked for delivery by reference.
struct e2sm_bulk_outcome {
  /// RIC Indication Header to send: OCUDU-BulkIndicationHeader around the header of the service model. Empty when it
  /// cannot be encoded.
  std::vector<uint8_t> header;
  /// True when the indication message went to a row of the bulk plane: the RIC Indication Message is then empty.
  bool by_reference = false;
};

/// \brief Delivery by reference of the reports of one action.
///
/// Safe from any thread but a radio one. The service model calls it from the thread that makes its reports.
class e2sm_bulk_delivery
{
public:
  virtual ~e2sm_bulk_delivery() = default;

  /// Returns the largest indication message, in octets, that the action delivers in band or by reference.
  virtual size_t maximum_report_bytes() const noexcept = 0;

  /// Writes the indication message to a row when it can, and returns the header to send.
  virtual e2sm_bulk_outcome deliver(span<const uint8_t> header, span<const uint8_t> message) noexcept = 0;
};

/// Sender of the RIC Indications of one action of a RIC subscription.
class e2sm_indication_sender
{
public:
  virtual ~e2sm_indication_sender() = default;

  /// Sends a RIC Indication of type report, made now. It is called from the E2 executor.
  virtual void send_report(const byte_buffer& ind_hdr, const byte_buffer& ind_msg) = 0;
  /// \brief Sends a RIC Indication of type report that the service model made at \c produced.
  ///
  /// It is called from the E2 executor. A report that waited too long since \c produced is dropped and counted
  /// instead of sent late.
  virtual void send_report_made_at(const byte_buffer&                    ind_hdr,
                                   const byte_buffer&                    ind_msg,
                                   std::chrono::steady_clock::time_point produced)
  {
    send_report(ind_hdr, ind_msg);
  }
  /// Counts a report that the service model made and could not hand to the E2 executor. Safe from any thread.
  virtual void count_dropped() noexcept {}
  /// \brief Returns the delivery by reference of the action, or nullptr when the RIC did not ask for it.
  ///
  /// A service model that delivers by reference hands each report to it and sends what it returns with
  /// \c send_bulk_report_made_at(). Any other report of such an action travels in band, its header wrapped by the
  /// sender.
  virtual e2sm_bulk_delivery* bulk_delivery() noexcept { return nullptr; }
  /// \brief Sends a RIC Indication whose header \c e2sm_bulk_delivery::deliver() returned. It is called from the E2
  /// executor.
  virtual void send_bulk_report_made_at(const byte_buffer&                    ind_hdr,
                                        const byte_buffer&                    ind_msg,
                                        std::chrono::steady_clock::time_point produced)
  {
    send_report_made_at(ind_hdr, ind_msg, produced);
  }
  /// \brief Tells that the service model can no longer serve the action. Safe from any thread.
  ///
  /// The E2 node removes the action, or the whole subscription if no action is left, and asks the Near-RT RIC to do the
  /// same. The report service of the action is destroyed later, on the E2 executor.
  virtual void end_reports(const asn1::e2ap::cause_c& cause) noexcept {}
};

class e2sm_report_service
{
public:
  virtual ~e2sm_report_service() = default;

  /// \brief Starts the reports of a service that follows events of the E2 node.
  /// \param[in] sender Sender of the indications of the action, valid until the service is destroyed.
  /// \return Returns false if the service reports at the period of the subscription and takes no sender.
  virtual bool start_event_driven_reports(std::unique_ptr<e2sm_indication_sender> sender) { return false; }
  /// \brief Trigger collection of metric measurements.
  /// \return Returns True if collection was successful.
  virtual bool collect_measurements() = 0;
  /// \brief check if a valid indication message was created (i.e. if it does not contain only no_values).
  /// \return Returns True if the indication message is ready to be sent.
  virtual bool is_ind_msg_ready() = 0;
  /// \brief get the indication message with data collected by the report service.
  /// \return Returns the packed resultant Indication Message.
  virtual ocudu::byte_buffer get_indication_message() = 0;
  /// \brief get the indication header with data generated by the report service.
  /// \return Returns the indication header.
  virtual ocudu::byte_buffer get_indication_header() = 0;
};

class e2sm_control_service
{
public:
  virtual ~e2sm_control_service() = default;
  /// \brief get style type id associated with the control service.
  /// \return Returns style type id.
  virtual uint32_t get_style_type() = 0;
  /// \brief get control service definition to be used in RAN Function Description.
  /// \return Returns ran function definition ctrl item.
  virtual asn1::e2sm::ran_function_definition_ctrl_item_s get_control_style_definition() = 0;
  /// \brief add an RIC control action executor associated with a specific action id.
  /// \param[in] act_executor is a RIC control action executor that maps RIC action to the proper stack functions.
  /// \return Returns true if action executor successfully added.
  virtual bool add_e2sm_rc_control_action_executor(std::unique_ptr<e2sm_control_action_executor> act_executor) = 0;
  /// \brief check if the requested RIC control action is supported.
  /// \param[in] req is a RIC control action request (with control header and message).
  /// \return Returns true if the action supported by control service.
  virtual bool control_request_supported(const e2sm_ric_control_request& req) = 0;
  /// \brief Checks that the control service serves the action that a request names, before its content is checked.
  ///
  /// A request for an action that the service does not serve is refused with the cause action-not-supported, and one
  /// whose content is not served with control-message-invalid. The default leaves both to
  /// \c control_request_supported().
  virtual bool control_action_served(const e2sm_ric_control_request& req) { return true; }
  /// \brief Returns the RIC Style Types of the CONTROL services that a request of the service runs, besides its own.
  ///
  /// The RIC Control procedure checks that the role of the RIC grants each of them. The default names none.
  virtual std::vector<uint32_t> indicated_styles(const e2sm_ric_control_request& req) const { return {}; }
  /// \brief trigger execution of the RIC control action.
  /// \param[in] req is a RIC control action request (with control header and message).
  /// \return Returns RIC control response.
  virtual async_task<e2sm_ric_control_response> execute_control_request(const e2sm_ric_control_request& req) = 0;
};

class e2sm_handler
{
public:
  virtual ~e2sm_handler() = default;
  /// \brief Handle the packed E2SM Action Definition.
  /// \param[in] buf
  /// \return Returns the unpacked E2SM Action Definition.
  virtual e2sm_action_definition handle_packed_e2sm_action_definition(const ocudu::byte_buffer& buf) = 0;
  /// \brief Handle the packed E2SM Event Trigger Definition.
  /// \param[in] buf
  /// \return Returns the E2SM Event Trigger Definition, with an UNKNOWN RIC service type if it cannot be decoded.
  virtual e2sm_event_trigger_definition handle_packed_event_trigger_definition(const ocudu::byte_buffer& buf) = 0;
  /// \brief Handle the packed E2 RIC Control Request.
  /// \param[in] req E2 RIC Control Request.
  /// \return Returns the unpacked E2SM RIC Control Request.
  virtual e2sm_ric_control_request handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req) = 0;
  /// \brief Pack the E2SM RIC Control Response.
  /// \param[in] response E2SM RIC Control Response.
  /// \return Returns the packed E2 RIC Control Response.
  virtual e2_ric_control_response pack_ric_control_response(const e2sm_ric_control_response& e2sm_response) = 0;
  /// @brief Pack the RAN function description.
  virtual asn1::unbounded_octstring<true> pack_ran_function_description() = 0;

  /// Returns the revision of the RAN function to announce with its description.
  virtual uint16_t get_ran_function_revision() { return 0; }
};

/// Receiver of the changes that a service model makes to the description of its RAN function.
class e2sm_ran_function_update_notifier
{
public:
  virtual ~e2sm_ran_function_update_notifier() = default;

  /// Notifies that the description of a RAN function changed. It is called from the E2 executor.
  virtual void on_ran_function_definition_update(const std::string& oid) = 0;
};

class e2sm_interface
{
public:
  virtual ~e2sm_interface() = default;
  /// \brief gets a reference to the packer for this service model.
  /// \return Returns a reference to the packer.
  virtual e2sm_handler& get_e2sm_packer() = 0;
  /// \brief Check if the requested RIC action is supported.
  /// \param[in] ric_action is a RIC action to be setup.
  /// \return Returns true if action supported by E2SM.
  virtual bool action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action) = 0;
  /// \brief gets a unique_ptr to the e2sm report service for an action.
  /// \param[in] action is a RIC action to be setup (in binary form).
  /// \return Returns a unique_ptr to the e2sm report service.
  virtual std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const ocudu::byte_buffer& action_definition) = 0;

  /// \brief Check if the requested RIC action is supported with the event trigger definition of its subscription.
  ///
  /// The default serves the service models whose actions do not depend on the event trigger.
  /// \param[in] ric_action is a RIC action to be setup.
  /// \param[in] event_trigger_definition is the RIC Event Trigger Definition of the subscription (in binary form).
  /// \return Returns true if action supported by E2SM.
  virtual bool action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action,
                                const ocudu::byte_buffer&                        event_trigger_definition)
  {
    return action_supported(ric_action);
  }

  /// \brief gets a unique_ptr to the e2sm report service for an action and the event trigger of its subscription.
  ///
  /// The default serves the service models whose reports do not depend on the event trigger.
  /// \param[in] action_definition is the RIC Action Definition (in binary form).
  /// \param[in] event_trigger_definition is the RIC Event Trigger Definition of the subscription (in binary form).
  /// \return Returns a unique_ptr to the e2sm report service.
  virtual std::unique_ptr<e2sm_report_service>
  get_e2sm_report_service(const ocudu::byte_buffer& action_definition,
                          const ocudu::byte_buffer& event_trigger_definition)
  {
    return get_e2sm_report_service(action_definition);
  }
  /// \brief add an RIC control service associated with a specific style id.
  /// \param[in] control_service is a RIC control service.
  /// \return Returns true if the control service successfully added.
  virtual bool add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service) = 0;
  /// \brief gets a unique_ptr to the e2sm control service for a control msg.
  /// \param[in] req is a RIC control action request (with control header and message).
  /// \return Returns a unique_ptr to the e2sm report service.
  virtual e2sm_control_service* get_e2sm_control_service(const e2sm_ric_control_request& req) = 0;

  /// \brief Returns true if the RIC Control procedures of the service model run beside the other procedures of the
  /// agent instead of in their queue.
  ///
  /// For a service model that answers a control when the scheduler has passed the slots that the control names: such
  /// a control neither holds up the procedures behind it nor waits for the one before it.
  virtual bool has_concurrent_controls() const { return false; }

  /// \brief Returns true if the RIC Control procedures of the service model run beside the other procedures of the
  /// agent, in one lane of their own and in the order of their arrival.
  ///
  /// For a service model whose controls wait for the slot that they target and whose later control overrides an
  /// earlier one: such a control does not hold up the procedures of the agent, and the controls of the function are
  /// executed in the order in which the RIC sent them.
  virtual bool has_ordered_controls() const { return false; }

  /// \brief Returns false if the RAN function serves no RIC Control at all.
  ///
  /// The RIC Control procedure answers a control of such a function as any control that it does not serve.
  virtual bool serves_controls() const { return true; }

  /// \brief Returns true if the RAN function serves call processes: an INSERT service, whose indications start a call
  /// process that a RIC Control Request then names by its RIC Call Process ID.
  ///
  /// A RIC Control Request that carries a RIC Call Process ID to a function that serves controls and no call process
  /// names no call process of the node: the RIC Control procedure refuses it before any decoding of the service
  /// model, with cause ric-call-process-id-invalid (O-RAN.WG3.TS.E2AP, Section 8.2.4). No service model
  /// of the node serves INSERT today.
  virtual bool serves_call_processes() const { return false; }

  /// Sets the receiver of the changes to the description of the RAN function, for a service model that makes any.
  virtual void set_ran_function_update_notifier(e2sm_ran_function_update_notifier* notifier) {}

  /// \brief Notifies that the TNL association to the Near-RT RIC of the agent went down, or that the RIC removed the
  /// E2 interface. It is called from the E2 executor.
  ///
  /// A service model releases what the RIC held through its controls, for example the logical channels that the
  /// RIC scheduled, so that another RIC or the node can take them at once.
  virtual void on_ric_disconnected() {}

  /// Returns true if the RAN function serves a QUERY service.
  virtual bool serves_queries() const { return false; }

  /// \brief Answers a RIC Query of the RAN function, as per O-RAN.WG3.TS.E2AP.
  ///
  /// The function answers through \c on_answer exactly once. The default refuses every query with the cause RAN
  /// function not supported.
  virtual void
  handle_ric_query(span<const uint8_t> header, span<const uint8_t> definition, e2sm_query_completion on_answer)
  {
    static_cast<void>(header);
    static_cast<void>(definition);
    e2sm_query_answer answer;
    answer.cause.set_ric_service() = asn1::e2ap::cause_ric_service_e::ran_function_not_supported;
    answer.detail                  = "the RAN function has no QUERY service";
    on_answer(std::move(answer));
  }
};
} // namespace ocudu
