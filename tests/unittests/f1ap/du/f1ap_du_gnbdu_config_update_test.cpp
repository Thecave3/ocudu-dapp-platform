// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "f1ap_du_test_helpers.h"
#include "test_doubles/f1ap/f1ap_test_message_validators.h"
#include "test_doubles/f1ap/f1ap_test_messages.h"
#include "tests/test_doubles/utils/test_rng.h"
#include "ocudu/adt/format.h"
#include "ocudu/asn1/f1ap/f1ap_pdu_contents.h"
#include "ocudu/support/async/async_test_utils.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;

static gnbdu_config_update_request create_du_config_update(const f1_setup_request_message& f1setup)
{
  gnbdu_config_update_request req;

  // Copy F1 Setup info to gNB-DU config.
  req.cells_to_mod.resize(1);
  req.cells_to_mod[0].cell_info   = du_served_cell_info{f1setup.served_cells[0].cell_info};
  req.cells_to_mod[0].du_sys_info = f1setup.served_cells[0].du_sys_info;

  // Alter SIB1
  req.cells_to_mod[0].du_sys_info->packed_sib1 =
      byte_buffer::create(test_rng::vector_of_uniform_ints<uint8_t>(100)).value();

  return req;
}

class f1ap_du_gnbdu_config_update_test : public f1ap_du_test
{
public:
  f1ap_du_gnbdu_config_update_test()
  {
    // Test Preamble.
    run_f1_setup_procedure();
    this->f1c_gw.clear_tx_pdus();
  }

  const f1_setup_request_message f1setupreq = generate_f1_setup_request_message();
};

TEST_F(f1ap_du_gnbdu_config_update_test,
       when_gnbdu_config_is_started_then_du_sends_respective_initiating_message_and_waits_for_response)
{
  gnbdu_config_update_request req = create_du_config_update(f1setupreq);

  async_task<gnbdu_config_update_response>         t = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t_launcher(t);

  // Status: DU sent gNB-DU Config Update Request.
  ASSERT_TRUE(test_helpers::is_gnb_du_config_update_valid(f1c_gw.last_tx_pdu(), req));
}

TEST_F(f1ap_du_gnbdu_config_update_test, when_du_receives_config_ack_then_procedure_completes_with_success)
{
  gnbdu_config_update_request                      req = create_du_config_update(f1setupreq);
  async_task<gnbdu_config_update_response>         t   = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t_launcher(t);

  // Status: Procedure not yet ready.
  ASSERT_FALSE(t.ready());

  auto ack = test_helpers::generate_gnb_du_configuration_update_acknowledge(f1c_gw.last_tx_pdu());
  this->f1ap->handle_message(ack);

  // Status: Procedure is complete.
  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(t.get().result);
}

TEST_F(f1ap_du_gnbdu_config_update_test, when_du_receives_config_failure_then_procedure_completes_with_failure)
{
  gnbdu_config_update_request                      req = create_du_config_update(f1setupreq);
  async_task<gnbdu_config_update_response>         t   = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t_launcher(t);

  // Status: Procedure not yet ready.
  ASSERT_FALSE(t.ready());

  auto fail = test_helpers::generate_gnb_du_configuration_update_failure(f1c_gw.last_tx_pdu());
  this->f1ap->handle_message(fail);

  // Status: Procedure is complete.
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().result);
}

TEST_F(f1ap_du_gnbdu_config_update_test, when_the_cu_does_not_answer_then_procedure_fails_after_the_response_timeout)
{
  gnbdu_config_update_request req                    = create_du_config_update(f1setupreq);
  req.response_timeout                               = std::chrono::milliseconds{100};
  async_task<gnbdu_config_update_response>         t = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t_launcher(t);

  for (unsigned i = 0; i != 99; ++i) {
    this->tick();
  }
  ASSERT_FALSE(t.ready());
  this->tick();
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().result);

  // The next update is not held up by the one that the gNB-CU left unanswered.
  async_task<gnbdu_config_update_response>         t2 = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t2_launcher(t2);
  this->f1ap->handle_message(test_helpers::generate_gnb_du_configuration_update_acknowledge(f1c_gw.last_tx_pdu()));
  ASSERT_TRUE(t2.ready());
  ASSERT_TRUE(t2.get().result);
}

TEST_F(f1ap_du_gnbdu_config_update_test, cells_status_list_states_the_service_state_of_each_cell_that_changed)
{
  gnbdu_config_update_request req;
  f1ap_cell_status            barred;
  barred.nr_cgi                = f1setupreq.served_cells[0].cell_info.nr_cgi;
  barred.in_service            = false;
  barred.switching_off_ongoing = true;
  f1ap_cell_status unbarred;
  unbarred.nr_cgi     = nr_cell_global_id_t{plmn_identity::test_value(), nr_cell_identity::create(0x19b1).value()};
  unbarred.in_service = true;
  req.cells_status    = {barred, unbarred};

  async_task<gnbdu_config_update_response>         t = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t_launcher(t);

  const asn1::f1ap::f1ap_pdu_c& pdu = f1c_gw.last_tx_pdu().pdu;
  ASSERT_EQ(pdu.type().value, asn1::f1ap::f1ap_pdu_c::types_opts::init_msg);
  const auto& upd = pdu.init_msg().value.gnb_du_cfg_upd();
  EXPECT_FALSE(upd->served_cells_to_modify_list_present);
  ASSERT_TRUE(upd->cells_status_list_present);
  ASSERT_EQ(upd->cells_status_list.size(), 2U);

  const auto& first = upd->cells_status_list[0].value().cells_status_item();
  EXPECT_EQ(first.nr_cgi.nr_cell_id.to_number(), barred.nr_cgi.nci.value());
  const std::array<uint8_t, 3> plmn = barred.nr_cgi.plmn_id.to_bytes();
  EXPECT_TRUE(std::equal(plmn.begin(), plmn.end(), first.nr_cgi.plmn_id.begin()));
  EXPECT_EQ(first.service_status.service_state.value, asn1::f1ap::service_state_opts::out_of_service);
  ASSERT_TRUE(first.service_status.switching_off_ongoing_present);
  EXPECT_EQ(first.service_status.switching_off_ongoing.value,
            asn1::f1ap::service_status_s::switching_off_ongoing_opts::true_value);

  const auto& second = upd->cells_status_list[1].value().cells_status_item();
  EXPECT_EQ(second.nr_cgi.nr_cell_id.to_number(), 0x19b1U);
  EXPECT_EQ(second.service_status.service_state.value, asn1::f1ap::service_state_opts::in_service);
  EXPECT_FALSE(second.service_status.switching_off_ongoing_present);

  // The CU acknowledges the update.
  this->f1ap->handle_message(test_helpers::generate_gnb_du_configuration_update_acknowledge(f1c_gw.last_tx_pdu()));
  ASSERT_TRUE(t.ready());
  EXPECT_TRUE(t.get().result);
}

TEST_F(f1ap_du_gnbdu_config_update_test, update_without_changed_cell_status_has_no_cells_status_list)
{
  gnbdu_config_update_request                      req = create_du_config_update(f1setupreq);
  async_task<gnbdu_config_update_response>         t   = this->f1ap->handle_du_config_update(req);
  lazy_task_launcher<gnbdu_config_update_response> t_launcher(t);
  EXPECT_FALSE(f1c_gw.last_tx_pdu().pdu.init_msg().value.gnb_du_cfg_upd()->cells_status_list_present);
}
