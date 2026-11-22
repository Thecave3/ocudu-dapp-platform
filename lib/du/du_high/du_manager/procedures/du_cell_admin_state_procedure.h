// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "procedure_logger.h"
#include "ocudu/du/du_high/du_manager/du_configurator.h"
#include "ocudu/f1ap/du/f1ap_du_connection_manager.h"
#include "ocudu/support/async/async_task.h"
#include <chrono>

namespace ocudu {
namespace odu {

class du_cell_manager;
class du_ue_manager;
struct du_manager_params;
class du_manager_metrics_aggregator_impl;

/// \brief Procedure that gives a DU cell the administrative state that a request from outside the DU asks for.
///
/// - LOCKED: the cell is barred, its UEs are released (F1AP UE Context Release Request, removed after a timeout), and
///   the cell is stopped, as when the gNB-CU deactivates it.
/// - SHUTTING DOWN: the cell is barred and admits no new UE, and keeps serving its UEs. The DU manager locks it once
/// its
///   last UE is gone. Shutting down a locked cell is refused.
/// - UNLOCKED: a stopped cell is started; a cell that is shutting down is unbarred and admits UEs again.
///
/// A change of the service state of the cell is stated to the gNB-CU in a gNB-DU Configuration Update (Cells Status
/// List, TS 38.473, Section 9.3.1.68). The MAC stops and starts the cell at a slot boundary. A gNB-CU that does not
/// acknowledge the update fails the request; the cell keeps the state that it took.
class du_cell_admin_state_procedure
{
public:
  du_cell_admin_state_procedure(const du_cell_admin_state_request&  request_,
                                du_cell_manager&                    cell_mng_,
                                du_ue_manager&                      ue_mng_,
                                const du_manager_params&            du_params_,
                                du_manager_metrics_aggregator_impl& metrics_);

  void operator()(coro_context<async_task<du_cell_admin_state_response>>& ctx);

  /// Name of the procedure in the logs.
  static const char* name() { return "DU Cell Administrative State"; }

private:
  /// Sends the service state of the cell to the gNB-CU, if the F1 interface is set up.
  async_task<gnbdu_config_update_response> notify_cu(bool in_service, bool switching_off);

  /// Fills the response from the state of the cell.
  du_cell_admin_state_response make_response(du_cell_admin_state_response::result_t result) const;

  const du_cell_admin_state_request   request;
  du_cell_manager&                    cell_mng;
  du_ue_manager&                      ue_mng;
  const du_manager_params&            du_params;
  du_manager_metrics_aggregator_impl& metrics;
  du_procedure_logger                 proc_logger;

  du_cell_index_t                       cell_index = INVALID_DU_CELL_INDEX;
  bool                                  started    = false;
  gnbdu_config_update_response          f1_resp{true};
  std::chrono::steady_clock::time_point start_time;
};

} // namespace odu
} // namespace ocudu
