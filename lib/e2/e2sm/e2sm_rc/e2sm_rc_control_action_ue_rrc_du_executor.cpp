// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_rc_control_action_ue_rrc_du_executor.h"
#include "ocudu/f1ap/du/f1ap_du.h"
#include <algorithm>
#include <set>

using namespace asn1::e2ap;
using namespace asn1::e2sm;
using namespace ocudu;

namespace {

/// A RAN parameter of a control message that does not respect the definition of the action, or that asks for what the
/// DU does not support.
struct parse_error {
  std::string detail;
  /// True if the value respects the definition, but the DU does not support it.
  bool unsupported = false;
};

/// Returns the value of a RAN parameter of type ELEMENT, or nullptr if the parameter is not an element with a value.
const ran_param_value_c* element_value(const ran_param_value_type_c& param)
{
  if (param.type() == ran_param_value_type_c::types_opts::ran_p_choice_elem_true) {
    return &param.ran_p_choice_elem_true().ran_param_value;
  }
  if (param.type() == ran_param_value_type_c::types_opts::ran_p_choice_elem_false and
      param.ran_p_choice_elem_false().ran_param_value_present) {
    return &param.ran_p_choice_elem_false().ran_param_value;
  }
  return nullptr;
}

bool contains_value(span<const std::chrono::milliseconds> values, int64_t ms)
{
  return std::any_of(values.begin(), values.end(), [ms](std::chrono::milliseconds v) { return v.count() == ms; });
}

bool contains_value(span<const unsigned> values, int64_t v)
{
  return std::any_of(values.begin(), values.end(), [v](unsigned x) { return static_cast<int64_t>(x) == v; });
}

} // namespace

e2sm_rc_control_action_ue_rrc_du_executor::e2sm_rc_control_action_ue_rrc_du_executor(
    odu::du_configurator&       du_configurator_,
    odu::f1ap_ue_id_translator& f1ap_ue_id_translator_,
    uint32_t                    action_id_) :
  e2sm_rc_control_action_du_executor_base(du_configurator_, f1ap_ue_id_translator_, action_id_)
{
  using namespace e2sm_rc_ue_rrc_param;
  switch (action_id_) {
    case 1:
      action_name = "DRX parameter configuration";
      action_params.insert({drx::on_duration_timer, "DRX On Duration Timer"});
      action_params.insert({drx::inactivity_timer, "DRX Inactivity Timer"});
      action_params.insert({drx::retx_timer_dl, "DRX Retransmission Timer DL"});
      action_params.insert({drx::retx_timer_ul, "DRX Retransmission Timer UL"});
      action_params.insert({drx::long_cycle, "DRX Long Cycle"});
      action_params.insert({drx::long_start_offset, "DRX Long Cycle Start Offset"});
      action_params.insert({drx::release, "DRX Release"});
      break;
    case 2:
      action_name = "SR periodicity configuration";
      action_params.insert({sr::periodicity, "SR Periodicity"});
      break;
    case 4:
      action_name = "Configured grant control";
      action_params.insert({cg::activation, "Configured Grant Activation"});
      break;
    case 5:
      action_name = "CQI table configuration";
      action_params.insert({cqi::table, "CQI Table"});
      break;
    default:
      ocudu_assertion_failure("E2SM-RC CONTROL style 2 action {} does not change the RRC configuration of a UE",
                              action_id_);
  }
}

bool e2sm_rc_control_action_ue_rrc_du_executor::ric_control_action_supported(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_msg_format1_s& ctrl_msg =
      std::get<e2sm_rc_ctrl_msg_s>(req.request_ctrl_msg).ric_ctrl_msg_formats.ctrl_msg_format1();
  return std::all_of(ctrl_msg.ran_p_list.begin(), ctrl_msg.ran_p_list.end(), [this](const auto& item) {
    return action_params.count(item.ran_param_id) != 0;
  });
}

expected<odu::du_ue_rrc_config_change_request, std::string>
e2sm_rc_control_action_ue_rrc_du_executor::parse_control_message(const e2sm_rc_ctrl_msg_format1_s& msg) const
{
  using namespace e2sm_rc_ue_rrc_param;
  odu::du_ue_rrc_config_change_request req;

  // Values of the RAN parameters, by identifier. Each parameter appears once.
  std::map<uint64_t, const ran_param_value_c*> values;
  for (const auto& item : msg.ran_p_list) {
    if (action_params.count(item.ran_param_id) == 0) {
      return make_unexpected(fmt::format("RAN parameter {} is not one of the action", item.ran_param_id));
    }
    const ran_param_value_c* value = element_value(item.ran_param_value_type);
    if (value == nullptr) {
      return make_unexpected(fmt::format("RAN parameter {} is not an element with a value", item.ran_param_id));
    }
    if (not values.emplace(item.ran_param_id, value).second) {
      return make_unexpected(fmt::format("RAN parameter {} appears twice", item.ran_param_id));
    }
  }
  if (values.empty()) {
    return make_unexpected(std::string{"The control message has no RAN parameter"});
  }

  const auto integer = [&values](uint64_t id) -> std::optional<int64_t> {
    auto it = values.find(id);
    if (it == values.end() or it->second->type() != ran_param_value_c::types_opts::value_int) {
      return std::nullopt;
    }
    return it->second->value_int();
  };
  const auto boolean = [&values](uint64_t id) -> std::optional<bool> {
    auto it = values.find(id);
    if (it == values.end() or it->second->type() != ran_param_value_c::types_opts::value_boolean) {
      return std::nullopt;
    }
    return it->second->value_boolean();
  };
  const auto has_type = [&values](uint64_t id, ran_param_value_c::types_opts::options type) {
    auto it = values.find(id);
    return it == values.end() or it->second->type() == type;
  };

  switch (action_id) {
    case 1: {
      if (not has_type(drx::release, ran_param_value_c::types_opts::value_boolean)) {
        return make_unexpected(std::string{"DRX Release is not a BOOLEAN"});
      }
      for (uint64_t id : {drx::on_duration_timer,
                          drx::inactivity_timer,
                          drx::retx_timer_dl,
                          drx::retx_timer_ul,
                          drx::long_cycle,
                          drx::long_start_offset}) {
        if (not has_type(id, ran_param_value_c::types_opts::value_int)) {
          return make_unexpected(fmt::format("RAN parameter {} is not an INTEGER", id));
        }
      }
      if (boolean(drx::release).value_or(false)) {
        if (values.size() != 1) {
          return make_unexpected(std::string{"DRX Release comes with other DRX parameters"});
        }
        req.drx.emplace(std::nullopt);
        break;
      }
      // A DRX setup states every parameter of DRX-Config that the DU signals.
      const std::optional<int64_t> on_dur  = integer(drx::on_duration_timer);
      const std::optional<int64_t> inact   = integer(drx::inactivity_timer);
      const std::optional<int64_t> retx_dl = integer(drx::retx_timer_dl);
      const std::optional<int64_t> retx_ul = integer(drx::retx_timer_ul);
      const std::optional<int64_t> cycle   = integer(drx::long_cycle);
      const std::optional<int64_t> offset  = integer(drx::long_start_offset);
      if (not on_dur or not inact or not retx_dl or not retx_ul or not cycle or not offset) {
        return make_unexpected(std::string{"A DRX setup needs the six DRX parameters"});
      }
      if (not contains_value(drx_helper::valid_on_duration_timer_values(), *on_dur) or
          not contains_value(drx_helper::valid_inactivity_timer_values(), *inact) or
          not contains_value(drx_helper::valid_retx_timer_values(), *retx_dl) or
          not contains_value(drx_helper::valid_retx_timer_values(), *retx_ul) or
          not contains_value(drx_helper::valid_long_cycle_values(), *cycle) or *offset < 0 or *offset >= *cycle or
          *on_dur > *cycle) {
        return make_unexpected(std::string{"A DRX parameter is out of the value set of TS 38.331"});
      }
      drx_config cfg;
      cfg.on_duration_timer = std::chrono::milliseconds{*on_dur};
      cfg.inactivity_timer  = std::chrono::milliseconds{*inact};
      cfg.retx_timer_dl     = static_cast<unsigned>(*retx_dl);
      cfg.retx_timer_ul     = static_cast<unsigned>(*retx_ul);
      cfg.long_cycle        = std::chrono::milliseconds{*cycle};
      cfg.long_start_offset = std::chrono::milliseconds{*offset};
      req.drx.emplace(cfg);
      break;
    }
    case 2: {
      const std::optional<int64_t>             period  = integer(sr::periodicity);
      static constexpr std::array<int64_t, 13> periods = {1, 2, 4, 5, 8, 10, 16, 20, 40, 80, 160, 320, 640};
      if (not period or std::find(periods.begin(), periods.end(), *period) == periods.end()) {
        return make_unexpected(std::string{"SR Periodicity is not one of the periods in slots of TS 38.331"});
      }
      req.sr_period = static_cast<sr_periodicity>(*period);
      break;
    }
    case 4: {
      const std::optional<bool> active = boolean(cg::activation);
      if (not active) {
        return make_unexpected(std::string{"Configured Grant Activation is not a BOOLEAN"});
      }
      req.configured_grant = *active;
      break;
    }
    case 5: {
      const std::optional<int64_t> table = integer(cqi::table);
      if (not table or *table < 1 or *table > 4) {
        return make_unexpected(std::string{"CQI Table is not 1, 2, 3 or 4"});
      }
      // The DU couples the CQI table to the PDSCH MCS table (TS 38.214, Section 5.1.3.1 and 5.2.2.1). The fourth
      // table, for 1024QAM, has no MCS table in the DU.
      if (*table == 4) {
        return make_unexpected(std::string{"unsupported: The DU does not support CQI table 4 (1024QAM)"});
      }
      req.mcs_table = *table == 1   ? pdsch_mcs_table::qam64
                      : *table == 2 ? pdsch_mcs_table::qam256
                                    : pdsch_mcs_table::qam64LowSe;
      break;
    }
    default:
      return make_unexpected(std::string{"Action not supported"});
  }
  return req;
}

e2sm_ric_control_response
e2sm_rc_control_action_ue_rrc_du_executor::make_response(const odu::du_ue_rrc_config_change_response& outcome)
{
  using result_type = odu::du_ue_rrc_config_change_response::result_type;
  e2sm_ric_control_response resp;
  resp.success = outcome.result == result_type::applied;
  switch (outcome.result) {
    case result_type::applied:
      break;
    case result_type::ue_not_found:
      resp.cause.set_ric_request().value = cause_ric_request_e::options::ctrl_msg_invalid;
      break;
    case result_type::not_supported:
      resp.cause.set_ric_request().value = cause_ric_request_e::options::ctrl_failed_to_execute;
      break;
    case result_type::resources_unavailable:
      resp.cause.set_ric_request().value = cause_ric_request_e::options::function_res_limit;
      break;
    case result_type::busy:
      resp.cause.set_misc().value = cause_misc_e::options::ctrl_processing_overload;
      break;
    case result_type::cu_refused:
      resp.cause.set_ric_request().value = cause_ric_request_e::options::ctrl_failed_to_execute;
      break;
    case result_type::cu_timeout:
      resp.cause.set_ric_request().value = cause_ric_request_e::options::ctrl_timer_expired;
      break;
  }
  return resp;
}

async_task<e2sm_ric_control_response>
e2sm_rc_control_action_ue_rrc_du_executor::execute_ric_control_action(const e2sm_ric_control_request& req)
{
  const e2sm_rc_ctrl_hdr_format1_s& ctrl_hdr =
      std::get<e2sm_rc_ctrl_hdr_s>(req.request_ctrl_hdr).ric_ctrl_hdr_formats.ctrl_hdr_format1();
  const e2sm_rc_ctrl_msg_format1_s& ctrl_msg =
      std::get<e2sm_rc_ctrl_msg_s>(req.request_ctrl_msg).ric_ctrl_msg_formats.ctrl_msg_format1();

  cause_c invalid;
  invalid.set_ric_request().value = cause_ric_request_e::options::ctrl_msg_invalid;

  // The UE is the one of the DU that the gNB-CU UE F1AP ID of the header names.
  if (ctrl_hdr.ue_id.type() != ue_id_c::types_opts::gnb_du_ue_id) {
    logger.info("E2SM-RC {} Control Request: the UE ID is not a gNB-DU UE ID", action_name);
    return return_ctrl_failure(req, invalid);
  }
  const uint64_t      cu_ue_id = ctrl_hdr.ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id;
  gnb_du_ue_f1ap_id_t du_ue_id = f1ap_ue_id_provider.get_gnb_du_ue_f1ap_id(int_to_gnb_cu_ue_f1ap_id(cu_ue_id));
  if (du_ue_id == gnb_du_ue_f1ap_id_t::invalid) {
    logger.info("E2SM-RC {} Control Request: UE not found, gNB-CU-UE-F1AP-ID={}", action_name, cu_ue_id);
    return return_ctrl_failure(req, invalid);
  }

  expected<odu::du_ue_rrc_config_change_request, std::string> change = parse_control_message(ctrl_msg);
  if (not change.has_value()) {
    logger.info("E2SM-RC {} Control Request refused: {}", action_name, change.error());
    cause_c cause = invalid;
    if (change.error().rfind("unsupported: ", 0) == 0) {
      cause.set_ric_request().value = cause_ric_request_e::options::ctrl_failed_to_execute;
    }
    return return_ctrl_failure(req, cause);
  }
  change->ue_id = du_ue_id;

  logger.info("E2SM-RC {} Control Request for UE gNB-DU-UE-F1AP-ID={}", action_name, fmt::underlying(du_ue_id));
  return launch_async([this, change = std::move(change.value()), outcome = odu::du_ue_rrc_config_change_response{}](
                          coro_context<async_task<e2sm_ric_control_response>>& ctx) mutable {
    CORO_BEGIN(ctx);
    CORO_AWAIT_VALUE(outcome, du_param_configurator.configure_ue_rrc(change));
    CORO_RETURN(make_response(outcome));
  });
}
