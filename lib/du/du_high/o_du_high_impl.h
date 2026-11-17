// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "o_du_high_metrics_notifier_proxy.h"
#include "ocudu/du/du_high/du_high.h"
#include "ocudu/du/du_high/du_manager/du_f1_setup_notifier.h"
#include "ocudu/du/du_high/o_du_high.h"
#include "ocudu/du/du_high/o_du_high_config.h"
#include "ocudu/du/du_operation_controller.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm_ccc.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/fapi_adaptor/mac/mac_fapi_fastpath_adaptor.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"

namespace ocudu {

class mac_result_notifier;

namespace odu {

/// O-RAN DU high implementation dependencies.
struct o_du_high_impl_dependencies {
  ocudulog::basic_logger*                                  logger;
  std::unique_ptr<fapi_adaptor::mac_fapi_fastpath_adaptor> fapi_fastpath_adaptor;
  du_metrics_notifier*                                     metrics_notifier;
};

/// O-RAN DU high implementation.
class o_du_high_impl : public o_du_high, public du_operation_controller
{
public:
  o_du_high_impl(unsigned nof_cells_, o_du_high_impl_dependencies&& du_dependencies);
  ~o_du_high_impl() override;

  // See interface for documentation.
  du_operation_controller& get_operation_controller() override { return *this; }

  // See interface for documentation.
  void start() override;

  // See interface for documentation.
  void stop() override;

  // See interface for documentation.
  fapi_adaptor::mac_fapi_fastpath_adaptor& get_mac_fapi_fastpath_adaptor() override;

  // See interface for documentation.
  du_high& get_du_high() override;

  // See interface for documentation.
  void set_o_du_high_metrics_notifier(o_du_high_metrics_notifier& notifier) override;

  /// Sets the DU high to the given one.
  void set_du_high(std::unique_ptr<du_high> updated_du_high);

  /// Sets E2 components and takes ownership of both; keeps the E2 agent alive longer because the adapter depends on it.
  void set_e2_components(std::unique_ptr<e2_agent> agent, std::unique_ptr<du_f1_setup_complete_notifier> adapter);

  /// \brief Connects the Lower Layers Control core to the UE identifiers of this DU.
  ///
  /// The core is disconnected from the resolver before the DU high goes.
  void set_llc_service(std::shared_ptr<llc::llc_service> service, std::unique_ptr<llc::ue_id_resolver> resolver);

  /// \brief Binds the slice policy core to the stored configuration of the DU manager of this DU.
  ///
  /// The DU high is set before. The core is unbound before the DU high goes.
  void set_slice_policy(std::shared_ptr<ran_functions::slice_policy_service> service);

  /// \brief Connects the KPM core that the node shares to the UE identifiers of this DU.
  ///
  /// The DU high is set before. The core is disconnected before the DU high goes.
  void set_kpm_core(std::shared_ptr<du_kpm_function_core> core);

  /// Sets the E2SM-CCC configuration provider and takes ownership of it; keeps it alive longer than the DU high, which
  /// notifies it until it stops.
  void set_e2sm_ccc_cfg_provider(std::unique_ptr<e2sm_ccc_du_cfg_provider> provider);

  /// Returns the MAC result notifier of this O-RAN DU high.
  mac_result_notifier& get_mac_result_notifier() { return *du_high_result_notifier; }

  /// Returns the DU metrics notifier of this O-DU high implementation.
  du_metrics_notifier& get_du_metrics_notifier() { return metrics_notifier_poxy; }

private:
  const unsigned                                           nof_cells;
  ocudulog::basic_logger&                                  logger;
  o_du_high_metrics_notifier_proxy                         metrics_notifier_poxy;
  std::unique_ptr<fapi_adaptor::mac_fapi_fastpath_adaptor> fapi_fastpath_adaptor;
  std::unique_ptr<mac_result_notifier>                     du_high_result_notifier;
  std::unique_ptr<e2sm_ccc_du_cfg_provider>                ccc_cfg_provider;
  std::unique_ptr<du_high>                                 du_hi;
  std::unique_ptr<e2_agent>                                e2agent;
  std::unique_ptr<du_f1_setup_complete_notifier>           f1_setup_e2_adapter;
  std::shared_ptr<llc::llc_service>                        llc_service;
  std::unique_ptr<llc::ue_id_resolver>                     llc_ue_id_resolver;
  std::shared_ptr<ran_functions::slice_policy_service>     slice_policy;
  std::unique_ptr<ran_functions::slice_policy_store>       slice_policy_store;
  std::shared_ptr<du_kpm_function_core>                    kpm_core;
};

} // namespace odu
} // namespace ocudu
