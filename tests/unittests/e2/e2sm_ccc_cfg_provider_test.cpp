// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_cfg_defs.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_cfg_provider_view.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/e2/e2_du_factory.h"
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
  ASSERT_EQ(provider.get_supported_cfg_structure_names(e2sm_ccc_cfg_level::node),
            (std::vector<std::string>{"O-GNBDUFunction"}));
  ASSERT_EQ(provider.get_supported_attribute_names("O-BWP"),
            (std::vector<std::string>{"bwpContext", "isInitialBwp", "subCarrierSpacing", "startRB", "numberOfRBs"}));
  ASSERT_EQ(provider.get_supported_attribute_names("O-GNBDUFunction"),
            (std::vector<std::string>{"gNBDUId", "gNBDUName", "gNBId", "gNBIdLength"}));
  ASSERT_TRUE(provider.get_supported_attribute_names("O-GNBCUCPFunction").empty());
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
        // Event Trigger Style 2, Periodic, in Format 3, and for the attributes of the provider that change at run time
        // Event Trigger Style 1, upon change, in Format 2.
        const bool upon_change = is_e2sm_ccc_attribute_reported_upon_change(name, attribute.attribute_name.to_string());
        ASSERT_TRUE(services.event_trigger_present);
        ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles.size(), upon_change ? 2 : 1);
        ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles[0].event_trigger_style_type, 2);
        ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles[0].event_trigger_format_type, 3);
        if (upon_change) {
          ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles[1].event_trigger_style_type, 1);
          ASSERT_EQ(services.event_trigger.list_of_supported_event_trigger_styles[1].event_trigger_format_type, 2);
        }
        // REPORT Service Style 2, Cell-Level Configuration, upon the same event trigger styles.
        ASSERT_TRUE(services.report_service_present);
        ASSERT_EQ(services.report_service.list_of_supported_report_styles.size(), 1);
        const report_style_s& report_style = services.report_service.list_of_supported_report_styles[0];
        ASSERT_EQ(report_style.report_service_style_type, 2);
        ASSERT_EQ(report_style.list_of_supported_event_trigger_styles_for_report_style.size(), upon_change ? 2 : 1);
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

// Without a provider and without the cells of the slice policy core, the definition keeps a placeholder cell that
// announces CONTROL Service Style 2 of O-RRMPolicyRatio, and no REPORT: the DU knows no cell to report.
TEST_F(e2sm_ccc_cfg_provider_test, ran_function_definition_without_provider_announces_control_only)
{
  e2sm_ccc_asn1_packer            packer;
  const ran_function_definition_s definition = pack_and_read_ran_function_definition(packer);
  ASSERT_EQ(definition.list_of_cells_for_ran_function_definition.size(), 1);
  const cell_for_ran_function_definition_s& cell = definition.list_of_cells_for_ran_function_definition[0];
  ASSERT_EQ(cell.list_of_supported_cell_level_ran_cfg_structures.size(), 1);
  ASSERT_EQ(cell.list_of_supported_cell_level_ran_cfg_structures[0].ran_cfg_structure_name.to_string(),
            "O-RRMPolicyRatio");
  for (const attribute_s& attribute :
       cell.list_of_supported_cell_level_ran_cfg_structures[0].list_of_supported_attributes) {
    ASSERT_TRUE(attribute.supported_services.ctrl_service_present);
    ASSERT_FALSE(attribute.supported_services.report_service_present);
    ASSERT_FALSE(attribute.supported_services.event_trigger_present);
  }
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
  // The E2 agent reports at most once an hour, so the packer takes periods of 10 ms to one hour.
  for (unsigned period : {10U, 500U, 3600000U}) {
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
  // A structure that the DU does not hold, which it does not report upon change.
  cells[0].list_of_ran_cfg_structures_for_event_trigger[0].ran_cfg_structure_name.from_string(
      "O-CESManagementFunction");
  nlohmann::ordered_json on_change_json;
  ASSERT_TRUE(asn1::openapi::to_json(on_change_json, on_change));

  for (const std::string& trigger_json :
       {std::string{"not json"},
        std::string{"{}"},
        on_change_json.dump(),
        std::string{R"({"eventTriggerDefinitionFormat":{"period":9}})"},
        std::string{R"({"eventTriggerDefinitionFormat":{"period":4294967296}})"},
        // Above the period of one hour that the E2 agent serves.
        std::string{R"({"eventTriggerDefinitionFormat":{"period":3600001}})"},
        std::string{R"({"eventTriggerDefinitionFormat":{"period":4294967295}})"},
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
  node_structures[0].ran_cfg_structure_name.from_string("O-GNBCUCPFunction");

  ric_action_definition_s style_of_another_format = make_cell_level_definition(nci, "O-BWP");
  style_of_another_format.ric_style_type          = 1;

  const std::vector<std::pair<const char*, ric_action_definition_s>> definitions = {
      {"a cell that the DU does not have", make_cell_level_definition(nci + 1, "O-NRCellDU")},
      {"a structure that is not a cell-level structure of the DU", make_cell_level_definition(nci, "O-GNBDUFunction")},
      {"an attribute that the DU does not fill", make_cell_level_definition(nci, "O-NRCellDU", {"arfcnSUL"})},
      {"an attribute of another structure", make_cell_level_definition(nci, "O-BWP", {"nrPci"})},
      {"the report type change", change},
      {"REPORT Service Style 1 of a node-level structure that the DU does not hold", node_level},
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

namespace {

/// Slice policy core that controls the DU cell of the tests and reports its changes to one listener.
class fake_slice_policy final : public ran_functions::slice_policy_service
{
public:
  fake_slice_policy()
  {
    ran_functions::slice_policy_cell& cell = cell_list.emplace_back();
    cell.nr_cgi                            = test_nr_cgi();
    cell.nof_prbs                          = 106;
    cell.configured.push_back(make_du_param_report().cells[0].rrm_policies[0]);
  }

  const std::vector<ran_functions::slice_policy_cell>& cells() const noexcept override { return cell_list; }
  unsigned minimum_lead_slots(du_cell_index_t cell_index) const noexcept override { return 1; }
  bool     authorises(const ran_functions::control_origin& origin) const noexcept override { return true; }
  void     execute(const ran_functions::slice_policy_request& request,
                   ran_functions::slice_policy_completion     on_outcome) override
  {
  }
  void poll() noexcept override {}
  bool has_pending() const noexcept override { return false; }
  void set_store(ran_functions::slice_policy_store* store) noexcept override {}
  bool read(du_cell_index_t cell_index, ran_functions::slice_policy_state& state) override { return false; }
  ran_functions::slice_policy_stats stats() const noexcept override { return {}; }
  bool                              reports_changes() const noexcept override { return true; }
  uint64_t                          add_change_listener(ran_functions::slice_policy_change_listener listener_) override
  {
    listener = std::move(listener_);
    return 1;
  }
  void remove_change_listener(uint64_t listener_id) override { listener = nullptr; }

  std::vector<ran_functions::slice_policy_cell> cell_list;
  ran_functions::slice_policy_change_listener   listener;
};

/// E2AP configuration of the DU of the tests, with or without the cell-level structures.
e2ap_config make_du_e2ap_config(bool cell_structures)
{
  e2ap_config cfg              = make_du_e2ap_config();
  cfg.e2sm_ccc_cell_structures = cell_structures;
  return cfg;
}

/// Periodic event trigger of Event Trigger Style 2, in Format 3.
byte_buffer periodic_trigger()
{
  return to_json_bytes(R"({"eventTriggerDefinitionFormat":{"period":500}})");
}

/// The services of the DU without the cell-level structures (e2.e2sm_ccc_cell_structures false), as the E2 agent
/// creates them: the provider holds O-RRMPolicyRatio of the slice policy core alone.
class e2sm_ccc_without_cell_structures_test : public ::testing::Test
{
protected:
  e2sm_ccc_without_cell_structures_test()
  {
    packer.set_report_cells(slice_policy->cells(), slice_policy->reports_changes());
    // The DU notifies nothing to such a provider; one that it would notify changes nothing.
    provider.on_new_param_report(make_du_param_report());
    e2_worker.run_pending_tasks();
  }

  manual_task_worker                 e2_worker{16};
  std::shared_ptr<fake_slice_policy> slice_policy = std::make_shared<fake_slice_policy>();
  e2sm_ccc_du_cfg_provider_impl      provider{make_du_e2ap_config(false), e2_worker, slice_policy};
  e2sm_ccc_asn1_packer               packer{&provider};
  e2sm_ccc_impl                      e2sm_ccc{ocudulog::fetch_basic_logger("TEST"), packer, &provider};
};

} // namespace

TEST_F(e2sm_ccc_without_cell_structures_test, provider_holds_o_rrmpolicyratio_of_the_slice_policy_core_alone)
{
  ASSERT_EQ(provider.get_supported_cfg_structure_names(e2sm_ccc_cfg_level::cell),
            (std::vector<std::string>{"O-RRMPolicyRatio"}));
  ASSERT_TRUE(provider.get_supported_attribute_names("O-NRCellDU").empty());
  ASSERT_TRUE(provider.get_supported_attribute_names("O-BWP").empty());
  ASSERT_EQ(provider.get_supported_attribute_names("O-RRMPolicyRatio").size(), 5);

  // The cells of the slice policy core.
  const std::vector<cell_global_id_c> cells = provider.get_cells();
  ASSERT_EQ(cells.size(), 1);
  ASSERT_EQ(cells[0].nr_cgi().nr_cell_id.to_number(), test_nr_cgi().nci.value());

  std::vector<e2sm_ccc_ran_cfg_structure_c> values;
  ASSERT_FALSE(provider.get_cell_cfg_structures(cells[0], "O-NRCellDU", values));
  ASSERT_FALSE(provider.get_cell_cfg_structures(cells[0], "O-BWP", values));
  ASSERT_TRUE(provider.get_cell_cfg_structures(cells[0], "O-RRMPolicyRatio", values));
  ASSERT_EQ(values.size(), 1);
  ASSERT_EQ(values[0].o_rrm_policy_ratio().rrm_policy_max_ratio, 60);

  // A change of the limits in force is what the provider states.
  ran_functions::slice_policy_change change;
  change.nr_cgi                                     = test_nr_cgi();
  change.nof_prbs                                   = 106;
  ran_functions::slice_policy_member_change& member = change.members.emplace_back();
  member.member                                     = slice_policy->cell_list[0].configured[0].rrc_member;
  member.after                                      = rrm_policy_ratio_rb_limits{0, 0, 26};
  member.after_ratios                               = ran_functions::slice_policy_ratios{0, 0, 25};
  slice_policy->listener(change);
  ASSERT_TRUE(provider.get_cell_cfg_structures(cells[0], "O-RRMPolicyRatio", values));
  ASSERT_EQ(values[0].o_rrm_policy_ratio().rrm_policy_max_ratio, 25);
}

// The definition lists O-RRMPolicyRatio alone in every cell, with both event trigger styles: style 1 upon change
// for the ratios, style 2 periodic for every attribute, and CONTROL style 2. With the switch on, the same cell lists
// O-NRCellDU, O-BWP and O-RRMPolicyRatio (ran_function_definition_announces_the_cells_of_the_du).
TEST_F(e2sm_ccc_without_cell_structures_test, ran_function_definition_announces_o_rrmpolicyratio_alone)
{
  const ran_function_definition_s definition = pack_and_read_ran_function_definition(packer);
  ASSERT_EQ(definition.list_of_cells_for_ran_function_definition.size(), 1);
  const cell_for_ran_function_definition_s& cell = definition.list_of_cells_for_ran_function_definition[0];
  ASSERT_EQ(cell.cell_global_id.nr_cgi().nr_cell_id.to_number(), test_nr_cgi().nci.value());
  ASSERT_EQ(cell.list_of_supported_cell_level_ran_cfg_structures.size(), 1);
  const ran_cfg_structure_s& structure = cell.list_of_supported_cell_level_ran_cfg_structures[0];
  ASSERT_EQ(structure.ran_cfg_structure_name.to_string(), "O-RRMPolicyRatio");
  ASSERT_EQ(structure.list_of_supported_attributes.size(), 5);
  for (const attribute_s& attribute : structure.list_of_supported_attributes) {
    const std::string     name     = attribute.attribute_name.to_string();
    const bool            is_ratio = name.find("Ratio") != std::string::npos;
    const ric_services_s& services = attribute.supported_services;
    ASSERT_TRUE(services.event_trigger_present) << name;
    std::vector<int64_t> styles;
    for (const event_trigger_style_s& style : services.event_trigger.list_of_supported_event_trigger_styles) {
      styles.push_back(style.event_trigger_style_type);
      ASSERT_EQ(style.event_trigger_format_type, style.event_trigger_style_type == 1 ? 2 : 3) << name;
    }
    ASSERT_EQ(styles, is_ratio ? (std::vector<int64_t>{2, 1}) : (std::vector<int64_t>{2})) << name;
    ASSERT_TRUE(services.report_service_present) << name;
    ASSERT_EQ(services.report_service.list_of_supported_report_styles.size(), 1) << name;
    ASSERT_EQ(services.report_service.list_of_supported_report_styles[0].report_service_style_type, 2) << name;
    ASSERT_TRUE(services.ctrl_service_present) << name;
  }
}

TEST_F(e2sm_ccc_without_cell_structures_test, admission_refuses_o_nrcelldu_and_o_bwp)
{
  const uint64_t nci = test_nr_cgi().nci.value();
  for (const char* name : {"O-NRCellDU", "O-BWP", "o-nrcelldu"}) {
    const ric_action_definition_s definition = make_cell_level_definition(nci, name);
    ASSERT_FALSE(e2sm_ccc.action_supported(make_report_action(definition), periodic_trigger())) << name;
    ASSERT_FALSE(e2sm_ccc.action_supported(make_report_action(make_cell_level_definition(std::nullopt, name)),
                                           periodic_trigger()))
        << name;
  }
  ASSERT_EQ(packer.handle_packed_event_trigger_definition(periodic_trigger()).ric_service_type,
            e2sm_event_trigger_definition::e2sm_ric_service_type_t::REPORT);

  // O-RRMPolicyRatio is admitted and reported periodically.
  const ric_action_definition_s definition = make_cell_level_definition(nci, "O-RRMPolicyRatio", {"rRMPolicyMaxRatio"});
  ASSERT_TRUE(e2sm_ccc.action_supported(make_report_action(definition), periodic_trigger()));
  std::unique_ptr<e2sm_report_service> report =
      e2sm_ccc.get_e2sm_report_service(pack_definition(definition), periodic_trigger());
  ASSERT_NE(report, nullptr);
  ASSERT_TRUE(report->collect_measurements());
  ASSERT_TRUE(report->is_ind_msg_ready());
  const nlohmann::ordered_json msg = parse_json(report->get_indication_message());
  ASSERT_EQ(first_cell_structures(msg).at(0).at("ranConfigurationStructureName").get<std::string>(),
            "O-RRMPolicyRatio");
  ASSERT_EQ(first_cell_structures(msg).at(0).at("valuesOfAttributes").at("ranConfigurationStructure"),
            (nlohmann::ordered_json{{"rRMPolicyMaxRatio", 60}}));
}

// With the switch on, the same actions are admitted: the switch alone takes O-NRCellDU and O-BWP away.
TEST_F(e2sm_ccc_report_test, admission_with_cell_structures_accepts_o_nrcelldu_and_o_bwp_periodically)
{
  const uint64_t nci = test_nr_cgi().nci.value();
  for (const char* name : {"O-NRCellDU", "O-BWP", "O-RRMPolicyRatio"}) {
    ASSERT_TRUE(
        e2sm_ccc.action_supported(make_report_action(make_cell_level_definition(nci, name)), periodic_trigger()))
        << name;
  }
}

// The factory creates no provider without the cell-level structures when no slice policy core states
// O-RRMPolicyRatio: the function then offers what it offers without a provider.
TEST(e2sm_ccc_cfg_provider_factory_test, provider_without_cell_structures_needs_a_slice_policy_core_that_reports)
{
  manual_task_worker e2_worker{16};
  ASSERT_NE(create_e2sm_ccc_du_cfg_provider(make_du_e2ap_config(true), e2_worker), nullptr);
  ASSERT_EQ(create_e2sm_ccc_du_cfg_provider(make_du_e2ap_config(false), e2_worker), nullptr);
  ASSERT_NE(
      create_e2sm_ccc_du_cfg_provider(make_du_e2ap_config(false), e2_worker, std::make_shared<fake_slice_policy>()),
      nullptr);
  // The default is the switch on.
  ASSERT_TRUE(e2ap_config{}.e2sm_ccc_cell_structures);
}

namespace {

/// Agent of a Near-RT RIC that counts the RIC Service Updates that a service model asks for.
class counting_update_notifier final : public e2sm_ran_function_update_notifier
{
public:
  void     on_ran_function_definition_update(const std::string& oid) override { ++nof_updates; }
  unsigned nof_updates = 0;
};

} // namespace

// The service model of each RIC has its own receiver of the changes of the definition at the shared provider,
// so a change of the cells sends a RIC Service Update to every RIC offered E2SM-CCC, and the end of one service model
// leaves the others receiving.
TEST_F(e2sm_ccc_cfg_provider_test, a_change_of_the_cells_reaches_every_service_model_over_the_provider)
{
  e2sm_ccc_asn1_packer     packer{&provider};
  counting_update_notifier agent_0;
  counting_update_notifier agent_1;
  auto ccc_0 = std::make_unique<e2sm_ccc_impl>(ocudulog::fetch_basic_logger("TEST"), packer, &provider);
  auto ccc_1 = std::make_unique<e2sm_ccc_impl>(ocudulog::fetch_basic_logger("TEST"), packer, &provider);
  ccc_0->set_ran_function_update_notifier(&agent_0);
  ccc_1->set_ran_function_update_notifier(&agent_1);

  notify(make_du_param_report());
  ASSERT_EQ(agent_0.nof_updates, 1U);
  ASSERT_EQ(agent_1.nof_updates, 1U);
  // The same cells change nothing in the definition.
  notify(make_du_param_report());
  ASSERT_EQ(agent_0.nof_updates, 1U);
  ASSERT_EQ(agent_1.nof_updates, 1U);

  ccc_0.reset();
  odu::du_param_report report = make_du_param_report();
  report.cells.push_back(report.cells[0]);
  report.cells[1].nr_cgi.nci = nr_cell_identity::create(gnb_id_t{411, 22}, 2).value();
  notify(report);
  ASSERT_EQ(agent_0.nof_updates, 1U);
  ASSERT_EQ(agent_1.nof_updates, 2U);

  // A service model without an agent has no receiver.
  ccc_1->set_ran_function_update_notifier(nullptr);
  notify(make_du_param_report());
  ASSERT_EQ(agent_1.nof_updates, 2U);
}

namespace {

/// A node of two RICs: the provider holds the cell-level structures for the first RIC, and the second RIC is offered
/// O-RRMPolicyRatio alone through a view (e2.rics[].e2sm_ccc_cell_structures).
class e2sm_ccc_rrm_policy_ratio_view_test : public ::testing::Test
{
protected:
  e2sm_ccc_rrm_policy_ratio_view_test()
  {
    provider.on_new_param_report(make_du_param_report());
    e2_worker.run_pending_tasks();
  }

  manual_task_worker                     e2_worker{16};
  std::shared_ptr<fake_slice_policy>     slice_policy = std::make_shared<fake_slice_policy>();
  e2sm_ccc_du_cfg_provider_impl          provider{make_du_e2ap_config(true), e2_worker, slice_policy};
  std::unique_ptr<e2sm_ccc_cfg_provider> view = create_e2sm_ccc_rrm_policy_ratio_view(provider);
};

} // namespace

TEST_F(e2sm_ccc_rrm_policy_ratio_view_test, view_holds_o_rrmpolicyratio_of_the_provider_alone)
{
  ASSERT_EQ(view->get_supported_cfg_structure_names(e2sm_ccc_cfg_level::cell),
            (std::vector<std::string>{"O-RRMPolicyRatio"}));
  ASSERT_TRUE(view->get_supported_cfg_structure_names(e2sm_ccc_cfg_level::node).empty());
  ASSERT_TRUE(view->get_supported_attribute_names("O-NRCellDU").empty());
  ASSERT_TRUE(view->get_supported_attribute_names("O-BWP").empty());
  ASSERT_EQ(view->get_supported_attribute_names("O-RRMPolicyRatio"),
            provider.get_supported_attribute_names("O-RRMPolicyRatio"));
  ASSERT_EQ(view->get_cells().size(), 1);

  const cell_global_id_c                    cell = make_cell_global_id(test_nr_cgi().nci.value());
  std::vector<e2sm_ccc_ran_cfg_structure_c> values;
  ASSERT_FALSE(view->get_cell_cfg_structures(cell, "O-NRCellDU", values));
  ASSERT_FALSE(view->get_cell_cfg_structures(cell, "O-BWP", values));
  ASSERT_FALSE(view->get_node_cfg_structures("O-GNBDUFunction", values));
  ASSERT_TRUE(view->get_cell_cfg_structures(cell, "O-RRMPolicyRatio", values));
  ASSERT_EQ(values.size(), 1);
  ASSERT_EQ(values[0].o_rrm_policy_ratio().rrm_policy_max_ratio, 60);
  // The provider still holds the cell-level structures for the other RIC.
  ASSERT_TRUE(provider.get_cell_cfg_structures(cell, "O-NRCellDU", values));
  // The view reports no change of the structures that the provider builds from the parameters of the DU.
  ASSERT_EQ(view->add_change_listener([](const std::vector<e2sm_ccc_cfg_change>&) {}), 0U);
}

TEST_F(e2sm_ccc_rrm_policy_ratio_view_test, definition_and_admission_of_the_view_offer_o_rrmpolicyratio_alone)
{
  e2sm_ccc_asn1_packer            packer{view.get()};
  const ran_function_definition_s definition = pack_and_read_ran_function_definition(packer);
  ASSERT_EQ(definition.list_of_cells_for_ran_function_definition.size(), 1);
  const cell_for_ran_function_definition_s& cell = definition.list_of_cells_for_ran_function_definition[0];
  ASSERT_EQ(cell.list_of_supported_cell_level_ran_cfg_structures.size(), 1);
  ASSERT_EQ(cell.list_of_supported_cell_level_ran_cfg_structures[0].ran_cfg_structure_name.to_string(),
            "O-RRMPolicyRatio");
  for (const ran_cfg_structure_s& structure : definition.list_of_supported_node_level_cfg_structures) {
    ASSERT_NE(structure.ran_cfg_structure_name.to_string(), "O-GNBDUFunction");
  }

  // The definition of the provider lists the three cell-level structures, for the other RIC.
  e2sm_ccc_asn1_packer full_packer{&provider};
  ASSERT_EQ(pack_and_read_ran_function_definition(full_packer)
                .list_of_cells_for_ran_function_definition[0]
                .list_of_supported_cell_level_ran_cfg_structures.size(),
            3);

  e2sm_ccc_impl  e2sm_ccc{ocudulog::fetch_basic_logger("TEST"), packer, view.get()};
  const uint64_t nci = test_nr_cgi().nci.value();
  for (const char* name : {"O-NRCellDU", "O-BWP"}) {
    ASSERT_FALSE(
        e2sm_ccc.action_supported(make_report_action(make_cell_level_definition(nci, name)), periodic_trigger()))
        << name;
  }
  ASSERT_TRUE(e2sm_ccc.action_supported(make_report_action(make_cell_level_definition(nci, "O-RRMPolicyRatio")),
                                        periodic_trigger()));
}

// A change of the cells reaches the agent of a RIC offered O-RRMPolicyRatio alone through its view, beside the
// agent of a RIC offered the cell-level structures, and a service model that owns its view removes its receiver.
TEST_F(e2sm_ccc_rrm_policy_ratio_view_test, a_change_of_the_cells_reaches_the_ric_offered_o_rrmpolicyratio_alone)
{
  e2sm_ccc_asn1_packer     packer_0{&provider};
  e2sm_ccc_asn1_packer     packer_1{view.get()};
  counting_update_notifier agent_0;
  counting_update_notifier agent_1;
  auto ccc_0 = std::make_unique<e2sm_ccc_impl>(ocudulog::fetch_basic_logger("TEST"), packer_0, &provider);
  auto ccc_1 = std::make_unique<e2sm_ccc_impl>(ocudulog::fetch_basic_logger("TEST"), packer_1, view.get());
  ccc_0->set_ran_function_update_notifier(&agent_0);
  ccc_1->set_ran_function_update_notifier(&agent_1);

  odu::du_param_report report = make_du_param_report();
  report.cells.push_back(report.cells[0]);
  report.cells[1].nr_cgi.nci = nr_cell_identity::create(gnb_id_t{411, 22}, 2).value();
  provider.on_new_param_report(report);
  e2_worker.run_pending_tasks();
  ASSERT_EQ(agent_0.nof_updates, 1U);
  ASSERT_EQ(agent_1.nof_updates, 1U);

  ccc_0.reset();
  provider.on_new_param_report(make_du_param_report());
  e2_worker.run_pending_tasks();
  ASSERT_EQ(agent_0.nof_updates, 1U);
  ASSERT_EQ(agent_1.nof_updates, 2U);

  // A service model that owns its view removes its receiver from the provider when it ends.
  ccc_1.reset();
  auto owner = std::make_unique<e2sm_ccc_impl>(
      ocudulog::fetch_basic_logger("TEST"), packer_1, nullptr, create_e2sm_ccc_rrm_policy_ratio_view(provider));
  owner->set_ran_function_update_notifier(&agent_1);
  provider.on_new_param_report(report);
  e2_worker.run_pending_tasks();
  ASSERT_EQ(agent_1.nof_updates, 3U);
  owner.reset();
  provider.on_new_param_report(make_du_param_report());
  e2_worker.run_pending_tasks();
  ASSERT_EQ(agent_1.nof_updates, 3U);
}
