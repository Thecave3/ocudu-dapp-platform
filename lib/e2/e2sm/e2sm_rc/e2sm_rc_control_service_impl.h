// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/e2/e2sm/e2sm.h"
#include <map>
#include <optional>
#include <vector>

namespace ocudu {

struct e2sm_rc_control_service_def_t {
  uint32_t    style_id;
  std::string style_name;
  uint32_t    call_process_id_format;
  uint32_t    ctrl_hdr_format;
  uint32_t    ctrl_msg_format;
  uint32_t    ctrl_outcome_format;
};

/// Number of E2SM-RC Control Styles defined in O-RAN.WG3.E2SM-RC-R003-v03.00.
const size_t NOF_E2SM_RC_CTRL_SERVICE_STYLES = 11;

// E2SM-RC Control Styles defined in O-RAN.WG3.E2SM-RC-R003-v03.00, Table 7.9-2
inline bool get_e2sm_rc_control_style_def(uint32_t style_id, e2sm_rc_control_service_def_t& control_service_def)
{
  static const std::array<e2sm_rc_control_service_def_t, NOF_E2SM_RC_CTRL_SERVICE_STYLES> style_defs = {{
      {1, "Radio Bearer Control", 1, 1, 1, 1},
      {2, "Radio Resource Allocation Control", 1, 1, 1, 1},
      {3, "Connected Mode Mobility Control", 1, 1, 1, 1},
      {4, "Radio Access Control", 1, 1, 1, 1},
      {5, "Dual Connectivity (DC) Control", 1, 1, 1, 1},
      {6, "Carrier Aggregation (CA) Control", 1, 1, 1, 1},
      {7, "Idle Mode Mobility Control", 1, 1, 1, 1},
      {8, "UE Information And Assignment", 0, 1, 1, 1},
      {9, "Measurement Reporting Configuration Control", 0, 1, 1, 3},
      {10, "Beamforming Configuration Control", 0, 1, 1, 0},
      {255, "Multiple Actions Control", 1, 2, 2, 2},
  }};

  for (auto& style_def : style_defs) {
    if (style_def.style_id == style_id) {
      control_service_def = style_def;
      return true;
    }
  }
  return false;
}

class e2sm_rc_control_service_base : public e2sm_control_service
{
public:
  e2sm_rc_control_service_base() = delete;
  e2sm_rc_control_service_base(uint32_t style_id_);
  virtual ~e2sm_rc_control_service_base() = default;

  asn1::e2sm::ran_function_definition_ctrl_item_s get_control_style_definition() override;

  /// e2sm_control_service functions.
  uint32_t get_style_type() override;
  bool add_e2sm_rc_control_action_executor(std::unique_ptr<e2sm_control_action_executor> ctrl_act_executor) override;
  bool control_request_supported(const e2sm_ric_control_request& req) override = 0;
  virtual async_task<e2sm_ric_control_response>
  execute_control_request(const e2sm_ric_control_request& req) override = 0;

protected:
  ocudulog::basic_logger&                                           logger;
  uint32_t                                                          style_id;
  e2sm_rc_control_service_def_t                                     control_service_def;
  std::map<uint32_t, std::unique_ptr<e2sm_control_action_executor>> config_req_executors;
};

/// Class for e2sm_rc_control_service styles 1-10.
class e2sm_rc_control_service : public e2sm_rc_control_service_base
{
public:
  e2sm_rc_control_service() = delete;
  e2sm_rc_control_service(uint32_t style_id_);
  virtual ~e2sm_rc_control_service() = default;

  bool                                  control_request_supported(const e2sm_ric_control_request& req) override;
  bool                                  control_action_served(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_control_request(const e2sm_ric_control_request& req) override;
};

/// \brief CONTROL style 255, Multiple Actions Control.
///
/// A request of control header format 2 and control message format 2 lists actions of other styles, which the services
/// of those styles execute. The request is checked whole before any action runs: an action that its style does not
/// serve, or whose content the style refuses before execution, refuses the request and nothing is applied. The actions
/// then run one after the other in the order of the message. The first one that fails, such as one whose RAN parameter
/// values the style refuses on execution, stops the rest, and the actions before it stay applied. The request succeeds
/// when every action does. The control outcome, format 2, lists the outcome parameters of the actions that took effect
/// and stated any.
class e2sm_rc_control_service_style_255 : public e2sm_rc_control_service_base
{
public:
  e2sm_rc_control_service_style_255();
  virtual ~e2sm_rc_control_service_style_255() = default;

  /// Serves the actions of the CONTROL style of a service, which outlives this one.
  void add_indicated_style(e2sm_control_service& service);

  asn1::e2sm::ran_function_definition_ctrl_item_s get_control_style_definition() override;

  bool                                  control_request_supported(const e2sm_ric_control_request& req) override;
  bool                                  control_action_served(const e2sm_ric_control_request& req) override;
  std::vector<uint32_t>                 indicated_styles(const e2sm_ric_control_request& req) const override;
  async_task<e2sm_ric_control_response> execute_control_request(const e2sm_ric_control_request& req) override;

private:
  /// One action of a request, as a request of control header and message format 1 of its style.
  struct action_request {
    e2sm_control_service*    service;
    int64_t                  style;
    uint32_t                 action_id;
    e2sm_ric_control_request request;
  };

  /// Returns the actions of a request, or nothing if the request is not of the formats of the style or names a style
  /// that is not served.
  std::optional<std::vector<action_request>> split(const e2sm_ric_control_request& req) const;

  std::map<int64_t, e2sm_control_service*> indicated_services;
};

} // namespace ocudu
