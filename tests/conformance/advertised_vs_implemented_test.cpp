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
#include "ocudu/asn1/asn1_json.h"
#include "ocudu/asn1/asn1_openapi_codec.h"
#include "ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
#include "ocudu/e2/e2_cu_cp_factory.h"
#include "ocudu/e2/e2_cu_up_factory.h"
#include "ocudu/e2/e2_du_factory.h"
#include "ocudu/e2/e2sm/e2sm_dapp.h"
#include "ocudu/e2/e2sm/e2sm_rc_node_info.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/e2/e2sm/rc_report_function_core.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <optional>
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
  /// Source that a node needs to advertise a measurement, or empty.
  std::string        source;
  std::set<uint32_t> params;
  /// Labels of a measurement at the E2 node level and at the UE level. A measurement without labels takes noLabel.
  std::string node_labels;
  std::string ue_labels;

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
        f.source   = item["source"].as<std::string>("");
        f.node_labels = item["node_labels"].as<std::string>("no_label");
        f.ue_labels   = item["ue_labels"].as<std::string>("no_label");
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

/// What the E2SM-CCC function of a DU announces.
enum class ccc_mode {
  /// O-NRCellDU, O-BWP and O-RRMPolicyRatio for every cell (ocudu!2153, e2.e2sm_ccc_cell_structures: true).
  per_cell_structures,
  /// O-RRMPolicyRatio alone, upon change and periodically (e2.e2sm_ccc_cell_structures: false).
  cell_structures_off,
  /// O-RRMPolicyRatio alone without a configuration provider, upon change only: the definition before ocudu!2153.
  without_provider,
  /// E2SM-CCC disabled.
  disabled
};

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
    // The DU controls one cell and reports the changes of its slices, as the slice policy core of a DU does.
    ran_functions::slice_policy_cell cell;
    cell.nr_cgi                    = {plmn_identity::test_value(), nr_cell_identity::create(6733824).value()};
    cell.nof_prbs                  = 52;
    slice_policy->cell_list        = {cell};
    slice_policy->changes_reported = true;
  }

  void TearDown() override
  {
    // The agent refers to the configuration provider, which goes after it.
    e2agent.reset();
    ocudulog::flush();
  }

  std::unique_ptr<e2sm_ccc_du_cfg_provider> ccc_provider;

  /// \brief Starts the E2 agent of a DU of cells of 273 PRBs with E2SM-KPM, E2SM-RC, E2SM-CCC, E2SM-LLC and E2SM-DAPP.
  /// \return The length of the E2 Setup Request that the agent sent, or nothing if it sent none.
  std::optional<size_t> start_du_of_cells(unsigned nof_cells, ccc_mode mode);

  /// Starts the E2 agent of a node with every service model enabled and returns the RAN function definitions of its
  /// E2 Setup Request, by RAN function OID.
  ran_function_map setup_request_of(const std::string& node)
  {
    auto collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
    if (node == "du") {
      collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
      // The E2SM-CCC configuration provider of the DU, which the DU manager notifies of its one cell.
      ccc_provider = create_e2sm_ccc_du_cfg_provider(cfg, task_worker, slice_policy);
      ccc_provider->on_new_param_report(make_du_param_report());
      task_worker.run_pending_tasks();
      e2agent = create_e2_du_agent(cfg,
                                   e2ap_dependencies{.e2_client                      = *e2_client,
                                                     .e2_metrics_var                 = du_metrics.get(),
                                                     .f1ap_ue_id_translator          = f1ap_ue_id_mapper.get(),
                                                     .du_configurator                = du_rc_param_configurator.get(),
                                                     .ccc_cfg_provider               = ccc_provider.get(),
                                                     .timers                         = factory,
                                                     .e2_exec                        = task_worker,
                                                     .node_component_config_provider = std::move(collector),
                                                     .logger       = ocudulog::fetch_basic_logger("TEST"),
                                                     .llc_service  = llc_service,
                                                     .slice_policy = slice_policy,
                                                     .kpm_core     = kpm_core,
                                                     .rc_node_info = std::make_shared<e2sm_rc_node_info_source>()});
    } else if (node == "cu-cp") {
      collector->deliver(e2_node_component_interface_type::ng, byte_buffer{}, byte_buffer{});
      // The REPORT services of E2SM-RC, Message Copy included, as an application configures them.
      rc_report_function_core_config rc_config;
      rc_config.seams        = seam_worker;
      rc_config.message_copy = true;
      rc_report_core         = create_rc_report_function_core(rc_config);
      e2agent                = create_e2_cu_cp_agent(cfg,
                                      *e2_client,
                                      cu_metrics.get(),
                                      *cu_rc_param_configurator,
                                      factory,
                                      task_worker,
                                      std::move(collector),
                                      nullptr,
                                      rc_report_core);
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
    }
    // A CONTROL style that the node serves is advertised under the authority switches of the node only: the test of
    // those switches checks this direction.

    // REPORT style 1 is advertised as a whole: the copies of the types of lower layers information that the matrix
    // serves are admitted, and the others refused.
    if (report_styles.count(1) != 0 and llc_service != nullptr) {
      for (const auto& [type, id] : {std::pair<asn1::e2sm_llc::lower_layers_info_type_e, const char*>{
                                         asn1::e2sm_llc::lower_layers_info_type_e::csi, "e2sm_llc.lli.csi"},
                                     std::pair<asn1::e2sm_llc::lower_layers_info_type_e, const char*>{
                                         asn1::e2sm_llc::lower_layers_info_type_e::srs, "e2sm_llc.lli.srs"}}) {
        asn1::e2sm_llc::e2sm_llc_event_trigger_s trigger;
        trigger.ric_event_trigger_formats.emplace<asn1::e2sm_llc::e2sm_llc_event_trigger_format1_s>()
            .msg_list.push_back({1, type, std::nullopt, std::nullopt});
        const std::vector<uint8_t> trigger_octets = llc::pack_llc(trigger);
        const std::vector<uint8_t> action_octets  = llc::copy_action(type);
        llc::subscription_request  request;
        request.event_trigger     = trigger_octets;
        request.action_definition = action_octets;
        std::string detail;
        EXPECT_EQ(llc_service->check(request, &detail) == llc::refusal::none, matrix.at(id).served())
            << id << ": " << detail;
      }
    }
  }

  /// Checks an E2SM-KPM RAN function definition against the matrix, in both directions.
  /// \param[in] with_slot_sources whether the node has the slot snapshots of its scheduler and a seam drain worker.
  void check_kpm(const std::string& node, const asn1::unbounded_octstring<true>& packed, bool with_slot_sources = false)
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
        EXPECT_TRUE(entry.source.empty() or with_slot_sources) << meas_id << " is advertised without its source";
        // A distribution is advertised with its bins. Its row lists the label distBinX, which names a bin.
        const bool distribution = lists(entry.node_labels, "dist_bin_x") or lists(entry.ue_labels, "dist_bin_x");
        EXPECT_EQ(meas.bin_range_def.is_present(), distribution) << meas_id;
        // Measurements are admitted by name only.
        EXPECT_FALSE(meas.meas_id_present) << meas_id;
      }
    }

    // What the matrix says this node serves is advertised.
    for (const auto& item : matrix.all()) {
      const feature& entry = item.second;
      if (item.first.rfind("e2sm_kpm.meas.", 0) == 0 and entry.implemented() and lists(entry.provider, node) and
          (entry.source.empty() or with_slot_sources)) {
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
    // The matrix has no implemented E2SM-RC INSERT or POLICY item.
    EXPECT_FALSE(definition.ran_function_definition_insert_present);
    EXPECT_FALSE(definition.ran_function_definition_policy_present);
    // QUERY: every advertised style and its formats are implemented on the node, and every style that the matrix says
    // the node implements is advertised.
    std::set<std::string> advertised_queries;
    if (definition.ran_function_definition_query.is_present()) {
      for (const auto& style : definition.ran_function_definition_query->ric_query_style_list) {
        const std::string style_id = fmt::format("e2sm_rc.query_style.{}", style.ric_query_style_type);
        advertised_queries.insert(style_id);
        ASSERT_EQ(matrix.all().count(style_id), 1U) << "advertised by the " << node << ": " << style_id;
        EXPECT_IMPLEMENTED(style_id);
        EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
        for (const std::string& format_id :
             {fmt::format("e2sm_rc.query_header.format{}", style.ric_query_hdr_format_type),
              fmt::format("e2sm_rc.query_definition.format{}", style.ric_query_definition_format_type),
              fmt::format("e2sm_rc.query_outcome.format{}", style.ric_query_outcome_format_type)}) {
          EXPECT_IMPLEMENTED(format_id);
          EXPECT_TRUE(lists(matrix.at(format_id).node, node)) << format_id << " does not name the " << node;
        }
      }
    }
    for (const auto& item : matrix.all()) {
      if (item.first.rfind("e2sm_rc.query_style.", 0) == 0 and item.second.implemented() and
          lists(item.second.node, node)) {
        EXPECT_EQ(advertised_queries.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
      }
    }
    // REPORT: every advertised style, its event trigger and its formats are implemented on the node, and every style
    // that the matrix says the node implements is advertised.
    std::set<int64_t> trigger_styles;
    if (definition.ran_function_definition_event_trigger_present) {
      for (const auto& style : definition.ran_function_definition_event_trigger.ric_event_trigger_style_list) {
        const std::string format_id =
            fmt::format("e2sm_rc.event_trigger.format{}", style.ric_event_trigger_format_type);
        EXPECT_IMPLEMENTED(format_id);
        EXPECT_TRUE(lists(matrix.at(format_id).node, node)) << format_id << " does not name the " << node;
        trigger_styles.insert(style.ric_event_trigger_style_type);
      }
    }
    std::set<std::string> advertised_reports;
    if (definition.ran_function_definition_report_present) {
      for (const auto& style : definition.ran_function_definition_report.ric_report_style_list) {
        const std::string style_id = fmt::format("e2sm_rc.report_style.{}", style.ric_report_style_type);
        advertised_reports.insert(style_id);
        EXPECT_IMPLEMENTED(style_id);
        EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
        EXPECT_EQ(trigger_styles.count(style.ric_supported_event_trigger_style_type), 1U) << style_id;
        for (const std::string& format_id :
             {fmt::format("e2sm_rc.action_definition.format{}", style.ric_report_action_format_type),
              fmt::format("e2sm_rc.indication_header.format{}", style.ric_ind_hdr_format_type),
              fmt::format("e2sm_rc.indication_message.format{}", style.ric_ind_msg_format_type)}) {
          EXPECT_IMPLEMENTED(format_id);
          EXPECT_TRUE(lists(matrix.at(format_id).node, node)) << format_id << " does not name the " << node;
        }
      }
    }
    for (const auto& item : matrix.all()) {
      if (item.first.rfind("e2sm_rc.report_style.", 0) == 0 and item.second.implemented() and
          lists(item.second.node, node)) {
        EXPECT_EQ(advertised_reports.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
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
        // The only outcome that an executor fills is the slot of the application of the slice-level PRB quota, which
        // the Multiple Actions Control of the DU lists as well.
        std::set<uint64_t> outcome_params;
        for (const auto& param : style.ran_ctrl_outcome_params_list) {
          outcome_params.insert(param.ran_param_id);
        }
        EXPECT_TRUE(style.ric_ctrl_style_type == 2 or style.ric_ctrl_style_type == 255) << style_id;
        EXPECT_EQ(outcome_params, (std::set<uint64_t>{4000000011, 4000000012, 4000000013, 4000000014}));
      }
      EXPECT_FALSE(style.list_of_add_supported_formats.is_present());
      if (style.ric_ctrl_style_type == 255) {
        // The Multiple Actions Control runs the actions of the other styles and lists none of its own.
        EXPECT_EQ(style.ric_ctrl_action_list.size(), 0U) << style_id;
        EXPECT_EQ(style.ric_ctrl_hdr_format_type, 2);
        EXPECT_EQ(style.ric_ctrl_msg_format_type, 2);
        continue;
      }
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

  /// Parameters of the one cell of the DU, as the DU manager notifies them.
  odu::du_param_report make_du_param_report() const
  {
    odu::du_param_report       report;
    odu::du_cell_param_report& cell = report.cells.emplace_back();
    cell.nr_cgi                     = slice_policy->cell_list[0].nr_cgi;
    cell.state                      = odu::du_cell_param_report::state_t::active;
    cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
    cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz10;
    cell.init_dl_bwp.crbs           = {0, 52};
    cell.init_ul_bwp.crbs           = {0, 52};
    cell.nof_rrm_policy_prbs        = 52;
    return report;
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
    std::set<std::string> advertised_structures;
    std::set<std::string> advertised_trigger_styles;
    std::set<std::string> advertised_report_styles;
    std::set<std::string> advertised_controls;
    // The event trigger formats of a style: style 1 upon change, in format 1 (node level) or 2 (cell level); style 2
    // periodic, in format 3.
    const std::map<int64_t, std::set<int64_t>> formats_of_trigger_style = {{1, {1, 2}}, {2, {3}}};

    auto check_structures = [&](const list_of_supported_ran_cfg_structures_l& structures) {
      for (const auto& structure : structures) {
        const std::string name         = structure.ran_cfg_structure_name.to_string();
        const std::string structure_id = matrix.find_by_name("structure", name);
        EXPECT_FALSE(structure_id.empty()) << "advertised by the " << node << ": configuration structure " << name;
        EXPECT_IMPLEMENTED(structure_id);
        advertised_structures.insert(structure_id);
        EXPECT_GT(structure.list_of_supported_attributes.size(), 0U) << name << " advertises no attribute";
        for (const auto& attribute : structure.list_of_supported_attributes) {
          const std::string attribute_id =
              fmt::format("e2sm_ccc.attribute.{}.{}", name, attribute.attribute_name.to_string());
          advertised_attributes.insert(attribute_id);
          EXPECT_IMPLEMENTED(attribute_id);
          EXPECT_TRUE(lists(matrix.at(attribute_id).node, node)) << attribute_id << " does not name the " << node;

          // The matrix has no implemented E2SM-CCC INSERT, POLICY or QUERY item. An event trigger and a REPORT style
          // are advertised only with the formats that they name implemented.
          const ric_services_s& services = attribute.supported_services;
          std::set<int64_t> trigger_styles;
          if (services.event_trigger_present) {
            for (const auto& style : services.event_trigger.list_of_supported_event_trigger_styles) {
              EXPECT_IMPLEMENTED(fmt::format("e2sm_ccc.event_trigger.format{}", style.event_trigger_format_type));
              const std::string style_id =
                  fmt::format("e2sm_ccc.event_trigger_style.{}", style.event_trigger_style_type);
              ASSERT_EQ(matrix.all().count(style_id), 1U) << "advertised by the " << node << ": " << style_id;
              EXPECT_TRUE(matrix.at(style_id).served()) << "advertised by the " << node << ": " << style_id;
              EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
              EXPECT_EQ(formats_of_trigger_style.at(style.event_trigger_style_type).count(style.event_trigger_format_type),
                        1U)
                  << attribute_id << ": " << style_id << " in format " << style.event_trigger_format_type;
              EXPECT_TRUE(trigger_styles.insert(style.event_trigger_style_type).second)
                  << attribute_id << " advertises " << style_id << " twice";
              advertised_trigger_styles.insert(style_id);
            }
          }
          if (services.report_service_present) {
            for (const auto& style : services.report_service.list_of_supported_report_styles) {
              const std::string style_id = fmt::format("e2sm_ccc.report_style.{}", style.report_service_style_type);
              advertised_report_styles.insert(style_id);
              EXPECT_GT(style.list_of_supported_event_trigger_styles_for_report_style.size(), 0U) << attribute_id;
              for (const auto& trigger : style.list_of_supported_event_trigger_styles_for_report_style) {
                EXPECT_EQ(trigger_styles.count(trigger.event_trigger_style_type), 1U)
                    << attribute_id << ": " << style_id << " upon event trigger style "
                    << trigger.event_trigger_style_type << ", which the attribute does not advertise";
              }
              EXPECT_TRUE(matrix.at(style_id).served()) << "advertised by the " << node << ": " << style_id;
              EXPECT_TRUE(lists(matrix.at(style_id).node, node)) << style_id << " does not name the " << node;
              EXPECT_IMPLEMENTED(fmt::format("e2sm_ccc.action_definition.format{}",
                                             style.report_service_action_definition_format_type));
              EXPECT_IMPLEMENTED(
                  fmt::format("e2sm_ccc.indication_header.format{}", style.report_service_ind_hdr_format_type));
              EXPECT_IMPLEMENTED(
                  fmt::format("e2sm_ccc.indication_message.format{}", style.report_service_ind_msg_format_type));
              EXPECT_TRUE(services.event_trigger_present) << attribute_id << " is reported without an event trigger";
            }
          }
          EXPECT_FALSE(services.insert_service_present) << attribute_id;
          EXPECT_FALSE(services.policy_service_present) << attribute_id;
          EXPECT_FALSE(services.query_service_present) << attribute_id;
          EXPECT_TRUE(services.ctrl_service_present or services.report_service_present)
              << attribute_id << " is advertised without any service";
          if (not services.ctrl_service_present) {
            continue;
          }
          // CONTROL of an attribute is advertised only when the matrix says the DU writes it.
          const std::string control_id = fmt::format("e2sm_ccc.control.{}.{}", name, attribute.attribute_name.to_string());
          ASSERT_EQ(matrix.all().count(control_id), 1U) << "advertised by the " << node << ": CONTROL of " << control_id;
          EXPECT_IMPLEMENTED(control_id);
          EXPECT_TRUE(lists(matrix.at(control_id).node, node)) << control_id << " does not name the " << node;
          advertised_controls.insert(control_id);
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
      if (item.first.rfind("e2sm_ccc.", 0) != 0 or not lists(item.second.node, node)) {
        continue;
      }
      if (item.second.kind == "attribute" and item.second.implemented()) {
        EXPECT_EQ(advertised_attributes.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
      }
      if (item.second.kind == "structure" and item.second.implemented()) {
        EXPECT_EQ(advertised_structures.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise it";
      }
      if (item.first.rfind("e2sm_ccc.event_trigger_style.", 0) == 0 and item.second.served()) {
        EXPECT_EQ(advertised_trigger_styles.count(item.first), 1U)
            << item.first << " is served and the " << node << " does not advertise it";
      }
      if (item.first.rfind("e2sm_ccc.report_style.", 0) == 0 and item.second.served()) {
        EXPECT_EQ(advertised_report_styles.count(item.first), 1U)
            << item.first << " is served and the " << node << " does not advertise it";
      }
      if (item.first.rfind("e2sm_ccc.control.", 0) == 0 and item.second.implemented()) {
        EXPECT_EQ(advertised_controls.count(item.first), 1U)
            << item.first << " is implemented and the " << node << " does not advertise its CONTROL";
      }
    }
  }

  std::unique_ptr<dummy_e2_cu_metrics> cu_metrics;
  std::shared_ptr<llc::llc_service>    llc_service;
  std::shared_ptr<du_kpm_function_core> kpm_core;
  std::shared_ptr<seams::seam_drain_worker>         seam_worker = std::make_shared<seams::seam_drain_worker>();
  std::shared_ptr<ran_functions::ran_function_core> rc_report_core;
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

/// Collects the string values of a JSON value that are not PrintableString, with their path.
void collect_non_printable(const nlohmann::ordered_json&                     value,
                           const std::string&                                path,
                           std::vector<std::pair<std::string, std::string>>& found)
{
  if (value.is_string()) {
    const auto& text = value.get_ref<const std::string&>();
    if (not is_printable_string(text)) {
      found.emplace_back(path, text);
    }
  } else if (value.is_object()) {
    for (const auto& [key, item] : value.items()) {
      collect_non_printable(item, path + "." + key, found);
    }
  } else if (value.is_array()) {
    for (size_t i = 0; i != value.size(); ++i) {
      collect_non_printable(value[i], fmt::format("{}[{}]", path, i), found);
    }
  }
}

/// \brief Expects every string of a decoded RAN function definition of an ASN.1 service model to be PrintableString.
///
/// Every string of the definitions of E2SM-KPM and E2SM-RC is of that type: the names of the function, the styles, the
/// measurements, the actions and the RAN parameters (nested ones included), and the OID. A strict decoder refuses
/// the whole definition for one character outside the alphabet.
template <typename Definition>
void expect_printable_strings(const std::string& what, const Definition& definition)
{
  asn1::json_writer writer;
  asn1::to_json(writer, definition);
  std::vector<std::pair<std::string, std::string>> found;
  collect_non_printable(nlohmann::ordered_json::parse(writer.to_string()), what, found);
  for (const auto& [path, text] : found) {
    ADD_FAILURE() << path << " is not a PrintableString: \"" << text << "\"";
  }
}

/// Expects every name of a decoded E2SM-LLC RAN function definition to be PrintableString.
void expect_printable_strings(const std::string& what, const asn1::e2sm_llc::e2sm_llc_ran_function_definition_s& def)
{
  expect_printable_strings(what + ".ran_function_name", def.ran_function_name);
  std::vector<std::string> names;
  for (const auto& style : def.ric_event_trigger_style_list) {
    names.push_back(style.ric_event_trigger_style_name.to_string());
  }
  for (const auto& style : def.ric_report_style_list) {
    names.push_back(style.ric_report_style_name.to_string());
  }
  for (const auto& style : def.ric_ctrl_style_list) {
    names.push_back(style.ric_ctrl_style_name.to_string());
    for (const auto& action : style.ric_ctrl_action_list) {
      names.push_back(action.ric_ctrl_action_name.to_string());
    }
  }
  EXPECT_FALSE(names.empty());
  for (const auto& name : names) {
    EXPECT_TRUE(is_printable_string(name)) << what << ": \"" << name << "\" is not a PrintableString";
  }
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

namespace {

/// E3 side of E2SM-DAPP without any dApp, which gives the smallest definition of the function.
class empty_e3_bridge final : public e2sm_dapp_e3_bridge
{
public:
  void                                   add_observer(e2sm_dapp_e3_observer& observer) override {}
  void                                   remove_observer(e2sm_dapp_e3_observer& observer) override {}
  std::vector<e2sm_dapp_e3_subscription> get_dapp_subscriptions() override { return {}; }
  void send_xapp_control(e2sm_dapp_e3_control control, control_completion on_complete) override {}
};

std::optional<size_t> advertised_vs_implemented_test::start_du_of_cells(unsigned nof_cells, ccc_mode mode)
{
  std::vector<ran_functions::slice_policy_cell> cells;
  odu::du_param_report                          report;
  for (unsigned i = 0; i != nof_cells; ++i) {
    ran_functions::slice_policy_cell cell;
    cell.nr_cgi   = {plmn_identity::test_value(), nr_cell_identity::create(6733824 + i).value()};
    cell.nof_prbs = 273;
    cell.configured.push_back({rrm_policy_member{plmn_identity::test_value(), s_nssai_t{slice_service_type{1}}},
                               rrm_policy_ratio_rb_limits{0, 273}});
    cells.push_back(cell);
    odu::du_cell_param_report& du_cell = report.cells.emplace_back();
    du_cell.nr_cgi                     = cell.nr_cgi;
    du_cell.state                      = odu::du_cell_param_report::state_t::active;
    du_cell.dl_carrier.carrier_bw      = bs_channel_bandwidth::MHz100;
    du_cell.ul_carrier.carrier_bw      = bs_channel_bandwidth::MHz100;
    du_cell.init_dl_bwp.crbs           = {0, 273};
    du_cell.init_ul_bwp.crbs           = {0, 273};
    du_cell.nof_rrm_policy_prbs        = 273;
    du_cell.rrm_policies.push_back(cell.configured[0]);
  }
  slice_policy->cell_list      = cells;
  cfg.e2sm_ccc_enabled         = mode != ccc_mode::disabled;
  cfg.e2sm_ccc_cell_structures = mode != ccc_mode::cell_structures_off;

  // The configuration provider, as the O-DU high creates it, which the DU manager notifies when the cell structures
  // are on.
  std::unique_ptr<e2sm_ccc_du_cfg_provider> provider;
  if (mode == ccc_mode::per_cell_structures or mode == ccc_mode::cell_structures_off) {
    provider = create_e2sm_ccc_du_cfg_provider(cfg, task_worker, slice_policy);
    EXPECT_NE(provider, nullptr);
    if (provider != nullptr and mode == ccc_mode::per_cell_structures) {
      provider->on_new_param_report(report);
      task_worker.run_pending_tasks();
    }
  }
  e2_client->last_tx_e2_pdu = {};
  auto collector            = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
  collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
  e2agent = create_e2_du_agent(cfg,
                               e2ap_dependencies{.e2_client                      = *e2_client,
                                                 .e2_metrics_var                 = du_metrics.get(),
                                                 .f1ap_ue_id_translator          = f1ap_ue_id_mapper.get(),
                                                 .du_configurator                = du_rc_param_configurator.get(),
                                                 .ccc_cfg_provider               = provider.get(),
                                                 .timers                         = factory,
                                                 .e2_exec                        = task_worker,
                                                 .node_component_config_provider = std::move(collector),
                                                 .logger                         = ocudulog::fetch_basic_logger("TEST"),
                                                 .dapp_e3_bridge                 = std::make_shared<empty_e3_bridge>(),
                                                 .llc_service                    = llc_service,
                                                 .slice_policy                   = slice_policy,
                                                 .kpm_core                       = kpm_core,
                                                 .rc_node_info = std::make_shared<e2sm_rc_node_info_source>()});
  task_worker.run_pending_tasks();
  e2agent->start();

  std::optional<size_t> length;
  const auto&           pdu = e2_client->last_tx_e2_pdu.pdu;
  if (pdu.type().value == asn1::e2ap::e2ap_pdu_c::types_opts::init_msg and
      pdu.init_msg().value.type().value == asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request) {
    EXPECT_EQ(pdu.init_msg().value.e2setup_request()->ran_functions_added.size(), mode == ccc_mode::disabled ? 4U : 5U);
    byte_buffer   packed;
    asn1::bit_ref bref(packed);
    EXPECT_EQ(asn1::pack(bref, pdu), asn1::OCUDUASN_SUCCESS);
    length = packed.length();
  }
  e2agent.reset();
  provider.reset();
  return length;
}

} // namespace

// The E2 Setup Request of a DU with E2SM-KPM, E2SM-RC, E2SM-CCC, E2SM-LLC and E2SM-DAPP, for 1 to 4 cells: with the
// per-cell E2SM-CCC definition of the configuration provider (ocudu!2153, the default), with the cell-level structures
// off (O-RRMPolicyRatio alone, upon change and periodically), with O-RRMPolicyRatio alone without a provider (the
// definition before ocudu!2153) and without E2SM-CCC. The connection of the test takes any length, so every request is
// measured. The SCTP gateways take a PDU of up to 65535 bytes (ocudu!2154); the E2 termination of the O-RAN SC Near-RT
// RIC up to release 6.0.8 reads a message into 8 KiB.
TEST_F(advertised_vs_implemented_test, du_e2_setup_request_size_for_one_to_four_cells)
{
  auto drain = std::make_shared<seams::seam_drain_worker>();
  llc::service_config llc_config;
  llc_config.slot_control = std::make_shared<llc::scripted_control_plane>();
  llc_config.seams        = drain;
  llc_config.cells.push_back({});
  llc_service           = llc::create_llc_service(std::move(llc_config));
  cfg.e2sm_llc_enabled  = true;
  cfg.e2sm_dapp_enabled = true;
  e2_client->max_length = std::numeric_limits<uint32_t>::max();

  for (unsigned nof_cells = 1; nof_cells != 5; ++nof_cells) {
    std::vector<size_t> sizes;
    for (ccc_mode mode : {ccc_mode::per_cell_structures,
                          ccc_mode::cell_structures_off,
                          ccc_mode::without_provider,
                          ccc_mode::disabled}) {
      std::optional<size_t> length = start_du_of_cells(nof_cells, mode);
      ASSERT_TRUE(length.has_value()) << nof_cells << " cells";
      sizes.push_back(*length);
    }
    fmt::print("E2_SETUP_SIZE cells={} ccc_per_cell={} ccc_cell_structures_off={} ccc_without_provider={} "
               "without_ccc={}\n",
               nof_cells,
               sizes[0],
               sizes[1],
               sizes[2],
               sizes[3]);
    // Up to three cells, the per-cell definition fits the limit of the SCTP gateways; with four it does not, and the
    // agent refuses to send it (du_e2_setup_request_over_the_sctp_limit_is_not_sent).
    EXPECT_EQ(sizes[0] <= SCTP_MAX_PDU_LENGTH, nof_cells <= 3) << nof_cells << " cells";
    // With the cell-level structures off, the request of up to four cells fits.
    EXPECT_LE(sizes[1], SCTP_MAX_PDU_LENGTH) << nof_cells << " cells";
    EXPECT_GT(sizes[0], sizes[1]);
    // The periodic trigger of O-RRMPolicyRatio adds to the definition before ocudu!2153, which had no provider.
    EXPECT_GE(sizes[1], sizes[2]);
    EXPECT_GT(sizes[2], sizes[3]);
  }
  llc_service.reset();
}

// An E2 Setup Request longer than the SCTP gateway takes is not sent: the agent logs an error that names the length,
// the limit and the remedy, and the E2 Setup fails, instead of the request being dropped by the gateway while the
// agent waits for an answer. Six cells with the per-cell definition exceed 65535 bytes; with the cell-level structures
// off they fit. Over DTLS (9100 bytes) one cell with the structures off fits, three do not.
TEST_F(advertised_vs_implemented_test, du_e2_setup_request_over_the_sctp_limit_is_not_sent)
{
  auto                drain = std::make_shared<seams::seam_drain_worker>();
  llc::service_config llc_config;
  llc_config.slot_control = std::make_shared<llc::scripted_control_plane>();
  llc_config.seams        = drain;
  llc_config.cells.push_back({});
  llc_service           = llc::create_llc_service(std::move(llc_config));
  cfg.e2sm_llc_enabled  = true;
  cfg.e2sm_dapp_enabled = true;

  ASSERT_EQ(e2_client->max_pdu_length(), SCTP_MAX_PDU_LENGTH);
  EXPECT_FALSE(start_du_of_cells(6, ccc_mode::per_cell_structures).has_value());
  std::optional<size_t> length = start_du_of_cells(6, ccc_mode::cell_structures_off);
  ASSERT_TRUE(length.has_value());
  EXPECT_LE(*length, SCTP_MAX_PDU_LENGTH);

  e2_client->max_length = SCTP_DTLS_MAX_PDU_LENGTH;
  EXPECT_FALSE(start_du_of_cells(1, ccc_mode::per_cell_structures).has_value());
  EXPECT_TRUE(start_du_of_cells(1, ccc_mode::cell_structures_off).has_value());
  EXPECT_FALSE(start_du_of_cells(3, ccc_mode::cell_structures_off).has_value());
  llc_service.reset();
}

// E2SM-KPM on a DU whose KPM core has the slot snapshots of the scheduler and, as in a gNB that runs the CU-UP in its
// process, the PDCP seams: it also advertises the measurements that the matrix lists with a source.
TEST_F(advertised_vs_implemented_test, du_with_the_slot_sources_advertises_their_measurements)
{
  kpm_function_core_config config;
  config.timers       = factory;
  config.slot_control = std::make_shared<llc::scripted_control_plane>();
  config.cells.push_back({});
  config.pdcp_seams = std::make_shared<seams::seam_drain_worker>();
  kpm_core = create_du_kpm_function_core(std::move(config));

  ran_function_map definitions = setup_request_of("du");
  ASSERT_EQ(definitions.count(e2sm_kpm_asn1_packer::oid), 1U);
  check_kpm("du", definitions.at(e2sm_kpm_asn1_packer::oid), true);
  unsigned nof_with_source = 0;
  for (const auto& item : feature_matrix::get().all()) {
    nof_with_source += item.second.source.empty() ? 0 : 1;
  }
  EXPECT_EQ(nof_with_source, 18U);
  e2agent.reset();
  kpm_core.reset();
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

// The CONTROL styles of E2SM-LLC are advertised when the node gives the Near-RT RIC the authority over its scheduler,
// and only then: the switch of the E2 agent and the one of the core.
TEST_F(advertised_vs_implemented_test, du_advertises_the_control_styles_of_e2sm_llc_only_with_the_authority)
{
  const auto control_styles = [this](bool core_authority, bool e2_authority) {
    auto                drain = std::make_shared<seams::seam_drain_worker>();
    llc::service_config config;
    config.slot_control    = std::make_shared<llc::scripted_control_plane>();
    config.seams           = drain;
    config.control.enabled = core_authority;
    config.cells.push_back({});
    llc_service                  = llc::create_llc_service(std::move(config));
    cfg.e2sm_llc_enabled         = true;
    cfg.e2sm_llc_control_enabled = e2_authority;

    ran_function_map                                   definitions = setup_request_of("du");
    asn1::e2sm_llc::e2sm_llc_ran_function_definition_s definition;
    EXPECT_EQ(definitions.count(e2sm_llc_asn1_packer::oid), 1U);
    asn1::cbit_ref bref(definitions.at(e2sm_llc_asn1_packer::oid));
    EXPECT_EQ(definition.unpack(bref), asn1::OCUDUASN_SUCCESS);
    // Whatever is advertised, the matrix says is served.
    check_llc("du", definitions.at(e2sm_llc_asn1_packer::oid));
    std::set<int64_t> styles;
    for (const auto& style : definition.ric_ctrl_style_list) {
      styles.insert(style.ric_ctrl_style_type);
    }
    e2agent.reset();
    llc_service.reset();
    return styles;
  };
  const feature_matrix& matrix = feature_matrix::get();
  std::set<int64_t>     served;
  for (int64_t style = 1; style != 3; ++style) {
    if (matrix.at(fmt::format("e2sm_llc.control_style.{}", style)).served()) {
      served.insert(style);
    }
  }
  EXPECT_FALSE(served.empty());
  EXPECT_EQ(control_styles(true, true), served) << "What the matrix says the node serves, the node advertises";
  EXPECT_TRUE(control_styles(true, false).empty());
  EXPECT_TRUE(control_styles(false, true).empty());
  EXPECT_TRUE(control_styles(false, false).empty());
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
  // The DU of a gNB that runs the CU-UP in its process: the 5QI and the S-NSSAI of its DRBs are on seam
  // bearer.identity.
  e2sm_kpm_du_meas_provider_impl du_provider(*f1ap_ue_id_mapper);
  du_provider.add_pdcp_source(std::make_unique<e2sm_kpm_l2_aggregator>(std::make_shared<seams::seam_drain_worker>()));
  e2sm_kpm_cu_cp_meas_provider_impl cu_cp_provider;
  e2sm_kpm_cu_up_meas_provider_impl cu_up_provider;

  for (const auto& type : test_cond_types) {
    const std::string id   = "e2sm_kpm.test_cond." + type.second;
    test_cond_info_s  cond = make_greater_than(type.first, 1);
    if (type.first == test_cond_type_c::types_opts::snssai) {
      // An S-NSSAI is equal or not: its value is the octets of the S-NSSAI.
      cond.test_expr                    = test_cond_expression_opts::equal;
      cond.test_value.set_value_oct_s() = byte_buffer::create({1, 0, 0, 1}).value();
    }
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

/// Fields of a measurement label as the matrix names them, with the item of the matrix that tracks each.
const std::vector<std::pair<std::string, std::string>> label_fields = {
    {"no_label", "no_label"},
    {"plmn", "plmn"},
    {"slice", "slice"},
    {"five_qi", "five_qi"},
    {"qfi", "qfi"},
    {"qci", "qci"},
    {"qci_max", "qci"},
    {"qci_min", "qci"},
    {"arp_max", "arp"},
    {"arp_min", "arp"},
    {"bitrate_range", "bitrate_range"},
    {"layer_mu_mimo", "layer_mu_mimo"},
    {"sum", "sum"},
    {"dist_bin_x", "dist_bin_x"},
    {"dist_bin_y", "dist_bin_yz"},
    {"dist_bin_z", "dist_bin_yz"},
    {"pre_label_override", "pre_label_override"},
    {"start_end_ind", "pre_label_override"},
    {"min", "min_max_avg"},
    {"max", "min_max_avg"},
    {"avg", "min_max_avg"},
    {"ssb_idx", "ssb_idx"},
    {"non_gob_bf_mode", "beam_modes"},
    {"mimo_mode", "beam_modes"},
};

/// Returns a measurement label with the given field, with a value that the DU of the test serves when it serves the
/// field. A distribution takes the first bin as well.
meas_label_s label_with(const std::string& field, bool distribution)
{
  meas_label_s label;
  if (field == "no_label") {
    label.no_label_present = true;
    label.no_label         = meas_label_s::no_label_opts::true_value;
    return label;
  }
  if (distribution or field == "dist_bin_x") {
    label.dist_bin_x_present = true;
    label.dist_bin_x         = 1;
  }
  if (field == "plmn") {
    label.plmn_id_present              = true;
    const std::array<uint8_t, 3> bytes = plmn_identity::test_value().to_bytes();
    std::copy(bytes.begin(), bytes.end(), label.plmn_id.begin());
  } else if (field == "slice") {
    label.slice_id_present = true;
    label.slice_id.sst.from_number(1);
  } else if (field == "five_qi") {
    label.five_qi_present = true;
    label.five_qi         = 9;
  } else if (field == "qfi") {
    label.qfi_present = true;
  } else if (field == "qci") {
    label.qci_present = true;
  } else if (field == "qci_max") {
    label.qc_imax_present = true;
  } else if (field == "qci_min") {
    label.qc_imin_present = true;
  } else if (field == "arp_max") {
    label.ar_pmax_present = true;
  } else if (field == "arp_min") {
    label.ar_pmin_present = true;
  } else if (field == "bitrate_range") {
    label.bitrate_range_present = true;
  } else if (field == "layer_mu_mimo") {
    label.layer_mu_mimo_present = true;
  } else if (field == "sum") {
    label.sum_present = true;
  } else if (field == "dist_bin_y") {
    label.dist_bin_y_present = true;
  } else if (field == "dist_bin_z") {
    label.dist_bin_z_present = true;
  } else if (field == "pre_label_override") {
    label.pre_label_override_present = true;
  } else if (field == "start_end_ind") {
    label.start_end_ind_present = true;
  } else if (field == "min") {
    label.min_present = true;
  } else if (field == "max") {
    label.max_present = true;
  } else if (field == "avg") {
    label.avg_present = true;
  } else if (field == "ssb_idx") {
    label.ssb_idx_present = true;
  } else if (field == "non_gob_bf_mode") {
    label.non_go_b_b_fmode_idx_present = true;
  } else if (field == "mimo_mode") {
    label.mimo_mode_idx_present = true;
  }
  return label;
}

// Each measurement that a node advertises is admitted, at each level, with the label fields that its row lists and
// with no other, on a DU with every source (the slot snapshots, and the seams of a CU-UP in its process) whose cells
// serve one PLMN, and on the CU-CP and the CU-UP. A label item of the matrix is implemented when a row lists it.
TEST_F(advertised_vs_implemented_test, du_admits_the_labels_that_the_matrix_lists)
{
  kpm_function_core_config config;
  config.timers       = factory;
  config.slot_control = std::make_shared<llc::scripted_control_plane>();
  kpm_cell_config cell;
  cell.plmn = plmn_identity::test_value();
  config.cells.push_back(cell);
  config.pdcp_seams = std::make_shared<seams::seam_drain_worker>();
  kpm_core          = create_du_kpm_function_core(std::move(config));
  e2sm_kpm_cu_cp_meas_provider_impl                                  cu_cp_provider;
  e2sm_kpm_cu_up_meas_provider_impl                                  cu_up_provider;
  const std::vector<std::pair<std::string, e2sm_kpm_meas_provider*>> nodes = {
      {"du", &kpm_core->meas_provider()}, {"cu-cp", &cu_cp_provider}, {"cu-up", &cu_up_provider}};

  const feature_matrix& matrix = feature_matrix::get();
  std::set<std::string> listed;
  unsigned              nof_checked = 0;
  for (const auto& [node, provider] : nodes) {
    for (const auto level : {E2_NODE_LEVEL, UE_LEVEL}) {
      for (const std::string& name : provider->get_supported_metric_names(level)) {
        const feature& entry = matrix.at("e2sm_kpm.meas." + name);
        // A provider lists a measurement at any level it serves: the row says at which ones it is advertised.
        if (not lists(entry.levels, level == E2_NODE_LEVEL ? "node" : "ue")) {
          continue;
        }
        const std::string& labels       = level == E2_NODE_LEVEL ? entry.node_labels : entry.ue_labels;
        const bool         distribution = lists(labels, "dist_bin_x");
        meas_type_c        type;
        type.set_meas_name().from_string(name);
        for (const auto& [field, item] : label_fields) {
          const bool expected = lists(labels, field);
          EXPECT_EQ(provider->is_metric_supported(type, label_with(field, distribution), level, false), expected)
              << node << " " << name << " at the " << (level == E2_NODE_LEVEL ? "node" : "UE") << " level, label "
              << field;
          if (expected) {
            listed.insert(item);
          }
          ++nof_checked;
        }
      }
    }
  }
  EXPECT_GT(nof_checked, 0U);
  for (const auto& [field, item] : label_fields) {
    const std::string id = "e2sm_kpm.label." + item;
    ASSERT_FALSE(matrix.at(id).status.empty()) << id;
    EXPECT_EQ(matrix.at(id).implemented(), listed.count(item) != 0) << id;
  }
  e2agent.reset();
  kpm_core.reset();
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
  // The mean UL CRC delays of the two UEs are 2.5 ms and 5 ms, over 1 and 3 UL CRCs.
  scheduler_cell_metrics cell   = make_sched_metrics({7, 7});
  cell.ue_metrics[0].ul_nof_ok  = 1;
  cell.ue_metrics[1].ul_nof_ok  = 2;
  cell.ue_metrics[1].ul_nof_nok = 1;
  provider.report_metrics(cell);

  meas_type_c meas_type;
  meas_type.set_meas_name().from_string("DRB.AirIfDelayUl");
  label_info_list_l labels(1);
  labels[0].meas_label.no_label_present = true;

  // E2 node level: the mean over the UL CRCs of the UEs (TS 28.552), in units of 0.1 ms: (2.5 + 3 * 5) / 4 ms.
  std::vector<meas_record_item_c> records;
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].type().value, meas_record_item_c::types_opts::real);
  EXPECT_FLOAT_EQ(records[0].real().value, 43.75F);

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

  // TS 28.552, Section 5.1.1.1.5: the mean over the reordered PDUs of all the UEs. A second UE with 6 PDUs of 3 ms
  // each: (4 + 18) ms over 8 PDUs.
  pdcp_metrics_container other{};
  other.ue_index               = 1;
  other.rx.reordering_counter  = 6;
  other.rx.reordering_delay_us = 18000;
  provider.report_metrics(other);
  records.clear();
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  EXPECT_FLOAT_EQ(records[0].real().value, 27.5F);

  // 50 SDUs delivered out of 100 data PDUs, in percent.
  records.clear();
  meas_type.set_meas_name().from_string("DRB.PacketSuccessRateUlgNBUu");
  ASSERT_TRUE(provider.get_meas_data(meas_type, labels, {}, std::nullopt, records));
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].type().value, meas_record_item_c::types_opts::integer);
  EXPECT_EQ(records[0].integer(), 50);
}

TEST(printable_string_test, the_alphabet_is_the_one_of_x680)
{
  EXPECT_TRUE(is_printable_string("Target Primary Cell ID"));
  EXPECT_TRUE(is_printable_string("A-Z a-z 0-9 '()+,-./:=?"));
  for (const char* name : {">CHOICE Target Cell", "a_b", "a;b", "a*b", "a@b", "a&b", "a\"b", "a<b", "a#b", "a%b"}) {
    EXPECT_FALSE(is_printable_string(name)) << name;
  }
}

// Every name of every RAN function definition that the DU, the CU-CP and the CU-UP advertise is a PrintableString.
TEST_F(advertised_vs_implemented_test, every_advertised_name_is_a_printable_string)
{
  const auto check_node = [this](const std::string& node) {
    for (const auto& [oid, packed] : setup_request_of(node)) {
      EXPECT_TRUE(is_printable_string(oid)) << node << ": OID " << oid;
      asn1::cbit_ref bref(packed);
      if (oid == e2sm_kpm_asn1_packer::oid) {
        e2sm_kpm_ra_nfunction_description_s definition;
        ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
        expect_printable_strings(node + " E2SM-KPM", definition);
      } else if (oid == e2sm_rc_asn1_packer::oid) {
        e2sm_rc_ran_function_definition_s definition;
        ASSERT_EQ(asn1::unpack(definition, bref), asn1::OCUDUASN_SUCCESS);
        expect_printable_strings(node + " E2SM-RC", definition);
      } else if (oid == e2sm_llc_asn1_packer::oid) {
        asn1::e2sm_llc::e2sm_llc_ran_function_definition_s definition;
        ASSERT_EQ(definition.unpack(bref), asn1::OCUDUASN_SUCCESS);
        expect_printable_strings(node + " E2SM-LLC", definition);
      } else {
        // E2SM-CCC is JSON: its names are JSON strings, not of an ASN.1 string type.
        EXPECT_EQ(oid, e2sm_ccc_asn1_packer::oid);
      }
    }
    e2agent.reset();
  };
  // The DU with every source: the slot snapshots and the seams of its KPM core, and E2SM-LLC with its control styles.
  kpm_function_core_config config;
  config.timers       = factory;
  config.slot_control = std::make_shared<llc::scripted_control_plane>();
  config.cells.push_back({});
  config.pdcp_seams         = std::make_shared<seams::seam_drain_worker>();
  kpm_core                  = create_du_kpm_function_core(std::move(config));
  auto                drain = std::make_shared<seams::seam_drain_worker>();
  llc::service_config llc_config;
  llc_config.slot_control    = std::make_shared<llc::scripted_control_plane>();
  llc_config.seams           = drain;
  llc_config.control.enabled = true;
  llc_config.cells.push_back({});
  llc_service                  = llc::create_llc_service(std::move(llc_config));
  cfg.e2sm_llc_enabled         = true;
  cfg.e2sm_llc_control_enabled = true;
  check_node("du");
  kpm_core.reset();
  llc_service.reset();
  check_node("cu-cp");
  check_node("cu-up");
}
