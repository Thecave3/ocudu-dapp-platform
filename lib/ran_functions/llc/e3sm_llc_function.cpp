// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/llc/e3sm_llc_function.h"
#include "ocudu/asn1/e2sm_llc/e2sm_llc.h"
#include "ocudu/asn1/e2sm_llc/e3sm_llc.h"
#include "ocudu/dapp/e3/shared_region.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <atomic>
#include <deque>
#include <mutex>
#include <variant>

using namespace ocudu;
using namespace ocudu::llc;
using namespace ocudu::dapp::e3;

namespace {

/// \brief [Implementation-defined] Largest E2SM-LLC indication message of an SRS copy: the resource elements of the
/// largest copy at 16 bits, which no compression exceeds, and room for the section headers and the encoding.
constexpr uint64_t maximum_srs_message_bytes = ocudu::seams::srs_raw_max_bytes + 16384;

/// Encodes an E3LLC-IndicationData.
bool pack_indication_data(std::vector<uint8_t>& out, span<const uint8_t> header, span<const uint8_t> message)
{
  asn1::e3sm_llc::e3_llc_ind_data_s data;
  if (not data.ind_hdr.append(header) or not data.ind_msg.append(message)) {
    return false;
  }
  byte_buffer   buffer;
  asn1::bit_ref bref(buffer);
  if (data.pack(bref) != asn1::OCUDUASN_SUCCESS) {
    return false;
  }
  out.assign(buffer.begin(), buffer.end());
  return true;
}

/// Indication that waits for the E3 agent.
struct queued_indication {
  report_style style;
  /// Encoded E2SM-LLC indication header and message.
  std::vector<uint8_t> header;
  std::vector<uint8_t> message;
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
      e3_indication        indication;
      std::vector<uint8_t> payload;
      indication.telemetry_id = static_cast<uint16_t>(next.style);
      indication.radio_time   = next.radio_time;
      // A large message travels in a row of the region of the subscription: the indication carries the header and an
      // empty message, and names the row that holds the octets of the message.
      std::optional<e3_shared_region_write> row;
      if (region != nullptr and next.message.size() >= minimum_by_reference_bytes) {
        row = region->write(++nof_written, 0, indication.telemetry_id, next.radio_time.cell.value_or(0), next.message);
      }
      bool encoded = false;
      try {
        encoded = row.has_value() ? pack_indication_data(payload, next.header, {})
                                  : pack_indication_data(payload, next.header, next.message);
      } catch (...) {
      }
      if (not encoded) {
        sink.count_dropped();
        continue;
      }
      if (row.has_value()) {
        e3ap_posix_shared_location location;
        location.region_name = region->name();
        location.row_index   = row->row_index;
        location.byte_offset = row->byte_offset;
        e3ap_tensor_descriptor descriptor;
        descriptor.memory_domain   = e3ap_memory_domain::shared_fd;
        descriptor.location        = location;
        descriptor.byte_length     = row->byte_length;
        descriptor.generation      = row->generation;
        descriptor.element_type    = e3ap_element_type::uint8;
        descriptor.dimensions      = {static_cast<uint32_t>(row->byte_length)};
        descriptor.lease_expiry_ns = row->lease_expiry_ns;
        indication.by_reference    = std::move(descriptor);
      }
      indication.payload = payload;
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
      queued_indication queued;
      queued.style = indication.style;
      queued.header.assign(indication.indication_header.begin(), indication.indication_header.end());
      queued.message.assign(indication.indication_message.begin(), indication.indication_message.end());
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

  std::vector<std::shared_ptr<e3_shared_region>> regions() const override
  {
    return region != nullptr ? std::vector<std::shared_ptr<e3_shared_region>>{region}
                             : std::vector<std::shared_ptr<e3_shared_region>>{};
  }

  std::unique_ptr<subscription>            core_subscription;
  std::optional<std::chrono::microseconds> interval;
  /// Region of the messages delivered by reference, or null for a subscription in band. Written by the agent worker.
  std::shared_ptr<e3_shared_region> region;
  uint32_t                          minimum_by_reference_bytes = 0;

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
  /// Messages written to the region. Touched by the worker of the agent only.
  uint64_t nof_written = 0;
};

/// Controller of a dApp, as the core knows it: the owner of the logical channels that the dApp delegates. The
/// association of a dApp is never reused, and the value differs from that of the Near-RT RIC of the E2 agent.
uint64_t controller_of(const e3_peer& peer) noexcept
{
  return (uint64_t{1} << 32U) + peer.association_id;
}

/// Radio time of a slot that the scheduler reported, with the wall-clock time of the start of its decision.
e3ap_radio_time to_radio_time(du_cell_index_t cell, const slot_time& slot, uint64_t decision_monotonic_ns)
{
  e3ap_radio_time time;
  time.frame           = slot.sfn;
  time.slot            = slot.slot;
  time.slots_per_frame = static_cast<uint16_t>(10U << slot.numerology);
  time.hyper_frame     = slot.hyper_sfn;
  time.cell            = static_cast<uint16_t>(cell);
  if (decision_monotonic_ns != 0) {
    const int64_t monotonic_now =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    const int64_t realtime_now =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    const int64_t utc = realtime_now - (monotonic_now - static_cast<int64_t>(decision_monotonic_ns));
    if (utc > 0) {
      time.utc_ns = static_cast<uint64_t>(utc);
    }
  }
  return time;
}

/// Maps the outcome of the core to the answer of the E3 agent.
e3_control_outcome to_e3_outcome(control_outcome&& result)
{
  e3_control_outcome out;
  out.positive = result.success;
  out.detail   = std::move(result.detail);
  out.outcome  = std::move(result.outcome);
  if (result.slot.valid()) {
    out.applied_time = to_radio_time(result.cell, result.slot, result.slot_monotonic_ns);
  }
  if (result.success) {
    return out;
  }
  switch (result.cause) {
    case control_cause::header_invalid:
      out.malformed = true;
      out.cause     = e3ap_cause::invalid_request;
      break;
    case control_cause::message_invalid:
      out.cause = e3ap_cause::invalid_request;
      break;
    case control_cause::not_supported:
      out.cause = e3ap_cause::unsupported_identifier;
      break;
    case control_cause::ue_unknown:
      out.cause = e3ap_cause::not_found;
      break;
    case control_cause::not_enabled:
    case control_cause::not_owner:
      out.cause = e3ap_cause::authorization_rejected;
      break;
    case control_cause::target_missed:
      out.cause = e3ap_cause::target_time_missed;
      break;
    case control_cause::overloaded:
      out.cause = e3ap_cause::resource_exhausted;
      break;
    case control_cause::not_ready:
    case control_cause::refused:
    case control_cause::timeout:
    case control_cause::none:
      out.cause = e3ap_cause::unspecified;
      break;
  }
  return out;
}

class e3sm_llc_function final : public e3_ran_function
{
public:
  explicit e3sm_llc_function(e3sm_llc_function_config config_) :
    config(std::move(config_)), completions(std::make_shared<completion_queue>())
  {
    function.ran_function_identifier = config.ran_function_id;
    function.ran_function_name       = e3sm_llc_ran_function_name;
    function.ran_function_version    = specification_version;
    function.ran_function_oid.assign(ran_function_oid_arcs.begin(), ran_function_oid_arcs.end());
    // The control identifiers are the RIC Style Types of the CONTROL styles that the core executes, when the node
    // gives the dApps the authority.
    if (config.control_enabled) {
      for (const control_style style :
           {control_style::logical_channel_handling, control_style::scheduling_parameters}) {
        if (config.service->offers(style)) {
          function.control_identifiers.push_back(static_cast<uint16_t>(style));
        }
      }
    }
    function.ran_function_data = config.service->ran_function_definition(not function.control_identifiers.empty());
    // The telemetry identifiers are the RIC Style Types of the REPORT styles that the core offers.
    for (const report_style style : {report_style::information_copy, report_style::measurements}) {
      if (config.service->offers(style)) {
        function.telemetry_identifiers.push_back(static_cast<uint16_t>(style));
      }
    }
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.timed_controls = not function.control_identifiers.empty();
    return result;
  }

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    if (function.control_identifiers.empty()) {
      return e3_control_outcome::refuse(e3ap_cause::unsupported_ran_function,
                                        "no control endpoint for this RAN function");
    }
    asn1::e3sm_llc::e3_llc_ctrl_data_s data;
    {
      auto buffer = byte_buffer::create(request.data);
      if (not buffer.has_value()) {
        return e3_control_outcome::refuse(e3ap_cause::resource_exhausted, "out of memory");
      }
      asn1::cbit_ref bref(buffer.value());
      if (data.unpack(bref) != asn1::OCUDUASN_SUCCESS) {
        return e3_control_outcome::refuse(e3ap_cause::invalid_request, "actionData is not E3LLC-ControlData", true);
      }
    }
    const std::vector<uint8_t> header(data.ctrl_hdr.begin(), data.ctrl_hdr.end());
    const std::vector<uint8_t> message(data.ctrl_msg.begin(), data.ctrl_msg.end());
    // The control identifier is the RIC Style Type that the control header states.
    asn1::e2sm_llc::e2sm_llc_ctrl_hdr_s decoded_header;
    {
      auto buffer = byte_buffer::create(header);
      if (not buffer.has_value()) {
        return e3_control_outcome::refuse(e3ap_cause::resource_exhausted, "out of memory");
      }
      asn1::cbit_ref bref(buffer.value());
      if (decoded_header.unpack(bref) != asn1::OCUDUASN_SUCCESS) {
        return e3_control_outcome::refuse(
            e3ap_cause::invalid_request, "controlHeader is not an E2SM-LLC-ControlHeader", true);
      }
    }
    if (decoded_header.ric_style_type != request.control_id) {
      return e3_control_outcome::refuse(e3ap_cause::invalid_request,
                                        "the control identifier is not the RIC Style Type of the control header");
    }

    control_request core_request;
    core_request.controller     = controller_of(request.peer);
    core_request.header         = header;
    core_request.message        = message;
    core_request.validity_slots = request.validity_slots.value_or(0);
    if (request.target_time.has_value()) {
      if (const auto* relative = std::get_if<e3ap_relative_slots>(&*request.target_time)) {
        core_request.target = slot_target::after(relative->slots);
      } else if (const auto* absolute = std::get_if<e3ap_radio_time>(&*request.target_time)) {
        if (absolute->slot >= absolute->slots_per_frame) {
          return e3_control_outcome::refuse(e3ap_cause::invalid_request, "the target does not lie on a slot grid");
        }
        if (absolute->cell.has_value()) {
          if (*absolute->cell >= MAX_NOF_DU_CELLS) {
            return e3_control_outcome::refuse(e3ap_cause::invalid_request,
                                              "the target names a cell that the DU does not serve");
          }
          core_request.cell = to_du_cell_index(*absolute->cell);
        }
        core_request.target = absolute->hyper_frame.has_value()
                                  ? slot_target::at(*absolute->hyper_frame, absolute->frame, absolute->slot)
                                  : slot_target::at(absolute->frame, absolute->slot);
      } else {
        core_request.target = slot_target::next();
      }
    }

    // The core answers from this call when it knows the outcome at once, and from its control thread otherwise.
    auto answer = std::make_shared<control_answer>();
    config.service->execute_control(core_request,
                                    [answer, queue = completions, token = request.token](control_outcome&& result) {
                                      std::lock_guard<std::mutex> lock(queue->mutex);
                                      if (not answer->deferred) {
                                        answer->result = std::move(result);
                                        return;
                                      }
                                      --queue->nof_waiting;
                                      try {
                                        queue->done.emplace_back(token, std::move(result));
                                      } catch (...) {
                                        // Without memory the answer is lost. The agent bounds the wait of the dApp.
                                      }
                                    });
    std::lock_guard<std::mutex> lock(completions->mutex);
    if (answer->result.has_value()) {
      return to_e3_outcome(std::move(*answer->result));
    }
    answer->deferred = true;
    ++completions->nof_waiting;
    return std::nullopt;
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    std::deque<std::pair<uint64_t, control_outcome>> done;
    {
      std::lock_guard<std::mutex> lock(completions->mutex);
      done.swap(completions->done);
    }
    for (auto& [token, result] : done) {
      try {
        completer.complete(token, to_e3_outcome(std::move(result)));
      } catch (...) {
        completer.complete(token, e3_control_outcome::refuse(e3ap_cause::resource_exhausted, "out of memory"));
      }
    }
  }

  void on_peer_closed(const e3_peer& peer) noexcept override
  {
    if (function.control_identifiers.empty()) {
      return;
    }
    // A dApp that is gone grants nothing: its logical channels return to the DU at the next slot.
    try {
      config.service->release_controller(controller_of(peer));
    } catch (...) {
      // The watchdog of the scheduler takes the channels back.
    }
  }

  bool has_deferred_controls() const noexcept override
  {
    std::lock_guard<std::mutex> lock(completions->mutex);
    return completions->nof_waiting != 0 or not completions->done.empty();
  }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    const auto refuse = [](e3ap_cause cause, std::string detail) {
      return e3_subscription_admission::refuse(cause, std::move(detail));
    };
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
    // Only the SRS copies are large enough to travel by reference.
    if (request.delivery_mode == e3ap_delivery_mode::by_reference and not copies_srs(action)) {
      return refuse(e3ap_cause::invalid_request, "E3SM-LLC delivers by reference the SRS copies only");
    }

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
    if (context.regions != nullptr and copies_srs(action)) {
      std::string detail;
      created->region = context.regions->create_region(maximum_srs_message_bytes, detail);
      if (created->region == nullptr) {
        return refuse(e3ap_cause::resource_exhausted, std::move(detail));
      }
      created->minimum_by_reference_bytes = context.minimum_by_reference_bytes;
    }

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
  /// Returns true for an action definition of the copy of SRS.
  static bool copies_srs(span<const uint8_t> action)
  {
    asn1::e2sm_llc::e2sm_llc_action_definition_s decoded;
    auto                                         buffer = byte_buffer::create(action);
    if (not buffer.has_value()) {
      return false;
    }
    asn1::cbit_ref bref(buffer.value());
    if (decoded.unpack(bref) != asn1::OCUDUASN_SUCCESS) {
      return false;
    }
    const auto* copy =
        std::get_if<asn1::e2sm_llc::e2sm_llc_action_definition_format1_s>(&decoded.ric_action_definition_formats);
    return copy != nullptr and copy->lower_layers_info_type == asn1::e2sm_llc::lower_layers_info_type_e::srs;
  }

  /// Outcome of a control that the core gave within the call that submitted it, or the mark that it comes later.
  struct control_answer {
    bool                           deferred = false;
    std::optional<control_outcome> result;
  };

  /// Outcomes that the control thread of the core hands to the worker of the agent. The core may hold a receiver
  /// longer than the function lives, thus the queue is shared with the receivers.
  struct completion_queue {
    std::mutex                                       mutex;
    std::deque<std::pair<uint64_t, control_outcome>> done;
    unsigned                                         nof_waiting = 0;
  };

  e3sm_llc_function_config          config;
  e3ap_ran_function_definition      function;
  std::shared_ptr<completion_queue> completions;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::llc::create_e3sm_llc_function(e3sm_llc_function_config config)
{
  if (config.service == nullptr or not(config.service->offers(report_style::measurements) or
                                       config.service->offers(report_style::information_copy))) {
    return nullptr;
  }
  return std::make_shared<e3sm_llc_function>(std::move(config));
}
