// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_connection_update_procedure.h"
#include "../common/e2_association_set.h"

using namespace ocudu;
using namespace asn1::e2ap;

e2ap_connection_update_procedure::e2ap_connection_update_procedure(const e2conn_upd_s&     request_,
                                                                   e2_message_notifier&    ric_notif_,
                                                                   timer_factory           timers_,
                                                                   ocudulog::basic_logger& logger_,
                                                                   e2_association_set*     associations_) :
  request(request_), logger(logger_), ric_notif(ric_notif_), timers(timers_), associations(associations_)
{
}

void e2ap_connection_update_procedure::operator()(coro_context<async_task<void>>& ctx)
{
  CORO_BEGIN(ctx);
  logger.debug("\"{}\" initialized", name());

  {
    bool refused = false;
    if (request->e2conn_upd_rem_present and request->e2conn_upd_rem.size() != 0) {
      if (associations == nullptr) {
        logger.warning("\"{}\": the RIC removes a TNL association, and the node has only one", name());
        refused = true;
      } else {
        // The first association is the E2 interface itself: the RIC removes it with E2 Removal. A request that names
        // it changes nothing.
        for (const auto& ie : request->e2conn_upd_rem) {
          if (not associations->has(ie.value().e2conn_upd_rem_item().tnl_info)) {
            logger.warning("\"{}\": the RIC removes the first TNL association, or one that the node does not have",
                           name());
            refused = true;
          }
        }
        if (not refused) {
          for (const auto& ie : request->e2conn_upd_rem) {
            associations->remove(ie.value().e2conn_upd_rem_item().tnl_info);
          }
        }
      }
    }
    if (refused) {
      send_e2_connection_update_failure();
    } else {
      send_e2_connection_update_ack();
    }
  }

  logger.debug("\"{}\" finalized", name());
  CORO_RETURN();
}

void e2ap_connection_update_procedure::send_e2_connection_update_ack()
{
  e2_message msg;
  msg.pdu.set_successful_outcome().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
  e2conn_upd_ack_s& ack = msg.pdu.successful_outcome().value.e2conn_upd_ack();
  ack->transaction_id   = request->transaction_id;

  auto add_failed = [&ack](const tnl_info_s& tnl_info) {
    ack->e2conn_setup_failed_present = true;
    ack->e2conn_setup_failed.resize(ack->e2conn_setup_failed.size() + 1);
    ack->e2conn_setup_failed.back().load_info_obj(ASN1_E2AP_ID_E2CONN_SETUP_FAILED_ITEM);
    e2conn_setup_failed_item_s& item = ack->e2conn_setup_failed.back().value().e2conn_setup_failed_item();
    item.tnl_info                    = tnl_info;
    item.cause.set_transport().value = cause_transport_e::transport_res_unavailable;
  };
  auto add_setup = [&ack](const e2conn_upd_item_s& item) {
    ack->e2conn_setup_present = true;
    ack->e2conn_setup.resize(ack->e2conn_setup.size() + 1);
    ack->e2conn_setup.back().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
    ack->e2conn_setup.back().value().e2conn_upd_item() = item;
  };
  if (request->e2conn_upd_add_present) {
    for (const auto& ie : request->e2conn_upd_add) {
      const e2conn_upd_item_s& item = ie.value().e2conn_upd_item();
      if (associations != nullptr and associations->add(item.tnl_info, item.tnl_usage)) {
        add_setup(item);
      } else {
        add_failed(item.tnl_info);
      }
    }
  }
  if (request->e2conn_upd_modify_present) {
    for (const auto& ie : request->e2conn_upd_modify) {
      const e2conn_upd_item_s& item = ie.value().e2conn_upd_item();
      if (associations != nullptr) {
        if (associations->modify(item.tnl_info, item.tnl_usage)) {
          add_setup(item);
        } else {
          add_failed(item.tnl_info);
        }
        continue;
      }
      if (item.tnl_usage.value != tnl_usage_e::both) {
        // The only association carries both the RIC services and the support functions.
        add_failed(item.tnl_info);
        continue;
      }
      ack->e2conn_setup_present = true;
      ack->e2conn_setup.resize(ack->e2conn_setup.size() + 1);
      ack->e2conn_setup.back().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD_ITEM);
      ack->e2conn_setup.back().value().e2conn_upd_item() = item;
    }
  }
  logger.info("E2AP: Sending E2 Connection Update Acknowledge: {} association(s) set up, {} failed",
              ack->e2conn_setup_present ? ack->e2conn_setup.size() : 0,
              ack->e2conn_setup_failed_present ? ack->e2conn_setup_failed.size() : 0);
  ric_notif.on_new_message(msg);
}

void e2ap_connection_update_procedure::send_e2_connection_update_failure()
{
  logger.info("E2AP: Sending E2 Connection Update Failure");
  e2_message msg;
  msg.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_E2AP_ID_E2CONN_UPD);
  msg.pdu.unsuccessful_outcome().value.e2conn_upd_fail()->transaction_id = request->transaction_id;
  msg.pdu.unsuccessful_outcome().value.e2conn_upd_fail()->cause_present  = true;
  msg.pdu.unsuccessful_outcome().value.e2conn_upd_fail()->cause.set_transport() =
      cause_transport_e::transport_res_unavailable;
  ric_notif.on_new_message(msg);
}
