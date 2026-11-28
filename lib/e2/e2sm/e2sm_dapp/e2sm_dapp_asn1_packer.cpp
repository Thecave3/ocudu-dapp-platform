// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_dapp_asn1_packer.h"
#include "ocudu/e2/e2ap_config.h"
#include "ocudu/ran/bcd_helper.h"
#include <ctime>

using namespace asn1::e2ap;
using namespace asn1::e2sm_dapp;
using namespace ocudu;

const std::string e2sm_dapp_asn1_packer::short_name       = "E2SM-DAPP";
const std::string e2sm_dapp_asn1_packer::oid              = "1.3.6.1.4.1.53148.1.1.255.3";
const std::string e2sm_dapp_asn1_packer::func_description = "DAPP Service Model for E2/E3 bridge";
const uint32_t    e2sm_dapp_asn1_packer::ran_func_id      = 255;
const uint32_t    e2sm_dapp_asn1_packer::revision         = 1;

// The xApp frameworks of the service model select the styles by these names.
const std::string e2sm_dapp_asn1_packer::report_style_1_name = "DAPP-E3-DATA-REPORT";
const std::string e2sm_dapp_asn1_packer::report_style_2_name = "DAPP-E3-SUBSCRIPTION-MAP";
const std::string e2sm_dapp_asn1_packer::ctrl_style_1_name   = "DAPP-CONTROL-STYLE-1";

/// Largest RAN function revision, as per O-RAN.WG3.TS.E2AP, Section 9.2.24.
static constexpr uint16_t max_ran_function_revision = 4095;

/// Type of a gNB and of a gNB-DU in the indication header. The grammar leaves the values to the node.
static constexpr uint8_t node_type_gnb    = 2;
static constexpr uint8_t node_type_gnb_du = 7;

template <class T>
static bool pack_element(byte_buffer& out, const T& element)
{
  out.clear();
  asn1::bit_ref bref(out);
  return element.pack(bref) == asn1::OCUDUASN_SUCCESS;
}

e2sm_dapp_node_id ocudu::make_e2sm_dapp_node_id(const e2ap_config& cfg)
{
  e2sm_dapp_node_id node;
  node.node_type    = cfg.gnb_du_id.has_value() ? node_type_gnb_du : node_type_gnb;
  uint32_t plmn_bcd = bcd_helper::plmn_string_to_bcd(cfg.plmn);
  node.plmn_id      = {
      static_cast<uint8_t>(plmn_bcd >> 16U), static_cast<uint8_t>(plmn_bcd >> 8U), static_cast<uint8_t>(plmn_bcd)};
  node.nb_id = cfg.gnb_id.id;
  // A gNB-DU identifier that the 32 bits of the header cannot hold is left out.
  if (cfg.gnb_du_id.has_value() and static_cast<uint64_t>(cfg.gnb_du_id.value()) <= max_e2sm_dapp_id) {
    node.cu_du_id = static_cast<uint64_t>(cfg.gnb_du_id.value());
  }
  return node;
}

int64_t ocudu::e2sm_dapp_realtime_ns()
{
  timespec ts = {};
  ::clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

e2sm_dapp_asn1_packer::e2sm_dapp_asn1_packer(e2sm_dapp_e3_bridge& bridge_) :
  logger(ocudulog::fetch_basic_logger("E2SM-DAPP")), bridge(bridge_), current_revision(revision)
{
}

void e2sm_dapp_asn1_packer::advance_revision()
{
  current_revision = current_revision >= max_ran_function_revision ? revision : current_revision + 1;
}

std::optional<int64_t> e2sm_dapp_asn1_packer::unpack_report_style(const byte_buffer& action_definition)
{
  e2sm_dapp_action_definition_s action_def;
  asn1::cbit_ref                bref(action_definition);
  if (action_definition.empty() or action_def.unpack(bref) != asn1::OCUDUASN_SUCCESS) {
    return std::nullopt;
  }
  return action_def.ric_style_type;
}

e2sm_action_definition e2sm_dapp_asn1_packer::handle_packed_e2sm_action_definition(const byte_buffer& action_definition)
{
  // The action definition of E2SM-DAPP only selects a report style. See unpack_report_style().
  e2sm_action_definition action_def = {};
  action_def.service_model          = e2sm_service_model_t::DAPP;
  return action_def;
}

e2sm_event_trigger_definition
e2sm_dapp_asn1_packer::handle_packed_event_trigger_definition(const byte_buffer& event_trigger_definition)
{
  e2sm_event_trigger_definition trigger = {};
  trigger.ric_service_type              = e2sm_event_trigger_definition::UNKNOWN;
  trigger.report_period                 = 0;

  // An xApp may leave the trigger empty, since its only format has no content.
  if (not event_trigger_definition.empty()) {
    e2sm_dapp_event_trigger_s asn1_trigger;
    asn1::cbit_ref            bref(event_trigger_definition);
    if (asn1_trigger.unpack(bref) != asn1::OCUDUASN_SUCCESS) {
      logger.error("Failed to unpack E2SM-DAPP Event Trigger Definition");
      return trigger;
    }
  }
  trigger.ric_service_type = e2sm_event_trigger_definition::REPORT;
  trigger.event_driven     = true;
  return trigger;
}

e2sm_ric_control_request
e2sm_dapp_asn1_packer::handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req)
{
  e2sm_ric_control_request request = {};
  request.service_model            = e2sm_service_model_t::DAPP;
  // E2SM-DAPP serves no call process: the RIC Control procedure refuses a control that carries a RIC Call Process ID
  // before it gets here.
  request.ric_call_process_id_present  = false;
  request.ric_ctrl_ack_request_present = req->ric_ctrl_ack_request_present;
  request.ric_ctrl_ack_request         = true;
  if (request.ric_ctrl_ack_request_present) {
    request.ric_ctrl_ack_request = req->ric_ctrl_ack_request.value == ric_ctrl_ack_request_e::ack;
  }

  // A header or message that does not decode leaves its alternative of another service model, which the control
  // service refuses.
  e2sm_dapp_ctrl_hdr_s ctrl_hdr;
  asn1::cbit_ref       hdr_bref(req->ric_ctrl_hdr);
  if (ctrl_hdr.unpack(hdr_bref) != asn1::OCUDUASN_SUCCESS) {
    logger.error("Failed to unpack E2SM-DAPP Control Header");
    return request;
  }
  request.request_ctrl_hdr = ctrl_hdr;

  e2sm_dapp_ctrl_msg_s ctrl_msg;
  asn1::cbit_ref       msg_bref(req->ric_ctrl_msg);
  if (ctrl_msg.unpack(msg_bref) != asn1::OCUDUASN_SUCCESS) {
    logger.error("Failed to unpack E2SM-DAPP Control Message");
    return request;
  }
  request.request_ctrl_msg = std::move(ctrl_msg);
  return request;
}

e2_ric_control_response e2sm_dapp_asn1_packer::pack_ric_control_response(const e2sm_ric_control_response& e2sm_response)
{
  e2_ric_control_response response = {};
  response.success                 = e2sm_response.success;

  byte_buffer outcome;
  bool        outcome_packed = false;
  if (e2sm_response.ric_ctrl_outcome_present) {
    const auto* ctrl_outcome = std::get_if<e2sm_dapp_ctrl_outcome_s>(&e2sm_response.ric_ctrl_outcome);
    if (ctrl_outcome == nullptr) {
      logger.error("The E2SM-DAPP control response holds no outcome of its own service model");
    } else if (not pack_element(outcome, *ctrl_outcome)) {
      logger.error("Failed to pack E2SM-DAPP Control Outcome");
    } else {
      outcome_packed = true;
    }
  }

  if (response.success) {
    if (outcome_packed) {
      response.ack->ric_ctrl_outcome_present = true;
      response.ack->ric_ctrl_outcome         = std::move(outcome);
    }
  } else {
    if (outcome_packed) {
      response.failure->ric_ctrl_outcome_present = true;
      response.failure->ric_ctrl_outcome         = std::move(outcome);
    }
    response.failure->cause = e2sm_response.cause;
  }
  return response;
}

void e2sm_dapp_asn1_packer::fill_subscription_list(dapp_e3_subscription_list_l&                  list,
                                                   const std::vector<e2sm_dapp_e3_subscription>& subscriptions)
{
  list.resize(0);
  for (const e2sm_dapp_e3_subscription& sub : subscriptions) {
    // An item needs one function at least, and the list takes 256 dApps of 64 functions each.
    if (sub.ran_function_ids.empty()) {
      continue;
    }
    if (list.size() == maxnoof_dapps) {
      break;
    }
    list.resize(list.size() + 1);
    dapp_e3_subscription_item_s& item = list[list.size() - 1];
    item.dapp_id                      = sub.dapp_id;
    item.subscribed_e3_ran_functions.resize(
        std::min<size_t>(sub.ran_function_ids.size(), maxnoof_subscribed_e3_ran_functions));
    for (unsigned i = 0, e = item.subscribed_e3_ran_functions.size(); i != e; ++i) {
      item.subscribed_e3_ran_functions[i] = sub.ran_function_ids[i];
    }
  }
}

e2sm_dapp_ran_function_definition_s
e2sm_dapp_asn1_packer::make_ran_function_definition(const std::vector<e2sm_dapp_e3_subscription>& subscriptions)
{
  e2sm_dapp_ran_function_definition_s def;
  def.ran_function_name.ran_function_short_name.from_string(short_name);
  def.ran_function_name.ran_function_e2sm_o_id.from_string(oid);
  def.ran_function_name.ran_function_description.from_string(func_description);

  // The grammar has one event trigger format without content, which the section announces.
  def.ran_function_definition_event_trigger_present = true;

  dapp_e3_subscription_list_l map;
  fill_subscription_list(map, subscriptions);
  // An empty map is left out, since some decoders of the definition refuse an empty list.
  bool map_present = map.size() != 0;

  def.ran_function_definition_report_present = true;
  auto& report_styles                        = def.ran_function_definition_report.ric_report_style_list;
  report_styles.resize(2);
  report_styles[0].ric_report_style_type = static_cast<int64_t>(e2sm_dapp_report_style::e3_data_report);
  report_styles[0].ric_report_style_name.from_string(report_style_1_name);
  report_styles[0].ric_ind_hdr_format_type       = 1;
  report_styles[0].ric_ind_msg_format_type       = 1;
  report_styles[0].dapp_e3_subscriptions_present = map_present;
  report_styles[0].dapp_e3_subscriptions         = map;
  report_styles[1].ric_report_style_type         = static_cast<int64_t>(e2sm_dapp_report_style::e3_subscription_map);
  report_styles[1].ric_report_style_name.from_string(report_style_2_name);
  report_styles[1].ric_ind_hdr_format_type = 2;
  report_styles[1].ric_ind_msg_format_type = 2;

  def.ran_function_definition_ctrl_present = true;
  auto& ctrl_styles                        = def.ran_function_definition_ctrl.ric_ctrl_style_list;
  ctrl_styles.resize(1);
  ctrl_styles[0].ric_ctrl_style_type = 1;
  ctrl_styles[0].ric_ctrl_style_name.from_string(ctrl_style_1_name);
  ctrl_styles[0].ric_ctrl_hdr_format_type      = 1;
  ctrl_styles[0].ric_ctrl_msg_format_type      = 1;
  ctrl_styles[0].ric_ctrl_outcome_format_type  = 1;
  ctrl_styles[0].dapp_e3_subscriptions_present = map_present;
  ctrl_styles[0].dapp_e3_subscriptions         = map;
  return def;
}

asn1::unbounded_octstring<true> e2sm_dapp_asn1_packer::pack_ran_function_description()
{
  e2sm_dapp_ran_function_definition_s def = make_ran_function_definition(bridge.get_dapp_subscriptions());
  byte_buffer                         buf;
  if (not pack_element(buf, def)) {
    logger.error("Failed to pack E2SM-DAPP RAN Function Description");
    return {};
  }
  return asn1::unbounded_octstring<true>{std::move(buf)};
}

template <class Hdr>
static void fill_node_and_timestamp(Hdr& hdr, const e2sm_dapp_node_id& node, int64_t timestamp_ns)
{
  hdr.node_type    = node.node_type;
  hdr.node_plmn_id = node.plmn_id;
  hdr.node_nb_id   = node.nb_id;
  if (node.cu_du_id.has_value()) {
    hdr.node_cu_du_id_present = true;
    hdr.node_cu_du_id         = node.cu_du_id.value();
  }
  hdr.timestamp_present = true;
  hdr.timestamp         = timestamp_ns;
}

bool e2sm_dapp_asn1_packer::pack_e3_data_report(byte_buffer&               ind_hdr,
                                                byte_buffer&               ind_msg,
                                                const e2sm_dapp_node_id&   node,
                                                const e2sm_dapp_e3_report& report,
                                                int64_t                    timestamp_ns)
{
  e2sm_dapp_ind_hdr_s          hdr;
  e2sm_dapp_ind_hdr_format1_s& hdr_f1 = hdr.ric_ind_hdr_formats.set_ind_hdr_format1();
  hdr_f1.ran_function_id              = report.ran_function_id;
  hdr_f1.dapp_id                      = report.dapp_id;
  fill_node_and_timestamp(hdr_f1, node, timestamp_ns);
  if (report.sequence_id.has_value()) {
    hdr_f1.sequence_id_present = true;
    hdr_f1.sequence_id         = report.sequence_id.value();
  }

  e2sm_dapp_ind_msg_s          msg;
  e2sm_dapp_ind_msg_format1_s& msg_f1 = msg.ric_ind_msg_formats.set_ind_msg_format1();
  // data-size always repeats the octet count, which a receiver may read in place of the length of the string.
  msg_f1.data_size = static_cast<uint16_t>(report.data.size());
  msg_f1.data.assign(report.data.begin(), report.data.end());

  return pack_element(ind_hdr, hdr) and pack_element(ind_msg, msg);
}

bool e2sm_dapp_asn1_packer::pack_e3_subscription_map(byte_buffer&                                  ind_hdr,
                                                     byte_buffer&                                  ind_msg,
                                                     const e2sm_dapp_node_id&                      node,
                                                     const std::vector<e2sm_dapp_e3_subscription>& subscriptions,
                                                     int64_t                                       timestamp_ns)
{
  e2sm_dapp_ind_hdr_s hdr;
  fill_node_and_timestamp(hdr.ric_ind_hdr_formats.set_ind_hdr_format2(), node, timestamp_ns);

  e2sm_dapp_ind_msg_s msg;
  fill_subscription_list(msg.ric_ind_msg_formats.set_ind_msg_format2().dapp_e3_subscriptions, subscriptions);

  return pack_element(ind_hdr, hdr) and pack_element(ind_msg, msg);
}
