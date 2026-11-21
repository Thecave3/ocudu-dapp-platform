// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/du/du_high/du_manager/du_configurator.h"
#include "ocudu/e2/e2.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/ran_functions/slice_policy/slice_policy_service.h"
#include "ocudu/support/timers.h"

namespace ocudu {

namespace odu {

class du_configurator;
class f1ap_ue_id_translator;

} // namespace odu

class e2sm_rc_control_action_du_executor_base : public e2sm_control_action_executor
{
public:
  e2sm_rc_control_action_du_executor_base() = delete;
  e2sm_rc_control_action_du_executor_base(odu::du_configurator&       du_configurator_,
                                          odu::f1ap_ue_id_translator& f1ap_ue_id_translator_,
                                          uint32_t                    action_id_);
  virtual ~e2sm_rc_control_action_du_executor_base() = default;

  asn1::e2sm::ran_function_definition_ctrl_action_item_s get_control_action_definition() override;

  /// e2sm_control_request_executor functions.
  uint32_t                              get_action_id() override;
  std::string                           get_action_name() override;
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override = 0;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override   = 0;
  async_task<e2sm_ric_control_response> return_ctrl_failure(const e2sm_ric_control_request& req);
  /// Returns a RIC Control Failure carrying the given cause.
  async_task<e2sm_ric_control_response> return_ctrl_failure(const e2sm_ric_control_request& req,
                                                            const asn1::e2ap::cause_c&      cause);

protected:
  ocudulog::basic_logger&     logger;
  uint32_t                    action_id;
  std::string                 action_name;
  odu::du_configurator&       du_param_configurator;
  odu::f1ap_ue_id_translator& f1ap_ue_id_provider;
};

/// \brief [Implementation-defined] RAN parameters that extend the slice-level PRB quota control with a target slot.
///
/// O-RAN.WG3.E2SM-RC defines no RAN parameter for the slot at which a control takes effect. The identifiers lie above
/// the ranges that the specification uses. The node advertises them with the action, and a RIC that does not send
/// them gets the control applied at the next slot.
enum class e2sm_rc_slot_param : uint32_t {
  /// Hyper SFN of the target slot. With the two below it states an absolute target; it may be absent.
  target_hyper_sfn = 4000000001,
  /// SFN of the target slot.
  target_sfn = 4000000002,
  /// Slot index of the target slot in its frame.
  target_slot = 4000000003,
  /// Target as a number of slots after the slot in which the control reaches the scheduler mailbox.
  target_relative_slots = 4000000004,
  /// Number of slots after which the scheduler returns to the limits that preceded the control.
  validity_slots = 4000000005,
  /// Control outcome: hyper SFN, SFN and slot index of the slot at which the scheduler applied the control, or of the
  /// slot seen when the target was missed.
  applied_hyper_sfn = 4000000011,
  applied_sfn       = 4000000012,
  applied_slot      = 4000000013,
  /// Control outcome: wall-clock time of the start of the decision of that slot, in nanoseconds since the Unix epoch.
  applied_slot_utc_ns = 4000000014
};

/// Slice-level PRB quota that a RIC Control Request states.
struct e2sm_rc_slice_quota_control : odu::du_mac_sched_control_config {
  std::optional<uint32_t> target_hyper_sfn;
  std::optional<uint32_t> target_sfn;
  std::optional<uint32_t> target_slot;
  std::optional<uint32_t> target_relative_slots;
  std::optional<uint32_t> validity_slots;
};

/// \brief Executor of E2SM-RC CONTROL style 2 action 6, slice-level PRB quota.
///
/// The quota applies to the slices that the RRM policy members name, in every cell of the DU, through the slice
/// policy core that E2SM-CCC and the E3 agent also use. The UE of the control header selects nothing: it need not be a
/// UE of the DU.
class e2sm_rc_control_action_2_6_du_executor : public e2sm_rc_control_action_du_executor_base
{
public:
  e2sm_rc_control_action_2_6_du_executor(odu::du_configurator&                                du_configurator_,
                                         odu::f1ap_ue_id_translator&                          f1ap_ue_id_translator_,
                                         std::shared_ptr<ran_functions::slice_policy_service> slice_policy_,
                                         timer_factory                                        timers_);
  virtual ~e2sm_rc_control_action_2_6_du_executor() = default;

  /// e2sm_control_request_executor functions.
  bool                                  ric_control_action_supported(const e2sm_ric_control_request& req) override;
  async_task<e2sm_ric_control_response> execute_ric_control_action(const e2sm_ric_control_request& req) override;
  /// Parses one RAN parameter into the control configuration. Returns false if the parameter is malformed.
  bool parse_action_ran_parameter_value(const asn1::e2sm::ran_param_value_type_c& ran_p,
                                        uint64_t                                  ran_param_id,
                                        uint64_t                                  ue_id,
                                        e2sm_rc_slice_quota_control&              ctrl_cfg);
  using T = e2sm_rc_slice_quota_control;

private:
  /// Converts a RIC Control Request into a slice quota. Sets \c malformed if a RAN parameter does not respect its
  /// definition.
  e2sm_rc_slice_quota_control convert_to_du_config_request(const e2sm_ric_control_request& e2sm_req_, bool& malformed);
  /// Converts the outcome of the slice policy core into a RIC Control response with the slot of the application.
  e2sm_ric_control_response convert_to_e2sm_response(const ran_functions::slice_policy_outcome& outcome);

  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  timer_factory                                        timers;
};

} // namespace ocudu
