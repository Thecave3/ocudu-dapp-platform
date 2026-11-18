// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/llc/e3sm_llc_function.h"
#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include <atomic>
#include <deque>
#include <mutex>

using namespace ocudu;
using namespace ocudu::llc;
using namespace ocudu::dapp::e3;

namespace {

/// Indication that waits for the E3 agent.
struct queued_indication {
  report_style style;
  /// Encoded E3LLC-IndicationData.
  std::vector<uint8_t> payload;
  e3ap_radio_time      radio_time;
  uint64_t             utc_ns;
};

/// \brief Subscription of one dApp to a report of the core.
///
/// The core hands it the reports on its worker thread. The E3 agent drains them from its own.
class e3sm_llc_subscription final : public e3_subscription, public report_sink
{
public:
  explicit e3sm_llc_subscription(uint32_t queue_indications_) : queue_indications(queue_indications_) {}

  ~e3sm_llc_subscription() override
  {
    // The core does not call the sink once its subscription is gone.
    core_subscription.reset();
  }

  std::optional<std::chrono::microseconds> granted_interval() const noexcept override { return interval; }

  bool drain(e3_indication_sink& sink) noexcept override
  {
    while (true) {
      if (not sink.ready()) {
        return false;
      }
      queued_indication next;
      {
        std::lock_guard<std::mutex> lock(mutex);
        // The indications that the core could not queue are reported to the agent, which counts them.
        for (; nof_dropped != 0; --nof_dropped) {
          sink.count_dropped();
        }
        if (queue.empty()) {
          return true;
        }
        next = std::move(queue.front());
        queue.pop_front();
      }
      e3_indication indication;
      indication.telemetry_id = static_cast<uint16_t>(next.style);
      indication.payload      = next.payload;
      indication.radio_time   = next.radio_time;
      static_cast<void>(sink.send(indication));
      last_sent_utc_ns = next.utc_ns;
    }
  }

  void succeed(const e3_subscription& predecessor) noexcept override
  {
    // Both subscriptions received the reports made since this one was admitted. The predecessor delivered its own.
    const auto&                 previous = static_cast<const e3sm_llc_subscription&>(predecessor);
    std::lock_guard<std::mutex> lock(mutex);
    while (not queue.empty() and queue.front().utc_ns != 0 and queue.front().utc_ns <= previous.last_sent_utc_ns) {
      queue.pop_front();
    }
  }

  // See interface for documentation.
  void on_report(const report& indication) noexcept override
  {
    try {
      asn1::e3sm_llc::e3_llc_ind_data_s data;
      if (not data.ind_hdr.append(indication.indication_header) or
          not data.ind_msg.append(indication.indication_message)) {
        count_drop();
        return;
      }
      byte_buffer   buffer;
      asn1::bit_ref bref(buffer);
      if (data.pack(bref) != asn1::OCUDUASN_SUCCESS) {
        count_drop();
        return;
      }
      queued_indication queued;
      queued.style = indication.style;
      queued.payload.assign(buffer.begin(), buffer.end());
      queued.radio_time.frame           = indication.slot.sfn;
      queued.radio_time.slot            = indication.slot.slot;
      queued.radio_time.slots_per_frame = static_cast<uint16_t>(10U << indication.slot.numerology);
      queued.radio_time.hyper_frame     = indication.slot.hyper_sfn;
      queued.radio_time.cell            = static_cast<uint16_t>(indication.cell_index);
      if (indication.utc_ns != 0) {
        queued.radio_time.utc_ns = indication.utc_ns;
      }
      queued.utc_ns = indication.utc_ns;

      std::lock_guard<std::mutex> lock(mutex);
      if (queue.size() >= queue_indications) {
        // The dApp does not keep up: the oldest report goes.
        queue.pop_front();
        ++nof_dropped;
      }
      queue.push_back(std::move(queued));
    } catch (...) {
      count_drop();
    }
  }

  std::unique_ptr<subscription>            core_subscription;
  std::optional<std::chrono::microseconds> interval;

private:
  void count_drop() noexcept
  {
    std::lock_guard<std::mutex> lock(mutex);
    ++nof_dropped;
  }

  const uint32_t                queue_indications;
  std::mutex                    mutex;
  std::deque<queued_indication> queue;
  /// Indications lost since the agent last drained the subscription.
  uint64_t nof_dropped = 0;
  /// UTC of the last indication handed to the agent. Touched by the worker of the agent only.
  uint64_t last_sent_utc_ns = 0;
};

class e3sm_llc_function final : public e3_ran_function
{
public:
  explicit e3sm_llc_function(e3sm_llc_function_config config_) : config(std::move(config_))
  {
    function.ran_function_identifier = config.ran_function_id;
    function.ran_function_name       = e3sm_llc_ran_function_name;
    function.ran_function_version    = specification_version;
    function.ran_function_oid.assign(ran_function_oid_arcs.begin(), ran_function_oid_arcs.end());
    function.ran_function_data = config.service->ran_function_definition();
    // The telemetry identifiers are the RIC Style Types of the REPORT styles that the core offers.
    for (const report_style style : {report_style::information_copy, report_style::measurements}) {
      if (config.service->offers(style)) {
        function.telemetry_identifiers.push_back(static_cast<uint16_t>(style));
      }
    }
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    static_cast<void>(context);
    const auto refuse = [](e3ap_cause cause, std::string detail) {
      return e3_subscription_admission::refuse(cause, std::move(detail));
    };
    if (request.delivery_mode == e3ap_delivery_mode::by_reference) {
      return refuse(e3ap_cause::invalid_request, "E3SM-LLC delivers its reports in band");
    }
    if (request.telemetry_identifiers.size() != 1) {
      return refuse(e3ap_cause::invalid_request,
                    "an E3SM-LLC subscription names one telemetry identifier: the REPORT style of its action");
    }
    if (request.subscription_data.empty()) {
      return refuse(e3ap_cause::invalid_request,
                    "an E3SM-LLC subscription carries E3LLC-SubscriptionData: the E2SM-LLC event trigger definition "
                    "and action definition");
    }
    asn1::e3sm_llc::e3_llc_subscription_data_s data;
    {
      auto buffer = byte_buffer::create(request.subscription_data);
      if (not buffer.has_value()) {
        return refuse(e3ap_cause::resource_exhausted, "out of memory");
      }
      asn1::cbit_ref bref(buffer.value());
      if (data.unpack(bref) != asn1::OCUDUASN_SUCCESS) {
        return refuse(e3ap_cause::invalid_request, "subscriptionData is not E3LLC-SubscriptionData");
      }
    }
    const std::vector<uint8_t> trigger(data.event_trigger.begin(), data.event_trigger.end());
    const std::vector<uint8_t> action(data.action_definition.begin(), data.action_definition.end());

    subscription_request core_request;
    core_request.event_trigger     = trigger;
    core_request.action_definition = action;
    if (request.time_alignment.has_value()) {
      core_request.alignment = slot_alignment{request.time_alignment->every_n_slots, request.time_alignment->phase};
      if (request.time_alignment->cell.has_value()) {
        if (*request.time_alignment->cell >= MAX_NOF_DU_CELLS) {
          return refuse(e3ap_cause::invalid_request, "timeAlignment names a cell that the DU does not serve");
        }
        core_request.cell = to_du_cell_index(*request.time_alignment->cell);
      }
    }

    std::unique_ptr<e3sm_llc_subscription> created;
    try {
      created = std::make_unique<e3sm_llc_subscription>(config.queue_indications);
    } catch (...) {
      return refuse(e3ap_cause::resource_exhausted, "out of memory");
    }
    admission admitted = config.service->subscribe(core_request, *created);
    if (admitted.admitted == nullptr) {
      switch (admitted.cause) {
        case refusal::resources_unavailable:
          return refuse(e3ap_cause::resource_exhausted, std::move(admitted.detail));
        default:
          return refuse(e3ap_cause::invalid_request, std::move(admitted.detail));
      }
    }
    created->core_subscription = std::move(admitted.admitted);
    created->interval          = created->core_subscription->period();

    if (static_cast<uint16_t>(created->core_subscription->style()) != request.telemetry_identifiers.front()) {
      return refuse(e3ap_cause::invalid_request,
                    "the telemetry identifier is not the REPORT style of the action definition");
    }
    if (request.periodicity.has_value()) {
      // The period is that of the event trigger, or of timeAlignment. A different one cannot be honoured silently.
      if (created->interval.has_value() ? *request.periodicity != *created->interval
                                        : request.periodicity->count() != 0) {
        return refuse(e3ap_cause::invalid_request,
                      created->interval.has_value()
                          ? "periodicity differs from the period of the reports, " +
                                std::to_string(created->interval->count()) +
                                " us: the reporting period of the event trigger or the grid of timeAlignment sets it"
                          : "a report that follows events has no period");
      }
    }
    return {std::move(created), e3ap_cause::unspecified, {}};
  }

private:
  e3sm_llc_function_config     config;
  e3ap_ran_function_definition function;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::llc::create_e3sm_llc_function(e3sm_llc_function_config config)
{
  if (config.service == nullptr or
      not(config.service->offers(report_style::measurements) or config.service->offers(report_style::information_copy))) {
    return nullptr;
  }
  return std::make_shared<e3sm_llc_function>(std::move(config));
}
