// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Every E2SM-CCC message that the DU sends, validated against the O-RAN OpenAPI schema of E2SM-CCC
/// (schemas/e2/e2sm-ccc/o-ran-wg3-e2sm-ccc.json, r005-v08.00): the RAN Function Definition in each mode, the indication
/// headers and messages of REPORT styles 1 and 2 upon change and periodically, and the control outcomes.
///
/// The validator takes the keywords that the schema uses ($ref, type, properties, required, items, enum, minimum,
/// maximum, minLength, maxLength, minItems, maxItems, pattern, oneOf) and is stricter than the schema in one way: an
/// object may hold no property that its schema does not name, so a key that the node misspells fails. The oneOf of the
/// RAN Configuration Structures names no discriminator, and an object that only names attributes common to two
/// structures satisfies both: the validator takes a oneOf as satisfied by at least one alternative, as the E2
/// compliance suite of the SDK does.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_report_service.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/e2/e2ap_configuration_helpers.h"
#include "ocudu/support/async/async_test_utils.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <fstream>
#include <gtest/gtest.h>
#include <regex>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

namespace {

/// Validator of JSON values against the components of an OpenAPI 3.0 document.
class openapi_validator
{
public:
  explicit openapi_validator(const std::string& path)
  {
    std::ifstream file(path);
    document = nlohmann::json::parse(file, nullptr, false);
  }

  bool loaded() const { return not document.is_discarded() and document.contains("components"); }

  /// Returns the errors of a value against a component of the schema, empty when it is valid.
  std::vector<std::string> validate(const nlohmann::ordered_json& value, const std::string& component) const
  {
    std::vector<std::string> errors;
    check(value, document["components"]["schemas"][component], component, errors);
    return errors;
  }

private:
  const nlohmann::json& resolve(const nlohmann::json& schema) const
  {
    if (schema.contains("$ref")) {
      const std::string ref    = schema["$ref"];
      const std::string prefix = "#/components/schemas/";
      return resolve(document["components"]["schemas"][ref.substr(prefix.size())]);
    }
    return schema;
  }

  void check(const nlohmann::ordered_json& value,
             const nlohmann::json&         raw_schema,
             const std::string&            path,
             std::vector<std::string>&     errors) const
  {
    const nlohmann::json& schema = resolve(raw_schema);
    if (schema.contains("oneOf")) {
      bool any = false;
      for (const auto& alternative : schema["oneOf"]) {
        std::vector<std::string> sub;
        check(value, alternative, path, sub);
        any = any or sub.empty();
      }
      if (not any) {
        errors.push_back(path + ": no alternative of the oneOf takes " + value.dump().substr(0, 200));
      }
    }
    if (schema.contains("enum")) {
      bool found = false;
      for (const auto& item : schema["enum"]) {
        found = found or
                (item.is_string() and value.is_string() and item.get<std::string>() == value.get<std::string>()) or
                (item.is_number() and value.is_number() and item.get<double>() == value.get<double>());
      }
      if (not found) {
        errors.push_back(path + ": " + value.dump() + " is not one of " + schema["enum"].dump());
      }
    }
    if (not schema.contains("type")) {
      return;
    }
    const std::string type = schema["type"];
    if (type == "object") {
      if (not value.is_object()) {
        errors.push_back(path + ": not an object");
        return;
      }
      const nlohmann::json properties = schema.value("properties", nlohmann::json::object());
      for (const auto& name : schema.value("required", nlohmann::json::array())) {
        if (not value.contains(name.get<std::string>())) {
          errors.push_back(path + ": misses the required property " + name.get<std::string>());
        }
      }
      for (auto it = value.begin(); it != value.end(); ++it) {
        if (not properties.contains(it.key())) {
          // A oneOf object names its properties in its alternatives.
          if (not schema.contains("oneOf")) {
            errors.push_back(path + ": holds the property " + it.key() + " that the schema does not name");
          }
          continue;
        }
        check(it.value(), properties[it.key()], path + "." + it.key(), errors);
      }
    } else if (type == "array") {
      if (not value.is_array()) {
        errors.push_back(path + ": not an array");
        return;
      }
      if (schema.contains("minItems") and value.size() < schema["minItems"].get<size_t>()) {
        errors.push_back(path + ": fewer items than " + schema["minItems"].dump());
      }
      if (schema.contains("maxItems") and value.size() > schema["maxItems"].get<size_t>()) {
        errors.push_back(path + ": more items than " + schema["maxItems"].dump());
      }
      for (size_t i = 0; i != value.size(); ++i) {
        check(value[i], schema["items"], path + "[" + std::to_string(i) + "]", errors);
      }
    } else if (type == "string") {
      if (not value.is_string()) {
        errors.push_back(path + ": not a string");
        return;
      }
      const std::string text = value;
      if (schema.contains("minLength") and text.size() < schema["minLength"].get<size_t>()) {
        errors.push_back(path + ": shorter than " + schema["minLength"].dump());
      }
      if (schema.contains("maxLength") and text.size() > schema["maxLength"].get<size_t>()) {
        errors.push_back(path + ": longer than " + schema["maxLength"].dump());
      }
      // A pattern of JSON Schema is not anchored.
      if (schema.contains("pattern") and
          not std::regex_search(text, std::regex(schema["pattern"].get<std::string>()))) {
        errors.push_back(path + ": " + text + " does not match " + schema["pattern"].dump());
      }
    } else if (type == "integer" or type == "number") {
      if (not(type == "integer" ? value.is_number_integer() : value.is_number())) {
        errors.push_back(path + ": not of type " + type);
        return;
      }
      if (schema.contains("minimum") and value.get<double>() < schema["minimum"].get<double>()) {
        errors.push_back(path + ": below the minimum " + schema["minimum"].dump());
      }
      if (schema.contains("maximum") and value.get<double>() > schema["maximum"].get<double>()) {
        errors.push_back(path + ": above the maximum " + schema["maximum"].dump());
      }
    } else if (type == "boolean" and not value.is_boolean()) {
      errors.push_back(path + ": not a boolean");
    }
  }

  nlohmann::json document;
};

const openapi_validator& validator()
{
  static const openapi_validator instance(E2SM_CCC_SCHEMA_PATH);
  return instance;
}

#define EXPECT_VALID(value, component)                                                                                 \
  do {                                                                                                                 \
    const std::vector<std::string> errors_ = validator().validate(value, component);                                   \
    EXPECT_TRUE(errors_.empty()) << component << ": " << (errors_.empty() ? std::string{} : errors_.front()) << " ("   \
                                 << errors_.size() << " errors)\n"                                                     \
                                 << (value).dump().substr(0, 2000);                                                    \
  } while (false)

plmn_identity test_plmn()
{
  return plmn_identity{mobile_country_code::from_string("001").value(), mobile_network_code::from_string("01").value()};
}

nr_cell_global_id_t test_nr_cgi(unsigned cell = 1)
{
  return {test_plmn(), nr_cell_identity::create(gnb_id_t{411, 22}, cell).value()};
}

odu::du_param_report
make_du_param_report(odu::du_cell_param_report::state_t state = odu::du_cell_param_report::state_t::active)
{
  odu::du_param_report report;
  report.gnb_du_id                = gnb_du_id_t{17};
  report.gnb_du_name              = "du-17";
  odu::du_cell_param_report& cell = report.cells.emplace_back();
  cell.nr_cgi                     = test_nr_cgi();
  cell.state                      = state;
  cell.pci                        = 1;
  cell.tac                        = 7;
  cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz20;
  cell.dl_carrier.arfcn_f_ref     = 368500;
  cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz20;
  cell.ul_carrier.arfcn_f_ref     = 349500;
  cell.ssb_arfcn                  = 368410;
  cell.init_dl_bwp.crbs           = {0, 106};
  cell.init_ul_bwp.crbs           = {0, 106};
  cell.nof_rrm_policy_prbs        = 106;
  cell.rrm_policies.push_back(
      {rrm_policy_member{.plmn_id = test_plmn(),
                         .s_nssai = s_nssai_t{slice_service_type{1}, slice_differentiator::create(1).value()}},
       rrm_policy_ratio_rb_limits{10, 31, 63}});
  return report;
}

nlohmann::ordered_json parse(const byte_buffer& bytes)
{
  return nlohmann::ordered_json::parse(std::string(bytes.begin(), bytes.end()));
}

nlohmann::ordered_json parse(const asn1::unbounded_octstring<true>& bytes)
{
  return nlohmann::ordered_json::parse(std::string(bytes.begin(), bytes.end()));
}

byte_buffer to_bytes(const nlohmann::ordered_json& json)
{
  const std::string text = json.dump();
  return byte_buffer{byte_buffer::fallback_allocation_tag{},
                     span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size())};
}

asn1::e2ap::ric_action_to_be_setup_item_s make_action(const byte_buffer& definition)
{
  asn1::e2ap::ric_action_to_be_setup_item_s action;
  action.ric_action_id         = 1;
  action.ric_action_type       = asn1::e2ap::ric_action_type_e::report;
  action.ric_action_definition = definition.deep_copy().value();
  return action;
}

class keeping_sender : public e2sm_indication_sender
{
public:
  explicit keeping_sender(std::vector<std::pair<byte_buffer, byte_buffer>>& sent_) : sent(sent_) {}
  void send_report(const byte_buffer& hdr, const byte_buffer& msg) override
  {
    sent.emplace_back(hdr.deep_copy().value(), msg.deep_copy().value());
  }

private:
  std::vector<std::pair<byte_buffer, byte_buffer>>& sent;
};

/// DU configurator that applies every administrative state.
class applying_du_configurator : public dummy_du_configurator
{
public:
  async_task<odu::du_cell_admin_state_response>
  handle_cell_admin_state_request(const odu::du_cell_admin_state_request& req, task_executor& exec) override
  {
    odu::du_cell_admin_state_response resp;
    resp.result = odu::du_cell_admin_state_response::result_t::applied;
    resp.state  = req.state;
    resp.active = req.state != odu::du_cell_admin_state::locked;
    return launch_no_op_task(resp);
  }
};

class e2sm_ccc_schema_validation_test : public ::testing::Test
{
protected:
  e2sm_ccc_schema_validation_test()
  {
    e2ap_cfg        = config_helpers::make_default_e2ap_config();
    e2ap_cfg.gnb_id = {411, 22};
    provider        = std::make_unique<e2sm_ccc_du_cfg_provider_impl>(e2ap_cfg, worker);
    provider->on_new_param_report(make_du_param_report());
    worker.run_pending_tasks();
  }

  manual_task_worker                             worker{64};
  e2ap_config                                    e2ap_cfg;
  std::unique_ptr<e2sm_ccc_du_cfg_provider_impl> provider;
};

} // namespace

TEST(e2sm_ccc_schema_validator_test, the_schema_is_loaded_and_tells_a_wrong_message_apart)
{
  ASSERT_TRUE(validator().loaded()) << E2SM_CCC_SCHEMA_PATH;
  // A wrong key, a wrong enumerated value and a wrong type are each an error.
  EXPECT_FALSE(validator()
                   .validate(nlohmann::ordered_json{{"indicationHeaderFormat",
                                                     {{"indicationReason", "periodic"}, {"eventTimes", "00"}}}},
                             "RIC-Indication-Header")
                   .empty());
  EXPECT_FALSE(
      validator()
          .validate(nlohmann::ordered_json{{"indicationHeaderFormat",
                                            {{"indicationReason", "sometimes"}, {"eventTime", "0000000000000000"}}}},
                    "RIC-Indication-Header")
          .empty());
  EXPECT_FALSE(validator()
                   .validate(nlohmann::ordered_json{{"indicationHeaderFormat", {{"indicationReason", 1}}}},
                             "RIC-Indication-Header")
                   .empty());
}

TEST_F(e2sm_ccc_schema_validation_test, every_ran_function_definition_matches_the_schema)
{
  // Per-cell structures with the control of administrativeState.
  e2sm_ccc_asn1_packer packer(provider.get());
  packer.add_controllable_attribute("O-NRCellDU", "administrativeState");
  EXPECT_VALID(parse(packer.pack_ran_function_description()), "RANFunctionDefinition");

  // O-RRMPolicyRatio alone (e2.e2sm_ccc_cell_structures: false), with the cells of a slice policy core.
  e2ap_config off                               = e2ap_cfg;
  off.e2sm_ccc_cell_structures                  = false;
  auto                             slice_policy = std::make_shared<dummy_slice_policy_service>();
  ran_functions::slice_policy_cell cell;
  cell.nr_cgi   = test_nr_cgi();
  cell.nof_prbs = 106;
  slice_policy->cell_list.push_back(cell);
  e2sm_ccc_du_cfg_provider_impl only_ratios(off, worker, slice_policy);
  e2sm_ccc_asn1_packer          packer_off(&only_ratios);
  packer_off.set_report_cells(slice_policy->cells());
  EXPECT_VALID(parse(packer_off.pack_ran_function_description()), "RANFunctionDefinition");

  // No provider.
  e2sm_ccc_asn1_packer packer_none;
  EXPECT_VALID(parse(packer_none.pack_ran_function_description()), "RANFunctionDefinition");
}

TEST_F(e2sm_ccc_schema_validation_test, every_report_matches_the_schema)
{
  e2sm_ccc_asn1_packer packer(provider.get());
  e2sm_ccc_impl        e2sm_ccc(ocudulog::fetch_basic_logger("TEST"), packer, provider.get());
  e2sm_ccc.set_report_source(e2sm_ccc_report_source{nullptr, &worker, {}, std::chrono::milliseconds{10}});

  const byte_buffer periodic = to_bytes({{"eventTriggerDefinitionFormat", {{"period", 1000}}}});
  const byte_buffer node_action =
      to_bytes({{"ricStyleType", 1},
                {"actionDefinitionFormat",
                 {{"listOfNodeLevelRANConfigurationStructuresForADF",
                   {{{"ranConfigurationStructureName", "O-GNBDUFunction"}, {"reportType", "all"}}}}}}});
  const byte_buffer cell_action =
      to_bytes({{"ricStyleType", 2},
                {"actionDefinitionFormat",
                 {{"listOfCellConfigurationsToBeReportedForADF",
                   {{{"listOfCellLevelRANConfigurationStructuresForADF",
                      {{{"ranConfigurationStructureName", "O-NRCellDU"}, {"reportType", "all"}},
                       {{"ranConfigurationStructureName", "O-BWP"}, {"reportType", "all"}},
                       {{"ranConfigurationStructureName", "O-RRMPolicyRatio"}, {"reportType", "all"}}}}}}}}}});
  const byte_buffer cell_change_action =
      to_bytes({{"ricStyleType", 2},
                {"actionDefinitionFormat",
                 {{"listOfCellConfigurationsToBeReportedForADF",
                   {{{"listOfCellLevelRANConfigurationStructuresForADF",
                      {{{"ranConfigurationStructureName", "O-NRCellDU"}, {"reportType", "change"}}}}}}}}}});
  const byte_buffer node_trigger = to_bytes({{"eventTriggerDefinitionFormat",
                                              {{"listOfNodeLevelConfigurationStructuresForEventTrigger",
                                                {{{"ranConfigurationStructureName", "O-GNBDUFunction"}}}}}}});
  const byte_buffer cell_trigger = to_bytes({{"eventTriggerDefinitionFormat",
                                              {{"listOfCellLevelConfigurationStructuresForEventTrigger",
                                                {{{"listOfRANConfigurationStructuresForEventTrigger",
                                                   {{{"ranConfigurationStructureName", "O-NRCellDU"}}}}}}}}}});

  // Periodic, REPORT styles 1 and 2: indication message formats 1 and 2.
  for (const byte_buffer* action : {&node_action, &cell_action}) {
    ASSERT_TRUE(e2sm_ccc.action_supported(make_action(*action), periodic));
    auto service = e2sm_ccc.get_e2sm_report_service(*action, periodic);
    ASSERT_NE(service, nullptr);
    ASSERT_TRUE(service->collect_measurements());
    ASSERT_TRUE(service->is_ind_msg_ready());
    EXPECT_VALID(parse(service->get_indication_header()), "RIC-Indication-Header");
    EXPECT_VALID(parse(service->get_indication_message()), "RIC-Indication-Message");
  }

  // Upon change, REPORT styles 1 and 2: additions, a modification and a deletion.
  std::vector<std::pair<byte_buffer, byte_buffer>>  sent;
  std::vector<std::unique_ptr<e2sm_report_service>> services;
  for (const auto& [trigger, action] :
       {std::make_pair(&node_trigger, &node_action), std::make_pair(&cell_trigger, &cell_change_action)}) {
    ASSERT_TRUE(e2sm_ccc.action_supported(make_action(*action), *trigger));
    services.push_back(e2sm_ccc.get_e2sm_report_service(*action, *trigger));
    ASSERT_NE(services.back(), nullptr);
    services.back()->start_event_driven_reports(std::make_unique<keeping_sender>(sent));
  }
  odu::du_param_report report = make_du_param_report(odu::du_cell_param_report::state_t::inactive);
  report.cells[0].admin_state = odu::du_cell_admin_state::locked;
  report.gnb_du_name          = "du-18";
  report.cells.push_back(make_du_param_report().cells[0]);
  report.cells[1].nr_cgi = test_nr_cgi(2);
  provider->on_new_param_report(report);
  worker.run_pending_tasks();
  report.cells.pop_back();
  provider->on_new_param_report(report);
  worker.run_pending_tasks();
  EXPECT_GE(sent.size(), 3);
  for (const auto& [hdr, msg] : sent) {
    EXPECT_VALID(parse(hdr), "RIC-Indication-Header");
    EXPECT_VALID(parse(msg), "RIC-Indication-Message");
  }

  // Upon change of O-RRMPolicyRatio, from the slice policy core.
  e2sm_ccc_report_request request;
  request.triggers.emplace_back();
  request.actions.emplace_back().report_all = true;
  ran_functions::slice_policy_change change;
  change.nr_cgi   = test_nr_cgi();
  change.nof_prbs = 106;
  change.utc_ns   = 1'700'000'000'000'000'000ULL;
  ran_functions::slice_policy_member_change member;
  member.member = make_du_param_report().cells[0].rrm_policies[0].rrc_member;
  member.before = rrm_policy_ratio_rb_limits{0, 0, 106};
  member.after  = rrm_policy_ratio_rb_limits{5, 10, 42};
  change.members.push_back(member);
  auto indication = e2sm_ccc_make_change_indication(request, change);
  ASSERT_TRUE(indication.has_value());
  EXPECT_VALID(parse(indication->first), "RIC-Indication-Header");
  EXPECT_VALID(parse(indication->second), "RIC-Indication-Message");
}

TEST_F(e2sm_ccc_schema_validation_test, every_control_outcome_matches_the_schema)
{
  applying_du_configurator         du_configurator;
  timer_manager                    timers;
  auto                             slice_policy = std::make_shared<dummy_slice_policy_service>();
  e2sm_ccc_control_service_style_2 service;
  service.add_e2sm_rc_control_action_executor(std::make_unique<e2sm_ccc_control_o_rrm_policy_ratio_executor>(
      du_configurator, worker, slice_policy, timer_factory{timers, worker}));
  service.add_e2sm_rc_control_action_executor(
      std::make_unique<e2sm_ccc_control_o_nr_cell_du_executor>(du_configurator, worker, provider.get()));
  e2sm_ccc_asn1_packer packer(provider.get());

  const nlohmann::ordered_json cell  = {{"plmnIdentity", {{"mcc", "001"}, {"mnc", "01"}}},
                                        {"nRCellIdentity", fmt::format("{:09X}", test_nr_cgi().nci.value())}};
  const nlohmann::ordered_json ratio = {
      {"resourceType", "PRB_DL"},
      {"rRMPolicyMemberList",
       {{{"plmnId", {{"mcc", "001"}, {"mnc", "01"}}}, {"snssai", {{"sst", 1}, {"sd", "000001"}}}}}},
      {"rRMPolicyMaxRatio", 40},
      {"rRMPolicyMinRatio", 10},
      {"rRMPolicyDedicatedRatio", 5}};
  auto write = [](const std::string& name, const nlohmann::ordered_json& values) {
    return nlohmann::ordered_json{{"ranConfigurationStructureName", name},
                                  {"oldValuesOfAttributes", {{"ranConfigurationStructure", values}}},
                                  {"newValuesOfAttributes", {{"ranConfigurationStructure", values}}}};
  };
  // Accepted structures of both executors, and a refused one.
  const nlohmann::ordered_json msg_json = {{"controlMessageFormat",
                                            {{"listOfCellsControlled",
                                              {{{"cellGlobalId", cell},
                                                {"listOfConfigurationStructures",
                                                 {write("O-RRMPolicyRatio", ratio),
                                                  write("O-NRCellDU", {{"administrativeState", "LOCKED"}}),
                                                  write("O-BWP", {{"startRB", 2}})}}}}}}}};
  // The request is a message of the schema too, as the RIC sends it.
  EXPECT_VALID(msg_json, "RIC-Control-Message");

  ric_ctrl_msg_s msg;
  ASSERT_TRUE(asn1::openapi::from_json(msg_json, msg));
  ric_ctrl_hdr_s hdr;
  hdr.ctrl_hdr_format.ctrl_hdr_format1().ric_style_type = 2;
  e2sm_ric_control_request req                          = {};
  req.service_model                                     = e2sm_service_model_t::CCC;
  req.request_ctrl_hdr                                  = hdr;
  req.request_ctrl_msg                                  = msg;
  ASSERT_TRUE(service.control_request_supported(req));
  async_task<e2sm_ric_control_response>         task = service.execute_control_request(req);
  lazy_task_launcher<e2sm_ric_control_response> launcher(task);
  worker.run_pending_tasks();
  ASSERT_TRUE(launcher.ready());
  const e2_ric_control_response packed = packer.pack_ric_control_response(launcher.result.value());
  ASSERT_TRUE(packed.failure->ric_ctrl_outcome_present);
  EXPECT_VALID(parse(packed.failure->ric_ctrl_outcome), "RIC-Control-Outcome");
}
