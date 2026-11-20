// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/cu_cp/cu_configurator.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include <map>

namespace ocudu {

class e2sm_rc_control_action_cu_executor_base : public e2sm_control_action_executor
{
public:
  e2sm_rc_control_action_cu_executor_base() = delete;
  e2sm_rc_control_action_cu_executor_base(cu_configurator& cu_configurator_, uint32_t action_id_);
  virtual ~e2sm_rc_control_action_cu_executor_base() = default;

  asn1::e2sm::ran_function_definition_ctrl_action_item_s get_control_action_definition() override;

  /// e2sm_control_request_executor functions.
  uint32_t                              get_action_id() override;
  std::string                           get_action_name() override;
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override = 0;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override   = 0;
  async_task<e2sm_ric_control_response> return_ctrl_failure(const e2sm_ric_control_request& req);
  /// Returns a RIC Control Failure carrying the given cause.
  static async_task<e2sm_ric_control_response> return_ctrl_failure(const asn1::e2ap::cause_c& cause);

  /// \brief Finds the UE that the gNB UE ID of a control header names (AMF UE NGAP ID, GUAMI and gNB-CU UE F1AP ID).
  /// \return The UE index, or \c cu_cp_ue_index_t::invalid.
  cu_cp_ue_index_t find_ue(const asn1::e2sm::e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr) const;

protected:
  ocudulog::basic_logger& logger;
  uint32_t                action_id;
  std::string             action_name;
  cu_configurator&        cu_param_configurator;
};

class e2sm_rc_control_action_3_1_cu_executor : public e2sm_rc_control_action_cu_executor_base
{
public:
  e2sm_rc_control_action_3_1_cu_executor(cu_configurator& du_configurator_);
  virtual ~e2sm_rc_control_action_3_1_cu_executor() = default;

  /// e2sm_control_request_executor functions.
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override;
  /// Parses one RAN parameter into the control configuration. Returns false if the parameter is malformed.
  bool parse_action_ran_parameter_value(const asn1::e2sm::ran_param_value_type_c& ran_p,
                                        uint64_t                                  ran_param_id,
                                        uint64_t                                  ue_id,
                                        cu_handover_control_config&               ctrl_cfg);
  using T = cu_handover_control_config;

private:
};

/// \brief [Implementation-defined] RAN parameters of CONTROL style 4 action 4, RRC Connection Release.
///
/// The identifiers and names are those that the CU-CP advertises with the action. The tables of O-RAN.WG3.E2SM-RC,
/// Section 8.4.5, are not in the tree, so they could not be checked against them.
enum class e2sm_rc_ue_release_param : uint32_t {
  /// INTEGER. NR-ARFCN of the SSB of the carrier that the RRC Release redirects the UE to (TS 38.331,
  /// RedirectedCarrierInfo).
  redirect_nr_arfcn = 1,
  /// INTEGER. Subcarrier spacing of that SSB, in kHz: 15, 30, 120 or 240. Absent: 15 kHz.
  redirect_ssb_scs_khz = 2
};

/// \brief Executor of E2SM-RC CONTROL style 4 (Radio Access Control) action 4, RRC Connection Release.
///
/// Releases the UE of the control header to RRC_IDLE, optionally with a redirection to an NR carrier. The CU-CP asks
/// the AMF to release the UE context (NGAP UE Context Release Request, cause O&M intervention or redirection) and
/// sends the RRC Release on the UE Context Release Command of the AMF (TS 38.331, Section 5.3.8). The control is
/// acknowledged once the release started.
class e2sm_rc_control_action_4_4_cu_executor : public e2sm_rc_control_action_cu_executor_base
{
public:
  explicit e2sm_rc_control_action_4_4_cu_executor(cu_configurator& cu_configurator_);

  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override;

  /// \brief Reads the redirection of the control message.
  /// \return The redirection (empty if there is none), or the reason why the message is invalid.
  expected<std::optional<ocucp::cu_cp_release_redirect_nr_info>, std::string>
  parse_control_message(const asn1::e2sm::e2sm_rc_ctrl_msg_format1_s& msg) const;
};

} // namespace ocudu
