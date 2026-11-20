// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/ran_functions/ran_function_core.h"
#include <mutex>

namespace ocudu {
namespace ran_functions {

/// \brief Core that a test scripts: it keeps what the adapters hand it and reports what the test says.
///
/// REPORT style 7 and CONTROL style 9. An event trigger definition that starts with octet 0xee is refused, and so is
/// an action definition that starts with it.
class scripted_function_core final : public ran_function_core
{
public:
  struct seen_subscription {
    std::vector<uint8_t>           event_trigger;
    std::vector<uint8_t>           action_definition;
    std::optional<slot_alignment>  alignment;
    std::optional<du_cell_index_t> cell;
    report_sink*                   sink = nullptr;
    bool                           live = true;
  };

  struct seen_control {
    control_origin             origin;
    uint16_t                   style = 0;
    std::vector<uint8_t>       header;
    std::vector<uint8_t>       message;
    std::optional<slot_target> target;
    uint32_t                   validity_slots = 0;
    control_completion         complete;
  };

  scripted_function_core()
  {
    function.short_name     = "OCUDU-TEST-CORE";
    function.description    = "Scripted core";
    function.oid            = "1.3.6.1.4.1.53148.1.99.2.99";
    function.oid_arcs       = {1, 3, 6, 1, 4, 1, 53148, 1, 99, 2, 99};
    function.version        = "09.08.07";
    function.revision       = 3;
    function.encoded        = {0xde, 0xf1, 0x9e};
    function.report_styles  = {7};
    function.control_styles = {9};
    function.timed_controls = true;
  }

  const function_definition& definition() const noexcept override { return function; }

  refusal check(const subscription_request& request, std::string* detail) const override
  {
    if (request.event_trigger.empty() or request.event_trigger[0] == 0xee) {
      if (detail != nullptr) {
        *detail = "scripted refusal of the event trigger";
      }
      return refusal::event_trigger_not_supported;
    }
    if (not request.action_definition.empty() and request.action_definition[0] == 0xee) {
      if (detail != nullptr) {
        *detail = "scripted refusal of the action";
      }
      return refusal::action_not_supported;
    }
    return refusal::none;
  }

  admission subscribe(const subscription_request& request, report_sink& sink) override
  {
    admission result;
    result.cause = check(request, &result.detail);
    if (result.cause == refusal::none and refuse_subscriptions) {
      result.cause  = refusal::resources_unavailable;
      result.detail = "scripted refusal of the subscription";
    }
    if (result.cause != refusal::none) {
      return result;
    }
    std::lock_guard<std::mutex> lock(mutex);
    subscriptions.push_back({{request.event_trigger.begin(), request.event_trigger.end()},
                             {request.action_definition.begin(), request.action_definition.end()},
                             request.alignment,
                             request.cell,
                             &sink,
                             true});
    result.admitted = std::make_unique<handle>(*this, subscriptions.size() - 1);
    return result;
  }

  bool authorises(const control_origin& origin, uint16_t style) const noexcept override
  {
    return origin.peer != forbidden_peer and (style == 0 or style == 9);
  }

  void execute(const control_request& request, control_completion on_outcome) override
  {
    if (not authorises(request.origin, request.style)) {
      control_outcome refused;
      refused.status = control_status::not_authorised;
      on_outcome(refused);
      return;
    }
    seen_control seen{request.origin,
                      request.style,
                      {request.header.begin(), request.header.end()},
                      {request.message.begin(), request.message.end()},
                      request.target,
                      request.validity_slots,
                      {}};
    if (answer_inline.has_value()) {
      controls.push_back(std::move(seen));
      on_outcome(*answer_inline);
      return;
    }
    seen.complete = std::move(on_outcome);
    controls.push_back(std::move(seen));
  }

  /// Hands a report to every live subscription.
  void emit(const std::vector<uint8_t>& header, const std::vector<uint8_t>& message, slot_time slot = {})
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto& item : subscriptions) {
      if (item.live) {
        report out;
        out.style              = 7;
        out.indication_header  = header;
        out.indication_message = message;
        out.slot               = slot;
        if (slot.valid()) {
          out.cell   = to_du_cell_index(0);
          out.utc_ns = 1'700'000'000'000'000'000ULL;
        }
        item.sink->on_report(out);
      }
    }
  }

  size_t nof_live() const
  {
    std::lock_guard<std::mutex> lock(mutex);
    size_t                      count = 0;
    for (const auto& item : subscriptions) {
      count += item.live ? 1 : 0;
    }
    return count;
  }

  /// Whether the core refuses to subscribe what its check admits, as a core that has run out of resources.
  bool refuse_subscriptions = false;
  /// Peer whose controls the core does not authorise.
  uint64_t forbidden_peer = 0xffff;
  /// Outcome with which the core answers during \c execute(). Without it the test completes the control.
  std::optional<control_outcome> answer_inline;
  std::vector<seen_subscription> subscriptions;
  std::vector<seen_control>      controls;

  /// Leaves the core without CONTROL style, as the core of a function that defines no control.
  void clear_control_styles() { function.control_styles.clear(); }

private:
  class handle final : public subscription
  {
  public:
    handle(scripted_function_core& parent_, size_t index_) : parent(parent_), index(index_) {}
    ~handle() override
    {
      std::lock_guard<std::mutex> lock(parent.mutex);
      parent.subscriptions[index].live = false;
    }
    uint16_t                                 style() const noexcept override { return 7; }
    std::optional<std::chrono::microseconds> period() const noexcept override
    {
      return std::chrono::microseconds(10000);
    }

  private:
    scripted_function_core& parent;
    size_t                  index;
  };

  mutable std::mutex  mutex;
  function_definition function;
};

} // namespace ran_functions
} // namespace ocudu
