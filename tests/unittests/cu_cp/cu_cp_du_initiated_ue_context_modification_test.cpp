// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief CU-CP side of the gNB-DU initiated UE Context Modification, TS 38.473 Section 8.3.5: the CU-CP conveys the
/// CellGroupConfig of the gNB-DU to the UE in an RRC Reconfiguration and confirms after the RRC Reconfiguration
/// Complete, as TS 38.401 Section 8.3 shows.

#include "cu_cp_test_environment.h"
#include "tests/test_doubles/f1ap/f1ap_test_message_validators.h"
#include "tests/test_doubles/f1ap/f1ap_test_messages.h"
#include "tests/test_doubles/rrc/rrc_test_messages.h"
#include "tests/unittests/cu_cp/test_helpers.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents_ue.h"
#include "ocudu/asn1/rrc_nr/cell_group_config.h"
#include "ocudu/asn1/rrc_nr/dl_dcch_msg.h"
#include "ocudu/f1ap/f1ap_message.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocucp;

class cu_cp_du_initiated_ue_context_modification_test : public cu_cp_test_environment, public ::testing::Test
{
public:
  cu_cp_du_initiated_ue_context_modification_test() : cu_cp_test_environment(cu_cp_test_env_params{})
  {
    run_ng_setup();
    std::optional<unsigned> ret = connect_new_du();
    EXPECT_TRUE(ret.has_value());
    du_idx = ret.value();
    EXPECT_TRUE(this->run_f1_setup(du_idx));
    ret = connect_new_cu_up();
    EXPECT_TRUE(ret.has_value());
    cu_up_idx = ret.value();
    EXPECT_TRUE(this->run_e1_setup(cu_up_idx));

    EXPECT_TRUE(attach_ue(du_idx,
                          cu_up_idx,
                          du_ue_id,
                          crnti,
                          amf_ue_id,
                          cu_up_e1ap_id,
                          psi,
                          drb_id_t::drb1,
                          qfi,
                          test_helpers::pack_ul_dcch_msg(test_helpers::create_rrc_setup_complete()),
                          make_byte_buffer("00070e00cc6fcda5").value()));
    ue_ctx = this->find_ue_context(du_idx, du_ue_id);
    EXPECT_NE(ue_ctx, nullptr);
  }

  /// A CellGroupConfig that sets the SR period of the UE to 80 slots.
  static byte_buffer make_cell_group_config()
  {
    asn1::rrc_nr::cell_group_cfg_s cg;
    cg.cell_group_id                                          = 0;
    cg.sp_cell_cfg_present                                    = true;
    cg.sp_cell_cfg.sp_cell_cfg_ded_present                    = true;
    cg.sp_cell_cfg.sp_cell_cfg_ded.ul_cfg_present             = true;
    auto& ul_bwp                                              = cg.sp_cell_cfg.sp_cell_cfg_ded.ul_cfg.init_ul_bwp;
    cg.sp_cell_cfg.sp_cell_cfg_ded.ul_cfg.init_ul_bwp_present = true;
    ul_bwp.pucch_cfg_present                                  = true;
    auto& pucch                                               = ul_bwp.pucch_cfg.set_setup();
    pucch.sched_request_res_to_add_mod_list.resize(1);
    auto& sr                             = pucch.sched_request_res_to_add_mod_list[0];
    sr.sched_request_res_id              = 1;
    sr.sched_request_id                  = 0;
    sr.periodicity_and_offset_present    = true;
    sr.periodicity_and_offset.set_sl80() = 7;
    byte_buffer   pdu;
    asn1::bit_ref bref{pdu};
    EXPECT_EQ(asn1::pack(bref, cg), asn1::OCUDUASN_SUCCESS);
    return pdu;
  }

  f1ap_message make_required(byte_buffer cell_group_cfg) const
  {
    f1ap_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
    auto& req                             = msg.pdu.init_msg().value.ue_context_mod_required();
    req->gnb_du_ue_f1ap_id                = to_underlying(ue_ctx->du_ue_id.value());
    req->gnb_cu_ue_f1ap_id                = to_underlying(ue_ctx->cu_ue_id.value());
    req->du_to_cu_rrc_info_present        = true;
    req->du_to_cu_rrc_info.cell_group_cfg = std::move(cell_group_cfg);
    req->cause.set_misc().value           = asn1::f1ap::cause_misc_opts::om_intervention;
    return msg;
  }

  /// Waits for the RRC Reconfiguration of the UE and returns it.
  std::optional<asn1::rrc_nr::rrc_recfg_s> await_rrc_reconfiguration()
  {
    if (!this->wait_for_f1ap_tx_pdu(du_idx, f1ap_pdu) || !test_helpers::is_valid_dl_rrc_message_transfer(f1ap_pdu)) {
      return std::nullopt;
    }
    byte_buffer dl_dcch_pdu = test_helpers::extract_dl_dcch_msg(test_helpers::get_rrc_container(f1ap_pdu));
    asn1::rrc_nr::dl_dcch_msg_s dl_dcch_msg;
    asn1::cbit_ref              bref{dl_dcch_pdu};
    if (asn1::unpack(dl_dcch_msg, bref) != asn1::OCUDUASN_SUCCESS ||
        dl_dcch_msg.msg.c1().type().value != asn1::rrc_nr::dl_dcch_msg_type_c::c1_c_::types_opts::rrc_recfg) {
      return std::nullopt;
    }
    return dl_dcch_msg.msg.c1().rrc_recfg();
  }

  void send_rrc_reconfiguration_complete(uint8_t transaction_id)
  {
    get_du(du_idx).push_ul_pdu(test_helpers::generate_ul_rrc_message_transfer(
        ue_ctx->du_ue_id.value(),
        ue_ctx->cu_ue_id.value(),
        srb_id_t::srb1,
        generate_rrc_reconfiguration_complete_pdu(transaction_id, ul_count++)));
  }

  /// Waits for the answer of the CU-CP to the UE CONTEXT MODIFICATION REQUIRED, skipping other messages.
  bool await_answer(f1ap_message& answer, std::chrono::milliseconds timeout = std::chrono::milliseconds{5000})
  {
    while (this->wait_for_f1ap_tx_pdu(du_idx, answer, timeout)) {
      if ((answer.pdu.type().value == asn1::f1ap::f1ap_pdu_c::types_opts::successful_outcome and
           answer.pdu.successful_outcome().value.type().value ==
               asn1::f1ap::f1ap_elem_procs_o::successful_outcome_c::types_opts::ue_context_mod_confirm) or
          (answer.pdu.type().value == asn1::f1ap::f1ap_pdu_c::types_opts::unsuccessful_outcome and
           answer.pdu.unsuccessful_outcome().value.type().value ==
               asn1::f1ap::f1ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ue_context_mod_refuse)) {
        return true;
      }
    }
    return false;
  }

  unsigned               du_idx        = 0;
  unsigned               cu_up_idx     = 0;
  gnb_du_ue_f1ap_id_t    du_ue_id      = gnb_du_ue_f1ap_id_t::min;
  rnti_t                 crnti         = to_rnti(0x4601);
  amf_ue_id_t            amf_ue_id     = amf_ue_id_t::min;
  gnb_cu_up_ue_e1ap_id_t cu_up_e1ap_id = gnb_cu_up_ue_e1ap_id_t::min;
  pdu_session_id_t       psi           = uint_to_pdu_session_id(1);
  qos_flow_id_t          qfi           = uint_to_qos_flow_id(1);
  const ue_context*      ue_ctx        = nullptr;
  uint8_t                ul_count      = 8;
  f1ap_message           f1ap_pdu;
};

TEST_F(cu_cp_du_initiated_ue_context_modification_test,
       the_cu_cp_reconfigures_the_ue_and_confirms_after_the_rrc_reconfiguration_complete)
{
  get_du(du_idx).push_ul_pdu(make_required(make_cell_group_config()));

  // The CU-CP sends the CellGroupConfig of the gNB-DU to the UE as the masterCellGroup of an RRC Reconfiguration.
  std::optional<asn1::rrc_nr::rrc_recfg_s> rrc_recfg = await_rrc_reconfiguration();
  ASSERT_TRUE(rrc_recfg.has_value());
  const asn1::rrc_nr::rrc_recfg_ies_s& ies = rrc_recfg->crit_exts.rrc_recfg();
  ASSERT_TRUE(ies.non_crit_ext_present);
  EXPECT_EQ(ies.non_crit_ext.master_cell_group, make_cell_group_config());

  // It confirms only after the RRC Reconfiguration Complete of the UE.
  ASSERT_FALSE(this->wait_for_f1ap_tx_pdu(du_idx, f1ap_pdu, std::chrono::milliseconds{100}));
  send_rrc_reconfiguration_complete(rrc_recfg->rrc_transaction_id);

  f1ap_message answer;
  ASSERT_TRUE(await_answer(answer));
  ASSERT_EQ(answer.pdu.type().value, asn1::f1ap::f1ap_pdu_c::types_opts::successful_outcome);
  const auto& confirm = answer.pdu.successful_outcome().value.ue_context_mod_confirm();
  EXPECT_EQ(confirm->gnb_du_ue_f1ap_id, to_underlying(ue_ctx->du_ue_id.value()));
  EXPECT_EQ(confirm->gnb_cu_ue_f1ap_id, to_underlying(ue_ctx->cu_ue_id.value()));
  EXPECT_NE(this->find_ue_context(du_idx, du_ue_id), nullptr);
}

TEST_F(cu_cp_du_initiated_ue_context_modification_test, a_cell_group_config_that_does_not_decode_is_refused)
{
  get_du(du_idx).push_ul_pdu(make_required(make_byte_buffer("ffffffff").value()));

  f1ap_message answer;
  ASSERT_TRUE(await_answer(answer));
  ASSERT_EQ(answer.pdu.type().value, asn1::f1ap::f1ap_pdu_c::types_opts::unsuccessful_outcome);
  const auto& refuse = answer.pdu.unsuccessful_outcome().value.ue_context_mod_refuse();
  ASSERT_EQ(refuse->cause.type().value, asn1::f1ap::cause_c::types_opts::protocol);
  EXPECT_EQ(refuse->cause.protocol().value, asn1::f1ap::cause_protocol_opts::semantic_error);
}

TEST_F(cu_cp_du_initiated_ue_context_modification_test, a_ue_that_does_not_complete_the_reconfiguration_is_refused)
{
  get_du(du_idx).push_ul_pdu(make_required(make_cell_group_config()));
  std::optional<asn1::rrc_nr::rrc_recfg_s> rrc_recfg = await_rrc_reconfiguration();
  ASSERT_TRUE(rrc_recfg.has_value());

  // The UE does not answer: the RRC procedure of the CU-CP times out (T311 plus the guard time), and the CU-CP
  // refuses.
  tick_until(std::chrono::milliseconds{10000}, []() { return false; }, false);
  f1ap_message answer;
  ASSERT_TRUE(await_answer(answer));
  ASSERT_EQ(answer.pdu.type().value, asn1::f1ap::f1ap_pdu_c::types_opts::unsuccessful_outcome);
}
