// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "e2sm_llc_impl.h"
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

    llc::subscription_request request;
    request.event_trigger     = event_trigger;
    request.action_definition = action_definition;
    llc::admission admitted   = service->subscribe(request, *this);
    if (admitted.admitted == nullptr) {
      logger.error("E2SM-LLC: the reports of a subscribed action cannot start: {}", admitted.detail);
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
  void on_report(const llc::report& indication) noexcept override
  {
    auto header  = byte_buffer::create(indication.indication_header);
    auto message = byte_buffer::create(indication.indication_message);
    if (not header.has_value() or not message.has_value()) {
      nof_dropped.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (not e2_exec.defer(
            [state = shared, hdr = std::move(header.value()), msg = std::move(message.value())]() mutable {
              if (state->sender != nullptr) {
                state->sender->send_report(hdr, msg);
              }
            })) {
      nof_dropped.fetch_add(1, std::memory_order_relaxed);
    }
  }

private:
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
  std::unique_ptr<llc::subscription>      subscription;
  /// Reports that did not reach the E2 executor.
  std::atomic<uint64_t> nof_dropped{0};
};

std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

} // namespace

e2sm_llc_impl::e2sm_llc_impl(ocudulog::basic_logger&           logger_,
                             e2sm_llc_asn1_packer&             packer_,
                             std::shared_ptr<llc::llc_service> service_,
                             task_executor&                    e2_exec_) :
  logger(logger_), packer(packer_), service(std::move(service_)), e2_exec(e2_exec_)
{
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

std::unique_ptr<e2sm_report_service>
e2sm_llc_impl::get_e2sm_report_service(const byte_buffer& action_definition,
                                       const byte_buffer& event_trigger_definition)
{
  return std::make_unique<e2sm_llc_report_service>(
      logger, service, e2_exec, to_octets(event_trigger_definition), to_octets(action_definition));
}

bool e2sm_llc_impl::add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service)
{
  return false;
}

e2sm_control_service* e2sm_llc_impl::get_e2sm_control_service(const e2sm_ric_control_request& req)
{
  return nullptr;
}
