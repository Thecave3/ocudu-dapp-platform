// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/llc_function_core.h"

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

refusal to_refusal(llc::refusal cause)
{
  switch (cause) {
    case llc::refusal::none:
      return refusal::none;
    case llc::refusal::event_trigger_not_supported:
      return refusal::event_trigger_not_supported;
    case llc::refusal::action_not_supported:
      return refusal::action_not_supported;
    case llc::refusal::invalid_request:
      return refusal::invalid_request;
    case llc::refusal::resources_unavailable:
      return refusal::resources_unavailable;
  }
  return refusal::invalid_request;
}

llc::subscription_request to_llc_request(const subscription_request& request)
{
  llc::subscription_request result;
  result.event_trigger     = request.event_trigger;
  result.action_definition = request.action_definition;
  if (request.alignment.has_value()) {
    result.alignment = llc::slot_alignment{request.alignment->every_n_slots, request.alignment->phase};
  }
  result.cell = request.cell;
  return result;
}

/// Subscription of the service together with the sink that renames its reports.
class llc_core_subscription final : public subscription, public llc::report_sink
{
public:
  explicit llc_core_subscription(ran_functions::report_sink& sink_) : sink(sink_) {}

  ~llc_core_subscription() override { inner.reset(); }

  uint16_t style() const noexcept override { return static_cast<uint16_t>(inner->style()); }

  std::optional<std::chrono::microseconds> period() const noexcept override { return inner->period(); }

  void on_report(const llc::report& indication) noexcept override
  {
    report out;
    out.style              = static_cast<uint16_t>(indication.style);
    out.indication_header  = indication.indication_header;
    out.indication_message = indication.indication_message;
    out.cell               = indication.cell_index;
    out.slot               = indication.slot;
    out.utc_ns             = indication.utc_ns;
    sink.on_report(out);
  }

  size_t maximum_report_bytes() const noexcept override { return sink.maximum_report_bytes(); }

  std::unique_ptr<llc::subscription> inner;

private:
  ran_functions::report_sink& sink;
};

class llc_function_core final : public ran_function_core
{
public:
  explicit llc_function_core(std::shared_ptr<llc::llc_service> service_) : service(std::move(service_))
  {
    function.short_name  = llc::ran_function_short_name;
    function.description = llc::ran_function_description;
    function.oid         = llc::ran_function_oid;
    function.oid_arcs.assign(llc::ran_function_oid_arcs.begin(), llc::ran_function_oid_arcs.end());
    function.version = llc::specification_version;
    function.encoded = service->ran_function_definition();
    for (const llc::report_style style : {llc::report_style::information_copy, llc::report_style::measurements}) {
      if (service->offers(style)) {
        function.report_styles.push_back(static_cast<uint16_t>(style));
      }
    }
  }

  const function_definition& definition() const noexcept override { return function; }

  refusal check(const subscription_request& request, std::string* detail) const override
  {
    return to_refusal(service->check(to_llc_request(request), detail));
  }

  admission subscribe(const subscription_request& request, report_sink& sink) override
  {
    admission      result;
    auto           created = std::make_unique<llc_core_subscription>(sink);
    llc::admission made    = service->subscribe(to_llc_request(request), *created);
    if (made.admitted == nullptr) {
      result.cause  = to_refusal(made.cause);
      result.detail = std::move(made.detail);
      return result;
    }
    created->inner  = std::move(made.admitted);
    result.admitted = std::move(created);
    return result;
  }

  function_counters counters() const noexcept override
  {
    const llc::service_stats stats = service->stats();
    function_counters        result;
    result.nof_subscriptions = stats.nof_streams;
    result.nof_collections   = stats.nof_collections;
    result.nof_indications   = stats.nof_indications;
    return result;
  }

private:
  std::shared_ptr<llc::llc_service> service;
  function_definition               function;
};

} // namespace

std::shared_ptr<ran_function_core>
ocudu::ran_functions::create_llc_function_core(std::shared_ptr<llc::llc_service> service)
{
  if (service == nullptr) {
    return nullptr;
  }
  return std::make_shared<llc_function_core>(std::move(service));
}
