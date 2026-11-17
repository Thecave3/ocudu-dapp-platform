// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/e2/e2ap_configuration_helpers.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <gtest/gtest.h>
#include <optional>
#include <utility>
#include <vector>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

namespace {

/// PLMN of the DU cell of the tests.
plmn_identity test_plmn()
{
  return plmn_identity{mobile_country_code::from_string("001").value(), mobile_network_code::from_string("01").value()};
}

/// NR CGI of the DU cell of the tests: cell 1 of gNB 411, whose ID has 22 bits.
nr_cell_global_id_t test_nr_cgi()
{
  return {test_plmn(), nr_cell_identity::create(gnb_id_t{411, 22}, 1).value()};
}

/// E2SM-CCC global ID of an NR cell.
cell_global_id_c make_cell_global_id(uint64_t nci)
{
  cell_global_id_c out;
  nr_cgi_s&        cgi    = out.set_nr_cgi();
  cgi.plmn_id.mcc_present = true;
  cgi.plmn_id.mcc.from_string("001");
  cgi.plmn_id.mnc_present = true;
  cgi.plmn_id.mnc.from_string("01");
  cgi.nr_cell_id.from_number(nci);
  return out;
}

/// E2AP configuration of the DU of the tests.
e2ap_config make_du_e2ap_config()
{
  e2ap_config cfg = config_helpers::make_default_e2ap_config();
  cfg.gnb_id      = {411, 22};
  return cfg;
}

/// Parameters of a DU with one active cell and one RRM policy member.
odu::du_param_report make_du_param_report()
{
  odu::du_param_report       report;
  odu::du_cell_param_report& cell = report.cells.emplace_back();
  cell.nr_cgi                     = test_nr_cgi();
  cell.state                      = odu::du_cell_param_report::state_t::active;
  cell.pci                        = 1;
  cell.tac                        = 7;
  cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz20;
  cell.dl_carrier.arfcn_f_ref     = 368500;
  cell.dl_carrier.band            = nr_band::n3;
  cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz20;
  cell.ul_carrier.arfcn_f_ref     = 349500;
  cell.ul_carrier.band            = nr_band::n3;
  cell.ssb_arfcn                  = 368410;
  cell.ssb_period                 = ssb_periodicity::ms20;
  cell.ssb_scs                    = subcarrier_spacing::kHz15;
  cell.init_dl_bwp.scs            = subcarrier_spacing::kHz15;
  cell.init_dl_bwp.crbs           = {0, 106};
  cell.init_ul_bwp.scs            = subcarrier_spacing::kHz15;
  cell.init_ul_bwp.crbs           = {4, 104};
  cell.nof_rrm_policy_prbs        = 106;
  // PRB limits of 10%, 30% and 60% of 106 PRBs, rounded down as the DU does.
  cell.rrm_policies.push_back(
      {rrm_policy_member{.plmn_id = test_plmn(),
                         .s_nssai = s_nssai_t{slice_service_type{1}, slice_differentiator::create(1).value()}},
       rrm_policy_ratio_rb_limits{10, 31, 63}});
  return report;
}

/// Returns the PRB limit of a ratio, as the DU computes it when it reconfigures the RRM policies of a cell.
unsigned du_ratio_to_prbs(int64_t ratio, unsigned nof_prbs)
{
  return static_cast<int>((1.0 * ratio / 100) * nof_prbs);
}

/// Returns the RAN Function Definition that a packer announces.
ran_function_definition_s pack_and_read_ran_function_definition(e2sm_ccc_asn1_packer& packer)
{
  const asn1::unbounded_octstring<true> packed = packer.pack_ran_function_description();
  ran_function_definition_s             definition;
  asn1::openapi::read_context           ctx;
  EXPECT_TRUE(asn1::openapi::from_json(
      nlohmann::ordered_json::parse(std::string(packed.begin(), packed.end())), definition, ctx))
      << ctx.path;
  return definition;
}

class e2sm_ccc_cfg_provider_test : public ::testing::Test
{
protected:
  /// Notifies the parameters of the DU and lets the E2 execution context handle them.
  void notify(const odu::du_param_report& report)
  {
    provider.on_new_param_report(report);
    e2_worker.run_pending_tasks();
  }

  /// Returns the instances of a cell-level structure in the DU cell of the tests.
  std::vector<e2sm_ccc_ran_cfg_structure_c> get_cfg_structures(const std::string& cfg_structure_name)
  {
    std::vector<e2sm_ccc_ran_cfg_structure_c> values;
    provider.get_cell_cfg_structures(make_cell_global_id(test_nr_cgi().nci.value()), cfg_structure_name, values);
    return values;
  }

  manual_task_worker            e2_worker{16};
  e2sm_ccc_du_cfg_provider_impl provider{make_du_e2ap_config(), e2_worker};
};

} // namespace

TEST_F(e2sm_ccc_cfg_provider_test, du_holds_cell_level_structures)
{
  ASSERT_EQ(provider.get_supported_cfg_structure_names(e2sm_ccc_cfg_level::cell),
            (std::vector<std::string>{"O-NRCellDU", "O-BWP", "O-RRMPolicyRatio"}));
  ASSERT_TRUE(provider.get_supported_cfg_structure_names(e2sm_ccc_cfg_level::node).empty());
  ASSERT_EQ(provider.get_supported_attribute_names("O-BWP"),
            (std::vector<std::string>{"bwpContext", "isInitialBwp", "subCarrierSpacing", "startRB", "numberOfRBs"}));
  ASSERT_TRUE(provider.get_supported_attribute_names("O-GNBDUFunction").empty());
}

TEST_F(e2sm_ccc_cfg_provider_test, cells_change_when_the_e2_execution_context_handles_the_notification)
{
  provider.on_new_param_report(make_du_param_report());
  ASSERT_TRUE(provider.get_cells().empty());

  e2_worker.run_pending_tasks();
  std::vector<cell_global_id_c> cells = provider.get_cells();
  ASSERT_EQ(cells.size(), 1);
  ASSERT_EQ(cells[0].type(), cell_global_id_c::types::nr_cgi);
  ASSERT_EQ(cells[0].nr_cgi().plmn_id.mcc.to_string(), "001");
  ASSERT_EQ(cells[0].nr_cgi().plmn_id.mnc.to_string(), "01");
  ASSERT_EQ(cells[0].nr_cgi().nr_cell_id.to_number(), test_nr_cgi().nci.value());
}

TEST_F(e2sm_ccc_cfg_provider_test, o_nrcelldu_holds_the_parameters_of_the_cell)
{
  notify(make_du_param_report());

  std::vector<e2sm_ccc_ran_cfg_structure_c> values = get_cfg_structures("O-NRCellDU");
  ASSERT_EQ(values.size(), 1);
  ASSERT_EQ(values[0].type(), e2sm_ccc_ran_cfg_structure_c::types::o_nr_cell_du);
  const o_nr_cell_du_s& cell = values[0].o_nr_cell_du();
  ASSERT_TRUE(cell.cell_local_id_present);
  ASSERT_EQ(cell.cell_local_id, 1);
  ASSERT_TRUE(cell.nr_pci_present);
  ASSERT_EQ(cell.nr_pci, 1);
  ASSERT_TRUE(cell.nr_tac_present);
  ASSERT_EQ(cell.nr_tac, 7);
  ASSERT_EQ(cell.arfcn_dl, 368500);
  ASSERT_EQ(cell.arfcn_ul, 349500);
  ASSERT_EQ(cell.bs_ch_bw_dl, 20);
  ASSERT_EQ(cell.bs_ch_bw_ul, 20);
  ASSERT_EQ(cell.ssb_freq, 368410);
  ASSERT_EQ(cell.ssb_periodicity, 20);
  ASSERT_EQ(cell.ssb_sub_carrier_spacing, 15);
  ASSERT_EQ(cell.bwp_list.size(), 2);
  ASSERT_FALSE(cell.arfcn_sul_present);
  ASSERT_FALSE(cell.ssb_offset_present);
  ASSERT_FALSE(cell.ssb_dur_present);
}

TEST_F(e2sm_ccc_cfg_provider_test, o_nrcelldu_holds_the_state_of_the_cell)
{
  struct state_case {
    odu::du_cell_param_report::state_t du_state;
    operational_state_opts::options    operational_state;
    administrative_state_opts::options administrative_state;
    cell_state_opts::options           cell_state;
  };
  const std::array<state_case, 3> cases = {{
      {odu::du_cell_param_report::state_t::active,
       operational_state_opts::enabled,
       administrative_state_opts::unlocked,
       cell_state_opts::active},
      {odu::du_cell_param_report::state_t::deactivating,
       operational_state_opts::enabled,
       administrative_state_opts::shuttingdown,
       cell_state_opts::active},
      {odu::du_cell_param_report::state_t::inactive,
       operational_state_opts::disabled,
       administrative_state_opts::locked,
       cell_state_opts::inactive},
  }};

  for (const state_case& state : cases) {
    odu::du_param_report report = make_du_param_report();
    report.cells[0].state       = state.du_state;
    notify(report);

    const o_nr_cell_du_s cell = get_cfg_structures("O-NRCellDU").at(0).o_nr_cell_du();
    ASSERT_EQ(cell.operational_state.value, state.operational_state);
    ASSERT_EQ(cell.administrative_state.value, state.administrative_state);
    ASSERT_EQ(cell.cell_state.value, state.cell_state);
  }
}

TEST_F(e2sm_ccc_cfg_provider_test, plmn_info_list_holds_the_slices_of_the_cell)
{
  notify(make_du_param_report());
  o_nr_cell_du_s cell = get_cfg_structures("O-NRCellDU").at(0).o_nr_cell_du();
  ASSERT_EQ(cell.plmn_info_list.size(), 1);
  ASSERT_EQ(cell.plmn_info_list[0].plmn_id.mcc.to_string(), "001");
  ASSERT_EQ(cell.plmn_info_list[0].plmn_id.mnc.to_string(), "01");
  ASSERT_TRUE(cell.plmn_info_list[0].snssai_present);
  ASSERT_EQ(cell.plmn_info_list[0].snssai.sst, 1);
  ASSERT_EQ(cell.plmn_info_list[0].snssai.sd.to_number(), 1);

  // A cell without RRM policy members serves its PLMN with no slice.
  odu::du_param_report report = make_du_param_report();
  report.cells[0].rrm_policies.clear();
  notify(report);
  cell = get_cfg_structures("O-NRCellDU").at(0).o_nr_cell_du();
  ASSERT_EQ(cell.plmn_info_list.size(), 1);
  ASSERT_EQ(cell.plmn_info_list[0].plmn_id.mcc.to_string(), "001");
  ASSERT_FALSE(cell.plmn_info_list[0].snssai_present);
}

TEST_F(e2sm_ccc_cfg_provider_test, o_bwp_holds_the_initial_bwps_of_the_cell)
{
  notify(make_du_param_report());

  std::vector<e2sm_ccc_ran_cfg_structure_c> values = get_cfg_structures("O-BWP");
  ASSERT_EQ(values.size(), 2);
  const o_bwp_s& dl_bwp = values[0].o_bwp();
  ASSERT_EQ(dl_bwp.bwp_context.value, bwp_context_opts::dl);
  ASSERT_EQ(dl_bwp.is_init_bwp.value, is_init_bwp_opts::init);
  ASSERT_EQ(dl_bwp.sub_carrier_spacing, 15);
  ASSERT_EQ(dl_bwp.start_rb, 0);
  ASSERT_EQ(dl_bwp.nof_rbs, 106);
  ASSERT_FALSE(dl_bwp.cp_present);
  const o_bwp_s& ul_bwp = values[1].o_bwp();
  ASSERT_EQ(ul_bwp.bwp_context.value, bwp_context_opts::ul);
  ASSERT_EQ(ul_bwp.is_init_bwp.value, is_init_bwp_opts::init);
  ASSERT_EQ(ul_bwp.start_rb, 4);
  ASSERT_EQ(ul_bwp.nof_rbs, 100);
}

TEST_F(e2sm_ccc_cfg_provider_test, o_rrmpolicyratio_holds_the_ratios_of_each_policy_member)
{
  notify(make_du_param_report());

  std::vector<e2sm_ccc_ran_cfg_structure_c> values = get_cfg_structures("O-RRMPolicyRatio");
  ASSERT_EQ(values.size(), 1);
  const o_rrm_policy_ratio_s& ratio = values[0].o_rrm_policy_ratio();
  ASSERT_EQ(ratio.res_type.value, res_type_opts::prb_dl);
  ASSERT_EQ(ratio.rrm_policy_member_list.size(), 1);
  ASSERT_EQ(ratio.rrm_policy_member_list[0].plmn_id.mcc.to_string(), "001");
  ASSERT_EQ(ratio.rrm_policy_member_list[0].snssai.sst, 1);
  // The PRB limits read as the ratios they come from.
  ASSERT_EQ(ratio.rrm_policy_ded_ratio, 10);
  ASSERT_EQ(ratio.rrm_policy_min_ratio, 30);
  ASSERT_EQ(ratio.rrm_policy_max_ratio, 60);
}

TEST_F(e2sm_ccc_cfg_provider_test, ratio_written_back_gives_the_same_prb_limit)
{
  for (unsigned nof_prbs : {11U, 24U, 25U, 51U, 52U, 79U, 106U, 133U, 160U, 216U, 273U}) {
    for (unsigned ratio = 0; ratio <= 100; ++ratio) {
      const unsigned       nof_rbs        = du_ratio_to_prbs(ratio, nof_prbs);
      odu::du_param_report report         = make_du_param_report();
      report.cells[0].nof_rrm_policy_prbs = nof_prbs;
      report.cells[0].rrm_policies[0].rbs = rrm_policy_ratio_rb_limits{0, 0, nof_rbs};
      notify(report);

      const int64_t reported = get_cfg_structures("O-RRMPolicyRatio").at(0).o_rrm_policy_ratio().rrm_policy_max_ratio;
      ASSERT_EQ(du_ratio_to_prbs(reported, nof_prbs), nof_rbs) << ratio << "% of " << nof_prbs << " PRBs";
    }
  }
}

TEST_F(e2sm_ccc_cfg_provider_test, removed_or_unknown_cell_holds_no_structure)
{
  notify(make_du_param_report());
  std::vector<e2sm_ccc_ran_cfg_structure_c> values;
  ASSERT_FALSE(
      provider.get_cell_cfg_structures(make_cell_global_id(test_nr_cgi().nci.value() + 1), "O-NRCellDU", values));
  ASSERT_FALSE(
      provider.get_cell_cfg_structures(make_cell_global_id(test_nr_cgi().nci.value()), "O-GNBDUFunction", values));

  notify(odu::du_param_report{});
  ASSERT_TRUE(provider.get_cells().empty());
  ASSERT_TRUE(get_cfg_structures("O-NRCellDU").empty());
}

TEST_F(e2sm_ccc_cfg_provider_test, cell_level_structures_write_the_property_names_of_the_schema)
{
  notify(make_du_param_report());

  // A structure has no JSON table of its own, so the test writes it as the value of a reported structure.
  ric_ind_msg_s msg;
  auto&         cells = msg.ind_msg_format.set_ind_msg_format2().list_of_cells_reported;
  cells.resize(1);
  cells[0].cell_global_id = provider.get_cells().at(0);
  auto& reported_list     = cells[0].list_of_cfg_structures_reported;
  reported_list.resize(2);
  reported_list[0].change_type.value = cfg_structure_s::change_type_opts::none;
  reported_list[0].ran_cfg_structure_name.from_string("O-BWP");
  reported_list[0].values_of_attributes.ran_cfg_structure = get_cfg_structures("O-BWP").at(0);
  reported_list[1].change_type.value                      = cfg_structure_s::change_type_opts::none;
  reported_list[1].ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  reported_list[1].values_of_attributes.ran_cfg_structure = get_cfg_structures("O-RRMPolicyRatio").at(0);

  nlohmann::ordered_json json;
  ASSERT_TRUE(asn1::openapi::to_json(json, msg));
  const nlohmann::ordered_json& cell = json.at("indicationMessageFormat").at("listOfCellsReported").at(0);
  ASSERT_EQ(
      cell.at("cellGlobalId"),
      (nlohmann::ordered_json{{"plmnIdentity", {{"mcc", "001"}, {"mnc", "01"}}}, {"nRCellIdentity", "00066C001"}}));
  const nlohmann::ordered_json& reported = cell.at("listOfConfigurationStructuresReported");
  ASSERT_EQ(reported.at(0).at("valuesOfAttributes").at("ranConfigurationStructure"),
            (nlohmann::ordered_json{{"bwpContext", "DL"},
                                    {"isInitialBwp", "INITIAL"},
                                    {"subCarrierSpacing", 15},
                                    {"startRB", 0},
                                    {"numberOfRBs", 106}}));
  const nlohmann::ordered_json member = {{"plmnId", {{"mcc", "001"}, {"mnc", "01"}}},
                                         {"snssai", {{"sst", 1}, {"sd", "000001"}}}};
  ASSERT_EQ(reported.at(1).at("valuesOfAttributes").at("ranConfigurationStructure"),
            (nlohmann::ordered_json{{"resourceType", "PRB_DL"},
                                    {"rRMPolicyMemberList", nlohmann::ordered_json::array({member})},
                                    {"rRMPolicyMaxRatio", 60},
                                    {"rRMPolicyMinRatio", 30},
                                    {"rRMPolicyDedicatedRatio", 10}}));
}

TEST_F(e2sm_ccc_cfg_provider_test, ran_function_definition_announces_the_cells_of_the_du)
{
  odu::du_param_report report = make_du_param_report();
  report.cells.push_back(report.cells[0]);
  report.cells[1].nr_cgi.nci = nr_cell_identity::create(gnb_id_t{411, 22}, 2).value();
  notify(report);

  e2sm_ccc_asn1_packer            packer(&provider);
  const ran_function_definition_s definition = pack_and_read_ran_function_definition(packer);
  ASSERT_EQ(definition.list_of_cells_for_ran_function_definition.size(), 2);
  for (unsigned i = 0; i != 2; ++i) {
    const cell_for_ran_function_definition_s& cell = definition.list_of_cells_for_ran_function_definition[i];
    ASSERT_EQ(cell.cell_global_id.nr_cgi().nr_cell_id.to_number(), report.cells[i].nr_cgi.nci.value());
    ASSERT_EQ(cell.cell_global_id.nr_cgi().plmn_id.mcc.to_string(), "001");
    ASSERT_EQ(cell.list_of_supported_cell_level_ran_cfg_structures.size(), 3);
    for (const ran_cfg_structure_s& structure : cell.list_of_supported_cell_level_ran_cfg_structures) {
      const std::string name = structure.ran_cfg_structure_name.to_string();
      ASSERT_EQ(structure.list_of_supported_attributes.size(), provider.get_supported_attribute_names(name).size())
          << name;
      for (const attribute_s& attribute : structure.list_of_supported_attributes) {
        const ric_services_s& services = attribute.supported_services;
        // Event Trigger Style 2, Periodic, in Format 3.
        ASSERT_TRUE(services.event_trigger_present);
        ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles.size(), 1);
        ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles[0].event_trigger_style_type, 2);
        ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles[0].event_trigger_format_type, 3);
        // REPORT Service Style 2, Cell-Level Configuration, upon Event Trigger Style 2.
        ASSERT_TRUE(services.report_service_present);
        ASSERT_EQ(services.report_service.list_of_supported_report_styles.size(), 1);
        const report_style_s& report_style = services.report_service.list_of_supported_report_styles[0];
        ASSERT_EQ(report_style.report_service_style_type, 2);
        ASSERT_EQ(report_style.list_of_supported_event_trigger_styles_for_report_style.size(), 1);
        ASSERT_EQ(report_style.list_of_supported_event_trigger_styles_for_report_style[0].event_trigger_style_type, 2);
        ASSERT_EQ(report_style.report_service_action_definition_format_type, 2);
        ASSERT_EQ(report_style.report_service_ind_hdr_format_type, 1);
        ASSERT_EQ(report_style.report_service_ind_msg_format_type, 2);
        // CONTROL Service Style 2 writes the attributes of O-RRMPolicyRatio only.
        ASSERT_EQ(services.ctrl_service_present, name == "O-RRMPolicyRatio") << name;
        if (services.ctrl_service_present) {
          ASSERT_EQ(services.ctrl_service.list_of_supported_ctrl_styles.size(), 1);
          ASSERT_EQ(services.ctrl_service.list_of_supported_ctrl_styles[0].ctrl_service_style_type, 2);
        }
      }
    }
  }
}

TEST_F(e2sm_ccc_cfg_provider_test, ran_function_definition_without_provider_announces_no_cell)
{
  e2sm_ccc_asn1_packer packer;
  ASSERT_EQ(pack_and_read_ran_function_definition(packer).list_of_cells_for_ran_function_definition.size(), 0);
}

namespace {

/// Returns the bytes of a JSON document.
byte_buffer to_json_bytes(const std::string& json)
{
  return byte_buffer{byte_buffer::fallback_allocation_tag{},
                     span<const uint8_t>(reinterpret_cast<const uint8_t*>(json.data()), json.size())};
}

/// Returns the JSON document that a buffer holds.
nlohmann::ordered_json parse_json(const byte_buffer& bytes)
{
  return nlohmann::ordered_json::parse(std::string(bytes.begin(), bytes.end()));
}

/// Returns a definition of REPORT Service Style 2 that asks for a cell-level structure, in a cell or in every cell.
ric_action_definition_s make_cell_level_definition(std::optional<uint64_t>         nci,
                                                   const std::string&              cfg_structure_name,
                                                   const std::vector<std::string>& attribute_names = {})
{
  ric_action_definition_s definition;
  definition.ric_style_type = 2;
  auto& cells =
      definition.action_definition_format.set_action_definition_format2().list_of_cell_cfgs_to_be_reported_for_adf;
  cells.resize(1);
  if (nci.has_value()) {
    cells[0].cell_global_id_present = true;
    cells[0].cell_global_id         = make_cell_global_id(*nci);
  }
  auto& structures = cells[0].list_of_cell_level_ran_cfg_structures_for_adf;
  structures.resize(1);
  structures[0].report_type.value = ran_cfg_structure_for_adf_s::report_type_opts::all;
  structures[0].ran_cfg_structure_name.from_string(cfg_structure_name);
  structures[0].list_of_attributes.resize(attribute_names.size());
  for (unsigned i = 0, e = attribute_names.size(); i != e; ++i) {
    structures[0].list_of_attributes[i].attribute_name.from_string(attribute_names[i]);
  }
  return definition;
}

/// Returns the JSON encoding of a RIC action definition.
byte_buffer pack_definition(const ric_action_definition_s& definition)
{
  nlohmann::ordered_json json;
  EXPECT_TRUE(asn1::openapi::to_json(json, definition));
  return to_json_bytes(json.dump());
}

/// Returns a REPORT action whose definition is the JSON encoding of a RIC action definition.
asn1::e2ap::ric_action_to_be_setup_item_s make_report_action(const ric_action_definition_s& definition)
{
  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id         = 1;
  action.ric_action_type       = asn1::e2ap::ric_action_type_e::report;
  action.ric_action_definition = pack_definition(definition);
  return action;
}

/// Returns the structures that the first cell of an indication message reports.
const nlohmann::ordered_json& first_cell_structures(const nlohmann::ordered_json& msg)
{
  return msg.at("indicationMessageFormat").at("listOfCellsReported").at(0).at("listOfConfigurationStructuresReported");
}

class e2sm_ccc_report_test : public e2sm_ccc_cfg_provider_test
{
protected:
  e2sm_ccc_report_test() { notify(make_du_param_report()); }

  /// Returns the REPORT service of an action definition.
  std::unique_ptr<e2sm_report_service> make_report_service(const ric_action_definition_s& definition)
  {
    return e2sm_ccc.get_e2sm_report_service(pack_definition(definition));
  }

  e2sm_ccc_asn1_packer packer{&provider};
  e2sm_ccc_impl        e2sm_ccc{ocudulog::fetch_basic_logger("TEST"), packer, &provider};
};

} // namespace

TEST_F(e2sm_ccc_report_test, periodic_event_trigger_sets_the_report_period)
{
  for (unsigned period : {10U, 500U, 4294967295U}) {
    const std::string trigger_json = R"({"eventTriggerDefinitionFormat":{"period":)" + std::to_string(period) + "}}";
    const e2sm_event_trigger_definition trigger =
        packer.handle_packed_event_trigger_definition(to_json_bytes(trigger_json));
    ASSERT_EQ(trigger.ric_service_type, e2sm_event_trigger_definition::e2sm_ric_service_type_t::REPORT) << trigger_json;
    ASSERT_EQ(trigger.report_period, period) << trigger_json;
  }
}

TEST_F(e2sm_ccc_report_test, event_trigger_without_a_valid_period_is_not_supported)
{
  // Format 2 of Event Trigger Style 1, upon a cell-level configuration change.
  ric_event_trigger_definition_s on_change;
  auto& cells = on_change.event_trigger_definition_format.set_event_trigger_definition_format2()
                    .list_of_cell_level_cfg_structures_for_event_trigger;
  cells.resize(1);
  cells[0].list_of_ran_cfg_structures_for_event_trigger.resize(1);
  cells[0].list_of_ran_cfg_structures_for_event_trigger[0].ran_cfg_structure_name.from_string("O-BWP");
  nlohmann::ordered_json on_change_json;
  ASSERT_TRUE(asn1::openapi::to_json(on_change_json, on_change));

  for (const std::string& trigger_json :
       {std::string{"not json"},
        std::string{"{}"},
        on_change_json.dump(),
        std::string{R"({"eventTriggerDefinitionFormat":{"period":9}})"},
        std::string{R"({"eventTriggerDefinitionFormat":{"period":4294967296}})"},
        std::string{R"({"eventTriggerDefinitionFormat":{"period":500},"period":500})"}}) {
    ASSERT_EQ(packer.handle_packed_event_trigger_definition(to_json_bytes(trigger_json)).ric_service_type,
              e2sm_event_trigger_definition::e2sm_ric_service_type_t::UNKNOWN)
        << trigger_json;
  }
}

TEST_F(e2sm_ccc_report_test, report_action_is_supported_for_the_structures_and_attributes_of_the_du)
{
  const uint64_t nci = test_nr_cgi().nci.value();
  for (const ric_action_definition_s& definition :
       {make_cell_level_definition(nci, "O-NRCellDU"),
        make_cell_level_definition(std::nullopt, "O-BWP"),
        make_cell_level_definition(nci, "O-RRMPolicyRatio", {"rRMPolicyMaxRatio", "rRMPolicyMinRatio"}),
        // Names spelled as the JSON schema does.
        make_cell_level_definition(nci, "o-nrcelldu", {"nrPci", "plmnInfoList", "bwpList"})}) {
    ASSERT_TRUE(e2sm_ccc.action_supported(make_report_action(definition)));
    ASSERT_NE(make_report_service(definition), nullptr);
  }
}

TEST_F(e2sm_ccc_report_test, report_action_for_what_the_du_does_not_hold_is_not_supported)
{
  const uint64_t nci = test_nr_cgi().nci.value();

  ric_action_definition_s change = make_cell_level_definition(nci, "O-BWP");
  change.action_definition_format.action_definition_format2()
      .list_of_cell_cfgs_to_be_reported_for_adf[0]
      .list_of_cell_level_ran_cfg_structures_for_adf[0]
      .report_type.value = ran_cfg_structure_for_adf_s::report_type_opts::change;

  ric_action_definition_s node_level;
  node_level.ric_style_type = 1;
  auto& node_structures =
      node_level.action_definition_format.set_action_definition_format1().list_of_node_level_ran_cfg_structures_for_adf;
  node_structures.resize(1);
  node_structures[0].report_type.value = ran_cfg_structure_for_adf_s::report_type_opts::all;
  node_structures[0].ran_cfg_structure_name.from_string("O-GNBDUFunction");

  ric_action_definition_s style_of_another_format = make_cell_level_definition(nci, "O-BWP");
  style_of_another_format.ric_style_type          = 1;

  const std::vector<std::pair<const char*, ric_action_definition_s>> definitions = {
      {"a cell that the DU does not have", make_cell_level_definition(nci + 1, "O-NRCellDU")},
      {"a structure that is not a cell-level structure of the DU", make_cell_level_definition(nci, "O-GNBDUFunction")},
      {"an attribute that the DU does not fill", make_cell_level_definition(nci, "O-NRCellDU", {"arfcnSUL"})},
      {"an attribute of another structure", make_cell_level_definition(nci, "O-BWP", {"nrPci"})},
      {"the report type change", change},
      {"REPORT Service Style 1", node_level},
      {"a style of another format", style_of_another_format}};
  for (const auto& [description, definition] : definitions) {
    ASSERT_FALSE(e2sm_ccc.action_supported(make_report_action(definition))) << description;
  }
  ASSERT_EQ(make_report_service(node_level), nullptr);
}

TEST_F(e2sm_ccc_report_test, service_model_without_provider_has_no_report_service)
{
  e2sm_ccc_impl                 without_provider{ocudulog::fetch_basic_logger("TEST"), packer};
  const ric_action_definition_s definition = make_cell_level_definition(test_nr_cgi().nci.value() + 1, "O-NRCellDU");

  // Without a provider, the service model checks only that the definition decodes.
  ASSERT_TRUE(without_provider.action_supported(make_report_action(definition)));
  ASSERT_EQ(without_provider.get_e2sm_report_service(pack_definition(definition)), nullptr);
}

TEST_F(e2sm_ccc_report_test, report_holds_every_instance_of_the_structures_of_the_action)
{
  ric_action_definition_s definition = make_cell_level_definition(test_nr_cgi().nci.value(), "O-BWP");
  auto&                   structures = definition.action_definition_format.action_definition_format2()
                         .list_of_cell_cfgs_to_be_reported_for_adf[0]
                         .list_of_cell_level_ran_cfg_structures_for_adf;
  structures.resize(2);
  structures[1].report_type.value = ran_cfg_structure_for_adf_s::report_type_opts::all;
  structures[1].ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  std::unique_ptr<e2sm_report_service> report = make_report_service(definition);
  ASSERT_NE(report, nullptr);

  // Every period collects the structures again.
  for (unsigned period = 0; period != 2; ++period) {
    ASSERT_TRUE(report->collect_measurements());
    ASSERT_TRUE(report->is_ind_msg_ready());
    const nlohmann::ordered_json  msg   = parse_json(report->get_indication_message());
    const nlohmann::ordered_json& cells = msg.at("indicationMessageFormat").at("listOfCellsReported");
    ASSERT_EQ(cells.size(), 1);
    ASSERT_EQ(cells[0].at("cellGlobalId").at("nRCellIdentity").get<std::string>(), "00066C001");
    // The initial DL and UL BWPs, and the RRM policy member of the cell.
    const nlohmann::ordered_json& reported = first_cell_structures(msg);
    ASSERT_EQ(reported.size(), 3);
    for (const nlohmann::ordered_json& structure : reported) {
      ASSERT_EQ(structure.at("changeType").get<std::string>(), "none");
      ASSERT_FALSE(structure.contains("oldValuesOfAttributes"));
    }
    const auto values = [&reported](unsigned i) -> const nlohmann::ordered_json& {
      return reported[i].at("valuesOfAttributes").at("ranConfigurationStructure");
    };
    ASSERT_EQ(reported[0].at("ranConfigurationStructureName").get<std::string>(), "O-BWP");
    ASSERT_EQ(values(0).at("bwpContext").get<std::string>(), "DL");
    ASSERT_EQ(reported[1].at("ranConfigurationStructureName").get<std::string>(), "O-BWP");
    ASSERT_EQ(values(1).at("bwpContext").get<std::string>(), "UL");
    ASSERT_EQ(reported[2].at("ranConfigurationStructureName").get<std::string>(), "O-RRMPolicyRatio");
    ASSERT_EQ(values(2).at("rRMPolicyMaxRatio").get<int>(), 60);
    // The message of a collection is sent once.
    ASSERT_FALSE(report->is_ind_msg_ready());
  }

  const nlohmann::ordered_json hdr = parse_json(report->get_indication_header()).at("indicationHeaderFormat");
  ASSERT_EQ(hdr.at("indicationReason").get<std::string>(), "periodic");
  // A 64-bit NTP timestamp, whose 8 octets the JSON writes as 16 hexadecimal digits.
  ASSERT_EQ(hdr.at("eventTime").get<std::string>().size(), 16);
}

TEST_F(e2sm_ccc_report_test, report_holds_only_the_attributes_that_the_action_lists)
{
  std::unique_ptr<e2sm_report_service> report =
      make_report_service(make_cell_level_definition(test_nr_cgi().nci.value(), "O-NRCellDU", {"NRPCI", "arfcnDL"}));
  ASSERT_NE(report, nullptr);
  ASSERT_TRUE(report->collect_measurements());
  ASSERT_TRUE(report->is_ind_msg_ready());

  const nlohmann::ordered_json msg = parse_json(report->get_indication_message());
  ASSERT_EQ(first_cell_structures(msg).at(0).at("valuesOfAttributes").at("ranConfigurationStructure"),
            (nlohmann::ordered_json{{"nrPci", 1}, {"arfcnDL", 368500}}));
}

TEST_F(e2sm_ccc_report_test, report_of_an_action_without_a_cell_holds_every_cell_of_the_du)
{
  odu::du_param_report params = make_du_param_report();
  params.cells.push_back(params.cells[0]);
  params.cells[1].nr_cgi.nci = nr_cell_identity::create(gnb_id_t{411, 22}, 2).value();
  notify(params);

  std::unique_ptr<e2sm_report_service> report =
      make_report_service(make_cell_level_definition(std::nullopt, "O-NRCellDU"));
  ASSERT_NE(report, nullptr);
  ASSERT_TRUE(report->collect_measurements());
  const nlohmann::ordered_json  msg   = parse_json(report->get_indication_message());
  const nlohmann::ordered_json& cells = msg.at("indicationMessageFormat").at("listOfCellsReported");
  ASSERT_EQ(cells.size(), 2);
  ASSERT_EQ(cells[0].at("cellGlobalId").at("nRCellIdentity").get<std::string>(), "00066C001");
  ASSERT_EQ(cells[1].at("cellGlobalId").at("nRCellIdentity").get<std::string>(), "00066C002");
}

TEST_F(e2sm_ccc_report_test, report_is_not_ready_when_the_du_has_no_cell_of_the_action)
{
  std::unique_ptr<e2sm_report_service> report =
      make_report_service(make_cell_level_definition(test_nr_cgi().nci.value(), "O-NRCellDU"));
  ASSERT_NE(report, nullptr);

  notify(odu::du_param_report{});
  ASSERT_TRUE(report->collect_measurements());
  ASSERT_FALSE(report->is_ind_msg_ready());
}
