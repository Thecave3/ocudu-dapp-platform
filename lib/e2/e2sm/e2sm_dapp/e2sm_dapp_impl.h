// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "e2sm_dapp_asn1_packer.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include "ocudu/support/executors/task_executor.h"
#include <atomic>
#include <memory>
#include <vector>

namespace ocudu {

/// Counters of the E2SM-DAPP service model.
struct e2sm_dapp_metrics {
  /// dApp reports that reached at least one subscribed xApp.
  uint64_t reports_relayed = 0;
  /// dApp reports dropped: payload outside 1..32768 octets, encoding failure or a full E2 executor.
  uint64_t reports_dropped = 0;
  /// Indications of the dApp E3 subscription map sent.
  uint64_t subscription_maps_sent = 0;
};

/// E2SM-DAPP service model: relays dApp reports to xApps and announces the dApp E3 subscription map.
class e2sm_dapp_impl final : public e2sm_interface, public e2sm_dapp_e3_observer
{
public:
  e2sm_dapp_impl(ocudulog::basic_logger&              logger_,
                 e2sm_dapp_asn1_packer&               packer_,
                 std::shared_ptr<e2sm_dapp_e3_bridge> bridge_,
                 task_executor&                       e2_exec_,
                 const e2sm_dapp_node_id&             node_id_);
  ~e2sm_dapp_impl() override;

  // e2sm_interface.
  using e2sm_interface::action_supported;
  using e2sm_interface::get_e2sm_report_service;
  e2sm_handler& get_e2sm_packer() override;
  bool          action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action) override;
  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const byte_buffer& action_definition) override;
  bool                  add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service) override;
  e2sm_control_service* get_e2sm_control_service(const e2sm_ric_control_request& req) override;
  void                  set_ran_function_update_notifier(e2sm_ran_function_update_notifier* notifier) override;

  // e2sm_dapp_e3_observer.
  void on_dapp_report(const e2sm_dapp_e3_report& report) override;
  void on_dapp_set_changed() override;

  /// Adds the sender of a subscribed report action. It is called from the E2 executor.
  void add_subscriber(e2sm_dapp_report_style style, e2sm_indication_sender& sender);

  /// Removes the sender of a report action. It is called from the E2 executor.
  void remove_subscriber(e2sm_indication_sender& sender);

  /// Returns the counters of the service model. It is called from the E2 executor.
  e2sm_dapp_metrics get_metrics() const;

private:
  /// State that the tasks dispatched to the E2 executor share with the service model, and that outlives it.
  struct shared_state;

  void
  handle_report(const byte_buffer& ind_hdr, const byte_buffer& ind_msg, std::chrono::steady_clock::time_point produced);
  void handle_dapp_set_change();

  ocudulog::basic_logger&               logger;
  e2sm_dapp_asn1_packer&                packer;
  std::shared_ptr<e2sm_dapp_e3_bridge>  bridge;
  task_executor&                        e2_exec;
  const e2sm_dapp_node_id               node_id;
  std::unique_ptr<e2sm_control_service> control_service;
  e2sm_ran_function_update_notifier*    update_notifier = nullptr;

  /// Senders of the actions subscribed to each report style.
  std::vector<e2sm_indication_sender*> data_report_subscribers;
  std::vector<e2sm_indication_sender*> subscription_map_subscribers;
  /// Number of subscribers of the dApp reports, which the thread of a report reads.
  std::atomic<uint32_t> nof_data_report_subscribers{0};
  /// Reports dropped before they reached the E2 executor.
  std::atomic<uint64_t> nof_early_drops{0};
  /// dApp E3 subscription map of the last announcement.
  std::vector<e2sm_dapp_e3_subscription> announced_map;

  e2sm_dapp_metrics             metrics;
  std::shared_ptr<shared_state> shared;
};

} // namespace ocudu
