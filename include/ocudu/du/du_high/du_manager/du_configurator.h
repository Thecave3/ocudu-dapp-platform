// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/du/du_high/du_manager/du_cell_admin_state.h"
#include "ocudu/f1ap/f1ap_ue_id_types.h"
#include "ocudu/ran/drx_config.h"
#include "ocudu/ran/nr_cgi.h"
#include "ocudu/ran/ntn.h"
#include "ocudu/ran/pdsch/pdsch_mcs.h"
#include "ocudu/ran/rrm.h"
#include "ocudu/ran/sib/system_info_config.h"
#include "ocudu/ran/slot_point.h"
#include "ocudu/ran/sr_configuration.h"
#include "ocudu/support/async/async_no_op_task.h"
#include "ocudu/support/async/async_task.h"
#include "ocudu/support/async/coroutine.h"
#include <chrono>

namespace ocudu {

class task_executor;

namespace odu {

/// UE-level parameters of a cell MAC scheduler that need to be configured during the DU cell operation.
struct du_mac_sched_control_config {
  /// DU-UE-F1AP-ID of the UE being reconfigured.
  gnb_du_ue_f1ap_id_t ue_id;
  /// Sets the number of HARQ processes to be used.
  std::optional<unsigned> num_harq_processes;
  /// Sets the number of HARQ retransmissions to be used.
  std::optional<unsigned> num_harq_retransmissions;
  /// Set the radio resource management policy list.
  std::vector<rrm_policy_ratio_group> rrm_policy_ratio_list;
};

/// Result of a UE-level cell MAC scheduler parameter configuration procedure.
struct du_mac_sched_control_config_response {
  bool harq_processes_result;
  bool min_prb_alloc_result;
  bool max_prb_alloc_result;
};

/// \brief Change of the RRC configuration of a UE that a RIC requests from the DU.
///
/// The DU applies it through the gNB-DU initiated UE Context Modification of TS 38.473, Section 8.3.5: the gNB-CU
/// sends the changed CellGroupConfig to the UE, and the scheduler takes the change once the UE applies it. A field that
/// is absent is left unchanged.
struct du_ue_rrc_config_change_request {
  /// DU-UE-F1AP-ID of the UE.
  gnb_du_ue_f1ap_id_t ue_id = gnb_du_ue_f1ap_id_t::invalid;
  /// DRX of the UE (TS 38.331, DRX-Config). An empty inner value releases DRX.
  std::optional<std::optional<drx_config>> drx;
  /// SR period of the UE (TS 38.331, SchedulingRequestResourceConfig). It is a multiple of the SR period of the cell.
  std::optional<sr_periodicity> sr_period;
  /// True to configure a configured grant for the UE from the pool of the cell, false to release it (TS 38.331,
  /// ConfiguredGrantConfig).
  std::optional<bool> configured_grant;
  /// PDSCH MCS table of the UE, which sets the CQI table of its CSI reports (TS 38.214, Table 5.2.2.1-[1-4]).
  std::optional<pdsch_mcs_table> mcs_table;
};

/// Outcome of a change of the RRC configuration of a UE.
struct du_ue_rrc_config_change_response {
  enum class result_type {
    /// The UE applies the change and the scheduler took it.
    applied,
    /// The DU has no UE with the given DU-UE-F1AP-ID.
    ue_not_found,
    /// The DU, the cell or the UE does not support the change, or the change leaves the configuration unchanged.
    not_supported,
    /// The cell has no resources left for the change.
    resources_unavailable,
    /// Another change of the RRC configuration of the UE is running.
    busy,
    /// The gNB-CU refused the change, or the UE went away during the change.
    cu_refused,
    /// The gNB-CU did not answer in time.
    cu_timeout
  };
  result_type result = result_type::not_supported;
  /// Reason of a failure, for logging.
  std::string detail;
};

/// Parameters of a cell that need to be configured during the DU cell operation.
struct du_cell_param_config_request {
  du_cell_param_config_request() = default;
  du_cell_param_config_request(const std::optional<nr_cell_global_id_t>& nr_cgi_,
                               std::optional<int>                        ssb_pwr_mod_,
                               std::vector<rrm_policy_ratio_group>       rrm_policy_ratio_list_ = {}) :
    nr_cgi(nr_cgi_), ssb_pwr_mod(ssb_pwr_mod_), rrm_policy_ratio_list(std::move(rrm_policy_ratio_list_))
  {
  }

  /// \brief NR Cell Global ID of the cell being configured. If not specified, the configuration is applied to all
  /// configured cells.
  std::optional<nr_cell_global_id_t> nr_cgi;
  /// SSB power modification to be applied to the cell. If absent, no modification is applied.
  std::optional<int> ssb_pwr_mod;
  /// Radio resource management policy list to be applied to the cell, If empty, no modification is applied.
  std::vector<rrm_policy_ratio_group> rrm_policy_ratio_list;
  /// SIB update. When present, triggers SIB1 systemInfoValueTag increment.
  std::optional<sib_info> new_sys_info;
  /// Slot at which the scheduler applies \c rrm_policy_ratio_list. When absent, it applies it at the next slot.
  std::optional<slice_reconfig_slot_control> rrm_policy_slot_control;
};

/// Parameters of the DU that need to be configured during operation.
struct du_param_config_request {
  /// Cells for which parameters need to be altered.
  std::vector<du_cell_param_config_request> cells;
};

/// Result of a DU dynamic parameter configuration procedure.
struct du_param_config_response {
  bool success;
};

/// Request to change the administrative state of a DU cell, from outside the DU.
struct du_cell_admin_state_request {
  /// NR Cell Global ID of the cell.
  nr_cell_global_id_t nr_cgi;
  /// Administrative state that the cell takes.
  du_cell_admin_state state = du_cell_admin_state::unlocked;
};

/// Outcome of a request to change the administrative state of a DU cell.
struct du_cell_admin_state_response {
  enum class result_t {
    /// The cell took the requested state.
    applied,
    /// The DU has no cell of the requested global identity.
    no_such_cell,
    /// The state cannot be taken from the current one (shutting down a locked cell).
    incompatible_state,
    /// The cell failed to start or the DU is not running.
    failed,
    /// The DU does not change the administrative state of its cells.
    not_supported,
    /// The cell took the requested state, and the gNB-CU did not acknowledge the gNB-DU Configuration Update that
    /// states the new service state of the cell.
    not_confirmed_by_cu
  };
  result_t result = result_t::not_supported;
  /// Administrative state of the cell after the request.
  du_cell_admin_state state = du_cell_admin_state::unlocked;
  /// Whether the cell serves UEs after the request (operational state enabled).
  bool active = false;
  /// Time the DU manager took, from the request to the cell state of the outcome.
  std::chrono::microseconds duration{0};
};

/// NTN assistance information update. Only SIB19 fields that do not trigger SIB1 valuetag change notifications.
struct ntn_assistance_info_update {
  /// Moving reference location for NTN Earth-moving cell.
  std::optional<geodetic_coordinates_t> moving_reference_location;
  /// Ephemeris info.
  ntn_ephemeris_info_t ephemeris_info;
  /// Timing advance info (ta-Common, ta-CommonDrift, ta-CommonDriftVariant).
  std::optional<ta_info_t> ta_info;
  /// Epoch time for NTN assistance info.
  std::optional<epoch_time_t> epoch_time;
  /// Validity duration for UL sync assistance info in seconds.
  std::optional<unsigned> ntn_ul_sync_validity_dur;
  /// \brief Uplink timing advance T_TA of a UE at the cell reference location (TS 38.211, Section 4.3.1).
  ///
  /// Unlike the other fields here this one is not broadcast; it is a gNB-internal estimate consumed by the scheduler
  /// and by the measurement gap selection. See \c ntn_cell_params::ref_location_ul_ta.
  std::optional<std::chrono::microseconds> ref_location_ul_ta;
};

/// NTN parameters to be updated in a single cell.
struct du_cell_ntn_param_update_request {
  using time_point = std::chrono::system_clock::time_point;
  /// NR Cell Global ID of the cell being configured.
  nr_cell_global_id_t nr_cgi;
  /// NTN assistance information update.
  std::optional<ntn_assistance_info_update> ntn_assistance_info;
  /// Slot at which the first SI is transmitted.
  slot_point slot;
  /// SI period in nof slots, required if more than one are SI PDU passed.
  std::optional<unsigned> si_slot_period;
  /// Packed content of SIB messages. Owned by the request so the buffers outlive the deferred MAC update.
  std::vector<byte_buffer> si_messages;
  /// SIB19 update. When present, triggers SIB1 systemInfoValueTag increment.
  std::optional<sib19_info> sib19;
};

/// NTN Parameters to be updated for multiple cells in DU.
struct du_ntn_param_update_request {
  /// Cells for which NTN parameters need to be updated.
  std::vector<du_cell_ntn_param_update_request> cells;
};

struct du_ntn_param_update_response {
  bool success;
};

/// Interface to configure parameters of a DU in operational mode.
/// \note Use this interface to configure parameters that do not require stopping a cell and reconfiguring it.
class du_configurator
{
public:
  virtual ~du_configurator() = default;

  /// \brief Apply new config updates to a given UE present in the DU.
  virtual async_task<du_mac_sched_control_config_response>
  configure_ue_mac_scheduler(const du_mac_sched_control_config& cfg_req) = 0;

  /// \brief Changes the RRC configuration of a UE through the gNB-DU initiated UE Context Modification.
  virtual async_task<du_ue_rrc_config_change_response> configure_ue_rrc(const du_ue_rrc_config_change_request& req)
  {
    return launch_no_op_task(du_ue_rrc_config_change_response{
        du_ue_rrc_config_change_response::result_type::not_supported, "The DU does not change the RRC configuration"});
  }

  /// \brief Apply new config updates requested from outside the DU, in a blocking fashion.
  ///
  /// The caller will block until the procedure is complete.
  /// \param[in] req Configuration Request.
  virtual du_param_config_response handle_sync_operator_config(const du_param_config_request& req) = 0;

  /// Apply new config updates requested from outside the DU, in a non-blocking fashion.
  /// \param[in] req Configuration Request.
  /// \param[in] continuation_exec Task executor to which the configuration procedure will move to after its completion.
  virtual async_task<du_param_config_response> handle_operator_config(const du_param_config_request& req,
                                                                      task_executor& continuation_exec) = 0;

  /// \brief Rewrites the stored RB limits of RRM policy members of a cell, without reaching the scheduler.
  ///
  /// It is for the component that already had the scheduler apply the limits. A member that the cell is not configured
  /// with is ignored. The call does not wait for the DU manager.
  virtual void handle_rrm_policy_commit(du_cell_index_t                                                cell_index,
                                        std::vector<du_cell_slice_reconfig_request::rrm_policy_config> policies)
  {
  }

  /// \brief Returns the stored RB limits of the RRM policy members that a cell is configured with.
  ///
  /// The caller blocks until the DU manager answers.
  virtual std::vector<du_cell_slice_reconfig_request::rrm_policy_config> get_rrm_policies(du_cell_index_t cell_index)
  {
    return {};
  }

  /// \brief Changes the administrative state of a cell (lock, shut down or unlock it), in a non-blocking fashion.
  ///
  /// Locking a cell drains its UEs (F1AP UE Context Release Request, then their removal) and stops it; shutting it
  /// down bars it and admits no new UE, and locks it once its last UE is gone; unlocking starts it. The DU states the
  /// service state of the cell to the gNB-CU in a gNB-DU Configuration Update. The default does not support it.
  /// \param[in] continuation_exec Task executor to which the procedure moves once it is complete.
  virtual async_task<du_cell_admin_state_response> handle_cell_admin_state_request(const du_cell_admin_state_request& req,
                                                                                   task_executor& continuation_exec)
  {
    return launch_async([](coro_context<async_task<du_cell_admin_state_response>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN(du_cell_admin_state_response{});
    });
  }

  /// Update NTN parameters from outside the DU.
  /// \note The request is taken by value so the DU manager can move it into the deferred update task; the request owns
  /// the SI message buffers, which would otherwise dangle once the caller's stack unwinds.
  virtual void handle_ntn_param_update(du_ntn_param_update_request req) = 0;
};

} // namespace odu
} // namespace ocudu
