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

} // namespace

#define E2SM_IFACE(ran_function_id_value) e2sm_iface_list[supported_ran_functions[ran_function_id_value]]

e2_subscription_manager_impl::e2_subscription_manager_impl(e2sm_manager& e2sm_mngr_) :
  e2sm_mngr(e2sm_mngr_), logger(ocudulog::fetch_basic_logger("E2-SUBSCRIBER"))
{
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
  auto plan = [&](uint16_t action_id, ric_action_type_e type, const byte_buffer& definition, bool replaces) {
    if (type != ric_action_type_e::report) {
      return false;
    }
    ric_action_to_be_setup_item_s item;
    item.ric_action_id         = action_id;
    item.ric_action_type       = type;
    item.ric_action_definition = definition.copy();
    auto def_buf               = definition.deep_copy();
    if (not def_buf.has_value()) {
      return false;
    }
    if (not e2sm->action_supported(item, trigger)) {
      return false;
    }
    std::unique_ptr<e2sm_report_service> service = e2sm->get_e2sm_report_service(definition, trigger);
    if (service == nullptr) {
      return false;
    }
    planned.push_back({ric_action_t{std::move(def_buf.value()), action_id, type, std::move(service)}, replaces});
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
        done = not definition.empty() and plan(request.ric_action_id, action_it->ric_action_type, definition, true);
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
      if (not plan(action.ric_action_id, action.ric_action_type, action.action_definition, true)) {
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
        if (definition.empty() or not plan(request.ric_action_id, request.ric_action_type, definition, false)) {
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
    next.action.event_driven = next.action.report_service->start_event_driven_reports(
        std::make_unique<e2ap_indication_sender>(tx_pdu_notifier, info, next.action, logger, end_notifier));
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
  if (subscriptions.count({outcome.request_id.ric_requestor_id, outcome.request_id.ric_instance_id})) {
    outcome.success = true;
  } else {
    // The failure names the subscription of the request (both IEs are mandatory) and why it was not deleted.
    outcome.failure->ran_function_id               = msg->ran_function_id;
    outcome.failure->ric_request_id                = msg->ric_request_id;
    outcome.failure->cause.set_ric_request().value = asn1::e2ap::cause_ric_request_opts::request_id_unknown;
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
         static_cast<uint32_t>(ric_request_id.ric_requestor_id),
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
      action.event_driven = action.report_service->start_event_driven_reports(std::make_unique<e2ap_indication_sender>(
          tx_pdu_notifier, subscription.subscription_info, action, logger, end_notifier));
    }
  }

  // Register the subscription delete event source before launching the indication procedure, which subscribes to it.
  ev_mng.add_sub_del_req(ric_request_id, timers);
  subscription.indication_task =
      launch_async<e2ap_indication_procedure>(tx_pdu_notifier, ev_mng, subscription.subscription_info, logger);
  return true;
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

  e2_subscription_info_t& info =
      subscriptions[{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id}].subscription_info;
  if (e2sm->action_supported(action, info.event_trigger_definition)) {
    subscriptions[{ric_request_id.ric_requestor_id, ric_request_id.ric_instance_id}]
        .subscription_info.action_list.push_back(
            {std::move(action_def_buf.value()), action.ric_action_id, action.ric_action_type});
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
