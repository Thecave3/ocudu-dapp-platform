// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/e2/e2sm/e2sm_core_adapter.h"
#include "ocudu/support/async/manual_event.h"
#include <atomic>

using namespace asn1::e2ap;
using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

/// Maps the outcome of a control onto the cause of a RIC Control Failure, as per O-RAN.WG3.TS.E2AP, Section 9.2.1.
cause_c to_e2ap_cause(control_status status)
{
  cause_c cause;
  switch (status) {
    case control_status::invalid_request:
      cause.set_ric_request().value = cause_ric_request_e::ctrl_msg_invalid;
      break;
    case control_status::not_supported:
      cause.set_ric_request().value = cause_ric_request_e::action_not_supported;
      break;
    case control_status::resources_unavailable:
      cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
      break;
    case control_status::target_slot_missed:
    case control_status::failed:
      cause.set_ric_request().value = cause_ric_request_e::ctrl_failed_to_execute;
      break;
    default:
      cause.set_ric_request().value = cause_ric_request_e::unspecified;
      break;
  }
  return cause;
}

/// Encoder and decoder of the E2AP fields of a service model whose core reads and writes the octets.
class e2sm_core_packer final : public e2sm_handler
{
public:
  e2sm_core_packer(std::shared_ptr<ran_function_core>  core_,
                   ocudulog::basic_logger&             logger_,
                   std::optional<std::vector<uint8_t>> announced_definition_ = std::nullopt) :
    core(std::move(core_)), logger(logger_), announced_definition(std::move(announced_definition_))
  {
  }

  e2sm_action_definition handle_packed_e2sm_action_definition(const byte_buffer& action_definition) override
  {
    // The core decodes the action definition together with the event trigger of its subscription.
    e2sm_action_definition action_def;
    action_def.service_model = e2sm_service_model_t::UNKNOWN_SM;
    return action_def;
  }

  e2sm_event_trigger_definition handle_packed_event_trigger_definition(const byte_buffer& buf) override
  {
    e2sm_event_trigger_definition definition = {};
    definition.ric_service_type              = e2sm_event_trigger_definition::UNKNOWN;
    definition.report_period                 = 0;
    const std::vector<uint8_t> octets        = to_octets(buf);
    subscription_request       request;
    request.event_trigger = octets;
    std::string detail;
    if (core->check(request, &detail) != refusal::none) {
      logger.info("{}: Event trigger definition not supported: {}", core->definition().short_name, detail);
      return definition;
    }
    definition.ric_service_type = e2sm_event_trigger_definition::REPORT;
    // The core makes the reports at their period, for the subscribers of every interface at once.
    definition.event_driven = true;
    return definition;
  }

  e2sm_ric_control_request handle_packed_ric_control_request(const ric_ctrl_request_s& req) override
  {
    e2sm_ric_control_request request = {};
    request.service_model            = e2sm_service_model_t::UNKNOWN_SM;
    // A core serves no INSERT: the RIC Control procedure refuses a control that carries a RIC Call Process ID before it
    // gets here.
    request.ric_call_process_id_present  = false;
    request.ric_ctrl_ack_request_present = req->ric_ctrl_ack_request_present;
    request.ric_ctrl_ack_request =
        req->ric_ctrl_ack_request_present and req->ric_ctrl_ack_request.value == ric_ctrl_ack_request_e::ack;
    request.ctrl_hdr_octets = to_octets(req->ric_ctrl_hdr);
    request.ctrl_msg_octets = to_octets(req->ric_ctrl_msg);
    return request;
  }

  e2_ric_control_response pack_ric_control_response(const e2sm_ric_control_response& e2sm_response) override
  {
    e2_ric_control_response response = {};
    response.success                 = e2sm_response.success;
    const bool with_outcome          = not e2sm_response.ctrl_outcome_octets.empty();
    if (e2sm_response.success) {
      response.ack->ric_ctrl_outcome_present =
          with_outcome and response.ack->ric_ctrl_outcome.append(e2sm_response.ctrl_outcome_octets);
    } else {
      response.failure->cause = e2sm_response.cause;
      response.failure->ric_ctrl_outcome_present =
          with_outcome and response.failure->ric_ctrl_outcome.append(e2sm_response.ctrl_outcome_octets);
    }
    return response;
  }

  asn1::unbounded_octstring<true> pack_ran_function_description() override
  {
    asn1::unbounded_octstring<true> description;
    const auto& octets = announced_definition.has_value() ? *announced_definition : core->definition().encoded;
    if (octets.empty() or not description.append(span<const uint8_t>(octets))) {
      logger.error("{}: Failed to pack the RAN function description", core->definition().short_name);
      description.clear();
    }
    return description;
  }

  uint16_t get_ran_function_revision() override { return core->definition().revision; }

private:
  std::shared_ptr<ran_function_core> core;
  ocudulog::basic_logger&            logger;
  /// Definition that the agent announces instead of the one that the core encodes.
  const std::optional<std::vector<uint8_t>> announced_definition;
};

/// \brief Report service of one subscribed action.
///
/// The core makes the reports on a thread of its own. The service sends each as a RIC Indication from the E2 executor.
class e2sm_core_report_service final : public e2sm_report_service, public report_sink
{
public:
  e2sm_core_report_service(ocudulog::basic_logger&            logger_,
                           std::shared_ptr<ran_function_core> core_,
                           task_executor&                     e2_exec_,
                           std::vector<uint8_t>               event_trigger_,
                           std::vector<uint8_t>               action_definition_) :
    logger(logger_),
    core(std::move(core_)),
    e2_exec(e2_exec_),
    event_trigger(std::move(event_trigger_)),
    action_definition(std::move(action_definition_)),
    shared(std::make_shared<shared_state>())
  {
  }

  ~e2sm_core_report_service() override
  {
    // The core does not call the sink once the subscription is gone. The indications that are still queued for the E2
    // executor find no sender.
    core_subscription.reset();
    shared->sender = nullptr;
  }

  // See interface for documentation.
  bool start_event_driven_reports(std::unique_ptr<e2sm_indication_sender> sender_) override
  {
    core_subscription.reset();
    sender         = std::move(sender_);
    shared->sender = sender.get();
    // A RIC on the host may have asked for delivery by reference: the core then hands over reports up to a
    // row of the bulk plane.
    bulk = sender->bulk_delivery();

    subscription_request request;
    request.event_trigger     = event_trigger;
    request.action_definition = action_definition;
    admission admitted        = core->subscribe(request, *this);
    if (admitted.admitted == nullptr) {
      logger.error(
          "{}: the reports of a subscribed action cannot start: {}", core->definition().short_name, admitted.detail);
      // The E2 node asks the RIC to remove the action, or the subscription if it has no other.
      asn1::e2ap::cause_c cause;
      cause.set_ric_request().value = asn1::e2ap::cause_ric_request_opts::unspecified;
      sender->end_reports(cause);
    }
    core_subscription = std::move(admitted.admitted);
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
  void on_report(const report& indication) noexcept override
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
                state->nof_sent.fetch_add(1, std::memory_order_relaxed);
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
    shared->nof_dropped.fetch_add(1, std::memory_order_relaxed);
    if (sender != nullptr) {
      sender->count_dropped();
    }
  }

  /// State that the tasks dispatched to the E2 executor share with the service, and that outlives it.
  struct shared_state {
    /// Sender of the action, or null once the service is destroyed. Read and written by the E2 executor.
    e2sm_indication_sender* sender = nullptr;
    /// Reports sent as RIC Indications.
    std::atomic<uint64_t> nof_sent{0};
    /// Reports that did not reach the E2 executor.
    std::atomic<uint64_t> nof_dropped{0};
  };

  ocudulog::basic_logger&                 logger;
  std::shared_ptr<ran_function_core>      core;
  task_executor&                          e2_exec;
  const std::vector<uint8_t>              event_trigger;
  const std::vector<uint8_t>              action_definition;
  std::shared_ptr<shared_state>           shared;
  std::unique_ptr<e2sm_indication_sender> sender;
  /// Delivery by reference of the sender, or nullptr.
  e2sm_bulk_delivery*           bulk = nullptr;
  std::unique_ptr<subscription> core_subscription;
};

/// Control service that hands the octets of every RIC Control Request of the function to the core.
class e2sm_core_control_service final : public e2sm_control_service
{
public:
  e2sm_core_control_service(std::shared_ptr<ran_function_core> core_, task_executor& e2_exec_) :
    core(std::move(core_)), e2_exec(e2_exec_)
  {
  }

  // The core serves several styles: the header of a request states which one.
  uint32_t                                        get_style_type() override { return 0; }
  asn1::e2sm::ran_function_definition_ctrl_item_s get_control_style_definition() override { return {}; }
  bool add_e2sm_rc_control_action_executor(std::unique_ptr<e2sm_control_action_executor> act_executor) override
  {
    return false;
  }

  bool control_request_supported(const e2sm_ric_control_request& req) override
  {
    return not req.ctrl_hdr_octets.empty() and core->authorises(origin(req.ric_index), 0);
  }

  async_task<e2sm_ric_control_response> execute_control_request(const e2sm_ric_control_request& req) override
  {
    return launch_async(
        [this,
         ric    = req.ric_index,
         hdr    = req.ctrl_hdr_octets,
         msg    = req.ctrl_msg_octets,
         guard  = abandon_guard{std::make_shared<wait>()},
         waiter = static_cast<wait*>(nullptr)](coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
          CORO_BEGIN(ctx);
          waiter = guard.state.get();
          {
            control_request request;
            request.origin  = origin(ric);
            request.header  = hdr;
            request.message = msg;
            // The core answers during the call or later from its own thread. Either way the coroutine resumes on the E2
            // executor, and only if it still exists.
            core->execute(request, [state = guard.state, exec = &e2_exec](const control_outcome& outcome) {
              if (not exec->defer([state, outcome]() {
                    if (not state->abandoned) {
                      state->done.set(outcome);
                    }
                  })) {
                state->lost.store(true, std::memory_order_relaxed);
              }
            });
          }
          CORO_AWAIT(waiter->done);
          CORO_RETURN(to_response(waiter->done.get()));
        });
  }

private:
  /// State of one control in flight, shared by the coroutine and the completion.
  struct wait {
    manual_event<control_outcome> done;
    /// Set when the coroutine is destroyed before the outcome arrives. Touched by the E2 executor only.
    bool              abandoned = false;
    std::atomic<bool> lost{false};
  };

  /// Marks the control as abandoned when the coroutine that waits for it is destroyed.
  struct abandon_guard {
    std::shared_ptr<wait> state;

    explicit abandon_guard(std::shared_ptr<wait> state_) : state(std::move(state_)) {}
    abandon_guard(abandon_guard&&) noexcept            = default;
    abandon_guard& operator=(abandon_guard&&) noexcept = default;
    ~abandon_guard()
    {
      if (state != nullptr) {
        state->abandoned = true;
      }
    }
  };

  /// Returns the origin of a control of the Near-RT RIC of the given index among the RICs of the node.
  static control_origin origin(unsigned ric_index)
  {
    control_origin result;
    result.interface = control_interface::e2;
    result.peer      = ric_index;
    return result;
  }

  static e2sm_ric_control_response to_response(const control_outcome& outcome)
  {
    e2sm_ric_control_response response   = {};
    response.service_model               = e2sm_service_model_t::UNKNOWN_SM;
    response.success                     = is_applied(outcome.status);
    response.ric_call_process_id_present = false;
    response.ric_ctrl_outcome_present    = not outcome.outcome.empty();
    response.ctrl_outcome_octets         = outcome.outcome;
    response.detail                      = outcome.detail;
    if (not response.success) {
      response.cause = to_e2ap_cause(outcome.status);
    } else if (outcome.slot.valid()) {
      response.applied_slot = outcome.slot;
    }
    return response;
  }

  std::shared_ptr<ran_function_core> core;
  task_executor&                     e2_exec;
};

/// E2 service model that an adapter of a RAN function core serves.
class e2sm_core_impl final : public e2sm_interface
{
public:
  e2sm_core_impl(ocudulog::basic_logger&            logger_,
                 e2sm_core_packer&                  packer_,
                 std::shared_ptr<ran_function_core> core_,
                 task_executor&                     e2_exec_) :
    logger(logger_), packer(packer_), core(std::move(core_)), e2_exec(e2_exec_), control_service(core, e2_exec_)
  {
  }

  e2sm_handler& get_e2sm_packer() override { return packer; }

  bool action_supported(const ric_action_to_be_setup_item_s& ric_action) override
  {
    // An action of a core has no meaning without the event trigger of its subscription.
    logger.info("{}: action {} not admitted: its event trigger definition is not known",
                core->definition().short_name,
                ric_action.ric_action_id);
    return false;
  }

  bool action_supported(const ric_action_to_be_setup_item_s& ric_action,
                        const byte_buffer&                   event_trigger_definition) override
  {
    const std::string& name = core->definition().short_name;
    if (ric_action.ric_action_type != ric_action_type_e::report) {
      logger.info("{} has no insert or policy service, action {} not admitted", name, ric_action.ric_action_id);
      return false;
    }
    const std::vector<uint8_t> trigger = to_octets(event_trigger_definition);
    const std::vector<uint8_t> action  = to_octets(ric_action.ric_action_definition);
    if (action.empty()) {
      logger.info("{}: action {} not admitted: it has no action definition", name, ric_action.ric_action_id);
      return false;
    }
    subscription_request request;
    request.event_trigger     = trigger;
    request.action_definition = action;
    std::string detail;
    if (core->check(request, &detail) != refusal::none) {
      logger.info("{}: action {} not admitted: {}", name, ric_action.ric_action_id, detail);
      return false;
    }
    return true;
  }

  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const byte_buffer& action_definition) override
  {
    return nullptr;
  }

  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const byte_buffer& action_definition,
                                                               const byte_buffer& event_trigger_definition) override
  {
    return std::make_unique<e2sm_core_report_service>(
        logger, core, e2_exec, to_octets(event_trigger_definition), to_octets(action_definition));
  }

  bool add_e2sm_control_service(std::unique_ptr<e2sm_control_service> service) override { return false; }

  bool serves_controls() const override { return not core->definition().control_styles.empty(); }

  e2sm_control_service* get_e2sm_control_service(const e2sm_ric_control_request& req) override
  {
    return core->definition().control_styles.empty() ? nullptr : &control_service;
  }

private:
  ocudulog::basic_logger&            logger;
  e2sm_core_packer&                  packer;
  std::shared_ptr<ran_function_core> core;
  task_executor&                     e2_exec;
  e2sm_core_control_service          control_service;
};

} // namespace

e2sm_module ocudu::create_e2sm_core_module(uint16_t                            ran_function_id,
                                           std::shared_ptr<ran_function_core>  core,
                                           task_executor&                      e2_exec,
                                           ocudulog::basic_logger&             logger,
                                           std::optional<std::vector<uint8_t>> announced_definition)
{
  auto        packer = std::make_unique<e2sm_core_packer>(core, logger, std::move(announced_definition));
  auto        iface  = std::make_unique<e2sm_core_impl>(logger, *packer, core, e2_exec);
  std::string oid    = core->definition().oid;
  return e2sm_module{ran_function_id, std::move(oid), std::move(packer), std::move(iface)};
}

std::unique_ptr<e2sm_report_service> ocudu::create_e2sm_core_report_service(ocudulog::basic_logger&            logger,
                                                                            std::shared_ptr<ran_function_core> core,
                                                                            task_executor&                     e2_exec,
                                                                            const byte_buffer& event_trigger_definition,
                                                                            const byte_buffer& action_definition)
{
  return std::make_unique<e2sm_core_report_service>(
      logger, std::move(core), e2_exec, to_octets(event_trigger_definition), to_octets(action_definition));
}
