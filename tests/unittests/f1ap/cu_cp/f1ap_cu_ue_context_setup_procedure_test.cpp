// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "f1ap_cu_test_helpers.h"
#include "tests/test_doubles/f1ap/f1ap_test_messages.h"
#include "tests/test_doubles/utils/test_rng.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/adt/format.h"
#include "ocudu/asn1/f1ap/common.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include "ocudu/support/async/async_test_utils.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocucp;
using namespace asn1::f1ap;

const std::chrono::milliseconds procedure_timeout{100};

class f1ap_cu_ue_context_setup_test : public f1ap_cu_test
{
protected:
  f1ap_cu_ue_context_setup_test() : f1ap_cu_test(f1ap_configuration{.proc_timeout = procedure_timeout}) {}

  void start_procedure(const f1ap_ue_context_setup_request& req)
  {
    t = f1ap->handle_ue_context_setup_request(req, {});
    t_launcher.emplace(t);

    EXPECT_EQ(this->f1ap_pdu_notifier.last_f1ap_msg.pdu.init_msg().value.type().value,
              f1ap_elem_procs_o::init_msg_c::types::ue_context_setup_request);
  }

  bool was_ue_context_setup_request_sent() const
  {
    if (this->f1ap_pdu_notifier.last_f1ap_msg.pdu.type().value != f1ap_pdu_c::types::init_msg) {
      return false;
    }
    if (this->f1ap_pdu_notifier.last_f1ap_msg.pdu.init_msg().value.type().value !=
        asn1::f1ap::f1ap_elem_procs_o::init_msg_c::types_opts::ue_context_setup_request) {
      return false;
    }
    return true;
  }

  bool was_ue_context_setup_response_received() const
  {
    if (not t.ready()) {
      return false;
    }
    return t.get().success;
  }

  bool was_ue_context_setup_failure_received() const
  {
    if (not t.ready()) {
      return false;
    }

    return !t.get().success;
  }

  async_task<f1ap_ue_context_setup_response>                        t;
  std::optional<lazy_task_launcher<f1ap_ue_context_setup_response>> t_launcher;
};

TEST_F(f1ap_cu_ue_context_setup_test, when_request_sent_then_procedure_waits_for_response)
{
  // Start UE CONTEXT SETUP procedure.
  this->start_procedure(create_ue_context_setup_request({drb_id_t::drb1}));

  // The UE CONTEXT SETUP was sent to DU and F1AP-CU is waiting for response.
  ASSERT_TRUE(was_ue_context_setup_request_sent());
  ASSERT_FALSE(t.ready());
}

TEST_F(f1ap_cu_ue_context_setup_test, when_response_received_then_procedure_successful)
{
  // Start UE CONTEXT SETUP procedure and return back the response from the DU.
  this->start_procedure(create_ue_context_setup_request({drb_id_t::drb1}));
  f1ap_message response = test_helpers::generate_ue_context_setup_response(
      int_to_gnb_cu_ue_f1ap_id(0), int_to_gnb_du_ue_f1ap_id(test_rng::uniform_int<uint32_t>()));
  f1ap->handle_message(response);

  // The UE CONTEXT SETUP RESPONSE was received and the F1AP-CU completed the procedure.
  ASSERT_TRUE(was_ue_context_setup_response_received());
}

TEST_F(f1ap_cu_ue_context_setup_test, when_ue_setup_failure_received_then_procedure_unsuccessful)
{
  // Start UE CONTEXT SETUP procedure and return back the failure response from the DU.
  this->start_procedure(create_ue_context_setup_request({drb_id_t::drb1}));

  f1ap_message response = test_helpers::generate_ue_context_setup_failure(
      int_to_gnb_cu_ue_f1ap_id(0), int_to_gnb_du_ue_f1ap_id(test_rng::uniform_int<uint32_t>()));
  f1ap->handle_message(response);

  // The UE CONTEXT SETUP FAILURE was received and the F1AP-CU completed the procedure with failure.
  ASSERT_TRUE(was_ue_context_setup_failure_received());

  // The F1AP-CU removed the UE context that the procedure created.
  ASSERT_EQ(f1ap->get_nof_ues(), 0);
}

TEST_F(f1ap_cu_ue_context_setup_test, when_ue_setup_procedure_timeouts_then_procedure_unsuccessful)
{
  // Start UE CONTEXT SETUP procedure and return back the failure response from the DU.
  this->start_procedure(create_ue_context_setup_request({drb_id_t::drb1}));

  for (unsigned i = 0; i != procedure_timeout.count(); ++i) {
    ASSERT_FALSE(was_ue_context_setup_failure_received());
    this->tick();
  }
  ASSERT_TRUE(was_ue_context_setup_failure_received());
}

TEST_F(f1ap_cu_ue_context_setup_test, when_f1ap_stopped_while_ue_context_setup_in_flight_then_teardown_does_not_crash)
{
  this->start_procedure(create_ue_context_setup_request({drb_id_t::drb1}));
  ASSERT_FALSE(t.ready());

  async_task<void>         stop_task = f1ap->stop();
  lazy_task_launcher<void> stop_launcher(stop_task);

  ASSERT_TRUE(stop_task.ready());
}

TEST_F(f1ap_cu_ue_context_setup_test,
       when_f1ap_stop_cancels_ue_context_setup_and_caller_removes_ue_then_teardown_does_not_crash)
{
  // The caller removes the UE context when the UE context setup fails. The intra-CU handover does this for the target
  // UE.
  const f1ap_ue_context_setup_request req = create_ue_context_setup_request({drb_id_t::drb1});
  async_task<void>                    caller =
      launch_async([this, req, resp = f1ap_ue_context_setup_response{}](coro_context<async_task<void>>& ctx) mutable {
        CORO_BEGIN(ctx);
        CORO_AWAIT_VALUE(resp, f1ap->handle_ue_context_setup_request(req, {}));
        if (not resp.success) {
          f1ap->remove_ue_context(req.ue_index);
        }
        CORO_RETURN();
      });
  lazy_task_launcher<void> caller_launcher(caller);
  ASSERT_FALSE(caller.ready());
  ASSERT_EQ(f1ap->get_nof_ues(), 1);

  // The F1AP stop cancels the UE context setup. The caller removes the UE context in-line.
  async_task<void>         stop_task = f1ap->stop();
  lazy_task_launcher<void> stop_launcher(stop_task);

  ASSERT_TRUE(caller.ready());
  ASSERT_TRUE(stop_task.ready());
  ASSERT_EQ(f1ap->get_nof_ues(), 0);
}

TEST_F(f1ap_cu_ue_context_setup_test,
       when_ue_setup_failure_received_for_existing_ue_then_ue_context_is_kept_and_can_be_released)
{
  // Create the UE with an INITIAL UL RRC MESSAGE TRANSFER.
  const test_ue& ue = create_ue(int_to_gnb_du_ue_f1ap_id(41255));

  // Start UE CONTEXT SETUP procedure for the existing UE and return back the failure response from the DU.
  f1ap_ue_context_setup_request req = create_ue_context_setup_request({drb_id_t::drb1});
  req.ue_index                      = ue.ue_index;
  this->start_procedure(req);

  f1ap_message response =
      test_helpers::generate_ue_context_setup_failure(int_to_gnb_cu_ue_f1ap_id(0), ue.du_ue_id.value());
  f1ap->handle_message(response);
  ASSERT_TRUE(was_ue_context_setup_failure_received());

  // The F1AP-CU keeps the UE context, because the DU also keeps it.
  ASSERT_EQ(f1ap->get_nof_ues(), 1);

  // The UE release sends the UE CONTEXT RELEASE COMMAND to the DU.
  f1ap_ue_context_release_command rel_cmd;
  rel_cmd.ue_index = ue.ue_index;
  rel_cmd.cause    = f1ap_cause_radio_network_t::unspecified;

  async_task<cu_cp_ue_index_t>         rel_task = f1ap->handle_ue_context_release_command(rel_cmd);
  lazy_task_launcher<cu_cp_ue_index_t> rel_launcher(rel_task);
  ASSERT_EQ(this->f1ap_pdu_notifier.last_f1ap_msg.pdu.init_msg().value.type().value,
            f1ap_elem_procs_o::init_msg_c::types::ue_context_release_cmd);
}

TEST_F(f1ap_cu_ue_context_setup_test, when_ue_setup_procedure_timeouts_for_existing_ue_then_ue_context_is_kept)
{
  // Create the UE with an INITIAL UL RRC MESSAGE TRANSFER.
  const test_ue& ue = create_ue(int_to_gnb_du_ue_f1ap_id(41255));

  // Start UE CONTEXT SETUP procedure for the existing UE and let it time out.
  f1ap_ue_context_setup_request req = create_ue_context_setup_request({drb_id_t::drb1});
  req.ue_index                      = ue.ue_index;
  this->start_procedure(req);

  for (unsigned i = 0; i != procedure_timeout.count(); ++i) {
    this->tick();
  }
  ASSERT_TRUE(was_ue_context_setup_failure_received());

  // The F1AP-CU keeps the UE context, because the DU can still have it.
  ASSERT_EQ(f1ap->get_nof_ues(), 1);
}

// Seam msg.copy: every F1AP message that the CU-CP sends or receives is copied as encoded, with its procedure, its
// direction and the UE identifiers that it carries, while the seam is armed.
TEST_F(f1ap_cu_ue_context_setup_test, f1ap_messages_reach_the_message_copy_seam_only_while_it_is_armed)
{
  using rec = seams::msg_copy_record;
  seams::msg_copy_collector collector;
  // The DRB of the test request has no QoS flow and does not encode: a request without DRB does.
  this->start_procedure(create_ue_context_setup_request({}));
  ASSERT_EQ(collector.drain(), 1U);
  const rec& request = *collector.records[0];
  EXPECT_EQ(request.interface, rec::interface_f1ap);
  EXPECT_EQ(request.direction, rec::direction_outgoing);
  EXPECT_EQ(request.message_type, rec::message_initiating);
  EXPECT_EQ(request.procedure_code, ASN1_F1AP_ID_UE_CONTEXT_SETUP);
  EXPECT_NE(request.valid & rec::valid_gnb_cu_ue_f1ap_id, 0U);
  EXPECT_NE(request.valid & rec::valid_cu_cp_ue_index, 0U);
  EXPECT_EQ(request.cu_cp_ue_index, 19U);
  EXPECT_EQ(request.flags & rec::flag_truncated, 0U);
  {
    // The copy is the message as encoded on the wire.
    byte_buffer   expected;
    asn1::bit_ref bref(expected);
    ASSERT_EQ(asn1::pack(bref, this->f1ap_pdu_notifier.last_f1ap_msg.pdu), asn1::OCUDUASN_SUCCESS);
    EXPECT_EQ(seams::msg_copy_collector::octets(request), std::vector<uint8_t>(expected.begin(), expected.end()));
    EXPECT_EQ(request.message_bytes, expected.length());
  }

  const gnb_cu_ue_f1ap_id_t cu_ue_id{request.gnb_cu_ue_f1ap_id};
  f1ap_message response = test_helpers::generate_ue_context_setup_response(cu_ue_id, int_to_gnb_du_ue_f1ap_id(77));
  f1ap->handle_message(response);
  tick();
  ASSERT_EQ(collector.drain(), 1U);
  const rec& answer = *collector.records[1];
  EXPECT_EQ(answer.interface, rec::interface_f1ap);
  EXPECT_EQ(answer.direction, rec::direction_incoming);
  EXPECT_EQ(answer.message_type, rec::message_successful);
  EXPECT_EQ(answer.procedure_code, ASN1_F1AP_ID_UE_CONTEXT_SETUP);
  EXPECT_NE(answer.valid & rec::valid_gnb_du_ue_f1ap_id, 0U);
  EXPECT_EQ(answer.gnb_du_ue_f1ap_id, 77U);
  EXPECT_EQ(answer.gnb_cu_ue_f1ap_id, request.gnb_cu_ue_f1ap_id);
  EXPECT_EQ(answer.cu_cp_ue_index, 19U);
  EXPECT_GT(answer.copied_bytes, 0U);
  ASSERT_TRUE(was_ue_context_setup_response_received());
}

// A message sent while seam msg.copy is not armed is not copied.
TEST_F(f1ap_cu_ue_context_setup_test, f1ap_messages_sent_while_the_message_copy_seam_is_unarmed_are_not_copied)
{
  {
    seams::msg_copy_collector discard;
  }
  this->start_procedure(create_ue_context_setup_request({drb_id_t::drb1}));
  seams::msg_copy_collector collector;
  EXPECT_EQ(collector.drain(), 0U);
}
