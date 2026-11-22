// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Change of the RRC configuration of a UE that a RIC requests, through the gNB-DU initiated UE Context
/// Modification of TS 38.473, Section 8.3.5.

#include "du_manager_procedure_test_helpers.h"
#include "lib/du/du_high/du_manager/procedures/du_ue_rrc_config_change_procedure.h"
#include "ocudu/asn1/rrc_nr/cell_group_config.h"
#include "ocudu/du/du_cell_config_helpers.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;

namespace {

class du_ue_rrc_config_change_test : public du_manager_proc_tester, public ::testing::Test
{
protected:
  du_ue_rrc_config_change_test() :
    du_manager_proc_tester(std::vector<du_cell_config>{config_helpers::make_default_du_cell_config()})
  {
    test_ue = &create_ue(to_du_ue_index(3));
    mac.last_ue_reconf_msg.reset();
    // The MAC answers its next reconfiguration at once, unless a test holds it.
    mac.wait_ue_reconf.result = mac_ue_reconfiguration_response{test_ue->ue_index, true};
    mac.wait_ue_reconf.ready_ev.set();
  }

  void start(const du_ue_rrc_config_change_request& req)
  {
    proc = launch_async<du_ue_rrc_config_change_procedure>(req, ue_mng, cell_mng, params);
    launcher.emplace(proc);
  }

  std::optional<du_ue_rrc_config_change_response> result() const
  {
    return launcher->ready() ? std::optional<du_ue_rrc_config_change_response>{launcher->get()} : std::nullopt;
  }

  void answer_from_cu(f1ap_ue_context_modification_confirm::outcome_type outcome)
  {
    f1ap.wait_ue_mod.result.outcome = outcome;
    f1ap.wait_ue_mod.result.success = outcome == f1ap_ue_context_modification_confirm::outcome_type::confirmed;
    f1ap.wait_ue_mod.ready_ev.set();
  }

  du_ue_rrc_config_change_request drx_request() const
  {
    drx_config drx;
    drx.long_cycle        = std::chrono::milliseconds{80};
    drx.long_start_offset = std::chrono::milliseconds{10};
    drx.on_duration_timer = std::chrono::milliseconds{10};
    drx.inactivity_timer  = std::chrono::milliseconds{20};
    drx.retx_timer_dl     = 8;
    drx.retx_timer_ul     = 8;
    du_ue_rrc_config_change_request req;
    req.ue_id = test_ue->f1ap_ue_id;
    req.drx.emplace(drx);
    return req;
  }

  /// Decodes the CellGroupConfig of the UE CONTEXT MODIFICATION REQUIRED.
  asn1::rrc_nr::cell_group_cfg_s sent_cell_group() const
  {
    asn1::rrc_nr::cell_group_cfg_s cg;
    asn1::cbit_ref                 bref{f1ap.last_ue_mod_required->cell_group_cfg};
    EXPECT_EQ(asn1::unpack(cg, bref), asn1::OCUDUASN_SUCCESS);
    return cg;
  }

  du_ue*                                                              test_ue = nullptr;
  async_task<du_ue_rrc_config_change_response>                        proc;
  std::optional<lazy_task_launcher<du_ue_rrc_config_change_response>> launcher;
};

using result_type  = du_ue_rrc_config_change_response::result_type;
using outcome_type = f1ap_ue_context_modification_confirm::outcome_type;

} // namespace

TEST_F(du_ue_rrc_config_change_test, the_change_goes_to_the_gnb_cu_and_reaches_the_scheduler_only_after_the_confirm)
{
  start(drx_request());

  // The DU asks the gNB-CU to reconfigure the UE with the changed CellGroupConfig.
  ASSERT_TRUE(f1ap.last_ue_mod_required.has_value());
  EXPECT_EQ(f1ap.last_ue_mod_required->ue_index, test_ue->ue_index);
  EXPECT_EQ(f1ap.last_ue_mod_required->cause, f1ap_ue_context_modification_required::cause_type::om_intervention);
  asn1::rrc_nr::cell_group_cfg_s cg = sent_cell_group();
  ASSERT_TRUE(cg.mac_cell_group_cfg_present);
  ASSERT_TRUE(cg.mac_cell_group_cfg.drx_cfg_present);
  ASSERT_TRUE(cg.mac_cell_group_cfg.drx_cfg.is_setup());
  EXPECT_EQ(std::string{cg.mac_cell_group_cfg.drx_cfg.setup().drx_long_cycle_start_offset.type().to_string()}, "ms80");
  EXPECT_EQ(cg.mac_cell_group_cfg.drx_cfg.setup().drx_long_cycle_start_offset.ms80(), 10);

  // The UE does not have the configuration yet: neither the MAC nor the stored configuration changed.
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_FALSE(test_ue->resources->cell_group.mcg_cfg.drx_cfg.has_value());
  EXPECT_FALSE(result().has_value());

  // The gNB-CU confirms once the UE completed the RRC Reconfiguration.
  answer_from_cu(outcome_type::confirmed);

  ASSERT_TRUE(mac.last_ue_reconf_msg.has_value());
  EXPECT_EQ(mac.last_ue_reconf_msg->ue_index, test_ue->ue_index);
  EXPECT_EQ(mac.last_ue_reconf_msg->sched_cfg.cause, sched_ue_config_request::causes::not_rrc_proc)
      << "The UE applies the configuration already: the scheduler takes it without the fallback of an RRC procedure";
  ASSERT_TRUE(mac.last_ue_reconf_msg->sched_cfg.drx_cfg.has_value());
  EXPECT_EQ(*mac.last_ue_reconf_msg->sched_cfg.drx_cfg, **drx_request().drx);
  EXPECT_EQ(test_ue->resources->cell_group.mcg_cfg.drx_cfg, **drx_request().drx);
  EXPECT_EQ(cell_res_alloc.nof_ric_commits, 1U);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
}

TEST_F(du_ue_rrc_config_change_test, a_refused_change_leaves_the_ue_and_the_scheduler_unchanged)
{
  start(drx_request());
  ASSERT_TRUE(f1ap.last_ue_mod_required.has_value());

  answer_from_cu(outcome_type::refused);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::cu_refused);
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_FALSE(test_ue->resources->cell_group.mcg_cfg.drx_cfg.has_value());
  EXPECT_EQ(cell_res_alloc.nof_ric_discards, 1U);
  EXPECT_EQ(cell_res_alloc.nof_ric_commits, 0U);
  EXPECT_FALSE(test_ue->ric_rrc_change_running);
}

TEST_F(du_ue_rrc_config_change_test, a_change_without_an_answer_of_the_gnb_cu_is_reported_as_a_timeout)
{
  start(drx_request());
  answer_from_cu(outcome_type::timeout);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::cu_timeout);
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_EQ(cell_res_alloc.nof_ric_discards, 1U);
}

TEST_F(du_ue_rrc_config_change_test, the_task_loop_of_the_ue_stays_free_while_the_gnb_cu_answers)
{
  start(drx_request());
  ASSERT_FALSE(result().has_value());

  // A UE Context Modification that the gNB-CU starts meanwhile runs in the task loop of the UE.
  bool ran = false;
  ue_mng.schedule_async_task(test_ue->ue_index, launch_async([&ran](coro_context<async_task<void>>& ctx) {
                               CORO_BEGIN(ctx);
                               ran = true;
                               CORO_RETURN();
                             }));
  EXPECT_TRUE(ran);
  EXPECT_FALSE(result().has_value());

  answer_from_cu(outcome_type::confirmed);
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
}

TEST_F(du_ue_rrc_config_change_test, the_scheduler_takes_the_change_after_the_procedures_that_run_in_the_ue_loop)
{
  start(drx_request());

  // A procedure of the UE holds the task loop when the gNB-CU confirms.
  manual_event_flag other_done;
  ue_mng.schedule_async_task(test_ue->ue_index, launch_async([&other_done](coro_context<async_task<void>>& ctx) {
                               CORO_BEGIN(ctx);
                               CORO_AWAIT(other_done);
                               CORO_RETURN();
                             }));
  answer_from_cu(outcome_type::confirmed);
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_FALSE(result().has_value());

  other_done.set();
  ASSERT_TRUE(mac.last_ue_reconf_msg.has_value());
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
}

TEST_F(du_ue_rrc_config_change_test, one_change_at_a_time_per_ue)
{
  start(drx_request());
  ASSERT_FALSE(result().has_value());

  async_task<du_ue_rrc_config_change_response> second =
      launch_async<du_ue_rrc_config_change_procedure>(drx_request(), ue_mng, cell_mng, params);
  lazy_task_launcher<du_ue_rrc_config_change_response> second_launcher(second);
  ASSERT_TRUE(second_launcher.ready());
  EXPECT_EQ(second_launcher.get().result, result_type::busy);

  answer_from_cu(outcome_type::confirmed);
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
}

TEST_F(du_ue_rrc_config_change_test, an_unknown_ue_is_reported_and_nothing_is_signalled)
{
  du_ue_rrc_config_change_request req = drx_request();
  req.ue_id                           = int_to_gnb_du_ue_f1ap_id(999);
  start(req);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::ue_not_found);
  EXPECT_FALSE(f1ap.last_ue_mod_required.has_value());
}

TEST_F(du_ue_rrc_config_change_test, a_change_that_the_du_cannot_apply_is_refused_before_any_signalling)
{
  cell_res_alloc.next_ric_prepare_error = "The UE does not support the long DRX cycle";
  start(drx_request());

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::not_supported);
  EXPECT_EQ(result()->detail, "The UE does not support the long DRX cycle");
  EXPECT_FALSE(f1ap.last_ue_mod_required.has_value());
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
}

TEST_F(du_ue_rrc_config_change_test, a_change_to_the_configuration_that_the_ue_has_is_not_signalled)
{
  // The UE has no DRX: releasing it changes nothing.
  du_ue_rrc_config_change_request req;
  req.ue_id = test_ue->f1ap_ue_id;
  req.drx.emplace(std::nullopt);
  start(req);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
  EXPECT_FALSE(f1ap.last_ue_mod_required.has_value());
  EXPECT_FALSE(test_ue->ric_rrc_change_running);
}

TEST_F(du_ue_rrc_config_change_test, an_sr_period_change_is_signalled_as_the_period_of_the_sr_resource)
{
  du_ue_rrc_config_change_request req;
  req.ue_id     = test_ue->f1ap_ue_id;
  req.sr_period = sr_periodicity::sl_80;
  start(req);

  ASSERT_TRUE(f1ap.last_ue_mod_required.has_value());
  asn1::rrc_nr::cell_group_cfg_s cg = sent_cell_group();
  ASSERT_TRUE(cg.sp_cell_cfg.sp_cell_cfg_ded.ul_cfg_present);
  const auto& ul_bwp = cg.sp_cell_cfg.sp_cell_cfg_ded.ul_cfg.init_ul_bwp;
  ASSERT_TRUE(ul_bwp.pucch_cfg_present);
  const auto& pucch = ul_bwp.pucch_cfg.setup();
  ASSERT_EQ(pucch.sched_request_res_to_add_mod_list.size(), 1U);
  ASSERT_TRUE(pucch.sched_request_res_to_add_mod_list[0].periodicity_and_offset_present);
  EXPECT_EQ(std::string{pucch.sched_request_res_to_add_mod_list[0].periodicity_and_offset.type().to_string()}, "sl80");

  answer_from_cu(outcome_type::confirmed);
  ASSERT_TRUE(mac.last_ue_reconf_msg.has_value());
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
}

TEST_F(du_ue_rrc_config_change_test, a_request_without_a_choice_is_refused_before_any_signalling)
{
  du_ue_rrc_config_change_request req;
  req.ue_id = test_ue->f1ap_ue_id;
  start(req);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::not_supported);
  EXPECT_EQ(result()->detail, "The request changes nothing");
  EXPECT_FALSE(f1ap.last_ue_mod_required.has_value());
  EXPECT_FALSE(test_ue->ric_rrc_change_running);
}

TEST_F(du_ue_rrc_config_change_test, a_reestablishing_ue_is_reported_busy)
{
  test_ue->reestablished_cfg_pending = std::make_unique<du_ue_resource_config>();
  start(drx_request());

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::busy);
  EXPECT_EQ(result()->detail, "The UE is reestablishing");
  EXPECT_FALSE(f1ap.last_ue_mod_required.has_value());
  EXPECT_TRUE(cell_res_alloc.ric_prepared.empty());
}

TEST_F(du_ue_rrc_config_change_test, a_preparation_without_resources_left_is_reported_as_unavailable_resources)
{
  cell_res_alloc.next_ric_prepare_error = "No configured grant resources left in the cell";
  du_ue_rrc_config_change_request req;
  req.ue_id            = test_ue->f1ap_ue_id;
  req.configured_grant = true;
  start(req);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::resources_unavailable);
  EXPECT_EQ(result()->detail, "No configured grant resources left in the cell");
  EXPECT_FALSE(f1ap.last_ue_mod_required.has_value());
}

TEST_F(du_ue_rrc_config_change_test, a_modification_that_the_f1ap_cannot_start_is_reported_busy)
{
  start(drx_request());
  answer_from_cu(outcome_type::not_started);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::busy);
  EXPECT_EQ(result()->detail, "The UE Context Modification could not be started");
  EXPECT_EQ(cell_res_alloc.nof_ric_discards, 1U);
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_FALSE(test_ue->ric_rrc_change_running);
}

TEST_F(du_ue_rrc_config_change_test, a_configuration_that_the_mac_refuses_is_reported_as_unavailable_resources)
{
  mac.wait_ue_reconf.result = mac_ue_reconfiguration_response{test_ue->ue_index, false};
  start(drx_request());
  answer_from_cu(outcome_type::confirmed);

  ASSERT_TRUE(mac.last_ue_reconf_msg.has_value());
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::resources_unavailable);
  EXPECT_EQ(result()->detail, "The MAC did not take the configuration");
  EXPECT_FALSE(test_ue->ric_rrc_change_running);
}

TEST_F(du_ue_rrc_config_change_test, the_cs_rnti_that_the_mac_allocates_is_stored_with_the_configured_grant)
{
  mac_ue_reconfiguration_response mac_resp{test_ue->ue_index, true};
  mac_resp.cs_rnti_allocated = to_rnti(0x4601);
  mac.wait_ue_reconf.result  = mac_resp;
  du_ue_rrc_config_change_request req;
  req.ue_id     = test_ue->f1ap_ue_id;
  req.sr_period = sr_periodicity::sl_80;
  start(req);
  answer_from_cu(outcome_type::confirmed);

  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
  EXPECT_EQ(test_ue->resources->cell_group.pcg_cfg.cs_rnti, to_rnti(0x4601));

  // A later change that the MAC applies without a CS-RNTI clears it.
  mac.wait_ue_reconf.result = mac_ue_reconfiguration_response{test_ue->ue_index, true};
  req.sr_period             = sr_periodicity::sl_160;
  start(req);
  answer_from_cu(outcome_type::confirmed);
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::applied);
  EXPECT_FALSE(test_ue->resources->cell_group.pcg_cfg.cs_rnti.has_value());
}

TEST_F(du_ue_rrc_config_change_test, a_ue_removed_while_the_gnb_cu_answers_ends_the_change)
{
  start(drx_request());
  ASSERT_TRUE(f1ap.last_ue_mod_required.has_value());
  const du_ue_index_t ue_index = test_ue->ue_index;
  ue_mng.remove_ue(ue_index);
  test_ue = nullptr;

  answer_from_cu(outcome_type::confirmed);
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::cu_refused);
  EXPECT_EQ(result()->detail, "The UE was removed during the change");
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_EQ(cell_res_alloc.nof_ric_commits, 0U);
}

TEST_F(du_ue_rrc_config_change_test, a_ue_removed_before_its_task_loop_applies_the_change_is_not_reconfigured)
{
  start(drx_request());

  // A procedure of the UE holds the task loop when the gNB-CU confirms, and the UE goes meanwhile.
  manual_event_flag other_done;
  ue_mng.schedule_async_task(test_ue->ue_index, launch_async([&other_done](coro_context<async_task<void>>& ctx) {
                               CORO_BEGIN(ctx);
                               CORO_AWAIT(other_done);
                               CORO_RETURN();
                             }));
  answer_from_cu(outcome_type::confirmed);
  ASSERT_FALSE(result().has_value());
  ue_mng.remove_ue(test_ue->ue_index);
  test_ue = nullptr;

  other_done.set();
  ASSERT_TRUE(result().has_value());
  EXPECT_EQ(result()->result, result_type::resources_unavailable);
  EXPECT_FALSE(mac.last_ue_reconf_msg.has_value());
  EXPECT_EQ(cell_res_alloc.nof_ric_commits, 0U);
}
