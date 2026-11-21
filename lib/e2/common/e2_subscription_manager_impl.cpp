// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_subscription_manager_impl.h"
#include "../procedures/e2ap_indication_procedure.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include <algorithm>
#include <set>

using namespace asn1::e2ap;
using namespace ocudu;

namespace {
/// [Implementation-defined] Fallback interval for event triggers with a zero report period.
constexpr std::chrono::milliseconds default_report_period{1000};
/// [Implementation-defined] Maximum interval between subscription reports.
constexpr std::chrono::milliseconds max_report_period = std::chrono::hours(1);
/// Returns the period at which the indication procedure of a subscription wakes up.
std::chrono::milliseconds report_period_of(const e2sm_event_trigger_definition& trigger, ocudulog::basic_logger& logger)
{
  if (trigger.event_driven) {
    // The indication procedure of the subscription only waits for its deletion.
    return max_report_period;
  }
  if (trigger.report_period == 0) {
    logger.warning("Invalid report period (0ms). Defaulting to {}ms", default_report_period.count());
    return default_report_period;
  }
  if (trigger.report_period > static_cast<uint64_t>(max_report_period.count())) {
    logger.warning("Report period ({}ms) exceeds maximum duration. Clamping to {}ms",
                   trigger.report_period,
                   max_report_period.count());
    return max_report_period;
  }
  return std::chrono::milliseconds(trigger.report_period);
}

/// Appends an item to a list of single-IE containers and returns its value.
template <typename List>
auto& append_ie(List& list, uint32_t ie_id)
{
  list.resize(list.size() + 1);
  list.back().load_info_obj(ie_id);
  return list.back().value();
}

/// Builds the cause of a RIC Request.
cause_c ric_request_cause(cause_ric_request_e::options value)
{
  cause_c cause;
  cause.set_ric_request().value = value;
  return cause;
}

/// Returns true if the octets start as an OCUDU-BulkActionDefinition does: the extension bit, its padding and the
/// magic.
bool marked_as_bulk(span<const uint8_t> octets)
{
  return octets.size() >= 1 + e2_bulk_magic.size() and octets[0] == 0 and
         std::equal(e2_bulk_magic.begin(), e2_bulk_magic.end(), octets.begin() + 1);
}

/// [Implementation-defined] Longest wait of the timer of a start or end time. A longer wait is cut in steps, each of
/// which checks the clock again.
constexpr std::chrono::milliseconds max_subscription_time_step = std::chrono::hours(1);

/// \brief Converts a RIC Subscription Time into nanoseconds of UTC since the Unix epoch.
///
/// The time is a 64-bit time stamp of IETF RFC 5905, Clause 6, as per O-RAN.WG3.TS.E2AP, Section 9.2.34. Its seconds
/// with the highest bit clear are of NTP era 1, from 2036, as per IETF RFC 4330, Section 3.
int64_t utc_ns_of_ric_time(const asn1::fixed_octstring<8, true>& time)
{
  uint64_t seconds  = 0;
  uint64_t fraction = 0;
  for (unsigned i = 0; i != 4; ++i) {
    seconds  = (seconds << 8U) | time[i];
    fraction = (fraction << 8U) | time[4 + i];
  }
  constexpr uint64_t ntp_unix_offset_s = 2208988800ULL;
  if ((seconds & 0x80000000ULL) == 0) {
    seconds += 1ULL << 32U;
  }
  return static_cast<int64_t>(seconds - ntp_unix_offset_s) * 1'000'000'000LL +
         static_cast<int64_t>((fraction * 1'000'000'000ULL) >> 32U);
}

/// Returns the real-time clock of the host, in nanoseconds since the Unix epoch.
int64_t host_utc_now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// \brief Takes the action definition of the service model out of an OCUDU-BulkActionDefinition.
/// \return The smallest indication message to deliver by reference, or nullopt when the definition is not wrapped. An
/// error when the definition carries the magic of the wrapper and does not decode as one: the action is refused, as
/// its octets are not the action definition of the service model either.
expected<std::optional<uint32_t>> unwrap_bulk(byte_buffer& definition)
{
  std::vector<uint8_t>                     octets(definition.begin(), definition.end());
  std::optional<e2_bulk_action_definition> bulk = decode_e2_bulk_action_definition(octets);
  if (not bulk.has_value()) {
    if (marked_as_bulk(octets)) {
      return make_unexpected(default_error_t{});
    }
    return std::optional<uint32_t>{};
  }
  auto inner = byte_buffer::create(bulk->action_definition);
  if (not inner.has_value()) {
    return make_unexpected(default_error_t{});
  }
  definition = std::move(inner.value());
  return std::optional<uint32_t>{bulk->minimum_bytes};
}

} // namespace

std::unique_ptr<e2sm_indication_sender> e2_subscription_manager_impl::make_sender(e2_message_notifier& notifier,
                                                                                  const e2_subscription_info_t& info,
                                                                                  const ric_action_t&           action)
{
  std::unique_ptr<e2sm_bulk_delivery> delivery;
  if (action.bulk_minimum_bytes.has_value()) {
    // A node without a bulk plane serves the action in band, and says why in the header of each indication.
    e2_bulk_link no_plane(nullptr, ric_index);
    delivery =
        (bulk_link != nullptr ? *bulk_link : no_plane).make_delivery(info.ran_function_id, *action.bulk_minimum_bytes);
  }
  return std::make_unique<e2ap_indication_sender>(notifier, info, action, logger, end_notifier, std::move(delivery));
}

#define E2SM_IFACE(ran_function_id_value) e2sm_iface_list[supported_ran_functions[ran_function_id_value]]

e2_subscription_manager_impl::e2_subscription_manager_impl(e2sm_manager& e2sm_mngr_, unsigned ric_index_) :
  e2sm_mngr(e2sm_mngr_), logger(ocudulog::fetch_basic_logger("E2-SUBSCRIBER")), ric_index(ric_index_)
{
  utc_now = host_utc_now_ns;
}

std::vector<e2_subscription_record> e2_subscription_manager_impl::list_subscriptions() const
{
  std::vector<e2_subscription_record> records;
  records.reserve(subscriptions.size());
  for (const auto& [key, subscription] : subscriptions) {
    const e2_subscription_info_t& info = subscription.subscription_info;
    e2_subscription_record        record;
    record.request_id      = info.request_id;
    record.ran_function_id = info.ran_function_id;
    for (const ric_action_t& action : info.action_list) {
      record.action_ids.push_back(action.ric_action_id);
    }
    records.push_back(std::move(record));
  }
  return records;
}

void e2_subscription_manager_impl::stop()
{
  for (auto& c : subscriptions) {
    c.second.indication_task.await_ready();
  }
  subscriptions.clear();
}

void e2_subscription_manager_impl::remove_all_subscriptions(e2_event_manager& ev_mng)
{
  logger.info("Removing {} subscription(s)", subscriptions.size());
  // The indication procedures end with their subscriptions, before their delete event sources, so that none of them
  // resumes and sends a last indication. The report services of the actions release the reports of the service
  // models with them.
  stop();
  ev_mng.sub_del_reqs.clear();
}

e2_subscription_modification_outcome
e2_subscription_manager_impl::handle_subscription_modification(const ric_sub_mod_request_s& msg,
                                                               e2_event_manager&            ev_mng,
                                                               e2_message_notifier&         tx_pdu_notifier)
{
  e2_subscription_modification_outcome outcome;
  outcome.failure->ric_request_id   = msg->ric_request_id;
  outcome.failure->ran_function_id  = msg->ran_function_id;
  outcome.response->ric_request_id  = msg->ric_request_id;
  outcome.response->ran_function_id = msg->ran_function_id;
  auto refuse                       = [&outcome](const cause_c& cause) {
    outcome.success        = false;
    outcome.failure->cause = cause;
    return std::move(outcome);
  };

  e2_subscription_key_t key{msg->ric_request_id.ric_requestor_id, msg->ric_request_id.ric_instance_id};
  auto                  sub_it = subscriptions.find(key);
  if (sub_it == subscriptions.end() or sub_it->second.subscription_info.ran_function_id != msg->ran_function_id) {
    logger.warning("RIC Subscription Modification of an unknown subscription (Requestor: {}, Instance: {})",
                   msg->ric_request_id.ric_requestor_id,
                   msg->ric_request_id.ric_instance_id);
    return refuse(ric_request_cause(cause_ric_request_e::request_id_unknown));
  }
  e2sm_interface* e2sm = e2sm_mngr.get_e2sm_interface(msg->ran_function_id);
  if (e2sm == nullptr) {
    return refuse(ric_request_cause(cause_ric_request_e::ran_function_id_invalid));
  }
  e2_subscription_info_t& info = sub_it->second.subscription_info;

  // The event trigger in force once the modification applies.
  const bool                trigger_modified = msg->ric_event_trigger_definition_to_be_modified_present;
  byte_buffer               trigger          = info.event_trigger_definition.copy();
  std::chrono::milliseconds period           = info.report_period;
  if (trigger_modified) {
    e2sm_event_trigger_definition definition = e2sm->get_e2sm_packer().handle_packed_event_trigger_definition(
        msg->ric_event_trigger_definition_to_be_modified);
    if (definition.ric_service_type == e2sm_event_trigger_definition::UNKNOWN) {
      return refuse(ric_request_cause(cause_ric_request_e::event_trigger_not_supported));
    }
    auto trigger_buf = msg->ric_event_trigger_definition_to_be_modified.deep_copy();
    if (not trigger_buf.has_value()) {
      cause_c cause;
      cause.set_misc().value = cause_misc_e::ctrl_processing_overload;
      return refuse(cause);
    }
    trigger = std::move(trigger_buf.value());
    period  = report_period_of(definition, logger);
  }

  auto find_action = [&info](uint16_t action_id) {
    return std::find_if(info.action_list.begin(), info.action_list.end(), [action_id](const ric_action_t& action) {
      return action.ric_action_id == action_id;
    });
  };
  // Actions that the modification starts: the modified actions, the actions that follow a new event trigger and the
  // added actions. Their report services start only once every check passed.
  struct planned_action {
    ric_action_t action;
    bool         replaces = false;
  };
  std::vector<planned_action> planned;
  std::set<uint16_t>          removed;
  std::set<uint16_t>          modified;
  // Prepares the report service of an action. Returns false if the service model does not serve it.
  auto plan = [&](uint16_t                action_id,
                  ric_action_type_e       type,
                  const byte_buffer&      requested,
                  bool                    replaces,
                  std::optional<uint32_t> kept_bulk) {
    if (type != ric_action_type_e::report) {
      return false;
    }
    auto def_buf = requested.deep_copy();
    if (not def_buf.has_value()) {
      return false;
    }
    // An action that asks for delivery by reference carries the action definition of the service model inside.
    std::optional<uint32_t> bulk = kept_bulk;
    if (not bulk.has_value()) {
      expected<std::optional<uint32_t>> unwrapped = unwrap_bulk(def_buf.value());
      if (not unwrapped.has_value()) {
        return false;
      }
      bulk = unwrapped.value();
    }
    const byte_buffer&            definition = def_buf.value();
    ric_action_to_be_setup_item_s item;
    item.ric_action_id         = action_id;
    item.ric_action_type       = type;
    item.ric_action_definition = definition.copy();
    if (not e2sm->action_supported(item, trigger)) {
      return false;
    }
    std::unique_ptr<e2sm_report_service> service = e2sm->get_e2sm_report_service(definition, trigger);
    if (service == nullptr) {
      return false;
    }
    ric_action_t action{std::move(def_buf.value()), action_id, type, std::move(service)};
    action.bulk_minimum_bytes = bulk;
    planned.push_back({std::move(action), replaces});
    return true;
  };

  if (msg->ric_actions_to_be_remd_for_mod_list_present) {
    for (const auto& ie : msg->ric_actions_to_be_remd_for_mod_list) {
      uint16_t action_id = ie.value().ric_action_to_be_remd_for_mod_item().ric_action_id;
      if (find_action(action_id) != info.action_list.end() and removed.insert(action_id).second) {
        append_ie(outcome.response->ric_actions_remd_for_mod_list, ASN1_E2AP_ID_RIC_ACTION_REMD_FOR_MOD_ITEM)
            .ric_action_remd_for_mod_item()
            .ric_action_id = action_id;
      } else {
        auto& item = append_ie(outcome.response->ric_actions_failed_to_be_remd_for_mod_list,
                               ASN1_E2AP_ID_RIC_ACTION_FAILED_TO_BE_REMD_FOR_MOD_ITEM)
                         .ric_action_failed_to_be_remd_for_mod_item();
        item.ric_action_id = action_id;
        item.cause         = ric_request_cause(cause_ric_request_e::action_not_supported);
      }
    }
  }
  if (msg->ric_actions_to_be_modified_for_mod_list_present) {
    for (const auto& ie : msg->ric_actions_to_be_modified_for_mod_list) {
      const auto& request   = ie.value().ric_action_to_be_modified_for_mod_item();
      auto        action_it = find_action(request.ric_action_id);
      bool        done      = false;
      if (action_it != info.action_list.end() and removed.count(request.ric_action_id) == 0 and
          modified.count(request.ric_action_id) == 0) {
        byte_buffer definition = request.ric_action_definition.copy();
        done                   = not definition.empty() and
               plan(request.ric_action_id, action_it->ric_action_type, definition, true, std::nullopt);
      }
      if (done) {
        modified.insert(request.ric_action_id);
        append_ie(outcome.response->ric_actions_modified_for_mod_list, ASN1_E2AP_ID_RIC_ACTION_MODIFIED_FOR_MOD_ITEM)
            .ric_action_modified_for_mod_item()
            .ric_action_id = request.ric_action_id;
      } else {
        auto& item = append_ie(outcome.response->ric_actions_failed_to_be_modified_for_mod_list,
                               ASN1_E2AP_ID_RIC_ACTION_FAILED_TO_BE_MODIFIED_FOR_MOD_ITEM)
                         .ric_action_failed_to_be_modified_for_mod_item();
        item.ric_action_id = request.ric_action_id;
        item.cause         = ric_request_cause(cause_ric_request_e::action_not_supported);
      }
    }
  }
  if (trigger_modified) {
    // The actions that the request leaves as they are follow the new event trigger. The node refuses a trigger that
    // one of them cannot follow.
    for (const ric_action_t& action : info.action_list) {
      if (removed.count(action.ric_action_id) != 0 or modified.count(action.ric_action_id) != 0) {
        continue;
      }
      if (not plan(action.ric_action_id,
                   action.ric_action_type,
                   action.action_definition,
                   true,
                   action.bulk_minimum_bytes)) {
        logger.warning("RIC Subscription Modification refused: action {} cannot follow the new event trigger",
                       action.ric_action_id);
        return refuse(ric_request_cause(cause_ric_request_e::event_trigger_not_supported));
      }
    }
  }
  unsigned nof_added = 0;
  if (msg->ric_actions_to_be_added_for_mod_list_present) {
    std::set<uint16_t> added;
    for (const auto& ie : msg->ric_actions_to_be_added_for_mod_list) {
      const auto&            request = ie.value().ric_action_to_be_added_for_mod_item();
      std::optional<cause_c> cause;
      if (find_action(request.ric_action_id) != info.action_list.end() or added.count(request.ric_action_id) != 0) {
        cause = ric_request_cause(cause_ric_request_e::duplicate_action);
      } else {
        byte_buffer definition = request.ric_action_definition.copy();
        if (definition.empty() or
            not plan(request.ric_action_id, request.ric_action_type, definition, false, std::nullopt)) {
          cause = ric_request_cause(cause_ric_request_e::action_not_supported);
        }
      }
      if (cause.has_value()) {
        auto& item = append_ie(outcome.response->ric_actions_failed_to_be_added_for_mod_list,
                               ASN1_E2AP_ID_RIC_ACTION_FAILED_TO_BE_ADDED_FOR_MOD_ITEM)
                         .ric_action_failed_to_be_added_for_mod_item();
        item.ric_action_id = request.ric_action_id;
        item.cause         = cause.value();
      } else {
        added.insert(request.ric_action_id);
        ++nof_added;
        append_ie(outcome.response->ric_actions_added_for_mod_list, ASN1_E2AP_ID_RIC_ACTION_ADDED_FOR_MOD_ITEM)
            .ric_action_added_for_mod_item()
            .ric_action_id = request.ric_action_id;
      }
    }
  }
  if (info.action_list.size() - removed.size() + nof_added == 0) {
    // A subscription has at least one action, as per O-RAN.WG3.TS.E2AP, Section 9.1.1.1.
    logger.warning("RIC Subscription Modification refused: it leaves the subscription without an action");
    return refuse(ric_request_cause(cause_ric_request_e::action_not_supported));
  }

  // The new report services start before the services that they replace stop, so that a service model that groups
  // identical reports loses none.
  for (planned_action& next : planned) {
    if (not info.active) {
      // The reports of the actions start with the event trigger, at the start time of the subscription.
      continue;
    }
    next.action.event_driven =
        next.action.report_service->start_event_driven_reports(make_sender(tx_pdu_notifier, info, next.action));
  }
  for (planned_action& next : planned) {
    if (next.replaces) {
      // The previous report service, and the reports of the service model that it holds, end here.
      *find_action(next.action.ric_action_id) = std::move(next.action);
    } else {
      info.action_list.push_back(std::move(next.action));
    }
  }
  info.action_list.erase(
      std::remove_if(info.action_list.begin(),
                     info.action_list.end(),
                     [&removed](const ric_action_t& action) { return removed.count(action.ric_action_id) != 0; }),
      info.action_list.end());
  if (trigger_modified) {
    info.event_trigger_definition = std::move(trigger);
    if (period != info.report_period) {
      info.report_period = period;
      // The indication procedure restarts its wait with the new period.
      auto event_it = ev_mng.sub_del_reqs.find(key);
      if (event_it != ev_mng.sub_del_reqs.end() and event_it->second != nullptr) {
        info.reschedule = true;
        if (not event_it->second->set(protocol_transaction_failure::cancel)) {
          info.reschedule = false;
        }
      }
    }
  }

  outcome.response->ric_actions_remd_for_mod_list_present = outcome.response->ric_actions_remd_for_mod_list.size() != 0;
  outcome.response->ric_actions_failed_to_be_remd_for_mod_list_present =
      outcome.response->ric_actions_failed_to_be_remd_for_mod_list.size() != 0;
  outcome.response->ric_actions_modified_for_mod_list_present =
      outcome.response->ric_actions_modified_for_mod_list.size() != 0;
  outcome.response->ric_actions_failed_to_be_modified_for_mod_list_present =
      outcome.response->ric_actions_failed_to_be_modified_for_mod_list.size() != 0;
  outcome.response->ric_actions_added_for_mod_list_present =
      outcome.response->ric_actions_added_for_mod_list.size() != 0;
  outcome.response->ric_actions_failed_to_be_added_for_mod_list_present =
      outcome.response->ric_actions_failed_to_be_added_for_mod_list.size() != 0;
  outcome.success = true;
  logger.info("Modified subscription (Requestor: {}, Instance: {}): {} action(s), report period {}ms",
              msg->ric_request_id.ric_requestor_id,
              msg->ric_request_id.ric_instance_id,
              info.action_list.size(),
              info.report_period.count());
  return outcome;
}

e2_subscription_required_message
e2_subscription_manager_impl::handle_action_ended(const ric_request_id_s& ric_request_id,
                                                  uint16_t                ric_action_id,
                                                  const cause_c&          cause)
{
  auto sub_it = subscriptions.find({ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id});
  if (sub_it == subscriptions.end()) {
    return {};
  }
  e2_subscription_info_t& info = sub_it->second.subscription_info;
  auto                    action_it =
      std::find_if(info.action_list.begin(), info.action_list.end(), [ric_action_id](const ric_action_t& action) {
        return action.ric_action_id == ric_action_id;
      });
  if (action_it == info.action_list.end()) {
    return {};
  }
  if (info.action_list.size() == 1) {
    // No action would be left: the RIC deletes the whole subscription.
    return withdraw_subscriptions(info.ran_function_id, ric_request_id, cause);
  }
  // The report service of the action, and the reports of the service model that it holds, end here.
  info.action_list.erase(action_it);

  e2_subscription_required_message required;
  required.type                          = e2_subscription_required_message::kind::modification;
  required.modification->ric_request_id  = ric_request_id;
  required.modification->ran_function_id = info.ran_function_id;
  required.modification->ric_actions_required_to_be_remd_list_present = true;
  auto& item = append_ie(required.modification->ric_actions_required_to_be_remd_list,
                         ASN1_E2AP_ID_RIC_ACTION_REQUIRED_TO_BE_REMD_ITEM)
                   .ric_action_required_to_be_remd_item();
  item.ric_action_id = ric_action_id;
  item.cause         = cause;
  return required;
}

e2_subscription_required_message
e2_subscription_manager_impl::withdraw_subscriptions(uint16_t                               ran_function_id,
                                                     const std::optional<ric_request_id_s>& ric_request_id,
                                                     const cause_c&                         cause)
{
  e2_subscription_required_message required;
  for (auto& [key, subscription] : subscriptions) {
    e2_subscription_info_t& info = subscription.subscription_info;
    if (info.ran_function_id != ran_function_id) {
      continue;
    }
    if (ric_request_id.has_value() and (info.request_id.ric_requestor_id != ric_request_id->ric_requestor_id or
                                        info.request_id.ric_instance_id != ric_request_id->ric_instance_id)) {
      continue;
    }
    // The subscription stays until the RIC deletes it, as per O-RAN.WG3.TS.E2AP, Section 8.2. Its report services,
    // and the reports of the service model that they hold, end here; the indication procedure has nothing to send.
    info.action_list.clear();
    required.type = e2_subscription_required_message::kind::deletion;
    ric_sub_with_cause_item_s& sub_item =
        append_ie(required.deletion->ric_sub_to_be_remd, ASN1_E2AP_ID_RIC_SUB_WITH_CAUSE_ITEM)
            .ric_sub_with_cause_item();
    sub_item.ric_request_id  = info.request_id;
    sub_item.ran_function_id = info.ran_function_id;
    sub_item.cause           = cause;
    logger.info("Subscription (Requestor: {}, Instance: {}) of RAN function {} can no longer be served",
                info.request_id.ric_requestor_id,
                info.request_id.ric_instance_id,
                ran_function_id);
  }
  return required;
}

e2_subscribe_reponse_message
e2_subscription_manager_impl::handle_subscription_setup(const asn1::e2ap::ric_sub_request_s& msg)
{
  e2_subscription_t            subscription                  = {};
  e2_subscribe_reponse_message outcome                       = {};
  outcome.request_id                                         = msg->ric_request_id;
  outcome.ran_function_id                                    = msg->ran_function_id;
  subscription.subscription_info.request_id.ric_requestor_id = msg->ric_request_id.ric_requestor_id;
  subscription.subscription_info.request_id.ric_instance_id  = msg->ric_request_id.ric_instance_id;
  subscription.subscription_info.ran_function_id             = msg->ran_function_id;
  e2sm_event_trigger_definition event_trigger_def;

  if (supported_ran_functions.count(msg->ran_function_id)) {
    e2sm_interface* e2sm = e2sm_mngr.get_e2sm_interface(msg->ran_function_id);
    if (e2sm == nullptr) {
      // The node offered the function but the RIC did not accept it at E2 Setup (or a RIC Service Update): it is not
      // a function of the association, as per O-RAN.WG3.TS.E2AP, Section 8.2.1.3.
      logger.error("Failed to get E2SM interface, RAN function {} not in allowed list", msg->ran_function_id);
      outcome.success                           = false;
      outcome.cause.emplace().set_ric_request() = cause_ric_request_e::ran_function_id_invalid;
      return outcome;
    }
    event_trigger_def = e2sm->get_e2sm_packer().handle_packed_event_trigger_definition(
        msg->ric_sub_details.ric_event_trigger_definition);
    if (event_trigger_def.ric_service_type == e2sm_event_trigger_definition::UNKNOWN) {
      // The event trigger definition cannot be decoded or is not supported, as per O-RAN.WG3.TS.E2AP, Section 8.2.1.3.
      logger.error("Failed to decode the event trigger definition of RAN function {}", msg->ran_function_id);
      outcome.success                           = false;
      outcome.cause.emplace().set_ric_request() = cause_ric_request_e::event_trigger_not_supported;
      return outcome;
    }
    subscription.subscription_info.report_period = report_period_of(event_trigger_def, logger);
    // The service models whose actions depend on the event trigger read it when they admit and start the actions.
    auto event_trigger_buf = msg->ric_sub_details.ric_event_trigger_definition.deep_copy();
    if (not event_trigger_buf.has_value()) {
      logger.warning("Failed to deep copy a byte_buffer");
      outcome.success                    = false;
      outcome.cause.emplace().set_misc() = cause_misc_e::ctrl_processing_overload;
      return outcome;
    }
    subscription.subscription_info.event_trigger_definition = std::move(event_trigger_buf.value());

    // RIC Subscription Start Time and End Time, as per O-RAN.WG3.TS.E2AP, Section 8.2.1.2. A start time that has
    // passed is ignored. An end time that has passed or that is not after the start time is invalid (Section 8.2.1.3).
    const int64_t now = utc_now();
    if (msg->ric_sub_start_time_present) {
      const int64_t start = utc_ns_of_ric_time(msg->ric_sub_start_time);
      if (start > now) {
        subscription.start_utc_ns = start;
      }
    }
    if (msg->ric_sub_end_time_present) {
      const int64_t end = utc_ns_of_ric_time(msg->ric_sub_end_time);
      if (end <= now or (subscription.start_utc_ns.has_value() and end <= *subscription.start_utc_ns)) {
        logger.error("Invalid RIC Subscription End Time of subscription (Requestor: {}, Instance: {})",
                     msg->ric_request_id.ric_requestor_id,
                     msg->ric_request_id.ric_instance_id);
        outcome.success                           = false;
        outcome.cause.emplace().set_ric_request() = cause_ric_request_e::ric_sub_end_time_invalid;
        return outcome;
      }
      subscription.end_utc_ns = end;
    }

    outcome.request_id.ric_requestor_id = subscription.subscription_info.request_id.ric_requestor_id;
    outcome.request_id.ric_instance_id  = subscription.subscription_info.request_id.ric_instance_id;
    outcome.ran_function_id             = subscription.subscription_info.ran_function_id;
    auto insert_result                  = subscriptions.insert(std::pair<e2_subscription_key_t, e2_subscription_t>(
        std::make_tuple(subscription.subscription_info.request_id.ric_requestor_id,
                        subscription.subscription_info.request_id.ric_instance_id),
        std::move(subscription)));
    if (not insert_result.second) {
      // A subscription with this RIC request ID already exists. The subscriptions map is the source of truth for
      // duplicate detection, so reject the request instead of corrupting the running subscription state.
      logger.error("Duplicate RIC Subscription Request (Requestor: {}, Instance: {})",
                   outcome.request_id.ric_requestor_id,
                   outcome.request_id.ric_instance_id);
      outcome.success                           = false;
      outcome.cause.emplace().set_ric_request() = cause_ric_request_e::duplicate_ric_request_id;
      return outcome;
    }
    get_subscription_result(
        msg->ran_function_id, outcome, insert_result.first->second, msg->ric_sub_details.ric_action_to_be_setup_list);
    if (!outcome.success) {
      logger.error("Failed to setup subscription");
      subscriptions.erase({outcome.request_id.ric_requestor_id, outcome.request_id.ric_instance_id});
    }
  } else {
    outcome.request_id.ric_requestor_id       = subscription.subscription_info.request_id.ric_requestor_id;
    outcome.request_id.ric_instance_id        = subscription.subscription_info.request_id.ric_instance_id;
    outcome.success                           = false;
    outcome.cause.emplace().set_ric_request() = cause_ric_request_e::ran_function_id_invalid;
    logger.error("RAN function ID={} not supported", msg->ran_function_id);
  }
  return outcome;
}

e2_subscribe_delete_response_message
e2_subscription_manager_impl::handle_subscription_delete(const asn1::e2ap::ric_sub_delete_request_s& msg)
{
  e2_subscribe_delete_response_message outcome = {};
  outcome.request_id.ric_requestor_id          = msg->ric_request_id.ric_requestor_id;
  outcome.request_id.ric_instance_id           = msg->ric_request_id.ric_instance_id;
  outcome.response->ran_function_id            = msg->ran_function_id;
  outcome.response->ric_request_id             = msg->ric_request_id;
  outcome.success                              = false;
  // E2AP v3.01, Section 8.2.2.4: a request whose RAN Function ID is not that of the subscription is refused, as a
  // modification is.
  const auto sub_it = subscriptions.find({outcome.request_id.ric_requestor_id, outcome.request_id.ric_instance_id});
  if (sub_it != subscriptions.end() and sub_it->second.subscription_info.ran_function_id == msg->ran_function_id) {
    outcome.success = true;
  } else {
    outcome.failure->ric_request_id  = msg->ric_request_id;
    outcome.failure->ran_function_id = msg->ran_function_id;
    outcome.failure->cause           = ric_request_cause(cause_ric_request_e::request_id_unknown);
    logger.error("RIC instance ID not found");
  }
  return outcome;
}

bool e2_subscription_manager_impl::start_subscription(const asn1::e2ap::ric_request_id_s& ric_request_id,
                                                      uint16_t                            ran_func_id,
                                                      e2_event_manager&                   ev_mng,
                                                      e2_message_notifier&                tx_pdu_notifier,
                                                      timer_factory                       timers)
{
  e2_subscription_key_t key{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id};

  auto it = subscriptions.find(key);
  if (it == subscriptions.end()) {
    logger.debug("No E2 subscription stored for Requestor ID: {}, Instance ID: {}",
                 ric_request_id.ric_requestor_id,
                 ric_request_id.ric_instance_id);
    return false;
  }
  auto& subscription = it->second;
  if (not subscription.indication_task.empty() and not subscription.indication_task.ready()) {
    logger.error("Indication procedure already active for Requestor ID: {}, Instance ID: {}",
                 ric_request_id.ric_requestor_id,
                 ric_request_id.ric_instance_id);
    return false;
  }

  e2sm_interface* e2sm = e2sm_mngr.get_e2sm_interface(ran_func_id);
  if (e2sm == nullptr) {
    logger.error("Failed to get E2SM interface for RAN function ID {}", ran_func_id);
    subscriptions.erase(it);
    return false;
  }
  try {
    subscription.subscription_info.counter = ran_functions::function_counter_table::instance().open_subscription(
        {ran_functions::counted_interface::e2,
         ran_func_id,
         ran_functions::e2_counter_peer(ric_index, ric_request_id.ric_requestor_id),
         static_cast<uint32_t>(ric_request_id.ric_instance_id)});
  } catch (...) {
    // Without its row the subscription is served and not counted.
  }
  for (auto& action : subscription.subscription_info.action_list) {
    auto& action_def = action.action_definition;
    if (action.ric_action_type == asn1::e2ap::ric_action_type_e::report) {
      action.report_service =
          e2sm->get_e2sm_report_service(action_def, subscription.subscription_info.event_trigger_definition);
      if (action.report_service == nullptr) {
        logger.error("Failed to get E2SM report service for RAN function ID {}", ran_func_id);
        subscriptions.erase(it);
        return false;
      }
      if (subscription.start_utc_ns.has_value()) {
        // The event trigger is enabled from the start time: the reports start then.
        continue;
      }
      action.event_driven = action.report_service->start_event_driven_reports(
          make_sender(tx_pdu_notifier, subscription.subscription_info, action));
    }
  }
  subscription.subscription_info.active = not subscription.start_utc_ns.has_value();
  subscription.notifier                 = &tx_pdu_notifier;
  subscription.events                   = &ev_mng;

  // Register the subscription delete event source before launching the indication procedure, which subscribes to it.
  ev_mng.add_sub_del_req(ric_request_id, timers);
  subscription.indication_task =
      launch_async<e2ap_indication_procedure>(tx_pdu_notifier, ev_mng, subscription.subscription_info, logger);

  // The timers of the start and end times run on the executor of the agent.
  if (subscription.start_utc_ns.has_value()) {
    subscription.start_timer = timers.create_timer();
    arm_subscription_time(key, true);
  }
  if (subscription.end_utc_ns.has_value()) {
    subscription.end_timer = timers.create_timer();
    arm_subscription_time(key, false);
  }
  return true;
}

void e2_subscription_manager_impl::arm_subscription_time(const e2_subscription_key_t& key, bool start)
{
  auto it = subscriptions.find(key);
  if (it == subscriptions.end()) {
    return;
  }
  e2_subscription_t&           subscription = it->second;
  const std::optional<int64_t> at           = start ? subscription.start_utc_ns : subscription.end_utc_ns;
  unique_timer&                timer        = start ? subscription.start_timer : subscription.end_timer;
  if (not at.has_value() or not timer.is_valid()) {
    return;
  }
  // Milliseconds to the time, rounded up, so that the timer never expires before it.
  const int64_t remaining_ns = *at - utc_now();
  if (remaining_ns <= 0) {
    if (start) {
      start_reports(key);
    } else {
      end_subscription(key);
    }
    return;
  }
  const auto remaining = std::chrono::milliseconds((remaining_ns + 999'999) / 1'000'000);
  timer.set(std::min(remaining, max_subscription_time_step),
            [this, key, start]() { arm_subscription_time(key, start); });
  timer.run();
}

void e2_subscription_manager_impl::start_reports(const e2_subscription_key_t& key)
{
  auto it = subscriptions.find(key);
  if (it == subscriptions.end() or it->second.subscription_info.active) {
    return;
  }
  e2_subscription_t&      subscription = it->second;
  e2_subscription_info_t& info         = subscription.subscription_info;
  info.active                          = true;
  logger.info("Subscription (Requestor: {}, Instance: {}) reaches its start time",
              info.request_id.ric_requestor_id,
              info.request_id.ric_instance_id);
  for (ric_action_t& action : info.action_list) {
    if (action.report_service != nullptr and subscription.notifier != nullptr) {
      action.event_driven =
          action.report_service->start_event_driven_reports(make_sender(*subscription.notifier, info, action));
    }
  }
  // A periodic event trigger counts its periods from the start time: the indication procedure restarts its wait.
  if (subscription.events != nullptr) {
    auto event_it = subscription.events->sub_del_reqs.find(key);
    if (event_it != subscription.events->sub_del_reqs.end() and event_it->second != nullptr) {
      info.reschedule = true;
      if (not event_it->second->set(protocol_transaction_failure::cancel)) {
        info.reschedule = false;
      }
    }
  }
}

void e2_subscription_manager_impl::end_subscription(const e2_subscription_key_t& key)
{
  auto it = subscriptions.find(key);
  if (it == subscriptions.end()) {
    return;
  }
  e2_subscription_info_t& info = it->second.subscription_info;
  logger.info("Subscription (Requestor: {}, Instance: {}) reaches its end time",
              info.request_id.ric_requestor_id,
              info.request_id.ric_instance_id);
  // The event trigger is disabled and the node asks the RIC to delete the subscription, as per O-RAN.WG3.TS.E2AP,
  // Section 8.2.1.2.
  it->second.start_timer.reset();
  info.active                                      = false;
  const ric_request_id_s           request_id      = info.request_id;
  const uint16_t                   ran_function_id = info.ran_function_id;
  e2_subscription_required_message required        = withdraw_subscriptions(
      ran_function_id, request_id, ric_request_cause(cause_ric_request_e::ric_sub_end_time_expired));
  if (end_notifier != nullptr) {
    end_notifier->on_subscription_required(required);
  }
}

void e2_subscription_manager_impl::stop_subscription(const asn1::e2ap::ric_request_id_s&         ric_request_id,
                                                     e2_event_manager&                           ev_mng,
                                                     const asn1::e2ap::ric_sub_delete_request_s& msg)
{
  e2_subscription_key_t key{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id};

  auto sub_it = subscriptions.find(key);
  if (sub_it == subscriptions.end()) {
    logger.debug("RIC instance ID not found");
    return;
  }
  auto event_it = ev_mng.sub_del_reqs.find(key);
  if (event_it != ev_mng.sub_del_reqs.end() && event_it->second) {
    event_it->second->set(msg);
    sub_it->second.indication_task.await_ready();
  } else {
    logger.error(
        "State mismatch: E2 subscription event source is null or missing for Requestor ID: {}, Instance ID: {}",
        ric_request_id.ric_requestor_id,
        ric_request_id.ric_instance_id);
  }
  subscriptions.erase(sub_it);
  if (event_it != ev_mng.sub_del_reqs.end()) {
    ev_mng.sub_del_reqs.erase(event_it);
  }
}
bool e2_subscription_manager_impl::action_supported(const ric_action_to_be_setup_item_s& action,
                                                    uint16_t                             ran_func_id,
                                                    const asn1::e2ap::ric_request_id_s&  ric_request_id)
{
  e2sm_interface* e2sm = e2sm_mngr.get_e2sm_interface(ran_func_id);
  if (e2sm == nullptr) {
    logger.error("Failed to get E2SM interface, RAN function {} not in allowed list", ran_func_id);
    return false;
  }

  // REPORT is the only RIC service that the indication procedure serves.
  if (action.ric_action_type != asn1::e2ap::ric_action_type_e::report) {
    logger.error("Action {} not supported: its type is not REPORT", action.ric_action_id);
    return false;
  }
  auto action_def_buf = action.ric_action_definition.deep_copy();
  if (not action_def_buf.has_value()) {
    logger.warning("Failed to deep copy a byte_buffer");
    return false;
  }
  // An action that asks for delivery by reference carries the action definition of the service model inside, which
  // the service model admits as any other.
  const expected<std::optional<uint32_t>> unwrapped = unwrap_bulk(action_def_buf.value());
  if (not unwrapped.has_value()) {
    logger.info("Action {} not supported: its OCUDU-BulkActionDefinition does not decode", action.ric_action_id);
    return false;
  }
  const std::optional<uint32_t> bulk = unwrapped.value();
  ric_action_to_be_setup_item_s inner;
  if (bulk.has_value()) {
    inner                       = action;
    inner.ric_action_definition = action_def_buf.value().copy();
    logger.info("Action {} asks for delivery by reference above {} octets", action.ric_action_id, *bulk);
  }

  e2_subscription_info_t& info =
      subscriptions[{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id}].subscription_info;
  if (e2sm->action_supported(bulk.has_value() ? inner : action, info.event_trigger_definition)) {
    ric_action_t admitted{std::move(action_def_buf.value()), action.ric_action_id, action.ric_action_type};
    admitted.bulk_minimum_bytes = bulk;
    subscriptions[{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id}]
        .subscription_info.action_list.push_back(std::move(admitted));
    return true;
  }

  logger.error("Action not supported {}", action.ric_action_id);
  return false;
}

void e2_subscription_manager_impl::get_subscription_result(uint16_t                              ran_func_id,
                                                           e2_subscribe_reponse_message&         outcome,
                                                           e2_subscription_t&                    subscription,
                                                           const ric_actions_to_be_setup_list_l& actions)
{
  outcome.success                     = false;
  outcome.request_id.ric_requestor_id = subscription.subscription_info.request_id.ric_requestor_id;
  outcome.request_id.ric_instance_id  = subscription.subscription_info.request_id.ric_instance_id;
  for (unsigned i = 0, e = actions.size(); i != e; ++i) {
    auto& action = actions[i].value().ric_action_to_be_setup_item();
    if (action_supported(action, ran_func_id, outcome.request_id)) {
      outcome.success = true;
      outcome.admitted_list.resize(outcome.admitted_list.size() + 1);
      outcome.admitted_list.back().value().ric_action_admitted_item().ric_action_id = action.ric_action_id;
    } else {
      outcome.not_admitted_list.resize(outcome.not_admitted_list.size() + 1);
      outcome.not_admitted_list.back().value().ric_action_not_admitted_item().ric_action_id = action.ric_action_id;
      outcome.not_admitted_list.back().value().ric_action_not_admitted_item().cause.set_ric_request() =
          cause_ric_request_e::action_not_supported;
    }
  }
  if (not outcome.success and not outcome.cause.has_value() and actions.size() != 0) {
    // None of the actions is admitted: the failure states why, as per O-RAN.WG3.TS.E2AP, Section 8.2.1.3.
    outcome.cause.emplace().set_ric_request() = cause_ric_request_e::action_not_supported;
  }
}

void e2_subscription_manager_impl::add_e2sm_service(std::string oid, std::unique_ptr<e2sm_interface> e2sm_iface)
{
  e2sm_iface_list.emplace(oid, std::move(e2sm_iface));
}

e2sm_interface* e2_subscription_manager_impl::get_e2sm_interface(std::string oid)
{
  auto it = e2sm_iface_list.find(oid);
  if (it == e2sm_iface_list.end()) {
    logger.error("OID not supported");
    return nullptr;
  }
  return &(*(it->second));
}

void e2_subscription_manager_impl::add_ran_function_oid(uint16_t ran_func_id, std::string oid)
{
  if (e2sm_mngr.get_e2sm_interface(oid) != nullptr) {
    supported_ran_functions.emplace(ran_func_id, oid);
  } else {
    logger.error("OID not supported");
  }
}
