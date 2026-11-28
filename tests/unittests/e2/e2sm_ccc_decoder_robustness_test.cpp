// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief The E2SM-CCC JSON that a RIC sends, with a member missing or of another type, is refused and never read.
///
/// Every RIC-supplied E2SM-CCC message (control header, control message, event trigger definition of format 2 and 3,
/// action definition) is decoded from a sound document in which, in turn, each member of each object is removed and
/// each value is replaced by a value of every other JSON type. The decoder and the services that read what it decoded
/// must either refuse the document or read a value that is sound: they never access an alternative of a CHOICE that
/// the value does not hold, which the generated accessors log before they read the storage of another type.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_action_du_executor.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_du_cfg_provider_impl.h"
#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_impl.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/e2/e2ap_configuration_helpers.h"
#include "ocudu/support/async/async_test_utils.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include "ocudu/support/test_utils.h"
#include <gtest/gtest.h>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

namespace {

/// Message that the accessor of a CHOICE logs when it is asked for an alternative that the value does not hold.
constexpr const char* invalid_choice_access = "Invalid field access for choice type";

log_sink_message_spy& asn1_spy()
{
  static log_sink_message_spy& spy = []() -> log_sink_message_spy& {
    if (not ocudulog::install_custom_sink(
            log_sink_message_spy::name(),
            std::unique_ptr<log_sink_message_spy>(new log_sink_message_spy(ocudulog::get_default_log_formatter())))) {
      report_fatal_error("Unable to create the logger spy");
    }
    auto* s = static_cast<log_sink_message_spy*>(ocudulog::find_sink(log_sink_message_spy::name()));
    ocudulog::fetch_basic_logger("ASN1", *s, true);
    return *s;
  }();
  return spy;
}

template <typename T>
nlohmann::ordered_json to_json_of(const T& value)
{
  nlohmann::ordered_json json;
  EXPECT_TRUE(asn1::openapi::to_json(json, value));
  return json;
}

/// Appends a default element to an ASN.1 list and returns it.
template <typename List>
auto& append_item(List& list)
{
  list.resize(list.size() + 1);
  return list.back();
}

byte_buffer bytes_of(const nlohmann::ordered_json& json)
{
  const std::string text = json.dump();
  return byte_buffer{byte_buffer::fallback_allocation_tag{},
                     span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size())};
}

void set_cell(cell_global_id_c& id)
{
  nr_cgi_s& cgi           = id.set_nr_cgi();
  cgi.plmn_id.mcc_present = true;
  cgi.plmn_id.mcc.from_string("001");
  cgi.plmn_id.mnc_present = true;
  cgi.plmn_id.mnc.from_string("01");
  cgi.nr_cell_id.from_number(6733824);
}

nlohmann::ordered_json sound_control_header()
{
  ric_ctrl_hdr_s hdr;
  hdr.ctrl_hdr_format.ctrl_hdr_format1().ric_style_type = 2;
  return to_json_of(hdr);
}

nlohmann::ordered_json sound_control_message()
{
  ric_ctrl_msg_s msg;
  auto&          cell = append_item(msg.ctrl_msg_format.set_ctrl_msg_format2().list_of_cells_ctrl);
  set_cell(cell.cell_global_id);
  auto& structure = append_item(cell.list_of_cfg_structures);
  structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  auto& policy                        = structure.new_values_of_attributes.ran_cfg_structure.set_o_rrm_policy_ratio();
  policy.res_type_present             = true;
  policy.res_type                     = res_type_opts::prb_dl;
  policy.rrm_policy_min_ratio_present = true;
  policy.rrm_policy_min_ratio         = 10;
  policy.rrm_policy_max_ratio_present = true;
  policy.rrm_policy_max_ratio         = 75;
  policy.rrm_policy_ded_ratio_present = true;
  policy.rrm_policy_ded_ratio         = 5;
  auto& member                        = append_item(policy.rrm_policy_member_list);
  member.plmn_id_present              = true;
  member.plmn_id.mcc_present          = true;
  member.plmn_id.mcc.from_string("001");
  member.plmn_id.mnc_present = true;
  member.plmn_id.mnc.from_string("01");
  member.snssai_present              = true;
  member.snssai.sst_present          = true;
  member.snssai.sst                  = 1;
  structure.old_values_of_attributes = structure.new_values_of_attributes;
  return to_json_of(msg);
}

nlohmann::ordered_json sound_change_trigger()
{
  ric_event_trigger_definition_s trigger;
  auto& entry = append_item(trigger.event_trigger_definition_format.set_event_trigger_definition_format2()
                                .list_of_cell_level_cfg_structures_for_event_trigger);
  entry.cell_global_id_present = true;
  set_cell(entry.cell_global_id);
  auto& structure = append_item(entry.list_of_ran_cfg_structures_for_event_trigger);
  structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  append_item(structure.list_of_attributes).from_string("rRMPolicyMaxRatio");
  return to_json_of(trigger);
}

nlohmann::ordered_json sound_periodic_trigger()
{
  ric_event_trigger_definition_s trigger;
  trigger.event_trigger_definition_format.set_event_trigger_definition_format3().period = 100;
  return to_json_of(trigger);
}

nlohmann::ordered_json sound_action_definition()
{
  ric_action_definition_s definition;
  definition.ric_style_type = 2;
  auto& entry               = append_item(
      definition.action_definition_format.set_action_definition_format2().list_of_cell_cfgs_to_be_reported_for_adf);
  entry.cell_global_id_present = true;
  set_cell(entry.cell_global_id);
  auto& structure             = append_item(entry.list_of_cell_level_ran_cfg_structures_for_adf);
  structure.report_type.value = ran_cfg_structure_for_adf_s::report_type_opts::all;
  structure.ran_cfg_structure_name.from_string("O-RRMPolicyRatio");
  append_item(structure.list_of_attributes).attribute_name.from_string("rRMPolicyMaxRatio");
  return to_json_of(definition);
}

/// One variant of a sound document, and what was done to it.
struct variant {
  nlohmann::ordered_json json;
  std::string            what;
  /// Whether a member was removed, rather than a value replaced.
  bool removed = false;
};

/// Values of every JSON type, which replace a value of another type.
std::vector<nlohmann::ordered_json> values_of_every_type()
{
  return {nullptr,
          true,
          std::string{"x"},
          std::string{""},
          0,
          -1,
          4294967296LL,
          1.5,
          nlohmann::ordered_json::array(),
          nlohmann::ordered_json::array({1}),
          nlohmann::ordered_json::object(),
          nlohmann::ordered_json::object({{"x", 1}})};
}

bool same_type(const nlohmann::ordered_json& lhs, const nlohmann::ordered_json& rhs)
{
  if (lhs.is_number() and rhs.is_number()) {
    return lhs.is_number_float() == rhs.is_number_float();
  }
  return lhs.type() == rhs.type();
}

void collect_variants(const nlohmann::ordered_json&               root,
                      const nlohmann::ordered_json::json_pointer& at,
                      std::vector<variant>&                       out)
{
  const nlohmann::ordered_json& value = root.at(at);
  if (not at.empty()) {
    for (const nlohmann::ordered_json& other : values_of_every_type()) {
      if (same_type(other, value)) {
        continue;
      }
      variant v{root, at.to_string() + " := " + other.dump(), false};
      v.json.at(at) = other;
      out.push_back(std::move(v));
    }
  }
  if (value.is_object()) {
    for (const auto& item : value.items()) {
      const nlohmann::ordered_json::json_pointer member = at / item.key();
      variant                                    v{root, "without " + member.to_string(), true};
      v.json.at(at).erase(item.key());
      out.push_back(std::move(v));
      collect_variants(root, member, out);
    }
  } else if (value.is_array()) {
    for (size_t i = 0; i != value.size(); ++i) {
      collect_variants(root, at / i, out);
    }
  }
}

std::vector<variant> variants_of(const nlohmann::ordered_json& sound)
{
  std::vector<variant> out;
  collect_variants(sound, nlohmann::ordered_json::json_pointer{}, out);
  return out;
}

/// The paths of the members whose absence the schema of E2SM-CCC forbids, under any index of a list.
bool is_required(const std::string& what, std::initializer_list<const char*> required_members)
{
  for (const char* member : required_members) {
    const std::string suffix = std::string("/") + member;
    if (what.size() >= suffix.size() and what.compare(what.size() - suffix.size(), suffix.size(), suffix) == 0) {
      return true;
    }
  }
  return false;
}

class e2sm_ccc_decoder_robustness_test : public ::testing::Test
{
protected:
  e2sm_ccc_decoder_robustness_test()
  {
    asn1_spy();
    ocudulog::fetch_basic_logger("ASN1").set_level(ocudulog::basic_levels::error);
    ocudulog::fetch_basic_logger("E2SM-CCC").set_level(ocudulog::basic_levels::warning);
    ocudulog::fetch_basic_logger("TEST").set_level(ocudulog::basic_levels::warning);

    ran_functions::slice_policy_cell cell;
    cell.nr_cgi                    = {plmn_identity::test_value(), nr_cell_identity::create(6733824).value()};
    cell.nof_prbs                  = 52;
    slice_policy->cell_list        = {cell};
    slice_policy->changes_reported = true;
    packer.set_report_cells(slice_policy->cells());
    module.set_report_source(e2sm_ccc_report_source{slice_policy, &worker, timer_factory{timers, worker}});

    auto service  = std::make_unique<e2sm_ccc_control_service_style_2>();
    auto executor = std::make_unique<e2sm_ccc_control_o_rrm_policy_ratio_executor>(
        du_configurator, worker, slice_policy, timer_factory{timers, worker});
    service->add_e2sm_rc_control_action_executor(std::move(executor));
    packer.add_e2sm_control_service(service.get());
    module.add_e2sm_control_service(std::move(service));

    // The provider knows the cell of the DU, so that a periodic report of the sound action has something to report.
    odu::du_param_report       report;
    odu::du_cell_param_report& du_cell = append_item(report.cells);
    du_cell.nr_cgi                     = cell.nr_cgi;
    du_cell.state                      = odu::du_cell_param_report::state_t::active;
    du_cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
    du_cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
    du_cell.init_dl_bwp.crbs           = {0, 52};
    du_cell.init_ul_bwp.crbs           = {0, 52};
    du_cell.nof_rrm_policy_prbs        = 52;
    provider.on_new_param_report(report);
    worker.run_pending_tasks();
  }

  /// Runs a RIC Control of the given header and message through the service model, as the E2 agent does. Returns
  /// false if it was refused before execution, which the E2 agent answers with a RIC Control Failure of cause
  /// action-not-supported or control-message-invalid.
  bool run_control(const byte_buffer& hdr, const byte_buffer& msg)
  {
    asn1::e2ap::ric_ctrl_request_s req;
    if (not req->ric_ctrl_hdr.resize(hdr.length()) or not req->ric_ctrl_msg.resize(msg.length())) {
      ADD_FAILURE() << "no memory for the request";
      return false;
    }
    std::copy(hdr.begin(), hdr.end(), req->ric_ctrl_hdr.begin());
    std::copy(msg.begin(), msg.end(), req->ric_ctrl_msg.begin());
    const e2sm_ric_control_request request = packer.handle_packed_ric_control_request(req);
    e2sm_control_service*          service = module.get_e2sm_control_service(request);
    if (service == nullptr or not service->control_action_served(request) or
        not service->control_request_supported(request)) {
      return false;
    }
    async_task<e2sm_ric_control_response>         task = service->execute_control_request(request);
    lazy_task_launcher<e2sm_ric_control_response> launcher(task);
    for (unsigned i = 0; i != 8 and not task.ready(); ++i) {
      slice_policy->poll();
      timers.tick();
      worker.run_pending_tasks();
    }
    EXPECT_TRUE(task.ready());
    if (task.ready()) {
      packer.pack_ric_control_response(task.get());
    }
    return true;
  }

  /// Runs a RIC Subscription of the given trigger and action through the service model, as the E2 agent does, and
  /// one period of its report. Returns whether the action was admitted.
  bool run_subscription(const byte_buffer& trigger, const byte_buffer& action_definition)
  {
    const e2sm_event_trigger_definition       decoded = packer.handle_packed_event_trigger_definition(trigger);
    asn1::e2ap::ric_action_to_be_setup_item_s action;
    action.ric_action_id   = 1;
    action.ric_action_type = asn1::e2ap::ric_action_type_e::report;
    if (not action.ric_action_definition.resize(action_definition.length())) {
      ADD_FAILURE() << "no memory for the action";
      return false;
    }
    std::copy(action_definition.begin(), action_definition.end(), action.ric_action_definition.begin());
    if (decoded.ric_service_type != e2sm_event_trigger_definition::REPORT or
        not module.action_supported(action, trigger)) {
      return false;
    }
    std::unique_ptr<e2sm_report_service> service = module.get_e2sm_report_service(action_definition, trigger);
    EXPECT_NE(service, nullptr);
    if (service != nullptr and not decoded.event_driven) {
      service->collect_measurements();
      if (service->is_ind_msg_ready()) {
        service->get_indication_header();
        service->get_indication_message();
      }
    }
    return true;
  }

  void expect_no_invalid_access(const std::string& what)
  {
    ocudulog::flush();
    EXPECT_FALSE(asn1_spy().has_message(invalid_choice_access)) << what;
    asn1_spy().reset();
  }

  manual_task_worker                          worker{64};
  timer_manager                               timers;
  dummy_du_configurator                       du_configurator;
  std::shared_ptr<dummy_slice_policy_service> slice_policy = std::make_shared<dummy_slice_policy_service>();
  e2sm_ccc_du_cfg_provider_impl provider{config_helpers::make_default_e2ap_config(), worker, slice_policy};
  e2sm_ccc_asn1_packer          packer{&provider};
  e2sm_ccc_impl                 module{ocudulog::fetch_basic_logger("TEST"), packer, &provider};
};

} // namespace

TEST_F(e2sm_ccc_decoder_robustness_test, the_sound_documents_are_served)
{
  EXPECT_TRUE(run_control(bytes_of(sound_control_header()), bytes_of(sound_control_message())));
  EXPECT_TRUE(run_subscription(bytes_of(sound_change_trigger()), bytes_of(sound_action_definition())));
  EXPECT_TRUE(run_subscription(bytes_of(sound_periodic_trigger()), bytes_of(sound_action_definition())));
  expect_no_invalid_access("sound documents");
}

/// Returns a document whose lists of attributes are all empty.
static nlohmann::ordered_json with_empty_attribute_lists(nlohmann::ordered_json json)
{
  if (json.is_object()) {
    for (auto it = json.begin(); it != json.end(); ++it) {
      it.value() = it.key() == "listOfAttributes" ? nlohmann::ordered_json::array() : with_empty_attribute_lists(*it);
    }
  } else if (json.is_array()) {
    for (auto& item : json) {
      item = with_empty_attribute_lists(item);
    }
  }
  return json;
}

/// The OpenAPI schema of E2SM-CCC sets no minItems on listOfAttributes: an empty list in an event trigger or in an
/// action definition names every attribute of the structure, as an absent list does.
TEST_F(e2sm_ccc_decoder_robustness_test, an_empty_list_of_attributes_names_every_attribute)
{
  const nlohmann::ordered_json trigger = with_empty_attribute_lists(sound_change_trigger());
  const nlohmann::ordered_json action  = with_empty_attribute_lists(sound_action_definition());
  ASSERT_NE(trigger.dump().find("\"listOfAttributes\":[]"), std::string::npos) << trigger.dump();
  ASSERT_NE(action.dump().find("\"listOfAttributes\":[]"), std::string::npos) << action.dump();
  EXPECT_TRUE(run_subscription(bytes_of(trigger), bytes_of(sound_action_definition())));
  EXPECT_TRUE(run_subscription(bytes_of(sound_change_trigger()), bytes_of(action)));
  EXPECT_TRUE(run_subscription(bytes_of(sound_periodic_trigger()), bytes_of(action)));
  expect_no_invalid_access("empty lists of attributes");
}

TEST_F(e2sm_ccc_decoder_robustness_test, a_control_header_with_a_member_missing_or_of_another_type_is_refused)
{
  const byte_buffer msg = bytes_of(sound_control_message());
  for (const variant& v : variants_of(sound_control_header())) {
    const bool executed = run_control(bytes_of(v.json), msg);
    EXPECT_FALSE(executed and v.removed) << v.what;
    expect_no_invalid_access(v.what);
  }
}

TEST_F(e2sm_ccc_decoder_robustness_test, a_control_message_with_a_member_missing_or_of_another_type_is_refused)
{
  const byte_buffer hdr = bytes_of(sound_control_header());
  for (const variant& v : variants_of(sound_control_message())) {
    const bool executed = run_control(hdr, bytes_of(v.json));
    // The old values are what the RIC believes in force; the DU reads the new ones only.
    const bool of_new_values = v.what.find("/oldValuesOfAttributes") == std::string::npos;
    if (v.removed and of_new_values and
        is_required(v.what,
                    {"controlMessageFormat",
                     "listOfCellsControlled",
                     "cellGlobalId",
                     "listOfConfigurationStructures",
                     "ranConfigurationStructureName",
                     "newValuesOfAttributes",
                     "ranConfigurationStructure",
                     "resourceType",
                     "rRMPolicyMemberList"})) {
      EXPECT_FALSE(executed) << v.what;
    }
    expect_no_invalid_access(v.what);
  }
}

TEST_F(e2sm_ccc_decoder_robustness_test, a_change_trigger_with_a_member_missing_or_of_another_type_is_refused)
{
  const byte_buffer action = bytes_of(sound_action_definition());
  for (const variant& v : variants_of(sound_change_trigger())) {
    const bool admitted = run_subscription(bytes_of(v.json), action);
    if (v.removed and is_required(v.what,
                                  {"eventTriggerDefinitionFormat",
                                   "listOfCellLevelConfigurationStructuresForEventTrigger",
                                   "listOfRANConfigurationStructuresForEventTrigger",
                                   "ranConfigurationStructureName"})) {
      EXPECT_FALSE(admitted) << v.what;
    }
    expect_no_invalid_access(v.what);
  }
}

TEST_F(e2sm_ccc_decoder_robustness_test, a_periodic_trigger_with_a_member_missing_or_of_another_type_is_refused)
{
  const byte_buffer action = bytes_of(sound_action_definition());
  for (const variant& v : variants_of(sound_periodic_trigger())) {
    // The period is the one member of the format, so no variant is a periodic trigger that the DU serves.
    EXPECT_FALSE(run_subscription(bytes_of(v.json), action)) << v.what;
    expect_no_invalid_access(v.what);
  }
}

TEST_F(e2sm_ccc_decoder_robustness_test, an_action_definition_with_a_member_missing_or_of_another_type_is_refused)
{
  for (const nlohmann::ordered_json& trigger : {sound_change_trigger(), sound_periodic_trigger()}) {
    for (const variant& v : variants_of(sound_action_definition())) {
      const bool admitted = run_subscription(bytes_of(trigger), bytes_of(v.json));
      if (v.removed and is_required(v.what,
                                    {"ricStyleType",
                                     "actionDefinitionFormat",
                                     "listOfCellConfigurationsToBeReportedForADF",
                                     "listOfCellLevelRANConfigurationStructuresForADF",
                                     "reportType",
                                     "ranConfigurationStructureName",
                                     "attributeName"})) {
        EXPECT_FALSE(admitted) << v.what << " under " << trigger.dump();
      }
      expect_no_invalid_access(v.what);
    }
  }
}
