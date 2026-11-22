// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "common/e2ap_asn1_packer.h"
#include "lib/e2/common/e2ap_asn1_helpers.h"
#include "lib/e2/common/e2ap_asn1_utils.h"
#include "tests/unittests/e2/common/e2_test_helpers.h"
#include "ocudu/e2/e2_cu_up_factory.h"
#include "ocudu/support/async/async_test_utils.h"
#include <gtest/gtest.h>

using namespace ocudu;

/// Test the initial e2ap setup procedure with own task worker
TEST_F(e2_entity_test, on_start_send_e2ap_setup_request)
{
  test_logger.info("Launch e2 setup request procedure with task worker...");
  // Deliver a minimal F1 component config so the setup coroutine proceeds without suspending.
  node_component_config_collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
  task_worker.run_pending_tasks();
  e2agent->start();

  // Status: received E2 Setup Request.
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  // Action 2: E2 setup response received.
  unsigned   transaction_id    = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message e2_setup_response = generate_e2_setup_response(transaction_id);
  e2_setup_response.pdu.successful_outcome()
      .value.e2setup_resp()
      ->ran_functions_accepted[0]
      ->ran_function_id_item()
      .ran_function_id = e2sm_kpm_asn1_packer::ran_func_id;
  ASSERT_FALSE(e2agent->is_ric_connected());

  test_logger.info("Injecting E2SetupResponse");
  e2agent->get_e2_interface().handle_message(e2_setup_response);

  ASSERT_TRUE(e2agent->is_ric_connected());
}

TEST_F(e2_entity_test, e2ap_setup_request_du_global_node_id_is_correct)
{
  const std::string test_plmn  = "99999";
  const gnb_du_id_t test_du_id = static_cast<gnb_du_id_t>(42);

  cfg.plmn             = test_plmn;
  cfg.gnb_du_id        = test_du_id;
  cfg.e2sm_kpm_enabled = true;
  auto owned_collector = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
  owned_collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
  e2agent = create_e2_du_agent(cfg,
                               e2ap_dependencies{.e2_client                      = *e2_client,
                                                 .e2_metrics_var                 = &(*du_metrics),
                                                 .f1ap_ue_id_translator          = &(*f1ap_ue_id_mapper),
                                                 .du_configurator                = &(*du_rc_param_configurator),
                                                 .timers                         = factory,
                                                 .e2_exec                        = task_worker,
                                                 .node_component_config_provider = std::move(owned_collector),
                                                 .logger = ocudulog::fetch_basic_logger("TEST")});
  task_worker.run_pending_tasks();
  e2agent->start();

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  const auto& e2setup       = e2_client->last_tx_e2_pdu.pdu.init_msg().value.e2setup_request();
  const auto& gnb           = e2setup->global_e2node_id.gnb();
  uint32_t    expected_plmn = bcd_helper::plmn_string_to_bcd(test_plmn);
  ASSERT_EQ(gnb.global_gnb_id.plmn_id.to_number(), expected_plmn);
  ASSERT_TRUE(gnb.gnb_du_id_present);
  ASSERT_EQ(gnb.gnb_du_id, to_underlying(test_du_id));
  ASSERT_FALSE(gnb.gnb_cu_up_id_present);
}

TEST_F(e2_entity_test, e2ap_setup_request_cu_cp_global_node_id_is_correct)
{
  const std::string test_plmn = "99999";

  cfg.plmn              = test_plmn;
  cfg.e2sm_kpm_enabled  = true;
  auto owned_collector  = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
  auto cu_metrics       = std::make_unique<dummy_e2_cu_metrics>();
  auto cu_configurator_ = std::make_unique<dummy_cu_configurator>();
  owned_collector->deliver(e2_node_component_interface_type::ng, byte_buffer{}, byte_buffer{});
  e2agent = create_e2_cu_cp_agent(
      cfg, *e2_client, cu_metrics.get(), *cu_configurator_, factory, task_worker, std::move(owned_collector));
  task_worker.run_pending_tasks();
  e2agent->start();

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  const auto& e2setup       = e2_client->last_tx_e2_pdu.pdu.init_msg().value.e2setup_request();
  const auto& gnb           = e2setup->global_e2node_id.gnb();
  uint32_t    expected_plmn = bcd_helper::plmn_string_to_bcd(test_plmn);
  ASSERT_EQ(gnb.global_gnb_id.plmn_id.to_number(), expected_plmn);
  ASSERT_FALSE(gnb.gnb_du_id_present);
  ASSERT_FALSE(gnb.gnb_cu_up_id_present);
}

TEST_F(e2_entity_test, e2ap_setup_request_cu_up_global_node_id_is_correct)
{
  const std::string test_plmn = "99999";

  cfg.plmn              = test_plmn;
  cfg.gnb_cu_up_id      = static_cast<gnb_cu_up_id_t>(1);
  cfg.e2sm_kpm_enabled  = true;
  auto owned_collector  = std::make_unique<e2_node_component_config_collector>(task_worker, 1);
  auto cu_metrics       = std::make_unique<dummy_e2_cu_metrics>();
  auto cu_configurator_ = std::make_unique<dummy_cu_configurator>();
  owned_collector->deliver(e2_node_component_interface_type::e1, byte_buffer{}, byte_buffer{});
  e2agent = create_e2_cu_up_agent(cfg, *e2_client, cu_metrics.get(), factory, task_worker, std::move(owned_collector));
  task_worker.run_pending_tasks();
  e2agent->start();

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  const auto& e2setup       = e2_client->last_tx_e2_pdu.pdu.init_msg().value.e2setup_request();
  const auto& gnb           = e2setup->global_e2node_id.gnb();
  uint32_t    expected_plmn = bcd_helper::plmn_string_to_bcd(test_plmn);
  ASSERT_EQ(gnb.global_gnb_id.plmn_id.to_number(), expected_plmn);
  ASSERT_FALSE(gnb.gnb_du_id_present);
  ASSERT_TRUE(gnb.gnb_cu_up_id_present);
  ASSERT_EQ(gnb.gnb_cu_up_id, to_underlying(static_cast<gnb_cu_up_id_t>(1)));
}

/// Test successful E2 setup procedure
TEST_F(e2_test, when_e2_setup_response_received_then_e2_connected)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");
  // Action 1: Launch E2 setup procedure
  test_logger.info("Launch e2 setup request procedure...");
  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  // Status: received E2 Setup Request.
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  // Status: Procedure not yet ready.
  ASSERT_FALSE(t.ready());
  // Action 2: E2 setup response received.
  unsigned   transaction_id    = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message e2_setup_response = generate_e2_setup_response(transaction_id);
  test_logger.info("Injecting E2SetupResponse");
  e2->handle_message(e2_setup_response);

  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(t.get().success);
}

/// A response carrying a transaction id different from the one sent in the request must not be treated as a valid
/// completion of the E2 Setup procedure.
TEST_F(e2_test, when_e2_setup_response_has_mismatched_transaction_id_then_e2_setup_failed)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");
  test_logger.info("Launch e2 setup request procedure...");
  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  ASSERT_FALSE(t.ready());

  // Response carries a transaction id that does not match the one used in the request.
  unsigned   sent_transaction_id  = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  unsigned   wrong_transaction_id = sent_transaction_id + 1;
  e2_message e2_setup_response    = generate_e2_setup_response(wrong_transaction_id);
  test_logger.info("Injecting E2SetupResponse with mismatched transaction id");
  e2->handle_message(e2_setup_response);

  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
}

TEST_F(e2_test, when_e2_setup_failure_received_then_e2_setup_failed)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");
  // Action 1: Launch E2 setup procedure
  test_logger.info("Launch e2 setup request procedure...");
  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  // Status: received E2 Setup Request.
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  // Status: Procedure not yet ready.
  ASSERT_FALSE(t.ready());
  // Action 2: E2 setup response received.
  unsigned   transaction_id    = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message e2_setup_response = generate_e2_setup_failure(transaction_id);
  test_logger.info("Injecting E2SetupFailure");
  e2->handle_message(e2_setup_response);

  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
}

TEST_F(e2_test, correctly_unpack_e2_response)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");
  // Action 1: Launch E2 setup procedure
  test_logger.info("Launch e2 setup request procedure...");
  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  // Status: received E2 Setup Request.
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  // Status: Procedure not yet ready.
  ASSERT_FALSE(t.ready());
  // Action 2: E2 setup response received.
  uint8_t     e2_resp[]   = {0x20, 0x01, 0x00, 0x38, 0x00, 0x00, 0x04, 0x00, 0x31, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04,
                             0x00, 0x07, 0x00, 0x00, 0xf1, 0x10, 0x00, 0x01, 0x90, 0x00, 0x09, 0x00, 0x0a, 0x00, 0x00,
                             0x06, 0x40, 0x05, 0x00, 0x00, 0x93, 0x00, 0x00, 0x00, 0x34, 0x00, 0x12, 0x00, 0x00, 0x00,
                             0x35, 0x00, 0x0c, 0x00, 0x00, 0xe0, 0x6e, 0x67, 0x69, 0x6e, 0x74, 0x65, 0x72, 0x66, 0x00};
  byte_buffer e2_resp_buf = byte_buffer::create(e2_resp, e2_resp + sizeof(e2_resp)).value();
  packer->handle_packed_pdu(std::move(e2_resp_buf));

  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(t.get().success);
}

/// When deliver() is called with real bytes before start(), the E2 Setup Request
/// must include those bytes in the e2nodeComponentCfg request part.
TEST_F(e2_entity_test, when_node_component_config_delivered_then_real_bytes_in_e2_setup_request)
{
  uint8_t req_bytes[]  = {0x01, 0x02, 0x03, 0x04, 0x05};
  uint8_t resp_bytes[] = {0x06, 0x07, 0x08};

  byte_buffer req  = byte_buffer::create(req_bytes, req_bytes + sizeof(req_bytes)).value();
  byte_buffer resp = byte_buffer::create(resp_bytes, resp_bytes + sizeof(resp_bytes)).value();

  // Deliver real bytes before start() so the coroutine proceeds without suspending.
  node_component_config_collector->deliver(e2_node_component_interface_type::f1, std::move(req), std::move(resp));
  task_worker.run_pending_tasks();
  e2agent->start();

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  const auto& comp_list =
      e2_client->last_tx_e2_pdu.pdu.init_msg().value.e2setup_request()->e2node_component_cfg_addition;
  ASSERT_FALSE(!comp_list.size());
  const auto& comp_cfg = comp_list[0].value().e2node_component_cfg_addition_item().e2node_component_cfg;
  ASSERT_EQ(comp_cfg.e2node_component_request_part.size(), sizeof(req_bytes));
  ASSERT_EQ(comp_cfg.e2node_component_resp_part.size(), sizeof(resp_bytes));
}

/// When the timeout fires before any deliver(), the aggregator fires with an empty vector
/// and the E2 setup must be aborted (no E2 Setup Request sent).
TEST_F(e2_entity_test, when_node_cfg_timeout_fires_with_empty_collection_then_no_e2_setup_request)
{
  e2agent->start();

  // Advance the timer past the 5-second node-component-config timeout.
  for (unsigned i = 0; i <= 5000; ++i) {
    tick();
  }

  // No E2 Setup Request must have been sent: the PDU type should still be its default (nulltype).
  ASSERT_NE(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
}

TEST_F(e2_test, when_e2_setup_failure_with_time_to_wait_received_then_retry_is_sent)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  unsigned initial_transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();

  // Inject failure with TimeToWait = 1 second.
  e2_message failure_msg     = generate_e2_setup_failure(initial_transaction_id);
  auto&      fail            = failure_msg.pdu.unsuccessful_outcome().value.e2setup_fail();
  fail->time_to_wait_present = true;
  fail->time_to_wait.value   = asn1::e2ap::time_to_wait_opts::v1s;
  e2->handle_message(failure_msg);

  // Before the delay expires: task is suspended, no new request sent.
  ASSERT_FALSE(t.ready());
  for (unsigned i = 0; i < 999; ++i) {
    tick();
  }
  ASSERT_FALSE(t.ready());
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), initial_transaction_id);

  // After the delay expires: a new E2SetupRequest with a fresh transaction ID is sent.
  for (unsigned i = 0; i < 2; ++i) {
    tick();
  }
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);
  ASSERT_NE(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), initial_transaction_id);
}

TEST_F(e2_test, when_max_e2_setup_retries_exceeded_then_procedure_fails_without_retry)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message request;
  request.max_setup_retries = 0;

  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  unsigned   transaction_id  = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message failure_msg     = generate_e2_setup_failure(transaction_id);
  auto&      fail            = failure_msg.pdu.unsuccessful_outcome().value.e2setup_fail();
  fail->time_to_wait_present = true;
  fail->time_to_wait.value   = asn1::e2ap::time_to_wait_opts::v1s;
  e2->handle_message(failure_msg);

  // With max_setup_retries = 0 the retry guard fires immediately: task completes without waiting.
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
}

TEST_F(e2_test, when_e2_setup_succeeds_after_retry_then_result_is_success)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message request;
  request.max_setup_retries = 1;

  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  unsigned   initial_transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message failure_msg            = generate_e2_setup_failure(initial_transaction_id);
  auto&      fail                   = failure_msg.pdu.unsuccessful_outcome().value.e2setup_fail();
  fail->time_to_wait_present        = true;
  fail->time_to_wait.value          = asn1::e2ap::time_to_wait_opts::v1s;
  e2->handle_message(failure_msg);

  ASSERT_FALSE(t.ready());

  // Advance past the 1-second retry delay.
  for (unsigned i = 0; i < 1001; ++i) {
    tick();
  }

  // A new E2SetupRequest should have been sent with a fresh transaction ID.
  unsigned retry_transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  ASSERT_NE(retry_transaction_id, initial_transaction_id);

  // Inject success on the retry transaction.
  e2_message e2_setup_response = generate_e2_setup_response(retry_transaction_id);
  e2->handle_message(e2_setup_response);

  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(t.get().success);
}

/// An E2 SETUP REQUEST that the RIC leaves unanswered is sent again with a new transaction ID after a back-off of 1 s,
/// then 2 s, as many times as max_setup_retries allows. The procedure then fails and reports that the RIC did not
/// answer, not an E2 SETUP FAILURE.
TEST_F(e2_test, when_e2_setup_gets_no_answer_then_it_is_retried_with_a_new_transaction_id)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message request;
  request.max_setup_retries = 2;

  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  std::vector<unsigned> transaction_ids = {get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value()};
  auto                  advance_ms      = [this](unsigned ms) {
    for (unsigned i = 0; i < ms; ++i) {
      tick();
    }
  };

  // The RIC does not answer within 5 s, and the procedure waits 1 s before the second request, at about 6 s.
  advance_ms(5900);
  ASSERT_FALSE(t.ready());
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), transaction_ids.back());
  advance_ms(200);
  transaction_ids.push_back(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value());
  ASSERT_NE(transaction_ids[1], transaction_ids[0]);

  // No answer again: the third request comes 2 s after the time-out, at about 13 s.
  advance_ms(6800);
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), transaction_ids.back());
  advance_ms(200);
  transaction_ids.push_back(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value());
  ASSERT_NE(transaction_ids[2], transaction_ids[1]);
  ASSERT_NE(transaction_ids[2], transaction_ids[0]);

  // After the last retry, at about 18 s, the procedure fails and states that the RIC did not answer.
  advance_ms(4800);
  ASSERT_FALSE(t.ready());
  advance_ms(200);
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
  ASSERT_TRUE(t.get().no_answer);
  ASSERT_FALSE(t.get().failure_present);
  ASSERT_EQ(t.get().nof_attempts, 3);
}

/// A RIC that answers the retry of an unanswered E2 SETUP REQUEST sets up the connection.
TEST_F(e2_test, when_e2_setup_retry_after_no_answer_is_answered_then_result_is_success)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);
  unsigned initial_transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();

  for (unsigned i = 0; i < 6001; ++i) {
    tick();
  }
  unsigned retry_transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  ASSERT_NE(retry_transaction_id, initial_transaction_id);

  // A late answer to the first request does not complete the retry.
  e2->handle_message(generate_e2_setup_response(initial_transaction_id));
  ASSERT_FALSE(t.ready());

  e2->handle_message(generate_e2_setup_response(retry_transaction_id));
  ASSERT_TRUE(t.ready());
  ASSERT_TRUE(t.get().success);
  ASSERT_EQ(t.get().nof_attempts, 2);
}

/// A RIC that rejects the E2 Setup is reported with its cause.
TEST_F(e2_test, when_e2_setup_failure_received_then_the_result_carries_the_failure)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);

  e2->handle_message(generate_e2_setup_failure(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value()));
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
  ASSERT_TRUE(t.get().failure_present);
  ASSERT_FALSE(t.get().no_answer);
}

/// Stopping the E2 interface while it awaits the answer of the RIC ends the E2 Setup without another attempt.
TEST_F(e2_test, when_e2_stops_while_awaiting_the_e2_setup_answer_then_it_is_not_retried)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);
  unsigned transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();

  e2->stop();
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
  ASSERT_FALSE(t.get().no_answer);
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), transaction_id);
}

/// The loss of the TNL association ends an E2 Setup that awaits the answer of the RIC at once, without another attempt.
TEST_F(e2_test, when_the_association_is_lost_while_awaiting_the_e2_setup_answer_then_the_setup_ends_at_once)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);
  unsigned transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();

  for (unsigned i = 0; i != 1000; ++i) {
    tick();
  }
  ASSERT_FALSE(t.ready());
  e2->handle_connection_loss();
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
  ASSERT_TRUE(t.get().cancelled);
  ASSERT_FALSE(t.get().no_answer);
  ASSERT_EQ(t.get().nof_attempts, 1);
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), transaction_id);
}

/// The loss of the TNL association ends the back-off of an E2 Setup between two unanswered requests at once.
TEST_F(e2_test, when_the_association_is_lost_during_the_e2_setup_back_off_then_the_setup_ends_at_once)
{
  report_fatal_error_if_not(e2->handle_e2_tnl_connection_request(), "Unable to establish dummy SCTP connection");

  e2_setup_request_message                      request;
  async_task<e2_setup_response_message>         t = e2->handle_e2_setup_request(request);
  lazy_task_launcher<e2_setup_response_message> t_launcher(t);
  unsigned transaction_id = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();

  // The RIC leaves the request unanswered for 5 s: the procedure waits 1 s before the next request.
  for (unsigned i = 0; i != 5500; ++i) {
    tick();
  }
  ASSERT_FALSE(t.ready());
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), transaction_id);
  e2->handle_connection_loss();
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get().success);
  ASSERT_TRUE(t.get().cancelled);
  ASSERT_EQ(t.get().nof_attempts, 1);

  // No request follows the end of the back-off.
  for (unsigned i = 0; i != 2000; ++i) {
    tick();
  }
  ASSERT_EQ(get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value(), transaction_id);
}

/// A RIC that closes the TNL association while the E2 SETUP REQUEST waits for its answer makes the E2 agent connect
/// again after the reconnection wait, not after the retries of the E2 Setup.
TEST_F(e2_entity_test, when_the_ric_closes_the_association_during_the_e2_setup_then_the_agent_reconnects_at_once)
{
  node_component_config_collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
  task_worker.run_pending_tasks();
  e2agent->start();
  ASSERT_EQ(e2_client->nof_connection_requests, 1);

  for (unsigned i = 0; i != 2000; ++i) {
    tick();
  }
  e2_client->close_association_by_ric();
  tick();
  ASSERT_EQ(e2_client->nof_disconnections, 1);

  // One reconnection wait of 1 s after the loss, then a new association and a new E2 SETUP REQUEST.
  for (unsigned i = 0; i != 1010; ++i) {
    tick();
  }
  ASSERT_EQ(e2_client->nof_connection_requests, 2);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  // The RIC answers the E2 SETUP REQUEST sent over the new association.
  unsigned   transaction_id    = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message e2_setup_response = generate_e2_setup_response(transaction_id);
  e2_setup_response.pdu.successful_outcome()
      .value.e2setup_resp()
      ->ran_functions_accepted[0]
      ->ran_function_id_item()
      .ran_function_id = e2sm_kpm_asn1_packer::ran_func_id;
  e2agent->get_e2_interface().handle_message(e2_setup_response);
  ASSERT_TRUE(e2agent->is_ric_connected());

  // The reconnection that the loss scheduled finds the agent connected and leaves the association up.
  for (unsigned i = 0; i != 3000; ++i) {
    tick();
  }
  ASSERT_EQ(e2_client->nof_connection_requests, 2);
  ASSERT_TRUE(e2agent->is_ric_connected());
}

/// Without an answer of the RIC, the E2 agent closes the TNL association once the E2 Setup retries are exhausted and
/// sends a new E2 SETUP REQUEST over a new association.
TEST_F(e2_entity_test, when_e2_setup_gets_no_answer_then_the_agent_reconnects_and_sets_up_again)
{
  node_component_config_collector->deliver(e2_node_component_interface_type::f1, byte_buffer{}, byte_buffer{});
  task_worker.run_pending_tasks();
  e2agent->start();
  ASSERT_EQ(e2_client->nof_connection_requests, 1);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);

  // Default configuration: 1 request and 5 retries, each waiting 5 s for an answer, with back-offs of 1, 2, 4, 8 and
  // 16 s, then the reconnection wait of 1 s.
  for (unsigned i = 0; i < 6 * 5000 + 31000 + 1000 + 10; ++i) {
    tick();
  }
  ASSERT_EQ(e2_client->nof_connection_requests, 2);
  ASSERT_EQ(e2_client->nof_disconnections, 1);
  ASSERT_FALSE(e2agent->is_ric_connected());

  // The RIC answers the E2 SETUP REQUEST sent over the new association.
  unsigned   transaction_id    = get_transaction_id(e2_client->last_tx_e2_pdu.pdu).value();
  e2_message e2_setup_response = generate_e2_setup_response(transaction_id);
  e2_setup_response.pdu.successful_outcome()
      .value.e2setup_resp()
      ->ran_functions_accepted[0]
      ->ran_function_id_item()
      .ran_function_id = e2sm_kpm_asn1_packer::ran_func_id;
  e2agent->get_e2_interface().handle_message(e2_setup_response);
  ASSERT_TRUE(e2agent->is_ric_connected());
}

/// fill_asn1_e2ap_setup_request: with a vector containing a real node_cfg entry the component
/// bytes in the ASN.1 struct equal those provided; with an empty vector no entries are created.
TEST_F(e2_test, fill_e2ap_setup_request_uses_real_bytes_when_node_cfg_vector_provided)
{
  using namespace asn1::e2ap;

  cfg           = config_helpers::make_default_e2ap_config();
  cfg.gnb_du_id = static_cast<gnb_du_id_t>(42);

  uint8_t req_bytes[]  = {0xaa, 0xbb, 0xee};
  uint8_t resp_bytes[] = {0xdd, 0xee};

  e2_node_component_config node_cfg;
  node_cfg.interface_type = e2_node_component_interface_type::f1;
  node_cfg.request_part   = byte_buffer::create(req_bytes, req_bytes + sizeof(req_bytes)).value();
  node_cfg.response_part  = byte_buffer::create(resp_bytes, resp_bytes + sizeof(resp_bytes)).value();

  std::vector<e2_node_component_config> cfgs_real;
  cfgs_real.push_back(std::move(node_cfg));

  e2setup_request_s setup_real{};
  fill_asn1_e2ap_setup_request(test_logger, setup_real, cfg, *e2sm_mngr, cfgs_real);

  e2setup_request_s setup_empty{};
  fill_asn1_e2ap_setup_request(test_logger, setup_empty, cfg, *e2sm_mngr, {});

  ASSERT_FALSE(!setup_real->e2node_component_cfg_addition.size());
  // Empty vector: no component entries.
  ASSERT_TRUE(!setup_empty->e2node_component_cfg_addition.size());

  const auto& real_comp =
      setup_real->e2node_component_cfg_addition[0].value().e2node_component_cfg_addition_item().e2node_component_cfg;

  // Real-bytes path must reproduce the exact sizes supplied.
  ASSERT_EQ(real_comp.e2node_component_request_part.size(), sizeof(req_bytes));
  ASSERT_EQ(real_comp.e2node_component_resp_part.size(), sizeof(resp_bytes));

  // Verify all global_e2node_id fields are correctly encoded from e2ap_configuration.
  const auto& gnb = setup_real->global_e2node_id.gnb();
  ASSERT_EQ(gnb.global_gnb_id.plmn_id.to_number(), bcd_helper::plmn_string_to_bcd(cfg.plmn));
  ASSERT_EQ(gnb.global_gnb_id.gnb_id.gnb_id().to_number(), static_cast<uint64_t>(cfg.gnb_id.id));
  ASSERT_EQ(gnb.global_gnb_id.gnb_id.gnb_id().length(), static_cast<uint32_t>(cfg.gnb_id.bit_length));
  ASSERT_TRUE(gnb.gnb_du_id_present);
  ASSERT_EQ(gnb.gnb_du_id, to_underlying(cfg.gnb_du_id.value()));
  ASSERT_FALSE(gnb.gnb_cu_up_id_present);
}

namespace {

/// Returns the length of a packed E2AP PDU.
size_t packed_length(const asn1::e2ap::e2ap_pdu_c& pdu)
{
  byte_buffer   packed;
  asn1::bit_ref bref(packed);
  report_fatal_error_if_not(asn1::pack(bref, pdu) == asn1::OCUDUASN_SUCCESS, "Failed to pack the E2AP PDU");
  return packed.length();
}

} // namespace

/// An E2 SETUP REQUEST longer than the connection to the RIC takes is not sent: the procedure fails at once, with an
/// error that names the length, the limit and the remedy, instead of waiting for the answer to a request that the
/// SCTP gateway refuses. One that fits exactly is sent.
TEST_F(e2_test, e2_setup_request_longer_than_the_connection_takes_is_not_sent)
{
  const e2_message         setup = generate_e2_setup_request("1.3.6.1.4.1.53148.1.2.2.2");
  e2_setup_request_message request;
  request.request = setup.pdu.init_msg().value.e2setup_request();
  // The procedure sends the request with its own transaction ID, which packs to the same length.
  const size_t length = packed_length(setup.pdu);

  for (size_t max_length : {length - 1, length}) {
    e2_client->last_tx_e2_pdu = {};
    e2_client->max_length     = max_length;
    e2_impl limited(e2_impl_dependencies{.logger            = test_logger,
                                         .agent_notifier    = *agent_notifier,
                                         .timers            = factory,
                                         .e2_client         = *e2_client,
                                         .subscription_mngr = *e2_subscription_mngr,
                                         .e2sm_mngr         = *e2sm_mngr,
                                         .task_exec         = task_worker});
    ASSERT_TRUE(limited.handle_e2_tnl_connection_request());
    async_task<e2_setup_response_message>         t = limited.handle_e2_setup_request(request);
    lazy_task_launcher<e2_setup_response_message> t_launcher(t);

    if (max_length < length) {
      ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::nulltype);
      ASSERT_TRUE(t.ready());
      ASSERT_FALSE(t.get().success);
    } else {
      ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::init_msg);
      ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
                asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::e2setup_request);
      ASSERT_FALSE(t.ready());
    }
  }
}

/// A RIC SERVICE UPDATE longer than the connection to the RIC takes is not sent either: the procedure fails at once.
TEST_F(e2_test, ric_service_update_longer_than_the_connection_takes_is_not_sent)
{
  e2_ric_service_update_message update;
  e2_ran_function_update&       added = update.added.emplace_back();
  added.ran_function_id               = 4;
  added.oid                           = "1.3.6.1.4.1.53148.1.6.2.4";
  for (unsigned i = 0; i != 2000; ++i) {
    ASSERT_TRUE(added.definition.append(static_cast<uint8_t>('x')));
  }

  e2_client->max_length = 1000;
  e2_impl limited(e2_impl_dependencies{.logger            = test_logger,
                                       .agent_notifier    = *agent_notifier,
                                       .timers            = factory,
                                       .e2_client         = *e2_client,
                                       .subscription_mngr = *e2_subscription_mngr,
                                       .e2sm_mngr         = *e2sm_mngr,
                                       .task_exec         = task_worker});
  ASSERT_TRUE(limited.handle_e2_tnl_connection_request());
  async_task<bool>         t = limited.handle_ric_service_update_request(update);
  lazy_task_launcher<bool> t_launcher(t);

  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.type().value, asn1::e2ap::e2ap_pdu_c::types_opts::nulltype);
  ASSERT_TRUE(t.ready());
  ASSERT_FALSE(t.get());

  // Within the limit, the update is sent and waits for the RIC.
  e2_client->max_length = SCTP_MAX_PDU_LENGTH;
  e2_impl unlimited(e2_impl_dependencies{.logger            = test_logger,
                                         .agent_notifier    = *agent_notifier,
                                         .timers            = factory,
                                         .e2_client         = *e2_client,
                                         .subscription_mngr = *e2_subscription_mngr,
                                         .e2sm_mngr         = *e2sm_mngr,
                                         .task_exec         = task_worker});
  ASSERT_TRUE(unlimited.handle_e2_tnl_connection_request());
  async_task<bool>         t2 = unlimited.handle_ric_service_update_request(update);
  lazy_task_launcher<bool> t2_launcher(t2);
  ASSERT_EQ(e2_client->last_tx_e2_pdu.pdu.init_msg().value.type().value,
            asn1::e2ap::e2ap_elem_procs_o::init_msg_c::types_opts::ric_service_upd);
  ASSERT_FALSE(t2.ready());
}
