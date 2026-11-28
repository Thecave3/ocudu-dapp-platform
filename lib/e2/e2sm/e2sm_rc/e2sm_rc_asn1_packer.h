// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/byte_buffer.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/e2ap/e2ap.h"
#include "ocudu/asn1/e2ap/e2ap_pdu_contents.h"
#include "ocudu/asn1/e2sm/e2sm.h"
#include "ocudu/e2/e2sm/e2sm.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include <map>
#include <vector>

namespace ocudu {

class e2sm_rc_asn1_packer : public e2sm_handler
{
public:
  static const std::string short_name;
  static const std::string oid;
  static const std::string func_description;
  static const uint32_t    ran_func_id;
  static const uint32_t    revision;
  e2sm_rc_asn1_packer();
  /// Receive populated ASN1 struct that needs to be unpacked and forwarded.
  e2sm_action_definition   handle_packed_e2sm_action_definition(const ocudu::byte_buffer& action_definition) override;
  e2sm_ric_control_request handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req) override;
  e2_ric_control_response  pack_ric_control_response(const e2sm_ric_control_response& e2sm_response) override;

  e2sm_event_trigger_definition
  handle_packed_event_trigger_definition(const ocudu::byte_buffer& event_trigger_definition) override;

  asn1::unbounded_octstring<true> pack_ran_function_description() override;

  bool add_e2sm_control_service(e2sm_control_service* control_service);

  /// Adds a REPORT style and the event trigger style that it supports to the RAN function definition.
  void add_report_style(const asn1::e2sm::ran_function_definition_report_item_s&              report_style,
                        const asn1::e2sm::ran_function_definition_event_trigger_style_item_s& event_trigger_style);

  /// Adds a QUERY style to the RAN function definition.
  void add_query_style(const asn1::e2sm::ran_function_definition_query_item_s& query_style);

  /// \brief Sets the core of the REPORT services.
  ///
  /// Its REPORT styles, their event trigger styles, its call process types and its QUERY styles join the RAN function
  /// definition.
  void set_report_core(std::shared_ptr<ran_functions::ran_function_core> core);

private:
  ocudulog::basic_logger&                           logger;
  std::shared_ptr<ran_functions::ran_function_core> report_core;
  std::map<uint32_t, e2sm_control_service*>         control_services;
  /// REPORT styles and event trigger styles that the RAN function definition advertises.
  std::vector<asn1::e2sm::ran_function_definition_report_item_s>              report_styles;
  std::vector<asn1::e2sm::ran_function_definition_event_trigger_style_item_s> event_trigger_styles;
  /// Call process types of the event trigger of REPORT style 2.
  std::vector<asn1::e2sm::ran_function_definition_event_trigger_call_process_item_s> call_process_types;
  /// QUERY styles that the RAN function definition advertises.
  std::vector<asn1::e2sm::ran_function_definition_query_item_s> query_styles;
};
} // namespace ocudu
