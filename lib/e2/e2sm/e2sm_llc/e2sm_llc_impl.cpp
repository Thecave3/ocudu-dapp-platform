// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_llc_impl.h"
#include "ocudu/support/async/manual_event.h"
#include <atomic>

using namespace asn1::e2ap;
using namespace ocudu;

namespace {

/// \brief Report service of one subscribed E2SM-LLC action.
///
/// The core makes the reports on its worker thread. The service sends each as a RIC Indication from the E2 executor.
class e2sm_llc_report_service final : public e2sm_report_service, public llc::report_sink
{
public:
  e2sm_llc_report_service(ocudulog::basic_logger&           logger_,
                          std::shared_ptr<llc::llc_service> service_,
                          task_executor&                    e2_exec_,
                          std::vector<uint8_t>              event_trigger_,
                          std::vector<uint8_t>              action_definition_) :
    logger(logger_),
    service(std::move(service_)),
    e2_exec(e2_exec_),
    event_trigger(std::move(event_trigger_)),
    action_definition(std::move(action_definition_)),
    shared(std::make_shared<shared_state>())
  {
  }

  ~e2sm_llc_report_service() override
  {
    // The core does not call the sink once the subscription is gone. The indications that are still queued for the E2
    // executor find no sender.
    subscription.reset();
    shared->sender = nullptr;
  }

  // See interface for documentation.
  bool start_event_driven_reports(std::unique_ptr<e2sm_indication_sender> sender_) override
  {
    subscription.reset();
    sender         = std::move(sender_);
    shared->sender = sender.get();
    // A RIC on the host may have asked for delivery by reference: the core then hands over reports up to a
    // row of the bulk plane.
    bulk = sender->bulk_delivery();

    llc::subscription_request request;
    request.event_trigger     = event_trigger;
    request.action_definition = action_definition;
    llc::admission admitted   = service->subscribe(request, *this);
    if (admitted.admitted == nullptr) {
      logger.error("E2SM-LLC: the reports of a subscribed action cannot start: {}", admitted.detail);
      // The E2 node asks the RIC to remove the action, or the subscription if it has no other.
      asn1::e2ap::cause_c cause;
      cause.set_ric_request().value = asn1::e2ap::cause_ric_request_opts::unspecified;
      sender->end_reports(cause);
    }
    subscription = std::move(admitted.admitted);
    return true;
  }

  // The reports follow the core, not the period of the subscription procedure.
  bool        collect_measurements() override { return false; }
  bool        is_ind_msg_ready() override { return false; }
  byte_buffer get_indication_message() override { return {}; }
  byte_buffer get_indication_header() override { return {}; }

  // See interface for documentation.
  size_t maximum_report_bytes() const noexcept override
  {
    return bulk != nullptr ? bulk->maximum_report_bytes() : e2sm_maximum_report_bytes;
  }

  // See interface for documentation.
  void on_report(const llc::report& indication) noexcept override
  {
    // The age of the report, which decides whether it is still worth sending, starts here.
    auto produced = std::chrono::steady_clock::now();
    if (bulk != nullptr) {
      send_bulk(indication.indication_header, indication.indication_message, produced);
      return;
    }
    auto header  = byte_buffer::create(indication.indication_header);
    auto message = byte_buffer::create(indication.indication_message);
    if (not header.has_value() or not message.has_value()) {
      count_drop();
      return;
    }
    if (not e2_exec.defer(
            [state = shared, hdr = std::move(header.value()), msg = std::move(message.value()), produced]() mutable {
              if (state->sender != nullptr) {
                state->sender->send_report_made_at(hdr, msg, produced);
              }
            })) {
      count_drop();
    }
  }

private:
  /// \brief Sends a report of an action that asked for delivery by reference.
  ///
  /// The indication message goes to a row of the bulk plane when it can; otherwise it travels in band, unless it
  /// exceeds what one E2AP PDU carries.
  void send_bulk(span<const uint8_t>                   ind_header,
                 span<const uint8_t>                   ind_message,
                 std::chrono::steady_clock::time_point produced) noexcept
  {
    e2sm_bulk_outcome outcome = bulk->deliver(ind_header, ind_message);
    if (outcome.header.empty() or
        (not outcome.by_reference and outcome.header.size() + ind_message.size() > e2sm_maximum_report_bytes)) {
      count_drop();
      return;
    }
    auto header  = byte_buffer::create(outcome.header);
    auto message = outcome.by_reference ? expected<byte_buffer>(byte_buffer{}) : byte_buffer::create(ind_message);
    if (not header.has_value() or not message.has_value()) {
      count_drop();
      return;
    }
    if (not e2_exec.defer(
            [state = shared, hdr = std::move(header.value()), msg = std::move(message.value()), produced]() mutable {
              if (state->sender != nullptr) {
                state->sender->send_bulk_report_made_at(hdr, msg, produced);
              }
            })) {
      count_drop();
    }
  }

  /// Counts a report that did not reach the E2 executor. The sender exists while the core may call the sink.
  void count_drop() noexcept
  {
    nof_dropped.fetch_add(1, std::memory_order_relaxed);
    if (sender != nullptr) {
      sender->count_dropped();
    }
  }

  /// State that the tasks dispatched to the E2 executor share with the service, and that outlives it.
  struct shared_state {
    /// Sender of the action, or null once the service is destroyed. Read and written by the E2 executor.
    e2sm_indication_sender* sender = nullptr;
  };

  ocudulog::basic_logger&                 logger;
  std::shared_ptr<llc::llc_service>       service;
  task_executor&                          e2_exec;
  const std::vector<uint8_t>              event_trigger;
  const std::vector<uint8_t>              action_definition;
  std::shared_ptr<shared_state>           shared;
  std::unique_ptr<e2sm_indication_sender> sender;
  /// Delivery by reference of the sender, or nullptr.
  e2sm_bulk_delivery*                bulk = nullptr;
  std::unique_ptr<llc::subscription> subscription;
  /// Reports that did not reach the E2 executor.
  std::atomic<uint64_t> nof_dropped{0};
};

std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Maps the cause for which the core did not execute a control to the cause of a RIC Control Failure.
cause_c to_e2ap_cause(llc::control_cause cause)
{
  cause_c out;
  switch (cause) {
    case llc::control_cause::header_invalid:
    case llc::control_cause::message_invalid:
      out.set_ric_request() = cause_ric_request_e::ctrl_msg_invalid;
      break;
    case llc::control_cause::not_enabled:
    case llc::control_cause::not_supported:
      out.set_ric_request() = cause_ric_request_e::action_not_supported;
      break;
    case llc::control_cause::overloaded:
      out.set_ric_request() = cause_ric_request_e::function_res_limit;
      break;
    case llc::control_cause::not_ready:
      out.set_ric_request() = cause_ric_request_e::sys_not_ready;
      break;
    case llc::control_cause::timeout:
      out.set_ric_request() = cause_ric_request_e::ctrl_timer_expired;
      break;
    case llc::control_cause::ue_unknown:
    case llc::control_cause::not_owner:
    case llc::control_cause::target_missed:
    case llc::control_cause::refused:
    case llc::control_cause::none:
      // E2AP has no cause for a control that names an unknown UE, a channel of another controller or a slot that has
      // passed. The text of the core goes to the log of the node.
      out.set_ric_request() = cause_ric_request_e::ctrl_failed_to_execute;
      break;
  }
  return out;
}

/// \brief Control service of E2SM-LLC: hands a RIC Control Request to the core and answers with its outcome.
///
/// The core answers when the scheduler has passed the slots that the control names. The wait is that of the core,
/// which bounds it.
class e2sm_llc_control_service final : public e2sm_control_service
{
public:
  e2sm_llc_control_service(ocudulog::basic_logger&           logger_,
                           std::shared_ptr<llc::llc_service> service_,
                           task_executor&                    e2_exec_) :
    logger(logger_), service(std::move(service_)), e2_exec(e2_exec_)
  {
  }

  // See interface for documentation.
  uint32_t                                        get_style_type() override { return 1; }
  asn1::e2sm::ran_function_definition_ctrl_item_s get_control_style_definition() override { return {}; }
  bool add_e2sm_rc_control_action_executor(std::unique_ptr<e2sm_control_action_executor> act_executor) override
  {
    return false;
  }
  bool control_request_supported(const e2sm_ric_control_request& req) override
  {
    // The core tells what it does not read or serve, with a cause of its own.
    return req.service_model == e2sm_service_model_t::LLC;
  }

  async_task<e2sm_ric_control_response> execute_control_request(const e2sm_ric_control_request& req) override
  {
    return launch_async(
        [this,
         ric     = req.ric_index,
         header  = req.ctrl_hdr_octets,
         message = req.ctrl_msg_octets,
         wait    = std::shared_ptr<manual_event<llc::control_outcome>>{},
         outcome = llc::control_outcome{}](coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
          CORO_BEGIN(ctx);

          wait = std::make_shared<manual_event<llc::control_outcome>>();
          {
            llc::control_request request;
            // Each RIC of the node is a controller of its own: a logical channel that one RIC delegated is not
            // released or added by another.
            request.controller = e2sm_llc_impl::controller_of(ric);
            request.header     = header;
            request.message    = message;
            // The outcome comes from the caller or from the control thread of the core. It reaches the wait through the
            // E2 executor, and only while the procedure is still there.
            service->execute_control(request,
                                     [&exec = e2_exec, weak = std::weak_ptr<manual_event<llc::control_outcome>>(wait)](
                                         llc::control_outcome&& result) {
                                       bool dispatched = exec.defer([weak, result = std::move(result)]() mutable {
                                         if (std::shared_ptr<manual_event<llc::control_outcome>> event = weak.lock()) {
                                           event->set(std::move(result));
                                         }
                                       });
                                       (void)dispatched;
                                     });
          }

          CORO_AWAIT_VALUE(outcome, *wait);

          e2sm_ric_control_response response   = {};
          response.service_model               = e2sm_service_model_t::LLC;
          response.ric_call_process_id_present = false;
          response.success                     = outcome.success;
          response.ctrl_outcome_octets         = std::move(outcome.outcome);
          // The audit says which controller holds what the control named.
          response.detail = outcome.detail;
          if (not outcome.success) {
            response.cause = to_e2ap_cause(outcome.cause);
            logger.info("E2SM-LLC: control not executed: {}", outcome.detail);
          }
          CORO_RETURN(response);
        });
  }

private:
  ocudulog::basic_logger&           logger;
  std::shared_ptr<llc::llc_service> service;
  task_executor&                    e2_exec;
};

} // namespace

e2sm_llc_impl::e2sm_llc_impl(ocudulog::basic_logger&           logger_,
                             e2sm_llc_asn1_packer&             packer_,
                             std::shared_ptr<llc::llc_service> service_,
                             task_executor&                    e2_exec_,
                             bool                              control_enabled_,
                             unsigned                          ric_index_) :
  logger(logger_), packer(packer_), service(std::move(service_)), e2_exec(e2_exec_), ric_index(ric_index_)
{
  // A function that executes no control has no control service: a RIC Control Request is then answered with a
  // failure, as for any function without the service.
  if (control_enabled_ and service->offers(llc::control_style::logical_channel_handling)) {
    control_service = std::make_unique<e2sm_llc_control_service>(logger, service, e2_exec);
  }
}

void e2sm_llc_impl::on_ric_disconnected()
{
  if (control_service == nullptr) {
    return;
  }
  // The logical channels that the RIC held return to the scheduler of the DU at the next slot, rather than at the end
  // of the watchdog, so that another controller may delegate them.
  service->release_controller(controller_of(ric_index));
}

e2sm_handler& e2sm_llc_impl::get_e2sm_packer()
{
  return packer;
}

bool e2sm_llc_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action)
{
  // An action of E2SM-LLC has no meaning without the event trigger of its subscription.
  logger.info("E2SM-LLC: action {} not admitted: its event trigger definition is not known", ric_action.ric_action_id);
  return false;
}

bool e2sm_llc_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action,
                                     const byte_buffer&                   event_trigger_definition)
{
  if (ric_action.ric_action_type != ric_action_type_e::report) {
    logger.info("E2SM-LLC has no insert or policy service, action {} not admitted", ric_action.ric_action_id);
    return false;
  }
  const std::vector<uint8_t> trigger = to_octets(event_trigger_definition);
  const std::vector<uint8_t> action  = to_octets(ric_action.ric_action_definition);
  if (action.empty()) {
    logger.info("E2SM-LLC: action {} not admitted: it has no action definition", ric_action.ric_action_id);
    return false;
  }
  llc::subscription_request request;
  request.event_trigger     = trigger;
  request.action_definition = action;
  std::string detail;
  if (service->check(request, &detail) != llc::refusal::none) {
    logger.info("E2SM-LLC: action {} not admitted: {}", ric_action.ric_action_id, detail);
    return false;
  }
  return true;
}

std::unique_ptr<e2sm_report_service> e2sm_llc_impl::get_e2sm_report_service(const byte_buffer& action_definition)
{
  return nullptr;
}

std::unique_ptr<e2sm_report_service> e2sm_llc_impl::get_e2sm_report_service(const byte_buffer& action_definition,
                                                                            const byte_buffer& event_trigger_definition)
{
  return std::make_unique<e2sm_llc_report_service>(
      logger, service, e2_exec, to_octets(event_trigger_definition), to_octets(action_definition));
}

bool e2sm_llc_impl::add_e2sm_control_service(std::unique_ptr<e2sm_control_service> /*service*/)
{
  return false;
}

e2sm_control_service* e2sm_llc_impl::get_e2sm_control_service(const e2sm_ric_control_request& req)
{
  return control_service.get();
}
