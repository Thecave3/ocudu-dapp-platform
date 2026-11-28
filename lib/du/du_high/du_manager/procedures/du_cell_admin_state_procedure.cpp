// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "du_cell_admin_state_procedure.h"
#include "../du_cell_manager.h"
#include "../du_ue/du_ue_manager.h"
#include "../metrics/du_metrics_aggregator_impl.h"
#include "du_cell_stop_procedure.h"
#include "ocudu/support/async/async_no_op_task.h"

using namespace ocudu;
using namespace odu;

using result_t = du_cell_admin_state_response::result_t;

du_cell_admin_state_procedure::du_cell_admin_state_procedure(const du_cell_admin_state_request&  request_,
                                                             du_cell_manager&                    cell_mng_,
                                                             du_ue_manager&                      ue_mng_,
                                                             const du_manager_params&            du_params_,
                                                             du_manager_metrics_aggregator_impl& metrics_) :
  request(request_),
  cell_mng(cell_mng_),
  ue_mng(ue_mng_),
  du_params(du_params_),
  metrics(metrics_),
  proc_logger(ocudulog::fetch_basic_logger("DU-MNG"), name())
{
}

void du_cell_admin_state_procedure::operator()(coro_context<async_task<du_cell_admin_state_response>>& ctx)
{
  CORO_BEGIN(ctx);

  proc_logger.log_proc_started();
  start_time = std::chrono::steady_clock::now();

  cell_index = cell_mng.get_cell_index(request.nr_cgi);
  if (cell_index == INVALID_DU_CELL_INDEX) {
    proc_logger.log_proc_failure(
        "no cell with NR-CGI plmn={} nci={:#x}", request.nr_cgi.plmn_id.to_string(), request.nr_cgi.nci.value());
    CORO_EARLY_RETURN(make_response(result_t::no_such_cell));
  }

  if (request.state == du_cell_admin_state::unlocked) {
    if (cell_mng.get_cell_state(cell_index) == du_cell_context::state_t::deactivating) {
      // A cell that is shutting down still runs: it admits UEs again once it is no longer barred.
      cell_mng.set_admin_state(cell_index, du_cell_admin_state::unlocked);
      CORO_AWAIT(cell_mng.set_cell_barred(cell_index, cell_mng.get_cell_cfg(cell_index).cell_barred));
      cell_mng.resume_accepting_ues(cell_index);
      CORO_AWAIT_VALUE(f1_resp, notify_cu(true, false));
    } else if (cell_mng.get_cell_state(cell_index) == du_cell_context::state_t::inactive) {
      // The state is unlocked before the cell starts, so that no parameter report states an active cell that is
      // locked.
      cell_mng.set_admin_state(cell_index, du_cell_admin_state::unlocked);
      CORO_AWAIT_VALUE(started, cell_mng.start(cell_index));
      if (not started) {
        cell_mng.set_admin_state(cell_index, du_cell_admin_state::locked);
        proc_logger.log_proc_failure("cell={} did not start", fmt::underlying(cell_index));
        CORO_EARLY_RETURN(make_response(result_t::failed));
      }
      metrics.handle_cell_start(cell_index);
      CORO_AWAIT_VALUE(f1_resp, notify_cu(true, false));
    } else {
      cell_mng.set_admin_state(cell_index, du_cell_admin_state::unlocked);
    }
  } else if (request.state == du_cell_admin_state::shutting_down) {
    // As per ITU-T X.731, only an unlocked resource is shut down.
    if (cell_mng.get_cell_state(cell_index) == du_cell_context::state_t::inactive) {
      proc_logger.log_proc_failure("cell={} is locked and cannot shut down", fmt::underlying(cell_index));
      CORO_EARLY_RETURN(make_response(result_t::incompatible_state));
    }
    cell_mng.set_admin_state(cell_index, du_cell_admin_state::shutting_down);
    if (cell_mng.get_cell_state(cell_index) == du_cell_context::state_t::active) {
      // Idle UEs reselect away from a barred cell, and the cell admits no new UE.
      CORO_AWAIT(cell_mng.set_cell_barred(cell_index, true));
      cell_mng.stop_accepting_ues(cell_index);
      CORO_AWAIT_VALUE(f1_resp, notify_cu(true, true));
    }
  } else {
    cell_mng.set_admin_state(cell_index, du_cell_admin_state::locked);
    if (cell_mng.get_cell_state(cell_index) != du_cell_context::state_t::inactive) {
      // The cell stop procedure drains a running cell only, so a cell that is shutting down runs again for the drain.
      cell_mng.resume_accepting_ues(cell_index);
      CORO_AWAIT(
          launch_async<du_cell_stop_procedure>(ue_mng,
                                               cell_mng,
                                               du_params,
                                               cell_index,
                                               du_cell_stop_procedure::ue_removal_mode::trigger_f1_ue_release_request));
      metrics.handle_cell_stop(cell_index);
      CORO_AWAIT_VALUE(f1_resp, notify_cu(false, false));
    }
  }

  if (not f1_resp.result) {
    // The DU does not undo the change: the UEs of a locked cell are gone. The response states the state of the cell
    // as it is.
    proc_logger.log_proc_failure("cell={} took the state, the CU-CP did not acknowledge its service state",
                                 fmt::underlying(cell_index));
    CORO_EARLY_RETURN(make_response(result_t::not_confirmed_by_cu));
  }

  proc_logger.log_proc_completed();
  CORO_RETURN(make_response(result_t::applied));
}

async_task<gnbdu_config_update_response> du_cell_admin_state_procedure::notify_cu(bool in_service, bool switching_off)
{
  if (not du_params.f1ap.conn_mng.is_f1_setup()) {
    return launch_no_op_task(gnbdu_config_update_response{true});
  }
  gnbdu_config_update_request req;
  req.cells_status.push_back(f1ap_cell_status{request.nr_cgi, in_service, switching_off});
  return du_params.f1ap.conn_mng.handle_du_config_update(req);
}

du_cell_admin_state_response du_cell_admin_state_procedure::make_response(result_t result) const
{
  du_cell_admin_state_response resp;
  resp.result   = result;
  resp.duration = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start_time);
  if (cell_index == INVALID_DU_CELL_INDEX) {
    return resp;
  }
  const du_cell_context::state_t state = cell_mng.get_cell_state(cell_index);
  resp.active                          = state != du_cell_context::state_t::inactive;
  resp.state                           = cell_mng.get_admin_state(cell_index)
                   .value_or(resp.active ? du_cell_admin_state::unlocked : du_cell_admin_state::locked);
  return resp;
}
