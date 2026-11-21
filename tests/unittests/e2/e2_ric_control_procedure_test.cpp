// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "common/e2ap_asn1_packer.h"
#include "lib/e2/common/e2ap_asn1_utils.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_control_service_impl.h"
#include "lib/e2/procedures/e2ap_ric_control_procedure.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/ran_functions/audit_log.h"
#include "ocudu/ran_functions/function_counters.h"
#include "ocudu/support/async/async_test_utils.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include "ocudu/support/test_utils.h"
#include <gtest/gtest.h>
#include <map>
#include <set>

using namespace ocudu;

TEST_F(e2_test_setup, rc_function_definition_lists_the_outcome_parameters_of_the_control_styles_once)
{
  byte_buffer                                   octets = e2sm_rc_packer->pack_ran_function_description();
  asn1::e2sm::e2sm_rc_ran_function_definition_s definition;
  asn1::cbit_ref                                bref(octets);
  ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
  ASSERT_TRUE(definition.ran_function_definition_ctrl_present);

  const asn1::e2sm::ran_function_definition_ctrl_item_s* style2   = nullptr;
  const asn1::e2sm::ran_function_definition_ctrl_item_s* style255 = nullptr;
  for (const auto& style : definition.ran_function_definition_ctrl.ric_ctrl_style_list) {
    // No INSERT service is served, so no style takes a call process ID.
    EXPECT_FALSE(style.ric_call_process_id_format_type_present) << "style " << style.ric_ctrl_style_type;
    if (style.ric_ctrl_style_type == 2) {
      style2 = &style;
    } else if (style.ric_ctrl_style_type == 255) {
      style255 = &style;
    } else {
      // The executors of the other styles fill no outcome parameter.
      EXPECT_EQ(style.ran_ctrl_outcome_params_list.size(), 0U) << "style " << style.ric_ctrl_style_type;
    }
  }
  ASSERT_NE(style2, nullptr);
  std::set<uint64_t> actions;
  for (const auto& action : style2->ric_ctrl_action_list) {
    actions.insert(action.ric_ctrl_action_id);
  }
  EXPECT_EQ(actions, (std::set<uint64_t>{1, 2, 4, 5, 6}));

  // Action 6 states the slot at which the quota applied. The UE RRC actions add nothing, and no parameter repeats.
  std::map<uint64_t, std::string> outcome;
  for (const auto& param : style2->ran_ctrl_outcome_params_list) {
    EXPECT_TRUE(outcome.emplace(param.ran_param_id, param.ran_param_name.to_string()).second)
        << "outcome parameter " << param.ran_param_id << " repeats";
  }
  const std::map<uint64_t, std::string> expected = {
      {static_cast<uint64_t>(e2sm_rc_slot_param::applied_hyper_sfn), "Applied Hyper SFN"},
      {static_cast<uint64_t>(e2sm_rc_slot_param::applied_sfn), "Applied SFN"},
      {static_cast<uint64_t>(e2sm_rc_slot_param::applied_slot), "Applied Slot"},
      {static_cast<uint64_t>(e2sm_rc_slot_param::applied_slot_utc_ns), "Applied Slot Time"}};
  EXPECT_EQ(outcome, expected);

  // Multiple Actions Control: control header and message format 2, outcome format 2, the outcome parameters of the
  // styles that it runs, and no action of its own.
  ASSERT_NE(style255, nullptr);
  EXPECT_EQ(style255->ric_ctrl_hdr_format_type, 2);
  EXPECT_EQ(style255->ric_ctrl_msg_format_type, 2);
  EXPECT_EQ(style255->ric_ctrl_outcome_format_type, 2);
  EXPECT_EQ(style255->ric_ctrl_action_list.size(), 0U);
  std::map<uint64_t, std::string> outcome255;
  for (const auto& param : style255->ran_ctrl_outcome_params_list) {
    outcome255.emplace(param.ran_param_id, param.ran_param_name.to_string());
  }
  EXPECT_EQ(outcome255, expected);
}

TEST_F(e2_test_setup, ric_control_procedure_setup)
{
  ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::debug);
  ocudulog::init();
  test_logger.info("Launch e2 setup request procedure with task worker...");
  e2->handle_e2_tnl_connection_request();

  // Generate e2sm-rc PRB-quota control message.
  std::vector<rrm_policy_ratio_group> rrm_policy_ratio_list_def;
  rrm_policy_ratio_group              rrm_policy_ratio_grp_def;
  rrm_policy_ratio_grp_def.minimum_ratio   = 10;
  rrm_policy_ratio_grp_def.maximum_ratio   = 20;
  rrm_policy_ratio_grp_def.dedicated_ratio = 30;
  rrm_policy_ratio_grp_def.policy_members_list.resize(2);
  rrm_policy_ratio_grp_def.policy_members_list[0].plmn_id = plmn_identity::parse("11111").value();
  rrm_policy_ratio_grp_def.policy_members_list[0].s_nssai =
      s_nssai_t{slice_service_type{1}, slice_differentiator::create(1).value()};
  rrm_policy_ratio_grp_def.policy_members_list[1].plmn_id = plmn_identity::parse("00202").value();
  rrm_policy_ratio_grp_def.policy_members_list[1].s_nssai =
      s_nssai_t{slice_service_type{21}, slice_differentiator::create(21).value()};

  rrm_policy_ratio_list_def.push_back(rrm_policy_ratio_grp_def);
  rrm_policy_ratio_grp_def.minimum_ratio   = 14;
  rrm_policy_ratio_grp_def.maximum_ratio   = 25;
  rrm_policy_ratio_grp_def.dedicated_ratio = 36;
  rrm_policy_ratio_grp_def.policy_members_list.resize(1);
  rrm_policy_ratio_grp_def.policy_members_list[0].plmn_id = plmn_identity::parse("99999").value();
  rrm_policy_ratio_grp_def.policy_members_list[0].s_nssai =
      s_nssai_t{slice_service_type{3}, slice_differentiator::create(3).value()};
  rrm_policy_ratio_list_def.push_back(rrm_policy_ratio_grp_def);
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, rrm_policy_ratio_list_def);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(msg.pdu.successful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::successful_outcome_c::types_opts::ric_ctrl_ack);
  auto ack = msg.pdu.successful_outcome().value.ric_ctrl_ack();
  ASSERT_EQ(ack->ran_function_id, 3);
  e2->handle_e2_disconnection_request();

  const auto& ctrl_config = slice_policy->config;
  ASSERT_EQ(ctrl_config.rrm_policy_ratio_list.size(), rrm_policy_ratio_list_def.size());
  for (unsigned g = 0, k = ctrl_config.rrm_policy_ratio_list.size(); g < k; ++g) {
    const auto& rrm_policy_ratio_def = rrm_policy_ratio_list_def[g];
    const auto& rrm_policy_ratio     = ctrl_config.rrm_policy_ratio_list[g];
    ASSERT_EQ(*rrm_policy_ratio.minimum_ratio, rrm_policy_ratio_def.minimum_ratio);
    ASSERT_EQ(*rrm_policy_ratio.maximum_ratio, rrm_policy_ratio_def.maximum_ratio);
    ASSERT_EQ(*rrm_policy_ratio.dedicated_ratio, rrm_policy_ratio_def.dedicated_ratio);
    ASSERT_EQ(rrm_policy_ratio.policy_members_list.size(), rrm_policy_ratio_def.policy_members_list.size());
    for (unsigned i = 0, e = rrm_policy_ratio.policy_members_list.size(); i < e; ++i) {
      const auto& policy_member_def = rrm_policy_ratio_def.policy_members_list[i];
      const auto& policy_member     = rrm_policy_ratio.policy_members_list[i];
      ASSERT_EQ(policy_member.plmn_id, policy_member_def.plmn_id);
      ASSERT_EQ(policy_member.s_nssai, policy_member_def.s_nssai);
    }
  }
}

static std::vector<rrm_policy_ratio_group> make_single_member_policy_list()
{
  std::vector<rrm_policy_ratio_group> rrm_policy_ratio_list_def(1);
  rrm_policy_ratio_list_def[0].minimum_ratio   = 10;
  rrm_policy_ratio_list_def[0].maximum_ratio   = 20;
  rrm_policy_ratio_list_def[0].dedicated_ratio = 30;
  rrm_policy_ratio_list_def[0].policy_members_list.resize(1);
  rrm_policy_ratio_list_def[0].policy_members_list[0].plmn_id = plmn_identity::parse("00101").value();
  rrm_policy_ratio_list_def[0].policy_members_list[0].s_nssai =
      s_nssai_t{slice_service_type{1}, slice_differentiator::create(1).value()};
  return rrm_policy_ratio_list_def;
}

/// Controls of the E2 RAN function 3 that the counters of the node hold, executed and refused, over all RICs.
static std::pair<uint64_t, uint64_t> e2_rc_controls()
{
  std::pair<uint64_t, uint64_t> result{};
  for (const auto& row : ran_functions::function_counter_table::instance().snapshot()) {
    if (row.key.interface == ran_functions::counted_interface::e2 and row.key.ran_function_id == 3 and
        not row.key.subscription.has_value()) {
      result.first += row.controls_executed;
      result.second += row.controls_refused;
    }
  }
  return result;
}

TEST_F(e2_test_setup, ric_controls_are_counted_executed_or_refused)
{
  e2->handle_e2_tnl_connection_request();
  const auto before = e2_rc_controls();

  e2->handle_message(generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list()));
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.plmn_octets = std::vector<uint8_t>{0xaa, 0xaa, 0xaa};
  e2->handle_message(
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding));
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);

  const auto after = e2_rc_controls();
  EXPECT_EQ(after.first, before.first + 1);
  EXPECT_EQ(after.second, before.second + 1);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_invalid_plmn)
{
  e2->handle_e2_tnl_connection_request();

  // BCD digits 0xa to 0xf do not encode a valid PLMN identity.
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.plmn_octets = std::vector<uint8_t>{0xaa, 0xaa, 0xaa};

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_oversized_sd)
{
  e2->handle_e2_tnl_connection_request();

  // An SD is an OCTET STRING (SIZE(3)), as per TS 38.473, Section 9.3.1.38.
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.sd_octets = std::vector<uint8_t>{0x01, 0x00, 0x00, 0x00};

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_out_of_range_prb_ratio)
{
  e2->handle_e2_tnl_connection_request();

  // A PRB policy ratio is an INTEGER (0..100), as per O-RAN.WG3.TS.E2SM-RC, Section 8.4.3.6.
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.min_prb_ratio = -1;

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_oversized_sst)
{
  e2->handle_e2_tnl_connection_request();

  // An SST is an OCTET STRING (SIZE(1)), as per TS 38.473, Section 9.3.1.38.
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.sst_octets = std::vector<uint8_t>{0x01, 0x00};

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_ran_parameter_structure)
{
  e2->handle_e2_tnl_connection_request();

  // A PLMN identity is defined as an element, so a structure must not be read as one.
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.plmn_as_structure = true;

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_wrong_ran_parameter_value_type)
{
  e2->handle_e2_tnl_connection_request();

  // A PLMN identity is defined as an octet string. Reading an integer as one would reinterpret its storage.
  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.plmn_as_integer = true;

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_absent_ran_parameter_value)
{
  e2->handle_e2_tnl_connection_request();

  rrm_policy_member_raw_encoding raw_encoding;
  raw_encoding.plmn_value_absent = true;

  e2_message request_msg =
      generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list(), raw_encoding);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_policy_member_without_group)
{
  e2->handle_e2_tnl_connection_request();

  // A RRM Policy Member (param 6) belongs to a RRM Policy Ratio Group (param 2).
  e2_message request_msg = generate_ric_control_request_style2_action6_flat(test_logger, {6});
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_plmn_without_policy_member)
{
  e2->handle_e2_tnl_connection_request();

  // A PLMN identity (param 7) belongs to a RRM Policy Member (param 6).
  e2_message request_msg = generate_ric_control_request_style2_action6_flat(test_logger, {2, 7});
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_truncated_header)
{
  e2->handle_e2_tnl_connection_request();

  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list());
  auto&      hdr         = request_msg.pdu.init_msg().value.ric_ctrl_request()->ric_ctrl_hdr;
  ASSERT_TRUE(hdr.resize(hdr.size() - 1));
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  ASSERT_TRUE(du_rc_param_configurator->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_rejects_truncated_message)
{
  e2->handle_e2_tnl_connection_request();

  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list());
  auto&      ctrl_msg    = request_msg.pdu.init_msg().value.ric_ctrl_request()->ric_ctrl_msg;
  ASSERT_TRUE(ctrl_msg.resize(ctrl_msg.size() - 1));
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  ASSERT_TRUE(du_rc_param_configurator->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_fail)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request(test_logger, 2, 6, 1, 12);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  auto ack = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(ack->ran_function_id, 3);
  // A control message without an RRM Policy Ratio Group is invalid, as the other content errors of the message.
  ASSERT_EQ(ack->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  ASSERT_EQ(ack->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
  e2->handle_e2_disconnection_request();
}

/// A slice-level PRB quota selects no UE: a control whose header names a UE that the DU no longer has applies the
/// quota to its slices all the same.
TEST_F(e2_test_setup, a_slice_quota_control_that_names_a_ue_that_is_gone_is_applied)
{
  e2->handle_e2_tnl_connection_request();
  static_cast<dummy_f1ap_ue_id_translator&>(*f1ap_ue_id_mapper).ues_present = false;

  e2->handle_message(generate_ric_control_request_style2_action6(test_logger, make_single_member_policy_list()));

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(msg.pdu.successful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::successful_outcome_c::types_opts::ric_ctrl_ack);
  ASSERT_EQ(slice_policy->config.rrm_policy_ratio_list.size(), 1U);
  EXPECT_EQ(*slice_policy->config.rrm_policy_ratio_list[0].maximum_ratio, 20U);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_packed)
{
  e2->handle_e2_tnl_connection_request();
  uint8_t e2ap_ctrl_req[] = {
      0x00, 0x04, 0x00, 0x78, 0x00, 0x00, 0x05, 0x00, 0x1d, 0x00, 0x05, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x05,
      0x00, 0x02, 0x00, 0x03, 0x00, 0x16, 0x00, 0x09, 0x08, 0x01, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x05, 0x00,
      0x17, 0x00, 0x50, 0x4f, 0x00, 0x00, 0x01, 0x00, 0x00, 0x60, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x01, 0x44,
      0x00, 0x03, 0x00, 0x02, 0x44, 0x00, 0x00, 0x00, 0x04, 0x60, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x05, 0x44,
      0x00, 0x01, 0x00, 0x06, 0x2a, 0x00, 0x03, 0x21, 0xf3, 0x54, 0x00, 0x07, 0x44, 0x00, 0x01, 0x00, 0x08, 0x2a,
      0x00, 0x01, 0x16, 0x00, 0x09, 0x2a, 0x00, 0x03, 0x00, 0x00, 0x21, 0x00, 0x0a, 0x28, 0x80, 0x01, 0x0a, 0x00,
      0x0b, 0x28, 0x80, 0x01, 0x1e, 0x00, 0x0c, 0x28, 0x80, 0x01, 0x64, 0x00, 0x15, 0x00, 0x01, 0x40};
  byte_buffer e2ap_ctrl_req_buf = byte_buffer::create(e2ap_ctrl_req, e2ap_ctrl_req + sizeof(e2ap_ctrl_req)).value();
  packer->handle_packed_pdu(std::move(e2ap_ctrl_req_buf));

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  e2->handle_e2_disconnection_request();

  const auto& ctrl_config = slice_policy->config;

  ASSERT_EQ(ctrl_config.rrm_policy_ratio_list.size(), 1);
  const auto& rrm_policy_ratio = ctrl_config.rrm_policy_ratio_list[0];
  ASSERT_EQ(*rrm_policy_ratio.minimum_ratio, 10);
  ASSERT_EQ(*rrm_policy_ratio.maximum_ratio, 30);
  ASSERT_EQ(*rrm_policy_ratio.dedicated_ratio, 100);
  ASSERT_EQ(rrm_policy_ratio.policy_members_list.size(), 1);
  const auto& policy_member = rrm_policy_ratio.policy_members_list[0];
  ASSERT_EQ(policy_member.plmn_id.to_string(), "12345");
  ASSERT_EQ(policy_member.s_nssai.sst.value(), 22);
  ASSERT_EQ(policy_member.s_nssai.sd.value(), 33);
}

TEST_F(e2_test_setup, ric_control_procedure_ho)
{
  e2->handle_e2_tnl_connection_request();
  uint8_t     e2_ctrl_req[] = {0x00, 0x04, 0x00, 0x53, 0x00, 0x00, 0x05, 0x00, 0x1d, 0x00, 0x05, 0x00, 0x00, 0x01, 0x00,
                               0x00, 0x00, 0x05, 0x00, 0x02, 0x00, 0x03, 0x00, 0x16, 0x00, 0x13, 0x12, 0x00, 0x40, 0x00,
                               0x07, 0x00, 0x00, 0xf1, 0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x03, 0x00, 0x00, 0x00,
                               0x00, 0x17, 0x00, 0x21, 0x20, 0x00, 0x00, 0x01, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00, 0x01,
                               0x44, 0x00, 0x00, 0x00, 0x02, 0x44, 0x00, 0x00, 0x00, 0x03, 0x2a, 0x00, 0x09, 0x00, 0x00,
                               0xf1, 0x10, 0x00, 0x00, 0x01, 0x9b, 0x10, 0x00, 0x15, 0x00, 0x01, 0x40};
  byte_buffer e2_ctrl_req_buf = byte_buffer::create(e2_ctrl_req, e2_ctrl_req + sizeof(e2_ctrl_req)).value();
  packer->handle_packed_pdu(std::move(e2_ctrl_req_buf));
  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_ho_translates_plmn_identities)
{
  e2->handle_e2_tnl_connection_request();

  // A PLMN other than the default one the GUAMI and the target cell carry when they are left untranslated.
  const plmn_identity plmn = plmn_identity::parse("00102").value();

  e2_message request_msg = generate_ric_control_request_style3_action1(test_logger, plmn.to_bytes(), {plmn.to_bytes()});
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(cu_rc_param_configurator->last_guami.plmn, plmn);
  ASSERT_EQ(cu_rc_param_configurator->last_handover_req.cgi.plmn_id, plmn);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_ho_rejects_invalid_guami_plmn)
{
  e2->handle_e2_tnl_connection_request();

  const plmn_identity plmn = plmn_identity::parse("00102").value();

  // BCD digits 0xa to 0xf do not encode a valid PLMN identity.
  e2_message request_msg = generate_ric_control_request_style3_action1(
      test_logger, std::array<uint8_t, 3>{0xaa, 0xaa, 0xaa}, {plmn.to_bytes()});
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  // A UE must not be looked up, let alone handed over, on a GUAMI that could not be translated.
  ASSERT_FALSE(cu_rc_param_configurator->ue_index_requested);
  ASSERT_FALSE(cu_rc_param_configurator->handover_triggered);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_ho_rejects_invalid_target_cell)
{
  e2->handle_e2_tnl_connection_request();

  const plmn_identity plmn = plmn_identity::parse("00102").value();

  // BCD digits 0xa to 0xf do not encode a valid PLMN identity. The valid target the request names first must not be
  // handed over to in its place.
  e2_message request_msg = generate_ric_control_request_style3_action1(
      test_logger, plmn.to_bytes(), {plmn.to_bytes(), std::array<uint8_t, 3>{0xaa, 0xaa, 0xaa}});
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  ASSERT_FALSE(cu_rc_param_configurator->handover_triggered);
  e2->handle_e2_disconnection_request();
}

namespace {

/// Selects the content of the RIC Control Ack Request IE of a RIC CONTROL REQUEST.
enum class ack_request { absent, ack, no_ack };

void set_ack_request(e2_message& request_msg, ack_request ack_ie)
{
  auto& request                         = request_msg.pdu.init_msg().value.ric_ctrl_request();
  request->ric_ctrl_ack_request_present = ack_ie != ack_request::absent;
  request->ric_ctrl_ack_request.value   = ack_ie == ack_request::no_ack ? asn1::e2ap::ric_ctrl_ack_request_e::no_ack
                                                                        : asn1::e2ap::ric_ctrl_ack_request_e::ack;
}

/// Returns a PRB-quota list that the E2SM-RC control service accepts.
std::vector<rrm_policy_ratio_group> make_rrm_policy_ratio_list()
{
  rrm_policy_ratio_group group;
  group.minimum_ratio   = 10;
  group.maximum_ratio   = 20;
  group.dedicated_ratio = 30;
  group.policy_members_list.resize(1);
  group.policy_members_list[0].plmn_id = plmn_identity::parse("11111").value();
  group.policy_members_list[0].s_nssai = s_nssai_t{slice_service_type{1}, slice_differentiator::create(1).value()};
  return {group};
}

} // namespace

TEST_F(e2_test_setup, ric_control_procedure_without_ack_request_is_acknowledged)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  set_ack_request(request_msg, ack_request::absent);
  e2->handle_message(request_msg);

  e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(msg.pdu.successful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::successful_outcome_c::types_opts::ric_ctrl_ack);
  ASSERT_EQ(slice_policy->config.rrm_policy_ratio_list.size(), 1);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_with_no_ack_request_is_not_acknowledged)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  set_ack_request(request_msg, ack_request::no_ack);
  e2->handle_message(request_msg);

  // Neither a RIC CONTROL ACKNOWLEDGE nor a RIC CONTROL FAILURE is sent.
  const e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_NE(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_NE(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);

  // The control is executed all the same.
  ASSERT_EQ(slice_policy->config.rrm_policy_ratio_list.size(), 1);
  e2->handle_e2_disconnection_request();
}

namespace {

/// Returns whether the last PDU sent by the E2 agent is a RIC CONTROL FAILURE.
bool is_ric_control_failure(const e2_message& msg)
{
  return msg.pdu.type().value == asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome and
         msg.pdu.unsuccessful_outcome().value.type() ==
             asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail;
}

} // namespace

TEST_F(e2_test_setup, ric_control_procedure_failure_is_reported_without_ack_request)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request(test_logger, 2, 6, 1, 12);
  set_ack_request(request_msg, ack_request::absent);
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_failure_is_reported_with_no_ack_request)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request(test_logger, 2, 6, 1, 12);
  set_ack_request(request_msg, ack_request::no_ack);
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  e2->handle_e2_disconnection_request();
}

namespace {

/// Returns the RIC Request cause of the RIC CONTROL FAILURE sent by the E2 agent.
asn1::e2ap::cause_ric_request_e::options get_ric_request_cause(const e2_message& msg)
{
  const auto& failure = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  EXPECT_EQ(failure->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  return failure->cause.ric_request().value;
}

} // namespace

TEST_F(e2_test_setup, ric_control_procedure_with_unknown_ran_function_is_failed)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  request_msg.pdu.init_msg().value.ric_ctrl_request()->ran_function_id = 99;
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  ASSERT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ran_function_id_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_with_unknown_control_style_is_failed)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request(test_logger, 99, 6, 1, 12);
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  ASSERT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::action_not_supported);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, the_sps_action_that_the_du_cannot_apply_is_refused_as_not_supported)
{
  // CONTROL style 2 action 3 (SPS parameters configuration): the scheduler has no downlink semi-persistent scheduling,
  // so the DU neither advertises nor applies it.
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(generate_ric_control_request(test_logger, 2, 3, 1, 12));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::action_not_supported);
  EXPECT_TRUE(slice_policy->requests.empty());
  EXPECT_TRUE(du_rc_param_configurator->rrc_changes.empty());
  e2->handle_e2_disconnection_request();
}

namespace {

/// The six RAN parameters of a DRX setup of CONTROL style 2 action 1.
std::vector<test_ran_param> make_drx_params(int64_t on_duration, int64_t long_cycle, int64_t offset)
{
  using namespace e2sm_rc_ue_rrc_param;
  return {{drx::on_duration_timer, make_int_ran_param_value(on_duration)},
          {drx::inactivity_timer, make_int_ran_param_value(20)},
          {drx::retx_timer_dl, make_int_ran_param_value(8)},
          {drx::retx_timer_ul, make_int_ran_param_value(16)},
          {drx::long_cycle, make_int_ran_param_value(long_cycle)},
          {drx::long_start_offset, make_int_ran_param_value(offset)}};
}

} // namespace

TEST_F(e2_test_setup, a_drx_parameter_configuration_reaches_the_du_as_a_drx_of_the_ue)
{
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(generate_ric_control_request_rc(test_logger, 2, 1, make_drx_params(10, 160, 40)));

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  const odu::du_ue_rrc_config_change_request& change = du_rc_param_configurator->rrc_changes.back();
  // The UE is the one of the gNB-CU UE F1AP ID of the header.
  EXPECT_EQ(change.ue_id, int_to_gnb_du_ue_f1ap_id(4));
  ASSERT_TRUE(change.drx.has_value() and change.drx->has_value());
  const drx_config& drx = **change.drx;
  EXPECT_EQ(drx.on_duration_timer, std::chrono::milliseconds{10});
  EXPECT_EQ(drx.inactivity_timer, std::chrono::milliseconds{20});
  EXPECT_EQ(drx.retx_timer_dl, 8U);
  EXPECT_EQ(drx.retx_timer_ul, 16U);
  EXPECT_EQ(drx.long_cycle, std::chrono::milliseconds{160});
  EXPECT_EQ(drx.long_start_offset, std::chrono::milliseconds{40});
  EXPECT_FALSE(change.sr_period.has_value());
  EXPECT_FALSE(change.configured_grant.has_value());
  EXPECT_FALSE(change.mcs_table.has_value());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_drx_release_reaches_the_du_alone)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(
      generate_ric_control_request_rc(test_logger, 2, 1, {{drx::release, make_bool_ran_param_value(true)}}));
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  ASSERT_TRUE(du_rc_param_configurator->rrc_changes.back().drx.has_value());
  EXPECT_FALSE(du_rc_param_configurator->rrc_changes.back().drx->has_value());

  // A release with DRX parameters contradicts itself.
  std::vector<test_ran_param> params = make_drx_params(10, 160, 40);
  params.push_back({drx::release, make_bool_ran_param_value(true)});
  e2->handle_message(generate_ric_control_request_rc(test_logger, 2, 1, params));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, drx_parameters_out_of_the_value_sets_of_ts_38_331_are_refused_before_the_du)
{
  e2->handle_e2_tnl_connection_request();
  // On duration 7 ms is not a value of drx-onDurationTimer; offset 160 is not below the cycle; cycle 100 is not a
  // long cycle; a setup with a missing parameter is incomplete.
  std::vector<std::vector<test_ran_param>> invalid = {
      make_drx_params(7, 160, 40), make_drx_params(10, 160, 160), make_drx_params(10, 100, 0)};
  std::vector<test_ran_param> missing = make_drx_params(10, 160, 40);
  missing.pop_back();
  invalid.push_back(missing);
  std::vector<test_ran_param> wrong_type = make_drx_params(10, 160, 40);
  wrong_type[0].value                    = make_bool_ran_param_value(true);
  invalid.push_back(wrong_type);
  for (const auto& params : invalid) {
    e2->handle_message(generate_ric_control_request_rc(test_logger, 2, 1, params));
    ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
    EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
  }
  EXPECT_TRUE(du_rc_param_configurator->rrc_changes.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, an_sr_periodicity_configuration_reaches_the_du_in_slots)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(
      generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(80)}}));
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes.back().sr_period, sr_periodicity::sl_80);

  // 3 slots is not an SR periodicity of TS 38.331.
  e2->handle_message(
      generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(3)}}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_configured_grant_control_reaches_the_du_as_an_activation_or_a_release)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  for (bool active : {true, false}) {
    e2->handle_message(
        generate_ric_control_request_rc(test_logger, 2, 4, {{cg::activation, make_bool_ran_param_value(active)}}));
    ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
    EXPECT_EQ(du_rc_param_configurator->rrc_changes.back().configured_grant, active);
  }
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_cqi_table_configuration_reaches_the_du_as_the_mcs_table_that_it_sets)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  const std::array<pdsch_mcs_table, 3> expected = {
      pdsch_mcs_table::qam64, pdsch_mcs_table::qam256, pdsch_mcs_table::qam64LowSe};
  for (unsigned table = 1; table != 4; ++table) {
    e2->handle_message(
        generate_ric_control_request_rc(test_logger, 2, 5, {{cqi::table, make_int_ran_param_value(table)}}));
    ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
    EXPECT_EQ(du_rc_param_configurator->rrc_changes.back().mcs_table, expected[table - 1]);
  }
  // Table 4 (1024QAM) is valid but has no MCS table in the DU.
  e2->handle_message(generate_ric_control_request_rc(test_logger, 2, 5, {{cqi::table, make_int_ran_param_value(4)}}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes.size(), 3U);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, the_outcome_of_the_du_sets_the_cause_of_the_ric_control_failure)
{
  using namespace e2sm_rc_ue_rrc_param;
  using result_type = odu::du_ue_rrc_config_change_response::result_type;
  e2->handle_e2_tnl_connection_request();
  const std::vector<std::pair<result_type, asn1::e2ap::cause_ric_request_e::options>> cases = {
      {result_type::ue_not_found, asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid},
      {result_type::not_supported, asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute},
      {result_type::resources_unavailable, asn1::e2ap::cause_ric_request_e::function_res_limit},
      {result_type::cu_refused, asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute},
      {result_type::cu_timeout, asn1::e2ap::cause_ric_request_e::ctrl_timer_expired}};
  for (const auto& [result, cause] : cases) {
    du_rc_param_configurator->next_rrc_change_response.result = result;
    e2->handle_message(
        generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(40)}}));
    ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
    EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), cause);
  }
  // Busy is a processing overload.
  du_rc_param_configurator->next_rrc_change_response.result = result_type::busy;
  e2->handle_message(
      generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(40)}}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  const auto& failure = e2_client->last_tx_e2_pdu.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(failure->cause.type().value, asn1::e2ap::cause_c::types_opts::misc);
  EXPECT_EQ(failure->cause.misc().value, asn1::e2ap::cause_misc_e::ctrl_processing_overload);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_ue_rrc_control_needs_a_gnb_du_ue_id_and_its_own_ran_parameters)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  // A gNB UE ID does not name a UE of the DU.
  e2->handle_message(generate_ric_control_request_rc(
      test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(40)}}, /*gnb_ue_id=*/true));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  // A parameter of another action is not one of the action.
  e2->handle_message(generate_ric_control_request_rc(test_logger, 2, 2, {{77, make_int_ran_param_value(40)}}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  // A parameter twice.
  e2->handle_message(generate_ric_control_request_rc(
      test_logger,
      2,
      2,
      {{sr::periodicity, make_int_ran_param_value(40)}, {sr::periodicity, make_int_ran_param_value(80)}}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_TRUE(du_rc_param_configurator->rrc_changes.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_handover_to_a_cell_of_another_gnb_goes_through_xn_or_ng)
{
  e2->handle_e2_tnl_connection_request();
  // The target cell is not a cell of this CU-CP.
  cu_rc_param_configurator->target_du_index = cu_cp_du_index_t::invalid;
  const plmn_identity plmn                  = plmn_identity::parse("00102").value();
  e2->handle_message(generate_ric_control_request_style3_action1(test_logger, plmn.to_bytes(), {plmn.to_bytes()}));

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_FALSE(cu_rc_param_configurator->handover_triggered);
  ASSERT_TRUE(cu_rc_param_configurator->inter_cu_handover_target.has_value());
  EXPECT_EQ(cu_rc_param_configurator->inter_cu_handover_target->plmn_id, plmn);

  // A cell that is neither of this CU-CP nor a known neighbour of another gNB is refused.
  cu_rc_param_configurator->inter_cu_handover_accepted = false;
  e2->handle_message(generate_ric_control_request_style3_action1(test_logger, plmn.to_bytes(), {plmn.to_bytes()}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, an_rrc_connection_release_releases_the_ue_to_idle)
{
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(generate_ric_control_request_rc(test_logger, 4, 4, {}, /*gnb_ue_id=*/true));

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_TRUE(cu_rc_param_configurator->released_ue.has_value());
  EXPECT_EQ(*cu_rc_param_configurator->released_ue, uint_to_ue_index(1));
  EXPECT_FALSE(cu_rc_param_configurator->release_redirect.has_value());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, an_rrc_connection_release_can_redirect_the_ue_to_an_nr_carrier)
{
  using param = e2sm_rc_ue_release_param;
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(generate_ric_control_request_rc(
      test_logger,
      4,
      4,
      {{static_cast<uint64_t>(param::redirect_nr_arfcn), make_int_ran_param_value(632628)},
       {static_cast<uint64_t>(param::redirect_ssb_scs_khz), make_int_ran_param_value(30)}},
      /*gnb_ue_id=*/true));

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_TRUE(cu_rc_param_configurator->release_redirect.has_value());
  EXPECT_EQ(cu_rc_param_configurator->release_redirect->arfcn, 632628U);
  EXPECT_EQ(cu_rc_param_configurator->release_redirect->ssb_scs, subcarrier_spacing::kHz30);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, an_rrc_connection_release_that_cannot_be_served_is_refused)
{
  using param = e2sm_rc_ue_release_param;
  e2->handle_e2_tnl_connection_request();
  // A subcarrier spacing without a carrier, an SSB spacing of 60 kHz, an ARFCN beyond ARFCN-ValueNR.
  const std::vector<std::vector<test_ran_param>> invalid = {
      {{static_cast<uint64_t>(param::redirect_ssb_scs_khz), make_int_ran_param_value(30)}},
      {{static_cast<uint64_t>(param::redirect_nr_arfcn), make_int_ran_param_value(632628)},
       {static_cast<uint64_t>(param::redirect_ssb_scs_khz), make_int_ran_param_value(60)}},
      {{static_cast<uint64_t>(param::redirect_nr_arfcn), make_int_ran_param_value(3279166)}}};
  for (const auto& params : invalid) {
    e2->handle_message(generate_ric_control_request_rc(test_logger, 4, 4, params, /*gnb_ue_id=*/true));
    ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
    EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
  }
  EXPECT_FALSE(cu_rc_param_configurator->released_ue.has_value());

  // A UE that the CU-CP cannot release now (a handover runs).
  cu_rc_param_configurator->release_accepted = false;
  e2->handle_message(generate_ric_control_request_rc(test_logger, 4, 4, {}, /*gnb_ue_id=*/true));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, ric_control_procedure_with_unsupported_request_is_failed)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());

  // The control header of style 2 is paired with a control message format that the style does not use.
  asn1::e2sm::e2sm_rc_ctrl_msg_s ctrl_msg;
  ctrl_msg.ric_ctrl_msg_formats.set_ctrl_msg_format4();
  ocudu::byte_buffer ctrl_msg_buff;
  asn1::bit_ref      bref(ctrl_msg_buff);
  ASSERT_EQ(asn1::pack(bref, ctrl_msg), asn1::OCUDUASN_SUCCESS);
  auto& request = request_msg.pdu.init_msg().value.ric_ctrl_request();
  ASSERT_TRUE(request->ric_ctrl_msg.resize(ctrl_msg_buff.length()));
  std::copy(ctrl_msg_buff.begin(), ctrl_msg_buff.end(), request->ric_ctrl_msg.begin());
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  ASSERT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
  ASSERT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

namespace {

/// Service model that serves call processes, wrapping another one: its controls with a RIC Call Process ID go through.
class call_process_serving_e2sm final : public e2sm_interface
{
public:
  explicit call_process_serving_e2sm(e2sm_interface& inner_) : inner(inner_) {}

  e2sm_handler& get_e2sm_packer() override { return inner.get_e2sm_packer(); }
  bool          action_supported(const asn1::e2ap::ric_action_to_be_setup_item_s& ric_action) override
  {
    return inner.action_supported(ric_action);
  }
  std::unique_ptr<e2sm_report_service> get_e2sm_report_service(const byte_buffer& action_definition) override
  {
    return inner.get_e2sm_report_service(action_definition);
  }
  bool add_e2sm_control_service(std::unique_ptr<e2sm_control_service> control_service) override
  {
    return inner.add_e2sm_control_service(std::move(control_service));
  }
  e2sm_control_service* get_e2sm_control_service(const e2sm_ric_control_request& req) override
  {
    return inner.get_e2sm_control_service(req);
  }
  bool serves_call_processes() const override { return true; }

private:
  e2sm_interface& inner;
};

void add_call_process_id(e2_message& msg, uint64_t id)
{
  auto& request                        = msg.pdu.init_msg().value.ric_ctrl_request();
  request->ric_call_process_id_present = true;
  request->ric_call_process_id.from_number(id);
}

} // namespace

TEST_F(e2_test_setup, a_call_process_id_to_rc_is_refused_before_decoding)
{
  // No RAN function of the node serves INSERT: a RIC Call Process ID names no call process of the node. CONTROL style
  // 2 advertises no format of it, although the specification allows one for the style.
  ASSERT_FALSE(e2sm_rc_control_service(2).get_control_style_definition().ric_call_process_id_format_type_present);
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_call_process_id(request_msg, 0x0a0b0c);
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu),
            asn1::e2ap::cause_ric_request_e::ric_call_process_id_invalid);
  // The failure carries the RIC Call Process ID of the request.
  const auto& failure = e2_client->last_tx_e2_pdu.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_TRUE(failure->ric_call_process_id_present);
  EXPECT_EQ(failure->ric_call_process_id.to_number(), 0x0a0b0cU);
  EXPECT_FALSE(failure->ric_ctrl_outcome_present);
  EXPECT_TRUE(slice_policy->requests.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, the_call_process_id_failure_round_trips_with_the_identifier)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_call_process_id(request_msg, 0x0102030405);
  const auto& sent_id = request_msg.pdu.init_msg().value.ric_ctrl_request()->ric_call_process_id;
  e2->handle_message(request_msg);
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));

  // The failure packs, and the octets read back to the same cause and identifier.
  byte_buffer   octets;
  asn1::bit_ref writer(octets);
  ASSERT_EQ(asn1::pack(writer, e2_client->last_tx_e2_pdu.pdu), asn1::OCUDUASN_SUCCESS);
  asn1::e2ap::e2ap_pdu_c decoded;
  asn1::cbit_ref         reader(octets);
  ASSERT_EQ(asn1::unpack(decoded, reader), asn1::OCUDUASN_SUCCESS);
  ASSERT_EQ(decoded.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const auto& failure = decoded.unsuccessful_outcome().value.ric_ctrl_fail();
  EXPECT_EQ(failure->ric_request_id.ric_requestor_id,
            request_msg.pdu.init_msg().value.ric_ctrl_request()->ric_request_id.ric_requestor_id);
  ASSERT_EQ(failure->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  EXPECT_EQ(failure->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::ric_call_process_id_invalid);
  ASSERT_TRUE(failure->ric_call_process_id_present);
  EXPECT_TRUE(std::equal(
      failure->ric_call_process_id.begin(), failure->ric_call_process_id.end(), sent_id.begin(), sent_id.end()));
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_function_that_serves_call_processes_receives_a_control_with_a_call_process_id)
{
  // The RC function of the fixture, as a service model that would serve INSERT: the check lets the control through,
  // and the control service decides on it.
  e2sm_interface* rc = e2sm_mngr->get_e2sm_interface(3);
  ASSERT_NE(rc, nullptr);
  e2sm_manager manager(test_logger);
  manager.add_e2sm_service("1.3.6.1.4.1.53148.1.1.2.3", std::make_unique<call_process_serving_e2sm>(*rc));
  manager.add_supported_ran_function(3, "1.3.6.1.4.1.53148.1.1.2.3");

  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_call_process_id(request_msg, 1);
  e2_message               sent;
  dummy_e2_tx_pdu_notifier notifier(sent, []() {});
  e2_ric_control_request   request;
  request.request            = request_msg.pdu.init_msg().value.ric_ctrl_request();
  async_task<void>         t = launch_async<e2ap_ric_control_procedure>(request, notifier, manager, test_logger);
  lazy_task_launcher<void> launcher(t);
  task_worker.run_pending_tasks();
  ASSERT_EQ(slice_policy->requests.size(), 1U);
}

TEST_F(e2_test_setup, ric_control_failure_carries_the_control_outcome)
{
  e2_message                 sent_msg;
  dummy_e2_tx_pdu_notifier   notifier(sent_msg, []() {});
  e2_ric_control_request     request = {};
  e2ap_ric_control_procedure procedure(request, notifier, *e2sm_mngr, test_logger);

  const std::array<uint8_t, 3> outcome = {0x01, 0x02, 0x03};
  e2_ric_control_response      response;
  response.success                           = false;
  response.failure->cause.set_misc().value   = asn1::e2ap::cause_misc_e::options::unspecified;
  response.failure->ric_ctrl_outcome_present = true;
  ASSERT_TRUE(response.failure->ric_ctrl_outcome.resize(outcome.size()));
  std::copy(outcome.begin(), outcome.end(), response.failure->ric_ctrl_outcome.begin());
  procedure.send_e2_ric_control_failure(request, response);

  ASSERT_TRUE(is_ric_control_failure(sent_msg));
  const auto& failure = sent_msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_TRUE(failure->ric_ctrl_outcome_present);
  ASSERT_EQ(failure->ric_ctrl_outcome.size(), outcome.size());
  ASSERT_TRUE(std::equal(outcome.begin(), outcome.end(), failure->ric_ctrl_outcome.begin()));
}

TEST_F(e2_test_setup, ric_control_failure_without_control_outcome_carries_none)
{
  e2_message                 sent_msg;
  dummy_e2_tx_pdu_notifier   notifier(sent_msg, []() {});
  e2_ric_control_request     request = {};
  e2ap_ric_control_procedure procedure(request, notifier, *e2sm_mngr, test_logger);

  e2_ric_control_response response;
  response.success                         = false;
  response.failure->cause.set_misc().value = asn1::e2ap::cause_misc_e::options::unspecified;
  procedure.send_e2_ric_control_failure(request, response);

  ASSERT_TRUE(is_ric_control_failure(sent_msg));
  ASSERT_FALSE(sent_msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail()->ric_ctrl_outcome_present);
}

TEST(e2sm_ccc_ric_control_response_test, failure_outcome_is_packed_in_the_failure)
{
  e2sm_ric_control_response e2sm_response;
  e2sm_response.service_model            = e2sm_service_model_t::CCC;
  e2sm_response.success                  = false;
  e2sm_response.ric_ctrl_outcome_present = true;
  asn1::e2sm_ccc::ctrl_outcome_format_c outcome;
  outcome.set_ctrl_outcome_format2();
  e2sm_response.ric_ctrl_outcome       = outcome;
  e2sm_response.cause.set_misc().value = asn1::e2ap::cause_misc_e::options::unspecified;

  e2sm_ccc_asn1_packer    packer;
  e2_ric_control_response e2_response = packer.pack_ric_control_response(e2sm_response);

  ASSERT_FALSE(e2_response.success);
  ASSERT_TRUE(e2_response.failure->ric_ctrl_outcome_present);
  ASSERT_GT(e2_response.failure->ric_ctrl_outcome.size(), 0);
  ASSERT_FALSE(e2_response.ack->ric_ctrl_outcome_present);
  ASSERT_EQ(e2_response.ack->ric_ctrl_outcome.size(), 0);
}

TEST(e2sm_ccc_ric_control_response_test, outcome_is_a_ric_control_outcome_with_its_format)
{
  // The O-RAN schema of E2SM-CCC: RIC-Control-Outcome ::= {controlOutcomeFormat: ControlOutcomeFormat}.
  e2sm_ric_control_response e2sm_response;
  e2sm_response.service_model            = e2sm_service_model_t::CCC;
  e2sm_response.success                  = true;
  e2sm_response.ric_ctrl_outcome_present = true;
  asn1::e2sm_ccc::ctrl_outcome_format_c outcome;
  outcome.set_ctrl_outcome_format2();
  e2sm_response.ric_ctrl_outcome = outcome;

  e2sm_ccc_asn1_packer    packer;
  e2_ric_control_response e2_response = packer.pack_ric_control_response(e2sm_response);
  ASSERT_TRUE(e2_response.success);
  ASSERT_TRUE(e2_response.ack->ric_ctrl_outcome_present);
  const std::string json(e2_response.ack->ric_ctrl_outcome.begin(), e2_response.ack->ric_ctrl_outcome.end());
  EXPECT_EQ(json.rfind(R"({"controlOutcomeFormat":{"listOfCellsForControlOutcome":[)", 0), 0U) << json;
}

TEST(e2sm_ccc_ric_control_request_test, a_message_that_is_not_json_under_a_valid_header_is_an_invalid_message)
{
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("TEST");
  e2sm_ccc_asn1_packer    packer;
  auto                    ccc    = std::make_unique<e2sm_ccc_impl>(logger, packer);
  auto                    style2 = std::make_unique<e2sm_ccc_control_service_style_2>();
  packer.add_e2sm_control_service(style2.get());
  ccc->add_e2sm_control_service(std::move(style2));
  e2sm_manager manager(logger);
  manager.add_e2sm_service(e2sm_ccc_asn1_packer::oid, std::move(ccc));
  manager.add_supported_ran_function(e2sm_ccc_asn1_packer::ran_func_id, e2sm_ccc_asn1_packer::oid);

  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  auto& req                            = msg.pdu.init_msg().value.ric_ctrl_request();
  req->ran_function_id                 = e2sm_ccc_asn1_packer::ran_func_id;
  req->ric_request_id.ric_requestor_id = 1;
  const std::string header             = R"({"controlHeaderFormat":{"ricStyleType":2}})";
  const std::string message            = "{not json";
  ASSERT_TRUE(req->ric_ctrl_hdr.resize(header.size()));
  std::copy(header.begin(), header.end(), req->ric_ctrl_hdr.begin());
  ASSERT_TRUE(req->ric_ctrl_msg.resize(message.size()));
  std::copy(message.begin(), message.end(), req->ric_ctrl_msg.begin());

  // The header reads: the request names its style, and carries no message of the service model.
  e2sm_ric_control_request unpacked = packer.handle_packed_ric_control_request(req);
  EXPECT_NE(std::get_if<asn1::e2sm_ccc::ric_ctrl_hdr_s>(&unpacked.request_ctrl_hdr), nullptr);
  EXPECT_EQ(std::get_if<asn1::e2sm_ccc::ric_ctrl_msg_s>(&unpacked.request_ctrl_msg), nullptr);

  e2_message               sent;
  dummy_e2_tx_pdu_notifier notifier(sent, []() {});
  e2_ric_control_request   request;
  request.request            = req;
  async_task<void>         t = launch_async<e2ap_ric_control_procedure>(request, notifier, manager, logger);
  lazy_task_launcher<void> launcher(t);
  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(is_ric_control_failure(sent));
  EXPECT_EQ(get_ric_request_cause(sent), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
}

TEST(e2sm_ccc_ric_control_request_test, a_header_that_does_not_decode_is_an_invalid_message)
{
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("TEST");
  e2sm_ccc_asn1_packer    packer;
  auto                    ccc    = std::make_unique<e2sm_ccc_impl>(logger, packer);
  auto                    style2 = std::make_unique<e2sm_ccc_control_service_style_2>();
  packer.add_e2sm_control_service(style2.get());
  ccc->add_e2sm_control_service(std::move(style2));
  e2sm_manager manager(logger);
  manager.add_e2sm_service(e2sm_ccc_asn1_packer::oid, std::move(ccc));
  manager.add_supported_ran_function(e2sm_ccc_asn1_packer::ran_func_id, e2sm_ccc_asn1_packer::oid);

  // Neither a JSON document nor a RIC-Control-Header: the request is the same invalid control as one whose message
  // does not read, not a request for a style that the node does not serve.
  for (const std::string& header :
       {std::string("{not json"), std::string(R"({"controlHeaderFormat":{"unknown":2}})")}) {
    SCOPED_TRACE(header);
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
    auto& req                            = msg.pdu.init_msg().value.ric_ctrl_request();
    req->ran_function_id                 = e2sm_ccc_asn1_packer::ran_func_id;
    req->ric_request_id.ric_requestor_id = 1;
    const std::string message            = "{}";
    ASSERT_TRUE(req->ric_ctrl_hdr.resize(header.size()));
    std::copy(header.begin(), header.end(), req->ric_ctrl_hdr.begin());
    ASSERT_TRUE(req->ric_ctrl_msg.resize(message.size()));
    std::copy(message.begin(), message.end(), req->ric_ctrl_msg.begin());

    EXPECT_FALSE(packer.handle_packed_ric_control_request(req).decoded);

    e2_message               sent;
    dummy_e2_tx_pdu_notifier notifier(sent, []() {});
    e2_ric_control_request   request;
    request.request            = req;
    async_task<void>         t = launch_async<e2ap_ric_control_procedure>(request, notifier, manager, logger);
    lazy_task_launcher<void> launcher(t);
    ASSERT_TRUE(t.ready());
    ASSERT_TRUE(is_ric_control_failure(sent));
    EXPECT_EQ(get_ric_request_cause(sent), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
  }
}

TEST(e2sm_ccc_ric_control_request_test, a_control_with_a_call_process_id_is_refused_before_decoding)
{
  ocudulog::basic_logger& logger = ocudulog::fetch_basic_logger("TEST");
  e2sm_ccc_asn1_packer    packer;
  auto                    ccc    = std::make_unique<e2sm_ccc_impl>(logger, packer);
  auto                    style2 = std::make_unique<e2sm_ccc_control_service_style_2>();
  packer.add_e2sm_control_service(style2.get());
  ccc->add_e2sm_control_service(std::move(style2));
  e2sm_manager manager(logger);
  manager.add_e2sm_service(e2sm_ccc_asn1_packer::oid, std::move(ccc));
  manager.add_supported_ran_function(e2sm_ccc_asn1_packer::ran_func_id, e2sm_ccc_asn1_packer::oid);

  // Neither header nor message reads: the refusal comes before the service model decodes them.
  e2_message msg;
  msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
  auto& req                            = msg.pdu.init_msg().value.ric_ctrl_request();
  req->ran_function_id                 = e2sm_ccc_asn1_packer::ran_func_id;
  req->ric_request_id.ric_requestor_id = 1;
  req->ric_call_process_id_present     = true;
  req->ric_call_process_id.from_number(5);
  const std::string text = "{not json";
  ASSERT_TRUE(req->ric_ctrl_hdr.resize(text.size()));
  std::copy(text.begin(), text.end(), req->ric_ctrl_hdr.begin());
  ASSERT_TRUE(req->ric_ctrl_msg.resize(text.size()));
  std::copy(text.begin(), text.end(), req->ric_ctrl_msg.begin());

  e2_message               sent;
  dummy_e2_tx_pdu_notifier notifier(sent, []() {});
  e2_ric_control_request   request;
  request.request            = req;
  async_task<void>         t = launch_async<e2ap_ric_control_procedure>(request, notifier, manager, logger);
  lazy_task_launcher<void> launcher(t);
  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(is_ric_control_failure(sent));
  EXPECT_EQ(get_ric_request_cause(sent), asn1::e2ap::cause_ric_request_e::ric_call_process_id_invalid);
  const auto& failure = sent.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_TRUE(failure->ric_call_process_id_present);
  EXPECT_EQ(failure->ric_call_process_id.to_number(), 5U);
}

namespace {

/// Records the operator configurations that reach the DU, and applies each of them.
class recording_du_configurator : public dummy_du_configurator
{
public:
  async_task<odu::du_param_config_response> handle_operator_config(const odu::du_param_config_request& req,
                                                                   task_executor&                      exec) override
  {
    applied.push_back(req);
    return launch_async([](coro_context<async_task<odu::du_param_config_response>>& ctx) {
      CORO_BEGIN(ctx);
      CORO_RETURN(odu::du_param_config_response{true});
    });
  }

  std::vector<odu::du_param_config_request> applied;
};

/// Runs the RIC Control procedure against an E2 agent that serves E2SM-CCC alone, as the DU builds it.
class e2sm_ccc_ric_control_procedure_test : public ::testing::Test
{
protected:
  e2sm_ccc_ric_control_procedure_test()
  {
    auto service = std::make_unique<e2sm_ccc_control_service_style_2>();
    service->add_e2sm_rc_control_action_executor(
        std::make_unique<e2sm_ccc_control_o_rrm_policy_ratio_executor>(du_configurator, worker));
    packer.add_e2sm_control_service(service.get());
    auto iface = std::make_unique<e2sm_ccc_impl>(logger, packer);
    iface->add_e2sm_control_service(std::move(service));
    e2sm_mngr.add_e2sm_service(e2sm_ccc_asn1_packer::oid, std::move(iface));
    e2sm_mngr.add_supported_ran_function(e2sm_ccc_asn1_packer::ran_func_id, e2sm_ccc_asn1_packer::oid);
  }

  /// Sends a RIC Control Request whose header and message are the given JSON documents.
  void run_control_request(const std::string& hdr_json, const std::string& msg_json)
  {
    e2_ric_control_request request;
    request.request->ran_function_id = e2sm_ccc_asn1_packer::ran_func_id;
    ASSERT_TRUE(request.request->ric_ctrl_hdr.resize(hdr_json.size()));
    std::copy(hdr_json.begin(), hdr_json.end(), request.request->ric_ctrl_hdr.begin());
    ASSERT_TRUE(request.request->ric_ctrl_msg.resize(msg_json.size()));
    std::copy(msg_json.begin(), msg_json.end(), request.request->ric_ctrl_msg.begin());

    async_task<void>         task = launch_async<e2ap_ric_control_procedure>(request, notifier, e2sm_mngr, logger);
    lazy_task_launcher<void> launcher(task);
    ASSERT_TRUE(task.ready());
  }

  ocudulog::basic_logger&   logger = ocudulog::fetch_basic_logger("TEST");
  recording_du_configurator du_configurator;
  manual_task_worker        worker{16};
  e2sm_ccc_asn1_packer      packer;
  e2sm_manager              e2sm_mngr{logger};
  e2_message                sent_msg;
  dummy_e2_tx_pdu_notifier  notifier{sent_msg, []() {}};
};

/// Header of a control request of style 2, as JSON.
std::string make_ctrl_hdr_json()
{
  asn1::e2sm_ccc::ric_ctrl_hdr_s hdr;
  hdr.ctrl_hdr_format.ctrl_hdr_format1().ric_style_type = 2;
  nlohmann::ordered_json j;
  if (not asn1::openapi::to_json(j, hdr)) {
    ADD_FAILURE() << "Failed to write the control header";
  }
  return j.dump();
}

/// Message of a control request that sets one O-RRMPolicyRatio of one cell, as JSON.
std::string make_ctrl_msg_json()
{
  using namespace asn1::e2sm_ccc;

  ric_ctrl_msg_s msg;
  auto&          cells = msg.ctrl_msg_format.set_ctrl_msg_format2().list_of_cells_ctrl;
  cells.resize(1);
  auto& cell = cells.back();
  auto& cgi  = cell.cell_global_id.set_nr_cgi();
  cgi.nr_cell_id.from_number(1);
  cgi.plmn_id.mcc_present = true;
  cgi.plmn_id.mcc.from_string("001");
  cgi.plmn_id.mnc_present = true;
  cgi.plmn_id.mnc.from_string("01");

  cell.list_of_cfg_structures.resize(1);
  auto& structure = cell.list_of_cfg_structures.back();
  structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  auto& policy                        = structure.new_values_of_attributes.ran_cfg_structure.set_o_rrm_policy_ratio();
  policy.res_type_present             = true;
  policy.res_type                     = res_type_opts::prb_dl;
  policy.rrm_policy_min_ratio_present = true;
  policy.rrm_policy_min_ratio         = 10;
  policy.rrm_policy_max_ratio_present = true;
  policy.rrm_policy_max_ratio         = 75;
  policy.rrm_policy_ded_ratio_present = true;
  policy.rrm_policy_ded_ratio         = 52;
  policy.rrm_policy_member_list.resize(1);
  auto& member               = policy.rrm_policy_member_list.back();
  member.plmn_id_present     = true;
  member.plmn_id.mcc_present = true;
  member.plmn_id.mcc.from_string("001");
  member.plmn_id.mnc_present = true;
  member.plmn_id.mnc.from_string("01");
  structure.old_values_of_attributes.ran_cfg_structure = structure.new_values_of_attributes.ran_cfg_structure;

  nlohmann::ordered_json j;
  if (not asn1::openapi::to_json(j, msg)) {
    ADD_FAILURE() << "Failed to write the control message";
  }
  return j.dump();
}

/// Message of a control request whose one cell holds no configuration structure, as JSON.
std::string make_ctrl_msg_json_without_structures()
{
  nlohmann::ordered_json j = nlohmann::ordered_json::parse(make_ctrl_msg_json());
  j["controlMessageFormat"]["listOfCellsControlled"][0]["listOfConfigurationStructures"] =
      nlohmann::ordered_json::array();
  return j.dump();
}

/// Builds a RIC action to be set up, whose definition is the JSON encoding of \c definition_json.
asn1::e2ap::ric_action_to_be_setup_item_s make_ccc_action(const std::string&                     definition_json,
                                                          asn1::e2ap::ric_action_type_e::options type)
{
  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id         = 1;
  action.ric_action_type       = type;
  action.ric_action_definition = byte_buffer{
      byte_buffer::fallback_allocation_tag{},
      span<const uint8_t>(reinterpret_cast<const uint8_t*>(definition_json.data()), definition_json.size())};
  return action;
}

asn1::e2sm_ccc::ran_cfg_structure_for_adf_s make_ran_cfg_structure()
{
  asn1::e2sm_ccc::ran_cfg_structure_for_adf_s structure;
  structure.report_type.value = asn1::e2sm_ccc::ran_cfg_structure_for_adf_s::report_type_opts::all;
  structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  structure.list_of_attributes.resize(1);
  structure.list_of_attributes[0].attribute_name.from_string("rRMPolicyMaxRatio");
  return structure;
}

std::string to_json_string(const asn1::e2sm_ccc::ric_action_definition_s& definition)
{
  nlohmann::ordered_json j;
  EXPECT_TRUE(asn1::openapi::to_json(j, definition));
  return j.dump();
}

/// Action definition in format 1, with one RAN configuration structure.
std::string make_format1_definition_json()
{
  asn1::e2sm_ccc::ric_action_definition_s definition;
  definition.ric_style_type = 1;
  auto& format1             = definition.action_definition_format.set_action_definition_format1();
  format1.list_of_node_level_ran_cfg_structures_for_adf.resize(1);
  format1.list_of_node_level_ran_cfg_structures_for_adf[0] = make_ran_cfg_structure();
  return to_json_string(definition);
}

/// Action definition in format 2, with one cell identified by an NR or an E-UTRA CGI.
std::string make_format2_definition_json(bool nr_cgi)
{
  asn1::e2sm_ccc::ric_action_definition_s definition;
  definition.ric_style_type = 2;
  auto& format2             = definition.action_definition_format.set_action_definition_format2();
  format2.list_of_cell_cfgs_to_be_reported_for_adf.resize(1);
  auto& cell                  = format2.list_of_cell_cfgs_to_be_reported_for_adf[0];
  cell.cell_global_id_present = true;
  asn1::e2sm_ccc::plmn_id_s& plmn =
      nr_cgi ? cell.cell_global_id.set_nr_cgi().plmn_id : cell.cell_global_id.set_eutra_cgi().plmn_id;
  plmn.mcc_present = true;
  plmn.mcc.from_string("001");
  plmn.mnc_present = true;
  plmn.mnc.from_string("01");
  if (nr_cgi) {
    cell.cell_global_id.nr_cgi().nr_cell_id.from_number(1);
  } else {
    cell.cell_global_id.eutra_cgi().eutra_cell_id.from_number(1);
  }
  cell.list_of_cell_level_ran_cfg_structures_for_adf.resize(1);
  cell.list_of_cell_level_ran_cfg_structures_for_adf[0] = make_ran_cfg_structure();
  return to_json_string(definition);
}

/// Appends a JSON pointer to every member of \c j, at any depth.
void collect_member_pointers(const nlohmann::ordered_json&                      j,
                             const nlohmann::ordered_json::json_pointer&        pointer,
                             std::vector<nlohmann::ordered_json::json_pointer>& pointers)
{
  if (j.is_object()) {
    for (auto it = j.begin(); it != j.end(); ++it) {
      pointers.push_back(pointer / it.key());
      collect_member_pointers(it.value(), pointer / it.key(), pointers);
    }
  } else if (j.is_array()) {
    for (size_t i = 0; i != j.size(); ++i) {
      collect_member_pointers(j[i], pointer / i, pointers);
    }
  }
}

/// Appends RAN parameters of integer value to the top level of the control message of a RIC Control Request.
void add_slot_params(e2_message& msg, const std::vector<std::pair<e2sm_rc_slot_param, int64_t>>& params)
{
  auto&                          request = msg.pdu.init_msg().value.ric_ctrl_request();
  asn1::e2sm::e2sm_rc_ctrl_msg_s ctrl_msg;
  asn1::cbit_ref                 reader(request->ric_ctrl_msg);
  ASSERT_EQ(asn1::unpack(ctrl_msg, reader), asn1::OCUDUASN_SUCCESS);
  for (const auto& [id, value] : params) {
    asn1::e2sm::e2sm_rc_ctrl_msg_format1_item_s item;
    item.ran_param_id                                                                   = static_cast<uint64_t>(id);
    item.ran_param_value_type.set_ran_p_choice_elem_false().ran_param_value_present     = true;
    item.ran_param_value_type.ran_p_choice_elem_false().ran_param_value.set_value_int() = value;
    ctrl_msg.ric_ctrl_msg_formats.ctrl_msg_format1().ran_p_list.push_back(item);
  }
  ocudu::byte_buffer buffer;
  asn1::bit_ref      writer(buffer);
  ASSERT_EQ(asn1::pack(writer, ctrl_msg), asn1::OCUDUASN_SUCCESS);
  ASSERT_TRUE(request->ric_ctrl_msg.resize(buffer.length()));
  std::copy(buffer.begin(), buffer.end(), request->ric_ctrl_msg.begin());
}

/// Reads the RAN parameters of the control outcome of an E2SM-RC answer.
std::map<e2sm_rc_slot_param, int64_t> outcome_params(const asn1::unbounded_octstring<true>& octets)
{
  std::map<e2sm_rc_slot_param, int64_t> params;
  asn1::e2sm::e2sm_rc_ctrl_outcome_s    outcome;
  asn1::cbit_ref                        reader(octets);
  EXPECT_EQ(asn1::unpack(outcome, reader), asn1::OCUDUASN_SUCCESS);
  for (const auto& item : outcome.ric_ctrl_outcome_formats.ctrl_outcome_format1().ran_p_list) {
    params[static_cast<e2sm_rc_slot_param>(item.ran_param_id)] = item.ran_param_value.value_int();
  }
  return params;
}

/// Builds a RIC action to be set up, whose definition is the JSON encoding of \c definition_json.
asn1::e2ap::ric_action_to_be_setup_item_s make_ccc_action(const std::string&                     definition_json,
                                                          asn1::e2ap::ric_action_type_e::options type)
{
  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id         = 1;
  action.ric_action_type       = type;
  action.ric_action_definition = byte_buffer{
      byte_buffer::fallback_allocation_tag{},
      span<const uint8_t>(reinterpret_cast<const uint8_t*>(definition_json.data()), definition_json.size())};
  return action;
}

asn1::e2sm_ccc::ran_cfg_structure_for_adf_s make_ran_cfg_structure()
{
  asn1::e2sm_ccc::ran_cfg_structure_for_adf_s structure;
  structure.report_type.value = asn1::e2sm_ccc::ran_cfg_structure_for_adf_s::report_type_opts::all;
  structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  structure.list_of_attributes.resize(1);
  structure.list_of_attributes[0].attribute_name.from_string("rRMPolicyMaxRatio");
  return structure;
}

std::string to_json_string(const asn1::e2sm_ccc::ric_action_definition_s& definition)
{
  nlohmann::ordered_json j;
  EXPECT_TRUE(asn1::openapi::to_json(j, definition));
  return j.dump();
}

/// Action definition in format 1, with one RAN configuration structure.
std::string make_format1_definition_json()
{
  asn1::e2sm_ccc::ric_action_definition_s definition;
  definition.ric_style_type = 1;
  auto& format1             = definition.action_definition_format.set_action_definition_format1();
  format1.list_of_node_level_ran_cfg_structures_for_adf.resize(1);
  format1.list_of_node_level_ran_cfg_structures_for_adf[0] = make_ran_cfg_structure();
  return to_json_string(definition);
}

/// Action definition in format 2, with one cell identified by an NR or an E-UTRA CGI.
std::string make_format2_definition_json(bool nr_cgi)
{
  asn1::e2sm_ccc::ric_action_definition_s definition;
  definition.ric_style_type = 2;
  auto& format2             = definition.action_definition_format.set_action_definition_format2();
  format2.list_of_cell_cfgs_to_be_reported_for_adf.resize(1);
  auto& cell                  = format2.list_of_cell_cfgs_to_be_reported_for_adf[0];
  cell.cell_global_id_present = true;
  asn1::e2sm_ccc::plmn_id_s& plmn =
      nr_cgi ? cell.cell_global_id.set_nr_cgi().plmn_id : cell.cell_global_id.set_eutra_cgi().plmn_id;
  plmn.mcc_present = true;
  plmn.mcc.from_string("001");
  plmn.mnc_present = true;
  plmn.mnc.from_string("01");
  if (nr_cgi) {
    cell.cell_global_id.nr_cgi().nr_cell_id.from_number(1);
  } else {
    cell.cell_global_id.eutra_cgi().eutra_cell_id.from_number(1);
  }
  cell.list_of_cell_level_ran_cfg_structures_for_adf.resize(1);
  cell.list_of_cell_level_ran_cfg_structures_for_adf[0] = make_ran_cfg_structure();
  return to_json_string(definition);
}

/// Appends a JSON pointer to every member of \c j, at any depth.
void collect_member_pointers(const nlohmann::ordered_json&                      j,
                             const nlohmann::ordered_json::json_pointer&        pointer,
                             std::vector<nlohmann::ordered_json::json_pointer>& pointers)
{
  if (j.is_object()) {
    for (auto it = j.begin(); it != j.end(); ++it) {
      pointers.push_back(pointer / it.key());
      collect_member_pointers(it.value(), pointer / it.key(), pointers);
    }
  } else if (j.is_array()) {
    for (size_t i = 0; i != j.size(); ++i) {
      collect_member_pointers(j[i], pointer / i, pointers);
    }
  }
}

} // namespace

TEST_F(e2sm_ccc_ric_control_procedure_test, sound_request_is_applied_and_acknowledged)
{
  run_control_request(make_ctrl_hdr_json(), make_ctrl_msg_json());

  ASSERT_EQ(sent_msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(du_configurator.applied.size(), 1);
}

// A header or a message that does not decode, including one missing a mandatory field or holding a list below its
// SIZE, leaves the request without a value of E2SM-CCC.
TEST_F(e2sm_ccc_ric_control_procedure_test, request_whose_header_or_message_does_not_decode_fails)
{
  const std::string hdr = make_ctrl_hdr_json();
  const std::string msg = make_ctrl_msg_json();

  const std::vector<std::pair<std::string, std::string>> requests = {
      {"not json", msg},
      {"[]", msg},
      {"{}", msg},
      {R"({"controlHeaderFormat":{"ricStyleType":"2"}})", msg},
      {hdr, "not json"},
      {hdr, "[]"},
      {hdr, "{}"},
      {hdr, R"({"controlMessageFormat":{"listOfCellsControlled":"cell"}})"},
      {hdr, R"({"controlMessageFormat":{"listOfCellsControlled":[]}})"},
      {hdr, make_ctrl_msg_json_without_structures()}};
  for (const auto& [request_hdr, request_msg] : requests) {
    sent_msg = {};
    run_control_request(request_hdr, request_msg);

    ASSERT_TRUE(is_ric_control_failure(sent_msg)) << request_hdr << " / " << request_msg;
    ASSERT_TRUE(du_configurator.applied.empty()) << request_hdr << " / " << request_msg;
  }
}

TEST(e2sm_ccc_subscription_test, report_action_with_a_decodable_definition_is_supported_and_the_rest_are_not)
{
  e2sm_ccc_asn1_packer packer;
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer);

  const std::string definition_json = make_format1_definition_json();

  ASSERT_TRUE(e2sm_ccc.action_supported(make_ccc_action(definition_json, asn1::e2ap::ric_action_type_e::report)));
  ASSERT_TRUE(e2sm_ccc.action_supported(
      make_ccc_action(make_format2_definition_json(true), asn1::e2ap::ric_action_type_e::report)));
  // Only the REPORT service is defined for a subscription.
  ASSERT_FALSE(e2sm_ccc.action_supported(make_ccc_action(definition_json, asn1::e2ap::ric_action_type_e::insert)));
  // A definition that is not JSON, lacks a field, has an empty format, has no structure in format 1 or has an unknown
  // report type is not decodable.
  for (
      const char* definition :
      {"not json",
       "{}",
       R"({"ricStyleType":1,"actionDefinitionFormat":{}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[]}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":null}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[{}]}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[{"reportType":"invalid","ranConfigurationStructureName":"O-RRMPolicyRatio"}]}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[{"reportType":1,"ranConfigurationStructureName":"O-RRMPolicyRatio"}]}})"}) {
    ASSERT_FALSE(e2sm_ccc.action_supported(make_ccc_action(definition, asn1::e2ap::ric_action_type_e::report)))
        << definition;
  }
}

// A definition that lacks a required member is refused. The members are taken from the encoding of every shape of
// definition, so that a member added by a newer release has to be classified here.
TEST(e2sm_ccc_subscription_test, definition_without_a_required_member_is_refused_and_without_an_optional_one_is_not)
{
  e2sm_ccc_asn1_packer packer;
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer);

  const std::set<std::string> required = {"ricStyleType",
                                          "actionDefinitionFormat",
                                          "listOfNodeLevelRANConfigurationStructuresForADF",
                                          "listOfCellConfigurationsToBeReportedForADF",
                                          "reportType",
                                          "ranConfigurationStructureName",
                                          "attributeName",
                                          "plmnIdentity",
                                          "nRCellIdentity",
                                          "eUTRACellIdentity"};
  const std::set<std::string> optional = {
      "listOfAttributes", "cellGlobalId", "listOfCellLevelRANConfigurationStructuresForADF", "mcc", "mnc"};

  for (const std::string& definition_json :
       {make_format1_definition_json(), make_format2_definition_json(true), make_format2_definition_json(false)}) {
    const auto definition = nlohmann::ordered_json::parse(definition_json);
    ASSERT_TRUE(e2sm_ccc.action_supported(make_ccc_action(definition_json, asn1::e2ap::ric_action_type_e::report)))
        << definition_json;

    std::vector<nlohmann::ordered_json::json_pointer> members;
    collect_member_pointers(definition, nlohmann::ordered_json::json_pointer{}, members);
    ASSERT_FALSE(members.empty());
    for (const auto& member : members) {
      const std::string name = member.back();
      ASSERT_TRUE(required.count(name) or optional.count(name)) << "Unclassified member " << name;

      nlohmann::ordered_json without_member = definition;
      without_member.at(member.parent_pointer()).erase(name);
      ASSERT_EQ(
          e2sm_ccc.action_supported(make_ccc_action(without_member.dump(), asn1::e2ap::ric_action_type_e::report)),
          optional.count(name) > 0)
          << "Without " << member.to_string() << " in " << definition_json;
    }
  }
}

// A definition with a value that does not fit its IE is refused. The values are the ones of the JSON schema of E2SM-CCC
// (clause 9.4).
TEST(e2sm_ccc_subscription_test, definition_with_an_invalid_value_is_refused_and_with_a_valid_one_is_not)
{
  e2sm_ccc_asn1_packer packer;
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer);

  using values                                                             = std::vector<nlohmann::ordered_json>;
  const std::map<std::string, std::pair<values, values>> valid_and_invalid = {
      {"reportType", {{"all", "change"}, {"", "invalid", "All", 1, nullptr}}},
      {"mcc", {{"001", "999"}, {"", "01", "0001", "0a1", 1, nullptr}}},
      {"mnc", {{"01", "001"}, {"", "1", "0001", "ab", 1, nullptr}}},
      {"plmnIdentity", {{{{"mcc", "001"}}, nlohmann::ordered_json::object()}, {"", "001", 1, nullptr}}},
      {"nRCellIdentity",
       {{"000000001", "abcdef012", "ABCDEF012"}, {"", "00000001", "0000000001", "00000000G", " 00000001", 1, nullptr}}},
      {"eUTRACellIdentity",
       {{std::string(28, '0'), std::string(28, '1')},
        {"", std::string(27, '0'), std::string(29, '0'), std::string(27, '0') + "2", 1, nullptr}}}};

  size_t nof_checked = 0;
  for (const std::string& definition_json :
       {make_format1_definition_json(), make_format2_definition_json(true), make_format2_definition_json(false)}) {
    const auto definition = nlohmann::ordered_json::parse(definition_json);

    std::vector<nlohmann::ordered_json::json_pointer> members;
    collect_member_pointers(definition, nlohmann::ordered_json::json_pointer{}, members);
    for (const auto& member : members) {
      auto it = valid_and_invalid.find(member.back());
      if (it == valid_and_invalid.end()) {
        continue;
      }
      for (bool valid : {true, false}) {
        for (const auto& value : valid ? it->second.first : it->second.second) {
          nlohmann::ordered_json with_value = definition;
          with_value[member]                = value;
          ASSERT_EQ(
              e2sm_ccc.action_supported(make_ccc_action(with_value.dump(), asn1::e2ap::ric_action_type_e::report)),
              valid)
              << member.to_string() << " = " << value.dump() << " in " << definition_json;
          ++nof_checked;
        }
      }
    }
  }
  ASSERT_GT(nof_checked, 0);
}

TEST_F(e2_test_setup, slice_quota_reaches_the_slice_policy_core_as_a_request_of_the_e2_interface)
{
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list()));

  ASSERT_EQ(slice_policy->requests.size(), 1U);
  const auto& request = slice_policy->requests[0];
  EXPECT_EQ(request.origin.interface, ran_functions::control_interface::e2);
  // The quota is slice level: the request names no cell and no UE, and no target.
  EXPECT_FALSE(request.cell.has_value());
  EXPECT_FALSE(request.nr_cgi.has_value());
  EXPECT_FALSE(request.target.has_value());
  EXPECT_EQ(request.validity_slots, 0U);
  // The per-UE scheduler configuration of the DU is not touched.
  EXPECT_TRUE(du_rc_param_configurator->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, slice_quota_with_a_target_slot_is_acknowledged_with_the_slot_of_the_application)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_slot_params(request_msg,
                  {{e2sm_rc_slot_param::target_hyper_sfn, 1},
                   {e2sm_rc_slot_param::target_sfn, 512},
                   {e2sm_rc_slot_param::target_slot, 7},
                   {e2sm_rc_slot_param::validity_slots, 40}});
  e2->handle_message(request_msg);

  ASSERT_EQ(slice_policy->requests.size(), 1U);
  const auto& request = slice_policy->requests[0];
  ASSERT_TRUE(request.target.has_value());
  EXPECT_EQ(request.target->kind, slot_target::kind_t::absolute);
  EXPECT_TRUE(request.target->has_hyper_sfn);
  EXPECT_EQ(request.target->hyper_sfn, 1U);
  EXPECT_EQ(request.target->sfn, 512U);
  EXPECT_EQ(request.target->slot, 7U);
  EXPECT_EQ(request.validity_slots, 40U);

  const e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  const auto& ack = msg.pdu.successful_outcome().value.ric_ctrl_ack();
  ASSERT_TRUE(ack->ric_ctrl_outcome_present);
  const auto params = outcome_params(ack->ric_ctrl_outcome);
  ASSERT_EQ(params.size(), 4U);
  EXPECT_EQ(params.at(e2sm_rc_slot_param::applied_hyper_sfn), 1);
  EXPECT_EQ(params.at(e2sm_rc_slot_param::applied_sfn), 512);
  EXPECT_EQ(params.at(e2sm_rc_slot_param::applied_slot), 7);
  EXPECT_EQ(params.at(e2sm_rc_slot_param::applied_slot_utc_ns), 1'700'000'000'123'456'789LL);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, slice_quota_with_a_relative_target_and_without_hyper_sfn)
{
  e2->handle_e2_tnl_connection_request();
  e2_message relative = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_slot_params(relative, {{e2sm_rc_slot_param::target_relative_slots, 12}});
  e2->handle_message(relative);
  ASSERT_EQ(slice_policy->requests.size(), 1U);
  ASSERT_TRUE(slice_policy->requests[0].target.has_value());
  EXPECT_EQ(slice_policy->requests[0].target->kind, slot_target::kind_t::relative);
  EXPECT_EQ(slice_policy->requests[0].target->relative_slots, 12U);

  e2_message absolute = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_slot_params(absolute, {{e2sm_rc_slot_param::target_sfn, 3}, {e2sm_rc_slot_param::target_slot, 19}});
  e2->handle_message(absolute);
  ASSERT_EQ(slice_policy->requests.size(), 2U);
  ASSERT_TRUE(slice_policy->requests[1].target.has_value());
  EXPECT_EQ(slice_policy->requests[1].target->kind, slot_target::kind_t::absolute);
  EXPECT_FALSE(slice_policy->requests[1].target->has_hyper_sfn);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, slice_quota_with_an_inconsistent_target_is_failed_and_does_not_reach_the_core)
{
  e2->handle_e2_tnl_connection_request();
  const std::vector<std::vector<std::pair<e2sm_rc_slot_param, int64_t>>> cases = {
      // A relative and an absolute target.
      {{e2sm_rc_slot_param::target_relative_slots, 4}, {e2sm_rc_slot_param::target_sfn, 1}},
      // An absolute target without its slot, and one with the hyper SFN alone.
      {{e2sm_rc_slot_param::target_sfn, 1}},
      {{e2sm_rc_slot_param::target_hyper_sfn, 1}},
      // Values outside the slot grid and outside the range of the slot mailbox.
      {{e2sm_rc_slot_param::target_relative_slots, 0}},
      {{e2sm_rc_slot_param::target_relative_slots, 20481}},
      {{e2sm_rc_slot_param::target_sfn, 1024}, {e2sm_rc_slot_param::target_slot, 0}},
      {{e2sm_rc_slot_param::target_sfn, 1}, {e2sm_rc_slot_param::target_slot, 160}},
      {{e2sm_rc_slot_param::validity_slots, -1}}};
  for (const auto& params : cases) {
    e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
    add_slot_params(request_msg, params);
    e2->handle_message(request_msg);
    ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
    EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);
    EXPECT_TRUE(slice_policy->requests.empty());
  }
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, slice_quota_that_misses_its_target_is_failed_with_the_slot_seen)
{
  e2->handle_e2_tnl_connection_request();
  slice_policy->next_outcome.status = ran_functions::control_status::target_slot_missed;
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_slot_params(request_msg, {{e2sm_rc_slot_param::target_sfn, 3}, {e2sm_rc_slot_param::target_slot, 19}});
  e2->handle_message(request_msg);

  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
  const auto& failure = e2_client->last_tx_e2_pdu.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_TRUE(failure->ric_ctrl_outcome_present);
  EXPECT_EQ(outcome_params(failure->ric_ctrl_outcome).at(e2sm_rc_slot_param::applied_sfn), 512);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, slice_quota_is_answered_when_the_scheduler_acted_and_the_agent_collects_the_outcome)
{
  e2->handle_e2_tnl_connection_request();
  // The core answers at its fourth poll, as when the scheduler reaches the target slot three ticks later.
  slice_policy->polls_before_answer = 4;
  e2_client->last_tx_e2_pdu         = {};
  e2->handle_message(generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list()));
  ASSERT_EQ(slice_policy->requests.size(), 1U);
  for (unsigned i = 0; i != 3; ++i) {
    EXPECT_NE(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome)
        << "tick " << i;
    timers.tick();
    task_worker.run_pending_tasks();
  }
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(slice_policy->nof_polls, 4U);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, slice_quota_waiting_for_its_slot_does_not_hold_up_the_agent_and_keeps_its_order)
{
  // The DU agent runs the controls of E2SM-RC in a lane of their own.
  auto* rc = static_cast<e2sm_rc_impl*>(e2sm_mngr->get_e2sm_interface(3));
  ASSERT_NE(rc, nullptr);
  ASSERT_FALSE(rc->has_ordered_controls());
  rc->set_slot_controls(true);
  e2->handle_e2_tnl_connection_request();

  // The scheduler reaches the target slot of the first quota much later.
  slice_policy->polls_before_answer = 1000;
  e2_message first = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_slot_params(first, {{e2sm_rc_slot_param::target_relative_slots, 2000}});
  e2->handle_message(first);
  ASSERT_EQ(slice_policy->requests.size(), 1U);

  // A later quota waits behind it: a later control of the function overrides an earlier one, so their order holds.
  e2->handle_message(generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list()));
  EXPECT_EQ(slice_policy->requests.size(), 1U);

  // The other procedures of the agent are not held up: a control of an unknown RAN function is answered at once.
  e2_client->last_tx_e2_pdu = {};
  e2_message other          = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  other.pdu.init_msg().value.ric_ctrl_request()->ran_function_id = 99;
  e2->handle_message(other);
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ran_function_id_invalid);

  // When the scheduler reports, the first quota is answered and the second reaches the core.
  slice_policy->polls_before_answer = 0;
  for (unsigned i = 0; i != 3; ++i) {
    timers.tick();
    task_worker.run_pending_tasks();
  }
  ASSERT_EQ(slice_policy->requests.size(), 2U);
  EXPECT_TRUE(slice_policy->requests[0].target.has_value());
  EXPECT_FALSE(slice_policy->requests[1].target.has_value());
  EXPECT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  e2->handle_e2_disconnection_request();
}

TEST(e2sm_ccc_subscription_test, report_action_with_a_decodable_definition_is_supported_and_the_rest_are_not)
{
  e2sm_ccc_asn1_packer packer;
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer);

  const std::string definition_json = make_format1_definition_json();

  ASSERT_TRUE(e2sm_ccc.action_supported(make_ccc_action(definition_json, asn1::e2ap::ric_action_type_e::report)));
  ASSERT_TRUE(e2sm_ccc.action_supported(
      make_ccc_action(make_format2_definition_json(true), asn1::e2ap::ric_action_type_e::report)));
  // Only the REPORT service is defined for a subscription.
  ASSERT_FALSE(e2sm_ccc.action_supported(make_ccc_action(definition_json, asn1::e2ap::ric_action_type_e::insert)));
  // A definition that is not JSON, lacks a field, has an empty format, has no structure in format 1 or has an unknown
  // report type is not decodable.
  for (
      const char* definition :
      {"not json",
       "{}",
       R"({"ricStyleType":1,"actionDefinitionFormat":{}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[]}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":null}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[{}]}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[{"reportType":"invalid","ranConfigurationStructureName":"O-RRMPolicyRatio"}]}})",
       R"({"ricStyleType":1,"actionDefinitionFormat":{"listOfNodeLevelRANConfigurationStructuresForADF":[{"reportType":1,"ranConfigurationStructureName":"O-RRMPolicyRatio"}]}})"}) {
    ASSERT_FALSE(e2sm_ccc.action_supported(make_ccc_action(definition, asn1::e2ap::ric_action_type_e::report)))
        << definition;
  }
}

// A definition that lacks a required member is refused. The members are taken from the encoding of every shape of
// definition, so that a member added by a newer release has to be classified here.
TEST(e2sm_ccc_subscription_test, definition_without_a_required_member_is_refused_and_without_an_optional_one_is_not)
{
  e2sm_ccc_asn1_packer packer;
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer);

  const std::set<std::string> required = {"ricStyleType",
                                          "actionDefinitionFormat",
                                          "listOfNodeLevelRANConfigurationStructuresForADF",
                                          "listOfCellConfigurationsToBeReportedForADF",
                                          "reportType",
                                          "ranConfigurationStructureName",
                                          "attributeName",
                                          "plmnIdentity",
                                          "nRCellIdentity",
                                          "eUTRACellIdentity"};
  const std::set<std::string> optional = {
      "listOfAttributes", "cellGlobalId", "listOfCellLevelRANConfigurationStructuresForADF", "mcc", "mnc"};

  for (const std::string& definition_json :
       {make_format1_definition_json(), make_format2_definition_json(true), make_format2_definition_json(false)}) {
    const auto definition = nlohmann::ordered_json::parse(definition_json);
    ASSERT_TRUE(e2sm_ccc.action_supported(make_ccc_action(definition_json, asn1::e2ap::ric_action_type_e::report)))
        << definition_json;

    std::vector<nlohmann::ordered_json::json_pointer> members;
    collect_member_pointers(definition, nlohmann::ordered_json::json_pointer{}, members);
    ASSERT_FALSE(members.empty());
    for (const auto& member : members) {
      const std::string name = member.back();
      ASSERT_TRUE(required.count(name) or optional.count(name)) << "Unclassified member " << name;

      nlohmann::ordered_json without_member = definition;
      without_member.at(member.parent_pointer()).erase(name);
      ASSERT_EQ(
          e2sm_ccc.action_supported(make_ccc_action(without_member.dump(), asn1::e2ap::ric_action_type_e::report)),
          optional.count(name) > 0)
          << "Without " << member.to_string() << " in " << definition_json;
    }
  }
}

// A definition with a value that does not fit its IE is refused. The values are the ones of the JSON schema of E2SM-CCC
// (clause 9.4).
TEST(e2sm_ccc_subscription_test, definition_with_an_invalid_value_is_refused_and_with_a_valid_one_is_not)
{
  e2sm_ccc_asn1_packer packer;
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer);

  using values                                                             = std::vector<nlohmann::ordered_json>;
  const std::map<std::string, std::pair<values, values>> valid_and_invalid = {
      {"reportType", {{"all", "change"}, {"", "invalid", "All", 1, nullptr}}},
      {"mcc", {{"001", "999"}, {"", "01", "0001", "0a1", 1, nullptr}}},
      {"mnc", {{"01", "001"}, {"", "1", "0001", "ab", 1, nullptr}}},
      {"plmnIdentity", {{{{"mcc", "001"}}, nlohmann::ordered_json::object()}, {"", "001", 1, nullptr}}},
      {"nRCellIdentity",
       {{"000000001", "abcdef012", "ABCDEF012"}, {"", "00000001", "0000000001", "00000000G", " 00000001", 1, nullptr}}},
      {"eUTRACellIdentity",
       {{std::string(28, '0'), std::string(28, '1')},
        {"", std::string(27, '0'), std::string(29, '0'), std::string(27, '0') + "2", 1, nullptr}}}};

  size_t nof_checked = 0;
  for (const std::string& definition_json :
       {make_format1_definition_json(), make_format2_definition_json(true), make_format2_definition_json(false)}) {
    const auto definition = nlohmann::ordered_json::parse(definition_json);

    std::vector<nlohmann::ordered_json::json_pointer> members;
    collect_member_pointers(definition, nlohmann::ordered_json::json_pointer{}, members);
    for (const auto& member : members) {
      auto it = valid_and_invalid.find(member.back());
      if (it == valid_and_invalid.end()) {
        continue;
      }
      for (bool valid : {true, false}) {
        for (const auto& value : valid ? it->second.first : it->second.second) {
          nlohmann::ordered_json with_value = definition;
          with_value[member]                = value;
          ASSERT_EQ(
              e2sm_ccc.action_supported(make_ccc_action(with_value.dump(), asn1::e2ap::ric_action_type_e::report)),
              valid)
              << member.to_string() << " = " << value.dump() << " in " << definition_json;
          ++nof_checked;
        }
      }
    }
  }
  ASSERT_GT(nof_checked, 0);
}

namespace {

/// Authority of a RIC whose role grants RAN function 3 (E2SM-RC) with the given CONTROL styles.
e2_ric_authority rc_styles_authority(std::vector<uint16_t> styles)
{
  ran_functions::authority_config config;
  ran_functions::role_config      role;
  role.name = "ric";
  role.functions.push_back({3, {}, false, {}, false, std::move(styles)});
  config.roles                        = {role};
  config.default_role                 = "ric";
  auto                         policy = ran_functions::authority_policy::create(config);
  ran_functions::peer_identity ric;
  ric.interface                                            = ran_functions::control_interface::e2;
  ric.kind                                                 = ran_functions::identity_kind::address;
  ric.address                                              = "192.0.2.1";
  const std::vector<ran_functions::served_function> served = {{2, "ORAN-E2SM-KPM", false, {}, {}},
                                                              {3, "ORAN-E2SM-RC", false, {1}, {}}};
  return {*policy->resolve(ric, served), ric.describe() + " role=ric"};
}

/// The audit records of the E2 interface since a time.
std::vector<ran_functions::audit_record> e2_audit_since(uint64_t since_ns)
{
  auto& log = ran_functions::audit_log::instance();
  log.flush();
  std::vector<ran_functions::audit_record> found;
  for (const auto& record : log.recent()) {
    if (record.interface == ran_functions::control_interface::e2 && record.utc_ns >= since_ns) {
      found.push_back(record);
    }
  }
  return found;
}

uint64_t utc_now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

} // namespace

TEST_F(e2_test_setup, a_ric_whose_role_lacks_the_control_style_is_refused_and_audited)
{
  const uint64_t   start       = utc_now_ns();
  e2_ric_authority authority   = rc_styles_authority({3});
  e2_message       request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  e2_message       sent;
  dummy_e2_tx_pdu_notifier notifier(sent, []() {});
  e2_ric_control_request   request;
  request.request    = request_msg.pdu.init_msg().value.ric_ctrl_request();
  async_task<void> t = launch_async<e2ap_ric_control_procedure>(request, notifier, *e2sm_mngr, test_logger, &authority);
  lazy_task_launcher<void> launcher(t);
  task_worker.run_pending_tasks();

  ASSERT_TRUE(is_ric_control_failure(sent));
  const auto& failure = sent.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(failure->cause.type().value, asn1::e2ap::cause_c::types_opts::misc);
  EXPECT_EQ(failure->cause.misc().value, asn1::e2ap::cause_misc_e::om_intervention);
  EXPECT_TRUE(slice_policy->requests.empty());

  const auto records = e2_audit_since(start);
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].event, ran_functions::audit_event::control_refused);
  EXPECT_EQ(records[0].ran_function, 3U);
  EXPECT_EQ(records[0].item, 2U);
  EXPECT_EQ(std::string(records[0].peer.data()), "addr=192.0.2.1 role=ric");
}

TEST_F(e2_test_setup, a_ric_whose_role_grants_the_control_style_controls_and_is_audited)
{
  const uint64_t   start       = utc_now_ns();
  e2_ric_authority authority   = rc_styles_authority({2});
  e2_message       request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  e2_message       sent;
  dummy_e2_tx_pdu_notifier notifier(sent, []() {});
  e2_ric_control_request   request;
  request.request    = request_msg.pdu.init_msg().value.ric_ctrl_request();
  async_task<void> t = launch_async<e2ap_ric_control_procedure>(request, notifier, *e2sm_mngr, test_logger, &authority);
  lazy_task_launcher<void> launcher(t);
  task_worker.run_pending_tasks();

  ASSERT_EQ(slice_policy->requests.size(), 1U);
  EXPECT_EQ(slice_policy->requests[0].origin.interface, ran_functions::control_interface::e2);
  const auto records = e2_audit_since(start);
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.back().event, ran_functions::audit_event::control);
  EXPECT_EQ(records.back().item, 2U);
}

TEST_F(e2_test_setup, a_ric_whose_role_lacks_the_ran_function_cannot_subscribe)
{
  e2_ric_authority authority  = rc_styles_authority({2});
  auto             restricted = std::make_unique<e2_impl>(e2_impl_dependencies{.logger         = test_logger,
                                                                               .agent_notifier = *agent_notifier,
                                                                               .timers         = factory,
                                                                               .e2_client      = *e2_client,
                                                                               .subscription_mngr = *e2_subscription_mngr,
                                                                               .e2sm_mngr = *e2sm_mngr,
                                                                               .task_exec = task_worker,
                                                                               .authority = &authority});
  restricted->handle_e2_tnl_connection_request();
  // The authority is checked before the request is decoded any further.
  e2_message request;
  request.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
  auto& subscription                            = request.pdu.init_msg().value.ric_sub_request();
  subscription->ran_function_id                 = e2sm_kpm_asn1_packer::ran_func_id;
  subscription->ric_request_id.ric_requestor_id = 1;
  restricted->handle_message(request);
  task_worker.run_pending_tasks();
  const e2_message& answer = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(answer.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const auto& failure = answer.pdu.unsuccessful_outcome().value.ric_sub_fail();
  EXPECT_EQ(failure->ran_function_id, e2sm_kpm_asn1_packer::ran_func_id);
  ASSERT_EQ(failure->cause.type().value, asn1::e2ap::cause_c::types_opts::misc);
  EXPECT_EQ(failure->cause.misc().value, asn1::e2ap::cause_misc_e::om_intervention);
}

namespace {

/// The counters of a peer as the inventory lists them, if it lists the peer.
std::optional<ran_functions::peer_counter_record> e2_peer_row(const std::string& identity)
{
  for (const auto& row : ran_functions::function_counter_table::instance().peer_snapshot()) {
    if (row.interface == ran_functions::counted_interface::e2 && row.identity == identity) {
      return row;
    }
  }
  return std::nullopt;
}

/// The authority of \c rc_styles_authority, counted under an identity of its own.
e2_ric_authority counted_rc_styles_authority(std::vector<uint16_t> styles, const std::string& identity)
{
  e2_ric_authority authority = rc_styles_authority(std::move(styles));
  authority.counters =
      ran_functions::function_counter_table::instance().open_peer(ran_functions::counted_interface::e2, identity);
  return authority;
}

} // namespace

TEST_F(e2_test_setup, the_counters_of_a_ric_move_with_its_refused_and_admitted_controls)
{
  const std::string identity  = "address:addr=192.0.2.10";
  e2_ric_authority  authority = counted_rc_styles_authority({3}, identity);
  EXPECT_FALSE(e2_peer_row(identity)) << "a RIC that no record names is not listed";

  const auto run_control = [&](const e2_ric_authority& with) {
    e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
    e2_message sent;
    dummy_e2_tx_pdu_notifier notifier(sent, []() {});
    e2_ric_control_request   request;
    request.request    = request_msg.pdu.init_msg().value.ric_ctrl_request();
    async_task<void> t = launch_async<e2ap_ric_control_procedure>(request, notifier, *e2sm_mngr, test_logger, &with);
    lazy_task_launcher<void> launcher(t);
    task_worker.run_pending_tasks();
  };

  const uint64_t start = utc_now_ns();
  run_control(authority);
  auto row = e2_peer_row(identity);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->controls_refused, 1U);
  EXPECT_EQ(row->controls_admitted, 0U);
  EXPECT_EQ(row->refused(ran_functions::audit_refusal::control_not_granted), 1U);
  EXPECT_EQ(row->refused(ran_functions::audit_refusal::function_not_granted), 0U);
  EXPECT_GE(row->last_refusal_utc_ns, start);
  // The audit record states the same kind.
  const auto records = e2_audit_since(start);
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.back().refusal, ran_functions::audit_refusal::control_not_granted);
  EXPECT_NE(ran_functions::audit_log::format(records.back()).find("refusal=control_not_granted"), std::string::npos);

  // A role that grants the style: the control reaches its function, under the same identity.
  e2_ric_authority granted = counted_rc_styles_authority({2}, identity);
  run_control(granted);
  row = e2_peer_row(identity);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->controls_admitted, 1U);
  EXPECT_EQ(row->controls_refused, 1U);
}

TEST_F(e2_test_setup, the_counters_of_a_ric_count_its_association_and_a_refused_subscription)
{
  const std::string identity   = "address:addr=192.0.2.11";
  e2_ric_authority  authority  = counted_rc_styles_authority({2}, identity);
  auto              restricted = std::make_unique<e2_impl>(e2_impl_dependencies{.logger         = test_logger,
                                                                                .agent_notifier = *agent_notifier,
                                                                                .timers         = factory,
                                                                                .e2_client      = *e2_client,
                                                                                .subscription_mngr = *e2_subscription_mngr,
                                                                                .e2sm_mngr = *e2sm_mngr,
                                                                                .task_exec = task_worker,
                                                                                .authority = &authority});
  restricted->handle_e2_tnl_connection_request();
  e2_message request;
  request.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_SUB);
  auto& subscription                            = request.pdu.init_msg().value.ric_sub_request();
  subscription->ran_function_id                 = e2sm_kpm_asn1_packer::ran_func_id;
  subscription->ric_request_id.ric_requestor_id = 1;
  restricted->handle_message(request);
  task_worker.run_pending_tasks();

  const auto row = e2_peer_row(identity);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->associations_up, 1U);
  EXPECT_EQ(row->associations_refused, 0U);
  EXPECT_EQ(row->refused(ran_functions::audit_refusal::function_not_granted), 1U);
  EXPECT_EQ(row->controls_admitted + row->controls_refused, 0U);
  EXPECT_NE(row->last_refusal_utc_ns, 0U);
}

namespace {

/// Keeps the first half of the header (\c header true) or of the message of a RIC Control Request, so that the
/// E2SM-RC structure starts like a valid one and does not decode to its end.
void truncate_control_octets(e2_message& request_msg, bool header)
{
  auto&                ies    = request_msg.pdu.init_msg().value.ric_ctrl_request();
  auto&                octets = header ? ies->ric_ctrl_hdr : ies->ric_ctrl_msg;
  std::vector<uint8_t> kept(octets.begin(), octets.begin() + octets.size() / 2);
  ASSERT_TRUE(octets.resize(kept.size()));
  std::copy(kept.begin(), kept.end(), octets.begin());
}

void expect_control_message_invalid(const e2_message& msg)
{
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(msg.pdu.unsuccessful_outcome().value.type(),
            asn1::e2ap::e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail);
  const auto& fail = msg.pdu.unsuccessful_outcome().value.ric_ctrl_fail();
  ASSERT_EQ(fail->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_request);
  EXPECT_EQ(fail->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::options::ctrl_msg_invalid);
}

} // namespace

TEST_F(e2_test_setup, a_control_whose_header_does_not_decode_is_refused_before_any_service_acts)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  truncate_control_octets(request_msg, true);
  e2->handle_message(request_msg);

  expect_control_message_invalid(e2_client->last_tx_e2_pdu);
  EXPECT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, a_control_whose_message_does_not_decode_is_refused_before_any_service_acts)
{
  e2->handle_e2_tnl_connection_request();
  e2_message request_msg = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  truncate_control_octets(request_msg, false);
  e2->handle_message(request_msg);

  expect_control_message_invalid(e2_client->last_tx_e2_pdu);
  EXPECT_TRUE(slice_policy->config.rrm_policy_ratio_list.empty());
  e2->handle_e2_disconnection_request();
}

// CONTROL style 255, Multiple Actions Control.

namespace {

/// \brief Builds a RIC Control Request of CONTROL style 255 from requests of control header and message format 1.
///
/// The actions keep the order of the requests and are grouped by style. The UE is the one of the first request.
e2_message make_multiple_actions_request(ocudulog::basic_logger& logger, const std::vector<e2_message>& requests)
{
  asn1::e2sm::e2sm_rc_ctrl_hdr_s ctrl_hdr;
  auto&                          hdr_f2 = ctrl_hdr.ric_ctrl_hdr_formats.set_ctrl_hdr_format2();
  asn1::e2sm::e2sm_rc_ctrl_msg_s ctrl_msg;
  auto&                          msg_f2 = ctrl_msg.ric_ctrl_msg_formats.set_ctrl_msg_format2();
  for (const e2_message& request : requests) {
    const auto&                    ies = request.pdu.init_msg().value.ric_ctrl_request();
    asn1::e2sm::e2sm_rc_ctrl_hdr_s hdr;
    asn1::e2sm::e2sm_rc_ctrl_msg_s msg;
    asn1::cbit_ref                 hdr_ref(ies->ric_ctrl_hdr);
    asn1::cbit_ref                 msg_ref(ies->ric_ctrl_msg);
    EXPECT_EQ(asn1::unpack(hdr, hdr_ref), asn1::OCUDUASN_SUCCESS);
    EXPECT_EQ(asn1::unpack(msg, msg_ref), asn1::OCUDUASN_SUCCESS);
    const auto& hdr_f1 = hdr.ric_ctrl_hdr_formats.ctrl_hdr_format1();
    if (not hdr_f2.ue_id_present) {
      hdr_f2.ue_id_present = true;
      hdr_f2.ue_id         = hdr_f1.ue_id;
    }
    if (msg_f2.ric_ctrl_style_list.size() == 0 or
        msg_f2.ric_ctrl_style_list[msg_f2.ric_ctrl_style_list.size() - 1].indicated_ctrl_style_type !=
            hdr_f1.ric_style_type) {
      asn1::e2sm::e2sm_rc_ctrl_msg_format2_style_item_s style;
      style.indicated_ctrl_style_type = hdr_f1.ric_style_type;
      msg_f2.ric_ctrl_style_list.push_back(style);
    }
    asn1::e2sm::e2sm_rc_ctrl_msg_format2_ctrl_action_item_s action;
    action.ric_ctrl_action_id = hdr_f1.ric_ctrl_action_id;
    action.ran_p_list         = msg.ric_ctrl_msg_formats.ctrl_msg_format1();
    msg_f2.ric_ctrl_style_list[msg_f2.ric_ctrl_style_list.size() - 1].ric_ctrl_action_list.push_back(action);
  }
  return pack_ric_control_request(logger, ctrl_hdr, ctrl_msg);
}

} // namespace

TEST_F(e2_test_setup, multiple_actions_control_applies_every_action_and_acknowledges_once)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  e2->handle_message(make_multiple_actions_request(
      test_logger,
      {generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(80)}}),
       generate_ric_control_request_rc(test_logger, 2, 5, {{cqi::table, make_int_ran_param_value(2)}})}));

  const e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  // Neither action states an outcome parameter: the acknowledge carries no outcome.
  EXPECT_FALSE(msg.pdu.successful_outcome().value.ric_ctrl_ack()->ric_ctrl_outcome_present);
  // Both reach the DU, in the order of the message, for the UE of the header.
  ASSERT_EQ(du_rc_param_configurator->rrc_changes.size(), 2U);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes[0].sr_period, sr_periodicity::sl_80);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes[1].mcs_table, pdsch_mcs_table::qam256);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes[1].ue_id, int_to_gnb_du_ue_f1ap_id(4));
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, multiple_actions_control_lists_the_outcome_of_each_action_in_outcome_format_2)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  e2_message quota = generate_ric_control_request_style2_action6(test_logger, make_rrm_policy_ratio_list());
  add_slot_params(quota,
                  {{e2sm_rc_slot_param::target_hyper_sfn, 1},
                   {e2sm_rc_slot_param::target_sfn, 512},
                   {e2sm_rc_slot_param::target_slot, 7}});
  e2->handle_message(make_multiple_actions_request(
      test_logger,
      {generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(80)}}), quota}));

  const e2_message& msg = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(msg.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  EXPECT_EQ(slice_policy->requests.size(), 1U);
  const auto& ack = msg.pdu.successful_outcome().value.ric_ctrl_ack();
  ASSERT_TRUE(ack->ric_ctrl_outcome_present);
  asn1::e2sm::e2sm_rc_ctrl_outcome_s outcome;
  asn1::cbit_ref                     reader(ack->ric_ctrl_outcome);
  ASSERT_EQ(asn1::unpack(outcome, reader), asn1::OCUDUASN_SUCCESS);
  ASSERT_EQ(outcome.ric_ctrl_outcome_formats.type().value,
            asn1::e2sm::e2sm_rc_ctrl_outcome_s::ric_ctrl_outcome_formats_c_::types_opts::ctrl_outcome_format2);
  const auto& styles = outcome.ric_ctrl_outcome_formats.ctrl_outcome_format2().ric_ctrl_style_list;
  // Only the quota states outcome parameters: the slot of its application.
  ASSERT_EQ(styles.size(), 1U);
  EXPECT_EQ(styles[0].indicated_ctrl_style_type, 2);
  ASSERT_EQ(styles[0].ric_ctrl_outcome_list.size(), 1U);
  EXPECT_EQ(styles[0].ric_ctrl_outcome_list[0].ric_ctrl_action_id, 6U);
  std::map<e2sm_rc_slot_param, int64_t> params;
  for (const auto& item : styles[0].ric_ctrl_outcome_list[0].ran_p_list) {
    params[static_cast<e2sm_rc_slot_param>(item.ran_param_id)] = item.ran_param_value.value_int();
  }
  EXPECT_EQ(params.at(e2sm_rc_slot_param::applied_sfn), 512);
  EXPECT_EQ(params.at(e2sm_rc_slot_param::applied_slot), 7);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, multiple_actions_control_with_an_invalid_action_applies_none)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  const e2_message valid =
      generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(80)}});

  // An action whose content its style refuses before executing it: a RAN parameter that the action does not have.
  e2->handle_message(make_multiple_actions_request(
      test_logger, {valid, generate_ric_control_request_rc(test_logger, 2, 2, {{99, make_int_ran_param_value(2)}})}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_msg_invalid);

  // An action that its style does not serve: SPS parameters configuration.
  e2->handle_message(
      make_multiple_actions_request(test_logger, {valid, generate_ric_control_request(test_logger, 2, 3, 1, 12)}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::action_not_supported);

  // A style that the function does not serve.
  e2->handle_message(
      make_multiple_actions_request(test_logger, {valid, generate_ric_control_request(test_logger, 9, 1, 1, 12)}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::action_not_supported);

  // The request is checked whole: the valid action took effect in none of them.
  EXPECT_TRUE(du_rc_param_configurator->rrc_changes.empty());
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, multiple_actions_control_that_fails_while_executing_stops_at_the_failed_action)
{
  using namespace e2sm_rc_ue_rrc_param;
  e2->handle_e2_tnl_connection_request();
  // Table 4 (1024QAM) is valid but has no MCS table in the DU: it fails once executed.
  e2->handle_message(make_multiple_actions_request(
      test_logger,
      {generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(80)}}),
       generate_ric_control_request_rc(test_logger, 2, 5, {{cqi::table, make_int_ran_param_value(4)}}),
       generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(40)}})}));
  ASSERT_TRUE(is_ric_control_failure(e2_client->last_tx_e2_pdu));
  EXPECT_EQ(get_ric_request_cause(e2_client->last_tx_e2_pdu), asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
  // The first action took effect, the failed one changed nothing and the last one never ran.
  ASSERT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes[0].sr_period, sr_periodicity::sl_80);
  e2->handle_e2_disconnection_request();
}

TEST_F(e2_test_setup, multiple_actions_control_needs_the_grant_of_every_style_that_it_runs)
{
  using namespace e2sm_rc_ue_rrc_param;
  const e2_message request_msg = make_multiple_actions_request(
      test_logger,
      {generate_ric_control_request_rc(test_logger, 2, 2, {{sr::periodicity, make_int_ran_param_value(80)}})});
  const auto run = [&](std::vector<uint16_t> styles) {
    e2_ric_authority         authority = rc_styles_authority(std::move(styles));
    e2_message               sent;
    dummy_e2_tx_pdu_notifier notifier(sent, []() {});
    e2_ric_control_request   request;
    request.request = request_msg.pdu.init_msg().value.ric_ctrl_request();
    async_task<void> t =
        launch_async<e2ap_ric_control_procedure>(request, notifier, *e2sm_mngr, test_logger, &authority);
    lazy_task_launcher<void> launcher(t);
    task_worker.run_pending_tasks();
    return sent;
  };

  // Style 255 alone does not grant the actions of style 2 that it carries, nor style 2 alone style 255.
  for (const auto& styles : {std::vector<uint16_t>{255}, std::vector<uint16_t>{2}}) {
    const e2_message sent = run(styles);
    ASSERT_TRUE(is_ric_control_failure(sent));
    EXPECT_EQ(sent.pdu.unsuccessful_outcome().value.ric_ctrl_fail()->cause.misc().value,
              asn1::e2ap::cause_misc_e::om_intervention);
  }
  EXPECT_TRUE(du_rc_param_configurator->rrc_changes.empty());

  const e2_message sent = run({2, 255});
  EXPECT_EQ(sent.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::successful_outcome);
  EXPECT_EQ(du_rc_param_configurator->rrc_changes.size(), 1U);
}

TEST_F(e2_test_setup, a_ric_whose_role_lacks_the_ran_function_cannot_query_it)
{
  // The authority model has no grant of its own for queries: the role grants them with the RAN function, as it grants
  // the subscriptions.
  const uint64_t   start      = utc_now_ns();
  e2_ric_authority authority  = rc_styles_authority({2});
  auto             restricted = std::make_unique<e2_impl>(e2_impl_dependencies{.logger         = test_logger,
                                                                               .agent_notifier = *agent_notifier,
                                                                               .timers         = factory,
                                                                               .e2_client      = *e2_client,
                                                                               .subscription_mngr = *e2_subscription_mngr,
                                                                               .e2sm_mngr = *e2sm_mngr,
                                                                               .task_exec = task_worker,
                                                                               .authority = &authority});
  restricted->handle_e2_tnl_connection_request();
  e2_message query;
  query.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_QUERY);
  auto& request                            = query.pdu.init_msg().value.ric_query_request();
  request->ran_function_id                 = e2sm_kpm_asn1_packer::ran_func_id;
  request->ric_request_id.ric_requestor_id = 4;
  request->ric_query_hdr                   = byte_buffer::create({0x01}).value();
  request->ric_query_definition            = byte_buffer::create({0x02}).value();
  restricted->handle_message(query);
  task_worker.run_pending_tasks();
  const e2_message& answer = e2_client->last_tx_e2_pdu;
  ASSERT_EQ(answer.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::unsuccessful_outcome);
  const auto& failure = answer.pdu.unsuccessful_outcome().value.ric_query_fail();
  EXPECT_EQ(failure->ran_function_id, e2sm_kpm_asn1_packer::ran_func_id);
  EXPECT_EQ(failure->ric_request_id.ric_requestor_id, 4U);
  ASSERT_EQ(failure->cause.type().value, asn1::e2ap::cause_c::types_opts::misc);
  EXPECT_EQ(failure->cause.misc().value, asn1::e2ap::cause_misc_e::om_intervention);
  const auto records = e2_audit_since(start);
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.back().event, ran_functions::audit_event::subscription_refused);
  EXPECT_EQ(records.back().refusal, ran_functions::audit_refusal::function_not_granted);

  // The RAN function that the role grants reaches its service model, which serves no query in this setup.
  request->ran_function_id = 3;
  restricted->handle_message(query);
  task_worker.run_pending_tasks();
  const auto& refused = e2_client->last_tx_e2_pdu.pdu.unsuccessful_outcome().value.ric_query_fail();
  EXPECT_EQ(refused->ran_function_id, 3U);
  ASSERT_EQ(refused->cause.type().value, asn1::e2ap::cause_c::types_opts::ric_service);
  EXPECT_EQ(refused->cause.ric_service().value, asn1::e2ap::cause_ric_service_e::ran_function_not_supported);
}

TEST(e2sm_rc_ric_control_response_test, an_outcome_that_does_not_pack_is_left_out_and_changes_no_result)
{
  // Format 2 lists at least one style: an empty list does not pack.
  e2sm_ric_control_response e2sm_response;
  e2sm_response.ric_ctrl_outcome_present = true;
  asn1::e2sm::e2sm_rc_ctrl_outcome_s outcome;
  outcome.ric_ctrl_outcome_formats.set_ctrl_outcome_format2();
  {
    byte_buffer   buf;
    asn1::bit_ref bref(buf);
    ASSERT_NE(asn1::pack(bref, outcome), asn1::OCUDUASN_SUCCESS);
  }
  e2sm_response.ric_ctrl_outcome = outcome;
  e2sm_rc_asn1_packer packer;

  // An executed control stays executed, and is acknowledged without a cut outcome.
  e2sm_response.success                = true;
  e2_ric_control_response acknowledged = packer.pack_ric_control_response(e2sm_response);
  EXPECT_TRUE(acknowledged.success);
  EXPECT_FALSE(acknowledged.ack->ric_ctrl_outcome_present);
  EXPECT_EQ(acknowledged.ack->ric_ctrl_outcome.size(), 0U);

  // A failed control keeps its cause.
  e2sm_response.success                 = false;
  e2sm_response.cause.set_ric_request() = asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute;
  e2_ric_control_response failed        = packer.pack_ric_control_response(e2sm_response);
  EXPECT_FALSE(failed.success);
  EXPECT_FALSE(failed.failure->ric_ctrl_outcome_present);
  EXPECT_EQ(failed.failure->cause.ric_request().value, asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);

  // An outcome of another service model is not an outcome of E2SM-RC.
  e2sm_response.success          = true;
  e2sm_response.ric_ctrl_outcome = asn1::e2sm_ccc::ctrl_outcome_format_c{};
  acknowledged                   = packer.pack_ric_control_response(e2sm_response);
  EXPECT_TRUE(acknowledged.success);
  EXPECT_FALSE(acknowledged.ack->ric_ctrl_outcome_present);
}

TEST(e2sm_rc_action_definition_test,
     a_definition_is_decoded_into_its_own_alternative_and_one_that_does_not_decode_is_of_no_service_model)
{
  e2sm_rc_asn1_packer packer;

  asn1::e2sm::e2sm_rc_action_definition_s definition;
  definition.ric_style_type = 3;
  definition.ric_action_definition_formats.set_action_definition_format1().ran_p_to_be_reported_list.resize(1);
  byte_buffer packed;
  {
    asn1::bit_ref bref(packed);
    ASSERT_EQ(asn1::pack(bref, definition), asn1::OCUDUASN_SUCCESS);
  }
  e2sm_action_definition decoded = packer.handle_packed_e2sm_action_definition(packed);
  EXPECT_EQ(decoded.service_model, e2sm_service_model_t::RC);
  const auto* rc = std::get_if<asn1::e2sm::e2sm_rc_action_definition_s>(&decoded.action_definition);
  ASSERT_NE(rc, nullptr);
  EXPECT_EQ(rc->ric_style_type, 3);

  // No octet at all: not even the extension bit of the sequence.
  EXPECT_EQ(packer.handle_packed_e2sm_action_definition(byte_buffer{}).service_model, e2sm_service_model_t::UNKNOWN_SM);
}
