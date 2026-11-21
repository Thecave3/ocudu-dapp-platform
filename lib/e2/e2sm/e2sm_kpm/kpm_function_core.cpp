// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "e2sm_kpm_asn1_packer.h"
#include "e2sm_kpm_cu_meas_provider_impl.h"
#include "e2sm_kpm_du_meas_provider_impl.h"
#include "e2sm_kpm_impl.h"
#include "e2sm_kpm_utils.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <atomic>
#include <map>
#include <mutex>

using namespace ocudu;
using namespace ocudu::ran_functions;
using namespace asn1::e2sm;

namespace {

/// [Implementation-defined] Report period of an event trigger that states none, as the E2 subscription procedure
/// applies it.
constexpr std::chrono::milliseconds default_report_period{1000};
/// [Implementation-defined] Longest report period.
constexpr std::chrono::milliseconds max_report_period = std::chrono::hours(1);

std::chrono::milliseconds clamp_period(uint64_t period_ms)
{
  if (period_ms == 0) {
    return default_report_period;
  }
  if (period_ms > static_cast<uint64_t>(max_report_period.count())) {
    return max_report_period;
  }
  return std::chrono::milliseconds(period_ms);
}

std::vector<uint8_t> to_octets(const byte_buffer& buffer)
{
  return std::vector<uint8_t>(buffer.begin(), buffer.end());
}

class kpm_function_core_impl;

/// \brief State of the core that its timers and its subscriptions share.
///
/// The callbacks of the timers and the destructors of the subscriptions hold it, thus it outlives the core.
struct core_state {
  /// One report of identical subscriptions: one collector, one period.
  struct stream {
    /// Identifier of the stream toward the measurement provider.
    uint64_t                             id = 0;
    std::vector<uint8_t>                 action_definition;
    std::chrono::milliseconds            period{0};
    uint16_t                             style = 0;
    std::unique_ptr<e2sm_report_service> collector;
    unique_timer                         timer;
    std::vector<report_sink*>            sinks;
  };

  explicit core_state(e2sm_kpm_meas_provider& provider_, kpm_function_core_config config_) :
    logger(ocudulog::fetch_basic_logger("E2SM-KPM")),
    provider(provider_),
    config(std::move(config_)),
    packer(provider),
    validator(logger, packer, provider)
  {
  }

  /// Collects the measurements of a stream and hands the report to its sinks. Called from the executor of the core.
  void collect(const std::shared_ptr<stream>& target)
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (target->sinks.empty() or detached) {
      // The last subscriber left, or the core went, while the timer was due.
      return;
    }
    ++nof_collections;
    // The provider measures the stream from its previous report.
    provider.begin_collection(target->id);
    target->collector->collect_measurements();
    provider.end_collection(target->id);
    if (target->collector->is_ind_msg_ready()) {
      // The message is taken before the header, as the E2 indication procedure does: taking the message starts the
      // next collection, whose start time the header then states.
      const std::vector<uint8_t> message = to_octets(target->collector->get_indication_message());
      const std::vector<uint8_t> header  = to_octets(target->collector->get_indication_header());
      report                     out;
      out.style              = target->style;
      out.indication_header  = header;
      out.indication_message = message;
      stamp(out);
      for (report_sink* sink : target->sinks) {
        sink->on_report(out);
        ++nof_indications;
      }
    } else {
      ++nof_empty_collections;
    }
    target->timer.run();
  }

  /// States the slot that the scheduler of the first cell is at, and the wall-clock time of the report.
  void stamp(report& out) const
  {
    out.utc_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    if (config.slot_control == nullptr) {
      return;
    }
    slot_cell_control* cell = config.slot_control->cell(to_du_cell_index(0));
    slot_clock_reading now;
    if (cell != nullptr and cell->read_clock(now) and now.slot.valid()) {
      out.cell = to_du_cell_index(0);
      out.slot = now.slot;
    }
  }

  ocudulog::basic_logger&  logger;
  e2sm_kpm_meas_provider&  provider;
  kpm_function_core_config config;
  e2sm_kpm_asn1_packer     packer;
  /// Checks of the action definitions, and factory of the collectors.
  e2sm_kpm_impl validator;

  /// Guards the streams, the collectors and the measurement provider.
  std::mutex                           mutex;
  std::vector<std::shared_ptr<stream>> streams;
  uint64_t                             next_stream_id = 1;
  /// Set when the core is destroyed: the provider is not used after that.
  bool                                 detached              = false;
  uint32_t                             nof_subscriptions     = 0;
  uint64_t                             nof_collections       = 0;
  uint64_t                             nof_empty_collections = 0;
  uint64_t                             nof_indications       = 0;
};

/// Subscription of one sink to a stream.
class kpm_subscription final : public subscription
{
public:
  kpm_subscription(std::shared_ptr<core_state>         state_,
                   std::shared_ptr<core_state::stream> target_,
                   report_sink&                        sink_) :
    state(std::move(state_)), target(std::move(target_)), sink(sink_)
  {
  }

  ~kpm_subscription() override
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    auto&                       sinks = target->sinks;
    sinks.erase(std::remove(sinks.begin(), sinks.end(), &sink), sinks.end());
    --state->nof_subscriptions;
    if (sinks.empty()) {
      // The stream goes with its last subscriber: its collector and its timer stop, and the provider releases the
      // sources that the stream held.
      target->timer.stop();
      if (not state->detached) {
        state->provider.stop_stream(target->id);
      }
      auto& streams = state->streams;
      streams.erase(std::remove(streams.begin(), streams.end(), target), streams.end());
    }
  }

  uint16_t style() const noexcept override { return target->style; }

  std::optional<std::chrono::microseconds> period() const noexcept override
  {
    return std::chrono::duration_cast<std::chrono::microseconds>(target->period);
  }

private:
  std::shared_ptr<core_state>         state;
  std::shared_ptr<core_state::stream> target;
  report_sink&                        sink;
};

/// What a request asks for, once its octets are read.
struct parsed_request {
  std::chrono::milliseconds period{0};
  uint16_t                  style = 0;
  /// Names of the measurements of the action definition.
  std::vector<std::string> meas_names;
  /// For each measurement, the bits of \c e2sm_kpm_label_enum of the fields of its labels.
  std::vector<uint32_t> label_masks;
};

/// Appends the names and the label fields of the measurements of a list of an action definition.
void append_meas_names(parsed_request& parsed, const meas_info_list_l& list)
{
  for (const meas_info_item_s& item : list) {
    if (item.meas_type.type() == meas_type_c::types::meas_name) {
      uint32_t mask = 0;
      for (const label_info_item_s& label : item.label_info_list) {
        mask |= kpm_label_mask(label.meas_label);
      }
      parsed.meas_names.push_back(item.meas_type.meas_name().to_string());
      parsed.label_masks.push_back(mask);
    }
  }
}

/// Fills the names and the label fields of the measurements that an action definition asks for.
void parse_meas_names(parsed_request& parsed, const e2sm_kpm_action_definition_s& action)
{
  using formats = e2sm_kpm_action_definition_s::action_definition_formats_c_::types_opts;
  const auto& choice = action.action_definition_formats;
  switch (choice.type().value) {
    case formats::action_definition_format1:
      append_meas_names(parsed, choice.action_definition_format1().meas_info_list);
      break;
    case formats::action_definition_format2:
      append_meas_names(parsed, choice.action_definition_format2().subscript_info.meas_info_list);
      break;
    case formats::action_definition_format3:
      for (const meas_cond_item_s& item : choice.action_definition_format3().meas_cond_list) {
        if (item.meas_type.type() == meas_type_c::types::meas_name) {
          uint32_t mask = 0;
          for (const matching_cond_item_s& cond : item.matching_cond) {
            if (cond.matching_cond_choice.type() == matching_cond_item_choice_c::types_opts::meas_label) {
              mask |= kpm_label_mask(cond.matching_cond_choice.meas_label());
            }
          }
          parsed.meas_names.push_back(item.meas_type.meas_name().to_string());
          parsed.label_masks.push_back(mask);
        }
      }
      break;
    case formats::action_definition_format4:
      append_meas_names(parsed, choice.action_definition_format4().sub_info.meas_info_list);
      break;
    case formats::action_definition_format5:
      append_meas_names(parsed, choice.action_definition_format5().sub_info.meas_info_list);
      break;
    default:
      break;
  }
}

class kpm_function_core_impl
{
public:
  kpm_function_core_impl(e2sm_kpm_meas_provider& provider, kpm_function_core_config config) :
    state(std::make_shared<core_state>(provider, std::move(config)))
  {
    function.short_name  = e2sm_kpm_asn1_packer::short_name;
    function.description = e2sm_kpm_asn1_packer::func_description;
    function.oid         = e2sm_kpm_asn1_packer::oid;
    function.oid_arcs    = {1, 3, 6, 1, 4, 1, 53148, 1, 2, 2, 2};
    // Release of the E2SM ASN.1 that the information elements are generated from.
    function.version                                  = "07.00";
    function.revision                                 = static_cast<uint16_t>(e2sm_kpm_asn1_packer::revision);
    const asn1::unbounded_octstring<true> description = state->packer.pack_ran_function_description();
    function.encoded.assign(description.begin(), description.end());
    // The styles are those that the description lists: style 1 with node-level measurements, styles 2 to 5 with
    // UE-level ones.
    if (not provider.get_supported_metric_names(E2_NODE_LEVEL).empty()) {
      function.report_styles.push_back(1);
    }
    if (not provider.get_supported_metric_names(UE_LEVEL).empty()) {
      function.report_styles.insert(function.report_styles.end(), {2, 3, 4, 5});
    }
  }

  ~kpm_function_core_impl()
  {
    // Subscriptions and timers may outlive the core. The provider may not: its streams end here.
    std::lock_guard<std::mutex> lock(state->mutex);
    for (const auto& item : state->streams) {
      item->timer.stop();
      state->provider.stop_stream(item->id);
    }
    state->detached = true;
  }

  const function_definition& definition() const noexcept { return function; }

  refusal check(const subscription_request& request, std::string* detail) const
  {
    parsed_request              parsed;
    std::lock_guard<std::mutex> lock(state->mutex);
    return parse(request, parsed, detail);
  }

  admission subscribe(const subscription_request& request, report_sink& sink)
  {
    admission                   result;
    parsed_request              parsed;
    std::lock_guard<std::mutex> lock(state->mutex);
    result.cause = parse(request, parsed, &result.detail);
    if (result.cause != refusal::none) {
      return result;
    }
    if (request.action_definition.empty()) {
      result.cause  = refusal::action_not_supported;
      result.detail = "the subscription has no action definition";
      return result;
    }
    std::shared_ptr<core_state::stream> target;
    for (const auto& item : state->streams) {
      if (item->period == parsed.period and item->action_definition.size() == request.action_definition.size() and
          std::equal(
              item->action_definition.begin(), item->action_definition.end(), request.action_definition.begin())) {
        target = item;
        break;
      }
    }
    if (target == nullptr) {
      auto action = byte_buffer::create(request.action_definition);
      if (not action.has_value()) {
        result.cause  = refusal::resources_unavailable;
        result.detail = "out of memory";
        return result;
      }
      target = std::make_shared<core_state::stream>();
      target->action_definition.assign(request.action_definition.begin(), request.action_definition.end());
      target->period    = parsed.period;
      target->style     = parsed.style;
      target->collector = state->validator.get_e2sm_report_service(action.value());
      if (target->collector == nullptr) {
        result.cause  = refusal::action_not_supported;
        result.detail = "the action definition names no REPORT style of E2SM-KPM";
        return result;
      }
      target->id = state->next_stream_id++;
      if (not state->provider.start_stream(
              target->id, parsed.style == 1 ? E2_NODE_LEVEL : UE_LEVEL, parsed.meas_names, parsed.label_masks)) {
        result.cause  = refusal::resources_unavailable;
        result.detail = "the node cannot start a source of a measurement of the action definition";
        return result;
      }
      target->timer = state->config.timers.create_timer();
      // The timer holds the stream weakly: a stream that went with its last subscriber is not collected.
      target->timer.set(parsed.period, [shared = state, weak = std::weak_ptr<core_state::stream>(target)]() {
        if (auto stream = weak.lock()) {
          shared->collect(stream);
        }
      });
      target->timer.run();
      state->streams.push_back(target);
    }
    target->sinks.push_back(&sink);
    ++state->nof_subscriptions;
    result.admitted = std::make_unique<kpm_subscription>(state, target, sink);
    return result;
  }

  kpm_function_core_stats stats() const noexcept
  {
    kpm_function_core_stats     result;
    std::lock_guard<std::mutex> lock(state->mutex);
    result.nof_streams           = static_cast<uint32_t>(state->streams.size());
    result.nof_subscriptions     = state->nof_subscriptions;
    result.nof_collections       = state->nof_collections;
    result.nof_empty_collections = state->nof_empty_collections;
    result.nof_indications       = state->nof_indications;
    return result;
  }

  function_counters counters() const noexcept
  {
    const kpm_function_core_stats current = stats();
    function_counters             result;
    result.nof_subscriptions = current.nof_subscriptions;
    result.nof_collections   = current.nof_collections;
    result.nof_indications   = current.nof_indications;
    return result;
  }

  std::mutex& provider_mutex() noexcept { return state->mutex; }

private:
  /// Reads the octets of a request. Called with the mutex held: the checks read the measurement provider.
  refusal parse(const subscription_request& request, parsed_request& parsed, std::string* detail) const
  {
    const auto refuse = [detail](refusal cause, const char* text) {
      if (detail != nullptr) {
        *detail = text;
      }
      return cause;
    };
    if (request.alignment.has_value()) {
      return refuse(refusal::invalid_request,
                    "E2SM-KPM reports at the report period of its event trigger: a slot grid is not served");
    }
    auto trigger = byte_buffer::create(request.event_trigger);
    if (not trigger.has_value()) {
      return refuse(refusal::resources_unavailable, "out of memory");
    }
    const e2sm_event_trigger_definition definition =
        state->packer.handle_packed_event_trigger_definition(trigger.value());
    if (definition.ric_service_type != e2sm_event_trigger_definition::REPORT) {
      return refuse(refusal::event_trigger_not_supported,
                    "the event trigger definition is not an E2SM-KPM event trigger definition of format 1");
    }
    parsed.period = clamp_period(definition.report_period);
    if (request.action_definition.empty()) {
      return refusal::none;
    }
    asn1::e2ap::ric_action_to_be_setup_item_s action;
    action.ric_action_type = asn1::e2ap::ric_action_type_e::report;
    if (not action.ric_action_definition.append(request.action_definition)) {
      return refuse(refusal::resources_unavailable, "out of memory");
    }
    e2sm_kpm_action_definition_s decoded;
    asn1::cbit_ref               bref(action.ric_action_definition);
    if (asn1::unpack(decoded, bref) != asn1::OCUDUASN_SUCCESS) {
      return refuse(refusal::action_not_supported, "the action definition is not an E2SM-KPM action definition");
    }
    if (not state->validator.action_supported(action)) {
      return refuse(refusal::action_not_supported,
                    "the action definition asks for a measurement, a label, a cell, a UE or a test condition that "
                    "the node does not serve");
    }
    parsed.style      = static_cast<uint16_t>(decoded.ric_style_type);
    parse_meas_names(parsed, decoded);
    return refusal::none;
  }

  std::shared_ptr<core_state> state;
  function_definition         function;
};

/// Core over a provider that the caller owns.
template <typename Base>
class kpm_core_base : public Base
{
public:
  kpm_core_base(e2sm_kpm_meas_provider& provider_, kpm_function_core_config config) :
    provider(provider_), core(provider_, std::move(config))
  {
  }

  const function_definition& definition() const noexcept override { return core.definition(); }
  refusal                    check(const subscription_request& request, std::string* detail) const override
  {
    return core.check(request, detail);
  }
  admission subscribe(const subscription_request& request, report_sink& sink) override
  {
    return core.subscribe(request, sink);
  }
  function_counters       counters() const noexcept override { return core.counters(); }
  kpm_function_core_stats stats() const noexcept override { return core.stats(); }
  e2sm_kpm_meas_provider& meas_provider() noexcept override { return provider; }

protected:
  e2sm_kpm_meas_provider& provider;
  kpm_function_core_impl  core;
};

/// UE identifiers of a DU whose F1AP entity is set after the core is created.
class deferred_ue_id_translator final : public odu::f1ap_ue_id_translator
{
public:
  void set(odu::f1ap_ue_id_translator* target_) noexcept { target.store(target_, std::memory_order_release); }

  std::optional<gnb_cu_ue_f1ap_id_t> get_gnb_cu_ue_f1ap_id(const du_ue_index_t& ue_index) const override
  {
    auto* translator = target.load(std::memory_order_acquire);
    return translator != nullptr ? translator->get_gnb_cu_ue_f1ap_id(ue_index) : std::nullopt;
  }
  std::optional<gnb_cu_ue_f1ap_id_t> get_gnb_cu_ue_f1ap_id(const gnb_du_ue_f1ap_id_t& gnb_du_ue_f1ap_id) const override
  {
    auto* translator = target.load(std::memory_order_acquire);
    return translator != nullptr ? translator->get_gnb_cu_ue_f1ap_id(gnb_du_ue_f1ap_id) : std::nullopt;
  }
  gnb_du_ue_f1ap_id_t get_gnb_du_ue_f1ap_id(const du_ue_index_t& ue_index) override
  {
    auto* translator = target.load(std::memory_order_acquire);
    return translator != nullptr ? translator->get_gnb_du_ue_f1ap_id(ue_index) : gnb_du_ue_f1ap_id_t::invalid;
  }
  gnb_du_ue_f1ap_id_t get_gnb_du_ue_f1ap_id(const gnb_cu_ue_f1ap_id_t& gnb_cu_ue_f1ap_id) override
  {
    auto* translator = target.load(std::memory_order_acquire);
    return translator != nullptr ? translator->get_gnb_du_ue_f1ap_id(gnb_cu_ue_f1ap_id) : gnb_du_ue_f1ap_id_t::invalid;
  }
  du_ue_index_t get_ue_index(const gnb_du_ue_f1ap_id_t& gnb_du_ue_f1ap_id) override
  {
    auto* translator = target.load(std::memory_order_acquire);
    return translator != nullptr ? translator->get_ue_index(gnb_du_ue_f1ap_id) : INVALID_DU_UE_INDEX;
  }
  du_ue_index_t get_ue_index(const gnb_cu_ue_f1ap_id_t& gnb_cu_ue_f1ap_id) override
  {
    auto* translator = target.load(std::memory_order_acquire);
    return translator != nullptr ? translator->get_ue_index(gnb_cu_ue_f1ap_id) : INVALID_DU_UE_INDEX;
  }

private:
  std::atomic<odu::f1ap_ue_id_translator*> target{nullptr};
};

/// Holder of the members that the base of the DU core reads at its construction.
struct du_provider_holder {
  explicit du_provider_holder(const kpm_function_core_config& config) :
    du_provider(ue_ids, std::make_unique<e2sm_kpm_slot_aggregator>(config))
  {
    if (!config.rlc_metrics) {
      du_provider.remove_rlc_measurements();
    }
    if (config.pdcp_seams != nullptr) {
      du_provider.add_pdcp_source(std::make_unique<e2sm_kpm_l2_aggregator>(config.pdcp_seams));
    }
    // The label plmnID of a DRB measurement is served when every cell of the DU serves the same PLMN.
    std::optional<uint32_t> plmn;
    bool                    single = not config.cells.empty();
    for (const kpm_cell_config& cell : config.cells) {
      if (not cell.plmn.has_value() or (plmn.has_value() and *plmn != cell.plmn->to_bcd())) {
        single = false;
        break;
      }
      plmn = cell.plmn->to_bcd();
    }
    du_provider.set_plmn(single ? plmn : std::nullopt);
  }

  deferred_ue_id_translator      ue_ids;
  e2sm_kpm_du_meas_provider_impl du_provider;
};

class du_kpm_function_core_impl final : private du_provider_holder,
                                        public kpm_core_base<du_kpm_function_core>,
                                        public e2_du_metrics_notifier
{
public:
  explicit du_kpm_function_core_impl(kpm_function_core_config config) :
    du_provider_holder(config), kpm_core_base<du_kpm_function_core>(du_provider, std::move(config))
  {
  }

  kpm_slot_source_stats slot_source_stats() const noexcept override { return du_provider.slot_source_stats(); }

  e2_du_metrics_notifier& metrics_notifier() noexcept override { return *this; }

  void set_ue_id_translator(odu::f1ap_ue_id_translator* translator) noexcept override { ue_ids.set(translator); }

  // The metrics arrive from the metrics executor of the application and are read at the collections.
  void report_metrics(const scheduler_cell_metrics& metrics) override
  {
    std::lock_guard<std::mutex> lock(core.provider_mutex());
    du_provider.report_metrics(metrics);
  }
  void report_metrics(const rlc_metrics& metrics) override
  {
    std::lock_guard<std::mutex> lock(core.provider_mutex());
    du_provider.report_metrics(metrics);
  }
};

template <typename Provider>
struct cu_provider_holder {
  Provider cu_provider;
};

template <typename Provider>
class cu_kpm_function_core_impl final : private cu_provider_holder<Provider>,
                                        public kpm_core_base<cu_kpm_function_core>,
                                        public e2_cu_metrics_notifier
{
public:
  explicit cu_kpm_function_core_impl(kpm_function_core_config config) :
    kpm_core_base<cu_kpm_function_core>(this->cu_provider, std::move(config))
  {
  }

  e2_cu_metrics_notifier& metrics_notifier() noexcept override { return *this; }

  void report_metrics(const cu_cp_metrics_report& metrics) override
  {
    std::lock_guard<std::mutex> lock(core.provider_mutex());
    this->cu_provider.report_metrics(metrics);
  }
  void report_metrics(const pdcp_metrics_container& metrics) override
  {
    std::lock_guard<std::mutex> lock(core.provider_mutex());
    this->cu_provider.report_metrics(metrics);
  }
  void report_metrics(const ocuup::f1u_metrics_container& metrics) override
  {
    std::lock_guard<std::mutex> lock(core.provider_mutex());
    this->cu_provider.report_metrics(metrics);
  }
};

class du_metrics_forwarder final : public e2_du_metrics_notifier
{
public:
  explicit du_metrics_forwarder(std::shared_ptr<du_kpm_function_core> core_) : core(std::move(core_)) {}
  void report_metrics(const scheduler_cell_metrics& metrics) override
  {
    core->metrics_notifier().report_metrics(metrics);
  }
  void report_metrics(const rlc_metrics& metrics) override { core->metrics_notifier().report_metrics(metrics); }

private:
  std::shared_ptr<du_kpm_function_core> core;
};

class cu_metrics_forwarder final : public e2_cu_metrics_notifier
{
public:
  explicit cu_metrics_forwarder(std::shared_ptr<cu_kpm_function_core> core_) : core(std::move(core_)) {}
  void report_metrics(const cu_cp_metrics_report& metrics) override
  {
    core->metrics_notifier().report_metrics(metrics);
  }
  void report_metrics(const pdcp_metrics_container& metrics) override
  {
    core->metrics_notifier().report_metrics(metrics);
  }
  void report_metrics(const ocuup::f1u_metrics_container& metrics) override
  {
    core->metrics_notifier().report_metrics(metrics);
  }

private:
  std::shared_ptr<cu_kpm_function_core> core;
};

} // namespace

std::shared_ptr<kpm_function_core> ocudu::create_kpm_function_core(e2sm_kpm_meas_provider&  provider,
                                                                   kpm_function_core_config config)
{
  return std::make_shared<kpm_core_base<kpm_function_core>>(provider, std::move(config));
}

std::shared_ptr<du_kpm_function_core> ocudu::create_du_kpm_function_core(kpm_function_core_config config)
{
  return std::make_shared<du_kpm_function_core_impl>(std::move(config));
}

std::shared_ptr<cu_kpm_function_core> ocudu::create_cu_cp_kpm_function_core(kpm_function_core_config config)
{
  return std::make_shared<cu_kpm_function_core_impl<e2sm_kpm_cu_cp_meas_provider_impl>>(std::move(config));
}

std::shared_ptr<cu_kpm_function_core> ocudu::create_cu_up_kpm_function_core(kpm_function_core_config config)
{
  return std::make_shared<cu_kpm_function_core_impl<e2sm_kpm_cu_up_meas_provider_impl>>(std::move(config));
}

std::unique_ptr<e2_du_metrics_notifier> ocudu::make_kpm_metrics_forwarder(std::shared_ptr<du_kpm_function_core> core)
{
  return std::make_unique<du_metrics_forwarder>(std::move(core));
}

std::unique_ptr<e2_cu_metrics_notifier> ocudu::make_kpm_metrics_forwarder(std::shared_ptr<cu_kpm_function_core> core)
{
  return std::make_unique<cu_metrics_forwarder>(std::move(core));
}
