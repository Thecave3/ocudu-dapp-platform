// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief gNB-CU side of the gNB-DU initiated UE Context Modification, TS 38.473 Section 8.3.5.

#include "f1ap_cu_test_helpers.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents_ue.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocucp;
using namespace asn1::f1ap;

namespace {

class f1ap_cu_ue_context_modification_required_test : public f1ap_cu_test
{
protected:
  static f1ap_message make_required(uint64_t cu_ue_id, uint64_t du_ue_id)
  {
    f1ap_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
    auto& req                             = msg.pdu.init_msg().value.ue_context_mod_required();
    req->gnb_cu_ue_f1ap_id                = cu_ue_id;
    req->gnb_du_ue_f1ap_id                = du_ue_id;
    req->du_to_cu_rrc_info_present        = true;
    req->du_to_cu_rrc_info.cell_group_cfg = byte_buffer::create({0x5c, 0x01, 0x02}).value();
    req->cause.set_misc().value           = cause_misc_opts::om_intervention;
    return msg;
  }

  /// The gNB-CU UE F1AP ID the CU allocated to a UE, as it puts it in a DL RRC Message Transfer to the DU (create_ue
  /// does not record it).
  uint64_t cu_ue_id_of(const test_ue& ue)
  {
    f1ap->handle_dl_rrc_message_transfer(
        {.ue_index = ue.ue_index, .srb_id = srb_id_t::srb0, .rrc_container = byte_buffer::create({0x1}).value()});
    return f1ap_pdu_notifier.last_f1ap_msg.pdu.init_msg().value.dl_rrc_msg_transfer()->gnb_cu_ue_f1ap_id;
  }
};

} // namespace

TEST_F(f1ap_cu_ue_context_modification_required_test, the_required_of_a_known_ue_reaches_the_cu_cp)
{
  test_ue&       ue       = create_ue(int_to_gnb_du_ue_f1ap_id(41));
  const uint64_t cu_ue_id = cu_ue_id_of(ue);

  f1ap->handle_message(make_required(cu_ue_id, 41));

  ASSERT_TRUE(du_processor_notifier.last_ue_ctx_mod_required.has_value());
  const f1ap_ue_context_modification_required& req = *du_processor_notifier.last_ue_ctx_mod_required;
  EXPECT_EQ(req.ue_index, ue.ue_index);
  EXPECT_EQ(req.du_to_cu_rrc_info.cell_group_cfg, byte_buffer::create({0x5c, 0x01, 0x02}).value());
  ASSERT_TRUE(std::holds_alternative<cause_misc_t>(req.cause));
  EXPECT_EQ(std::get<cause_misc_t>(req.cause), cause_misc_t::om_intervention);
}

TEST_F(f1ap_cu_ue_context_modification_required_test, the_cu_cp_answers_with_a_confirm)
{
  test_ue&       ue       = create_ue(int_to_gnb_du_ue_f1ap_id(41));
  const uint64_t cu_ue_id = cu_ue_id_of(ue);
  f1ap->handle_message(make_required(cu_ue_id, 41));

  f1ap_ue_context_modification_required_outcome outcome;
  outcome.ue_index  = ue.ue_index;
  outcome.confirmed = true;
  f1ap->get_f1ap_ue_context_manager().handle_ue_context_modification_required_outcome(outcome);

  const f1ap_message& tx = f1ap_pdu_notifier.last_f1ap_msg;
  ASSERT_EQ(tx.pdu.type().value, f1ap_pdu_c::types_opts::successful_outcome);
  ASSERT_EQ(tx.pdu.successful_outcome().value.type().value,
            f1ap_elem_procs_o::successful_outcome_c::types_opts::ue_context_mod_confirm);
  const ue_context_mod_confirm_s& confirm = tx.pdu.successful_outcome().value.ue_context_mod_confirm();
  EXPECT_EQ(confirm->gnb_cu_ue_f1ap_id, cu_ue_id);
  EXPECT_EQ(confirm->gnb_du_ue_f1ap_id, 41U);
  EXPECT_FALSE(confirm->rrc_container_present);

  byte_buffer   buf;
  asn1::bit_ref bref{buf};
  EXPECT_EQ(asn1::pack(bref, tx.pdu), asn1::OCUDUASN_SUCCESS);
}

TEST_F(f1ap_cu_ue_context_modification_required_test, the_cu_cp_answers_with_a_refuse_and_its_cause)
{
  test_ue&       ue       = create_ue(int_to_gnb_du_ue_f1ap_id(41));
  const uint64_t cu_ue_id = cu_ue_id_of(ue);
  f1ap->handle_message(make_required(cu_ue_id, 41));

  f1ap_ue_context_modification_required_outcome outcome;
  outcome.ue_index  = ue.ue_index;
  outcome.confirmed = false;
  outcome.cause     = f1ap_cause_radio_network_t::interaction_with_other_proc;
  f1ap->get_f1ap_ue_context_manager().handle_ue_context_modification_required_outcome(outcome);

  const f1ap_message& tx = f1ap_pdu_notifier.last_f1ap_msg;
  ASSERT_EQ(tx.pdu.type().value, f1ap_pdu_c::types_opts::unsuccessful_outcome);
  ASSERT_EQ(tx.pdu.unsuccessful_outcome().value.type().value,
            f1ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ue_context_mod_refuse);
  const ue_context_mod_refuse_s& refuse = tx.pdu.unsuccessful_outcome().value.ue_context_mod_refuse();
  EXPECT_EQ(refuse->gnb_cu_ue_f1ap_id, cu_ue_id);
  EXPECT_EQ(refuse->gnb_du_ue_f1ap_id, 41U);
  ASSERT_EQ(refuse->cause.type().value, cause_c::types_opts::radio_network);
  EXPECT_EQ(refuse->cause.radio_network().value, cause_radio_network_opts::interaction_with_other_proc);
}

TEST_F(f1ap_cu_ue_context_modification_required_test,
       the_required_of_an_unknown_ue_is_answered_with_an_error_indication)
{
  f1ap->handle_message(make_required(1234, 41));

  EXPECT_FALSE(du_processor_notifier.last_ue_ctx_mod_required.has_value());
  const f1ap_message& tx = f1ap_pdu_notifier.last_f1ap_msg;
  ASSERT_EQ(tx.pdu.type().value, f1ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(tx.pdu.init_msg().value.type().value, f1ap_elem_procs_o::init_msg_c::types_opts::error_ind);
  const auto& ind = tx.pdu.init_msg().value.error_ind();
  ASSERT_TRUE(ind->cause_present);
  EXPECT_EQ(ind->cause.radio_network().value, cause_radio_network_opts::unknown_or_inconsistent_pair_of_ue_f1ap_id);
}
