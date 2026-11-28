// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief E2SM-CCC REPORT of the changes of the structures of the configuration provider: O-GNBDUFunction (node level,
/// REPORT style 1), O-NRCellDU and O-BWP (cell level, REPORT style 2), upon change and periodically, the RIC Service
/// Update of a change of the cells, the shutdown of the provider and the ratios of O-RRMPolicyRatio that it states.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_report_service.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/e2/e2ap_configuration_helpers.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <gtest/gtest.h>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

namespace {

plmn_identity test_plmn()
{
  return plmn_identity{mobile_country_code::from_string("001").value(), mobile_network_code::from_string("01").value()};
}

nr_cell_global_id_t test_nr_cgi(unsigned cell = 1)
{
  return {test_plmn(), nr_cell_identity::create(gnb_id_t{411, 22}, cell).value()};
}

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

e2ap_config make_du_e2ap_config()
{
  e2ap_config cfg = config_helpers::make_default_e2ap_config();
  cfg.gnb_id      = {411, 22};
  return cfg;
}

/// Parameters of a DU of one active cell of 51 PRBs and one RRM policy member.
odu::du_param_report make_du_param_report()
{
  odu::du_param_report report;
  report.gnb_du_id                = gnb_du_id_t{17};
  report.gnb_du_name              = "du-17";
  odu::du_cell_param_report& cell = report.cells.emplace_back();
  cell.nr_cgi                     = test_nr_cgi();
  cell.state                      = odu::du_cell_param_report::state_t::active;
  cell.pci                        = 1;
  cell.tac                        = 7;
  cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
  cell.dl_carrier.arfcn_f_ref     = 368500;
  cell.dl_carrier.band            = nr_band::n3;
  cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
  cell.ul_carrier.arfcn_f_ref     = 349500;
  cell.ul_carrier.band            = nr_band::n3;
  cell.ssb_arfcn                  = 368410;
  cell.init_dl_bwp.scs            = subcarrier_spacing::kHz15;
  cell.init_dl_bwp.crbs           = {0, 51};
  cell.init_ul_bwp.scs            = subcarrier_spacing::kHz15;
  cell.init_ul_bwp.crbs           = {0, 51};
  cell.nof_rrm_policy_prbs        = 51;
  // 33% of 51 PRBs is 16 RBs, which 32% gives too.
  cell.rrm_policies.push_back({rrm_policy_member{.plmn_id = test_plmn(), .s_nssai = s_nssai_t{slice_service_type{1}}},
                               rrm_policy_ratio_rb_limits{0, 0, 16}});
  return report;
}

byte_buffer to_bytes(const nlohmann::ordered_json& json)
{
  const std::string text = json.dump();
  return byte_buffer{byte_buffer::fallback_allocation_tag{},
                     span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size())};
}

nlohmann::ordered_json parse(const byte_buffer& bytes)
{
  return nlohmann::ordered_json::parse(std::string(bytes.begin(), bytes.end()));
}

/// Event trigger of a cell-level configuration change of a structure and attributes.
byte_buffer cell_change_trigger(const std::string& structure, const std::vector<std::string>& attributes = {})
{
  nlohmann::ordered_json entry = {{"ranConfigurationStructureName", structure}};
  if (not attributes.empty()) {
    entry["listOfAttributes"] = attributes;
  }
  return to_bytes({{"eventTriggerDefinitionFormat",
                    {{"listOfCellLevelConfigurationStructuresForEventTrigger",
                      {{{"listOfRANConfigurationStructuresForEventTrigger", {entry}}}}}}}});
}

/// Action definition of REPORT style 2 of a structure and attributes.
byte_buffer cell_action(const std::string&              structure,
                        const std::string&              report_type,
                        const std::vector<std::string>& attributes = {})
{
  nlohmann::ordered_json entry = {{"ranConfigurationStructureName", structure}, {"reportType", report_type}};
  if (not attributes.empty()) {
    nlohmann::ordered_json list = nlohmann::ordered_json::array();
    for (const auto& name : attributes) {
      list.push_back({{"attributeName", name}});
    }
    entry["listOfAttributes"] = list;
  }
  return to_bytes({{"ricStyleType", 2},
                   {"actionDefinitionFormat",
                    {{"listOfCellConfigurationsToBeReportedForADF",
                      {{{"listOfCellLevelRANConfigurationStructuresForADF", {entry}}}}}}}});
}

/// Event trigger of a node-level configuration change of O-GNBDUFunction.
byte_buffer node_change_trigger()
{
  return to_bytes({{"eventTriggerDefinitionFormat",
                    {{"listOfNodeLevelConfigurationStructuresForEventTrigger",
                      {{{"ranConfigurationStructureName", "O-GNBDUFunction"}}}}}}});
}

/// Action definition of REPORT style 1 of O-GNBDUFunction.
byte_buffer node_action(const std::vector<std::string>& attributes = {})
{
  nlohmann::ordered_json entry = {{"ranConfigurationStructureName", "O-GNBDUFunction"}, {"reportType", "all"}};
  if (not attributes.empty()) {
    nlohmann::ordered_json list = nlohmann::ordered_json::array();
    for (const auto& name : attributes) {
      list.push_back({{"attributeName", name}});
    }
    entry["listOfAttributes"] = list;
  }
  return to_bytes({{"ricStyleType", 1},
                   {"actionDefinitionFormat", {{"listOfNodeLevelRANConfigurationStructuresForADF", {entry}}}}});
}

asn1::e2ap::ric_action_to_be_setup_item_s make_action(const byte_buffer& definition)
{
  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id         = 1;
  action.ric_action_type       = asn1::e2ap::ric_action_type_e::report;
  action.ric_action_definition = definition.deep_copy().value();
  return action;
}

/// Sender that keeps the indications of an action.
class recording_sender : public e2sm_indication_sender
{
public:
  explicit recording_sender(std::vector<std::pair<nlohmann::ordered_json, nlohmann::ordered_json>>& sent_) : sent(sent_)
  {
  }
  void send_report(const byte_buffer& hdr, const byte_buffer& msg) override
  {
    sent.emplace_back(parse(hdr), parse(msg));
  }

private:
  std::vector<std::pair<nlohmann::ordered_json, nlohmann::ordered_json>>& sent;
};

/// Receiver of the RAN Function Definition updates.
class recording_update_notifier : public e2sm_ran_function_update_notifier
{
public:
  void                     on_ran_function_definition_update(const std::string& oid) override { oids.push_back(oid); }
  std::vector<std::string> oids;
};

class e2sm_ccc_change_report_test : public ::testing::Test
{
protected:
  e2sm_ccc_change_report_test()
  {
    e2sm_ccc.set_report_source(e2sm_ccc_report_source{nullptr, &e2_worker, {}, std::chrono::milliseconds{10}});
  }

  void notify(const odu::du_param_report& report)
  {
    provider->on_new_param_report(report);
    e2_worker.run_pending_tasks();
  }

  /// Starts the reports of an action upon change, and returns its service.
  std::unique_ptr<e2sm_report_service> subscribe(const byte_buffer& trigger, const byte_buffer& action)
  {
    EXPECT_TRUE(e2sm_ccc.action_supported(make_action(action), trigger));
    std::unique_ptr<e2sm_report_service> service = e2sm_ccc.get_e2sm_report_service(action, trigger);
    EXPECT_NE(service, nullptr);
    if (service != nullptr) {
      EXPECT_TRUE(service->start_event_driven_reports(std::make_unique<recording_sender>(sent)));
    }
    return service;
  }

  manual_task_worker                             e2_worker{64};
  std::unique_ptr<e2sm_ccc_du_cfg_provider_impl> provider =
      std::make_unique<e2sm_ccc_du_cfg_provider_impl>(make_du_e2ap_config(), e2_worker);
  e2sm_ccc_asn1_packer packer{provider.get()};
  e2sm_ccc_impl        e2sm_ccc{ocudulog::fetch_basic_logger("TEST"), packer, provider.get()};
  std::vector<std::pair<nlohmann::ordered_json, nlohmann::ordered_json>> sent;
};

} // namespace

TEST_F(e2sm_ccc_change_report_test, a_lock_of_a_cell_is_reported_upon_change_with_the_old_values)
{
  notify(make_du_param_report());
  auto service = subscribe(cell_change_trigger("O-NRCellDU", {"administrativeState"}),
                           cell_action("O-NRCellDU", "change", {"administrativeState", "operationalState"}));

  // The DU manager locks the cell: it is inactive and its administrative state is the one that the RIC asked for.
  odu::du_param_report report = make_du_param_report();
  report.cells[0].state       = odu::du_cell_param_report::state_t::inactive;
  report.cells[0].admin_state = odu::du_cell_admin_state::locked;
  notify(report);

  ASSERT_EQ(sent.size(), 1);
  const auto& [hdr, msg] = sent[0];
  EXPECT_EQ(hdr["indicationHeaderFormat"]["indicationReason"], "uponChange");
  const auto& cell = msg["indicationMessageFormat"]["listOfCellsReported"][0];
  EXPECT_EQ(cell["cellGlobalId"]["nRCellIdentity"], fmt::format("{:09X}", test_nr_cgi().nci.value()));
  const auto& reported = cell["listOfConfigurationStructuresReported"][0];
  EXPECT_EQ(reported["changeType"], "modification");
  EXPECT_EQ(reported["ranConfigurationStructureName"], "O-NRCellDU");
  // Only the attributes that the action names and that changed.
  const auto& values = reported["valuesOfAttributes"]["ranConfigurationStructure"];
  EXPECT_EQ(values.size(), 2) << values.dump();
  EXPECT_EQ(values["administrativeState"], "LOCKED");
  EXPECT_EQ(values["operationalState"], "DISABLED");
  EXPECT_EQ(reported["oldValuesOfAttributes"]["ranConfigurationStructure"]["administrativeState"], "UNLOCKED");

  // A change of another attribute than the trigger names is not reported.
  report.cells[0].tac = 8;
  notify(report);
  EXPECT_EQ(sent.size(), 1);
}

TEST_F(e2sm_ccc_change_report_test, the_report_type_all_states_every_attribute_of_a_changed_instance)
{
  notify(make_du_param_report());
  auto                 service = subscribe(cell_change_trigger("O-NRCellDU"), cell_action("O-NRCellDU", "all"));
  odu::du_param_report report  = make_du_param_report();
  report.cells[0].state        = odu::du_cell_param_report::state_t::deactivating;
  notify(report);
  ASSERT_EQ(sent.size(), 1);
  const auto& values =
      sent[0].second["indicationMessageFormat"]["listOfCellsReported"][0]["listOfConfigurationStructuresReported"][0]
                    ["valuesOfAttributes"]["ranConfigurationStructure"];
  EXPECT_EQ(values["administrativeState"], "SHUTTINGDOWN") << values.dump();
  EXPECT_TRUE(values.contains("nRPCI") or values.contains("nrPci")) << values.dump();
  EXPECT_TRUE(values.contains("bwpList")) << values.dump();
}

TEST_F(e2sm_ccc_change_report_test, a_new_cell_is_an_addition_and_a_removed_one_a_deletion)
{
  notify(make_du_param_report());
  // The BWPs of a cell do not change while it runs: they are reported when the cell that holds them changes.
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(cell_action("O-BWP", "all")), cell_change_trigger("O-BWP")));
  auto service = subscribe(cell_change_trigger("O-NRCellDU"), cell_action("O-BWP", "all"));

  odu::du_param_report two = make_du_param_report();
  two.cells.push_back(two.cells[0]);
  two.cells[1].nr_cgi = test_nr_cgi(2);
  notify(two);
  ASSERT_EQ(sent.size(), 1);
  const auto& added = sent[0].second["indicationMessageFormat"]["listOfCellsReported"];
  ASSERT_EQ(added.size(), 1);
  ASSERT_EQ(added[0]["listOfConfigurationStructuresReported"].size(), 2);
  EXPECT_EQ(added[0]["listOfConfigurationStructuresReported"][0]["changeType"], "addition");
  EXPECT_FALSE(added[0]["listOfConfigurationStructuresReported"][0].contains("oldValuesOfAttributes"));

  notify(make_du_param_report());
  ASSERT_EQ(sent.size(), 2);
  EXPECT_EQ(sent[1].second["indicationMessageFormat"]["listOfCellsReported"][0]["listOfConfigurationStructuresReported"]
                          [0]["changeType"],
            "deletion");
}

TEST_F(e2sm_ccc_change_report_test, the_node_level_structure_is_reported_upon_change_in_format_1)
{
  auto service = subscribe(node_change_trigger(), node_action({"gNBDUId", "gNBDUName"}));
  notify(make_du_param_report());
  ASSERT_EQ(sent.size(), 1);
  const auto& list = sent[0].second["indicationMessageFormat"]["listOfConfigurationStructuresReported"];
  ASSERT_EQ(list.size(), 1);
  EXPECT_EQ(list[0]["changeType"], "addition");
  EXPECT_EQ(list[0]["ranConfigurationStructureName"], "O-GNBDUFunction");
  const auto& values = list[0]["valuesOfAttributes"]["ranConfigurationStructure"];
  EXPECT_EQ(values.size(), 2) << values.dump();
  EXPECT_EQ(values["gnbDuId"], 17);
  EXPECT_EQ(values["gnbDuName"], "du-17");

  // The same parameters change nothing.
  notify(make_du_param_report());
  EXPECT_EQ(sent.size(), 1);
}

TEST_F(e2sm_ccc_change_report_test, a_trigger_and_an_action_of_another_level_are_refused)
{
  notify(make_du_param_report());
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(cell_action("O-NRCellDU", "all")), node_change_trigger()));
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(node_action()), cell_change_trigger("O-NRCellDU")));
  // A structure that the DU does not hold, an attribute that it does not fill.
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(cell_action("O-NRCellDU", "all")),
                                         cell_change_trigger("O-CESManagementFunction")));
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(cell_action("O-NRCellDU", "all")),
                                         cell_change_trigger("O-NRCellDU", {"arfcnSUL"})));
  // An attribute that does not change while the DU runs.
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(cell_action("O-NRCellDU", "all")),
                                         cell_change_trigger("O-NRCellDU", {"nRPCI"})));
  // O-RRMPolicyRatio upon change needs the slice policy core, which this DU has not.
  EXPECT_FALSE(e2sm_ccc.action_supported(make_action(cell_action("O-RRMPolicyRatio", "all")),
                                         cell_change_trigger("O-RRMPolicyRatio")));
}

TEST_F(e2sm_ccc_change_report_test, the_node_level_structure_is_reported_periodically_in_format_1)
{
  notify(make_du_param_report());
  const byte_buffer periodic = to_bytes({{"eventTriggerDefinitionFormat", {{"period", 1000}}}});
  ASSERT_TRUE(e2sm_ccc.action_supported(make_action(node_action()), periodic));
  auto service = e2sm_ccc.get_e2sm_report_service(node_action(), periodic);
  ASSERT_NE(service, nullptr);
  ASSERT_TRUE(service->collect_measurements());
  ASSERT_TRUE(service->is_ind_msg_ready());
  const nlohmann::ordered_json hdr = parse(service->get_indication_header());
  const nlohmann::ordered_json msg = parse(service->get_indication_message());
  EXPECT_EQ(hdr["indicationHeaderFormat"]["indicationReason"], "periodic");
  const auto& list = msg["indicationMessageFormat"]["listOfConfigurationStructuresReported"];
  ASSERT_EQ(list.size(), 1);
  EXPECT_EQ(list[0]["changeType"], "none");
  const auto& values = list[0]["valuesOfAttributes"]["ranConfigurationStructure"];
  EXPECT_EQ(values["gnbId"], 411);
  EXPECT_EQ(values["gnbIdLength"], 22);
}

TEST_F(e2sm_ccc_change_report_test, the_definition_announces_report_style_1_and_the_upon_change_triggers)
{
  notify(make_du_param_report());
  const asn1::unbounded_octstring<true> packed = packer.pack_ran_function_description();
  const nlohmann::ordered_json          json = nlohmann::ordered_json::parse(std::string(packed.begin(), packed.end()));
  const auto&                           node = json["listOfSupportedNodeLevelConfigurationStructures"];
  ASSERT_EQ(node.size(), 1);
  EXPECT_EQ(node[0]["ranConfigurationStructureName"], "O-GNBDUFunction");
  for (const auto& attribute : node[0]["listOfSupportedAttributes"]) {
    const auto& services = attribute["supportedServices"];
    const auto& styles   = services["eventTrigger"]["listOfSupportedEventTriggerStyles"];
    ASSERT_EQ(styles.size(), 2);
    EXPECT_EQ(styles[0]["eventTriggerStyleType"], 1);
    EXPECT_EQ(styles[0]["eventTriggerFormatType"], 1);
    EXPECT_EQ(styles[1]["eventTriggerStyleType"], 2);
    EXPECT_EQ(styles[1]["eventTriggerFormatType"], 3);
    const auto& report = services["reportService"]["listOfSupportedReportStyles"][0];
    EXPECT_EQ(report["reportServiceStyleType"], 1);
    EXPECT_EQ(report["reportServiceActionDefinitionFormatType"], 1);
    EXPECT_EQ(report["reportServiceIndicationMessageFormatType"], 1);
    EXPECT_FALSE(services.contains("controlService"));
  }
}

TEST_F(e2sm_ccc_change_report_test, a_change_of_the_cells_after_the_setup_asks_for_a_ric_service_update)
{
  recording_update_notifier notifier;
  e2sm_ccc.set_ran_function_update_notifier(&notifier);

  notify(make_du_param_report());
  ASSERT_EQ(notifier.oids.size(), 1);
  EXPECT_EQ(notifier.oids[0], e2sm_ccc_asn1_packer::oid);
  const uint16_t first = (packer.pack_ran_function_description(), packer.get_ran_function_revision());

  // A change of state of a cell does not change the definition.
  odu::du_param_report report = make_du_param_report();
  report.cells[0].state       = odu::du_cell_param_report::state_t::inactive;
  notify(report);
  EXPECT_EQ(notifier.oids.size(), 1);

  // A new cell does, and the definition has a new revision.
  report.cells.push_back(report.cells[0]);
  report.cells[1].nr_cgi = test_nr_cgi(2);
  notify(report);
  ASSERT_EQ(notifier.oids.size(), 2);
  packer.pack_ran_function_description();
  EXPECT_EQ(packer.get_ran_function_revision(), first + 1);
}

// The RIC knows a new cell from the RAN function definition that the RIC Service Update carries before it receives the
// REPORT of the change that added the cell.
TEST_F(e2sm_ccc_change_report_test, a_new_cell_asks_for_the_ric_service_update_before_its_report_is_sent)
{
  /// Notes how many REPORTs were sent when the update was asked for.
  class ordering_notifier : public e2sm_ran_function_update_notifier
  {
  public:
    explicit ordering_notifier(const std::vector<std::pair<nlohmann::ordered_json, nlohmann::ordered_json>>& sent_) :
      sent(sent_)
    {
    }
    void on_ran_function_definition_update(const std::string& /*oid*/) override
    {
      reports_before.push_back(sent.size());
    }

    const std::vector<std::pair<nlohmann::ordered_json, nlohmann::ordered_json>>& sent;
    std::vector<size_t>                                                           reports_before;
  };
  ordering_notifier notifier(sent);
  e2sm_ccc.set_ran_function_update_notifier(&notifier);
  notify(make_du_param_report());
  ASSERT_EQ(notifier.reports_before.size(), 1U);
  auto service = subscribe(cell_change_trigger("O-NRCellDU"), cell_action("O-NRCellDU", "all"));

  odu::du_param_report two = make_du_param_report();
  two.cells.push_back(two.cells[0]);
  two.cells[1].nr_cgi = test_nr_cgi(2);
  notify(two);
  ASSERT_EQ(sent.size(), 1U);
  ASSERT_EQ(notifier.reports_before.size(), 2U);
  EXPECT_EQ(notifier.reports_before[1], 0U) << "the REPORT of the new cell went before the RIC Service Update";
  e2sm_ccc.set_ran_function_update_notifier(nullptr);
}

TEST_F(e2sm_ccc_change_report_test, the_provider_is_destroyed_without_waiting_for_a_notification_that_never_runs)
{
  // At shutdown the E2 executor may no longer run: the queued notification finds no provider when it runs late.
  manual_task_worker stopped_e2_worker{16};
  auto               other = std::make_unique<e2sm_ccc_du_cfg_provider_impl>(make_du_e2ap_config(), stopped_e2_worker);
  other->on_new_param_report(make_du_param_report());
  ASSERT_TRUE(stopped_e2_worker.has_pending_tasks());
  other.reset();
  // The notification runs after the provider is gone and does nothing.
  stopped_e2_worker.run_pending_tasks();
  EXPECT_FALSE(stopped_e2_worker.has_pending_tasks());
}

TEST_F(e2sm_ccc_change_report_test, a_configured_limit_reads_as_a_ratio_that_writes_back_the_same_rbs)
{
  // Without a slice policy core the provider states the ratio of the RBs that the DU notified. 16 RBs of 51 PRBs are
  // given by 32% and 33%: the smallest is stated, which gives back 16 RBs.
  notify(make_du_param_report());
  std::vector<e2sm_ccc_ran_cfg_structure_c> values;
  ASSERT_TRUE(
      provider->get_cell_cfg_structures(make_cell_global_id(test_nr_cgi().nci.value()), "O-RRMPolicyRatio", values));
  const int64_t ratio = values.at(0).o_rrm_policy_ratio().rrm_policy_max_ratio;
  EXPECT_EQ(ratio, 32);
  EXPECT_EQ(static_cast<unsigned>((1.0 * ratio / 100) * 51), 16U);

  // Every limit that a ratio gives writes back unchanged. The DU converts a ratio as (1.0 * ratio / 100) * nof_prbs
  // truncated, so with 100 PRBs no ratio gives 29 or 58 RBs (29% gives 28.999 RBs): those read as the nearest ratio.
  for (unsigned nof_prbs : {24U, 51U, 52U, 100U, 106U, 273U}) {
    auto du_rbs = [nof_prbs](unsigned percent) { return static_cast<unsigned>((1.0 * percent / 100) * nof_prbs); };
    for (unsigned percent = 0; percent <= 100; ++percent) {
      const unsigned rbs = du_rbs(percent);
      EXPECT_EQ(du_rbs(e2sm_ccc_ratio_of(rbs, nof_prbs)), rbs) << rbs << " RBs of " << nof_prbs;
    }
  }
  EXPECT_EQ(static_cast<unsigned>((1.0 * e2sm_ccc_ratio_of(29, 100) / 100) * 100), 28U);
  // With more PRBs, a limit that no ratio gives reads as the ratio of the nearest number of RBs: 4 RBs of 273 PRBs read
  // as 2%, which gives 5 RBs.
  EXPECT_EQ(e2sm_ccc_ratio_of(4, 273), 2U);
}
