// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Transport-neutral interface of the core of a RAN function.
///
/// A core implements a service model once. The E2 agent and the E3 agent each serve it through one adapter that maps
/// the procedures of its protocol onto this interface and forwards octets. A core knows neither E2AP nor E3AP.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/ran/du_types.h"
#include "ocudu/ran/slot_target.h"
#include "ocudu/scheduler/slot_control/slot_time.h"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {
namespace ran_functions {

/// What a RAN function advertises, on every interface alike.
struct function_definition {
  /// RAN function short name of the service model, as E2 Setup announces it.
  std::string short_name;
  std::string description;
  /// Object identifier of the ASN.1 module of the service model, in dotted form. Empty if the model has none.
  std::string oid;
  /// Arcs of \c oid.
  std::vector<uint32_t> oid_arcs;
  /// Version of the specification that the core implements.
  std::string version;
  /// Revision of the definition. It grows when \c encoded changes.
  uint16_t revision = 0;
  /// Encoded RAN function definition of the service model. It lists what the core serves and nothing else.
  std::vector<uint8_t> encoded;
  /// RIC Style Types of the REPORT services that the core serves.
  std::vector<uint16_t> report_styles;
  /// RIC Style Types of the CONTROL services that the core serves.
  std::vector<uint16_t> control_styles;
  /// RIC Style Types of the QUERY services that the core serves.
  std::vector<uint16_t> query_styles;
  /// Whether the controls accept a target slot and a validity.
  bool timed_controls = false;
};

/// Slot grid of the reports of a subscription.
struct slot_alignment {
  /// Period in slots. Values: {1, ..., 65535}.
  uint32_t every_n_slots = 1;
  /// Slot of the period at which a report is made, below \c every_n_slots.
  uint32_t phase = 0;
};

/// Request for a subscription. The octets are those of the service model and opaque to the adapters.
struct subscription_request {
  /// Encoded event trigger definition.
  span<const uint8_t> event_trigger;
  /// Encoded action definition. Empty to check an event trigger definition alone.
  span<const uint8_t> action_definition;
  /// Slot grid of the reports, instead of the reporting period of the event trigger.
  std::optional<slot_alignment> alignment;
  /// Cell of the reports, for a core that reports per cell.
  std::optional<du_cell_index_t> cell;
};

/// One indication of a report.
struct report {
  /// RIC Style Type of the REPORT service.
  uint16_t style = 0;
  /// Encoded indication header. Valid during the call only.
  span<const uint8_t> indication_header;
  /// Encoded indication message. Valid during the call only.
  span<const uint8_t> indication_message;
  /// Cell of \c slot. Absent when the report is not bound to a cell.
  std::optional<du_cell_index_t> cell;
  /// Slot of the report. Invalid when the core has no slot clock.
  slot_time slot;
  /// UTC of the report in nanoseconds since the Unix epoch, or zero.
  uint64_t utc_ns = 0;
};

/// \brief Receiver of the reports of one subscription.
///
/// The core calls it from a thread of its own or from its executor, never from a radio thread. An implementation
/// queues the octets or hands them to its executor: it neither blocks nor calls the core.
class report_sink
{
public:
  virtual ~report_sink() = default;

  virtual void on_report(const report& indication) noexcept = 0;

  /// \brief Returns the largest indication header and message, in octets together, that the sink can send.
  ///
  /// A core that knows the limit does not hand a larger indication to the sink.
  virtual size_t maximum_report_bytes() const noexcept { return SIZE_MAX; }
};

/// \brief Subscription to a report.
///
/// Destroying it removes the subscription: the sink is not called after the destructor returns.
class subscription
{
public:
  virtual ~subscription() = default;

  /// Returns the RIC Style Type of the REPORT service of the subscription.
  virtual uint16_t style() const noexcept = 0;

  /// Returns the interval between two reports, or nullopt for a report that follows events.
  virtual std::optional<std::chrono::microseconds> period() const noexcept = 0;
};

/// Reasons for which a core refuses a subscription.
enum class refusal : uint8_t {
  none,
  /// The event trigger definition cannot be decoded, or asks for what the core does not evaluate.
  event_trigger_not_supported,
  /// The action definition cannot be decoded, or asks for what the core does not report.
  action_not_supported,
  /// The slot alignment or the cell of the request is not valid.
  invalid_request,
  /// The sources of the report cannot be reserved.
  resources_unavailable
};

/// Answer of a core to a subscription request.
struct admission {
  /// Admitted subscription, or nullptr when the request is refused.
  std::unique_ptr<subscription> admitted;
  refusal                       cause = refusal::none;
  std::string                   detail;
};

/// Interface over which a control reached the node.
enum class control_interface : uint8_t {
  /// RIC Control of a Near-RT RIC.
  e2,
  /// Control of a dApp.
  e3,
  /// Operator command of the node.
  local
};

/// Who asks for a control. The authority check of a core reads it.
struct control_origin {
  control_interface interface = control_interface::local;
  /// Identifier of the peer on its interface: the dApp identifier for E3, zero otherwise.
  uint64_t peer = 0;
};

/// Control that an adapter asks a core to execute. The octets are those of the service model.
struct control_request {
  control_origin origin;
  /// RIC Style Type of the CONTROL service when the interface states it outside the control header, as the E3 control
  /// identifier does. Zero when the control header alone states it.
  uint16_t style = 0;
  /// Encoded control header. Valid during the call only.
  span<const uint8_t> header;
  /// Encoded control message. Valid during the call only.
  span<const uint8_t> message;
  /// Slot at which the control takes effect. Absent: the next slot that the scheduler decides.
  std::optional<slot_target> target;
  /// Number of slots after which the node reverts the control. Zero keeps it.
  uint32_t validity_slots = 0;
};

/// Result of a control.
enum class control_status : uint8_t {
  /// The control took effect at \c control_outcome::applied_slot.
  applied,
  /// The part of the control that names objects of the node took effect.
  applied_partially,
  /// The header or the message cannot be decoded or violates the service model.
  invalid_request,
  /// The core does not serve the control.
  not_supported,
  /// The origin may not ask for the control.
  not_authorised,
  /// The target slot was too close or had passed. Nothing was applied.
  target_slot_missed,
  /// The node could not take the control: a queue was full.
  resources_unavailable,
  /// The node did not report an outcome.
  failed
};

/// Returns true if a control with the given status changed the node.
constexpr bool is_applied(control_status status)
{
  return status == control_status::applied or status == control_status::applied_partially;
}

/// Outcome of a control.
struct control_outcome {
  control_status status = control_status::failed;
  std::string    detail;
  /// Encoded control outcome of the service model. It may be empty.
  std::vector<uint8_t> outcome;
  /// Cell of \c slot.
  std::optional<du_cell_index_t> cell;
  /// Slot at which the control took effect, or the slot seen when the target was missed. Invalid if unknown.
  slot_time slot;
  /// UTC of the start of the decision of \c slot in nanoseconds since the Unix epoch, or zero.
  uint64_t utc_ns = 0;
};

/// \brief Receiver of the outcome of one control.
///
/// The core calls it exactly once, during \c ran_function_core::execute() or later from a thread that is not a radio
/// thread. It neither blocks nor calls the core.
using control_completion = std::function<void(const control_outcome&)>;

/// Query that an adapter asks a core to answer. The octets are those of the service model.
struct query_request {
  /// Encoded query header. Valid during the call only.
  span<const uint8_t> header;
  /// Encoded query definition. Valid during the call only.
  span<const uint8_t> definition;
};

/// Reasons for which a core refuses a query.
enum class query_refusal : uint8_t {
  none,
  /// The core does not serve the query style that the header names.
  style_not_supported,
  /// The header or the definition cannot be decoded, or asks for what the style does not serve.
  invalid_request,
  /// The node does not hold what the query names, such as a UE that it does not know.
  info_unavailable
};

/// Answer of a core to a query.
struct query_answer {
  query_refusal cause = query_refusal::none;
  std::string   detail;
  /// Encoded query outcome of the service model, when the query is answered.
  std::vector<uint8_t> outcome;
};

/// \brief Receiver of the answer to one query.
///
/// The core calls it exactly once, during \c ran_function_core::query() or later from a thread of its own. It neither
/// blocks nor calls the core.
using query_completion = std::function<void(query_answer)>;

/// Counters of a core, for the inventory of the node.
struct function_counters {
  /// Subscriptions that exist.
  uint32_t nof_subscriptions = 0;
  /// Collections of data, one per group of identical subscriptions and report.
  uint64_t nof_collections = 0;
  /// Indications handed to the sinks.
  uint64_t nof_indications = 0;
  /// Controls that took effect.
  uint64_t nof_controls_executed = 0;
  /// Controls that were refused or missed their slot.
  uint64_t nof_controls_refused = 0;
};

/// \brief Core of a RAN function.
///
/// Every method is safe to call from any thread that is not a radio thread. A core without REPORT service keeps the
/// defaults of the subscription methods, and a core without CONTROL service those of the control methods.
class ran_function_core
{
public:
  virtual ~ran_function_core() = default;

  /// Returns what the function advertises. The reference stays valid for the life of the core.
  virtual const function_definition& definition() const noexcept = 0;

  /// \brief Checks a subscription request without subscribing.
  /// \return The cause of the refusal, or \c refusal::none.
  virtual refusal check(const subscription_request& request, std::string* detail = nullptr) const
  {
    static_cast<void>(request);
    if (detail != nullptr) {
      *detail = "the RAN function has no REPORT service";
    }
    return refusal::action_not_supported;
  }

  /// \brief Admits a subscription.
  ///
  /// The sink outlives the subscription.
  virtual admission subscribe(const subscription_request& request, report_sink& sink)
  {
    static_cast<void>(sink);
    admission result;
    result.cause = check(request, &result.detail);
    return result;
  }

  /// \brief Replaces the parameters of a subscription.
  ///
  /// On success \c current is the modified subscription and the reports go on to the same sink. On refusal
  /// \c current is unchanged. The default admits the new parameters and then removes the previous subscription, so
  /// that a core which groups identical subscriptions loses no report.
  /// \return The cause of the refusal, or \c refusal::none.
  virtual refusal modify(std::unique_ptr<subscription>& current,
                         const subscription_request&    request,
                         report_sink&                   sink,
                         std::string*                   detail = nullptr)
  {
    admission next = subscribe(request, sink);
    if (next.admitted == nullptr) {
      if (detail != nullptr) {
        *detail = std::move(next.detail);
      }
      return next.cause;
    }
    current = std::move(next.admitted);
    return refusal::none;
  }

  /// Returns true if the origin may ask for controls of the given CONTROL service, or of any when the style is zero.
  virtual bool authorises(const control_origin& origin, uint16_t style) const noexcept
  {
    static_cast<void>(origin);
    static_cast<void>(style);
    return false;
  }

  /// \brief Executes a control.
  ///
  /// The core checks the authority of the origin itself. It answers through \c on_outcome exactly once.
  virtual void execute(const control_request& request, control_completion on_outcome)
  {
    static_cast<void>(request);
    control_outcome outcome;
    outcome.status = control_status::not_supported;
    outcome.detail = "the RAN function has no CONTROL service";
    on_outcome(outcome);
  }

  /// \brief Answers a query.
  ///
  /// The core answers through \c on_answer exactly once. The default refuses every query.
  virtual void query(const query_request& request, query_completion on_answer)
  {
    static_cast<void>(request);
    query_answer answer;
    answer.cause  = query_refusal::style_not_supported;
    answer.detail = "the RAN function has no QUERY service";
    on_answer(std::move(answer));
  }

  virtual function_counters counters() const noexcept { return {}; }
};

} // namespace ran_functions
} // namespace ocudu
