// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-License-Identifier: BSD-3-Clause-Clear
//
// Advertised = implemented: the RAN function definitions that the DU, CU-CP and CU-UP E2 agents send in the E2 Setup
// Request are decoded and every style, format, control action, RAN parameter, configuration attribute and measurement
// name they carry is looked up in the feature matrix (schemas/conformance/features.yaml), where it must be
// implemented. The matrix is checked the other way too: what it says a node serves, the node advertises.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_cu_meas_provider_impl.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.h"
#include "lib/e2/e2sm/e2sm_llc/e2sm_llc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_asn1_packer.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "tests/unittests/ran_functions/llc/llc_test_doubles.h"
#include "ocudu/asn1/asn1_dispatch.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2_cu_cp_factory.h"
#include "ocudu/e2/e2_cu_up_factory.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <gtest/gtest.h>
#include <map>
#include <set>
#include <yaml-cpp/yaml.h>

using namespace ocudu;
using namespace asn1::e2sm;

namespace {

/// Entry of the feature matrix.
struct feature {
  std::string        kind;
  std::string        name;
  std::string        status;
  std::string        node;
  std::string        provider;
  std::string        levels;
  std::set<uint32_t> params;

  bool implemented() const { return status == "implemented"; }
  bool served() const { return status == "implemented" or status == "partial"; }
};

/// Returns whether a comma-separated list holds a value.
bool lists(const std::string& list, const std::string& value)
{
  size_t pos = 0;
  while (pos <= list.size()) {
    size_t      end  = std::min(list.find(',', pos), list.size());
    std::string item = list.substr(pos, end - pos);
    item.erase(0, item.find_first_not_of(' '));
    item.erase(item.find_last_not_of(' ') + 1);
    if (item == value) {
      return true;
    }
    pos = end + 1;
  }
  return false;
}

/// Feature matrix of the tree.
class feature_matrix
{
public:
  static const feature_matrix& get()
  {
    static const feature_matrix matrix;
    return matrix;
  }

  /// Returns the entry of an item, or an entry without status when the matrix has none.
  const feature& at(const std::string& id) const
  {
    static const feature missing;
    auto                 it = items.find(id);
    return it == items.end() ? missing : it->second;
  }

  /// Returns the id of the entry of a kind that carries a name, or an empty string.
  std::string find_by_name(const std::string& kind, const std::string& name) const
  {
    for (const auto& item : items) {
      if (item.second.kind == kind and item.second.name == name) {
        return item.first;
      }
    }
    return {};
  }

  const std::map<std::string, feature>& all() const { return items; }

private:
  feature_matrix()
  {
    YAML::Node doc = YAML::LoadFile(CONFORMANCE_FEATURES_FILE);
    for (const auto& spec : doc["specs"]) {
      for (const auto& item : spec["items"]) {
        feature f;
        f.kind     = item["kind"].as<std::string>();
        f.name     = item["name"].as<std::string>();
        f.status   = item["status"].as<std::string>();
        f.node     = item["node"].as<std::string>("");
        f.provider = item["provider"].as<std::string>("");
        f.levels   = item["levels"].as<std::string>("");
        if (item["params"]) {
          for (const auto& param : item["params"]) {
            f.params.insert(param.as<uint32_t>());
          }
        }
        items.emplace(item["id"].as<std::string>(), std::move(f));
      }
    }
  }

  std::map<std::string, feature> items;
};

#define EXPECT_IMPLEMENTED(id)                                                                                         \
  EXPECT_EQ(feature_matrix::get().at(id).status, "implemented") << "advertised by the " << node << ": " << (id)

class advertised_vs_implemented_test : public e2_test_base
{
protected:
  using ran_function_map = std::map<std::string, asn1::unbounded_octstring<true>>;

  void SetUp() override
  {
    ocudulog::init();
    cfg                  = config_helpers::make_default_e2ap_config();
    cfg.e2sm_kpm_enabled = true;
    cfg.e2sm_rc_enabled  = true;
    cfg.e2sm_ccc_enabled = true;
    cfg.gnb_cu_up_id     = static_cast<gnb_cu_up_id_t>(1);

    e2_client                = std::make_unique<dummy_e2_connection_client>();
    du_metrics               = std::make_unique<dummy_e2_du_metrics>();
    cu_metrics               = std::make_unique<dummy_e2_cu_metrics>();
    f1ap_ue_id_mapper        = std::make_unique<dummy_f1ap_ue_id_translator>();
    factory                  = timer_factory{timers, task_worker};
    du_rc_param_configurator = std::make_unique<dummy_du_configurator>();
    cu_rc_param_configurator = std::make_unique<dummy_cu_configurator>();
  }

  void TearDown() override { ocudulog::flush(); }

  /// Starts the E2 agent of a node with every service model enabled and returns the RAN function definitions of its
  /// E2 Setup Request, by RAN function OID.
  ran_function_map setup_request_of(const std::string& node)
  {
    auto collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    if (node == "du") {
      collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
      e2agent = create_e2_du_agent(cfg,
                                   e2ap_dependencies{.e2_client                      = *e2_client,
                                                     .e2_metrics_var                 = du_metrics.get(),
                                                     .f1ap_ue_id_translator          = f1ap_ue_id_mapper.get(),
                                                     .du_configurator                = du_rc_param_configurator.get(),
                                                     .timers                         = factory,
                                                     .e2_exec                        = task_worker,
                                                     .node_component_config_provider = std::move(collector),
                                                     .logger      = ocudulog::fetch_basic_logger("TEST"),
                                                     .llc_service = llc_service});
    } else if (node == "cu-cp") {
      collector->deliver(e2_node_component_interface_type::ng, byte_buffer{}, byte_buffer{});
      e2agent = create_e2_cu_cp_agent(
          cfg, *e2_client, cu_metrics.get(), *cu_rc_param_configurator, factory, task_worker, std::move(collector));
    } else {
      collector->deliver(e2_node_component_interface_type::e1, byte_buffer{}, byte_buffer{});
      e2agent = create_e2_cu_up_agent(cfg, *e2_client, cu_metrics.get(), factory, task_worker, std::move(collector));
    }
    task_worker.run_pending_tasks();
    e2agent->start();

    ran_function_map definitions;
    const auto&      pdu = e2_client->last_tx_e2_pdu.pdu;
    if (pdu.type().value != asn1::e2ap::e2ap_pdu_c::types_opts::init_msg or
        pdu.init_msg().value.type().value != asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request) {
      ADD_FAILURE() << "the " << node << " did not send an E2 Setup Request";
      return definitions;
    }
    for (const auto& ran_function : pdu.init_msg().value.e2setup_request()->ran_functions_added) {
      const auto& item = ran_function.value().ran_function_item();
      definitions.emplace(item.ran_function_o_id.to_string(), item.ran_function_definition);
    }
    return definitions;
  }

  /// Checks an E2SM-LLC RAN function definition against the matrix, in both directions.
  void check_llc(const std::string& node, const asn1::unbounded_octstring<true>& packed)
  {
    const feature_matrix&                              matrix = feature_matrix::get();
    asn1::e2sm_llc::e2sm_llc_ran_function_definition_s definition;
    asn1::cbit_ref                                     bref(packed);
    ASSERT_EQ(definition.unpack(bref), asn1::OCUDUASN_SUCCESS);

    EXPECT_TRUE(matrix.at("e2sm_llc.function").implemented());
    EXPECT_TRUE(lists(matrix.at("e2sm_llc.function").node, node));

    // A style that the node serves in part is advertised: the grammar of the function definition cannot say which
    // part. The matrix states it, and the node refuses the rest with a cause.
    std::set<int64_t> trigger_styles;
    for (const auto& style : definition.ric_event_trigger_style_list) {
      const std::string id = fmt::format("e2sm_llc.event_trigger_style.{}", style.ric_event_trigger_style_type);
      EXPECT_TRUE(matrix.at(id).served()) << "advertised by the " << node << ": " << id;
      EXPECT_TRUE(lists(matrix.at(id).node, node)) << id;
      EXPECT_EQ(matrix.at(id).name.find(style.ric_event_trigger_style_name.to_string()) != std::string::npos, true)
          << id;
      EXPECT_IMPLEMENTED(fmt::format("e2sm_llc.event_trigger.format{}", style.ric_event_trigger_format_type));
      trigger_styles.insert(style.ric_event_trigger_style_type);
    }
    std::set<int64_t> report_styles;
    for (const auto& style : definition.ric_report_style_list) {
      const std::string id = fmt::format("e2sm_llc.report_style.{}", style.ric_report_style_type);
      EXPECT_TRUE(matrix.at(id).served()) << "advertised by the " << node << ": " << id;
      EXPECT_TRUE(lists(matrix.at(id).node, node)) << id;
      EXPECT_EQ(matrix.at(id).name.find(style.ric_report_style_name.to_string()) != std::string::npos, true) << id;
      EXPECT_TRUE(trigger_styles.count(style.ric_supported_event_trigger_style_type) != 0)
          << id << " names an event trigger style that is not advertised";
      EXPECT_IMPLEMENTED(fmt::format("e2sm_llc.action_definition.format{}", style.ric_report_action_format_type));
      EXPECT_IMPLEMENTED(fmt::format("e2sm_llc.indication_header.format{}", style.ric_ind_hdr_format_type));
      EXPECT_IMPLEMENTED(fmt::format("e2sm_llc.indication_message.format{}", style.ric_ind_msg_format_type));
      report_styles.insert(style.ric_report_style_type);
    }
    for (const auto& style : definition.ric_ctrl_style_list) {
      const std::string id = fmt::format("e2sm_llc.control_style.{}", style.ric_ctrl_style_type);
      EXPECT_TRUE(matrix.at(id).served()) << "advertised by the " << node << ": " << id;
    }

    // What the matrix says the node serves, the node advertises.
    for (int64_t style = 1; style != 3; ++style) {
      EXPECT_EQ(matrix.at(fmt::format("e2sm_llc.event_trigger_style.{}", style)).served(),
                trigger_styles.count(style) != 0)
          << "event trigger style " << style;
      EXPECT_EQ(matrix.at(fmt::format("e2sm_llc.report_style.{}", style)).served(), report_styles.count(style) != 0)
          << "REPORT style " << style;
      EXPECT_EQ(matrix.at(fmt::format("e2sm_llc.control_style.{}", style)).served(),
                not definition.ric_ctrl_style_list.empty())
          << "CONTROL style " << style;
    }
  }

  /// Checks an E2SM-KPM RAN function definition against the matrix, in both directions.
  void check_kpm(const std::string& node, const asn1::unbounded_octstring<true>& packed)
  {
    const feature_matrix&               matrix = feature_matrix::get();
    e2sm_kpm_ra_nfunction_description_s definition;
    asn1::cbit_ref                      bref(packed);
    ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);

    EXPECT_TRUE(matrix.at("e2sm_kpm.function").served());
    EXPECT_FALSE(definition.ric_integrated_report_style_list.is_present())
        << "the " << node << " advertises integrated report styles, which the matrix does not track";

    for (const auto& style : definition.ric_event_trigger_style_list) {
      EXPECT_IMPLEMENTED(fmt::format("e2sm_kpm.event_trigger_style.{}", style.ric_event_trigger_style_type));
      EXPECT_IMPLEMENTED(fmt::format("e2sm_kpm.event_trigger.format{}", style.ric_event_trigger_format_type));
    }

    // Measurement names by level: REPORT style 1 is the E2 node level, styles 2 to 5 are the UE level.
    std::map<std::string, std::set<std::string>> advertised;
    std::set<int64_t>                            advertised_styles;
    for (const auto& style : definition.ric_report_style_list) {
      const std::string style_id = fmt::format("e2sm_kpm.report_style.{}", style.ric_report_style_type);
      const std::string level    = style.ric_report_style_type == 1 ? "node" : "ue";
      advertised_styles.insert(style.ric_report_style_type);
      EXPECT_IMPLEMENTED(style_id);
      EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
      EXPECT_IMPLEMENTED(fmt::format("e2sm_kpm.action_definition.format{}", style.ric_action_format_type));
      EXPECT_IMPLEMENTED(fmt::format("e2sm_kpm.indication_header.format{}", style.ric_ind_hdr_format_type));
      EXPECT_IMPLEMENTED(fmt::format("e2sm_kpm.indication_message.format{}", style.ric_ind_msg_format_type));
      EXPECT_GT(style.meas_info_action_list.size(), 0U) << style_id << " advertises no measurement";
      for (const auto& meas : style.meas_info_action_list) {
        const std::string meas_id = "e2sm_kpm.meas." + meas.meas_name.to_string();
        const feature&    entry   = matrix.at(meas_id);
        advertised[level].insert(meas.meas_name.to_string());
        EXPECT_IMPLEMENTED(meas_id);
        EXPECT_TRUE(lists(entry.provider, node)) << meas_id << " does not name the provider " << node;
        EXPECT_TRUE(lists(entry.levels, level)) << meas_id << " does not name the level " << level;
        // Measurements are admitted by name only.
        EXPECT_FALSE(meas.meas_id_present) << meas_id;
      }
    }

    // What the matrix says this node serves is advertised.
    for (const auto& item : matrix.all()) {
      const feature& entry = item.second;
      if (item.first.rfind("e2sm_kpm.meas.", 0) == 0 and entry.implemented() and lists(entry.provider, node)) {
        for (const char* level : {"node", "ue"}) {
          if (lists(entry.levels, level)) {
            EXPECT_EQ(advertised[level].count(entry.name), 1U) << item.first << " is implemented at the " << level
                                                               << " level and the " << node << " does not advertise it";
          }
        }
      }
      if (item.first.rfind("e2sm_kpm.report_style.", 0) == 0 and entry.implemented() and lists(entry.node, node)) {
        EXPECT_EQ(advertised_styles.count(std::stoi(item.first.substr(item.first.rfind('.') + 1))), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
      }
    }
  }

  /// Checks an E2SM-RC RAN function definition against the matrix, in both directions.
  void check_rc(const std::string& node, const asn1::unbounded_octstring<true>& packed)
  {
    const feature_matrix&             matrix = feature_matrix::get();
    e2sm_rc_ran_function_definition_s definition;
    asn1::cbit_ref                    bref(packed);
    ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);

    EXPECT_TRUE(lists(matrix.at("e2sm_rc.function").node, node));
    // The matrix has no implemented E2SM-RC event trigger, REPORT, INSERT, POLICY or QUERY item.
    EXPECT_FALSE(definition.ran_function_definition_event_trigger_present);
    EXPECT_FALSE(definition.ran_function_definition_insert_present);
    EXPECT_FALSE(definition.ran_function_definition_policy_present);
    EXPECT_FALSE(definition.ran_function_definition_query.is_present());
    if (definition.ran_function_definition_report_present) {
      for (const auto& style : definition.ran_function_definition_report.ric_report_style_list) {
        EXPECT_IMPLEMENTED(fmt::format("e2sm_rc.report_style.{}", style.ric_report_style_type));
      }
    }

    std::set<std::string> advertised_actions;
    ASSERT_TRUE(definition.ran_function_definition_ctrl_present)
        << "the " << node << " advertises E2SM-RC without any service";
    for (const auto& style : definition.ran_function_definition_ctrl.ric_ctrl_style_list) {
      // A style is a container of actions: it is served when at least one of its actions is.
      const std::string style_id = fmt::format("e2sm_rc.control_style.{}", style.ric_ctrl_style_type);
      EXPECT_TRUE(matrix.at(style_id).served()) << "advertised by the " << node << ": " << style_id;
      EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
      EXPECT_IMPLEMENTED(fmt::format("e2sm_rc.control_header.format{}", style.ric_ctrl_hdr_format_type));
      EXPECT_IMPLEMENTED(fmt::format("e2sm_rc.control_message.format{}", style.ric_ctrl_msg_format_type));
      if (style.ric_call_process_id_format_type_present) {
        EXPECT_IMPLEMENTED(fmt::format("e2sm_rc.call_process_id.format{}", style.ric_call_process_id_format_type));
      }
      // The outcome format type is a mandatory field: the outcome is advertised by its parameters.
      if (style.ran_ctrl_outcome_params_list.size() != 0) {
        EXPECT_IMPLEMENTED(fmt::format("e2sm_rc.control_outcome.format{}", style.ric_ctrl_outcome_format_type));
      }
      EXPECT_FALSE(style.list_of_add_supported_formats.is_present());
      EXPECT_GT(style.ric_ctrl_action_list.size(), 0U) << style_id << " advertises no action";

      for (const auto& action : style.ric_ctrl_action_list) {
        const std::string action_id =
            fmt::format("e2sm_rc.control_action.{}.{}", style.ric_ctrl_style_type, action.ric_ctrl_action_id);
        const feature& entry = matrix.at(action_id);
        advertised_actions.insert(action_id);
        EXPECT_IMPLEMENTED(action_id);
        EXPECT_TRUE(lists(entry.node, node)) << action_id << " does not name the " << node;
        EXPECT_FALSE(action.ue_group_ctrl_action_supported_present) << action_id;
        std::set<uint32_t> params;
        for (const auto& param : action.ran_ctrl_action_params_list) {
          params.insert(param.ran_param_id);
        }
        EXPECT_EQ(params, entry.params) << "RAN parameters of " << action_id;
      }
    }

    for (const auto& item : matrix.all()) {
      if (item.first.rfind("e2sm_rc.control_action.", 0) == 0 and item.second.implemented() and
          lists(item.second.node, node)) {
        EXPECT_EQ(advertised_actions.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
      }
    }
  }

  /// Checks an E2SM-CCC RAN function definition against the matrix, in both directions.
  void check_ccc(const std::string& node, const asn1::unbounded_octstring<true>& packed)
  {
    using namespace asn1::e2sm_ccc;
    const feature_matrix&     matrix = feature_matrix::get();
    ran_function_definition_s definition;
    nlohmann::ordered_json    json = nlohmann::ordered_json::parse(std::string(packed.begin(), packed.end()));
    ASSERT_TRUE(asn1::openapi::from_json(json, definition));

    EXPECT_TRUE(lists(matrix.at("e2sm_ccc.function").node, node));
    std::set<std::string> advertised_attributes;

    auto check_structures = [&](const list_of_supported_ran_cfg_structures_l& structures) {
      for (const auto& structure : structures) {
        const std::string name         = structure.ran_cfg_structure_name.to_string();
        const std::string structure_id = matrix.find_by_name("structure", name);
        EXPECT_FALSE(structure_id.empty()) << "advertised by the " << node << ": configuration structure " << name;
        EXPECT_IMPLEMENTED(structure_id);
        EXPECT_GT(structure.list_of_supported_attributes.size(), 0U) << name << " advertises no attribute";
        for (const auto& attribute : structure.list_of_supported_attributes) {
          const std::string attribute_id =
              fmt::format("e2sm_ccc.attribute.{}.{}", name, attribute.attribute_name.to_string());
          advertised_attributes.insert(attribute_id);
          EXPECT_IMPLEMENTED(attribute_id);
          EXPECT_TRUE(lists(matrix.at(attribute_id).node, node)) << attribute_id << " does not name the " << node;

          // The matrix has no implemented E2SM-CCC event trigger, REPORT, INSERT, POLICY or QUERY item.
          const ric_services_s& services = attribute.supported_services;
          EXPECT_FALSE(services.event_trigger_present) << attribute_id;
          EXPECT_FALSE(services.report_service_present) << attribute_id;
          EXPECT_FALSE(services.insert_service_present) << attribute_id;
          EXPECT_FALSE(services.policy_service_present) << attribute_id;
          EXPECT_FALSE(services.query_service_present) << attribute_id;
          EXPECT_TRUE(services.ctrl_service_present) << attribute_id << " is advertised without any service";
          if (not services.ctrl_service_present) {
            continue;
          }
          for (const auto& style : services.ctrl_service.list_of_supported_ctrl_styles) {
            const std::string style_id = fmt::format("e2sm_ccc.control_style.{}", style.ctrl_service_style_type);
            EXPECT_TRUE(matrix.at(style_id).served()) << "advertised by the " << node << ": " << style_id;
            EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
            EXPECT_IMPLEMENTED(fmt::format("e2sm_ccc.control_header.format{}", style.ctrl_service_hdr_format_type));
            EXPECT_IMPLEMENTED(fmt::format("e2sm_ccc.control_message.format{}", style.ctrl_service_msg_format_type));
            EXPECT_IMPLEMENTED(
                fmt::format("e2sm_ccc.control_outcome.format{}", style.ctrl_service_ctrl_outcome_format_type));
            EXPECT_FALSE(style.ric_call_process_id_format_type_present) << attribute_id;
          }
        }
      }
    };

    check_structures(definition.list_of_supported_node_level_cfg_structures);
    EXPECT_GT(definition.list_of_cells_for_ran_function_definition.size(), 0U);
    for (const auto& cell : definition.list_of_cells_for_ran_function_definition) {
      check_structures(cell.list_of_supported_cell_level_ran_cfg_structures);
    }

    for (const auto& item : matrix.all()) {
      if (item.second.kind == "attribute" and item.second.implemented() and lists(item.second.node, node)) {
        EXPECT_EQ(advertised_attributes.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
      }
    }
  }

  std::unique_ptr<dummy_e2_cu_metrics> cu_metrics;
  std::shared_ptr<llc::llc_service>    llc_service;
};

/// Test condition types of E2SM-KPM, with the item of the matrix that tracks each.
const std::vector<std::pair<test_cond_type_c::types::options, std::string>> test_cond_types = {
    {test_cond_type_c::types_opts::gbr, "gbr"},
    {test_cond_type_c::types_opts::ambr, "ambr"},
    {test_cond_type_c::types_opts::is_stat, "is_stat"},
    {test_cond_type_c::types_opts::is_cat_m, "is_cat_m"},
    {test_cond_type_c::types_opts::rsrp, "rsrp"},
    {test_cond_type_c::types_opts::rsrq, "rsrq"},
    {test_cond_type_c::types_opts::ul_r_srp, "ul_r_srp"},
    {test_cond_type_c::types_opts::cqi, "cqi"},
    {test_cond_type_c::types_opts::five_qi, "five_qi"},
    {test_cond_type_c::types_opts::qci, "qci"},
    {test_cond_type_c::types_opts::snssai, "snssai"},
};

/// Returns the test condition "type > value".
test_cond_info_s make_greater_than(test_cond_type_c::types::options type, int64_t value)
{
  test_cond_info_s cond;
  cond.test_type.set(type);
  cond.test_expr_present          = true;
  cond.test_expr                  = test_cond_expression_opts::greaterthan;
  cond.test_value_present         = true;
  cond.test_value.set_value_int() = value;
  return cond;
}

/// Returns scheduler metrics of a cell whose UEs report the given CQIs, in UE index order.
scheduler_cell_metrics make_sched_metrics(const std::vector<unsigned>& cqis)
{
  scheduler_cell_metrics cell;
  cell.nof_prbs     = 52;
  cell.nof_dl_slots = 10;
  cell.nof_ul_slots = 10;
  for (unsigned i = 0; i != cqis.size(); ++i) {
    scheduler_ue_metrics ue{};
    ue.ue_index         = to_du_ue_index(i);
    ue.avg_crc_delay_ms = 2.5F * static_cast<float>(i + 1);
    ue.cqi_stats.update(cqis[i]);
    cell.ue_metrics.push_back(ue);
  }
  return cell;
}

/// Returns RLC metrics of the first DRB of a UE.
rlc_metrics make_rlc_metrics(unsigned ue_index)
{
  rlc_metrics metrics{};
  metrics.ue_index                = to_du_ue_index(ue_index);
  metrics.rb_id                   = rb_id_t(drb_id_t::drb1);
  metrics.rx.mode_specific        = rlc_am_rx_metrics{};
  metrics.tx.tx_low.mode_specific = rlc_am_tx_metrics_lower{};
  return metrics;
}

std::vector<uint64_t> matched_cu_f1ap_ids(const std::vector<ue_id_c>& ues)
{
  std::vector<uint64_t> ids;
  for (const auto& ue : ues) {
    ids.push_back(ue.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
  }
  return ids;
}

} // namespace

TEST_F(advertised_vs_implemented_test, du_advertises_only_what_the_matrix_says_is_implemented)
{
  ran_function_map definitions = setup_request_of("du");
  ASSERT_EQ(definitions.size(), 3U);
  ASSERT_EQ(feature_matrix::get().at("e2ap.proc.e2setup").status, "implemented");
  check_kpm("du", definitions.at(e2sm_kpm_asn1_packer::oid));
  check_rc("du", definitions.at(e2sm_rc_asn1_packer::oid));
  check_ccc("du", definitions.at(e2sm_ccc_asn1_packer::oid));
}

// E2SM-LLC on a DU that has the sources of its reports: the slot control plane of the scheduler and the seams.
TEST_F(advertised_vs_implemented_test, du_advertises_e2sm_llc_as_the_matrix_says)
{
  auto drain = std::make_shared<seams::seam_drain_worker>();
  llc::service_config config;
  config.slot_control = std::make_shared<llc::scripted_control_plane>();
  config.seams        = drain;
  config.cells.push_back({});
  llc_service          = llc::create_llc_service(std::move(config));
  cfg.e2sm_llc_enabled = true;

  ran_function_map definitions = setup_request_of("du");
  ASSERT_EQ(definitions.size(), 4U);
  ASSERT_EQ(definitions.count(e2sm_llc_asn1_packer::oid), 1U);
  check_llc("du", definitions.at(e2sm_llc_asn1_packer::oid));
  e2agent.reset();
  llc_service.reset();
}

// A DU without those sources does not advertise the function, although it is enabled.
TEST_F(advertised_vs_implemented_test, du_without_the_sources_of_e2sm_llc_does_not_advertise_it)
{
  cfg.e2sm_llc_enabled         = true;
  ran_function_map definitions = setup_request_of("du");
  EXPECT_EQ(definitions.size(), 3U);
  EXPECT_EQ(definitions.count(e2sm_llc_asn1_packer::oid), 0U);
}

TEST_F(advertised_vs_implemented_test, cu_cp_advertises_only_what_the_matrix_says_is_implemented)
{
  ran_function_map definitions = setup_request_of("cu-cp");
  // The CU-CP has no E2SM-CCC service.
  ASSERT_EQ(definitions.size(), 2U);
  check_kpm("cu-cp", definitions.at(e2sm_kpm_asn1_packer::oid));
  check_rc("cu-cp", definitions.at(e2sm_rc_asn1_packer::oid));
}

TEST_F(advertised_vs_implemented_test, cu_up_advertises_only_what_the_matrix_says_is_implemented)
{
  ran_function_map definitions = setup_request_of("cu-up");
  // The CU-UP has no E2SM-RC and no E2SM-CCC service, so it advertises neither RAN function.
  ASSERT_EQ(definitions.size(), 1U);
  EXPECT_FALSE(lists(feature_matrix::get().at("e2sm_rc.function").node, "cu-up"));
  check_kpm("cu-up", definitions.at(e2sm_kpm_asn1_packer::oid));
}

TEST_F(advertised_vs_implemented_test, a_test_condition_is_admitted_only_when_the_matrix_says_it_is_implemented)
{
  e2sm_kpm_du_meas_provider_impl    du_provider(*f1ap_ue_id_mapper);
  e2sm_kpm_cu_cp_meas_provider_impl cu_cp_provider;
  e2sm_kpm_cu_up_meas_provider_impl cu_up_provider;

  for (const auto& type : test_cond_types) {
    const std::string id   = "e2sm_kpm.test_cond." + type.second;
    test_cond_info_s  cond = make_greater_than(type.first, 1);
    ASSERT_FALSE(feature_matrix::get().at(id).status.empty()) << id;
    // The DU is the only node that advertises the condition-based REPORT styles 3 and 4.
    EXPECT_EQ(du_provider.is_test_cond_supported(cond), feature_matrix::get().at(id).implemented()) << id;
    EXPECT_FALSE(cu_cp_provider.is_test_cond_supported(cond)) << id;
    EXPECT_FALSE(cu_up_provider.is_test_cond_supported(cond)) << id;
  }

  // A condition without an expression or a value, or with an expression that is not evaluated, is not admitted.
  test_cond_info_s cond = make_greater_than(test_cond_type_c::types_opts::cqi, 1);
  cond.test_expr        = test_cond_expression_opts::contains;
  EXPECT_FALSE(du_provider.is_test_cond_supported(cond));
  cond                    = make_greater_than(test_cond_type_c::types_opts::cqi, 1);
  cond.test_value_present = false;
  EXPECT_FALSE(du_provider.is_test_cond_supported(cond));
  cond                   = make_greater_than(test_cond_type_c::types_opts::cqi, 1);
  cond.test_expr_present = false;
  EXPECT_FALSE(du_provider.is_test_cond_supported(cond));
}

TEST_F(advertised_vs_implemented_test, du_selects_the_ues_that_satisfy_a_cqi_condition)
{
  e2sm_kpm_du_meas_provider_impl provider(*f1ap_ue_id_mapper);
  // UE 0 reports CQI 5, UE 1 CQI 12 and UE 2 CQI 9.
  provider.report_metrics(make_sched_metrics({5, 12, 9}));
  for (unsigned ue = 0; ue != 3; ++ue) {
    provider.report_metrics(make_rlc_metrics(ue));
  }

  // REPORT style 4: CQI > 8.
  matching_ue_cond_per_sub_list_l common_cond(1);
  common_cond[0].test_cond_info = make_greater_than(test_cond_type_c::types_opts::cqi, 8);
  std::vector<ue_id_c> ues;
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(common_cond, ues));
  EXPECT_EQ(matched_cu_f1ap_ids(ues), (std::vector<uint64_t>{1, 2}));

  // CQI > 8 AND CQI < 10.
  common_cond.resize(2);
  common_cond[1].test_cond_info           = make_greater_than(test_cond_type_c::types_opts::cqi, 10);
  common_cond[1].test_cond_info.test_expr = test_cond_expression_opts::lessthan;
  ues.clear();
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(common_cond, ues));
  EXPECT_EQ(matched_cu_f1ap_ids(ues), (std::vector<uint64_t>{2}));

  // CQI = 5 OR CQI = 12.
  common_cond[0].test_cond_info.test_expr                  = test_cond_expression_opts::equal;
  common_cond[0].test_cond_info.test_value.set_value_int() = 5;
  common_cond[0].lc_or_present                             = true;
  common_cond[1].test_cond_info.test_expr                  = test_cond_expression_opts::equal;
  common_cond[1].test_cond_info.test_value.set_value_int() = 12;
  ues.clear();
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(common_cond, ues));
  EXPECT_EQ(matched_cu_f1ap_ids(ues), (std::vector<uint64_t>{0, 1}));

  // REPORT style 3: a "no label" condition selects every UE, and a CQI condition narrows the selection.
  matching_cond_list_l cond_list(1);
  cond_list[0].matching_cond_choice.set_meas_label().no_label_present = true;
  ues.clear();
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(cond_list, ues));
  EXPECT_EQ(matched_cu_f1ap_ids(ues), (std::vector<uint64_t>{0, 1, 2}));
  cond_list.resize(2);
  cond_list[1].matching_cond_choice.set_test_cond_info() = make_greater_than(test_cond_type_c::types_opts::cqi, 10);
  ues.clear();
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(cond_list, ues));
  EXPECT_EQ(matched_cu_f1ap_ids(ues), (std::vector<uint64_t>{1}));

  // A condition that is not evaluated selects no UE.
  common_cond.resize(1);
  common_cond[0]                = {};
  common_cond[0].test_cond_info = make_greater_than(test_cond_type_c::types_opts::rsrp, -110);
  ues.clear();
  ASSERT_TRUE(provider.get_ues_matching_test_conditions(common_cond, ues));
  EXPECT_TRUE(ues.empty());
}

TEST_F(advertised_vs_implemented_test, du_fills_the_ul_air_interface_delay)
{
  e2sm_kpm_du_meas_provider_impl provider(*f1ap_ue_id_mapper);
  // The mean UL CRC delays of the two UEs are 2.5 ms and 5 ms.
  provider.report_metrics(make_sched_metrics({7, 7}));

  meas_type_c meas_type;
  meas_type.set_meas_name().from_string("DRB.AirIfDelayUl");
  label_info_list_l labels(1);
  labels[0].meas_label.no_label_present = true;

  // E2 node level: the mean over the UEs, in units of 0.1 ms.
  std::vector<meas_record_item_c> records;
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].type().value, meas_record_item_c::types_opts::real);
  EXPECT_FLOAT_EQ(records[0].real().value, 37.5F);

  // UE level.
  ue_id_c ue;
  ue.set_gnb_du_ue_id().gnb_cu_ue_f1ap_id = 1;
  records.clear();
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {ue}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].type().value, meas_record_item_c::types_opts::real);
  EXPECT_FLOAT_EQ(records[0].real().value, 50.0F);
}

TEST_F(advertised_vs_implemented_test, cu_up_fills_its_pdcp_measurements)
{
  e2sm_kpm_cu_up_meas_provider_impl provider;
  pdcp_metrics_container            metrics{};
  metrics.rx.num_data_pdus       = 100;
  metrics.rx.num_sdus            = 50;
  metrics.rx.reordering_counter  = 2;
  metrics.rx.reordering_delay_us = 4000;
  provider.report_metrics(metrics);

  label_info_list_l labels(1);
  labels[0].meas_label.no_label_present = true;
  meas_type_c                     meas_type;
  std::vector<meas_record_item_c> records;

  // Mean reordering delay of 2 ms, in units of 0.1 ms.
  meas_type.set_meas_name().from_string("DRB.PdcpReordDelayUl");
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].type().value, meas_record_item_c::types_opts::real);
  EXPECT_FLOAT_EQ(records[0].real().value, 20.0F);

  // 50 SDUs delivered out of 100 data PDUs, in percent.
  records.clear();
  meas_type.set_meas_name().from_string("DRB.PacketSuccessRateUlgNBUu");
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].type().value, meas_record_item_c::types_opts::integer);
  EXPECT_EQ(records[0].integer(), 50);
}
