// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief gNB-DU side of the gNB-DU initiated UE Context Modification, TS 38.473 Section 8.3.5.

#include "f1ap_du_test_helpers.h"
#include "tests/test_doubles/f1ap/f1ap_test_message_validators.h"
#include "tests/test_doubles/f1ap/f1ap_test_messages.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents_ue.h"
#include "ocudu/du/du_cell_config_helpers.h"
#include "ocudu/support/async/async_test_utils.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;
using namespace asn1::f1ap;

class f1ap_du_ue_context_modification_required_test : public f1ap_du_test
{
protected:
  f1ap_du_ue_context_modification_required_test()
  {
    run_f1_setup_procedure();
    test_ue          = run_f1ap_ue_create(to_du_ue_index(0));
    f1ap_message msg = test_helpers::generate_ue_context_setup_request(
        gnb_cu_ue_f1ap_id_t{7}, gnb_du_ue_f1ap_id_t{0}, 1, {}, config_helpers::make_default_du_cell_config().nr_cgi);
    run_ue_context_setup_procedure(to_du_ue_index(0), msg);
    f1c_gw.clear_tx_pdus();
  }

  static f1ap_ue_context_modification_required make_request()
  {
    f1ap_ue_context_modification_required req;
    req.ue_index       = to_du_ue_index(0);
    req.cell_group_cfg = byte_buffer::create({0x5c, 0x01, 0x02, 0x03}).value();
    req.cause          = f1ap_ue_context_modification_required::cause_type::om_intervention;
    return req;
  }

  /// The UE CONTEXT MODIFICATION CONFIRM of the gNB-CU, with an RRC container if one is given.
  static f1ap_message make_confirm(uint64_t cu_ue_id, uint64_t du_ue_id, byte_buffer rrc_container = {})
  {
    f1ap_message msg;
    msg.pdu.set_successful_outcome().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
    auto& confirm              = msg.pdu.successful_outcome().value.ue_context_mod_confirm();
    confirm->gnb_cu_ue_f1ap_id = cu_ue_id;
    confirm->gnb_du_ue_f1ap_id = du_ue_id;
    if (not rrc_container.empty()) {
      confirm->rrc_container_present = true;
      confirm->rrc_container         = std::move(rrc_container);
    }
    return msg;
  }

  static f1ap_message make_refuse(uint64_t cu_ue_id, uint64_t du_ue_id)
  {
    f1ap_message msg;
    msg.pdu.set_unsuccessful_outcome().load_info_obj(ASN1_F1AP_ID_UE_CONTEXT_MOD_REQUIRED);
    auto& refuse                            = msg.pdu.unsuccessful_outcome().value.ue_context_mod_refuse();
    refuse->gnb_cu_ue_f1ap_id               = cu_ue_id;
    refuse->gnb_du_ue_f1ap_id               = du_ue_id;
    refuse->cause.set_radio_network().value = cause_radio_network_opts::interaction_with_other_proc;
    return msg;
  }

  uint64_t du_ue_id() const { return static_cast<uint64_t>(*test_ue->gnb_du_ue_f1ap_id); }
  uint64_t cu_ue_id() const { return static_cast<uint64_t>(*test_ue->gnb_cu_ue_f1ap_id); }

  ue_test_context* test_ue = nullptr;
};

TEST_F(f1ap_du_ue_context_modification_required_test, the_required_carries_the_cell_group_config_and_the_cause)
{
  async_task<f1ap_ue_context_modification_confirm> t = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher(t);
  ctrl_worker.run_pending_tasks();

  ASSERT_TRUE(f1c_gw.tx_pdus_sent());
  const f1ap_message& tx = f1c_gw.last_tx_pdu();
  ASSERT_EQ(tx.pdu.type().value, f1ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(tx.pdu.init_msg().value.type().value, f1ap_elem_procs_o::init_msg_c::types_opts::ue_context_mod_required);
  const ue_context_mod_required_s& req = tx.pdu.init_msg().value.ue_context_mod_required();
  EXPECT_EQ(req->gnb_du_ue_f1ap_id, du_ue_id());
  EXPECT_EQ(req->gnb_cu_ue_f1ap_id, cu_ue_id());
  ASSERT_TRUE(req->du_to_cu_rrc_info_present);
  EXPECT_EQ(req->du_to_cu_rrc_info.cell_group_cfg, make_request().cell_group_cfg);
  EXPECT_TRUE(req->du_to_cu_rrc_info.meas_gap_cfg.empty());
  ASSERT_EQ(req->cause.type().value, cause_c::types_opts::misc);
  EXPECT_EQ(req->cause.misc().value, cause_misc_opts::om_intervention);

  // The message encodes: the ASN.1 of the procedure is the one of TS 38.473.
  byte_buffer   buf;
  asn1::bit_ref bref{buf};
  ASSERT_EQ(asn1::pack(bref, tx.pdu), asn1::OCUDUASN_SUCCESS);

  // The procedure waits for the gNB-CU.
  EXPECT_FALSE(t.ready());
}

TEST_F(f1ap_du_ue_context_modification_required_test, a_confirm_of_the_gnb_cu_completes_the_procedure)
{
  async_task<f1ap_ue_context_modification_confirm> t = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher(t);
  ctrl_worker.run_pending_tasks();
  ASSERT_FALSE(t.ready());

  f1ap->handle_message(make_confirm(cu_ue_id(), du_ue_id()));
  ctrl_worker.run_pending_tasks();

  ASSERT_TRUE(t.ready());
  EXPECT_TRUE(t.get().success);
  EXPECT_EQ(t.get().outcome, f1ap_ue_context_modification_confirm::outcome_type::confirmed);
}

TEST_F(f1ap_du_ue_context_modification_required_test, the_rrc_container_of_a_confirm_is_sent_to_the_ue_on_srb1)
{
  async_task<f1ap_ue_context_modification_confirm> t = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher(t);
  ctrl_worker.run_pending_tasks();

  byte_buffer rrc_msg = test_helpers::create_dl_dcch_rrc_container(0, {0x1, 0x2, 0x3});
  test_ue->f1c_bearers[1].rx_sdu_notifier.last_pdu.clear();
  f1ap->handle_message(make_confirm(cu_ue_id(), du_ue_id(), rrc_msg.copy()));
  ctrl_worker.run_pending_tasks();
  EXPECT_EQ(test_ue->f1c_bearers[1].rx_sdu_notifier.last_pdu, rrc_msg);

  // The procedure ends once the lower layers report the delivery of the RRC message, or the time to do so ran out.
  for (unsigned i = 0; i != 1100 and not t.ready(); ++i) {
    timer_service.tick();
    ctrl_worker.run_pending_tasks();
  }
  ASSERT_TRUE(t.ready());
  EXPECT_TRUE(t.get().success);
}

TEST_F(f1ap_du_ue_context_modification_required_test, a_refuse_of_the_gnb_cu_fails_the_procedure_with_its_cause)
{
  async_task<f1ap_ue_context_modification_confirm> t = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher(t);
  ctrl_worker.run_pending_tasks();

  f1ap->handle_message(make_refuse(cu_ue_id(), du_ue_id()));
  ctrl_worker.run_pending_tasks();

  ASSERT_TRUE(t.ready());
  EXPECT_FALSE(t.get().success);
  EXPECT_EQ(t.get().outcome, f1ap_ue_context_modification_confirm::outcome_type::refused);
  EXPECT_EQ(t.get().refuse_cause, std::string{"radioNetwork"});
}

TEST_F(f1ap_du_ue_context_modification_required_test, without_an_answer_the_procedure_times_out)
{
  async_task<f1ap_ue_context_modification_confirm> t = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher(t);
  ctrl_worker.run_pending_tasks();

  for (unsigned i = 0; i != 1999 and not t.ready(); ++i) {
    timer_service.tick();
    ctrl_worker.run_pending_tasks();
  }
  ASSERT_FALSE(t.ready()) << "The procedure stopped waiting before 2000 ms";
  for (unsigned i = 0; i != 10 and not t.ready(); ++i) {
    timer_service.tick();
    ctrl_worker.run_pending_tasks();
  }
  ASSERT_TRUE(t.ready());
  EXPECT_FALSE(t.get().success);
  EXPECT_EQ(t.get().outcome, f1ap_ue_context_modification_confirm::outcome_type::timeout);

  // A confirm that comes too late is discarded, and a new procedure can start.
  f1ap->handle_message(make_confirm(cu_ue_id(), du_ue_id()));
  ctrl_worker.run_pending_tasks();
  f1c_gw.clear_tx_pdus();
  async_task<f1ap_ue_context_modification_confirm> t2 = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher2(t2);
  ctrl_worker.run_pending_tasks();
  EXPECT_TRUE(f1c_gw.tx_pdus_sent());
  EXPECT_FALSE(t2.ready());
}

TEST_F(f1ap_du_ue_context_modification_required_test, one_procedure_at_a_time_per_ue)
{
  async_task<f1ap_ue_context_modification_confirm> t1 = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher1(t1);
  ctrl_worker.run_pending_tasks();
  f1c_gw.clear_tx_pdus();

  async_task<f1ap_ue_context_modification_confirm> t2 = f1ap->handle_ue_context_modification_required(make_request());
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher2(t2);
  ctrl_worker.run_pending_tasks();

  ASSERT_TRUE(t2.ready());
  EXPECT_EQ(t2.get().outcome, f1ap_ue_context_modification_confirm::outcome_type::not_started);
  EXPECT_FALSE(f1c_gw.tx_pdus_sent());
  EXPECT_FALSE(t1.ready());
}

TEST_F(f1ap_du_ue_context_modification_required_test, an_answer_without_a_running_procedure_is_discarded)
{
  f1ap->handle_message(make_confirm(cu_ue_id(), du_ue_id()));
  f1ap->handle_message(make_refuse(cu_ue_id(), du_ue_id()));
  ctrl_worker.run_pending_tasks();
  EXPECT_FALSE(f1c_gw.tx_pdus_sent());
}

TEST_F(f1ap_du_ue_context_modification_required_test, a_ue_without_logical_f1_connection_does_not_start_the_procedure)
{
  // A UE that the gNB-CU has not addressed yet has no gNB-CU UE F1AP ID.
  run_f1ap_ue_create(to_du_ue_index(1));
  f1c_gw.clear_tx_pdus();
  f1ap_ue_context_modification_required req = make_request();
  req.ue_index                              = to_du_ue_index(1);

  async_task<f1ap_ue_context_modification_confirm>         t = f1ap->handle_ue_context_modification_required(req);
  lazy_task_launcher<f1ap_ue_context_modification_confirm> launcher(t);
  ctrl_worker.run_pending_tasks();

  ASSERT_TRUE(t.ready());
  EXPECT_EQ(t.get().outcome, f1ap_ue_context_modification_confirm::outcome_type::not_started);
  EXPECT_FALSE(f1c_gw.tx_pdus_sent());
}
