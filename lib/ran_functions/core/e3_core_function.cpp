// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/e3_core_function.h"
#include "octet_pair.h"
#include <algorithm>
#include <deque>
#include <map>
#include <mutex>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace ocudu::dapp::e3;

namespace {

e3ap_radio_time to_radio_time(const slot_time& slot, std::optional<du_cell_index_t> cell, uint64_t utc_ns)
{
  e3ap_radio_time time;
  time.frame           = slot.sfn;
  time.slot            = slot.slot;
  time.slots_per_frame = static_cast<uint16_t>(10U << slot.numerology);
  time.hyper_frame     = slot.hyper_sfn;
  if (cell.has_value()) {
    time.cell = static_cast<uint16_t>(*cell);
  }
  if (utc_ns != 0) {
    time.utc_ns = utc_ns;
  }
  return time;
}

/// Indication that waits for the E3 agent.
struct queued_indication {
  uint16_t style = 0;
  /// Encoded pair of indication header and indication message.
  std::vector<uint8_t>           payload;
  std::optional<e3ap_radio_time> radio_time;
};

/// \brief Subscription of one dApp to a report of the core.
///
/// The core hands it the reports on its own thread. The E3 agent drains them from its worker.
class e3_core_subscription final : public e3_subscription, public report_sink
{
public:
  explicit e3_core_subscription(uint32_t queue_indications_) : queue_indications(queue_indications_) {}

  ~e3_core_subscription() override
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
        // The indications that the adapter could not queue are reported to the agent, which counts them.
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
      indication.telemetry_id = next.style;
      indication.payload      = next.payload;
      indication.radio_time   = next.radio_time;
      static_cast<void>(sink.send(indication));
      last_sent = std::move(next.payload);
    }
  }

  void succeed(const e3_subscription& predecessor) noexcept override
  {
    // Both subscriptions received the reports made since this one was admitted, in the same order. The predecessor
    // delivered its own: this one goes on after the last of them. Two reports of identical octets cannot be told
    // apart; the first match is taken, which repeats a report rather than losing one.
    const auto&                 previous = static_cast<const e3_core_subscription&>(predecessor);
    std::lock_guard<std::mutex> lock(mutex);
    const auto                  found = std::find_if(
        queue.begin(), queue.end(), [&previous](const auto& item) { return item.payload == previous.last_sent; });
    if (found != queue.end()) {
      queue.erase(queue.begin(), found + 1);
    }
  }

  // See interface for documentation.
  void on_report(const report& indication) noexcept override
  {
    try {
      queued_indication queued;
      if (not pack_octet_pair(queued.payload, indication.indication_header, indication.indication_message)) {
        count_drop();
        return;
      }
      queued.style = indication.style;
      if (indication.slot.valid()) {
        queued.radio_time = to_radio_time(indication.slot, indication.cell, indication.utc_ns);
      }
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
  /// Payload of the last indication handed to the agent. Touched by the worker of the agent only.
  std::vector<uint8_t> last_sent;
};

e3ap_cause to_e3ap_cause(control_status status)
{
  switch (status) {
    case control_status::invalid_request:
      return e3ap_cause::invalid_request;
    case control_status::not_supported:
      return e3ap_cause::unsupported_identifier;
    case control_status::not_authorised:
      return e3ap_cause::authorization_rejected;
    case control_status::target_slot_missed:
      return e3ap_cause::target_time_missed;
    case control_status::resources_unavailable:
      return e3ap_cause::resource_exhausted;
    default:
      return e3ap_cause::unspecified;
  }
}

e3_control_outcome to_e3_outcome(const control_outcome& outcome)
{
  e3_control_outcome result;
  result.positive  = is_applied(outcome.status);
  result.cause     = result.positive ? e3ap_cause::unspecified : to_e3ap_cause(outcome.status);
  result.detail    = outcome.detail;
  result.outcome   = outcome.outcome;
  result.malformed = false;
  if (outcome.slot.valid()) {
    result.applied_time = to_radio_time(outcome.slot, outcome.cell, outcome.utc_ns);
  }
  return result;
}

class e3_core_function final : public e3_ran_function
{
public:
  explicit e3_core_function(e3_core_function_config config_) :
    config(std::move(config_)), state(std::make_shared<control_state>())
  {
    const function_definition& definition = config.core->definition();
    function.ran_function_identifier      = config.ran_function_id;
    function.ran_function_name            = config.ran_function_name;
    function.ran_function_version         = definition.version;
    function.ran_function_oid             = definition.oid_arcs;
    function.ran_function_data            = definition.encoded;
    function.telemetry_identifiers        = definition.report_styles;
    function.control_identifiers          = definition.control_styles;
  }

  const e3ap_ran_function_definition& definition() const noexcept override { return function; }

  e3_ran_function_traits traits() const noexcept override
  {
    e3_ran_function_traits result;
    result.timed_controls = config.core->definition().timed_controls;
    return result;
  }

  e3_subscription_admission admit(const e3_subscription_context&   context,
                                  const e3ap_subscription_request& request) override
  {
    static_cast<void>(context);
    const auto refuse = [](e3ap_cause cause, std::string detail) {
      return e3_subscription_admission::refuse(cause, std::move(detail));
    };
    const std::string& name = config.ran_function_name;
    if (request.telemetry_identifiers.empty()) {
      // A subscription that names controls only reserves nothing.
      return {std::make_unique<e3_subscription>(), e3ap_cause::unspecified, {}};
    }
    if (request.delivery_mode == e3ap_delivery_mode::by_reference) {
      return refuse(e3ap_cause::invalid_request, name + " delivers its reports in band");
    }
    if (request.telemetry_identifiers.size() != 1) {
      return refuse(e3ap_cause::invalid_request,
                    "a subscription of " + name + " names one telemetry identifier: the REPORT style of its action");
    }
    std::vector<uint8_t> trigger;
    std::vector<uint8_t> action;
    if (request.subscription_data.empty() or not unpack_octet_pair(trigger, action, request.subscription_data)) {
      return refuse(e3ap_cause::invalid_request,
                    "subscriptionData of " + name +
                        " is SEQUENCE { eventTrigger OCTET STRING, actionDefinition OCTET STRING, ... } with the "
                        "event trigger definition and the action definition of the service model");
    }
    subscription_request core_request;
    core_request.event_trigger     = trigger;
    core_request.action_definition = action;
    if (request.time_alignment.has_value()) {
      core_request.alignment = slot_alignment{request.time_alignment->every_n_slots, request.time_alignment->phase};
      if (request.time_alignment->cell.has_value()) {
        if (*request.time_alignment->cell >= MAX_NOF_DU_CELLS) {
          return refuse(e3ap_cause::invalid_request, "timeAlignment names a cell that the node does not serve");
        }
        core_request.cell = to_du_cell_index(*request.time_alignment->cell);
      }
    }
    std::unique_ptr<e3_core_subscription> created;
    try {
      created = std::make_unique<e3_core_subscription>(config.queue_indications);
    } catch (...) {
      return refuse(e3ap_cause::resource_exhausted, "out of memory");
    }
    admission admitted = config.core->subscribe(core_request, *created);
    if (admitted.admitted == nullptr) {
      return refuse(admitted.cause == refusal::resources_unavailable ? e3ap_cause::resource_exhausted
                                                                     : e3ap_cause::invalid_request,
                    std::move(admitted.detail));
    }
    created->core_subscription = std::move(admitted.admitted);
    created->interval          = created->core_subscription->period();
    if (created->core_subscription->style() != request.telemetry_identifiers.front()) {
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

  std::optional<e3_control_outcome> execute(const e3_control_request& request) override
  {
    control_request core_request;
    core_request.origin.interface = control_interface::e3;
    core_request.origin.peer      = request.peer.dapp_id;
    core_request.style            = request.control_id;
    if (not config.core->authorises(core_request.origin, core_request.style)) {
      return e3_control_outcome::refuse(e3ap_cause::authorization_rejected,
                                        "the dApp may not ask for this control of " + config.ran_function_name);
    }
    std::vector<uint8_t> header;
    std::vector<uint8_t> message;
    if (not unpack_octet_pair(header, message, request.data)) {
      return e3_control_outcome::refuse(
          e3ap_cause::invalid_request,
          "actionData of " + config.ran_function_name +
              " is SEQUENCE { controlHeader OCTET STRING, controlMessage OCTET STRING, ... }",
          true);
    }
    core_request.header         = header;
    core_request.message        = message;
    core_request.validity_slots = request.validity_slots.value_or(0);
    if (request.target_time) {
      if (const auto* relative = std::get_if<e3ap_relative_slots>(&*request.target_time)) {
        core_request.target = slot_target::after(relative->slots);
      } else if (const auto* absolute = std::get_if<e3ap_radio_time>(&*request.target_time)) {
        if (absolute->slot >= absolute->slots_per_frame or absolute->frame >= 1024) {
          return e3_control_outcome::refuse(e3ap_cause::invalid_request, "the target is not a slot of a frame");
        }
        core_request.target = absolute->hyper_frame
                                  ? slot_target::at(*absolute->hyper_frame, absolute->frame, absolute->slot)
                                  : slot_target::at(absolute->frame, absolute->slot);
      }
    }
    const uint64_t token = request.token;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->waiting.emplace(token, std::chrono::steady_clock::now() + deadline_of(core_request));
    }
    // The core answers during the call or later from its own thread. The outcome waits for the next poll.
    config.core->execute(core_request, [shared = state, token](const control_outcome& outcome) {
      std::lock_guard<std::mutex> lock(shared->mutex);
      if (shared->waiting.erase(token) != 0) {
        shared->done.emplace_back(token, to_e3_outcome(outcome));
      }
    });
    std::lock_guard<std::mutex> lock(state->mutex);
    const auto                  found =
        std::find_if(state->done.begin(), state->done.end(), [token](const auto& item) { return item.first == token; });
    if (found != state->done.end()) {
      e3_control_outcome outcome = std::move(found->second);
      state->done.erase(found);
      return outcome;
    }
    return std::nullopt;
  }

  void poll(e3_control_completer& completer) noexcept override
  {
    std::vector<std::pair<uint64_t, e3_control_outcome>> ready;
    try {
      std::lock_guard<std::mutex> lock(state->mutex);
      ready.swap(state->done);
      const auto now = std::chrono::steady_clock::now();
      for (auto it = state->waiting.begin(); it != state->waiting.end();) {
        if (now >= it->second) {
          ready.emplace_back(it->first,
                             e3_control_outcome::refuse(e3ap_cause::unspecified, "the node reported no outcome"));
          it = state->waiting.erase(it);
        } else {
          ++it;
        }
      }
    } catch (...) {
      return;
    }
    for (auto& item : ready) {
      completer.complete(item.first, std::move(item.second));
    }
  }

  bool has_deferred_controls() const noexcept override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    return not state->waiting.empty() or not state->done.empty();
  }

private:
  /// Controls in flight. The completions of the core hold it, thus it outlives the function.
  struct control_state {
    std::mutex mutex;
    /// Deadline of each control that the core has not answered.
    std::map<uint64_t, std::chrono::steady_clock::time_point> waiting;
    /// Outcomes that wait for the next poll.
    std::vector<std::pair<uint64_t, e3_control_outcome>> done;
  };

  /// Returns the time that the core has to answer: the grace, and for a relative target the slots until it.
  std::chrono::milliseconds deadline_of(const control_request& request) const
  {
    std::chrono::milliseconds wait = config.outcome_grace;
    if (request.target.has_value()) {
      // One millisecond bounds the duration of a slot of any numerology.
      wait += request.target->kind == slot_target::kind_t::relative
                  ? std::chrono::milliseconds(request.target->relative_slots)
                  : std::chrono::milliseconds(slot_target::max_relative_slots);
    }
    return wait;
  }

  e3_core_function_config        config;
  e3ap_ran_function_definition   function;
  std::shared_ptr<control_state> state;
};

} // namespace

std::shared_ptr<e3_ran_function> ocudu::ran_functions::create_e3_core_function(e3_core_function_config config)
{
  if (config.core == nullptr) {
    return nullptr;
  }
  const function_definition& definition = config.core->definition();
  if (definition.report_styles.empty() and definition.control_styles.empty()) {
    return nullptr;
  }
  return std::make_shared<e3_core_function>(std::move(config));
}
