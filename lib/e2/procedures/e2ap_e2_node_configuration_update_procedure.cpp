// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_e2_node_configuration_update_procedure.h"
#include "../common/e2ap_asn1_helpers.h"
#include "../common/e2ap_asn1_utils.h"

using namespace ocudu;
using namespace asn1::e2ap;

/// [Implementation-defined] Longest wait for the answer of the Near-RT RIC to an E2 NODE CONFIGURATION UPDATE.
static constexpr std::chrono::milliseconds e2_node_configuration_update_timeout{5000};

e2ap_e2_node_configuration_update_procedure::e2ap_e2_node_configuration_update_procedure(
    const e2_node_configuration_update_message& request_,
    uint8_t                                     transaction_id_,
    e2_message_notifier&                        notif_,
    e2_event_manager&                           ev_mng_,
    ocudulog::basic_logger&                     logger_) :
  transaction_id(transaction_id_), notifier(notif_), ev_mng(ev_mng_), logger(logger_)
{
  auto copy_all = [](const std::vector<e2_node_component_config>& from, std::vector<e2_node_component_config>& to) {
    for (const e2_node_component_config& item : from) {
      to.push_back({item.interface_type, item.request_part.copy(), item.response_part.copy(), item.component_id});
    }
  };
  copy_all(request_.additions, request.additions);
  copy_all(request_.updates, request.updates);
  copy_all(request_.removals, request.removals);
  request.tnl_removals = request_.tnl_removals;
}

void e2ap_e2_node_configuration_update_procedure::operator()(coro_context<async_task<bool>>& ctx)
{
  CORO_BEGIN(ctx);

  while (true) {
    transaction_sink.subscribe_to(ev_mng.e2node_cfg_upd_outcome, e2_node_configuration_update_timeout);
    send_e2_node_configuration_update();
    CORO_AWAIT(transaction_sink);

    if (not retry_required()) {
      break;
    }
    // The loss of the association, or a reset, ends the wait and the procedure.
    retry_observer.subscribe_to(ev_mng.e2node_cfg_upd_retry, time_to_wait, true);
    CORO_AWAIT_VALUE(retry_now, retry_observer);
    if (not retry_now) {
      logger.info("\"{}\" was cancelled before it was sent again", name());
      CORO_EARLY_RETURN(false);
    }
  }

  if (transaction_sink.timeout_expired()) {
    logger.warning("\"{}\" timed out waiting for the RIC", name());
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.protocol_transaction_failed()) {
    logger.info("\"{}\" was cancelled", name());
    CORO_EARLY_RETURN(false);
  }
  if (not transaction_id_matches(transaction_sink, transaction_id)) {
    logger.warning("\"{}\" received an answer with an unexpected transaction id", name());
    CORO_EARLY_RETURN(false);
  }
  if (transaction_sink.failed()) {
    logger.warning("\"{}\" failed: cause={}", name(), get_cause_str(transaction_sink.failure()->cause));
    CORO_EARLY_RETURN(false);
  }
  log_acknowledge();
  CORO_RETURN(true);
}

bool e2ap_e2_node_configuration_update_procedure::retry_required()
{
  if (not transaction_sink.failed() or not transaction_id_matches(transaction_sink, transaction_id)) {
    return false;
  }
  const e2node_cfg_upd_fail_s& fail = transaction_sink.failure();
  if (not fail->time_to_wait_present or nof_retries >= max_retries) {
    return false;
  }
  ++nof_retries;
  time_to_wait = std::chrono::seconds{fail->time_to_wait.to_number()};
  logger.info("\"{}\" failed: cause={}. Sending it again in {}ms ({}/{})",
              name(),
              get_cause_str(fail->cause),
              time_to_wait.count(),
              nof_retries,
              max_retries);
  // The new attempt is a new transaction.
  ++transaction_id;
  return true;
}

void e2ap_e2_node_configuration_update_procedure::log_acknowledge()
{
  const e2node_cfg_upd_ack_s& ack     = transaction_sink.response();
  unsigned                    nof_ok  = 0;
  unsigned                    nof_bad = 0;
  auto                        count   = [&nof_ok, &nof_bad, this](const e2node_component_cfg_ack_s& item_ack) {
    if (item_ack.upd_outcome.value == e2node_component_cfg_ack_s::upd_outcome_opts::success) {
      ++nof_ok;
      return;
    }
    ++nof_bad;
    logger.warning("The RIC did not accept a node component configuration: cause={}",
                   item_ack.fail_cause_present ? get_cause_str(item_ack.fail_cause) : "none");
  };
  if (ack->e2node_component_cfg_addition_ack_present) {
    for (const auto& item : ack->e2node_component_cfg_addition_ack) {
      count(item.value().e2node_component_cfg_addition_ack_item().e2node_component_cfg_ack);
    }
  }
  if (ack->e2node_component_cfg_upd_ack_present) {
    for (const auto& item : ack->e2node_component_cfg_upd_ack) {
      count(item.value().e2node_component_cfg_upd_ack_item().e2node_component_cfg_ack);
    }
  }
  if (ack->e2node_component_cfg_removal_ack_present) {
    for (const auto& item : ack->e2node_component_cfg_removal_ack) {
      count(item.value().e2node_component_cfg_removal_ack_item().e2node_component_cfg_ack);
    }
  }
  logger.info("\"{}\" finished: {} node component configuration(s) accepted, {} not accepted", name(), nof_ok, nof_bad);
}

void e2ap_e2_node_configuration_update_procedure::send_e2_node_configuration_update()
{
  e2_message msg = {};
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_E2NODE_CFG_UPD);
  e2node_cfg_upd_s& update = msg.pdu.init_msg().value.e2node_cfg_upd();
  update->transaction_id   = transaction_id;

  if (not request.additions.empty()) {
    update->e2node_component_cfg_addition_present = true;
    update->e2node_component_cfg_addition.resize(request.additions.size());
    for (unsigned i = 0, e = request.additions.size(); i != e; ++i) {
      update->e2node_component_cfg_addition[i].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_ADDITION_ITEM);
      auto& item = update->e2node_component_cfg_addition[i].value().e2node_component_cfg_addition_item();
      item.e2node_component_interface_type = map_interface_type(request.additions[i].interface_type);
      fill_e2node_component_id(item.e2node_component_id, request.additions[i]);
      fill_e2node_component_cfg(logger, item.e2node_component_cfg, request.additions[i]);
    }
  }
  if (not request.updates.empty()) {
    update->e2node_component_cfg_upd_present = true;
    update->e2node_component_cfg_upd.resize(request.updates.size());
    for (unsigned i = 0, e = request.updates.size(); i != e; ++i) {
      update->e2node_component_cfg_upd[i].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_UPD_ITEM);
      auto& item = update->e2node_component_cfg_upd[i].value().e2node_component_cfg_upd_item();
      item.e2node_component_interface_type = map_interface_type(request.updates[i].interface_type);
      fill_e2node_component_id(item.e2node_component_id, request.updates[i]);
      fill_e2node_component_cfg(logger, item.e2node_component_cfg, request.updates[i]);
    }
  }
  if (not request.removals.empty()) {
    update->e2node_component_cfg_removal_present = true;
    update->e2node_component_cfg_removal.resize(request.removals.size());
    for (unsigned i = 0, e = request.removals.size(); i != e; ++i) {
      update->e2node_component_cfg_removal[i].load_info_obj(ASN1_E2AP_ID_E2NODE_COMPONENT_CFG_REMOVAL_ITEM);
      auto& item = update->e2node_component_cfg_removal[i].value().e2node_component_cfg_removal_item();
      item.e2node_component_interface_type = map_interface_type(request.removals[i].interface_type);
      fill_e2node_component_id(item.e2node_component_id, request.removals[i]);
    }
  }
  if (not request.tnl_removals.empty()) {
    update->e2node_tnl_assoc_removal_present = true;
    update->e2node_tnl_assoc_removal.resize(request.tnl_removals.size());
    for (unsigned i = 0, e = request.tnl_removals.size(); i != e; ++i) {
      update->e2node_tnl_assoc_removal[i].load_info_obj(ASN1_E2AP_ID_E2NODE_TNL_ASSOC_REMOVAL_ITEM);
      auto& item        = update->e2node_tnl_assoc_removal[i].value().e2node_tnl_assoc_removal_item();
      item.tnl_info     = request.tnl_removals[i].node;
      item.tnl_info_ric = request.tnl_removals[i].ric;
    }
  }
  logger.info("Sending E2 Node Configuration Update of {} added, {} updated and {} removed component(s) and {} removed "
              "TNL association(s), transaction id={}",
              request.additions.size(),
              request.updates.size(),
              request.removals.size(),
              request.tnl_removals.size(),
              transaction_id);
  notifier.on_new_message(msg);
}
