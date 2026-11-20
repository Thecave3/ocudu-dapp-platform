// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/cu_cp/cu_cp_intra_cu_ho_types.h"
#include "ocudu/f1ap/f1ap_ue_id_types.h"
#include "ocudu/ngap/ngap_types.h"
#include "ocudu/ran/cu_cp_ue_context_release.h"
#include "ocudu/ran/guami.h"
#include "ocudu/support/async/async_task.h"
#include <map>

namespace ocudu {

/// CU handover control configuration.
struct cu_handover_control_config {
  nr_cell_global_id_t                                    target_cell_id;
  std::map<pdu_session_id_t, std::vector<qos_flow_id_t>> pdu_sessions_for_ho;
  std::map<drb_id_t, std::vector<qos_flow_id_t>>         drbs_for_ho;
  std::vector<nr_cell_global_id_t>                       secondary_cells_to_be_added;
};

/// Interface for the CU configurator.
class cu_configurator
{
public:
  virtual ~cu_configurator() = default;

  /// Get UE index for a given GNB-CU-UE-F1AP-ID.
  virtual cu_cp_ue_index_t get_ue_index(const ocucp::amf_ue_id_t&  amf_ue_id,
                                        const guami_t&             guami,
                                        const gnb_cu_ue_f1ap_id_t& gnb_cu_ue_f1ap_id) const = 0;

  /// Get index of the DU that serves the given UE.
  virtual cu_cp_du_index_t get_du_index(const cu_cp_ue_index_t& ue_index) const = 0;

  /// Get DU index for a given NR Cell Global ID.
  virtual cu_cp_du_index_t get_du_index(const nr_cell_global_id_t& nr_cgi) const = 0;

  /// Get PCI for a given NR Cell Global ID.
  virtual pci_t get_pci(const nr_cell_global_id_t& nr_cgi) const = 0;

  /// Trigger UE Handover.
  virtual async_task<ocucp::cu_cp_intra_cu_handover_response>
  trigger_handover(const cu_cp_du_index_t&                       source_du_index,
                   const ocucp::cu_cp_intra_cu_handover_request& handover_req) = 0;

  /// \brief Starts the handover of a UE to a cell of another gNB, through Xn (with an Xn-C peer of the gNB of the cell)
  /// or NG (TS 38.300, Section 9.2.3).
  ///
  /// The cell has to be a neighbour cell that the CU-CP knows from its configuration, with its TAC and the length of
  /// the gNB ID of its NR cell identity.
  /// \return True if the handover started, false if the UE or the cell is unknown or the UE cannot be handed over.
  virtual bool trigger_inter_cu_handover(cu_cp_ue_index_t ue_index, const nr_cell_global_id_t& target_cgi)
  {
    return false;
  }

  /// \brief Starts the release of a UE to RRC_IDLE (TS 38.331, Section 5.3.8): the CU-CP asks the AMF to release the
  /// UE context, and sends the RRC Release on the UE Context Release Command of the AMF.
  /// \param redirect NR carrier that the RRC Release redirects the UE to, if any.
  /// \return True if the release started, false if the UE is unknown or cannot be released now.
  virtual bool trigger_ue_release(cu_cp_ue_index_t                                     ue_index,
                                  std::optional<ocucp::cu_cp_release_redirect_nr_info> redirect)
  {
    return false;
  }
};

} // namespace ocudu
