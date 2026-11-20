// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_control_action_cu_executor.h"
#include "ocudu/f1ap/f1ap_ue_id_types.h"
#include "ocudu/ran/guami.h"
#include "ocudu/ran/nr_cgi.h"
#include <algorithm>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

e2sm_rc_control_action_cu_executor_base::e2sm_rc_control_action_cu_executor_base(cu_configurator& cu_configurator_,
                                                                                 uint32_t         action_id_) :
  logger(ocudulog::fetch_basic_logger("E2SM-RC")), action_id(action_id_), cu_param_configurator(cu_configurator_)
{
}

uint32_t e2sm_rc_control_action_cu_executor_base::get_action_id()
{
  return action_id;
}

std::string e2sm_rc_control_action_cu_executor_base::get_action_name()
{
  return action_name;
}

ran_function_definition_ctrl_action_item_s e2sm_rc_control_action_cu_executor_base::get_control_action_definition()
{
  ran_function_definition_ctrl_action_item_s action_item;
  action_item.ric_ctrl_action_id = action_id;
  action_item.ric_ctrl_action_name.resize(action_name.size());
  action_item.ric_ctrl_action_name.from_string(action_name);

  for (auto& ran_p : action_params) {
    ctrl_action_ran_param_item_s ctrl_action_ran_param_item;
    ctrl_action_ran_param_item.ran_param_id = ran_p.first;
    ctrl_action_ran_param_item.ran_param_name.resize(ran_p.second.size());
    ctrl_action_ran_param_item.ran_param_name.from_string(ran_p.second);
    action_item.ran_ctrl_action_params_list.push_back(ctrl_action_ran_param_item);
  }

  return action_item;
}
async_task<e2sm_ric_control_response>
e2sm_rc_control_action_cu_executor_base::return_ctrl_failure(const e2sm_ric_control_request& req)
{
  return launch_async([req](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
    CORO_BEGIN(ctx);
    e2sm_ric_control_response e2sm_response;
    e2sm_response.success                = false;
    e2sm_response.cause.set_misc().value = cause_misc_e::options::unspecified;
    CORO_RETURN(e2sm_response);
  });
}

e2sm_rc_control_action_3_1_cu_executor::e2sm_rc_control_action_3_1_cu_executor(cu_configurator& cu_configurator_) :
  e2sm_rc_control_action_cu_executor_base(cu_configurator_, 1)
{
  action_name = "Handover Control";
  action_params.insert({1, "Target Primary Cell ID"});
  // The names are PrintableString: the ">" marks of the specification show the hierarchy of the parameters in its
  // tables and are not part of their names (O-RAN.WG3.E2SM-RC, Section 8.4.4.1).
  action_params.insert({2, "CHOICE Target Cell"});
  action_params.insert({3, "NR Cell"});
  action_params.insert({4, "NR CGI"});
  // Only the parameters that the handover reads are advertised. A target E-UTRA cell (parameters 5 and 6) and the
  // PDU session, DRB and secondary cell parameters (7 to 21) are not supported.
}

bool e2sm_rc_control_action_3_1_cu_executor::ric_control_action_supported(const e2sm_ric_control_request& req)
{
  return true;
}

async_task<e2sm_ric_control_response>
e2sm_rc_control_action_3_1_cu_executor::execute_ric_control_action(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr =
      std::get<e2sm_rc_ctrl_hdr_s>(req.request_ctrl_hdr).ric_ctrl_hdr_formats.ctrl_hdr_format1();
  const e2sm_rc_ctrl_msg_format1_s& ctrl_msg =
      std::get<e2sm_rc_ctrl_msg_s>(req.request_ctrl_msg).ric_ctrl_msg_formats.ctrl_msg_format1();

  if (ctrl_hdr.ue_id.type() != ue_id_c::types_opts::gnb_ue_id) {
    return return_ctrl_failure(req);
  }
  const ue_id_gnb_s& gnb_ue_id = ctrl_hdr.ue_id.gnb_ue_id();
  if (gnb_ue_id.gnb_cu_ue_f1ap_id_list.size() == 0) {
    return return_ctrl_failure(req);
  }

  // Translate UE-IDs.
  ocucp::amf_ue_id_t      amf_ue_id  = ocucp::uint_to_amf_ue_id(gnb_ue_id.amf_ue_ngap_id);
  expected<plmn_identity> guami_plmn = plmn_identity::from_bytes(gnb_ue_id.guami.plmn_id.to_bytes());
  if (not guami_plmn.has_value()) {
    logger.error("Ignoring Handover Request. Cause: GUAMI carries an invalid PLMN identity.");
    return return_ctrl_failure(req);
  }
  guami_t guami;
  guami.plmn                                 = guami_plmn.value();
  guami.amf_set_id                           = static_cast<uint16_t>(gnb_ue_id.guami.amf_set_id.to_number());
  guami.amf_pointer                          = static_cast<uint8_t>(gnb_ue_id.guami.amf_pointer.to_number());
  guami.amf_region_id                        = static_cast<uint8_t>(gnb_ue_id.guami.amf_region_id.to_number());
  uint64_t            gnb_cu_ue_f1ap_id_uint = gnb_ue_id.gnb_cu_ue_f1ap_id_list[0].gnb_cu_ue_f1ap_id;
  gnb_cu_ue_f1ap_id_t gnb_cu_ue_f1ap_id      = int_to_gnb_cu_ue_f1ap_id(gnb_cu_ue_f1ap_id_uint);
  cu_cp_ue_index_t    ue_index               = cu_param_configurator.get_ue_index(amf_ue_id, guami, gnb_cu_ue_f1ap_id);

  if (ue_index == cu_cp_ue_index_t::invalid) {
    logger.error("Ignoring Handover Request. Cause: Couldn't find UE index for given UE-IDs.");
    return return_ctrl_failure(req);
  }

  auto source_du_index = cu_param_configurator.get_du_index(ue_index);
  if (source_du_index == cu_cp_du_index_t::invalid) {
    logger.error("Ignoring Handover Request. Cause: Couldn't find DU index for given UE-IDs.");
    return return_ctrl_failure(req);
  }

  cu_handover_control_config ho_ctrl_cfg;
  bool                       malformed = false;
  // Use a lambda to define the templete function in parse_ran_parameter_value
  auto parse_action_ran_parameter_value_lambda = [this, &malformed](const ran_param_value_type_c& ran_param,
                                                                    uint64_t                      ran_param_id,
                                                                    uint64_t                      ue_id,
                                                                    cu_handover_control_config&   ctrl_cfg) {
    if (not this->parse_action_ran_parameter_value(ran_param, ran_param_id, ue_id, ctrl_cfg)) {
      malformed = true;
    }
  };
  for (auto& ran_p : ctrl_msg.ran_p_list) {
    if (action_params.find(ran_p.ran_param_id) != action_params.end()) {
      parse_ran_parameter_value(ran_p.ran_param_value_type,
                                ran_p.ran_param_id,
                                to_underlying(ue_index),
                                ho_ctrl_cfg,
                                parse_action_ran_parameter_value_lambda);
    }
  }

  // Do not hand the UE over to a target taken from a request that does not respect the RAN parameter definitions,
  // as an earlier parameter may have left a valid target behind.
  if (malformed) {
    logger.error("Ignoring Handover Request. Cause: The control message carries a malformed RAN parameter.");
    return return_ctrl_failure(req);
  }

  ocucp::cu_cp_intra_cu_handover_request handover_req;
  handover_req.source_ue_index = ue_index;
  handover_req.target_du_index = cu_param_configurator.get_du_index(ho_ctrl_cfg.target_cell_id);
  handover_req.cgi             = ho_ctrl_cfg.target_cell_id;
  handover_req.target_pci      = cu_param_configurator.get_pci(ho_ctrl_cfg.target_cell_id);

  if (handover_req.target_du_index == cu_cp_du_index_t::invalid) {
    // Not a cell of this CU-CP: a neighbour cell of another gNB is reached through Xn or NG.
    if (cu_param_configurator.trigger_inter_cu_handover(ue_index, ho_ctrl_cfg.target_cell_id)) {
      logger.info(
          "Executing E2SM-RC Handover Request Trigger inter-CU handover for ue={} to CGI=[plmn: {}, nci: {:#x}]",
          ue_index,
          ho_ctrl_cfg.target_cell_id.plmn_id.to_string(),
          ho_ctrl_cfg.target_cell_id.nci.value());
      return launch_async([](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
        CORO_BEGIN(ctx);
        e2sm_ric_control_response e2sm_response;
        e2sm_response.success = true;
        CORO_RETURN(e2sm_response);
      });
    }
    logger.error("Ignoring Handover Request. Cause: Couldn't find DU index for CGI=[plmn: {}, nci: {}], nor a "
                 "neighbour cell of another gNB that the UE can be handed over to",
                 ho_ctrl_cfg.target_cell_id.plmn_id.to_string(),
                 ho_ctrl_cfg.target_cell_id.nci.value());
    cause_c cause;
    cause.set_ric_request().value = cause_ric_request_e::options::ctrl_failed_to_execute;
    return return_ctrl_failure(cause);
  }
  if (handover_req.target_pci == INVALID_PCI) {
    logger.error("ue={}: Ignoring Handover Request. Couldn't find PCI for CGI=[plmn: {}, nci: {}]",
                 ho_ctrl_cfg.target_cell_id.plmn_id.to_string(),
                 ho_ctrl_cfg.target_cell_id.nci.value());
    return return_ctrl_failure(req);
  }

  if (source_du_index == handover_req.target_du_index) {
    logger.info("Executing E2SM-RC Handover Request Trigger intra-CU (intra-DU) handover for ue={} on du={} ",
                ue_index,
                source_du_index);
  } else {
    logger.info("Executing E2SM-RC Handover Request Trigger intra-CU (inter-DU) handover for ue={} from source_du={} "
                "to target_du={}",
                ue_index,
                source_du_index,
                handover_req.target_du_index);
  }
  return launch_async([this, source_du_index, handover_req = std::move(handover_req)](
                          coro_context<async_task<e2sm_ric_control_response>>& ctx) {
    ocucp::cu_cp_intra_cu_handover_response cu_cp_response;
    CORO_BEGIN(ctx);
    CORO_AWAIT_VALUE(cu_cp_response, cu_param_configurator.trigger_handover(source_du_index, handover_req));

    e2sm_ric_control_response e2sm_response;
    e2sm_response.success = cu_cp_response.success;
    if (!e2sm_response.success) {
      e2sm_response.cause.set_misc().value = cause_misc_e::options::unspecified;
    }
    CORO_RETURN(e2sm_response);
  });
}

bool e2sm_rc_control_action_3_1_cu_executor::parse_action_ran_parameter_value(
    const asn1::e2sm::ran_param_value_type_c& ran_p,
    uint64_t                                  ran_param_id,
    uint64_t                                  ue_id,
    cu_handover_control_config&               ctrl_cfg)
{
  if (ran_param_id != 4) {
    return true;
  }
  // Reading a RAN parameter as a type it does not hold reinterprets its storage, so the value type has to be checked
  // before the value is read.
  if (ran_p.type() != ran_param_value_type_c::types_opts::ran_p_choice_elem_false) {
    logger.error("Target NR CGI is not an element");
    return false;
  }
  const auto& elem = ran_p.ran_p_choice_elem_false();
  if (not elem.ran_param_value_present) {
    logger.error("Target NR CGI carries no value");
    return false;
  }
  if (elem.ran_param_value.type() != ran_param_value_c::types_opts::value_oct_s) {
    logger.error("Target NR CGI is not an octet string");
    return false;
  }
  const auto& value_oct = elem.ran_param_value.value_oct_s();
  if (value_oct.size() != 9) {
    logger.error("Invalid NR CGI octet string length: {}", value_oct.size());
    return false;
  }
  nr_cgi_s             nr_cgi_asn;
  std::vector<uint8_t> cgi_bytes(value_oct.size());
  std::copy(value_oct.begin(), value_oct.end(), cgi_bytes.begin());
  byte_buffer    cgi_buf = byte_buffer::create(cgi_bytes.begin(), cgi_bytes.end()).value();
  asn1::cbit_ref bref(cgi_buf);
  if (asn1::unpack(nr_cgi_asn, bref) != asn1::OCUDUASN_SUCCESS) {
    logger.error("Failed to unpack NR CGI");
    return false;
  }
  expected<plmn_identity> target_plmn = plmn_identity::from_bytes(nr_cgi_asn.plmn_id.to_bytes());
  if (not target_plmn.has_value()) {
    logger.error("Invalid PLMN identity in target NR CGI");
    return false;
  }
  ctrl_cfg.target_cell_id.nci     = nr_cell_identity::create(nr_cgi_asn.nr_cell_id.to_number()).value();
  ctrl_cfg.target_cell_id.plmn_id = target_plmn.value();
  return true;
}

async_task<e2sm_ric_control_response> e2sm_rc_control_action_cu_executor_base::return_ctrl_failure(const cause_c& cause)
{
  return launch_async([cause](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
    CORO_BEGIN(ctx);
    e2sm_ric_control_response e2sm_response;
    e2sm_response.success = false;
    e2sm_response.cause   = cause;
    CORO_RETURN(e2sm_response);
  });
}

cu_cp_ue_index_t e2sm_rc_control_action_cu_executor_base::find_ue(const e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr) const
{
  if (ctrl_hdr.ue_id.type() != ue_id_c::types_opts::gnb_ue_id) {
    return cu_cp_ue_index_t::invalid;
  }
  const ue_id_gnb_s& gnb_ue_id = ctrl_hdr.ue_id.gnb_ue_id();
  if (gnb_ue_id.gnb_cu_ue_f1ap_id_list.size() == 0) {
    return cu_cp_ue_index_t::invalid;
  }
  expected<plmn_identity> guami_plmn = plmn_identity::from_bytes(gnb_ue_id.guami.plmn_id.to_bytes());
  if (not guami_plmn.has_value()) {
    return cu_cp_ue_index_t::invalid;
  }
  guami_t guami;
  guami.plmn          = guami_plmn.value();
  guami.amf_set_id    = static_cast<uint16_t>(gnb_ue_id.guami.amf_set_id.to_number());
  guami.amf_pointer   = static_cast<uint8_t>(gnb_ue_id.guami.amf_pointer.to_number());
  guami.amf_region_id = static_cast<uint8_t>(gnb_ue_id.guami.amf_region_id.to_number());
  return cu_param_configurator.get_ue_index(
      ocucp::uint_to_amf_ue_id(gnb_ue_id.amf_ue_ngap_id),
      guami,
      int_to_gnb_cu_ue_f1ap_id(gnb_ue_id.gnb_cu_ue_f1ap_id_list[0].gnb_cu_ue_f1ap_id));
}

e2sm_rc_control_action_4_4_cu_executor::e2sm_rc_control_action_4_4_cu_executor(cu_configurator& cu_configurator_) :
  e2sm_rc_control_action_cu_executor_base(cu_configurator_, 4)
{
  action_name = "RRC Connection Release";
  action_params.insert({static_cast<uint32_t>(e2sm_rc_ue_release_param::redirect_nr_arfcn), "Redirected NR ARFCN"});
  action_params.insert(
      {static_cast<uint32_t>(e2sm_rc_ue_release_param::redirect_ssb_scs_khz), "Redirected SSB Subcarrier Spacing"});
}

bool e2sm_rc_control_action_4_4_cu_executor::ric_control_action_supported(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_msg_format1_s& ctrl_msg =
      std::get<e2sm_rc_ctrl_msg_s>(req.request_ctrl_msg).ric_ctrl_msg_formats.ctrl_msg_format1();
  return std::all_of(ctrl_msg.ran_p_list.begin(), ctrl_msg.ran_p_list.end(), [this](const auto& item) {
    return action_params.count(item.ran_param_id) != 0;
  });
}

expected<std::optional<ocucp::cu_cp_release_redirect_nr_info>, std::string>
e2sm_rc_control_action_4_4_cu_executor::parse_control_message(const e2sm_rc_ctrl_msg_format1_s& msg) const
{
  std::optional<int64_t> arfcn;
  std::optional<int64_t> scs_khz;
  for (const auto& item : msg.ran_p_list) {
    const ran_param_value_c* value = nullptr;
    if (item.ran_param_value_type.type() == ran_param_value_type_c::types_opts::ran_p_choice_elem_true) {
      value = &item.ran_param_value_type.ran_p_choice_elem_true().ran_param_value;
    } else if (item.ran_param_value_type.type() == ran_param_value_type_c::types_opts::ran_p_choice_elem_false and
               item.ran_param_value_type.ran_p_choice_elem_false().ran_param_value_present) {
      value = &item.ran_param_value_type.ran_p_choice_elem_false().ran_param_value;
    }
    if (value == nullptr or value->type() != ran_param_value_c::types_opts::value_int) {
      return make_unexpected(fmt::format("RAN parameter {} is not an INTEGER element", item.ran_param_id));
    }
    std::optional<int64_t>& slot =
        item.ran_param_id == static_cast<uint64_t>(e2sm_rc_ue_release_param::redirect_nr_arfcn) ? arfcn : scs_khz;
    if (item.ran_param_id != static_cast<uint64_t>(e2sm_rc_ue_release_param::redirect_nr_arfcn) and
        item.ran_param_id != static_cast<uint64_t>(e2sm_rc_ue_release_param::redirect_ssb_scs_khz)) {
      return make_unexpected(fmt::format("RAN parameter {} is not one of the action", item.ran_param_id));
    }
    if (slot.has_value()) {
      return make_unexpected(fmt::format("RAN parameter {} appears twice", item.ran_param_id));
    }
    slot = value->value_int();
  }

  if (not arfcn.has_value()) {
    if (scs_khz.has_value()) {
      return make_unexpected(std::string{"A subcarrier spacing without the NR-ARFCN of a redirection"});
    }
    return std::optional<ocucp::cu_cp_release_redirect_nr_info>{};
  }
  // ARFCN-ValueNR (TS 38.331): 0 to 3279165.
  if (*arfcn < 0 or *arfcn > 3279165) {
    return make_unexpected(std::string{"The NR-ARFCN is out of the range of ARFCN-ValueNR"});
  }
  ocucp::cu_cp_release_redirect_nr_info redirect;
  redirect.arfcn = static_cast<uint32_t>(*arfcn);
  switch (scs_khz.value_or(15)) {
    case 15:
      redirect.ssb_scs = subcarrier_spacing::kHz15;
      break;
    case 30:
      redirect.ssb_scs = subcarrier_spacing::kHz30;
      break;
    case 120:
      redirect.ssb_scs = subcarrier_spacing::kHz120;
      break;
    case 240:
      redirect.ssb_scs = subcarrier_spacing::kHz240;
      break;
    default:
      // SubcarrierSpacing of an SSB (TS 38.331, ssbSubcarrierSpacing): 15, 30, 120 or 240 kHz.
      return make_unexpected(std::string{"The SSB subcarrier spacing is not 15, 30, 120 or 240 kHz"});
  }
  return std::optional<ocucp::cu_cp_release_redirect_nr_info>{redirect};
}

async_task<e2sm_ric_control_response>
e2sm_rc_control_action_4_4_cu_executor::execute_ric_control_action(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr =
      std::get<e2sm_rc_ctrl_hdr_s>(req.request_ctrl_hdr).ric_ctrl_hdr_formats.ctrl_hdr_format1();
  const e2sm_rc_ctrl_msg_format1_s& ctrl_msg =
      std::get<e2sm_rc_ctrl_msg_s>(req.request_ctrl_msg).ric_ctrl_msg_formats.ctrl_msg_format1();

  cause_c invalid;
  invalid.set_ric_request().value = cause_ric_request_e::options::ctrl_msg_invalid;

  const cu_cp_ue_index_t ue_index = find_ue(ctrl_hdr);
  if (ue_index == cu_cp_ue_index_t::invalid) {
    logger.info("E2SM-RC RRC Connection Release Control Request refused: UE not found");
    return return_ctrl_failure(invalid);
  }
  expected<std::optional<ocucp::cu_cp_release_redirect_nr_info>, std::string> redirect =
      parse_control_message(ctrl_msg);
  if (not redirect.has_value()) {
    logger.info("E2SM-RC RRC Connection Release Control Request refused: {}", redirect.error());
    return return_ctrl_failure(invalid);
  }

  if (not cu_param_configurator.trigger_ue_release(ue_index, redirect.value())) {
    logger.info("E2SM-RC RRC Connection Release Control Request refused: ue={} cannot be released now", ue_index);
    cause_c cause;
    cause.set_ric_request().value = cause_ric_request_e::options::ctrl_failed_to_execute;
    return return_ctrl_failure(cause);
  }
  logger.info("Executing E2SM-RC RRC Connection Release for ue={}{}",
              ue_index,
              redirect.value().has_value() ? fmt::format(" with redirection to arfcn={}", redirect.value()->arfcn)
                                           : std::string{});
  return launch_async([](coro_context<async_task<e2sm_ric_control_response>>& ctx) {
    CORO_BEGIN(ctx);
    e2sm_ric_control_response e2sm_response;
    e2sm_response.success = true;
    CORO_RETURN(e2sm_response);
  });
}
