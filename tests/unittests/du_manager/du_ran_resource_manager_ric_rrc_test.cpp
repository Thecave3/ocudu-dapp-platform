// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief RRC configuration of a UE that a RIC chooses through the DU (E2SM-RC CONTROL style 2, actions 1, 2, 4, 5):
/// what the DU supports, what it refuses, and that the choices last over the updates that the gNB-CU requests.

#include "lib/du/du_high/du_manager/ran_resource_management/du_ran_resource_manager_impl.h"
#include "ocudu/asn1/rrc_nr/ue_cap.h"
#include "ocudu/asn1/rrc_nr/ul_dcch_msg_ies.h"
#include "ocudu/du/du_cell_config_helpers.h"
#include "ocudu/du/du_high/du_qos_config_helpers.h"
#include "ocudu/scheduler/config/cg_builder_params.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;

namespace {

/// UE-CapabilityRAT-ContainerList with an NR capability of the given features.
byte_buffer make_ue_cap_rat_list(bool long_drx, bool qam256, bool qam64lowse)
{
  asn1::rrc_nr::ue_nr_cap_s cap;
  cap.access_stratum_release.value = asn1::rrc_nr::access_stratum_release_opts::rel15;
  if (qam256) {
    cap.phy_params.phy_params_fr1_present                   = true;
    cap.phy_params.phy_params_fr1.pdsch_256_qam_fr1_present = true;
  }
  if (qam64lowse) {
    cap.phy_params.phy_params_frx_diff_present                         = true;
    cap.phy_params.phy_params_frx_diff.dl_64_qam_mcs_table_alt_present = true;
  }
  if (long_drx) {
    cap.mac_params_present                                    = true;
    cap.mac_params.mac_params_xdd_diff_present                = true;
    cap.mac_params.mac_params_xdd_diff.long_drx_cycle_present = true;
  }
  cap.pdcp_params.max_num_rohc_context_sessions.value =
      asn1::rrc_nr::pdcp_params_s::max_num_rohc_context_sessions_opts::cs2;
  cap.rf_params.supported_band_list_nr.resize(1);
  cap.rf_params.supported_band_list_nr[0].band_nr = 3;

  byte_buffer   packed_cap;
  asn1::bit_ref cap_writer{packed_cap};
  report_fatal_error_if_not(asn1::pack(cap_writer, cap) == asn1::OCUDUASN_SUCCESS, "Invalid capability");

  asn1::rrc_nr::ue_cap_rat_container_list_l list;
  list.resize(1);
  list[0].rat_type             = asn1::rrc_nr::rat_type_opts::nr;
  list[0].ue_cap_rat_container = std::move(packed_cap);
  byte_buffer   result;
  asn1::bit_ref writer{result};
  report_fatal_error_if_not(asn1::pack_dyn_seq_of(writer, list, 0, 8) == asn1::OCUDUASN_SUCCESS, "Invalid list");
  return result;
}

drx_config make_drx()
{
  drx_config drx;
  drx.long_cycle        = std::chrono::milliseconds{80};
  drx.long_start_offset = std::chrono::milliseconds{20};
  drx.on_duration_timer = std::chrono::milliseconds{10};
  drx.inactivity_timer  = std::chrono::milliseconds{20};
  drx.retx_timer_dl     = 8;
  drx.retx_timer_ul     = 8;
  return drx;
}

/// Default DU cell, with a configured grant for the UEs with DRBs when \c cg is set.
du_cell_config make_cell(bool cg)
{
  du_cell_config cell = config_helpers::make_default_du_cell_config();
  if (cg) {
    cell.ran.init_bwp.cg_cfg = cg_builder_params{};
  }
  return cell;
}

/// Request of the gNB-CU that sets up DRB1 with a non-GBR 5QI.
f1ap_ue_context_update_request make_drb_setup_request(du_ue_index_t ue_index)
{
  f1ap_ue_context_update_request req;
  req.ue_index = ue_index;
  req.srbs_to_setup.push_back(srb_id_t::srb1);
  f1ap_drb_to_setup& drb = req.drbs_to_setup.emplace_back();
  drb.drb_id             = drb_id_t::drb1;
  drb.mode               = rlc_mode::am;
  drb.pdcp_sn_len        = pdcp_sn_size::size12bits;
  drb.uluptnl_info_list.push_back(
      up_transport_layer_info{transport_layer_address::create_from_string("127.0.0.1"), int_to_gtpu_teid(1)});
  drb.qos_info.drb_qos.qos_desc = non_dyn_5qi_descriptor{uint_to_five_qi(9), {}, {}, {}};
  return req;
}

/// Whether the PCell of the given configuration has a configured grant.
bool has_cg(const du_ue_resource_config& cfg)
{
  const ue_cell_config& pcell = cfg.cell_group.cells.at(SERVING_PCELL_IDX);
  return pcell.serv_cell_cfg.ul_config.has_value() and pcell.serv_cell_cfg.ul_config->init_ul_bwp.cg_cfg.has_value() and
         pcell.bwps[0].ul.cg.has_value();
}

class du_ran_resource_manager_ric_rrc_test : public ::testing::Test
{
protected:
  du_ran_resource_manager_ric_rrc_test(bool cg_cell = false) :
    cell_cfg_list({make_cell(cg_cell)}),
    qos_cfg_list(config_helpers::make_default_du_qos_config_list(true, 1000)),
    res_mng(std::make_unique<du_ran_resource_manager_impl>(cell_cfg_list,
                                                           scheduler_expert_config{},
                                                           srb_cfg_list,
                                                           qos_cfg_list,
                                                           test_mode_cfg))
  {
    auto result = res_mng->create_ue_resource_configurator(ue_index, to_du_cell_index(0), true);
    report_fatal_error_if_not(result.has_value(), "UE creation failed");
    ue.emplace(std::move(result.value()));
  }

  /// Gives the UE SRB1 and the capabilities.
  void configure_ue(bool long_drx, bool qam256, bool qam64lowse)
  {
    f1ap_ue_context_update_request req;
    req.ue_index = ue_index;
    req.srbs_to_setup.push_back(srb_id_t::srb1);
    req.ue_cap_rat_list = make_ue_cap_rat_list(long_drx, qam256, qam64lowse);
    ASSERT_FALSE(ue->update(to_du_cell_index(0), req).failed());
  }

  sr_periodicity cell_sr_period() const { return res_mng->get_cell_rrm_config(to_du_cell_index(0)).pucch.sr_period; }

  const ue_cell_config& pcell() const { return (*ue)->cell_group.cells.at(SERVING_PCELL_IDX); }

  du_test_mode_config                           test_mode_cfg{};
  std::vector<du_cell_config>                   cell_cfg_list;
  std::map<srb_id_t, du_srb_config>             srb_cfg_list;
  std::map<five_qi_t, du_qos_config>            qos_cfg_list;
  std::unique_ptr<du_ran_resource_manager_impl> res_mng;
  const du_ue_index_t                           ue_index = to_du_ue_index(0);
  std::optional<ue_ran_resource_configurator>   ue;
};

/// Cell that gives a configured grant to the UEs with DRBs.
class du_ran_resource_manager_ric_rrc_cg_test : public du_ran_resource_manager_ric_rrc_test
{
protected:
  du_ran_resource_manager_ric_rrc_cg_test() : du_ran_resource_manager_ric_rrc_test(true) {}

  /// Gives the UE of the fixture DRB1, and with it the configured grant of the cell.
  void setup_drb()
  {
    ASSERT_FALSE(ue->update(to_du_cell_index(0), make_drb_setup_request(ue_index)).failed());
    ASSERT_TRUE(has_cg(**ue));
  }

  /// Releases the configured grant of the UE of the fixture through a RIC choice.
  void release_cg()
  {
    du_ue_ric_rrc_config ric;
    ric.configured_grant = false;
    ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
    ue->commit_ric_rrc_config();
    ASSERT_FALSE(has_cg(**ue));
  }

  /// Creates UEs with DRBs until the configured grants of the cell run out; returns the number of UEs that got one.
  unsigned fill_cg_pool()
  {
    unsigned nof_ues = 0;
    for (; next_ue_index != MAX_NOF_DU_UES; ++next_ue_index) {
      const du_ue_index_t idx    = to_du_ue_index(next_ue_index);
      auto                result = res_mng->create_ue_resource_configurator(idx, to_du_cell_index(0), true);
      if (not result.has_value()) {
        break;
      }
      others.push_back(std::move(result.value()));
      if (others.back().update(to_du_cell_index(0), make_drb_setup_request(idx)).failed()) {
        others.pop_back();
        ++next_ue_index;
        break;
      }
      ++nof_ues;
    }
    return nof_ues;
  }

  std::vector<ue_ran_resource_configurator> others;
  unsigned                                  next_ue_index = 1;
};

} // namespace

TEST_F(du_ran_resource_manager_ric_rrc_test, a_drx_that_the_ue_supports_is_prepared_and_applied_only_on_commit)
{
  configure_ue(true, false, false);
  const std::optional<drx_config> before = (*ue)->cell_group.mcg_cfg.drx_cfg;

  du_ue_ric_rrc_config ric;
  ric.drx.emplace(make_drx());
  expected<du_ue_resource_config, std::string> prepared = ue->prepare_ric_rrc_config(ric);
  ASSERT_TRUE(prepared.has_value()) << prepared.error();
  EXPECT_EQ(prepared->cell_group.mcg_cfg.drx_cfg, make_drx());
  // Not applied yet.
  EXPECT_EQ((*ue)->cell_group.mcg_cfg.drx_cfg, before);

  ue->commit_ric_rrc_config();
  EXPECT_EQ((*ue)->cell_group.mcg_cfg.drx_cfg, make_drx());
  EXPECT_TRUE((*ue)->ric_rrc_cfg.drx.has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_drx_is_refused_to_a_ue_without_the_long_drx_cycle)
{
  configure_ue(false, false, false);
  du_ue_ric_rrc_config ric;
  ric.drx.emplace(make_drx());
  expected<du_ue_resource_config, std::string> prepared = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(prepared.has_value());
  EXPECT_EQ(prepared.error(), "The UE does not support the long DRX cycle");
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_drx_out_of_the_value_sets_is_refused)
{
  configure_ue(true, false, false);
  drx_config drx        = make_drx();
  drx.long_start_offset = drx.long_cycle;
  du_ue_ric_rrc_config ric;
  ric.drx.emplace(drx);
  EXPECT_FALSE(ue->prepare_ric_rrc_config(ric).has_value());

  drx                   = make_drx();
  drx.on_duration_timer = std::chrono::milliseconds{7};
  ric.drx.emplace(drx);
  EXPECT_FALSE(ue->prepare_ric_rrc_config(ric).has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_drx_release_is_applied)
{
  configure_ue(true, false, false);
  du_ue_ric_rrc_config ric;
  ric.drx.emplace(make_drx());
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  ue->commit_ric_rrc_config();

  ric.drx.emplace(std::nullopt);
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  ue->commit_ric_rrc_config();
  EXPECT_FALSE((*ue)->cell_group.mcg_cfg.drx_cfg.has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_test, an_sr_period_must_be_a_multiple_of_the_one_of_the_cell)
{
  configure_ue(false, false, false);
  const unsigned cell_slots = sr_periodicity_to_slot(cell_sr_period());
  ASSERT_LT(cell_slots, 640U);

  // Twice the period of the cell: the SR occasions of the UE stay among the reserved ones.
  du_ue_ric_rrc_config ric;
  ric.sr_period                                         = static_cast<sr_periodicity>(cell_slots * 2);
  expected<du_ue_resource_config, std::string> prepared = ue->prepare_ric_rrc_config(ric);
  ASSERT_TRUE(prepared.has_value()) << prepared.error();
  EXPECT_EQ(prepared->cell_group.cells.at(SERVING_PCELL_IDX).rrm.pucch.sr_period, ric.sr_period);
  EXPECT_EQ(prepared->cell_group.cells.at(SERVING_PCELL_IDX).rrm.pucch.sr_offset, pcell().rrm.pucch.sr_offset);
  ue->commit_ric_rrc_config();
  EXPECT_EQ(pcell().rrm.pucch.sr_period, ric.sr_period);

  // A shorter period would take SR occasions that other UEs hold.
  if (cell_slots > 1) {
    ric.sr_period                                        = sr_periodicity::sl_1;
    expected<du_ue_resource_config, std::string> refused = ue->prepare_ric_rrc_config(ric);
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), "The SR period is not a multiple of the SR period of the cell");
  }

  // The period of the cell is the default of the UE.
  ric.sr_period = cell_sr_period();
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  ue->commit_ric_rrc_config();
  EXPECT_FALSE(pcell().rrm.pucch.sr_period.has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_cqi_table_needs_the_modulation_that_the_ue_supports)
{
  configure_ue(false, false, false);
  du_ue_ric_rrc_config ric;
  ric.mcs_table                                        = pdsch_mcs_table::qam256;
  expected<du_ue_resource_config, std::string> refused = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "The UE does not support 256QAM on PDSCH");
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_cqi_table_sets_the_mcs_table_and_lasts_over_gnb_cu_updates)
{
  configure_ue(false, true, true);
  du_ue_ric_rrc_config ric;
  ric.mcs_table = pdsch_mcs_table::qam64LowSe;
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  ue->commit_ric_rrc_config();
  ASSERT_TRUE(pcell().serv_cell_cfg.init_dl_bwp.pdsch_cfg.has_value());
  EXPECT_EQ(pcell().serv_cell_cfg.init_dl_bwp.pdsch_cfg->mcs_table, pdsch_mcs_table::qam64LowSe);
  ASSERT_TRUE(pcell().serv_cell_cfg.csi_meas_cfg.has_value());
  for (const auto& rep : pcell().serv_cell_cfg.csi_meas_cfg->csi_report_cfg_list) {
    EXPECT_EQ(rep.cqi_table, cqi_table_t::table3);
  }

  // An update that the gNB-CU requests, with the capabilities again, does not undo the choice of the RIC.
  f1ap_ue_context_update_request req;
  req.ue_index        = ue_index;
  req.ue_cap_rat_list = make_ue_cap_rat_list(false, true, true);
  ASSERT_FALSE(ue->update(to_du_cell_index(0), req).failed());
  EXPECT_EQ(pcell().serv_cell_cfg.init_dl_bwp.pdsch_cfg->mcs_table, pdsch_mcs_table::qam64LowSe);
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_configured_grant_needs_a_cell_that_configures_one)
{
  configure_ue(false, false, false);
  du_ue_ric_rrc_config ric;
  ric.configured_grant                                 = true;
  expected<du_ue_resource_config, std::string> refused = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "The cell has no configured grant");
}

TEST_F(du_ran_resource_manager_ric_rrc_test, one_preparation_at_a_time_and_a_discard_leaves_the_ue_unchanged)
{
  configure_ue(true, false, false);
  const std::optional<drx_config> before = (*ue)->cell_group.mcg_cfg.drx_cfg;
  du_ue_ric_rrc_config            ric;
  ric.drx.emplace(make_drx());
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  EXPECT_FALSE(ue->prepare_ric_rrc_config(ric).has_value());

  ue->discard_ric_rrc_config();
  EXPECT_EQ((*ue)->cell_group.mcg_cfg.drx_cfg, before);
  EXPECT_FALSE((*ue)->ric_rrc_cfg.drx.has_value());
  EXPECT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_ue_removed_with_a_pending_preparation_returns_its_resources)
{
  configure_ue(true, false, false);
  du_ue_ric_rrc_config ric;
  ric.drx.emplace(make_drx());
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  // The removal of the UE context releases the preparation without an assertion.
  ue.reset();
  auto result = res_mng->create_ue_resource_configurator(ue_index, to_du_cell_index(0), true);
  EXPECT_TRUE(result.has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_test, the_64qam_table_is_accepted_and_an_unsupported_table_is_refused)
{
  configure_ue(false, false, false);
  du_ue_ric_rrc_config ric;
  ric.mcs_table = pdsch_mcs_table::qam64;
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  ue->commit_ric_rrc_config();
  ASSERT_TRUE(pcell().serv_cell_cfg.init_dl_bwp.pdsch_cfg.has_value());
  EXPECT_EQ(pcell().serv_cell_cfg.init_dl_bwp.pdsch_cfg->mcs_table, pdsch_mcs_table::qam64);

  ric.mcs_table                                        = pdsch_mcs_table::qam64LowSe;
  expected<du_ue_resource_config, std::string> refused = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "The UE does not support the low-SE 64QAM table on PDSCH");

  // The DU serves no 1024QAM table, whatever the UE supports.
  ric.mcs_table = pdsch_mcs_table::qam1024;
  refused       = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "The MCS table is not supported");
  EXPECT_EQ(pcell().serv_cell_cfg.init_dl_bwp.pdsch_cfg->mcs_table, pdsch_mcs_table::qam64);
}

TEST_F(du_ran_resource_manager_ric_rrc_test, a_drx_that_the_ue_no_longer_supports_is_dropped_on_a_gnb_cu_update)
{
  configure_ue(true, false, false);
  du_ue_ric_rrc_config ric;
  ric.drx.emplace(make_drx());
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  ue->commit_ric_rrc_config();
  ASSERT_EQ((*ue)->cell_group.mcg_cfg.drx_cfg, make_drx());

  // The capabilities of a later update lack the long DRX cycle: the RIC choice goes, and with it the DRX.
  f1ap_ue_context_update_request req;
  req.ue_index        = ue_index;
  req.ue_cap_rat_list = make_ue_cap_rat_list(false, false, false);
  ASSERT_FALSE(ue->update(to_du_cell_index(0), req).failed());
  EXPECT_FALSE((*ue)->ric_rrc_cfg.drx.has_value());
  EXPECT_FALSE((*ue)->cell_group.mcg_cfg.drx_cfg.has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_cg_test, a_configured_grant_needs_a_drb)
{
  configure_ue(false, false, false);
  ASSERT_FALSE(has_cg(**ue));
  du_ue_ric_rrc_config ric;
  ric.configured_grant                                 = true;
  expected<du_ue_resource_config, std::string> refused = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "The UE has no DRB for a configured grant");
}

TEST_F(du_ran_resource_manager_ric_rrc_cg_test,
       a_configured_grant_release_applies_on_commit_and_lasts_over_gnb_cu_updates)
{
  setup_drb();
  du_ue_ric_rrc_config ric;
  ric.configured_grant                                  = false;
  expected<du_ue_resource_config, std::string> prepared = ue->prepare_ric_rrc_config(ric);
  ASSERT_TRUE(prepared.has_value()) << prepared.error();
  EXPECT_FALSE(has_cg(*prepared));
  EXPECT_FALSE(prepared->cell_group.pcg_cfg.cs_rnti.has_value());
  // Not applied yet.
  EXPECT_TRUE(has_cg(**ue));

  ue->commit_ric_rrc_config();
  EXPECT_FALSE(has_cg(**ue));
  EXPECT_EQ((*ue)->ric_rrc_cfg.configured_grant, false);

  // An update of the gNB-CU does not give the UE with DRBs its configured grant back.
  f1ap_ue_context_update_request req;
  req.ue_index = ue_index;
  ASSERT_FALSE(ue->update(to_du_cell_index(0), req).failed());
  EXPECT_FALSE(has_cg(**ue));
}

TEST_F(du_ran_resource_manager_ric_rrc_cg_test, a_configured_grant_is_reserved_at_preparation_and_given_on_commit)
{
  setup_drb();
  release_cg();

  du_ue_ric_rrc_config ric;
  ric.configured_grant                                  = true;
  expected<du_ue_resource_config, std::string> prepared = ue->prepare_ric_rrc_config(ric);
  ASSERT_TRUE(prepared.has_value()) << prepared.error();
  ASSERT_TRUE(has_cg(*prepared));
  EXPECT_FALSE(has_cg(**ue));

  ue->commit_ric_rrc_config();
  ASSERT_TRUE(has_cg(**ue));
  EXPECT_EQ(pcell().serv_cell_cfg.ul_config->init_ul_bwp.cg_cfg,
            prepared->cell_group.cells.at(SERVING_PCELL_IDX).serv_cell_cfg.ul_config->init_ul_bwp.cg_cfg);
  EXPECT_EQ(pcell().bwps[0].ul.cg, prepared->cell_group.cells.at(SERVING_PCELL_IDX).bwps[0].ul.cg);
}

TEST_F(du_ran_resource_manager_ric_rrc_cg_test, a_configured_grant_is_refused_when_the_cell_has_none_left)
{
  setup_drb();
  release_cg();
  // The configured grant that the UE gave back goes to another UE, with all the others of the cell.
  ASSERT_GT(fill_cg_pool(), 0U);

  du_ue_ric_rrc_config ric;
  ric.configured_grant                                 = true;
  expected<du_ue_resource_config, std::string> refused = ue->prepare_ric_rrc_config(ric);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error(), "No configured grant resources left in the cell");
  // A refused preparation is not pending.
  others.pop_back();
  EXPECT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
}

TEST_F(du_ran_resource_manager_ric_rrc_cg_test, a_discarded_preparation_returns_the_configured_grant_that_it_reserved)
{
  setup_drb();
  release_cg();
  const unsigned nof_ues = fill_cg_pool();
  ASSERT_GT(nof_ues, 0U);
  // One configured grant is free again.
  others.pop_back();

  du_ue_ric_rrc_config ric;
  ric.configured_grant = true;
  ASSERT_TRUE(ue->prepare_ric_rrc_config(ric).has_value());
  // The reservation holds the last one.
  EXPECT_EQ(fill_cg_pool(), 0U);

  ue->discard_ric_rrc_config();
  EXPECT_FALSE(has_cg(**ue));
  EXPECT_EQ(fill_cg_pool(), 1U);
}
