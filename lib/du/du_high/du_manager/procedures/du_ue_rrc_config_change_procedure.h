// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "../du_cell_manager.h"
#include "../du_ue/du_ue_manager_repository.h"
#include "ocudu/du/du_high/du_manager/du_configurator.h"
#include "ocudu/du/du_high/du_manager/du_manager_params.h"
#include "ocudu/support/async/manual_event.h"
#include <memory>

namespace ocudu {
namespace odu {

/// \brief Change of the RRC configuration of a UE that a RIC requests (E2SM-RC CONTROL style 2, actions 1, 2, 4, 5).
///
/// The DU prepares the new configuration of the UE without applying it, and sends the change of CellGroupConfig to the
/// gNB-CU in the gNB-DU initiated UE Context Modification of TS 38.473, Section 8.3.5. The gNB-CU conveys it to the
/// UE in an RRC Reconfiguration and confirms once the UE completed it. Only then does the DU apply the configuration:
/// the scheduler takes it at the first slot that it processes after the confirmation, so that it never schedules the
/// UE with a configuration that the UE does not have yet. A refusal or the absence of an answer leaves the UE as it
/// was. The procedure does not hold the task loop of the UE while it waits for the gNB-CU, so that a UE Context
/// Modification that the gNB-CU starts meanwhile is served.
class du_ue_rrc_config_change_procedure
{
public:
  du_ue_rrc_config_change_procedure(const du_ue_rrc_config_change_request& request_,
                                    du_ue_manager_repository&              ue_mng_,
                                    const du_cell_manager&                 cell_mng_,
                                    const du_manager_params&               du_params_);

  void operator()(coro_context<async_task<du_ue_rrc_config_change_response>>& ctx);

  static const char* name() { return "UE RRC configuration change"; }

private:
  /// Prepares the configuration and the CellGroupConfig change. Returns false and fills the response on failure.
  bool prepare();

  /// Returns the UE of the procedure, or nullptr if it was removed.
  du_ue* find_ue() const;

  /// Applies the prepared configuration in the task loop of the UE. The event tells whether the scheduler took it.
  std::shared_ptr<manual_event<bool>> dispatch_apply();

  du_ue_rrc_config_change_response make_response(du_ue_rrc_config_change_response::result_type result,
                                                 std::string                                   detail);

  const du_ue_rrc_config_change_request request;
  du_ue_manager_repository&             ue_mng;
  const du_cell_manager&                cell_mng;
  const du_manager_params&              du_params;
  ocudulog::basic_logger&               logger;

  du_ue_index_t       ue_index   = INVALID_DU_UE_INDEX;
  rnti_t              ue_rnti    = rnti_t::INVALID_RNTI;
  gnb_du_ue_f1ap_id_t f1ap_ue_id = gnb_du_ue_f1ap_id_t::invalid;
  /// True if the prepared configuration does not change the CellGroupConfig of the UE.
  bool unchanged = false;

  f1ap_ue_context_modification_required f1ap_request;
  f1ap_ue_context_modification_confirm  f1ap_outcome;
  std::shared_ptr<manual_event<bool>>   apply_event;
  bool                                  applied = false;

  du_ue_rrc_config_change_response response;
};

} // namespace odu
} // namespace ocudu
