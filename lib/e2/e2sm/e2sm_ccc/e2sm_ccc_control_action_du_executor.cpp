// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_control_action_du_executor.h"
#include "../e2sm_slice_policy.h"
#include "e2sm_ccc_cfg_defs.h"
#include "e2sm_ccc_utils.h"
#include "ocudu/support/format/fmt_to_c_str.h"
#include <chrono>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace asn1::e2sm_ccc;
using namespace ocudu;

e2sm_ccc_control_action_du_executor_base::e2sm_ccc_control_action_du_executor_base(
    odu::du_configurator& du_configurator_,
    task_executor&        continuation_exec_,
    uint32_t              action_id_) :
  logger(ocudulog::fetch_basic_logger("E2SM-CCC")),
  action_id(action_id_),
  du_param_configurator(du_configurator_),
  continuation_exec(continuation_exec_)
{
}

uint32_t e2sm_ccc_control_action_du_executor_base::get_action_id()
{
  return action_id;
}

std::string e2sm_ccc_control_action_du_executor_base::get_action_name()
{
  return ran_cfg_structure_name;
}

ran_function_definition_ctrl_action_item_s e2sm_ccc_control_action_du_executor_base::get_control_action_definition()
{
  // TODO: ran_function_definition_ctrl_action_item_s is from RC, remove from the e2sm_control_action_executor interface
  return {};
}

/// Highest value of an RRM policy ratio, which the schema carries as a percentage of the resources of the cell.
static constexpr int64_t max_rrm_policy_ratio = 100;

static async_task<e2sm_ric_control_response> return_ctrl_failure(const e2sm_ric_control_request& req)
{
  return launch_async([](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
    CORO_BEGIN(ctx);
    e2sm_ric_control_response e2sm_response;
    e2sm_response.success                = false;
    e2sm_response.cause.set_misc().value = cause_misc_e::options::unspecified;
    CORO_RETURN(e2sm_response);
  });
}

static odu::du_param_config_request convert_to_du_config_request(const e2sm_ric_control_request& e2sm_ccc_req)
{
  odu::du_param_config_request du_request;
  const auto&                  e2_ctrl_msg       = std::get<ric_ctrl_msg_s>(e2sm_ccc_req.request_ctrl_msg);
  const auto&                  e2_cell_ctrl_list = e2_ctrl_msg.ctrl_msg_format.ctrl_msg_format2().list_of_cells_ctrl;
  for (auto const& e2_cell_ctrl : e2_cell_ctrl_list) {
    auto&       cell_cfg    = du_request.cells.emplace_back();
    const auto& e2_plmn_id  = e2_cell_ctrl.cell_global_id.nr_cgi().plmn_id;
    std::string plmn_str    = e2_plmn_id.mcc.to_string() + e2_plmn_id.mnc.to_string();
    auto        plmn_id_exp = plmn_identity::parse(plmn_str);
    if (plmn_id_exp.has_value()) {
      cell_cfg.nr_cgi.emplace();
      cell_cfg.nr_cgi->plmn_id = plmn_id_exp.value();
    }
    auto nr_cell_identity_exp = nr_cell_identity::create(e2_cell_ctrl.cell_global_id.nr_cgi().nr_cell_id.to_number());
    if (nr_cell_identity_exp.has_value()) {
      if (!cell_cfg.nr_cgi.has_value()) {
        cell_cfg.nr_cgi.emplace();
      }
      cell_cfg.nr_cgi->nci = nr_cell_identity_exp.value();
    }

    for (auto const& e2_cfg_struct : e2_cell_ctrl.list_of_cfg_structures) {
      rrm_policy_ratio_group rrm_policy;
      // Note: Here we use only new values.
      auto const& ran_cfg_structure = e2_cfg_struct.new_values_of_attributes.ran_cfg_structure;
      if (ran_cfg_structure.type() == e2sm_ccc_ran_cfg_structure_c::types::o_rrm_policy_ratio) {
        // Translate resource type.
        if (ran_cfg_structure.o_rrm_policy_ratio().res_type_present) {
          if (ran_cfg_structure.o_rrm_policy_ratio().res_type.value == res_type_e::prb_dl) {
            rrm_policy.resource_type = rrm_policy_ratio_group::resource_type_t::prb_dl;
          } else if (ran_cfg_structure.o_rrm_policy_ratio().res_type.value == res_type_e::prb_ul) {
            rrm_policy.resource_type = rrm_policy_ratio_group::resource_type_t::prb_ul;
          }
        } else {
          rrm_policy.resource_type = rrm_policy_ratio_group::resource_type_t::prb;
        }
        // Convert RRM Policy Member List.
        if (ran_cfg_structure.o_rrm_policy_ratio().rrm_policy_member_list.size()) {
          for (const auto& e2_member : ran_cfg_structure.o_rrm_policy_ratio().rrm_policy_member_list) {
            auto&       member          = rrm_policy.policy_members_list.emplace_back();
            std::string mem_plmn_str    = e2_member.plmn_id.mcc.to_string() + e2_member.plmn_id.mnc.to_string();
            auto        mem_plmn_id_exp = plmn_identity::parse(mem_plmn_str);
            if (mem_plmn_id_exp.has_value()) {
              member.plmn_id = mem_plmn_id_exp.value();
            }
            if (e2_member.snssai_present) {
              if (e2_member.snssai.sd_present) {
                member.s_nssai.sd = slice_differentiator::create(e2_member.snssai.sd.to_number()).value();
              }
              if (e2_member.snssai.sst_present) {
                member.s_nssai.sst = slice_service_type{static_cast<uint8_t>(e2_member.snssai.sst)};
              }
            }
          }
        }
        // Convert Min Ratio. The destination holds a ratio unsigned, so one that the schema leaves unbounded and the
        // RIC sends outside its percentage is left absent, which fails the request rather than wrapping into a quota
        // the RIC never asked for.
        const auto& rrm_ratio = ran_cfg_structure.o_rrm_policy_ratio();
        if (rrm_ratio.rrm_policy_min_ratio_present and rrm_ratio.rrm_policy_min_ratio >= 0 and
            rrm_ratio.rrm_policy_min_ratio <= max_rrm_policy_ratio) {
          rrm_policy.minimum_ratio = rrm_ratio.rrm_policy_min_ratio;
        }
        // Convert Max Ratio.
        if (rrm_ratio.rrm_policy_max_ratio_present and rrm_ratio.rrm_policy_max_ratio >= 0 and
            rrm_ratio.rrm_policy_max_ratio <= max_rrm_policy_ratio) {
          rrm_policy.maximum_ratio = rrm_ratio.rrm_policy_max_ratio;
        }
        // Convert Dedicated Ratio.
        if (rrm_ratio.rrm_policy_ded_ratio_present and rrm_ratio.rrm_policy_ded_ratio >= 0 and
            rrm_ratio.rrm_policy_ded_ratio <= max_rrm_policy_ratio) {
          rrm_policy.dedicated_ratio = rrm_ratio.rrm_policy_ded_ratio;
        }
      }
      cell_cfg.rrm_policy_ratio_list.emplace_back(rrm_policy);
    }
  }
  return du_request;
}

/// Builds the request of the slice policy core for one cell of a control request.
static ran_functions::slice_policy_request make_request(size_t cell, const odu::du_param_config_request& config)
{
  ran_functions::slice_policy_request request;
  request.origin.interface = ran_functions::control_interface::e2;
  request.nr_cgi           = config.cells[cell].nr_cgi;
  request.groups           = config.cells[cell].rrm_policy_ratio_list;
  return request;
}

static const char* resource_type_to_string(rrm_policy_ratio_group::resource_type_t type)
{
  switch (type) {
    case rrm_policy_ratio_group::resource_type_t::prb:
      return "PRB";
    case rrm_policy_ratio_group::resource_type_t::prb_ul:
      return "PRB-UL";
    case rrm_policy_ratio_group::resource_type_t::prb_dl:
      return "PRB-DL";
    default:
      return "UNKNOWN";
  }
}

static void log_du_config_request(const ocudulog::basic_logger& logger, const odu::du_param_config_request& req)
{
  fmt::memory_buffer log_buffer;
  for (const auto& cell_cfg : req.cells) {
    fmt::format_to(std::back_inserter(log_buffer),
                   "E2SM-CCC: O-RRMPolicyRatio Control Request for NR-CGI=[plmn: {}, nci: {}]\n",
                   cell_cfg.nr_cgi.has_value() ? cell_cfg.nr_cgi.value().plmn_id.to_string() : "na",
                   cell_cfg.nr_cgi.has_value() ? cell_cfg.nr_cgi.value().nci.value() : 0U);
    fmt::format_to(std::back_inserter(log_buffer), "RRM Policy Ratio Group:\n");
    for (const auto& rrm_policy_ratio : cell_cfg.rrm_policy_ratio_list) {
      fmt::format_to(std::back_inserter(log_buffer), " RRM Policy:\n");
      fmt::format_to(std::back_inserter(log_buffer),
                     "  Resource Type: {}\n",
                     resource_type_to_string(rrm_policy_ratio.resource_type));
      fmt::format_to(std::back_inserter(log_buffer), "  Min PRB Policy Ratio: {}\n", *rrm_policy_ratio.minimum_ratio);
      fmt::format_to(std::back_inserter(log_buffer), "  Max PRB Policy Ratio: {}\n", *rrm_policy_ratio.maximum_ratio);
      fmt::format_to(
          std::back_inserter(log_buffer), "  Dedicated PRB Policy Ratio: {}\n", *rrm_policy_ratio.dedicated_ratio);
      fmt::format_to(std::back_inserter(log_buffer), "  RRM Policy Member List:\n");
      for (const auto& policy_member : rrm_policy_ratio.policy_members_list) {
        fmt::format_to(std::back_inserter(log_buffer),
                       "  - PLMN:{}, SST:{}, SD:{}\n",
                       policy_member.plmn_id.to_string(),
                       policy_member.s_nssai.sst.value(),
                       policy_member.s_nssai.sd.value());
      }
    }
  }

  logger.info("{}", to_c_str(log_buffer));
  log_buffer.clear();
}

/// Builds the control outcome from the outcomes of the slice policy core, one per cell of the request.
static e2sm_ric_control_response
convert_to_e2sm_response(const e2sm_ric_control_request&                         e2sm_ccc_req,
                         const std::vector<ran_functions::slice_policy_outcome>& outcomes)
{
  const auto& e2_ctrl_req       = std::get<ric_ctrl_msg_s>(e2sm_ccc_req.request_ctrl_msg);
  const auto& e2_cell_ctrl_list = e2_ctrl_req.ctrl_msg_format.ctrl_msg_format2().list_of_cells_ctrl;

  e2sm_ric_control_response e2sm_response   = {};
  e2sm_response.service_model               = e2sm_service_model_t::CCC;
  e2sm_response.ric_call_process_id_present = false;
  e2sm_response.ric_ctrl_outcome_present    = true;
  // The request is acknowledged when every cell applied it.
  e2sm_response.success = outcomes.size() == e2_cell_ctrl_list.size();
  for (const auto& outcome : outcomes) {
    e2sm_response.success = e2sm_response.success and ran_functions::is_applied(outcome.status);
  }
  if (not e2sm_response.success) {
    e2sm_response.cause.set_misc().value = cause_misc_e::options::unspecified;
  } else if (not outcomes.empty() and outcomes.front().slot.valid()) {
    e2sm_response.applied_slot = outcomes.front().slot;
  }
  ctrl_outcome_format_c ctrl_outcome;
  auto&                 ctrl_outcome_f2 = ctrl_outcome.set_ctrl_outcome_format2();
  ctrl_outcome_f2.rx_timestamp_present  = false;
  ctrl_outcome_f2.list_of_cells_for_ctrl_outcome.resize(e2_cell_ctrl_list.size());
  auto& outcome_cell_ctrl_list = ctrl_outcome_f2.list_of_cells_for_ctrl_outcome;
  for (unsigned i = 0, e = e2_cell_ctrl_list.size(); i < e; i++) {
    outcome_cell_ctrl_list[i].cell_global_id = e2_cell_ctrl_list[i].cell_global_id;
    const bool applied                       = i < outcomes.size() and ran_functions::is_applied(outcomes[i].status);
    if (applied) {
      for (const auto& req_struct : e2_cell_ctrl_list[i].list_of_cfg_structures) {
        cfg_structure_accepted_s cfg_structure_accepted;
        cfg_structure_accepted.ran_cfg_structure_name       = req_struct.ran_cfg_structure_name;
        cfg_structure_accepted.old_values_of_attributes     = req_struct.old_values_of_attributes;
        cfg_structure_accepted.current_values_of_attributes = req_struct.new_values_of_attributes;
        // The applied timestamp is the wall-clock time at which the scheduler started to decide the slot of the
        // application.
        cfg_structure_accepted.applied_timestamp_present = outcomes[i].utc_ns != 0;
        if (cfg_structure_accepted.applied_timestamp_present) {
          const auto stamp = e2sm_ntp_timestamp(outcomes[i].utc_ns);
          std::copy(stamp.begin(), stamp.end(), cfg_structure_accepted.applied_timestamp.begin());
        }
        outcome_cell_ctrl_list[i].ran_cfg_structures_accepted_list.push_back(cfg_structure_accepted);
      }
    } else {
      for (const auto& req_struct : e2_cell_ctrl_list[i].list_of_cfg_structures) {
        cfg_structure_failed_s cfg_structure_failed;
        cfg_structure_failed.ran_cfg_structure_name         = req_struct.ran_cfg_structure_name;
        cfg_structure_failed.old_values_of_attributes       = req_struct.old_values_of_attributes;
        cfg_structure_failed.requested_values_of_attributes = req_struct.new_values_of_attributes;
        cfg_structure_failed.cause                          = cause_opts::unspecified;
        outcome_cell_ctrl_list[i].ran_cfg_structures_failed_list.push_back(cfg_structure_failed);
      }
    }
  }

  e2sm_response.ric_ctrl_outcome = ctrl_outcome;
  return e2sm_response;
}

e2sm_ccc_control_o_rrm_policy_ratio_executor::e2sm_ccc_control_o_rrm_policy_ratio_executor(
    odu::du_configurator&                                du_configurator_,
    task_executor&                                       continuation_exec_,
    std::shared_ptr<ran_functions::slice_policy_service> slice_policy_,
    timer_factory                                        timers_) :
  e2sm_ccc_control_action_du_executor_base(du_configurator_, continuation_exec_, 6),
  slice_policy(std::move(slice_policy_)),
  timers(timers_)
{
  // RAN Configuration Structure description:
  ran_cfg_structure_name = "O-RRMPolicyRatio";
  attributes.emplace_back("resourceType");
  attributes.emplace_back("rRMPolicyMemberList");
  attributes.emplace_back("rRMPolicyMaxRatio");
  attributes.emplace_back("rRMPolicyMinRatio");
  attributes.emplace_back("rRMPolicyDedicatedRatio");
}

bool e2sm_ccc_control_o_rrm_policy_ratio_executor::ric_control_action_supported(const e2sm_ric_control_request& req)
{
  // The request carries the header and the message of whichever service model unpacked it, so one that another model
  // filled in is not one this executor reads.
  const auto* ctrl_hdr = std::get_if<ric_ctrl_hdr_s>(&req.request_ctrl_hdr);
  const auto* ctrl_msg = std::get_if<ric_ctrl_msg_s>(&req.request_ctrl_msg);
  if (ctrl_hdr == nullptr or ctrl_msg == nullptr) {
    return false;
  }

  int64_t ric_style_type = ctrl_hdr->ctrl_hdr_format.ctrl_hdr_format1().ric_style_type;
  if (ric_style_type != 2) {
    return false;
  }

  if (ctrl_msg->ctrl_msg_format.type() != ctrl_msg_format_c::types::ctrl_msg_format2) {
    return false;
  }

  const auto& cell_ctrl_list = ctrl_msg->ctrl_msg_format.ctrl_msg_format2().list_of_cells_ctrl;
  if (cell_ctrl_list.size() == 0) {
    return false;
  }
  // execute_ric_control_action applies every structure of every cell, so every one of them that carries the name of
  // this executor is checked here: one that the request holds further along is as able to configure the DU as the
  // first, and a request is acted on whole or not at all.
  bool names_this_executor = false;
  for (const auto& cell_ctrl : cell_ctrl_list) {
    // The conversion reads the cell as an NR CGI.
    if (cell_ctrl.cell_global_id.type() != cell_global_id_c::types::nr_cgi) {
      return false;
    }
    if (cell_ctrl.list_of_cfg_structures.size() == 0) {
      return false;
    }
    for (const auto& ran_cfg_struct : cell_ctrl.list_of_cfg_structures) {
      if (ran_cfg_struct.ran_cfg_structure_name.to_string() != ran_cfg_structure_name) {
        continue;
      }
      names_this_executor = true;
      // The name of a structure and the alternative that its values hold are two things the RIC sends, and they do
      // not have to agree, so the alternative is what says whether this executor can act on it.
      const auto& ran_cfg = ran_cfg_struct.new_values_of_attributes.ran_cfg_structure;
      if (ran_cfg.type() != e2sm_ccc_ran_cfg_structure_c::types::o_rrm_policy_ratio) {
        return false;
      }
      const auto& rrm_cfg = ran_cfg.o_rrm_policy_ratio();
      if (not rrm_cfg.res_type_present) {
        return false;
      }
      if (rrm_cfg.res_type.value != res_type_opts::prb_dl and rrm_cfg.res_type.value != res_type_opts::prb_ul) {
        return false;
      }
      // A policy names its members: one without any is a message that the DU cannot act on, rather than one that
      // fails once executed.
      if (rrm_cfg.rrm_policy_member_list.size() == 0) {
        return false;
      }
    }
  }
  return names_this_executor;
}

async_task<e2sm_ric_control_response>
e2sm_ccc_control_o_rrm_policy_ratio_executor::execute_ric_control_action(const e2sm_ric_control_request& req)
{
  // The conversion below reads the message without checks, so a request that bypassed the service is checked here.
  if (not ric_control_action_supported(req)) {
    return return_ctrl_failure(req);
  }

  odu::du_param_config_request du_ctrl_config_req = convert_to_du_config_request(req);

  for (const auto& cell_cfg : du_ctrl_config_req.cells) {
    // If empty request, return failure.
    if (cell_cfg.rrm_policy_ratio_list.empty()) {
      return return_ctrl_failure(req);
    }
    // If any policy is missing members, return failure.
    for (const auto& policy : cell_cfg.rrm_policy_ratio_list) {
      if (policy.policy_members_list.empty()) {
        return return_ctrl_failure(req);
      }
    }
    // If PRB quota not provided, return failure.
    for (const auto& policy : cell_cfg.rrm_policy_ratio_list) {
      if (!policy.minimum_ratio.has_value()) {
        return return_ctrl_failure(req);
      }
      if (!policy.maximum_ratio.has_value()) {
        return return_ctrl_failure(req);
      }
      if (!policy.dedicated_ratio.has_value()) {
        return return_ctrl_failure(req);
      }
    }
  }
  // Log received control request.
  log_du_config_request(logger, du_ctrl_config_req);

  for (const auto& cell_cfg : du_ctrl_config_req.cells) {
    // A cell identity that cannot be read names no cell.
    if (not cell_cfg.nr_cgi.has_value()) {
      return return_ctrl_failure(req);
    }
  }

  // The request is captured by value: the coroutine suspends while the scheduler applies the ratios, and the
  // caller-owned request is not guaranteed to outlive the suspension.
  return launch_async([this,
                       req,
                       ctrl_config = std::move(du_ctrl_config_req),
                       outcomes    = std::vector<ran_functions::slice_policy_outcome>{},
                       outcome     = ran_functions::slice_policy_outcome{},
                       next_cell   = size_t{0}](coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
    CORO_BEGIN(ctx);
    for (; next_cell != ctrl_config.cells.size(); ++next_cell) {
      CORO_AWAIT_VALUE(
          outcome,
          e2sm_execute_slice_policy(slice_policy, with_e2_origin(make_request(next_cell, ctrl_config), req), timers));
      if (not ran_functions::is_applied(outcome.status)) {
        logger.info("E2SM-CCC: O-RRMPolicyRatio not applied: {}", outcome.detail);
      }
      outcomes.push_back(outcome);
    }
    CORO_RETURN(with_slice_policy_detail(convert_to_e2sm_response(req, outcomes), outcomes));
  });
}

e2sm_ccc_control_o_nr_cell_du_executor::e2sm_ccc_control_o_nr_cell_du_executor(odu::du_configurator& du_configurator_,
                                                                               task_executor&        continuation_exec_,
                                                                               e2sm_ccc_cfg_provider* cfg_provider_) :
  e2sm_ccc_control_action_du_executor_base(du_configurator_, continuation_exec_, 1), cfg_provider(cfg_provider_)
{
  ran_cfg_structure_name = std::string(E2SM_CCC_NR_CELL_DU_NAME);
  attributes             = written_attributes();
}

const std::vector<std::string>& e2sm_ccc_control_o_nr_cell_du_executor::written_attributes()
{
  static const std::vector<std::string> names = {std::string(E2SM_CCC_ADMINISTRATIVE_STATE_NAME)};
  return names;
}

bool e2sm_ccc_control_o_nr_cell_du_executor::ric_control_action_supported(const e2sm_ric_control_request& req)
{
  const auto* ctrl_hdr = std::get_if<ric_ctrl_hdr_s>(&req.request_ctrl_hdr);
  const auto* ctrl_msg = std::get_if<ric_ctrl_msg_s>(&req.request_ctrl_msg);
  if (ctrl_hdr == nullptr or ctrl_msg == nullptr or ctrl_hdr->ctrl_hdr_format.ctrl_hdr_format1().ric_style_type != 2 or
      ctrl_msg->ctrl_msg_format.type() != ctrl_msg_format_c::types::ctrl_msg_format2) {
    return false;
  }
  bool names_this_executor = false;
  for (const auto& cell_ctrl : ctrl_msg->ctrl_msg_format.ctrl_msg_format2().list_of_cells_ctrl) {
    for (const auto& structure : cell_ctrl.list_of_cfg_structures) {
      if (structure.ran_cfg_structure_name.to_string() != ran_cfg_structure_name) {
        continue;
      }
      names_this_executor = true;
      // The name of a structure and the alternative of its values must agree for the executor to read them.
      if (structure.new_values_of_attributes.ran_cfg_structure.type() !=
          e2sm_ccc_ran_cfg_structure_c::types::o_nr_cell_du) {
        return false;
      }
    }
  }
  return names_this_executor;
}

namespace {

/// Outcome of one O-NRCellDU of a request.
struct nr_cell_du_result {
  bool                          accepted = false;
  cause_e                       cause;
  std::optional<o_nr_cell_du_s> current;
  uint64_t                      utc_ns = 0;
};

/// Returns the O-NRCellDU that the provider holds for a cell, if any.
std::optional<o_nr_cell_du_s> current_nr_cell_du(e2sm_ccc_cfg_provider* provider, const cell_global_id_c& cell)
{
  if (provider == nullptr) {
    return std::nullopt;
  }
  std::vector<e2sm_ccc_ran_cfg_structure_c> values;
  if (not provider->get_cell_cfg_structures(cell, std::string(E2SM_CCC_NR_CELL_DU_NAME), values) or values.empty() or
      values.front().type() != e2sm_ccc_ran_cfg_structure_c::types::o_nr_cell_du) {
    return std::nullopt;
  }
  return values.front().o_nr_cell_du();
}

/// \brief Checks the attributes of a requested O-NRCellDU other than administrativeState.
///
/// \return The cause of the refusal, or nothing when every other attribute holds its current value.
std::optional<cause_opts::options> check_other_attributes(const o_nr_cell_du_s&                requested,
                                                          const std::optional<o_nr_cell_du_s>& current)
{
  e2sm_ccc_ran_cfg_structure_c requested_values;
  requested_values.set_o_nr_cell_du() = requested;
  const std::optional<nlohmann::ordered_json> requested_json =
      e2sm_ccc_values_to_json(E2SM_CCC_NR_CELL_DU_NAME, requested_values);
  if (not requested_json.has_value()) {
    return cause_opts::semantic_error;
  }
  std::optional<nlohmann::ordered_json> current_json;
  if (current.has_value()) {
    e2sm_ccc_ran_cfg_structure_c current_values;
    current_values.set_o_nr_cell_du() = *current;
    current_json                      = e2sm_ccc_values_to_json(E2SM_CCC_NR_CELL_DU_NAME, current_values);
  }
  for (auto it = requested_json->begin(); it != requested_json->end(); ++it) {
    if (is_same_e2sm_ccc_name(it.key(), E2SM_CCC_ADMINISTRATIVE_STATE_NAME)) {
      continue;
    }
    // The DU writes no other attribute of a running cell: one that the RIC changes is not supported.
    if (not current_json.has_value() or not current_json->contains(it.key()) or
        current_json->at(it.key()) != it.value()) {
      return cause_opts::not_supported;
    }
  }
  return std::nullopt;
}

odu::du_cell_admin_state to_du_admin_state(administrative_state_opts::options state)
{
  switch (state) {
    case administrative_state_opts::locked:
      return odu::du_cell_admin_state::locked;
    case administrative_state_opts::shuttingdown:
      return odu::du_cell_admin_state::shutting_down;
    default:
      break;
  }
  return odu::du_cell_admin_state::unlocked;
}

cause_opts::options to_cause(odu::du_cell_admin_state_response::result_t result)
{
  switch (result) {
    case odu::du_cell_admin_state_response::result_t::no_such_cell:
      return cause_opts::not_available;
    case odu::du_cell_admin_state_response::result_t::incompatible_state:
      return cause_opts::incompatible_state;
    case odu::du_cell_admin_state_response::result_t::not_supported:
      return cause_opts::not_supported;
    case odu::du_cell_admin_state_response::result_t::not_confirmed_by_cu:
      // The cell took the state in the DU: the reports of the configuration state it.
      return cause_opts::unspecified;
    default:
      break;
  }
  return cause_opts::unspecified;
}

/// Sets in an O-NRCellDU the state that the DU manager answered.
void set_admin_state(o_nr_cell_du_s& out, const odu::du_cell_admin_state_response& resp)
{
  out.administrative_state_present = true;
  switch (resp.state) {
    case odu::du_cell_admin_state::locked:
      out.administrative_state.value = administrative_state_opts::locked;
      break;
    case odu::du_cell_admin_state::shutting_down:
      out.administrative_state.value = administrative_state_opts::shuttingdown;
      break;
    case odu::du_cell_admin_state::unlocked:
      out.administrative_state.value = administrative_state_opts::unlocked;
      break;
  }
  out.operational_state_present = true;
  out.operational_state.value   = resp.active ? operational_state_opts::enabled : operational_state_opts::disabled;
  out.cell_state_present        = true;
  out.cell_state.value          = resp.active ? cell_state_opts::active : cell_state_opts::inactive;
}

/// Reads the NR CGI of a cell of a request.
std::optional<nr_cell_global_id_t> read_nr_cgi(const cell_global_id_c& cell)
{
  if (cell.type() != cell_global_id_c::types::nr_cgi) {
    return std::nullopt;
  }
  const auto& cgi  = cell.nr_cgi();
  auto        plmn = plmn_identity::parse(cgi.plmn_id.mcc.to_string() + cgi.plmn_id.mnc.to_string());
  auto        nci  = nr_cell_identity::create(cgi.nr_cell_id.to_number());
  if (not plmn.has_value() or not nci.has_value()) {
    return std::nullopt;
  }
  return nr_cell_global_id_t(plmn.value(), nci.value());
}

uint64_t utc_now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

} // namespace

async_task<e2sm_ric_control_response>
e2sm_ccc_control_o_nr_cell_du_executor::execute_ric_control_action(const e2sm_ric_control_request& req)
{
  // The structures are applied one after the other, cell after cell, and each gets its own outcome.
  return launch_async([this,
                       req,
                       cell_idx   = size_t{0},
                       struct_idx = size_t{0},
                       results    = std::vector<std::vector<nr_cell_du_result>>{},
                       admin_req  = odu::du_cell_admin_state_request{},
                       admin_resp = odu::du_cell_admin_state_response{}](
                          coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
    CORO_BEGIN(ctx);
    for (; cell_idx !=
           std::get<ric_ctrl_msg_s>(req.request_ctrl_msg).ctrl_msg_format.ctrl_msg_format2().list_of_cells_ctrl.size();
         ++cell_idx) {
      results.emplace_back();
      for (struct_idx = 0; struct_idx != std::get<ric_ctrl_msg_s>(req.request_ctrl_msg)
                                             .ctrl_msg_format.ctrl_msg_format2()
                                             .list_of_cells_ctrl[cell_idx]
                                             .list_of_cfg_structures.size();
           ++struct_idx) {
        {
          const cell_ctrl_s& cell = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg)
                                        .ctrl_msg_format.ctrl_msg_format2()
                                        .list_of_cells_ctrl[cell_idx];
          const o_nr_cell_du_s& requested =
              cell.list_of_cfg_structures[struct_idx].new_values_of_attributes.ran_cfg_structure.o_nr_cell_du();
          nr_cell_du_result& result                       = results.back().emplace_back();
          result.current                                  = current_nr_cell_du(cfg_provider, cell.cell_global_id);
          const std::optional<nr_cell_global_id_t> nr_cgi = read_nr_cgi(cell.cell_global_id);
          if (not nr_cgi.has_value()) {
            result.cause.value = cause_opts::not_available;
            continue;
          }
          if (auto refusal = check_other_attributes(requested, result.current)) {
            result.cause.value = *refusal;
            logger.info("E2SM-CCC: O-NRCellDU of nci={:#x} refused: it writes an attribute other than {}",
                        nr_cgi->nci.value(),
                        E2SM_CCC_ADMINISTRATIVE_STATE_NAME);
            continue;
          }
          if (not requested.administrative_state_present or
              requested.administrative_state.value == administrative_state_opts::nulltype) {
            // Nothing that the DU writes.
            result.cause.value = cause_opts::semantic_error;
            continue;
          }
        }
        {
          const cell_ctrl_s& cell = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg)
                                        .ctrl_msg_format.ctrl_msg_format2()
                                        .list_of_cells_ctrl[cell_idx];
          admin_req        = odu::du_cell_admin_state_request{};
          admin_req.nr_cgi = *read_nr_cgi(cell.cell_global_id);
          admin_req.state  = to_du_admin_state(cell.list_of_cfg_structures[struct_idx]
                                                  .new_values_of_attributes.ran_cfg_structure.o_nr_cell_du()
                                                  .administrative_state.value);
          logger.info("E2SM-CCC: O-NRCellDU administrativeState of nci={:#x} set to {}",
                      admin_req.nr_cgi.nci.value(),
                      cell.list_of_cfg_structures[struct_idx]
                          .new_values_of_attributes.ran_cfg_structure.o_nr_cell_du()
                          .administrative_state.to_string());
        }
        CORO_AWAIT_VALUE(admin_resp,
                         du_param_configurator.handle_cell_admin_state_request(admin_req, continuation_exec));
        {
          nr_cell_du_result& result = results.back().back();
          if (admin_resp.result == odu::du_cell_admin_state_response::result_t::applied) {
            result.accepted         = true;
            result.utc_ns           = utc_now_ns();
            const cell_ctrl_s& cell = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg)
                                          .ctrl_msg_format.ctrl_msg_format2()
                                          .list_of_cells_ctrl[cell_idx];
            // The current values are those that the provider holds, with the state that the DU manager answered: the
            // provider may not have handled the notification of the new state yet.
            std::optional<o_nr_cell_du_s> after = current_nr_cell_du(cfg_provider, cell.cell_global_id);
            result.current =
                after.has_value()
                    ? *after
                    : cell.list_of_cfg_structures[struct_idx].new_values_of_attributes.ran_cfg_structure.o_nr_cell_du();
            set_admin_state(*result.current, admin_resp);
            logger.info("E2SM-CCC: O-NRCellDU administrativeState applied in {} us", admin_resp.duration.count());
          } else {
            result.cause.value = to_cause(admin_resp.result);
            if (admin_resp.result == odu::du_cell_admin_state_response::result_t::not_confirmed_by_cu) {
              logger.warning("E2SM-CCC: O-NRCellDU administrativeState of nci={:#x} is {} in the DU, and the CU-CP did "
                             "not acknowledge the new service state of the cell",
                             admin_req.nr_cgi.nci.value(),
                             admin_resp.state == odu::du_cell_admin_state::locked          ? "LOCKED"
                             : admin_resp.state == odu::du_cell_admin_state::shutting_down ? "SHUTTING DOWN"
                                                                                           : "UNLOCKED");
            }
          }
        }
      }
    }

    {
      const auto& cells = std::get<ric_ctrl_msg_s>(req.request_ctrl_msg).ctrl_msg_format.ctrl_msg_format2();
      e2sm_ric_control_response response;
      response.service_model            = e2sm_service_model_t::CCC;
      response.ric_ctrl_outcome_present = true;
      response.success                  = true;
      auto& outcome = response.ric_ctrl_outcome.emplace<ctrl_outcome_format_c>().set_ctrl_outcome_format2();
      outcome.list_of_cells_for_ctrl_outcome.resize(cells.list_of_cells_ctrl.size());
      for (unsigned i = 0, e = cells.list_of_cells_ctrl.size(); i != e; ++i) {
        cell_ctrl_outcome_s& cell_outcome = outcome.list_of_cells_for_ctrl_outcome[i];
        cell_outcome.cell_global_id       = cells.list_of_cells_ctrl[i].cell_global_id;
        for (unsigned j = 0, f = cells.list_of_cells_ctrl[i].list_of_cfg_structures.size(); j != f; ++j) {
          const cfg_structure_write_s& requested = cells.list_of_cells_ctrl[i].list_of_cfg_structures[j];
          const nr_cell_du_result&     result    = results[i][j];
          if (result.accepted) {
            cfg_structure_accepted_s accepted;
            accepted.ran_cfg_structure_name   = requested.ran_cfg_structure_name;
            accepted.old_values_of_attributes = requested.old_values_of_attributes;
            accepted.current_values_of_attributes.ran_cfg_structure.set_o_nr_cell_du() = *result.current;
            accepted.applied_timestamp_present                                         = true;
            const auto stamp = e2sm_ntp_timestamp(result.utc_ns);
            std::copy(stamp.begin(), stamp.end(), accepted.applied_timestamp.begin());
            cell_outcome.ran_cfg_structures_accepted_list.push_back(accepted);
          } else {
            cfg_structure_failed_s failed;
            failed.ran_cfg_structure_name         = requested.ran_cfg_structure_name;
            failed.old_values_of_attributes       = requested.old_values_of_attributes;
            failed.requested_values_of_attributes = requested.new_values_of_attributes;
            failed.cause                          = result.cause;
            cell_outcome.ran_cfg_structures_failed_list.push_back(failed);
            response.success = false;
          }
        }
      }
      if (not response.success) {
        response.cause.set_ric_request().value = cause_ric_request_e::ctrl_failed_to_execute;
      }
      CORO_RETURN(response);
    }
  });
}
