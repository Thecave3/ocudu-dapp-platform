// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_kpm_asn1_packer.h"
#include "ocudu/e2/e2sm/e2sm_core_adapter.h"
#include "ocudu/ocudulog/ocudulog.h"

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

// The IEs are generated from the E2SM v05.00 (2024) release, whose E2SM-KPM ASN.1 module header reads
// "{... oran(53148) e2(1) version2(2) e2sm(2) e2sm-KPMMON-IEs(2)}".
const std::string e2sm_kpm_asn1_packer::short_name       = "ORAN-E2SM-KPM";
const std::string e2sm_kpm_asn1_packer::oid              = "1.3.6.1.4.1.53148.1.2.2.2";
const std::string e2sm_kpm_asn1_packer::func_description = "KPM Monitor";
const uint32_t    e2sm_kpm_asn1_packer::ran_func_id      = 2;
const uint32_t    e2sm_kpm_asn1_packer::revision         = 0;

e2sm_kpm_asn1_packer::e2sm_kpm_asn1_packer(e2sm_kpm_meas_provider& meas_provider_) : meas_provider(meas_provider_) {}

e2sm_action_definition
e2sm_kpm_asn1_packer::handle_packed_e2sm_action_definition(const ocudu::byte_buffer& action_definition)
{
  e2sm_action_definition action_def;
  asn1::cbit_ref         bref(action_definition);
  action_def.service_model = e2sm_service_model_t::KPM;
  if (asn1::unpack(std::get<e2sm_kpm_action_definition_s>(action_def.action_definition), bref) !=
      asn1::OCUDUASN_SUCCESS) {
    ocudulog::fetch_basic_logger("E2SM-KPM").info("Failed to unpack E2SM-KPM Action Definition");
    action_def.service_model = e2sm_service_model_t::UNKNOWN_SM;
  }
  return action_def;
}

e2sm_ric_control_request
e2sm_kpm_asn1_packer::handle_packed_ric_control_request(const asn1::e2ap::ric_ctrl_request_s& req)
{
  ocudulog::fetch_basic_logger("E2SM-KPM").info("E2SM-KPM serves no RIC control");
  e2sm_ric_control_request control_request = {};
  return control_request;
}

e2_ric_control_response e2sm_kpm_asn1_packer::pack_ric_control_response(const e2sm_ric_control_response& e2sm_response)
{
  ocudulog::fetch_basic_logger("E2SM-KPM").info("E2SM-KPM serves no RIC control");
  e2_ric_control_response control_response = {};
  return control_response;
}

e2sm_event_trigger_definition
e2sm_kpm_asn1_packer::handle_packed_event_trigger_definition(const ocudu::byte_buffer& event_trigger_definition)
{
  e2sm_event_trigger_definition       e2sm_event_trigger_def;
  e2sm_kpm_event_trigger_definition_s e2sm_kpm_event_trigger_def;
  asn1::cbit_ref                      bref(event_trigger_definition);
  e2sm_event_trigger_def.ric_service_type = e2sm_event_trigger_definition::e2sm_ric_service_type_t::UNKNOWN;
  e2sm_event_trigger_def.report_period    = 0;
  if (asn1::unpack(e2sm_kpm_event_trigger_def, bref) != asn1::OCUDUASN_SUCCESS) {
    ocudulog::fetch_basic_logger("E2SM-KPM").info("Failed to unpack E2SM-KPM Event Trigger Definition");
    return e2sm_event_trigger_def;
  }
  // Only event_definition_format1 carries a report period.
  if (e2sm_kpm_event_trigger_def.event_definition_formats.type() !=
      e2sm_kpm_event_trigger_definition_s::event_definition_formats_c_::types::event_definition_format1) {
    ocudulog::fetch_basic_logger("E2SM-KPM").info("Unsupported E2SM-KPM Event Trigger Definition format");
    return e2sm_event_trigger_def;
  }

  e2sm_event_trigger_def.ric_service_type = e2sm_event_trigger_definition::e2sm_ric_service_type_t::REPORT;
  e2sm_event_trigger_def.report_period =
      e2sm_kpm_event_trigger_def.event_definition_formats.event_definition_format1().report_period;

  return e2sm_event_trigger_def;
}

asn1::unbounded_octstring<true> e2sm_kpm_asn1_packer::pack_ran_function_description()
{
  e2sm_kpm_ra_nfunction_description_s ran_function_desc;
  // Add ran_function_name item.
  ran_function_desc.ran_function_name.ran_function_short_name.resize(short_name.size());
  ran_function_desc.ran_function_name.ran_function_e2sm_o_id.resize(oid.size());
  ran_function_desc.ran_function_name.ran_function_description.resize(func_description.size());

  ran_function_desc.ran_function_name.ran_function_short_name.from_string(short_name);
  ran_function_desc.ran_function_name.ran_function_e2sm_o_id.from_string(oid);
  ran_function_desc.ran_function_name.ran_function_description.from_string(func_description);
  // Add ric_event_trigger_style item.
  ric_event_trigger_style_item_s ric_event_trigger_style_item;
  ric_event_trigger_style_item.ric_event_trigger_style_type = 1;
  ric_event_trigger_style_item.ric_event_trigger_style_name.from_string("Periodic Report");
  ric_event_trigger_style_item.ric_event_trigger_format_type = 1;
  ran_function_desc.ric_event_trigger_style_list.push_back(ric_event_trigger_style_item);

  // Addd Report Service Style Types, see O-RAN.WG3.E2SM-KPM-R003-v03.00.
  ric_report_style_item_s ric_report_style_item;

  std::vector<std::string> supported_e2_level_metrics = meas_provider.get_supported_metric_names(E2_NODE_LEVEL);
  std::vector<std::string> supported_ue_level_metrics = meas_provider.get_supported_metric_names(UE_LEVEL);

  if (!supported_e2_level_metrics.empty()) {
    // RIC Report Style Type 1.
    ric_report_style_item.ric_report_style_type = 1;
    ric_report_style_item.ric_report_style_name.from_string("E2 Node Measurement");
    ric_report_style_item.ric_action_format_type  = 1;
    ric_report_style_item.ric_ind_hdr_format_type = 1;
    ric_report_style_item.ric_ind_msg_format_type = 1;
    ric_report_style_item.meas_info_action_list.clear();
    for (const auto& metric : supported_e2_level_metrics) {
      meas_info_action_item_s meas_info_action_item;
      meas_info_action_item.meas_name.from_string(metric);
      meas_info_action_item.meas_id_present = false;
      // A distribution is advertised with the bins that the node counts.
      if (const bin_range_definition_s* bins = meas_provider.get_bin_range_definition(metric)) {
        meas_info_action_item.bin_range_def = asn1::copy_ptr<bin_range_definition_s>(new bin_range_definition_s(*bins));
      }
      ric_report_style_item.meas_info_action_list.push_back(meas_info_action_item);
    }
    ran_function_desc.ric_report_style_list.push_back(ric_report_style_item);
  }

  if (!supported_ue_level_metrics.empty()) {
    // RIC Report Style Type 2.
    ric_report_style_item.ric_report_style_type = 2;
    ric_report_style_item.ric_report_style_name.from_string("E2 Node Measurement for a single UE");
    ric_report_style_item.ric_action_format_type  = 2;
    ric_report_style_item.ric_ind_hdr_format_type = 1;
    ric_report_style_item.ric_ind_msg_format_type = 1;
    ric_report_style_item.meas_info_action_list.clear();
    for (const auto& metric : supported_ue_level_metrics) {
      meas_info_action_item_s meas_info_action_item;
      meas_info_action_item.meas_name.from_string(metric);
      meas_info_action_item.meas_id_present = false;
      // A distribution is advertised with the bins that the node counts.
      if (const bin_range_definition_s* bins = meas_provider.get_bin_range_definition(metric)) {
        meas_info_action_item.bin_range_def = asn1::copy_ptr<bin_range_definition_s>(new bin_range_definition_s(*bins));
      }
      ric_report_style_item.meas_info_action_list.push_back(meas_info_action_item);
    }
    ran_function_desc.ric_report_style_list.push_back(ric_report_style_item);

    // RIC Report Style Type 3.
    ric_report_style_item.ric_report_style_type = 3;
    ric_report_style_item.ric_report_style_name.from_string("Condition-based, UE-level E2 Node Measurement");
    ric_report_style_item.ric_action_format_type  = 3;
    ric_report_style_item.ric_ind_hdr_format_type = 1;
    ric_report_style_item.ric_ind_msg_format_type = 2;
    ric_report_style_item.meas_info_action_list.clear();
    for (const auto& metric : supported_ue_level_metrics) {
      meas_info_action_item_s meas_info_action_item;
      meas_info_action_item.meas_name.from_string(metric);
      meas_info_action_item.meas_id_present = false;
      // A distribution is advertised with the bins that the node counts.
      if (const bin_range_definition_s* bins = meas_provider.get_bin_range_definition(metric)) {
        meas_info_action_item.bin_range_def = asn1::copy_ptr<bin_range_definition_s>(new bin_range_definition_s(*bins));
      }
      ric_report_style_item.meas_info_action_list.push_back(meas_info_action_item);
    }
    ran_function_desc.ric_report_style_list.push_back(ric_report_style_item);

    // RIC Report Style Type 4.
    ric_report_style_item.ric_report_style_type = 4;
    ric_report_style_item.ric_report_style_name.from_string("Common Condition-based, UE-level Measurement");
    ric_report_style_item.ric_action_format_type  = 4;
    ric_report_style_item.ric_ind_hdr_format_type = 1;
    ric_report_style_item.ric_ind_msg_format_type = 3;
    ric_report_style_item.meas_info_action_list.clear();
    for (const auto& metric : supported_ue_level_metrics) {
      meas_info_action_item_s meas_info_action_item;
      meas_info_action_item.meas_name.from_string(metric);
      meas_info_action_item.meas_id_present = false;
      // A distribution is advertised with the bins that the node counts.
      if (const bin_range_definition_s* bins = meas_provider.get_bin_range_definition(metric)) {
        meas_info_action_item.bin_range_def = asn1::copy_ptr<bin_range_definition_s>(new bin_range_definition_s(*bins));
      }
      ric_report_style_item.meas_info_action_list.push_back(meas_info_action_item);
    }
    ran_function_desc.ric_report_style_list.push_back(ric_report_style_item);

    // RIC Report Style Type 5.
    ric_report_style_item.ric_report_style_type = 5;
    ric_report_style_item.ric_report_style_name.from_string("E2 Node Measurement for multiple UEs");
    ric_report_style_item.ric_action_format_type  = 5;
    ric_report_style_item.ric_ind_hdr_format_type = 1;
    ric_report_style_item.ric_ind_msg_format_type = 3;
    ric_report_style_item.meas_info_action_list.clear();
    for (const auto& metric : supported_ue_level_metrics) {
      meas_info_action_item_s meas_info_action_item;
      meas_info_action_item.meas_name.from_string(metric);
      meas_info_action_item.meas_id_present = false;
      // A distribution is advertised with the bins that the node counts.
      if (const bin_range_definition_s* bins = meas_provider.get_bin_range_definition(metric)) {
        meas_info_action_item.bin_range_def = asn1::copy_ptr<bin_range_definition_s>(new bin_range_definition_s(*bins));
      }
      ric_report_style_item.meas_info_action_list.push_back(meas_info_action_item);
    }
    ran_function_desc.ric_report_style_list.push_back(ric_report_style_item);
  }

  ocudu::byte_buffer buf;
  asn1::bit_ref      bref(buf);
  if (asn1::pack(bref, ran_function_desc) != asn1::OCUDUASN_SUCCESS) {
    ocudulog::fetch_basic_logger("E2SM-KPM").error("Failed to pack E2SM-KPM RAN Function Description");
    asn1::unbounded_octstring<true> err_buf;
    return err_buf;
  }

  asn1::unbounded_octstring<true> ran_function_description(std::move(buf));
  return ran_function_description;
}

std::vector<uint8_t> ocudu::e2sm_kpm_definition_without_bin_ranges(span<const uint8_t> definition)
{
  e2sm_kpm_ra_nfunction_description_s description;
  auto                                input = byte_buffer::create(definition);
  if (not input.has_value()) {
    return {};
  }
  asn1::cbit_ref in_ref(input.value());
  if (asn1::unpack(description, in_ref) != asn1::OCUDUASN_SUCCESS) {
    return {};
  }
  for (ric_report_style_item_s& style : description.ric_report_style_list) {
    for (meas_info_action_item_s& item : style.meas_info_action_list) {
      item.bin_range_def.reset();
    }
  }
  byte_buffer   output;
  asn1::bit_ref out_ref(output);
  if (asn1::pack(out_ref, description) != asn1::OCUDUASN_SUCCESS) {
    return {};
  }
  return std::vector<uint8_t>(output.begin(), output.end());
}

e2sm_module ocudu::create_e2sm_kpm_core_module(const e2ap_config&                                cfg,
                                               std::shared_ptr<ran_functions::ran_function_core> core,
                                               task_executor&                                    e2_exec,
                                               ocudulog::basic_logger&                           logger)
{
  std::optional<std::vector<uint8_t>> announced;
  if (not cfg.e2sm_kpm_advertise_bin_ranges and core != nullptr) {
    // Encoded once, when the agent of the RIC is made: the definition of the core does not change.
    announced = e2sm_kpm_definition_without_bin_ranges(core->definition().encoded);
    if (announced->empty()) {
      logger.error("E2SM-KPM: the definition of the core does not decode. It is announced with its bins");
      announced.reset();
    }
  }
  return create_e2sm_core_module(e2sm_kpm_asn1_packer::ran_func_id, std::move(core), e2_exec, logger, announced);
}
