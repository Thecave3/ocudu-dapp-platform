// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief E2SM-CCC CONTROL style 2 of O-NRCellDU administrativeState, the refusal of the structures and attributes that
/// CONTROL does not write, and a request that writes O-NRCellDU and O-RRMPolicyRatio at once.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/e2/e2ap_configuration_helpers.h"
#include "ocudu/support/async/async_test_utils.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <gtest/gtest.h>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

namespace {

plmn_identity test_plmn()
{
  return plmn_identity{mobile_country_code::from_string("001").value(), mobile_network_code::from_string("01").value()};
}

nr_cell_global_id_t test_nr_cgi()
{
  return {test_plmn(), nr_cell_identity::create(gnb_id_t{411, 22}, 1).value()};
}

odu::du_param_report make_du_param_report(odu::du_cell_param_report::state_t state)
{
  odu::du_param_report       report;
  odu::du_cell_param_report& cell = report.cells.emplace_back();
  cell.nr_cgi                     = test_nr_cgi();
  cell.state                      = state;
  cell.pci                        = 1;
  cell.tac                        = 7;
  cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
  cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
  cell.init_dl_bwp.crbs           = {0, 52};
  cell.init_ul_bwp.crbs           = {0, 52};
  cell.nof_rrm_policy_prbs        = 52;
  return report;
}

/// DU configurator that applies the administrative state of a cell as a DU manager would, and notifies the provider.
class admin_state_du_configurator : public odu::du_configurator
{
public:
  explicit admin_state_du_configurator(e2sm_ccc_du_cfg_provider& provider_) : provider(provider_) {}

  async_task<odu::du_mac_sched_control_config_response>
  configure_ue_mac_scheduler(const odu::du_mac_sched_control_config& reconf) override
  {
    return launch_no_op_task(odu::du_mac_sched_control_config_response{true, true, true});
  }
  odu::du_param_config_response handle_sync_operator_config(const odu::du_param_config_request& req) override
  {
    return {};
  }
  async_task<odu::du_param_config_response> handle_operator_config(const odu::du_param_config_request& req,
                                                                   task_executor&                      exec) override
  {
    return launch_no_op_task(odu::du_param_config_response{true});
  }
  void handle_ntn_param_update(odu::du_ntn_param_update_request req) override {}

  async_task<odu::du_cell_admin_state_response> handle_cell_admin_state_request(const odu::du_cell_admin_state_request& req,
                                                                               task_executor& exec) override
  {
    requests.push_back(req);
    odu::du_cell_admin_state_response resp;
    resp.result = next_result;
    if (next_result == odu::du_cell_admin_state_response::result_t::applied) {
      resp.state  = req.state;
      resp.active = req.state != odu::du_cell_admin_state::locked;
      odu::du_param_report report = make_du_param_report(resp.active ? odu::du_cell_param_report::state_t::active
                                                                     : odu::du_cell_param_report::state_t::inactive);
      report.cells[0].admin_state = req.state;
      provider.on_new_param_report(report);
    }
    return launch_no_op_task(resp);
  }

  e2sm_ccc_du_cfg_provider&                        provider;
  std::vector<odu::du_cell_admin_state_request>    requests;
  odu::du_cell_admin_state_response::result_t      next_result = odu::du_cell_admin_state_response::result_t::applied;
};

/// Returns a control request of style 2 for the cell of the tests, with the given structures as JSON values.
e2sm_ric_control_request make_request(const std::vector<std::pair<std::string, nlohmann::ordered_json>>& structures)
{
  nlohmann::ordered_json list = nlohmann::ordered_json::array();
  for (const auto& [name, values] : structures) {
    list.push_back({{"ranConfigurationStructureName", name},
                    {"oldValuesOfAttributes", {{"ranConfigurationStructure", values}}},
                    {"newValuesOfAttributes", {{"ranConfigurationStructure", values}}}});
  }
  nlohmann::ordered_json msg_json = {
      {"controlMessageFormat",
       {{"listOfCellsControlled",
         {{{"cellGlobalId", {{"plmnIdentity", {{"mcc", "001"}, {"mnc", "01"}}}, {"nRCellIdentity", fmt::format("{:09x}", test_nr_cgi().nci.value())}}},
           {"listOfConfigurationStructures", list}}}}}}};
  ric_ctrl_msg_s              msg;
  asn1::openapi::read_context ctx;
  ctx.reject_unknown_keys = true;
  EXPECT_TRUE(asn1::openapi::from_json(msg_json, msg, ctx)) << ctx.path << " " << msg_json.dump();
  ric_ctrl_hdr_s hdr;
  hdr.ctrl_hdr_format.ctrl_hdr_format1().ric_style_type = 2;
  e2sm_ric_control_request req                          = {};
  req.service_model                                     = e2sm_service_model_t::CCC;
  req.request_ctrl_hdr                                  = hdr;
  req.request_ctrl_msg                                  = msg;
  return req;
}

nlohmann::ordered_json rrm_policy_ratio(int max_ratio)
{
  return {{"resourceType", "PRB_DL"},
          {"rRMPolicyMemberList", {{{"plmnId", {{"mcc", "001"}, {"mnc", "01"}}}, {"snssai", {{"sst", 1}}}}}},
          {"rRMPolicyMaxRatio", max_ratio},
          {"rRMPolicyMinRatio", 0},
          {"rRMPolicyDedicatedRatio", 0}};
}

class e2sm_ccc_cell_admin_control_test : public ::testing::Test
{
protected:
  e2sm_ccc_cell_admin_control_test()
  {
    service.add_e2sm_rc_control_action_executor(
        std::make_unique<e2sm_ccc_control_o_rrm_policy_ratio_executor>(du_configurator,
                                                                       worker,
                                                                       slice_policy,
                                                                       timer_factory{timers, worker}));
    service.add_e2sm_rc_control_action_executor(
        std::make_unique<e2sm_ccc_control_o_nr_cell_du_executor>(du_configurator, worker, &provider));
    notify(make_du_param_report(odu::du_cell_param_report::state_t::active));
  }

  void notify(const odu::du_param_report& report)
  {
    provider.on_new_param_report(report);
    worker.run_pending_tasks();
  }

  /// Runs a request through the control service as the RIC Control procedure does.
  e2sm_ric_control_response run(const e2sm_ric_control_request& req)
  {
    EXPECT_TRUE(service.control_request_supported(req));
    async_task<e2sm_ric_control_response>         task = service.execute_control_request(req);
    lazy_task_launcher<e2sm_ric_control_response> launcher(task);
    for (unsigned i = 0; i != 10 and not launcher.ready(); ++i) {
      worker.run_pending_tasks();
    }
    EXPECT_TRUE(launcher.ready());
    return launcher.result.value();
  }

  static const e2sm_ccc_ctrl_outcome_format2_s& outcome_of(const e2sm_ric_control_response& resp)
  {
    return std::get<ctrl_outcome_format_c>(resp.ric_ctrl_outcome).ctrl_outcome_format2();
  }

  manual_task_worker                          worker{64};
  timer_manager                               timers;
  std::shared_ptr<dummy_slice_policy_service> slice_policy = std::make_shared<dummy_slice_policy_service>();
  e2ap_config                                 e2ap_cfg     = [] {
    e2ap_config cfg = config_helpers::make_default_e2ap_config();
    cfg.gnb_id      = {411, 22};
    return cfg;
  }();
  e2sm_ccc_du_cfg_provider_impl    provider{e2ap_cfg, worker};
  admin_state_du_configurator      du_configurator{provider};
  e2sm_ccc_control_service_style_2 service;
};

} // namespace

TEST_F(e2sm_ccc_cell_admin_control_test, a_lock_reaches_the_du_and_the_outcome_states_the_locked_cell)
{
  const e2sm_ric_control_response resp = run(make_request({{"O-NRCellDU", {{"administrativeState", "LOCKED"}}}}));
  ASSERT_TRUE(resp.success);
  ASSERT_EQ(du_configurator.requests.size(), 1);
  EXPECT_EQ(du_configurator.requests[0].state, odu::du_cell_admin_state::locked);
  EXPECT_EQ(du_configurator.requests[0].nr_cgi, test_nr_cgi());
  const auto& cell = outcome_of(resp).list_of_cells_for_ctrl_outcome[0];
  ASSERT_EQ(cell.ran_cfg_structures_accepted_list.size(), 1);
  EXPECT_EQ(cell.ran_cfg_structures_failed_list.size(), 0);
  const auto& accepted = cell.ran_cfg_structures_accepted_list[0];
  EXPECT_TRUE(accepted.applied_timestamp_present);
  const o_nr_cell_du_s& current = accepted.current_values_of_attributes.ran_cfg_structure.o_nr_cell_du();
  EXPECT_EQ(current.administrative_state.value, administrative_state_opts::locked);
  EXPECT_EQ(current.operational_state.value, operational_state_opts::disabled);
}

TEST_F(e2sm_ccc_cell_admin_control_test, every_administrative_state_maps_to_the_state_of_the_du)
{
  const std::vector<std::pair<std::string, odu::du_cell_admin_state>> states = {
      {"LOCKED", odu::du_cell_admin_state::locked},
      {"UNLOCKED", odu::du_cell_admin_state::unlocked},
      {"SHUTTINGDOWN", odu::du_cell_admin_state::shutting_down}};
  for (const auto& [name, state] : states) {
    du_configurator.requests.clear();
    const e2sm_ric_control_response resp = run(make_request({{"O-NRCellDU", {{"administrativeState", name}}}}));
    EXPECT_TRUE(resp.success) << name;
    ASSERT_EQ(du_configurator.requests.size(), 1) << name;
    EXPECT_EQ(du_configurator.requests[0].state, state) << name;
  }
}

TEST_F(e2sm_ccc_cell_admin_control_test, the_refusal_of_the_du_is_the_cause_of_the_failed_structure)
{
  const std::vector<std::pair<odu::du_cell_admin_state_response::result_t, cause_opts::options>> results = {
      {odu::du_cell_admin_state_response::result_t::incompatible_state, cause_opts::incompatible_state},
      {odu::du_cell_admin_state_response::result_t::no_such_cell, cause_opts::not_available},
      {odu::du_cell_admin_state_response::result_t::not_supported, cause_opts::not_supported},
      {odu::du_cell_admin_state_response::result_t::failed, cause_opts::unspecified},
      {odu::du_cell_admin_state_response::result_t::not_confirmed_by_cu, cause_opts::unspecified}};
  for (const auto& [result, cause] : results) {
    du_configurator.next_result = result;
    const e2sm_ric_control_response resp =
        run(make_request({{"O-NRCellDU", {{"administrativeState", "SHUTTINGDOWN"}}}}));
    EXPECT_FALSE(resp.success);
    EXPECT_EQ(resp.cause.ric_request().value, asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
    const auto& cell = outcome_of(resp).list_of_cells_for_ctrl_outcome[0];
    ASSERT_EQ(cell.ran_cfg_structures_failed_list.size(), 1);
    EXPECT_EQ(cell.ran_cfg_structures_failed_list[0].cause.value, cause);
  }
}

TEST_F(e2sm_ccc_cell_admin_control_test, an_attribute_that_control_does_not_write_is_refused_as_not_supported)
{
  // The PCI of a running cell is not written: the structure fails and the DU is not asked anything.
  const e2sm_ric_control_response resp =
      run(make_request({{"O-NRCellDU", {{"administrativeState", "LOCKED"}, {"nrPci", 9}}}}));
  EXPECT_FALSE(resp.success);
  EXPECT_TRUE(du_configurator.requests.empty());
  const auto& failed = outcome_of(resp).list_of_cells_for_ctrl_outcome[0].ran_cfg_structures_failed_list;
  ASSERT_EQ(failed.size(), 1);
  EXPECT_EQ(failed[0].cause.value, cause_opts::not_supported);

  // The same attribute with its current value, as a RIC that writes back a reported structure sends it, is accepted.
  const e2sm_ric_control_response same =
      run(make_request({{"O-NRCellDU", {{"administrativeState", "LOCKED"}, {"nrPci", 1}}}}));
  EXPECT_TRUE(same.success);
  EXPECT_EQ(du_configurator.requests.size(), 1);
}

TEST_F(e2sm_ccc_cell_admin_control_test, o_nrcelldu_without_an_attribute_to_write_is_a_semantic_error)
{
  const e2sm_ric_control_response resp = run(make_request({{"O-NRCellDU", {{"nrTac", 7}}}}));
  EXPECT_FALSE(resp.success);
  EXPECT_TRUE(du_configurator.requests.empty());
  EXPECT_EQ(outcome_of(resp).list_of_cells_for_ctrl_outcome[0].ran_cfg_structures_failed_list[0].cause.value,
            cause_opts::semantic_error);
}

TEST_F(e2sm_ccc_cell_admin_control_test, a_structure_that_control_does_not_write_is_refused_in_the_outcome)
{
  // O-BWP is not reconfigured without a restart of the cell: CONTROL does not write it.
  const e2sm_ric_control_response resp =
      run(make_request({{"O-BWP", {{"bwpContext", "DL"}, {"startRB", 0}, {"numberOfRBs", 24}}}}));
  EXPECT_FALSE(resp.success);
  EXPECT_EQ(resp.cause.ric_request().value, asn1::e2ap::cause_ric_request_e::action_not_supported);
  const auto& failed = outcome_of(resp).list_of_cells_for_ctrl_outcome[0].ran_cfg_structures_failed_list;
  ASSERT_EQ(failed.size(), 1);
  EXPECT_EQ(failed[0].ran_cfg_structure_name.to_string(), "O-BWP");
  EXPECT_EQ(failed[0].cause.value, cause_opts::not_supported);
}

TEST_F(e2sm_ccc_cell_admin_control_test, a_request_of_two_structures_gets_one_outcome_per_structure)
{
  const e2sm_ric_control_response resp = run(make_request({{"O-RRMPolicyRatio", rrm_policy_ratio(40)},
                                                           {"O-NRCellDU", {{"administrativeState", "UNLOCKED"}}},
                                                           {"O-BWP", {{"startRB", 4}}}}));
  // O-BWP fails, so the request fails, and the outcome says that the two others were applied.
  EXPECT_FALSE(resp.success);
  EXPECT_EQ(resp.cause.ric_request().value, asn1::e2ap::cause_ric_request_e::ctrl_failed_to_execute);
  ASSERT_EQ(slice_policy->requests.size(), 1);
  ASSERT_EQ(du_configurator.requests.size(), 1);
  const auto& cell = outcome_of(resp).list_of_cells_for_ctrl_outcome[0];
  ASSERT_EQ(cell.ran_cfg_structures_accepted_list.size(), 2);
  EXPECT_EQ(cell.ran_cfg_structures_accepted_list[0].ran_cfg_structure_name.to_string(), "O-RRMPolicyRatio");
  EXPECT_EQ(cell.ran_cfg_structures_accepted_list[1].ran_cfg_structure_name.to_string(), "O-NRCellDU");
  ASSERT_EQ(cell.ran_cfg_structures_failed_list.size(), 1);
  EXPECT_EQ(cell.ran_cfg_structures_failed_list[0].cause.value, cause_opts::not_supported);
}

TEST_F(e2sm_ccc_cell_admin_control_test, the_definition_announces_control_of_administrative_state_alone)
{
  e2sm_ccc_asn1_packer packer(&provider);
  for (const std::string& attribute : e2sm_ccc_control_o_nr_cell_du_executor::written_attributes()) {
    packer.add_controllable_attribute("O-NRCellDU", attribute);
  }
  const asn1::unbounded_octstring<true> packed = packer.pack_ran_function_description();
  const nlohmann::ordered_json json = nlohmann::ordered_json::parse(std::string(packed.begin(), packed.end()));
  unsigned                     controlled = 0;
  for (const auto& structure :
       json["listOfCellsForRANFunctionDefinition"][0]["listOfSupportedCellLevelRANConfigurationStructures"]) {
    const std::string name = structure["ranConfigurationStructureName"];
    for (const auto& attribute : structure["listOfSupportedAttributes"]) {
      const bool control = attribute["supportedServices"].contains("controlService");
      const bool expected =
          name == "O-RRMPolicyRatio" or (name == "O-NRCellDU" and attribute["attributeName"] == "administrativeState");
      EXPECT_EQ(control, expected) << name << "." << attribute["attributeName"];
      controlled += control ? 1 : 0;
    }
  }
  EXPECT_EQ(controlled, 6);
}
