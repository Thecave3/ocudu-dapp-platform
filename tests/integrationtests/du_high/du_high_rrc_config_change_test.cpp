// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief DU-high with its scheduler: a change of the RRC configuration of a UE that a RIC requests goes out as a
/// UE CONTEXT MODIFICATION REQUIRED, and the scheduler switches to it only after the confirmation of the gNB-CU.

#include "tests/integrationtests/du_high/test_utils/du_high_env_simulator.h"
#include "tests/test_doubles/f1ap/f1ap_test_messages.h"
#include "tests/test_doubles/scheduler/scheduler_result_finder.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents_ue.h"
#include "ocudu/asn1/rrc_nr/cell_group_config.h"
#include "ocudu/du/du_high/du_manager/du_configurator.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;
using namespace asn1::f1ap;

class du_high_rrc_config_change_test : public du_high_env_simulator, public testing::Test
{
protected:
  du_high_rrc_config_change_test()
  {
    EXPECT_TRUE(add_ue(rnti));
    EXPECT_TRUE(run_rrc_setup(rnti));
    EXPECT_TRUE(run_ue_context_setup(rnti));
  }

  /// Runs \c nof_slots slots and records the slots in which the scheduler gives the UE an SR occasion on PUCCH.
  void run_and_record_sr_slots(unsigned nof_slots, std::vector<slot_point>& sr_slots)
  {
    for (unsigned i = 0; i != nof_slots; ++i) {
      run_slot();
      if (not phy.cells[0].last_ul_res.has_value()) {
        continue;
      }
      const slot_point sl = phy.cells[0].last_ul_res->slot;
      if (find_ue_pucch_with_sr(rnti, phy.cells[0].last_ul_res->ul_res.pucchs().unsorted()) != nullptr and
          (sr_slots.empty() or sr_slots.back() != sl)) {
        sr_slots.push_back(sl);
      }
    }
  }

  /// Distances in slots between consecutive SR occasions.
  static std::set<int> sr_gaps(const std::vector<slot_point>& sr_slots)
  {
    std::set<int> gaps;
    for (unsigned i = 1; i < sr_slots.size(); ++i) {
      gaps.insert(sr_slots[i] - sr_slots[i - 1]);
    }
    return gaps;
  }

  /// The UE CONTEXT MODIFICATION REQUIRED that the DU sent, if any.
  const f1ap_message* find_required() const
  {
    for (const auto& [num, msg] : cu_notifier.f1ap_ul_msgs) {
      if (msg.pdu.type().value == f1ap_pdu_c::types_opts::init_msg and
          msg.pdu.init_msg().value.type().value == f1ap_elem_procs_o::init_msg_c::types_opts::ue_context_mod_required) {
        return &msg;
      }
    }
    return nullptr;
  }

  const rnti_t rnti = to_rnti(0x4601);
};

TEST_F(du_high_rrc_config_change_test, the_scheduler_switches_the_sr_period_only_after_the_confirm_of_the_gnb_cu)
{
  const unsigned cell_period = sr_periodicity_to_slot(du_high_cfg.ran.cells[0].ran.init_bwp.pucch.sr_period);
  ASSERT_LE(cell_period * 2, 640U);
  const auto ue_period = static_cast<sr_periodicity>(cell_period * 2);

  // Before: the UE has the SR period of the cell.
  std::vector<slot_point> before;
  run_and_record_sr_slots(cell_period * 4, before);
  ASSERT_GE(before.size(), 3U);
  EXPECT_EQ(sr_gaps(before), std::set<int>{static_cast<int>(cell_period)});

  // A RIC asks the DU to double the SR period of the UE.
  cu_notifier.f1ap_ul_msgs.clear();
  std::optional<du_ue_rrc_config_change_response> outcome;
  du_ue_rrc_config_change_request                 req;
  req.ue_id     = *ues.at(rnti).du_ue_id;
  req.sr_period = ue_period;
  schedule_task(launch_async([this, req, &outcome](coro_context<async_task<void>>& ctx) mutable {
    CORO_BEGIN(ctx);
    CORO_AWAIT_VALUE(outcome, du_hi->get_du_configurator().configure_ue_rrc(req));
    CORO_RETURN();
  }));
  ASSERT_TRUE(run_until([this]() { return find_required() != nullptr; }));

  // The CellGroupConfig of the REQUIRED states the new period.
  const ue_context_mod_required_s& required = find_required()->pdu.init_msg().value.ue_context_mod_required();
  ASSERT_TRUE(required->du_to_cu_rrc_info_present);
  asn1::rrc_nr::cell_group_cfg_s cg;
  {
    asn1::cbit_ref bref{required->du_to_cu_rrc_info.cell_group_cfg};
    ASSERT_EQ(asn1::unpack(cg, bref), asn1::OCUDUASN_SUCCESS);
  }
  const auto& pucch = cg.sp_cell_cfg.sp_cell_cfg_ded.ul_cfg.init_ul_bwp.pucch_cfg.setup();
  ASSERT_EQ(pucch.sched_request_res_to_add_mod_list.size(), 1U);
  EXPECT_EQ(std::string{pucch.sched_request_res_to_add_mod_list[0].periodicity_and_offset.type().to_string()},
            fmt::format("sl{}", cell_period * 2));

  // While the gNB-CU reconfigures the UE, the scheduler keeps the period that the UE has.
  std::vector<slot_point> during;
  run_and_record_sr_slots(cell_period * 4, during);
  EXPECT_FALSE(outcome.has_value());
  ASSERT_GE(during.size(), 3U);
  EXPECT_EQ(sr_gaps(during), std::set<int>{static_cast<int>(cell_period)});

  // The gNB-CU confirms once the UE completed the RRC Reconfiguration.
  f1ap_message confirm;
  confirm.pdu.set_successful_outcome().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
  confirm.pdu.successful_outcome().value.ue_context_mod_confirm()->gnb_cu_ue_f1ap_id = required->gnb_cu_ue_f1ap_id;
  confirm.pdu.successful_outcome().value.ue_context_mod_confirm()->gnb_du_ue_f1ap_id = required->gnb_du_ue_f1ap_id;
  du_hi->get_f1ap_pdu_handler().handle_message(confirm);
  ASSERT_TRUE(run_until([&outcome]() { return outcome.has_value(); }));
  EXPECT_EQ(outcome->result, du_ue_rrc_config_change_response::result_type::applied);

  // After: the SR occasions of the UE follow the new period, at the offset that the UE had. The scheduler places the
  // uplink a few slots ahead: an SR occasion that it placed before the switch stays, so the record starts one period
  // of the cell later.
  std::vector<slot_point> settling;
  run_and_record_sr_slots(cell_period, settling);
  std::vector<slot_point> after;
  run_and_record_sr_slots(cell_period * 8, after);
  ASSERT_GE(after.size(), 3U);
  EXPECT_EQ(sr_gaps(after), std::set<int>{static_cast<int>(cell_period * 2)});
  EXPECT_EQ((after.front() - before.front()) % static_cast<int>(cell_period), 0);
}

TEST_F(du_high_rrc_config_change_test, a_refuse_of_the_gnb_cu_leaves_the_scheduler_unchanged)
{
  const unsigned cell_period = sr_periodicity_to_slot(du_high_cfg.ran.cells[0].ran.init_bwp.pucch.sr_period);
  ASSERT_LE(cell_period * 2, 640U);

  cu_notifier.f1ap_ul_msgs.clear();
  std::optional<du_ue_rrc_config_change_response> outcome;
  du_ue_rrc_config_change_request                 req;
  req.ue_id     = *ues.at(rnti).du_ue_id;
  req.sr_period = static_cast<sr_periodicity>(cell_period * 2);
  schedule_task(launch_async([this, req, &outcome](coro_context<async_task<void>>& ctx) mutable {
    CORO_BEGIN(ctx);
    CORO_AWAIT_VALUE(outcome, du_hi->get_du_configurator().configure_ue_rrc(req));
    CORO_RETURN();
  }));
  ASSERT_TRUE(run_until([this]() { return find_required() != nullptr; }));
  const ue_context_mod_required_s& required = find_required()->pdu.init_msg().value.ue_context_mod_required();

  f1ap_message refuse;
  refuse.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
  auto& ref                            = refuse.pdu.unsuccessful_outcome().value.ue_context_mod_refuse();
  ref->gnb_cu_ue_f1ap_id               = required->gnb_cu_ue_f1ap_id;
  ref->gnb_du_ue_f1ap_id               = required->gnb_du_ue_f1ap_id;
  ref->cause.set_radio_network().value = cause_radio_network_opts::interaction_with_other_proc;
  du_hi->get_f1ap_pdu_handler().handle_message(refuse);
  ASSERT_TRUE(run_until([&outcome]() { return outcome.has_value(); }));
  EXPECT_EQ(outcome->result, du_ue_rrc_config_change_response::result_type::cu_refused);

  std::vector<slot_point> after;
  run_and_record_sr_slots(cell_period * 4, after);
  ASSERT_GE(after.size(), 3U);
  EXPECT_EQ(sr_gaps(after), std::set<int>{static_cast<int>(cell_period)});
}
