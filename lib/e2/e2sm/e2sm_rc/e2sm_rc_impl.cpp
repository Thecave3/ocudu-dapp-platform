// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_impl.h"
#include "e2sm_rc_control_service_impl.h"
#include "e2sm_rc_node_info_report.h"
#include "e2sm_rc_query.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm_core_adapter.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

e2sm_rc_impl::e2sm_rc_impl(ocudulog::basic_logger& logger_, e2sm_handler& e2sm_packer_) :
  logger(logger_), e2sm_packer(e2sm_packer_)
{
}

bool e2sm_rc_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action)
{
  // TODO implement
  logger.debug("No action supported");
  return false;
}

e2sm_handler& e2sm_rc_impl::get_e2sm_packer()
{
  return e2sm_packer;
}

std::unique_ptr<e2sm_report_service> e2sm_rc_impl::get_e2sm_report_service(const ocudu::byte_buffer& action_definition)
{
  // TODO implement
  return nullptr;
}

bool e2sm_rc_impl::add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service)
{
  control_services.emplace(control_service->get_style_type(), std::move(control_service));
  return true;
}

e2sm_control_service* e2sm_rc_impl::get_e2sm_control_service(const e2sm_ric_control_request& request)
{
  const e2sm_rc_ctrl_hdr_s& ctrl_hdr = std::get<e2sm_rc_ctrl_hdr_s>(request.request_ctrl_hdr);

  int64_t ric_style_type = 0;
  if (ctrl_hdr.ric_ctrl_hdr_formats.type().value ==
      e2sm_rc_ctrl_hdr_s::ric_ctrl_hdr_formats_c_::types_opts::ctrl_hdr_format1) {
    e2sm_rc_ctrl_hdr_format1_s ctrl_hdr_format1 = ctrl_hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1();
    ric_style_type                              = ctrl_hdr_format1.ric_style_type;
  } else if (ctrl_hdr.ric_ctrl_hdr_formats.type().value ==
             e2sm_rc_ctrl_hdr_s::ric_ctrl_hdr_formats_c_::types_opts::ctrl_hdr_format2) {
    ric_style_type = 255;
  } else if (ctrl_hdr.ric_ctrl_hdr_formats.type().value ==
             e2sm_rc_ctrl_hdr_s::ric_ctrl_hdr_formats_c_::types_opts::ctrl_hdr_format3) {
    e2sm_rc_ctrl_hdr_format3_s ctrl_hdr_format3 = ctrl_hdr.ric_ctrl_hdr_formats.ctrl_hdr_format3();
    ric_style_type                              = ctrl_hdr_format3.ric_style_type;
  } else {
    logger.error("RIC control header format not supported");
    return nullptr;
  }

  if (control_services.find(ric_style_type) != control_services.end()) {
    return control_services.at(ric_style_type).get();
  }
  return nullptr;
}

void e2sm_rc_impl::set_report_core(std::shared_ptr<ran_functions::ran_function_core> core, task_executor& e2_exec)
{
  report_core = std::move(core);
  report_exec = &e2_exec;
}

void e2sm_rc_impl::set_node_info_source(std::shared_ptr<e2sm_rc_node_info_source> source, task_executor& exec)
{
  node_info      = std::move(source);
  node_info_exec = &exec;
}

bool e2sm_rc_impl::action_supported(const ric_action_to_be_setup_item_s& ric_action,
                                    const ocudu::byte_buffer&            event_trigger_definition)
{
  if (ric_action.ric_action_type == ric_action_type_e::report and report_core != nullptr) {
    // REPORT styles 1, 2, 4 and 5: the core decides.
    const std::vector<uint8_t> trigger(event_trigger_definition.begin(), event_trigger_definition.end());
    const std::vector<uint8_t> action(ric_action.ric_action_definition.begin(), ric_action.ric_action_definition.end());
    ran_functions::subscription_request request;
    request.event_trigger     = trigger;
    request.action_definition = action;
    std::string detail;
    if (not action.empty() and report_core->check(request, &detail) == ran_functions::refusal::none) {
      return true;
    }
    if (node_info == nullptr) {
      logger.info("E2SM-RC: REPORT action {} not admitted: {}", ric_action.ric_action_id, detail);
    }
  }
  // REPORT style 3, E2 Node Information.
  if (node_info != nullptr and ric_action.ric_action_type == ric_action_type_e::report) {
    std::string detail;
    auto        action_definition =
        byte_buffer::create(ric_action.ric_action_definition.begin(), ric_action.ric_action_definition.end());
    auto triggers = e2sm_rc_read_node_info_event_trigger(event_trigger_definition, detail);
    if (action_definition.has_value() and triggers.has_value() and
        e2sm_rc_read_node_info_action_definition(action_definition.value(), std::move(*triggers), detail).has_value()) {
      return true;
    }
    logger.info("E2SM-RC: action {} not admitted: {}", ric_action.ric_action_id, detail);
  }
  return action_supported(ric_action);
}

std::unique_ptr<e2sm_report_service>
e2sm_rc_impl::get_e2sm_report_service(const ocudu::byte_buffer& action_definition,
                                      const ocudu::byte_buffer& event_trigger_definition)
{
  if (report_core != nullptr) {
    const std::vector<uint8_t>          trigger(event_trigger_definition.begin(), event_trigger_definition.end());
    const std::vector<uint8_t>          action(action_definition.begin(), action_definition.end());
    ran_functions::subscription_request request;
    request.event_trigger     = trigger;
    request.action_definition = action;
    if (report_core->check(request) == ran_functions::refusal::none) {
      return create_e2sm_core_report_service(
          logger, report_core, *report_exec, event_trigger_definition, action_definition);
    }
  }
  if (node_info != nullptr) {
    std::string detail;
    auto        triggers = e2sm_rc_read_node_info_event_trigger(event_trigger_definition, detail);
    if (triggers.has_value()) {
      auto request = e2sm_rc_read_node_info_action_definition(action_definition, std::move(*triggers), detail);
      if (request.has_value()) {
        return create_e2sm_rc_node_info_report_service(node_info, *node_info_exec, std::move(*request));
      }
    }
  }
  return get_e2sm_report_service(action_definition);
}

bool e2sm_rc_impl::serves_queries() const
{
  return (node_info != nullptr and node_info_query) or
         (report_core != nullptr and not report_core->definition().query_styles.empty());
}

void e2sm_rc_impl::handle_ric_query(span<const uint8_t>   header,
                                    span<const uint8_t>   definition,
                                    e2sm_query_completion on_answer)
{
  const auto to_e2 = [](ran_functions::query_answer answer) {
    e2sm_query_answer result;
    result.success = answer.cause == ran_functions::query_refusal::none;
    result.outcome = std::move(answer.outcome);
    result.detail  = std::move(answer.detail);
    if (not result.success) {
      result.cause = e2sm_rc_query_failure_cause(answer.cause);
    }
    return result;
  };
  ran_functions::query_request request;
  request.header     = header;
  request.definition = definition;

  std::string detail;
  const auto  query_header = e2sm_rc_read_query_header(header, detail);
  if (not query_header.has_value()) {
    ran_functions::query_answer refusal;
    refusal.cause  = ran_functions::query_refusal::invalid_request;
    refusal.detail = detail;
    on_answer(to_e2(std::move(refusal)));
    return;
  }
  const int64_t style = query_header->ric_style_type;
  if (style == e2sm_rc_query_style_node_info and node_info != nullptr and node_info_query) {
    on_answer(to_e2(e2sm_rc_answer_node_info_query(request, node_info->cells())));
    return;
  }
  if (report_core != nullptr) {
    const auto& styles = report_core->definition().query_styles;
    if (std::find(styles.begin(), styles.end(), style) != styles.end()) {
      report_core->query(request, [on_answer = std::move(on_answer), to_e2](ran_functions::query_answer answer) {
        on_answer(to_e2(std::move(answer)));
      });
      return;
    }
  }
  ran_functions::query_answer refusal;
  refusal.cause  = ran_functions::query_refusal::style_not_supported;
  refusal.detail = "QUERY style " + std::to_string(style) + " is not served";
  on_answer(to_e2(std::move(refusal)));
}
