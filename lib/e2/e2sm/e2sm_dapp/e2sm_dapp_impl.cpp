// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_dapp_impl.h"
#include "e2sm_dapp_report_service_impl.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace ocudu;

struct e2sm_dapp_impl::shared_state {
  /// Service model, or null once it is destroyed. The E2 executor reads and clears it.
  std::atomic<e2sm_dapp_impl*> parent{nullptr};
};

/// Returns the dApps of the map, which are those with a subscribed E3 RAN function.
static std::vector<e2sm_dapp_e3_subscription> get_map(e2sm_dapp_e3_bridge& bridge)
{
  std::vector<e2sm_dapp_e3_subscription> map = bridge.get_dapp_subscriptions();
  map.erase(std::remove_if(map.begin(),
                           map.end(),
                           [](const e2sm_dapp_e3_subscription& sub) { return sub.ran_function_ids.empty(); }),
            map.end());
  return map;
}

e2sm_dapp_impl::e2sm_dapp_impl(ocudulog::basic_logger&              logger_,
                               e2sm_dapp_asn1_packer&               packer_,
                               std::shared_ptr<e2sm_dapp_e3_bridge> bridge_,
                               task_executor&                       e2_exec_,
                               const e2sm_dapp_node_id&             node_id_) :
  logger(logger_),
  packer(packer_),
  bridge(std::move(bridge_)),
  e2_exec(e2_exec_),
  node_id(node_id_),
  shared(std::make_shared<shared_state>())
{
  shared->parent = this;
  announced_map  = get_map(*bridge);
  bridge->add_observer(*this);
}

e2sm_dapp_impl::~e2sm_dapp_impl()
{
  // No report or change is in progress once the observer is removed. Tasks that are still queued find no parent.
  bridge->remove_observer(*this);
  shared->parent = nullptr;
}

e2sm_handler& e2sm_dapp_impl::get_e2sm_packer()
{
  return packer;
}

bool e2sm_dapp_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action)
{
  if (ric_action.ric_action_type != ric_action_type_e::report) {
    logger.info("E2SM-DAPP has no insert or policy service, action {} not admitted", ric_action.ric_action_id);
    return false;
  }
  std::optional<int64_t> style = e2sm_dapp_asn1_packer::unpack_report_style(ric_action.ric_action_definition);
  if (not style.has_value()) {
    logger.info("E2SM-DAPP action definition of action {} does not decode, not admitted", ric_action.ric_action_id);
    return false;
  }
  if (*style != static_cast<int64_t>(e2sm_dapp_report_style::e3_data_report) and
      *style != static_cast<int64_t>(e2sm_dapp_report_style::e3_subscription_map)) {
    logger.info("E2SM-DAPP report style {} of action {} is unknown, not admitted", *style, ric_action.ric_action_id);
    return false;
  }
  return true;
}

std::unique_ptr<e2sm_report_service> e2sm_dapp_impl::get_e2sm_report_service(const byte_buffer& action_definition)
{
  std::optional<int64_t> style = e2sm_dapp_asn1_packer::unpack_report_style(action_definition);
  if (not style.has_value() or (*style != 1 and *style != 2)) {
    return nullptr;
  }
  return std::make_unique<e2sm_dapp_report_service>(*this, static_cast<e2sm_dapp_report_style>(*style));
}

bool e2sm_dapp_impl::add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service_)
{
  // The grammar has one control style.
  if (control_service_ == nullptr or control_service_->get_style_type() != 1 or control_service != nullptr) {
    return false;
  }
  control_service = std::move(control_service_);
  return true;
}

e2sm_control_service* e2sm_dapp_impl::get_e2sm_control_service(const e2sm_ric_control_request& req)
{
  // The control header carries no style, so every control is of the one style. The service refuses a request that
  // did not decode.
  return control_service.get();
}

void e2sm_dapp_impl::set_ran_function_update_notifier(e2sm_ran_function_update_notifier* notifier)
{
  update_notifier = notifier;
}

void e2sm_dapp_impl::add_subscriber(e2sm_dapp_report_style style, e2sm_indication_sender& sender)
{
  if (style == e2sm_dapp_report_style::e3_data_report) {
    data_report_subscribers.push_back(&sender);
    nof_data_report_subscribers.store(data_report_subscribers.size(), std::memory_order_relaxed);
  } else {
    subscription_map_subscribers.push_back(&sender);
  }
}

void e2sm_dapp_impl::remove_subscriber(e2sm_indication_sender& sender)
{
  auto erase_from = [&sender](std::vector<e2sm_indication_sender*>& list) {
    list.erase(std::remove(list.begin(), list.end(), &sender), list.end());
  };
  erase_from(data_report_subscribers);
  erase_from(subscription_map_subscribers);
  nof_data_report_subscribers.store(data_report_subscribers.size(), std::memory_order_relaxed);
}

void e2sm_dapp_impl::on_dapp_report(const e2sm_dapp_e3_report& report)
{
  // Without a subscribed xApp a report costs this load.
  if (nof_data_report_subscribers.load(std::memory_order_relaxed) == 0) {
    return;
  }
  if (report.data.empty() or report.data.size() > static_cast<size_t>(asn1::e2sm_dapp::max_e2sm_dapp_ind_msg_size)) {
    nof_early_drops.fetch_add(1, std::memory_order_relaxed);
    logger.warning("dApp {} report of {} octets is outside 1..{}, dropped",
                   report.dapp_id,
                   report.data.size(),
                   asn1::e2sm_dapp::max_e2sm_dapp_ind_msg_size);
    return;
  }

  // The indication is encoded here, once for all subscribers, which keeps the encoding off the E2 executor.
  byte_buffer ind_hdr;
  byte_buffer ind_msg;
  if (not e2sm_dapp_asn1_packer::pack_e3_data_report(ind_hdr, ind_msg, node_id, report, e2sm_dapp_realtime_ns())) {
    nof_early_drops.fetch_add(1, std::memory_order_relaxed);
    logger.warning("Failed to pack the E2SM-DAPP indication of a report of dApp {}, dropped", report.dapp_id);
    return;
  }
  if (not e2_exec.execute([state    = shared,
                           hdr      = std::move(ind_hdr),
                           msg      = std::move(ind_msg),
                           produced = std::chrono::steady_clock::now()]() {
        if (e2sm_dapp_impl* parent = state->parent.load()) {
          parent->handle_report(hdr, msg, produced);
        }
      })) {
    nof_early_drops.fetch_add(1, std::memory_order_relaxed);
  }
}

void e2sm_dapp_impl::handle_report(const byte_buffer&                    ind_hdr,
                                   const byte_buffer&                    ind_msg,
                                   std::chrono::steady_clock::time_point produced)
{
  if (data_report_subscribers.empty()) {
    return;
  }
  for (e2sm_indication_sender* sender : data_report_subscribers) {
    sender->send_report_made_at(ind_hdr, ind_msg, produced);
  }
  ++metrics.reports_relayed;
}

e2sm_dapp_metrics e2sm_dapp_impl::get_metrics() const
{
  e2sm_dapp_metrics result = metrics;
  result.reports_dropped   = nof_early_drops.load(std::memory_order_relaxed);
  return result;
}

void e2sm_dapp_impl::on_dapp_set_changed()
{
  if (not e2_exec.execute([state = shared]() {
        if (e2sm_dapp_impl* parent = state->parent.load()) {
          parent->handle_dapp_set_change();
        }
      })) {
    logger.warning("Failed to dispatch a change of the dApp set to the E2 executor");
  }
}

void e2sm_dapp_impl::handle_dapp_set_change()
{
  std::vector<e2sm_dapp_e3_subscription> map = get_map(*bridge);
  if (map == announced_map) {
    // Changes that leave the map as it is, such as a dApp without subscriptions, announce nothing.
    return;
  }
  announced_map = map;

  // The definition carries the map, so it changes with it: a new revision, announced in a RIC Service Update.
  packer.advance_revision();
  if (update_notifier != nullptr) {
    update_notifier->on_ran_function_definition_update(e2sm_dapp_asn1_packer::oid);
  }

  if (subscription_map_subscribers.empty()) {
    return;
  }
  byte_buffer ind_hdr;
  byte_buffer ind_msg;
  if (not e2sm_dapp_asn1_packer::pack_e3_subscription_map(ind_hdr, ind_msg, node_id, map, e2sm_dapp_realtime_ns())) {
    logger.warning("Failed to pack the E2SM-DAPP indication of the dApp E3 subscription map");
    return;
  }
  for (e2sm_indication_sender* sender : subscription_map_subscribers) {
    sender->send_report(ind_hdr, ind_msg);
  }
  ++metrics.subscription_maps_sent;
}
