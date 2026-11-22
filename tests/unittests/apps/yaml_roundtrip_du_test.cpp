// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "apps/du/du_appconfig.h"
#include "apps/du/du_appconfig_cli11_schema.h"
#include "apps/du/du_appconfig_yaml_writer.h"
#include "apps/helpers/hal/hal_appconfig.h"
#include "apps/helpers/hal/hal_cli11_schema.h"
#include "apps/units/flexible_o_du/flexible_o_du_application_unit.h"
#include "apps/units/flexible_o_du/o_du_high/e2/o_du_high_e2_config.h"
#include "apps/units/flexible_o_du/o_du_high/e2/o_du_high_e2_config_cli11_schema.h"
#include "apps/units/flexible_o_du/o_du_high/e2/o_du_high_e2_config_translators.h"
#include "yaml_roundtrip_test_helpers.h"
#include "ocudu/support/config_parsers.h"
#include "CLI/CLI11.hpp"

#ifndef CONFIGS_DIR
#error "CONFIGS_DIR must be defined"
#endif

using namespace ocudu;
using namespace ocudu::yaml_roundtrip_test;

namespace {

YAML::Node load_and_emit(const std::string& yaml_text)
{
  temp_yaml_file tmp(yaml_text);

  CLI::App app("du yaml-roundtrip-test");
  app.config_formatter(create_yaml_config_parser());
  app.allow_config_extras(CLI::config_extras_mode::error);
  std::string cfg_path;
  app.set_config("-c,", cfg_path, "Read config from file", false);

  du_appconfig du_cfg;
  configure_cli11_with_du_appconfig_schema(app, du_cfg);

  auto o_du = create_flexible_o_du_application_unit("du");
  o_du->on_parsing_configuration_registration(app);

  app.callback([&]() { o_du->on_configuration_parameters_autoderivation(app); });

  std::vector<const char*> argv = {"du", "-c", tmp.path().c_str()};
  app.parse(static_cast<int>(argv.size()), argv.data());

  YAML::Node node;
  fill_du_appconfig_in_yaml_schema(node, du_cfg);
  o_du->dump_config(node);
  return node;
}

YAML::Node emit_defaults()
{
  du_appconfig du_cfg;
  auto         o_du = create_flexible_o_du_application_unit("du");
  YAML::Node   node;
  fill_du_appconfig_in_yaml_schema(node, du_cfg);
  o_du->dump_config(node);
  return node;
}

const std::string CONFIGS = CONFIGS_DIR;

class du_example_config_test : public ::testing::TestWithParam<std::string>
{};

TEST_P(du_example_config_test, roundtrip)
{
  const std::string& name = GetParam();
  assert_roundtrip(read_file(CONFIGS + "/" + name), &load_and_emit, name);
}

INSTANTIATE_TEST_SUITE_P(,
                         du_example_config_test,
                         ::testing::Values("du_rf_b200_tdd_n78_20mhz.yml", "du_f1u_multiple_sockets.yml"));

TEST(du_default_config_test, roundtrip)
{
  YAML::Node a = emit_defaults();
  assert_roundtrip(YAML::Dump(a), &load_and_emit, "du defaults");
}

TEST(du_hal_config_test, enable_pdump_init_defaults_to_false)
{
  hal_appconfig cfg;
  EXPECT_FALSE(cfg.enable_pdump_init);
}

TEST(du_hal_config_test, enable_pdump_init_can_be_enabled_from_cli)
{
  CLI::App      app("hal pdump-cli-test");
  hal_appconfig cfg;
  configure_cli11_with_hal_appconfig_schema(app, cfg);

  std::vector<const char*> argv = {"pdump-test", "hal", "--enable_pdump_init=true"};
  app.parse(static_cast<int>(argv.size()), argv.data());

  EXPECT_TRUE(cfg.enable_pdump_init);
}

TEST(du_hal_config_test, enable_pdump_init_can_be_enabled_from_config_file)
{
  temp_yaml_file tmp("hal:\n  enable_pdump_init: true\n");

  CLI::App app("hal pdump-config-file-test");
  app.config_formatter(create_yaml_config_parser());
  app.allow_config_extras(CLI::config_extras_mode::error);
  std::string cfg_path;
  app.set_config("-c,", cfg_path, "Read config from file", false);

  hal_appconfig hal_cfg;
  configure_cli11_with_hal_appconfig_schema(app, hal_cfg);

  std::vector<const char*> argv = {"pdump-test", "-c", tmp.path().c_str()};
  app.parse(static_cast<int>(argv.size()), argv.data());

  EXPECT_TRUE(hal_cfg.enable_pdump_init);
}

/// The ETWS and CMAS blocks are the only way to provision a cell for a warning, so a dumped configuration that leaves
/// them out cannot be fed back to the application.
TEST(du_pws_config_test, roundtrip)
{
  YAML::Node cfg = YAML::Load(read_file(CONFIGS + "/du_rf_b200_tdd_n78_20mhz.yml"));

  YAML::Node sib                            = cfg["cell_cfg"]["sib"];
  sib["etws"]["si_period"]                  = 32;
  sib["etws"]["test"]["message_id"]         = 4353;
  sib["etws"]["test"]["serial_num"]         = 12288;
  sib["etws"]["test"]["warning_type"]       = 2432;
  sib["etws"]["test"]["data_coding_scheme"] = 1;
  sib["etws"]["test"]["warning_message"]    = "An ETWS warning";
  sib["cmas"]["si_period"]                  = 128;

  assert_roundtrip(YAML::Dump(cfg), &load_and_emit, "du pws");
}

TEST(du_multiple_ssb_beams_config_test, roundtrip)
{
  // Band n78 with 30kHz SSB SCS gives L_max 8, so SSB indexes 0 to 7 are valid.
  const std::string yaml_text = read_file(CONFIGS + "/du_rf_b200_tdd_n78_20mhz.yml");

  YAML::Node node = YAML::Load(yaml_text);
  YAML::Node ref_beams;
  YAML::Node ssb_beams;
  // The four antenna cell defines four panels of one element, so each beam selects a panel.
  for (unsigned i_panel : {0U, 1U, 3U}) {
    YAML::Node cell_beam_node;
    cell_beam_node["ref_beam_id"] = i_panel;
    cell_beam_node["i_panel"]     = i_panel;
    cell_beam_node["i_pol"]       = 0;
    cell_beam_node["i_beam_dim1"] = 0;
    cell_beam_node["i_beam_dim2"] = 0;
    ref_beams.push_back(cell_beam_node);

    YAML::Node ssb_beam_node;
    ssb_beam_node["ssb_index"]   = i_panel;
    ssb_beam_node["ref_beam_id"] = i_panel;
    ssb_beams.push_back(ssb_beam_node);
  }
  node["cell_cfg"]["ssb"]["beams"]    = ssb_beams;
  node["cell_cfg"]["ref_beams"]       = ref_beams;
  node["cell_cfg"]["nof_antennas_dl"] = 4;

  assert_roundtrip(YAML::Dump(node), &load_and_emit, "du multiple SSB beams");
}
#ifdef OCUDU_FLEXIBLE_DU_DAPP
TEST(du_dapp_config_test, roundtrip)
{
  std::string config = read_file(CONFIGS + "/du_rf_b200_tdd_n78_20mhz.yml");
  config += "\ndapp:\n  catalog_root: ";
  config += CONFIGS;
  config += "\n"
            "  native_preflight_helper: /bin/true\n"
            "  max_transactions: 2048\n"
            "  max_queued_jobs: 32\n"
            "  max_retained_jobs: 256\n"
            "  max_scheduler_ul_prbs_avoided: 17\n";
  assert_roundtrip(config, &load_and_emit, "du dApp configuration");
}
#endif

// e2.e2sm_ccc_cell_structures: true by default, false from the YAML file and from the command line, and handed to
// the E2 agent of the DU.
TEST(du_e2_config_test, e2sm_ccc_cell_structures_defaults_to_true_and_parses_false)
{
  ASSERT_TRUE(emit_defaults()["e2"]["e2sm_ccc_cell_structures"].as<bool>());
  ASSERT_TRUE(o_du_high_e2_config{}.base_cfg.e2sm_ccc_cell_structures);

  std::string config = read_file(CONFIGS + "/du_rf_b200_tdd_n78_20mhz.yml");
  config += "\ne2:\n  enable_du_e2: true\n  e2sm_ccc_enabled: true\n  e2sm_ccc_cell_structures: false\n";
  const YAML::Node node = load_and_emit(config);
  ASSERT_FALSE(node["e2"]["e2sm_ccc_cell_structures"].as<bool>());
  assert_roundtrip(config, &load_and_emit, "du E2SM-CCC without the cell-level structures");

  for (const char* value : {"false", "true"}) {
    CLI::App            app("du e2 cli test");
    o_du_high_e2_config e2_cfg;
    configure_cli11_with_o_du_high_e2_config_schema(app, e2_cfg);
    std::vector<const char*> argv = {"du", "e2", "--e2sm_ccc_cell_structures", value};
    app.parse(static_cast<int>(argv.size()), argv.data());
    const bool expected = std::string(value) == "true";
    ASSERT_EQ(e2_cfg.base_cfg.e2sm_ccc_cell_structures, expected) << value;
    ASSERT_EQ(generate_e2_config(e2_cfg, gnb_id_t{411, 22}, "00101", std::nullopt).e2sm_ccc_cell_structures, expected)
        << value;
  }
}

// e2.functions, e2.e2sm_kpm_advertise_bin_ranges and their counterparts of e2.rics: parsed, written back and handed
// to the E2 agent as the offer of each Near-RT RIC.
TEST(du_e2_config_test, functions_and_kpm_bins_are_offered_per_ric)
{
  ASSERT_TRUE(emit_defaults()["e2"]["e2sm_kpm_advertise_bin_ranges"].as<bool>());
  ASSERT_FALSE(emit_defaults()["e2"]["functions"].IsDefined());

  std::string config = read_file(CONFIGS + "/du_rf_b200_tdd_n78_20mhz.yml");
  config += "\ne2:\n  enable_du_e2: true\n  e2sm_kpm_enabled: true\n  e2sm_ccc_enabled: true\n"
            "  e2sm_ccc_cell_structures: false\n  e2sm_kpm_advertise_bin_ranges: false\n  functions: [kpm, ccc]\n"
            "  rics:\n"
            "    - {addrs: [192.0.2.10], port: 36421, functions: [kpm, 77], e2sm_kpm_advertise_bin_ranges: true}\n"
            "    - {addrs: [192.0.2.11], port: 36421, e2sm_ccc_cell_structures: true}\n";
  const YAML::Node node = load_and_emit(config);
  ASSERT_FALSE(node["e2"]["e2sm_kpm_advertise_bin_ranges"].as<bool>());
  ASSERT_EQ(node["e2"]["functions"].as<std::vector<std::string>>(), (std::vector<std::string>{"kpm", "ccc"}));
  ASSERT_EQ(node["e2"]["rics"][0]["functions"].as<std::vector<std::string>>(), (std::vector<std::string>{"kpm", "77"}));
  ASSERT_TRUE(node["e2"]["rics"][1]["e2sm_ccc_cell_structures"].as<bool>());
  assert_roundtrip(config, &load_and_emit, "du E2 functions per RIC");

  CLI::App            app("du e2 cli test");
  o_du_high_e2_config e2_cfg;
  configure_cli11_with_o_du_high_e2_config_schema(app, e2_cfg);
  std::vector<const char*> argv = {"du",
                                   "e2",
                                   "--e2sm_ccc_enabled",
                                   "true",
                                   "--e2sm_ccc_cell_structures",
                                   "false",
                                   "--e2sm_kpm_advertise_bin_ranges",
                                   "false",
                                   "--functions",
                                   "kpm",
                                   "--functions",
                                   "ccc"};
  app.parse(static_cast<int>(argv.size()), argv.data());
  e2_cfg.base_cfg.rics.push_back({{"192.0.2.10"}, 36421, {}, {}, {"kpm", "77"}, std::nullopt, true});
  e2_cfg.base_cfg.rics.push_back({{"192.0.2.11"}, 36421, {}, {}, {}, true, std::nullopt});
  const e2ap_config out = generate_e2_config(e2_cfg, gnb_id_t{411, 22}, "00101", std::nullopt);
  ASSERT_FALSE(out.e2sm_kpm_advertise_bin_ranges);
  ASSERT_EQ(out.ric_offers.size(), 2U);
  ASSERT_EQ(out.ric_offers[0].functions, (std::vector<std::string>{"kpm", "77"}));
  ASSERT_EQ(out.ric_offers[0].e2sm_kpm_advertise_bin_ranges, true);
  ASSERT_EQ(out.ric_offers[0].e2sm_ccc_cell_structures, false);
  // A RIC without a list takes that of e2.functions.
  ASSERT_EQ(out.ric_offers[1].functions, (std::vector<std::string>{"kpm", "ccc"}));
  ASSERT_EQ(out.ric_offers[1].e2sm_kpm_advertise_bin_ranges, false);
  ASSERT_EQ(out.ric_offers[1].e2sm_ccc_cell_structures, true);
  // The node holds the cell-level structures of E2SM-CCC for RIC 1.
  ASSERT_TRUE(out.e2sm_ccc_cell_structures);

  // One RIC: e2.functions is its offer.
  e2_cfg.base_cfg.rics.clear();
  const e2ap_config single = generate_e2_config(e2_cfg, gnb_id_t{411, 22}, "00101", std::nullopt);
  ASSERT_TRUE(single.ric_offers.empty());
  ASSERT_EQ(single.ric_offer.functions, (std::vector<std::string>{"kpm", "ccc"}));
  ASSERT_EQ(single.ric_offer.e2sm_kpm_advertise_bin_ranges, false);
  ASSERT_FALSE(single.e2sm_ccc_cell_structures);

  // A token that names no RAN function is refused.
  CLI::App            bad_app("du e2 cli test");
  o_du_high_e2_config bad_cfg;
  configure_cli11_with_o_du_high_e2_config_schema(bad_app, bad_cfg);
  std::vector<const char*> bad_argv = {"du", "e2", "--functions", "kmp"};
  ASSERT_THROW(bad_app.parse(static_cast<int>(bad_argv.size()), bad_argv.data()), CLI::ValidationError);
}

} // namespace
