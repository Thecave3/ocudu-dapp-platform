// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2ap_indication_procedure.h"
#include "../common/e2_bulk_link.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/support/async/async_timer.h"

using namespace ocudu;
using namespace asn1::e2ap;

e2ap_indication_sender::e2ap_indication_sender(e2_message_notifier&                notif_,
                                               const e2_subscription_info_t&       subscription_info_,
                                               const ric_action_t&                 action_,
                                               ocudulog::basic_logger&             logger_,
                                               e2_subscription_end_notifier*       end_notifier_,
                                               std::unique_ptr<e2sm_bulk_delivery> bulk_) :
  notifier(notif_),
  request_id(subscription_info_.request_id),
  ran_function_id(subscription_info_.ran_function_id),
  ric_action_id(action_.ric_action_id),
  logger(logger_),
  counter(subscription_info_.counter),
  end_notifier(end_notifier_),
  bulk(std::move(bulk_))
{
}

void e2ap_indication_sender::end_reports(const cause_c& cause) noexcept
{
  logger.warning("The service model can no longer serve action {} of subscription (Requestor: {}, Instance: {})",
                 ric_action_id,
                 request_id.ric_requestor_id,
                 request_id.ric_instance_id);
  if (end_notifier != nullptr) {
    end_notifier->on_action_ended(request_id, ric_action_id, cause);
  }
}

void e2ap_indication_sender::count_dropped() noexcept
{
  if (counter) {
    counter->count_dropped();
  }
}

void e2ap_indication_sender::send_report(const byte_buffer& ind_hdr, const byte_buffer& ind_msg)
{
  send_report_made_at(ind_hdr, ind_msg, std::chrono::steady_clock::now());
}

void e2ap_indication_sender::send_report_made_at(const byte_buffer&                    ind_hdr,
                                                 const byte_buffer&                    ind_msg,
                                                 std::chrono::steady_clock::time_point produced)
{
  if (bulk != nullptr) {
    // The service model sends in band: the header still says so to a RIC that asked for delivery by reference.
    std::vector<uint8_t> header(ind_hdr.begin(), ind_hdr.end());
    auto wrapped = byte_buffer::create(e2_bulk_link::wrap_in_band(header, e2_bulk_in_band_reason::not_served));
    if (not wrapped.has_value() or wrapped.value().empty()) {
      count_dropped();
      return;
    }
    send_bulk_report_made_at(wrapped.value(), ind_msg, produced);
    return;
  }
  send_bulk_report_made_at(ind_hdr, ind_msg, produced);
}

void e2ap_indication_sender::send_bulk_report_made_at(const byte_buffer&                    ind_hdr,
                                                      const byte_buffer&                    ind_msg,
                                                      std::chrono::steady_clock::time_point produced)
{
  // The interval between reports, smoothed over about eight of them, sets how long the transport may keep one.
  if (last_produced.has_value() and produced > *last_produced) {
    auto interval = std::chrono::duration_cast<std::chrono::microseconds>(produced - *last_produced);
    period        = period.count() == 0 ? interval : (period * 7 + interval) / 8;
  }
  if (not last_produced.has_value() or produced > *last_produced) {
    last_produced = produced;
  }

  e2_message e2_msg;
  e2_msg.pdu.set_init_msg();
  e2_msg.pdu.init_msg().load_info_obj(ASN1_E2AP_ID_RIC_IND);
  e2_msg.pdu.init_msg().crit = asn1::crit_opts::ignore;
  ric_ind_s& ind             = e2_msg.pdu.init_msg().value.ric_ind();
  ind->ric_request_id        = request_id;
  ind->ran_function_id       = ran_function_id;
  ind->ric_action_id         = ric_action_id;
  ind->ric_ind_type.value    = ric_ind_type_e::ric_ind_type_opts::report;
  // The octets are shared with the other subscribers of the report, not copied.
  ind->ric_ind_hdr = ind_hdr.copy();
  ind->ric_ind_msg = ind_msg.copy();
  // The transport counts the indication as sent once it is sent, or as dropped.
  e2_msg.delivery = e2_indication_delivery{produced, period, counter};
  logger.debug("Sending E2 indication of an event-driven report");
  notifier.on_new_message(e2_msg);
}

e2ap_indication_procedure::e2ap_indication_procedure(e2_message_notifier&    notif_,
                                                     e2_event_manager&       ev_mng_,
                                                     e2_subscription_info_t& subscription_info_,
                                                     ocudulog::basic_logger& logger_) :
  notifier(notif_), ev_mng(ev_mng_), subscription(subscription_info_), logger(logger_)
{
}

void e2ap_indication_procedure::operator()(coro_context<eager_async_task<void>>& ctx)
{
  CORO_BEGIN(ctx);
  while (running) {
    if (!ev_mng.sub_del_reqs.count(
            {subscription.request_id.ric_requestor_id, subscription.request_id.ric_instance_id})) {
      logger.error("No subscription delete request found for RIC request ID (Requestor ID={}, Instance ID={})",
                   subscription.request_id.ric_requestor_id,
                   subscription.request_id.ric_instance_id);
      break;
    }

    transaction_sink.subscribe_to(
        *ev_mng.sub_del_reqs[{subscription.request_id.ric_requestor_id, subscription.request_id.ric_instance_id}].get(),
        subscription.report_period);

    CORO_AWAIT(transaction_sink);
    if (subscription.reschedule and transaction_sink.protocol_transaction_failed() and
        not transaction_sink.timeout_expired()) {
      // The report period changed: the wait restarts with the new period.
      subscription.reschedule = false;
      continue;
    }
    if (!transaction_sink.timeout_expired()) {
      logger.info("Subscription deleted");
      running = false;
    }
    if (not subscription.active) {
      // The event trigger is disabled before the start time and after the end time of the subscription, as per
      // O-RAN.WG3.TS.E2AP, Section 8.2.1.2.
      continue;
    }
    for (const auto& action : subscription.action_list) {
      if (action.event_driven) {
        // The report service of the action sends its indications itself.
        continue;
      }
      e2_indication_message e2_ind = {};
      //      e2_ind.indication->ric_ind_msg.crit                = asn1::crit_opts::reject;
      e2_ind.request_id                                  = subscription.request_id;
      e2_ind.indication->ran_function_id                 = subscription.ran_function_id;
      e2_ind.indication->ric_action_id                   = action.ric_action_id;
      e2_ind.indication->ric_call_process_id_present     = false;
      e2_ind.indication->ric_ind_sn_present              = false;
      e2_ind.indication->ric_request_id.ric_instance_id  = subscription.request_id.ric_instance_id;
      e2_ind.indication->ric_request_id.ric_requestor_id = subscription.request_id.ric_requestor_id;

      byte_buffer ind_msg_bytes;
      byte_buffer ind_hdr_bytes;
      switch (action.ric_action_type) {
        case ric_action_type_e::ric_action_type_opts::report:
          e2_ind.indication->ric_ind_type.value = ric_ind_type_e::ric_ind_type_opts::report;
          // Trigger measurement collection.
          action.report_service->collect_measurements();
          if (action.report_service->is_ind_msg_ready()) {
            // Get RIC indication msg content.
            ind_msg_bytes = action.report_service->get_indication_message();
            ind_hdr_bytes = action.report_service->get_indication_header();
          } else {
            continue;
          }
          break;
        case ric_action_type_e::ric_action_type_opts::insert:
          e2_ind.indication->ric_ind_type.value = ric_ind_type_e::ric_ind_type_opts::insert;
          break;
        default:
          logger.error("Unknown action type");
          break;
      }

      if (action.bulk_minimum_bytes.has_value()) {
        // The periodic reports of a service model travel in band; the header says so to a RIC that asked for
        // delivery by reference.
        std::vector<uint8_t> header(ind_hdr_bytes.begin(), ind_hdr_bytes.end());
        auto wrapped = byte_buffer::create(e2_bulk_link::wrap_in_band(header, e2_bulk_in_band_reason::not_served));
        if (not wrapped.has_value() or wrapped.value().empty()) {
          logger.error("Unable to wrap the indication header, dropping indication");
          continue;
        }
        ind_hdr_bytes = std::move(wrapped.value());
      }

      // Put RIC indication content into message.
      if (!e2_ind.indication->ric_ind_msg.resize(ind_msg_bytes.length())) {
        logger.error("Unable to resize byte_buffer, dropping indication");
        continue;
      }
      std::copy(ind_msg_bytes.begin(), ind_msg_bytes.end(), e2_ind.indication->ric_ind_msg.begin());
      if (!e2_ind.indication->ric_ind_hdr.resize(ind_hdr_bytes.length())) {
        logger.error("Unable to resize byte_buffer, dropping indication");
        continue;
      }
      std::copy(ind_hdr_bytes.begin(), ind_hdr_bytes.end(), e2_ind.indication->ric_ind_hdr.begin());
      logger.info("Sending E2 indication");
      send_e2_indication(e2_ind);
    }
  }
  CORO_RETURN();
}

void e2ap_indication_procedure::send_e2_indication(e2_indication_message& e2_ind)
{
  e2_message e2_msg;
  e2_msg.pdu.set_init_msg();
  e2_msg.pdu.init_msg().load_info_obj(ASN1_E2AP_ID_RIC_IND);
  e2_msg.pdu.init_msg().value.ric_ind() = e2_ind.indication;
  e2_msg.pdu.init_msg().crit            = asn1::crit_opts::ignore;
  // The transport counts the indication as sent once it is sent, or as dropped.
  e2_msg.delivery =
      e2_indication_delivery{std::chrono::steady_clock::now(),
                             std::chrono::duration_cast<std::chrono::microseconds>(subscription.report_period),
                             subscription.counter};
  notifier.on_new_message(e2_msg);
}
