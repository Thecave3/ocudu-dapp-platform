// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_control_service_impl.h"
#include "e2sm_rc_control_action_du_executor.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

e2sm_rc_control_service_base::e2sm_rc_control_service_base(uint32_t style_id_) :
  logger(ocudulog::fetch_basic_logger("E2SM-RC")), style_id(style_id_)
{
  if (!get_e2sm_rc_control_style_def(style_id_, control_service_def)) {
    logger.error("Control Service Style %i does not exist\n", style_id_);
  }
}

ran_function_definition_ctrl_item_s e2sm_rc_control_service_base::get_control_style_definition()
{
  ran_function_definition_ctrl_item_s ctrl_item;
  ctrl_item.ric_call_process_id_format_type_present = false;
  ctrl_item.ric_ctrl_style_type                     = style_id;
  ctrl_item.ric_ctrl_style_name.from_string(control_service_def.style_name);

  ctrl_item.ric_ctrl_hdr_format_type = control_service_def.ctrl_hdr_format;
  ctrl_item.ric_ctrl_msg_format_type = control_service_def.ctrl_msg_format;
  // A call process ID is issued by an INSERT indication. No INSERT service is served, so no call process ID format
  // is advertised.
  // The outcome format type is mandatory. The outcome parameters are those that the executors of the style fill.
  ctrl_item.ric_ctrl_outcome_format_type = control_service_def.ctrl_outcome_format;

  for (auto const& x : config_req_executors) {
    e2sm_control_action_executor* action_executor = x.second.get();
    for (const auto& [param_id, param_name] : action_executor->get_outcome_params()) {
      const bool listed = std::any_of(ctrl_item.ran_ctrl_outcome_params_list.begin(),
                                      ctrl_item.ran_ctrl_outcome_params_list.end(),
                                      [id = param_id](const auto& item) { return item.ran_param_id == id; });
      if (not listed) {
        ctrl_outcome_ran_param_item_s item;
        item.ran_param_id = param_id;
        item.ran_param_name.from_string(param_name);
        ctrl_item.ran_ctrl_outcome_params_list.push_back(item);
      }
    }
    ran_function_definition_ctrl_action_item_s ran_function_definition_ctrl_action_item =
        action_executor->get_control_action_definition();
    ctrl_item.ric_ctrl_action_list.push_back(ran_function_definition_ctrl_action_item);
  }

  return ctrl_item;
}

uint32_t e2sm_rc_control_service_base::get_style_type()
{
  return style_id;
}

bool e2sm_rc_control_service_base::add_e2sm_rc_control_action_executor(
    std::unique_ptr<e2sm_control_action_executor> config_req_executor)
{
  config_req_executors.emplace(config_req_executor->get_action_id(), std::move(config_req_executor));
  return true;
}

e2sm_rc_control_service::e2sm_rc_control_service(uint32_t style_id_) : e2sm_rc_control_service_base(style_id_) {}

bool e2sm_rc_control_service::control_request_supported(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_hdr_s& ctrl_hdr = std::get<e2sm_rc_ctrl_hdr_s>(req.request_ctrl_hdr);
  const e2sm_rc_ctrl_msg_s& ctrl_msg = std::get<e2sm_rc_ctrl_msg_s>(req.request_ctrl_msg);

  // All styles 1 - 10 use hdr and msg format 1
  if (ctrl_hdr.ric_ctrl_hdr_formats.type().value !=
      e2sm_rc_ctrl_hdr_s::ric_ctrl_hdr_formats_c_::types_opts::ctrl_hdr_format1) {
    return false;
  }

  if (ctrl_msg.ric_ctrl_msg_formats.type().value !=
      e2sm_rc_ctrl_msg_s::ric_ctrl_msg_formats_c_::types_opts::ctrl_msg_format1) {
    return false;
  }

  const e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr_f1 = ctrl_hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1();

  if (ctrl_hdr_f1.ric_style_type != style_id) {
    return false;
  }
  // TODO: check if UE supported
  // ctrl_hdr_f1.ue_id

  if (ctrl_hdr_f1.ric_ctrl_decision_present) {
    // TODO: check if ric_ctrl_decision supported
  }

  if (config_req_executors.find(ctrl_hdr_f1.ric_ctrl_action_id) != config_req_executors.end()) {
    if (!config_req_executors.at(ctrl_hdr_f1.ric_ctrl_action_id)->ric_control_action_supported(req)) {
      return false;
    }
  } else {
    return false;
  }
  return true;
}

bool e2sm_rc_control_service::control_action_served(const e2sm_ric_control_request& req)
{
  // An action of the style that the node does not advertise, such as an action of CONTROL style 2 that the DU cannot
  // apply, is not served.
  const auto* ctrl_hdr = std::get_if<e2sm_rc_ctrl_hdr_s>(&req.request_ctrl_hdr);
  if (ctrl_hdr == nullptr or ctrl_hdr->ric_ctrl_hdr_formats.type().value !=
                                 e2sm_rc_ctrl_hdr_s::ric_ctrl_hdr_formats_c_::types_opts::ctrl_hdr_format1) {
    // The content check refuses the other formats.
    return true;
  }
  return config_req_executors.count(ctrl_hdr->ric_ctrl_hdr_formats.ctrl_hdr_format1().ric_ctrl_action_id) != 0;
}

async_task<e2sm_ric_control_response>
e2sm_rc_control_service::execute_control_request(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr =
      std::get<e2sm_rc_ctrl_hdr_s>(req.request_ctrl_hdr).ric_ctrl_hdr_formats.ctrl_hdr_format1();

  if (config_req_executors.find(ctrl_hdr.ric_ctrl_action_id) == config_req_executors.end()) {
    return launch_async([](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
      CORO_BEGIN(ctx);
      e2sm_ric_control_response ctrl_response;
      ctrl_response.success                 = false;
      ctrl_response.cause.set_ric_request() = cause_ric_request_e::options::action_not_supported;
      CORO_RETURN(ctrl_response);
    });
  }

  return config_req_executors[ctrl_hdr.ric_ctrl_action_id]->execute_ric_control_action(req);
}

e2sm_rc_control_service_style_255::e2sm_rc_control_service_style_255() : e2sm_rc_control_service_base(255) {}

void e2sm_rc_control_service_style_255::add_indicated_style(e2sm_control_service& service)
{
  indicated_services[service.get_style_type()] = &service;
}

ran_function_definition_ctrl_item_s e2sm_rc_control_service_style_255::get_control_style_definition()
{
  // The actions are those of the indicated styles, which the definition lists under each style.
  ran_function_definition_ctrl_item_s ctrl_item;
  ctrl_item.ric_ctrl_style_type = style_id;
  ctrl_item.ric_ctrl_style_name.from_string(control_service_def.style_name);
  ctrl_item.ric_ctrl_hdr_format_type     = control_service_def.ctrl_hdr_format;
  ctrl_item.ric_ctrl_msg_format_type     = control_service_def.ctrl_msg_format;
  ctrl_item.ric_ctrl_outcome_format_type = control_service_def.ctrl_outcome_format;
  // The outcome parameters are those that the indicated styles fill.
  for (const auto& [style, service] : indicated_services) {
    for (const auto& param : service->get_control_style_definition().ran_ctrl_outcome_params_list) {
      const bool listed = std::any_of(ctrl_item.ran_ctrl_outcome_params_list.begin(),
                                      ctrl_item.ran_ctrl_outcome_params_list.end(),
                                      [&param](const auto& item) { return item.ran_param_id == param.ran_param_id; });
      if (not listed) {
        ctrl_item.ran_ctrl_outcome_params_list.push_back(param);
      }
    }
  }
  return ctrl_item;
}

std::optional<std::vector<e2sm_rc_control_service_style_255::action_request>>
e2sm_rc_control_service_style_255::split(const e2sm_ric_control_request& req) const
{
  const auto* ctrl_hdr = std::get_if<e2sm_rc_ctrl_hdr_s>(&req.request_ctrl_hdr);
  const auto* ctrl_msg = std::get_if<e2sm_rc_ctrl_msg_s>(&req.request_ctrl_msg);
  if (ctrl_hdr == nullptr or ctrl_msg == nullptr or
      ctrl_hdr->ric_ctrl_hdr_formats.type().value !=
          e2sm_rc_ctrl_hdr_s::ric_ctrl_hdr_formats_c_::types_opts::ctrl_hdr_format2 or
      ctrl_msg->ric_ctrl_msg_formats.type().value !=
          e2sm_rc_ctrl_msg_s::ric_ctrl_msg_formats_c_::types_opts::ctrl_msg_format2) {
    return std::nullopt;
  }
  const e2sm_rc_ctrl_hdr_format2_s& hdr_f2 = ctrl_hdr->ric_ctrl_hdr_formats.ctrl_hdr_format2();
  const e2sm_rc_ctrl_msg_format2_s& msg_f2 = ctrl_msg->ric_ctrl_msg_formats.ctrl_msg_format2();

  std::vector<action_request> actions;
  for (const auto& style : msg_f2.ric_ctrl_style_list) {
    auto service = indicated_services.find(style.indicated_ctrl_style_type);
    if (service == indicated_services.end()) {
      return std::nullopt;
    }
    for (const auto& action : style.ric_ctrl_action_list) {
      // Each action is a request of control header and message format 1 of its style, with the UE and the decision
      // of the header of the request.
      e2sm_ric_control_request sub_req;
      sub_req.service_model                = req.service_model;
      sub_req.ric_call_process_id_present  = false;
      sub_req.ric_ctrl_ack_request_present = req.ric_ctrl_ack_request_present;
      sub_req.ric_ctrl_ack_request         = req.ric_ctrl_ack_request;
      sub_req.ric_index                    = req.ric_index;

      auto& hdr_f1 = std::get<e2sm_rc_ctrl_hdr_s>(sub_req.request_ctrl_hdr).ric_ctrl_hdr_formats.set_ctrl_hdr_format1();
      hdr_f1.ric_style_type     = style.indicated_ctrl_style_type;
      hdr_f1.ric_ctrl_action_id = action.ric_ctrl_action_id;
      if (hdr_f2.ue_id_present) {
        hdr_f1.ue_id = hdr_f2.ue_id;
      }
      if (hdr_f2.ric_ctrl_decision_present) {
        hdr_f1.ric_ctrl_decision_present = true;
        hdr_f1.ric_ctrl_decision = hdr_f2.ric_ctrl_decision == e2sm_rc_ctrl_hdr_format2_s::ric_ctrl_decision_e_::accept
                                       ? e2sm_rc_ctrl_hdr_format1_s::ric_ctrl_decision_e_::accept
                                       : e2sm_rc_ctrl_hdr_format1_s::ric_ctrl_decision_e_::reject;
      }
      std::get<e2sm_rc_ctrl_msg_s>(sub_req.request_ctrl_msg).ric_ctrl_msg_formats.set_ctrl_msg_format1() =
          action.ran_p_list;
      actions.push_back({service->second, style.indicated_ctrl_style_type, action.ric_ctrl_action_id, sub_req});
    }
  }
  if (actions.empty()) {
    return std::nullopt;
  }
  return actions;
}

bool e2sm_rc_control_service_style_255::control_action_served(const e2sm_ric_control_request& req)
{
  auto actions = split(req);
  if (not actions.has_value()) {
    // A style that is not served is an action that is not served. The content check refuses the rest.
    const auto* ctrl_msg = std::get_if<e2sm_rc_ctrl_msg_s>(&req.request_ctrl_msg);
    if (ctrl_msg != nullptr and ctrl_msg->ric_ctrl_msg_formats.type().value ==
                                    e2sm_rc_ctrl_msg_s::ric_ctrl_msg_formats_c_::types_opts::ctrl_msg_format2) {
      for (const auto& style : ctrl_msg->ric_ctrl_msg_formats.ctrl_msg_format2().ric_ctrl_style_list) {
        if (indicated_services.count(style.indicated_ctrl_style_type) == 0) {
          return false;
        }
      }
    }
    return true;
  }
  return std::all_of(actions->begin(), actions->end(), [](const action_request& action) {
    return action.service->control_action_served(action.request);
  });
}

bool e2sm_rc_control_service_style_255::control_request_supported(const e2sm_ric_control_request& req)
{
  auto actions = split(req);
  if (not actions.has_value()) {
    return false;
  }
  for (const auto& action : *actions) {
    if (not action.service->control_action_served(action.request) or
        not action.service->control_request_supported(action.request)) {
      logger.info(
          "CONTROL style 255 refused: action {} of style {} is not served or invalid", action.action_id, action.style);
      return false;
    }
  }
  return true;
}

std::vector<uint32_t> e2sm_rc_control_service_style_255::indicated_styles(const e2sm_ric_control_request& req) const
{
  std::vector<uint32_t> styles;
  const auto*           ctrl_msg = std::get_if<e2sm_rc_ctrl_msg_s>(&req.request_ctrl_msg);
  if (ctrl_msg == nullptr or ctrl_msg->ric_ctrl_msg_formats.type().value !=
                                 e2sm_rc_ctrl_msg_s::ric_ctrl_msg_formats_c_::types_opts::ctrl_msg_format2) {
    return styles;
  }
  for (const auto& style : ctrl_msg->ric_ctrl_msg_formats.ctrl_msg_format2().ric_ctrl_style_list) {
    const auto type = static_cast<uint32_t>(style.indicated_ctrl_style_type);
    if (std::find(styles.begin(), styles.end(), type) == styles.end()) {
      styles.push_back(type);
    }
  }
  return styles;
}

namespace {

/// Adds the outcome of an action that took effect to control outcome format 2, if the action stated any parameter.
void add_action_outcome(e2sm_rc_ctrl_outcome_format2_s&  outcome,
                        int64_t                          style,
                        uint32_t                         action_id,
                        const e2sm_ric_control_response& action_response)
{
  if (not action_response.ric_ctrl_outcome_present) {
    return;
  }
  const auto* action_outcome = std::get_if<e2sm_rc_ctrl_outcome_s>(&action_response.ric_ctrl_outcome);
  if (action_outcome == nullptr or
      action_outcome->ric_ctrl_outcome_formats.type().value !=
          e2sm_rc_ctrl_outcome_s::ric_ctrl_outcome_formats_c_::types_opts::ctrl_outcome_format1) {
    return;
  }
  const auto& params = action_outcome->ric_ctrl_outcome_formats.ctrl_outcome_format1().ran_p_list;
  if (params.size() == 0) {
    // An item of control outcome format 2 lists at least one parameter.
    return;
  }
  e2sm_rc_ctrl_outcome_format2_ctrl_outcome_item_s item;
  item.ric_ctrl_action_id = action_id;
  for (const auto& param : params) {
    e2sm_rc_ctrl_outcome_format2_ranp_item_s value;
    value.ran_param_id    = param.ran_param_id;
    value.ran_param_value = param.ran_param_value;
    item.ran_p_list.push_back(value);
  }
  for (auto& entry : outcome.ric_ctrl_style_list) {
    if (entry.indicated_ctrl_style_type == style) {
      entry.ric_ctrl_outcome_list.push_back(item);
      return;
    }
  }
  e2sm_rc_ctrl_outcome_format2_style_item_s entry;
  entry.indicated_ctrl_style_type = style;
  entry.ric_ctrl_outcome_list.push_back(item);
  outcome.ric_ctrl_style_list.push_back(entry);
}

} // namespace

async_task<e2sm_ric_control_response>
e2sm_rc_control_service_style_255::execute_control_request(const e2sm_ric_control_request& req)
{
  auto actions = split(req);
  if (not actions.has_value()) {
    return launch_async([](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
      CORO_BEGIN(ctx);
      e2sm_ric_control_response ctrl_response;
      ctrl_response.success                 = false;
      ctrl_response.cause.set_ric_request() = cause_ric_request_e::options::ctrl_msg_invalid;
      CORO_RETURN(ctrl_response);
    });
  }

  return launch_async([this,
                       actions       = std::move(*actions),
                       i             = size_t{0},
                       response      = e2sm_ric_control_response{},
                       outcome       = e2sm_rc_ctrl_outcome_format2_s{},
                       task_response = e2sm_ric_control_response{}](
                          coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
    CORO_BEGIN(ctx);
    response.success = true;
    for (; i != actions.size(); ++i) {
      CORO_AWAIT_VALUE(task_response, actions[i].service->execute_control_request(actions[i].request));
      if (not task_response.success) {
        logger.info("CONTROL style 255: action {} of style {} failed, the actions after it are not executed",
                    actions[i].action_id,
                    actions[i].style);
        response.success = false;
        response.cause   = task_response.cause;
        response.detail  = task_response.detail;
        break;
      }
      if (task_response.applied_slot.has_value()) {
        response.applied_slot = task_response.applied_slot;
      }
      add_action_outcome(outcome, actions[i].style, actions[i].action_id, task_response);
    }
    if (outcome.ric_ctrl_style_list.size() != 0) {
      response.ric_ctrl_outcome_present = true;
      std::get<e2sm_rc_ctrl_outcome_s>(response.ric_ctrl_outcome).ric_ctrl_outcome_formats.set_ctrl_outcome_format2() =
          outcome;
    }
    CORO_RETURN(response);
  });
}
