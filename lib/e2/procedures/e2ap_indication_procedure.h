// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../common/e2ap_asn1_utils.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/asn1/e2sm/e2sm_kpm_ies.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2_event_manager.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/subscription/e2_subscription.h"

namespace ocudu {

/// Sends the RIC Indications of one report action of a subscription when its service model has one to report.
class e2ap_indication_sender final : public e2sm_indication_sender
{
public:
  e2ap_indication_sender(e2_message_notifier&                notif_,
                         const e2_subscription_info_t&       subscription_info_,
                         const ric_action_t&                 action_,
                         ocudulog::basic_logger&             logger_,
                         e2_subscription_end_notifier*       end_notifier_ = nullptr,
                         std::unique_ptr<e2sm_bulk_delivery> bulk_         = nullptr);

  // See interface for documentation.
  void                send_report(const byte_buffer& ind_hdr, const byte_buffer& ind_msg) override;
  void                send_report_made_at(const byte_buffer&                    ind_hdr,
                                          const byte_buffer&                    ind_msg,
                                          std::chrono::steady_clock::time_point produced) override;
  void                send_bulk_report_made_at(const byte_buffer&                    ind_hdr,
                                               const byte_buffer&                    ind_msg,
                                               std::chrono::steady_clock::time_point produced) override;
  void                count_dropped() noexcept override;
  void                end_reports(const asn1::e2ap::cause_c& cause) noexcept override;
  e2sm_bulk_delivery* bulk_delivery() noexcept override { return bulk.get(); }

private:
  e2_message_notifier&         notifier;
  asn1::e2ap::ric_request_id_s request_id;
  uint16_t                     ran_function_id;
  uint16_t                     ric_action_id;
  ocudulog::basic_logger&      logger;
  /// Counters of the subscription, shared by its actions.
  std::shared_ptr<ran_functions::subscription_counter> counter;
  /// Receiver of the end of the action, if any.
  e2_subscription_end_notifier* end_notifier;
  /// When the last report of the action was made, to measure the interval between reports.
  std::optional<std::chrono::steady_clock::time_point> last_produced;
  /// Smoothed interval between two reports of the action. Zero until two reports were made.
  std::chrono::microseconds period{0};
  /// Delivery by reference of the action, or nullptr when the RIC did not ask for it.
  std::unique_ptr<e2sm_bulk_delivery> bulk;
};

/// E2 INDICATION procedure will be used to send the measurement data to the RIC in response to the E2 SUBSCRIPTION
/// REQUEST, it will execute periodically until the E2 SUBSCRIPTION DELETE REQUEST is received.
class e2ap_indication_procedure
{
public:
  e2ap_indication_procedure(e2_message_notifier&    notif_,
                            e2_event_manager&       ev_mng_,
                            e2_subscription_info_t& subscription_info_,
                            ocudulog::basic_logger& logger_);

  void operator()(coro_context<eager_async_task<void>>& ctx);

  static const char* name() { return "E2AP Indication Procedure"; }

private:
  /// Send E2 INDICATION message to the RIC.
  void send_e2_indication(e2_indication_message& e2_ind);

  e2_message_notifier&               notifier;
  e2_event_manager&                  ev_mng;
  e2_subscription_info_t&            subscription;
  ocudulog::basic_logger&            logger;
  std::vector<e2_indication_message> e2_ind_vec;
  asn1::e2sm::e2sm_kpm_ind_hdr_s     ric_ind_header;
  asn1::e2sm::e2sm_kpm_ind_msg_s     ric_ind_message;

  protocol_transaction_outcome_observer<asn1::e2ap::ric_sub_delete_request_s> transaction_sink;

  std::chrono::seconds time_to_wait{1};
  bool                 running = true;
};

} // namespace ocudu
