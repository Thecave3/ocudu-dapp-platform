// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief The CONTROL services of the Lower Layers Control RAN function on a scheduler, as an xApp uses them over E2
/// and a dApp over E3: one executor, the same actuation and the same outcome on both interfaces.

#include "scheduler_llc_e2_e3_test_bench.h"
#include "tests/unittests/ran_functions/llc/llc_control_test_helpers.h"
#include "tests/unittests/scheduler/test_utils/result_test_helpers.h"
#include "ocudu/ran/resource_allocation/resource_allocation_frequency.h"

namespace {

/// Answer of the E2 agent to a RIC Control Request.
struct e2_control_answer {
  bool                 acknowledged = false;
  std::vector<uint8_t> outcome;
  cause_c              cause;
  /// RIC Call Process ID of the answer, if it carries one.
  std::optional<std::vector<uint8_t>> call_process_id;
  /// Number of the slot run of the test at which the answer was seen.
  unsigned at_slot = 0;
};

/// The octets of a control outcome without its received timestamp, which is the time of reception.
std::vector<uint8_t> without_received_timestamp(const std::vector<uint8_t>& outcome)
{
  e2sm_llc_ctrl_outcome_s decoded;
  EXPECT_TRUE(unpack(decoded, outcome));
  decoded.received_timestamp                 = {};
  decoded.dl_sched_params.received_timestamp = {};
  return pack(decoded);
}

class scheduler_llc_control_test : public scheduler_llc_e2_e3_test
{
protected:
  static constexpr uint8_t drb = 4;

  explicit scheduler_llc_control_test(llc_bench_authority authority = {true, true, true}) :
    scheduler_llc_e2_e3_test(authority)
  {
    if (!dapp) {
      return;
    }
    setup = dapp->setup();
    EXPECT_TRUE(setup.has_value());
    dapp->set_timeout(std::chrono::milliseconds(20));
  }

  const e3ap_ran_function_definition* e3_function() const
  {
    for (const auto& candidate : setup->ran_functions) {
      if (candidate.ran_function_name == "E3SM-LLC") {
        return &candidate;
      }
    }
    return nullptr;
  }

  slot_point_extended now() const
  {
    slot_clock_reading clock;
    EXPECT_TRUE(control->read_clock(clock));
    return to_slot_point_extended(clock.slot);
  }

  slot_info_s slot_after(unsigned lead) const
  {
    const slot_point_extended target = now() + lead;
    slot_info_s               info;
    info.sfn        = static_cast<uint16_t>(target.sfn());
    info.scs        = slot_info_s::scs_e::scs_30;
    info.slot_index = static_cast<uint8_t>(target.slot_index());
    return info;
  }

  /// Runs one slot with data waiting for the data radio bearer of both UEs, and returns the bytes of new
  /// transmissions that the decision gives to that bearer of each.
  std::array<unsigned, 2> run_loaded_slot()
  {
    for (unsigned ue = 0; ue != 2; ++ue) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(ue), uint_to_lcid(drb), 20000});
    }
    run_slot();
    ++nof_slots;
    task_worker.run_pending_tasks();
    std::array<unsigned, 2> bytes{};
    for (const auto& grant : last_sched_result()->dl.ue_grants) {
      if (not grant.pdsch_cfg.codewords[0].new_data) {
        continue;
      }
      for (const auto& lc : grant.tb_list[0].lc_chs_to_sched) {
        if (lc.lcid == uint_to_lcid(drb)) {
          bytes[grant.context.ue_index] += lc.sched_bytes;
        }
      }
    }
    return bytes;
  }

  /// Sends a RIC Control Request for the function.
  void e2_send_control(const std::vector<uint8_t>& header,
                       const std::vector<uint8_t>& message,
                       uint32_t                    requestor_id    = 7,
                       bool                        ack             = true,
                       bool                        call_process_id = false)
  {
    e2_message msg;
    msg.pdu.set_init_msg().load_info_obj(ASN1_E2AP_ID_RIC_CTRL);
    ric_ctrl_request_s& req              = msg.pdu.init_msg().value.ric_ctrl_request();
    req->ran_function_id                 = e2_ran_function_id;
    req->ric_request_id.ric_requestor_id = requestor_id;
    req->ric_request_id.ric_instance_id  = 0;
    req->ric_ctrl_hdr                    = byte_buffer::create(header).value();
    req->ric_ctrl_msg                    = byte_buffer::create(message).value();
    req->ric_ctrl_ack_request_present    = true;
    req->ric_ctrl_ack_request.value      = ack ? ric_ctrl_ack_request_e::ack : ric_ctrl_ack_request_e::no_ack;
    if (call_process_id) {
      req->ric_call_process_id_present = true;
      req->ric_call_process_id         = byte_buffer::create(std::vector<uint8_t>{0x01, 0x02}).value();
    }
    e2agent->get_e2_interface().handle_message(msg);
    task_worker.run_pending_tasks();
  }

  /// Takes the answer of the agent to the control of a requestor, if the RIC holds one.
  std::optional<e2_control_answer> e2_take_answer(uint32_t requestor_id = 7)
  {
    task_worker.run_pending_tasks();
    for (auto it = ric.tx_pdus.begin(); it != ric.tx_pdus.end(); ++it) {
      e2_control_answer answer;
      answer.at_slot = nof_slots;
      if (it->pdu.type().value == e2ap_pdu_c::types_opts::successful_outcome and
          it->pdu.successful_outcome().value.type().value ==
              e2ap_elem_procs_o::successful_outcome_c::types_opts::ric_ctrl_ack) {
        const ric_ctrl_ack_s& ack = it->pdu.successful_outcome().value.ric_ctrl_ack();
        if (ack->ric_request_id.ric_requestor_id != requestor_id) {
          continue;
        }
        answer.acknowledged = true;
        if (ack->ric_ctrl_outcome_present) {
          answer.outcome = to_octets(ack->ric_ctrl_outcome);
        }
      } else if (it->pdu.type().value == e2ap_pdu_c::types_opts::unsuccessful_outcome and
                 it->pdu.unsuccessful_outcome().value.type().value ==
                     e2ap_elem_procs_o::unsuccessful_outcome_c::types_opts::ric_ctrl_fail) {
        const ric_ctrl_fail_s& fail = it->pdu.unsuccessful_outcome().value.ric_ctrl_fail();
        if (fail->ric_request_id.ric_requestor_id != requestor_id) {
          continue;
        }
        answer.cause = fail->cause;
        if (fail->ric_call_process_id_present) {
          answer.call_process_id = to_octets(fail->ric_call_process_id);
        }
        if (fail->ric_ctrl_outcome_present) {
          answer.outcome = to_octets(fail->ric_ctrl_outcome);
        }
      } else {
        continue;
      }
      ric.tx_pdus.erase(it);
      return answer;
    }
    return std::nullopt;
  }

  /// Runs loaded slots until the agent answers the control of a requestor. The outcome of the core reaches the E2
  /// executor from another thread, thus the test also waits a little between two slots.
  std::optional<e2_control_answer> e2_wait_answer(uint32_t requestor_id = 7, unsigned max_slots = 400)
  {
    for (unsigned i = 0; i != max_slots; ++i) {
      for (unsigned attempt = 0; attempt != 20; ++attempt) {
        if (auto answer = e2_take_answer(requestor_id)) {
          return answer;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
      }
      service_history.push_back(run_loaded_slot());
    }
    return std::nullopt;
  }

  /// Posts a control of the dApp for the function.
  void e3_send_control(uint16_t                        control_id,
                       const std::vector<uint8_t>&     header,
                       const std::vector<uint8_t>&     message,
                       std::optional<e3ap_time_target> target   = std::nullopt,
                       std::optional<uint32_t>         validity = std::nullopt)
  {
    asn1::e3sm_llc::e3_llc_ctrl_data_s data;
    EXPECT_TRUE(data.ctrl_hdr.append(span<const uint8_t>(header)));
    EXPECT_TRUE(data.ctrl_msg.append(span<const uint8_t>(message)));
    e3ap_dapp_control_action action;
    action.dapp_identifier         = dapp->dapp_id;
    action.ran_function_identifier = e3sm_llc_ran_function_id;
    action.control_identifier      = control_id;
    action.action_data             = pack_llc(data);
    action.request_ack             = true;
    action.target_time             = target;
    action.validity_slots          = validity;
    const uint64_t before          = service->get_control_stats().nof_controls;
    EXPECT_NE(dapp->post(action), 0U);
    // The control travels over SCTP to the worker of the agent: the slots of the test go on once the core has it. A
    // control that the agent refuses itself never reaches the core.
    for (unsigned i = 0; i != 50 and service->get_control_stats().nof_controls == before; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  /// Runs loaded slots until the agent answers the control of the dApp.
  std::optional<e3ap_control_response> e3_wait_answer(unsigned max_slots = 400)
  {
    for (unsigned i = 0; i != max_slots; ++i) {
      if (auto response = dapp->receive_as<e3ap_control_response>()) {
        response_slot = nof_slots;
        return response;
      }
      service_history.push_back(run_loaded_slot());
    }
    return dapp->receive_as<e3ap_control_response>();
  }

  /// Bytes that the bearer of a UE got in the slot runs [first, last) of the history. Slot run i decides the slot
  /// i + 1 slots after the history began.
  unsigned served(unsigned ue, size_t first, size_t last) const
  {
    unsigned bytes = 0;
    for (size_t i = first; i < last and i < service_history.size(); ++i) {
      bytes += service_history[i][ue];
    }
    return bytes;
  }

  /// Runs loaded slots and returns the bytes that the bearer of a UE got in them. The cell is TDD and the scheduler
  /// does not serve every UE in every slot, thus service is looked at over a number of slots.
  unsigned served_in_next_slots(unsigned ue, unsigned count)
  {
    unsigned bytes = 0;
    for (unsigned i = 0; i != count; ++i) {
      bytes += run_loaded_slot()[ue];
    }
    return bytes;
  }

  /// Bytes that the bearer of each UE got in each of the loaded slots that a wait ran.
  std::vector<std::array<unsigned, 2>> service_history;
  std::optional<e3ap_setup_response>   setup;
  unsigned                             nof_slots     = 0;
  unsigned                             response_slot = 0;
};

class scheduler_llc_control_e2_only_test : public scheduler_llc_control_test
{
protected:
  scheduler_llc_control_e2_only_test() : scheduler_llc_control_test({true, true, false}) {}
};

class scheduler_llc_control_e3_only_test : public scheduler_llc_control_test
{
protected:
  scheduler_llc_control_e3_only_test() : scheduler_llc_control_test({true, false, true}) {}
};

class scheduler_llc_control_no_core_authority_test : public scheduler_llc_control_test
{
protected:
  scheduler_llc_control_no_core_authority_test() : scheduler_llc_control_test({false, true, true}) {}
};

class scheduler_llc_control_watchdog_test : public scheduler_llc_control_test
{
protected:
  scheduler_llc_control_watchdog_test() : scheduler_llc_control_test({true, true, true, 30}) {}
};

/// Decodes the RAN function definition that the E2 Setup Request of the agent announces for the function.
e2sm_llc_ran_function_definition_s e2_definition(const e2_message&     setup_request,
                                                 std::vector<uint8_t>* octets = nullptr)
{
  e2sm_llc_ran_function_definition_s definition;
  for (const auto& item : setup_request.pdu.init_msg().value.e2setup_request()->ran_functions_added) {
    if (item.value().ran_function_item().ran_function_id == 5) {
      const std::vector<uint8_t> encoded = to_octets(item.value().ran_function_item().ran_function_definition);
      EXPECT_TRUE(unpack(definition, encoded));
      if (octets != nullptr) {
        *octets = encoded;
      }
    }
  }
  return definition;
}

// Both adapters advertise the CONTROL style when the node gives them the authority.
TEST_F(scheduler_llc_control_test, both_interfaces_advertise_the_control_style_with_the_authority)
{
  std::vector<uint8_t>                     e2_octets;
  const e2sm_llc_ran_function_definition_s e2 = e2_definition(e2_setup_request, &e2_octets);
  ASSERT_FALSE(e2.ric_ctrl_style_list.empty());
  EXPECT_EQ(e2.ric_ctrl_style_list[0].ric_ctrl_style_type, 1);
  EXPECT_EQ(e2.ric_ctrl_style_list[0].ric_ctrl_style_name.to_string(), "Logical Channels Handling Control");

  const e3ap_ran_function_definition* e3 = e3_function();
  ASSERT_NE(e3, nullptr);
  ASSERT_FALSE(e3->control_identifiers.empty());
  EXPECT_EQ(e3->control_identifiers[0], 1);
  EXPECT_EQ(e3->control_identifiers.size(), e2.ric_ctrl_style_list.size());
  ASSERT_EQ(e2.ric_ctrl_style_list.size(), 2U);
  EXPECT_EQ(e2.ric_ctrl_style_list[1].ric_ctrl_style_type, 2);
  EXPECT_EQ(e2.ric_ctrl_style_list[1].ric_ctrl_style_name.to_string(), "Scheduling Parameters Control");
  ASSERT_EQ(e2.ric_ctrl_style_list[1].ric_ctrl_action_list.size(), 1U);
  EXPECT_EQ(e2.ric_ctrl_style_list[1].ric_ctrl_action_list[0].ric_ctrl_action_name.to_string(),
            "DL Scheduling Parameters Control");
  EXPECT_EQ(e3->control_identifiers, (std::vector<uint16_t>{1, 2}));
  // The dApp reads the function definition that the xApp reads.
  EXPECT_EQ(e3->ran_function_data, e2_octets);
}

TEST_F(scheduler_llc_control_e2_only_test, an_interface_without_the_authority_advertises_and_accepts_no_control)
{
  EXPECT_FALSE(e2_definition(e2_setup_request).ric_ctrl_style_list.empty());
  const e3ap_ran_function_definition* e3 = e3_function();
  ASSERT_NE(e3, nullptr);
  EXPECT_TRUE(e3->control_identifiers.empty());
  e2sm_llc_ran_function_definition_s e3_definition;
  ASSERT_TRUE(unpack(e3_definition, e3->ran_function_data));
  EXPECT_TRUE(e3_definition.ric_ctrl_style_list.empty());

  // The agent refuses a control identifier that the function does not advertise.
  e3_send_control(1, pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))));
  const auto response = e3_wait_answer(20);
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->response_code, e3ap_response_code::negative);
  EXPECT_GT(served_in_next_slots(0, 20), 0U) << "Nothing was delegated";
}

TEST_F(scheduler_llc_control_e3_only_test, the_e2_agent_without_the_authority_fails_a_control_request)
{
  EXPECT_TRUE(e2_definition(e2_setup_request).ric_ctrl_style_list.empty());
  ASSERT_NE(e3_function(), nullptr);
  EXPECT_FALSE(e3_function()->control_identifiers.empty());

  e2_send_control(pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))));
  const auto answer = e2_wait_answer(7, 20);
  ASSERT_TRUE(answer.has_value());
  EXPECT_FALSE(answer->acknowledged);
  EXPECT_EQ(answer->cause.ric_request().value, cause_ric_request_e::action_not_supported);
  EXPECT_GT(served_in_next_slots(0, 20), 0U) << "Nothing was delegated";
}

// No function of the node serves INSERT: a control with a RIC Call Process ID is refused by the RIC Control procedure,
// the core never sees it, and the failure echoes the identifier.
TEST_F(scheduler_llc_control_test, a_control_with_a_call_process_id_is_refused_and_nothing_is_delegated)
{
  e2_send_control(
      pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))), 7, true, true);
  const auto answer = e2_wait_answer(7, 20);
  ASSERT_TRUE(answer.has_value());
  EXPECT_FALSE(answer->acknowledged);
  EXPECT_EQ(answer->cause.ric_request().value, cause_ric_request_e::ric_call_process_id_invalid);
  EXPECT_EQ(answer->call_process_id, (std::vector<uint8_t>{0x01, 0x02}));
  EXPECT_TRUE(answer->outcome.empty());
  EXPECT_GT(served_in_next_slots(0, 20), 0U) << "Nothing was delegated";
}

// Without the authority the function serves no control: the answer to any control, with a RIC Call Process ID too,
// is the one of a control that the function does not serve.
TEST_F(scheduler_llc_control_e3_only_test, a_control_with_a_call_process_id_gets_the_answer_of_any_control)
{
  e2_send_control(
      pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))), 7, true, true);
  const auto answer = e2_wait_answer(7, 20);
  ASSERT_TRUE(answer.has_value());
  EXPECT_FALSE(answer->acknowledged);
  EXPECT_EQ(answer->cause.ric_request().value, cause_ric_request_e::action_not_supported);
}

TEST_F(scheduler_llc_control_no_core_authority_test, switches_of_the_interfaces_alone_give_no_authority)
{
  EXPECT_TRUE(e2_definition(e2_setup_request).ric_ctrl_style_list.empty());
  ASSERT_NE(e3_function(), nullptr);
  EXPECT_TRUE(e3_function()->control_identifiers.empty());
}

// The channel is held from exactly its starting slot to exactly its release slot, and the RIC Control
// Acknowledge leaves when the scheduler has passed the last of them.
TEST_F(scheduler_llc_control_test,
       e2_control_holds_the_channel_from_its_starting_slot_and_is_acknowledged_after_its_last)
{
  for (unsigned i = 0; i != 10; ++i) {
    run_loaded_slot();
  }
  const unsigned hold_lead    = 12;
  const unsigned release_lead = 42;
  e2_send_control(pack_control_header(1, 1),
                  pack_lc_handling(hold(100, {drb}, slot_after(hold_lead), {drb}, slot_after(release_lead))));
  EXPECT_FALSE(e2_take_answer().has_value()) << "The acknowledge waits for the scheduler";

  const auto answer = e2_wait_answer();
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->acknowledged);
  // Slot run i of the wait decides the slot i + 1 slots after the control was sent.
  ASSERT_GE(service_history.size(), release_lead);
  EXPECT_LE(service_history.size(), release_lead + 2U) << "The acknowledge follows the release slot at once";
  EXPECT_GT(served(0, 0, hold_lead - 1), 0U) << "The channel is served up to its starting slot";
  EXPECT_EQ(served(0, hold_lead - 1, release_lead - 1), 0U) << "The channel is held from its starting slot on";
  EXPECT_GT(served(1, hold_lead - 1, release_lead - 1), 0U) << "The other UE keeps its service";
  // After the release the DU serves the channel again.
  EXPECT_GT(served_in_next_slots(0, 20), 0U);

  e2sm_llc_ctrl_outcome_s outcome;
  ASSERT_TRUE(unpack(outcome, answer->outcome));
  EXPECT_EQ(outcome.ctrl_type, e2sm_llc_ctrl_outcome_s::ctrl_type_e::lc_handling);
  EXPECT_EQ(service->get_control_stats().nof_executed, 1U);
}

// The same control over E2 and over E3 gives the same actuation and the same outcome octets.
TEST_F(scheduler_llc_control_test, the_same_control_over_e2_and_e3_gives_the_same_actuation_and_outcome)
{
  for (unsigned i = 0; i != 10; ++i) {
    run_loaded_slot();
  }
  const unsigned hold_lead    = 12;
  const unsigned release_lead = 42;
  const auto     make_control = [&]() {
    return pack_lc_handling(hold(100, {drb}, slot_after(hold_lead), {drb}, slot_after(release_lead)));
  };
  const std::vector<uint8_t> header = pack_control_header(1, 1);
  // Both controls are sent at the same slot of the TDD pattern, so that the same slots can carry data.
  const auto align = [this]() {
    while (now().slot_index() != 0) {
      run_loaded_slot();
    }
  };

  // Over E2.
  align();
  e2_send_control(header, make_control());
  const auto e2_answer = e2_wait_answer();
  ASSERT_TRUE(e2_answer.has_value());
  ASSERT_TRUE(e2_answer->acknowledged);
  ASSERT_GE(service_history.size(), release_lead);
  const unsigned    e2_answer_slots = static_cast<unsigned>(service_history.size());
  std::vector<bool> e2_held;
  for (unsigned i = 0; i != release_lead; ++i) {
    e2_held.push_back(service_history[i][0] == 0);
  }
  EXPECT_GT(served(0, 0, hold_lead - 1), 0U);
  EXPECT_EQ(served(0, hold_lead - 1, release_lead - 1), 0U);
  service_history.clear();
  EXPECT_GT(served_in_next_slots(0, 20), 0U);

  // The same octets over E3, built for the slots of now.
  align();
  e3_send_control(1, header, make_control());
  const auto e3_answer = e3_wait_answer();
  ASSERT_TRUE(e3_answer.has_value());
  ASSERT_EQ(e3_answer->response_code, e3ap_response_code::positive) << e3_answer->detail;
  ASSERT_GE(service_history.size(), release_lead);
  std::vector<bool> e3_held;
  for (unsigned i = 0; i != release_lead; ++i) {
    e3_held.push_back(service_history[i][0] == 0);
  }

  // The same actuation: the channel is held from the same slot to the same slot relative to the control, and the
  // answer leaves after the same slot.
  EXPECT_GT(served(0, 0, hold_lead - 1), 0U);
  EXPECT_EQ(served(0, hold_lead - 1, release_lead - 1), 0U);
  for (unsigned i = hold_lead - 1; i != release_lead - 1; ++i) {
    EXPECT_TRUE(e2_held[i] and e3_held[i]) << "slot +" << i + 1;
  }
  EXPECT_NEAR(static_cast<double>(e2_answer_slots), static_cast<double>(service_history.size()), 2.0);
  // The slot of the application, which E3 states, is the starting slot of the control.
  ASSERT_TRUE(e3_answer->applied_time.has_value());
  const slot_point_extended applied = now() - (static_cast<unsigned>(service_history.size()) - hold_lead);
  EXPECT_EQ(e3_answer->applied_time->frame, applied.sfn());
  EXPECT_EQ(e3_answer->applied_time->slot, applied.slot_index());
  // The same outcome: the octets differ in the received timestamp, which is the time of each reception, and in
  // nothing else.
  ASSERT_FALSE(e2_answer->outcome.empty());
  EXPECT_EQ(e2_answer->outcome.size(), e3_answer->control_outcome.size());
  EXPECT_EQ(without_received_timestamp(e2_answer->outcome), without_received_timestamp(e3_answer->control_outcome));
  e2sm_llc_ctrl_outcome_s e2_outcome;
  e2sm_llc_ctrl_outcome_s e3_outcome;
  ASSERT_TRUE(unpack(e2_outcome, e2_answer->outcome));
  ASSERT_TRUE(unpack(e3_outcome, e3_answer->control_outcome));
  EXPECT_LE(e2_outcome.received_timestamp, e3_outcome.received_timestamp) << "The E2 control was received first";
}

TEST_F(scheduler_llc_control_test, e2_controls_that_are_not_executed_fail_with_a_cause)
{
  const std::vector<uint8_t> header = pack_control_header(1, 1);
  const auto                 failed = [this](const std::vector<uint8_t>& hdr, const std::vector<uint8_t>& msg) {
    e2_send_control(hdr, msg);
    const auto answer = e2_wait_answer(7, 10);
    EXPECT_TRUE(answer.has_value());
    EXPECT_FALSE(answer.has_value() and answer->acknowledged);
    return answer.value_or(e2_control_answer{});
  };
  // A slot that has passed: the received timestamp accompanies the failure.
  e2_control_answer answer = failed(header, pack_lc_handling(hold(100, {drb}, slot_after(0), {1}, slot_after(0))));
  EXPECT_EQ(answer.cause.ric_request().value, cause_ric_request_e::ctrl_failed_to_execute);
  EXPECT_FALSE(answer.outcome.empty());
  // A message that is not a control message, a signalling bearer, another style.
  answer = failed(header, {0xff, 0xff, 0xff});
  EXPECT_EQ(answer.cause.ric_request().value, cause_ric_request_e::ctrl_msg_invalid);
  answer = failed(header, pack_lc_handling(hold(100, {2}, slot_after(6), {1}, slot_after(6))));
  EXPECT_EQ(answer.cause.ric_request().value, cause_ric_request_e::ctrl_msg_invalid);
  answer = failed(pack_control_header(9, 1), pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))));
  EXPECT_EQ(answer.cause.ric_request().value, cause_ric_request_e::action_not_supported);
  // A UE that the DU does not have.
  answer = failed(header, pack_lc_handling(hold(555, {drb}, slot_after(6), {1}, slot_after(6))));
  EXPECT_EQ(answer.cause.ric_request().value, cause_ric_request_e::ctrl_failed_to_execute);
  // A channel that is not a data radio bearer of the UE: the scheduler refuses it at its slot.
  answer = failed(header, pack_lc_handling(hold(100, {9}, slot_after(4), {1}, slot_after(4))));
  EXPECT_EQ(answer.cause.ric_request().value, cause_ric_request_e::ctrl_failed_to_execute);

  EXPECT_GT(served_in_next_slots(0, 20), 0U) << "Nothing was delegated";
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 0U);
}

TEST_F(scheduler_llc_control_test, e2_control_without_acknowledge_request_is_executed_and_not_answered)
{
  e2_send_control(
      pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(4), {1}, slot_after(4))), 7, false);
  EXPECT_FALSE(e2_wait_answer(7, 30).has_value());
  EXPECT_EQ(served(0, 3, 30), 0U) << "The channel is held";
  EXPECT_GT(served(1, 3, 30), 0U);
  EXPECT_EQ(service->get_control_stats().nof_executed, 1U);
}

// A control that waits for a far slot holds up neither a later control nor a subscription.
TEST_F(scheduler_llc_control_test, e2_controls_run_beside_each_other_and_beside_the_other_procedures)
{
  e2_send_control(
      pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(300), {1}, slot_after(300))), 1);
  e2_send_control(pack_control_header(1, 1), pack_lc_handling(hold(101, {drb}, slot_after(5), {1}, slot_after(5))), 2);
  const auto near = e2_wait_answer(2, 40);
  ASSERT_TRUE(near.has_value()) << "The second control is answered while the first one waits";
  EXPECT_TRUE(near->acknowledged);
  EXPECT_FALSE(e2_take_answer(1).has_value());

  ric.tx_pdus.clear();
  const e2_message subscribed =
      e2_subscribe(9, periodic_trigger(10), measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status}));
  EXPECT_EQ(subscribed.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);

  const auto far = e2_wait_answer(1, 400);
  ASSERT_TRUE(far.has_value());
  EXPECT_TRUE(far->acknowledged);
}

// The targetTime and validitySlots of the E3 envelope; appliedTime is the slot of the application.
TEST_F(scheduler_llc_control_test, e3_control_with_target_and_validity_holds_the_channel_for_exactly_those_slots)
{
  for (unsigned i = 0; i != 10; ++i) {
    run_loaded_slot();
  }
  const unsigned            lead     = 12;
  const unsigned            validity = 30;
  const slot_point_extended target   = now() + lead;
  e3ap_radio_time           when;
  when.frame           = static_cast<uint16_t>(target.sfn());
  when.slot            = static_cast<uint16_t>(target.slot_index());
  when.slots_per_frame = 20;
  when.hyper_frame     = static_cast<uint16_t>(target.hyper_sfn());
  // The starting slots of the message lie in the past: with a target they are not read.
  e3_send_control(1,
                  pack_control_header(1, 1),
                  pack_lc_handling(hold(101, {drb}, slot_after(0), {1}, slot_after(0))),
                  e3ap_time_target{when},
                  validity);
  const auto response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->applied_time.has_value());
  EXPECT_EQ(response->applied_time->frame, when.frame);
  EXPECT_EQ(response->applied_time->slot, when.slot);
  EXPECT_EQ(response->applied_time->hyper_frame, when.hyper_frame);
  EXPECT_TRUE(response->applied_time->utc_ns.has_value());
  EXPECT_LE(service_history.size(), lead + 2U) << "The response follows the target slot at once";
  e2sm_llc_ctrl_outcome_s outcome;
  ASSERT_TRUE(unpack(outcome, response->control_outcome));

  while (service_history.size() < lead + validity + 20) {
    service_history.push_back(run_loaded_slot());
  }
  EXPECT_GT(served(1, 0, lead - 1), 0U) << "The channel is served up to the target slot";
  EXPECT_EQ(served(1, lead - 1, lead + validity - 1), 0U) << "The channel is held for the validity";
  EXPECT_GT(served(0, lead - 1, lead + validity - 1), 0U) << "The other UE keeps its service";
  EXPECT_GT(served(1, lead + validity - 1, service_history.size()), 0U)
      << "The channel returned to the DU when its validity ended";
  // The executor learns of the end from the scheduler.
  for (unsigned i = 0; i != 200 and service->get_control_stats().nof_delegated_channels != 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 0U);
  EXPECT_EQ(service->get_control_stats().nof_delegation_ends, 1U);
}

TEST_F(scheduler_llc_control_test, e3_control_that_comes_too_late_is_refused_with_target_time_missed)
{
  const slot_time seen = to_slot_time(now());
  // One slot ahead is closer than the minimum lead of two slots.
  e3_send_control(1,
                  pack_control_header(1, 1),
                  pack_lc_handling(hold(101, {drb}, slot_after(0), {1}, slot_after(0))),
                  e3ap_time_target{e3ap_relative_slots{1}});
  auto response = dapp->receive_as<e3ap_control_response>();
  for (unsigned i = 0; i != 100 and not response.has_value(); ++i) {
    response = dapp->receive_as<e3ap_control_response>();
  }
  ASSERT_TRUE(response.has_value()) << "A late control is answered without a slot of the scheduler";
  EXPECT_EQ(response->response_code, e3ap_response_code::negative);
  ASSERT_TRUE(response->cause.has_value());
  EXPECT_EQ(*response->cause, e3ap_cause::target_time_missed);

  // Without a target, a starting slot of the message that has passed: the response states the slot seen.
  e3_send_control(1, pack_control_header(1, 1), pack_lc_handling(hold(101, {drb}, slot_after(1), {1}, slot_after(1))));
  response = dapp->receive_as<e3ap_control_response>();
  for (unsigned i = 0; i != 100 and not response.has_value(); ++i) {
    response = dapp->receive_as<e3ap_control_response>();
  }
  ASSERT_TRUE(response.has_value());
  ASSERT_TRUE(response->cause.has_value());
  EXPECT_EQ(*response->cause, e3ap_cause::target_time_missed);
  ASSERT_TRUE(response->applied_time.has_value());
  EXPECT_EQ(response->applied_time->frame, seen.sfn);
  EXPECT_EQ(response->applied_time->slot, seen.slot);
  EXPECT_FALSE(response->control_outcome.empty()) << "The received timestamp accompanies the refusal";

  EXPECT_GT(served_in_next_slots(1, 20), 0U) << "A late control is never applied";
}

TEST_F(scheduler_llc_control_test, e3_controls_that_cannot_be_read_are_refused)
{
  const auto refused = [this](uint16_t id, const std::vector<uint8_t>& hdr, const std::vector<uint8_t>& msg) {
    e3_send_control(id, hdr, msg);
    auto response = dapp->receive_as<e3ap_control_response>();
    for (unsigned i = 0; i != 100 and not response.has_value(); ++i) {
      response = dapp->receive_as<e3ap_control_response>();
    }
    EXPECT_TRUE(response.has_value());
    EXPECT_TRUE(not response.has_value() or response->response_code == e3ap_response_code::negative);
    return response.has_value() and response->cause.has_value() ? *response->cause : e3ap_cause::unspecified;
  };
  const std::vector<uint8_t> message = pack_lc_handling(hold(101, {drb}, slot_after(6), {1}, slot_after(6)));
  EXPECT_EQ(refused(1, {0xff}, message), e3ap_cause::invalid_request);
  EXPECT_EQ(refused(1, pack_control_header(1, 1), {0xff, 0xff}), e3ap_cause::invalid_request);
  // The control identifier is the style of the control header.
  if (e3_function()->control_identifiers.size() > 1) {
    EXPECT_EQ(refused(2, pack_control_header(1, 1), message), e3ap_cause::invalid_request);
  }
  EXPECT_EQ(refused(1, pack_control_header(1, 3), message), e3ap_cause::unsupported_identifier);
  EXPECT_EQ(
      refused(1, pack_control_header(1, 1), pack_lc_handling(hold(777, {drb}, slot_after(6), {1}, slot_after(6)))),
      e3ap_cause::not_found);
}

// One arbitration rule between the xApp and the dApp.
TEST_F(scheduler_llc_control_test, a_channel_that_the_xapp_holds_is_refused_to_the_dapp_and_the_reverse)
{
  const std::vector<uint8_t> header = pack_control_header(1, 1);
  e2_send_control(header, pack_lc_handling(hold(100, {drb}, slot_after(4), {1}, slot_after(4))));
  auto e2_answer = e2_wait_answer();
  ASSERT_TRUE(e2_answer.has_value() and e2_answer->acknowledged);

  e3_send_control(1, header, pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))));
  auto response = e3_wait_answer(20);
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->response_code, e3ap_response_code::negative);
  ASSERT_TRUE(response->cause.has_value());
  EXPECT_EQ(*response->cause, e3ap_cause::authorization_rejected);
  // Nor does the dApp release it.
  e3_send_control(1, header, pack_lc_handling(hold(101, {drb}, slot_after(6), {drb}, slot_after(30))));
  response = e3_wait_answer(60);
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << "The dApp holds and releases its own channel";
  e3_send_control(1, header, pack_lc_handling(hold(101, {drb}, slot_after(6), {1}, slot_after(6))));
  ASSERT_TRUE(e3_wait_answer(20).has_value());

  // The channel of the dApp is refused to the xApp.
  e2_send_control(header, pack_lc_handling(hold(101, {drb}, slot_after(6), {1}, slot_after(6))), 8);
  e2_answer = e2_wait_answer(8, 20);
  ASSERT_TRUE(e2_answer.has_value());
  EXPECT_FALSE(e2_answer->acknowledged);
  EXPECT_EQ(e2_answer->cause.ric_request().value, cause_ric_request_e::ctrl_failed_to_execute);
}

// A dApp that goes away loses its channels at once, not after the watchdog time.
TEST_F(scheduler_llc_control_test, the_channels_of_a_dapp_that_disconnects_return_to_the_du_at_once)
{
  e3_send_control(1, pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(4), {1}, slot_after(4))));
  const auto response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(served_in_next_slots(0, 20), 0U);
  ASSERT_EQ(service->get_control_stats().nof_delegated_channels, 1U);

  // The association closes. The watchdog of 200 slots is far.
  dapp.reset();
  for (unsigned i = 0; i != 2000 and service->get_control_stats().nof_delegated_channels != 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 0U);
  EXPECT_GT(served_in_next_slots(0, 20), 0U) << "The DU serves the channel again";
  EXPECT_EQ(service->get_control_stats().nof_watchdog_ends, 0U);
}

// A controller that delegates and then grants nothing loses the channel to the watchdog.
TEST_F(scheduler_llc_control_watchdog_test, watchdog_returns_the_channel_of_a_controller_that_grants_nothing)
{
  e3_send_control(1, pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(4), {1}, slot_after(4))));
  const auto response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // The delegation was applied in the slot run before the last of the wait at the latest. The watchdog of 30 slots
  // ends it: the channel is held for 20 slots at least and served again within 60.
  service_history.clear();
  for (unsigned i = 0; i != 60; ++i) {
    service_history.push_back(run_loaded_slot());
  }
  EXPECT_EQ(served(0, 0, 20), 0U);
  EXPECT_GT(served(1, 0, 20), 0U);
  EXPECT_GT(served(0, 30, 60), 0U);
  for (unsigned i = 0; i != 200 and service->get_control_stats().nof_watchdog_ends == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(service->get_control_stats().nof_watchdog_ends, 1U);
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 0U);
}

// ---------------------------------------------------------------------------------------------------------------------
// CONTROL style 2: DL grants per slot (clauses 7.6.3, 8.3.26 and 8.3.27).
// ---------------------------------------------------------------------------------------------------------------------

/// What a test reads of a DL scheduling control outcome.
struct grant_view {
  bool                 fully = false;
  std::vector<int64_t> bytes;
  std::vector<int64_t> causes;
};

class scheduler_llc_grant_test : public scheduler_llc_control_test
{
protected:
  // The tests leave a delegated bearer without grants for longer than the default watchdog time.
  scheduler_llc_grant_test() : scheduler_llc_control_test({true, true, true, 5000})
  {
    if (!dapp) {
      return;
    }
    // Learn from the DU what a grant for a full DL slot looks like for the UEs of the bench.
    for (unsigned i = 0; i != 200 and not learned; ++i) {
      run_loaded_slot();
      const pdcch_dl_information* pdcch = find_ue_dl_pdcch(to_rnti(0x4601));
      if (pdcch == nullptr or not cell_cfg().is_fully_dl_enabled(last_result_slot()) or
          pdcch->dci.type() != dci_dl_rnti_config_type::c_rnti_f1_1) {
        continue;
      }
      const dci_1_1_configuration& dci = pdcch->dci.as_c_rnti_f1_1();
      time_resource                    = static_cast<uint8_t>(dci.time_resource);
      antenna_ports                    = static_cast<uint8_t>(dci.antenna_ports);
      dynamic_allocation               = dci.dynamic_pdsch_res_allocation_type.has_value();
      learned                          = true;
    }
    EXPECT_TRUE(learned);
    // Let the HARQ processes of the learning phase be acknowledged.
    for (unsigned i = 0; i != 40; ++i) {
      run_slot();
      task_worker.run_pending_tasks();
    }
  }

  static bit_string_s bits(uint32_t value, unsigned nof_bits)
  {
    std::vector<uint8_t> unpacked(nof_bits);
    for (unsigned i = 0; i != nof_bits; ++i) {
      unpacked[i] = (value >> (nof_bits - 1 - i)) & 1U;
    }
    bit_string_s out;
    out.from_unpacked_bits(unpacked);
    return out;
  }

  unsigned nof_bwp_rbs() const { return cell_cfg().params.dl_cfg_common.init_dl_bwp.generic_params.crbs.length(); }

  /// Grant of DCI format 1_1 for the data radio bearer of a UE: a run of VRBs, an MCS and bytes.
  dl_grant_item_s
  make_grant(uint8_t grant_id, unsigned ue, unsigned rb_start, unsigned nof_rbs, uint8_t mcs, int64_t bytes) const
  {
    dl_grant_item_s grant;
    grant.grant_id = grant_id;
    grant.ue_id    = du_ue_id(100 + ue);
    grant.lc_list.push_back({drb, bytes, std::nullopt});
    dci_11_s       dci;
    const unsigned N        = nof_bwp_rbs();
    unsigned       nof_bits = 0;
    while ((1U << nof_bits) < N * (N + 1) / 2) {
      ++nof_bits;
    }
    uint32_t riv = ra_frequency_type1_get_riv(ra_frequency_type1_configuration{N, rb_start, nof_rbs});
    if (dynamic_allocation) {
      riv |= 1U << nof_bits;
      ++nof_bits;
    }
    dci.freq_domain_res        = bits(riv, nof_bits);
    dci.time_domain_res        = time_resource;
    dci.mcs_tb1                = mcs;
    dci.redundancy_version_tb1 = 0;
    dci.ant_ports              = bits(antenna_ports, 4);
    dci.dmrs_seq_init          = 0;
    dci.prb_bundling_size_ind  = 0;
    grant.dl_ctrl_info_type    = dci;
    return grant;
  }

  /// Slot of a DL scheduling control \c lead slots after the slot that the scheduler last decided, with the spatial
  /// multiplexing group and the precoder that the grammar asks for and that leave the precoding to the DU.
  dl_slot_to_be_sched_item_s make_slot(unsigned lead, std::vector<dl_grant_item_s> grants) const
  {
    dl_slot_to_be_sched_item_s slot;
    slot.slot_info     = slot_after(lead);
    slot.dl_grant_list = std::move(grants);
    slot.pdsch_smg_list.emplace_back();
    slot.precoder_list.emplace_back();
    slot.precoder_list.back().precoder_coeff_list.push_back({0, 0});
    return slot;
  }

  static std::vector<uint8_t> pack_scheduling(std::vector<dl_slot_to_be_sched_item_s> slots)
  {
    e2sm_llc_ctrl_msg_s message;
    message.ctrl_type                              = e2sm_llc_ctrl_msg_s::ctrl_type_e::dl_sched_ctrl;
    message.dl_sched_ctrl.dl_slot_to_be_sched_list = std::move(slots);
    return pack(message);
  }

  /// Number of slot runs, no less than \c min_lead, after which the scheduler decides a full DL slot without SSB.
  unsigned lead_to_full_dl_slot(unsigned min_lead) const
  {
    for (unsigned lead = min_lead; lead != min_lead + 100; ++lead) {
      const slot_point slot = now().without_hyper_sfn() + lead;
      if (cell_cfg().is_fully_dl_enabled(slot) and slot.count() % 20 != 0) {
        return lead;
      }
    }
    return min_lead;
  }

  /// Delegates the data radio bearer of a UE to the xApp or to the dApp and waits for the answer.
  void delegate(unsigned ue, bool over_e3)
  {
    const std::vector<uint8_t> message = pack_lc_handling(hold(100 + ue, {drb}, slot_after(4), {1}, slot_after(4)));
    if (over_e3) {
      e3_send_control(1, pack_control_header(1, 1), message);
      const auto response = e3_wait_answer();
      ASSERT_TRUE(response.has_value());
      ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
    } else {
      e2_send_control(pack_control_header(1, 1), message, 99);
      const auto answer = e2_wait_answer(99);
      ASSERT_TRUE(answer.has_value());
      ASSERT_TRUE(answer->acknowledged);
    }
    service_history.clear();
  }

  static dl_sched_ctrl_outcome_s decode_outcome(const std::vector<uint8_t>& octets)
  {
    e2sm_llc_ctrl_outcome_s outcome;
    EXPECT_TRUE(unpack(outcome, octets));
    EXPECT_EQ(outcome.ctrl_type, e2sm_llc_ctrl_outcome_s::ctrl_type_e::dl_sched_params);
    return outcome.dl_sched_params;
  }

  static grant_view view(const dl_grant_outcome_item_s& grant)
  {
    grant_view out;
    if (std::holds_alternative<fully_executed_s>(grant.execution_level)) {
      out.fully = true;
      return out;
    }
    for (const auto& lc : std::get<not_fully_executed_s>(grant.execution_level).sched_lc_outcome_list) {
      out.bytes.push_back(lc.nof_bytes_sched);
      out.causes.push_back(lc.cause);
    }
    return out;
  }

  /// PDSCH of a UE in the last slot, or nullptr.
  const dl_msg_alloc* pdsch_of(unsigned ue) const { return find_ue_pdsch(to_rnti(0x4601 + ue), *last_sched_result()); }

  bool    learned            = false;
  uint8_t time_resource      = 0;
  uint8_t antenna_ports      = 0;
  bool    dynamic_allocation = false;
};

// An xApp drives a delegated bearer with per-slot grants built from the buffer status that
// it receives: REPORT in, CONTROL out.
TEST_F(scheduler_llc_grant_test, e2_loop_of_buffer_status_reports_and_per_slot_grants_serves_the_delegated_bearer)
{
  delegate(0, false);
  // Every 2 slots the DL RLC buffer status of the UE.
  const e2_message subscribed = e2_subscribe(
      9, periodic_trigger(1, {100}), measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status}));
  ASSERT_EQ(subscribed.pdu.type().value, e2ap_pdu_c::types_opts::successful_outcome);

  unsigned nof_reports      = 0;
  unsigned nof_controls     = 0;
  unsigned nof_acks         = 0;
  unsigned nof_failures     = 0;
  unsigned nof_fully        = 0;
  unsigned granted_bytes    = 0;
  unsigned du_bytes_ue0     = 0;
  unsigned other_ue_bytes   = 0;
  unsigned additional_ue1   = 0;
  int      smallest_margin  = 32767;
  uint64_t reported_backlog = 0;
  uint32_t requestor        = 1000;
  for (unsigned i = 0; i != 300; ++i) {
    const std::array<unsigned, 2> bytes = run_loaded_slot();
    other_ue_bytes += bytes[1];
    // What the bearer of UE 0 got in the slot came with a PDSCH whose RBs are those of a grant of the xApp.
    if (bytes[0] != 0) {
      const dl_msg_alloc* pdsch = pdsch_of(0);
      ASSERT_NE(pdsch, nullptr);
      if (pdsch->pdsch_cfg.rbs.is_type1() and pdsch->pdsch_cfg.rbs.type1() == vrb_interval{24, 44}) {
        granted_bytes += bytes[0];
      } else {
        du_bytes_ue0 += bytes[0];
      }
    }
    // The answers of the agent and the reports of the core reach the RIC through the E2 executor.
    std::this_thread::sleep_for(std::chrono::microseconds(300));
    task_worker.run_pending_tasks();
    for (auto it = ric.tx_pdus.begin(); it != ric.tx_pdus.end();) {
      if (it->pdu.type().value == e2ap_pdu_c::types_opts::init_msg and
          it->pdu.init_msg().value.type().value == e2ap_elem_procs_o::init_msg_c::types_opts::ric_ind) {
        // A report: the bytes that wait in the RLC entity of the delegated bearer.
        e2sm_llc_ind_msg_s message;
        ASSERT_TRUE(unpack(message, to_octets(it->pdu.init_msg().value.ric_ind()->ric_ind_msg)));
        const auto& format2 = std::get<e2sm_llc_ind_msg_format2_s>(message.ric_ind_msg_formats);
        for (const auto& measurement : format2.lower_layers_meas_list) {
          if (const auto* buffers = std::get_if<dl_rlc_buffer_status_s>(&measurement.lower_layers_meas_type)) {
            for (const auto& ue : buffers->dl_rlc_ue_ids_list) {
              for (const auto& bearer : ue.dl_rlc_ue_bearers_list) {
                if (bearer.lc_id == drb) {
                  reported_backlog = bearer.dl_rlc_buffer_occupancy;
                  ++nof_reports;
                }
              }
            }
          }
        }
        it = ric.tx_pdus.erase(it);
      } else if (it->pdu.type().value == e2ap_pdu_c::types_opts::successful_outcome) {
        const ric_ctrl_ack_s& ack = it->pdu.successful_outcome().value.ric_ctrl_ack();
        ASSERT_TRUE(ack->ric_ctrl_outcome_present);
        const dl_sched_ctrl_outcome_s outcome = decode_outcome(to_octets(ack->ric_ctrl_outcome));
        smallest_margin                       = std::min<int>(smallest_margin, outcome.processing_time_margin);
        ASSERT_EQ(outcome.sched_slot_outcome_list.size(), 1U);
        ASSERT_EQ(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list.size(), 1U);
        nof_fully += view(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list[0]).fully ? 1 : 0;
        for (const auto& additional : outcome.sched_slot_outcome_list[0].add_dl_alloc_list) {
          if (additional.ue_id.has_value() and additional.ue_id->gnb_du_ue_id().gnb_cu_ue_f1ap_id == 101) {
            additional_ue1 += static_cast<unsigned>(additional.nof_bytes_sched);
          }
        }
        ++nof_acks;
        it = ric.tx_pdus.erase(it);
      } else if (it->pdu.type().value == e2ap_pdu_c::types_opts::unsuccessful_outcome) {
        ++nof_failures;
        it = ric.tx_pdus.erase(it);
      } else {
        ++it;
      }
    }
    // The xApp grants the slot three slots ahead with what the last report said waits, on RBs of its own.
    if (reported_backlog != 0 and i < 260) {
      e2_send_control(
          pack_control_header(2, 1),
          pack_scheduling({make_slot(
              3, {make_grant(1, 0, 24, 20, 12, std::min<int64_t>(static_cast<int64_t>(reported_backlog), 400))})}),
          requestor++);
      ++nof_controls;
    }
  }
  EXPECT_GT(nof_reports, 50U);
  EXPECT_GT(nof_controls, 100U);
  // Every control is answered: an acknowledge when its grant was executed, a failure when its slot took none (an UL
  // slot, a slot with signalling for the UE).
  EXPECT_EQ(nof_acks + nof_failures, nof_controls);
  EXPECT_GT(nof_acks, nof_controls / 3);
  EXPECT_GT(nof_fully, 0U);
  EXPECT_GT(granted_bytes, 0U) << "The delegated bearer is served by the grants of the xApp";
  EXPECT_EQ(du_bytes_ue0, 0U) << "and by nothing else";
  EXPECT_GT(other_ue_bytes, 0U) << "The DU serves the other UE around the grants";
  EXPECT_GT(additional_ue1, 0U) << "and tells so in the additional DL allocations";
  EXPECT_GT(smallest_margin, 0) << "Every control came in time for its slot";
  const control_stats stats = service->get_control_stats();
  EXPECT_EQ(stats.nof_grants_executed, nof_acks);
  RecordProperty("controls", std::to_string(nof_controls));
  RecordProperty("acknowledged", std::to_string(nof_acks));
  RecordProperty("smallest_margin_units", std::to_string(smallest_margin));
}

// A control of several slots is executed at exactly its slots and answered after the last, with the 8.3.27
// outcome: received timestamp, processing time margin, per-grant execution, additional allocations.
TEST_F(scheduler_llc_grant_test, e3_control_of_several_slots_is_executed_at_its_slots_and_answered_with_the_outcome)
{
  delegate(0, true);
  for (unsigned i = 0; i != 10; ++i) {
    run_loaded_slot();
  }
  service_history.clear();
  // Three full DL slots, the last grant asking for more than the bearer will have.
  const unsigned            first      = lead_to_full_dl_slot(4);
  const unsigned            second     = lead_to_full_dl_slot(first + 1);
  const unsigned            third      = lead_to_full_dl_slot(second + 1);
  const slot_point_extended first_slot = now() + first;
  e3_send_control(2,
                  pack_control_header(2, 1),
                  pack_scheduling({make_slot(first, {make_grant(1, 0, 24, 10, 15, 300)}),
                                   make_slot(second, {make_grant(2, 0, 10, 12, 9, 200)}),
                                   make_slot(third, {make_grant(3, 0, 30, 6, 20, 50'000'000)})}));
  const auto response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_LE(service_history.size(), third + 2U) << "The response follows the last slot at once";
  ASSERT_GE(service_history.size(), third);
  // The grants were executed in exactly their slots.
  for (unsigned i = 0; i != third; ++i) {
    const unsigned expected = i + 1 == first ? 300U : i + 1 == second ? 200U : 0U;
    if (i + 1 != third) {
      EXPECT_EQ(service_history[i][0], expected) << "slot +" << i + 1;
    } else {
      EXPECT_GT(service_history[i][0], 0U);
    }
  }
  // appliedTime is the first slot of the control.
  ASSERT_TRUE(response->applied_time.has_value());
  EXPECT_EQ(response->applied_time->frame, first_slot.sfn());
  EXPECT_EQ(response->applied_time->slot, first_slot.slot_index());

  const dl_sched_ctrl_outcome_s outcome = decode_outcome(response->control_outcome);
  // The control arrived (first - 2 + 1) slots of 0.5 ms before the latest arrival that its first slot allowed, less
  // what of the slot had passed: the margin is positive and below that.
  // The control arrived before the latest arrival that its first slot allowed. The slots of the bench are not paced
  // by a clock, thus the margin is that of the bench and only its sign is looked at.
  EXPECT_GT(outcome.processing_time_margin, 0);
  ASSERT_EQ(outcome.sched_slot_outcome_list.size(), 3U);
  EXPECT_EQ(outcome.sched_slot_outcome_list[0].slot_info.sfn, first_slot.sfn());
  EXPECT_EQ(outcome.sched_slot_outcome_list[0].slot_info.slot_index, first_slot.slot_index());
  EXPECT_TRUE(view(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list[0]).fully);
  EXPECT_TRUE(view(outcome.sched_slot_outcome_list[1].dl_grant_outcome_list[0]).fully);
  // The third grant got what its transport block holds: fewer bytes than asked, cause "other".
  const grant_view last = view(outcome.sched_slot_outcome_list[2].dl_grant_outcome_list[0]);
  EXPECT_FALSE(last.fully);
  ASSERT_EQ(last.bytes.size(), 1U);
  EXPECT_EQ(last.bytes[0], service_history[third - 1][0]);
  EXPECT_EQ(last.causes[0], 0);
  // The allocation of the DU for the other UE in a slot of the control is an additional allocation.
  unsigned additional = 0;
  for (const auto& slot : outcome.sched_slot_outcome_list) {
    for (const auto& allocation : slot.add_dl_alloc_list) {
      if (allocation.ue_id.has_value() and allocation.ue_id->gnb_du_ue_id().gnb_cu_ue_f1ap_id == 101) {
        EXPECT_EQ(allocation.lc_id, std::optional<uint8_t>(drb));
        additional += static_cast<unsigned>(allocation.nof_bytes_sched);
      }
    }
  }
  EXPECT_EQ(additional, service_history[first - 1][1] + service_history[second - 1][1] + service_history[third - 1][1]);
}

// The same DL scheduling control over E2 and over E3 gives the same grants and the same outcome.
TEST_F(scheduler_llc_grant_test, the_same_scheduling_control_over_e2_and_e3_gives_the_same_grants_and_outcome)
{
  // One controller per UE, since a channel belongs to the controller that delegated it. The two UEs are alike.
  delegate(0, false);
  delegate(1, true);
  const auto align = [this]() {
    // The same slot of the longest period of the cell, and nothing in flight.
    do {
      run_slot();
      task_worker.run_pending_tasks();
    } while (now().count() % 320 != 7);
  };
  struct observed {
    std::vector<unsigned>     bytes;
    std::vector<vrb_interval> rbs;
    std::vector<uint8_t>      outcome;
  };
  const auto run = [&](unsigned ue, bool over_e3) {
    observed out;
    align();
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(ue), uint_to_lcid(drb), 3000});
    const unsigned first  = lead_to_full_dl_slot(4);
    const unsigned second = lead_to_full_dl_slot(first + 1);
    // The second slot also names a UE that does not exist.
    dl_grant_item_s unknown = make_grant(9, ue, 40, 5, 9, 100);
    unknown.ue_id           = du_ue_id(555);
    const std::vector<uint8_t> message =
        pack_scheduling({make_slot(first, {make_grant(1, ue, 24, 10, 15, 400)}),
                         make_slot(second, {make_grant(2, ue, 10, 30, 22, 5000), unknown})});
    if (over_e3) {
      e3_send_control(2, pack_control_header(2, 1), message);
    } else {
      e2_send_control(pack_control_header(2, 1), message, 77);
    }
    for (unsigned i = 0; i != second + 4; ++i) {
      run_slot();
      task_worker.run_pending_tasks();
      const dl_msg_alloc* pdsch = pdsch_of(ue);
      out.bytes.push_back(
          pdsch != nullptr and not pdsch->tb_list.empty() ? pdsch->tb_list[0].lc_chs_to_sched[0].sched_bytes : 0);
      out.rbs.push_back(pdsch != nullptr ? pdsch->pdsch_cfg.rbs.type1() : vrb_interval{});
    }
    if (over_e3) {
      const auto response = e3_wait_answer(20);
      EXPECT_TRUE(response.has_value() and response->response_code == e3ap_response_code::positive);
      out.outcome = response.has_value() ? response->control_outcome : std::vector<uint8_t>{};
    } else {
      const auto answer = e2_wait_answer(77, 20);
      EXPECT_TRUE(answer.has_value() and answer->acknowledged);
      out.outcome = answer.has_value() ? answer->outcome : std::vector<uint8_t>{};
    }
    return out;
  };
  const observed e2 = run(0, false);
  const observed e3 = run(1, true);

  // The same actuation: the same RBs and bytes in the same slots relative to the control.
  EXPECT_EQ(e2.bytes, e3.bytes);
  EXPECT_EQ(e2.rbs.size(), e3.rbs.size());
  for (size_t i = 0; i != e2.rbs.size() and i != e3.rbs.size(); ++i) {
    EXPECT_EQ(e2.rbs[i], e3.rbs[i]) << "slot +" << i + 1;
  }
  EXPECT_EQ(std::count_if(e2.bytes.begin(), e2.bytes.end(), [](unsigned bytes) { return bytes != 0; }), 2);

  // The same outcome octets, but for the received timestamp and the processing time margin, which are those of each
  // reception, and for the frame numbers of the slots: the second control came 16 frames after the first.
  dl_sched_ctrl_outcome_s e2_outcome = decode_outcome(e2.outcome);
  dl_sched_ctrl_outcome_s e3_outcome = decode_outcome(e3.outcome);
  ASSERT_EQ(e2_outcome.sched_slot_outcome_list.size(), 2U);
  // First grant in full; second with the 3000 bytes less the first grant that the bearer had, cause "insufficient RLC
  // queue depth"; the grant of the unknown UE with nothing, cause "UE not available".
  EXPECT_TRUE(view(e2_outcome.sched_slot_outcome_list[0].dl_grant_outcome_list[0]).fully);
  const grant_view partial = view(e2_outcome.sched_slot_outcome_list[1].dl_grant_outcome_list[0]);
  EXPECT_FALSE(partial.fully);
  EXPECT_EQ(partial.bytes, (std::vector<int64_t>{2600}));
  EXPECT_EQ(partial.causes, (std::vector<int64_t>{6}));
  const grant_view unknown = view(e2_outcome.sched_slot_outcome_list[1].dl_grant_outcome_list[1]);
  EXPECT_EQ(unknown.bytes, (std::vector<int64_t>{0}));
  EXPECT_EQ(unknown.causes, (std::vector<int64_t>{4}));
  const auto normalised = [](dl_sched_ctrl_outcome_s outcome) {
    e2sm_llc_ctrl_outcome_s whole;
    whole.ctrl_type                = e2sm_llc_ctrl_outcome_s::ctrl_type_e::dl_sched_params;
    outcome.received_timestamp     = {};
    outcome.processing_time_margin = 0;
    for (auto& slot : outcome.sched_slot_outcome_list) {
      slot.slot_info.sfn = 0;
    }
    whole.dl_sched_params = std::move(outcome);
    return pack(whole);
  };
  EXPECT_EQ(normalised(e2_outcome), normalised(e3_outcome));
}

// What the node does not serve of a DL scheduling control is refused by name.
TEST_F(scheduler_llc_grant_test, what_the_node_does_not_serve_of_a_scheduling_control_is_refused_by_name)
{
  delegate(0, true);
  const auto send = [this](std::vector<dl_slot_to_be_sched_item_s> slots) {
    e3_send_control(2, pack_control_header(2, 1), pack_scheduling(std::move(slots)));
    auto response = e3_wait_answer(40);
    EXPECT_TRUE(response.has_value());
    return response.value_or(e3ap_control_response{});
  };
  const unsigned lead = 6;

  // An explicit precoder and spatial multiplexing groups that share resources: the control fails.
  dl_slot_to_be_sched_item_s slot           = make_slot(lead, {make_grant(1, 0, 24, 10, 15, 300)});
  slot.precoder_list[0].precoder_coeff_list = {{1000, -1000}, {300, 4}};
  e3ap_control_response response            = send({slot});
  EXPECT_EQ(response.response_code, e3ap_response_code::negative);
  EXPECT_EQ(response.cause, std::optional<e3ap_cause>(e3ap_cause::unsupported_identifier));
  EXPECT_NE(response.detail.find("explicit precoders are not served"), std::string::npos) << response.detail;
  slot                = make_slot(lead, {make_grant(1, 0, 24, 10, 15, 300)});
  slot.pdsch_smg_list = {{0, std::nullopt, 0, 20, 2, 12}, {0, std::nullopt, 10, 20, 2, 12}};
  response            = send({slot});
  EXPECT_EQ(response.response_code, e3ap_response_code::negative);
  EXPECT_NE(response.detail.find("spatial multiplexing groups that share resources are not served"), std::string::npos)
      << response.detail;

  // Semi-persistent scheduling, by the CS-RNTI and without DCI, and a second transport block: the grant is
  // not executed, cause "other". With no other grant the control fails, and the outcome says which grant and why.
  dl_grant_item_s sps = make_grant(4, 0, 24, 10, 15, 300);
  std::get<dci_11_s>(sps.dl_ctrl_info_type).use_csi_rnti.emplace();
  dl_grant_item_s semi                              = make_grant(5, 0, 24, 10, 15, 300);
  semi.dl_ctrl_info_type                            = semi_persistence_s{};
  dl_grant_item_s two                               = make_grant(6, 0, 24, 10, 15, 300);
  std::get<dci_11_s>(two.dl_ctrl_info_type).mcs_tb2 = 3;
  // A logical channel that the dApp does not hold, and a channel of a UE that another controller could hold.
  dl_grant_item_s other = make_grant(7, 1, 24, 10, 15, 300);
  // CSI-RS precoding bands are listed as not executed.
  slot = make_slot(lead, {sps, semi, two, other});
  slot.csi_rs_precoding_band_list.push_back({0, du_ue_id(100), 3, 0, 10});
  slot.csi_rs_precoding_band_list.push_back({0, du_ue_id(100), 4, 10, 10});
  response = send({slot});
  EXPECT_EQ(response.response_code, e3ap_response_code::negative);
  EXPECT_NE(response.detail.find("semi-persistent scheduling"), std::string::npos) << response.detail;
  dl_sched_ctrl_outcome_s outcome = decode_outcome(response.control_outcome);
  ASSERT_EQ(outcome.sched_slot_outcome_list.size(), 1U);
  ASSERT_EQ(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list.size(), 4U);
  for (const auto& grant : outcome.sched_slot_outcome_list[0].dl_grant_outcome_list) {
    const grant_view seen = view(grant);
    EXPECT_FALSE(seen.fully);
    EXPECT_EQ(seen.bytes, (std::vector<int64_t>{0}));
    EXPECT_EQ(seen.causes, (std::vector<int64_t>{0}));
  }
  ASSERT_EQ(outcome.sched_slot_outcome_list[0].csi_rs_precoding_bands_not_executed_list.size(), 2U);
  EXPECT_EQ(outcome.sched_slot_outcome_list[0].csi_rs_precoding_bands_not_executed_list[1].csi_rs_precoding_band_id,
            1U);
  EXPECT_EQ(outcome.sched_slot_outcome_list[0].csi_rs_precoding_bands_not_executed_list[1].cause, 0);

  // A valid grant beside one that is not served: the control is acknowledged and the outcome tells them apart.
  response = send({make_slot(lead_to_full_dl_slot(4), {sps, make_grant(8, 0, 24, 10, 15, 300)})});
  EXPECT_EQ(response.response_code, e3ap_response_code::positive) << response.detail;
  outcome = decode_outcome(response.control_outcome);
  EXPECT_FALSE(view(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list[0]).fully);
  EXPECT_TRUE(view(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list[1]).fully);

  // A DL scheduling control takes no target of the envelope, and no slot beyond the horizon of the cell.
  e3_send_control(2,
                  pack_control_header(2, 1),
                  pack_scheduling({make_slot(lead, {make_grant(1, 0, 24, 10, 15, 300)})}),
                  e3ap_time_target{e3ap_relative_slots{5}});
  auto refused = e3_wait_answer(20);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ(refused->cause, std::optional<e3ap_cause>(e3ap_cause::invalid_request));
  response = send({make_slot(70, {make_grant(1, 0, 24, 10, 15, 300)})});
  EXPECT_EQ(response.cause, std::optional<e3ap_cause>(e3ap_cause::invalid_request));
  // A style 2 header with a style 1 message.
  e3_send_control(2, pack_control_header(2, 1), pack_lc_handling(hold(100, {drb}, slot_after(6), {1}, slot_after(6))));
  refused = e3_wait_answer(20);
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ(refused->cause, std::optional<e3ap_cause>(e3ap_cause::invalid_request));
}

// Late grants are refused with targetTimeMissed, the slot seen, cause 1 and a negative margin.
TEST_F(scheduler_llc_grant_test, late_grants_are_refused_with_target_time_missed_and_a_negative_margin)
{
  delegate(0, true);
  const slot_time seen = to_slot_time(now());
  // One slot ahead is closer than the minimum lead of two slots, and the slot of now has passed.
  e3_send_control(2,
                  pack_control_header(2, 1),
                  pack_scheduling({make_slot(0, {make_grant(1, 0, 24, 10, 15, 300)}),
                                   make_slot(1, {make_grant(2, 0, 24, 10, 15, 300)})}));
  auto response = dapp->receive_as<e3ap_control_response>();
  for (unsigned i = 0; i != 100 and not response.has_value(); ++i) {
    response = dapp->receive_as<e3ap_control_response>();
  }
  ASSERT_TRUE(response.has_value()) << "A late control is answered without a slot of the scheduler";
  EXPECT_EQ(response->response_code, e3ap_response_code::negative);
  EXPECT_EQ(response->cause, std::optional<e3ap_cause>(e3ap_cause::target_time_missed));
  ASSERT_TRUE(response->applied_time.has_value());
  EXPECT_EQ(response->applied_time->frame, seen.sfn);
  EXPECT_EQ(response->applied_time->slot, seen.slot);
  const dl_sched_ctrl_outcome_s outcome = decode_outcome(response->control_outcome);
  EXPECT_LT(outcome.processing_time_margin, 0);
  // The slot of now came two slots of 0.5 ms too late, less what of the slot had passed.
  ASSERT_EQ(outcome.sched_slot_outcome_list.size(), 2U);
  for (const auto& slot : outcome.sched_slot_outcome_list) {
    const grant_view seen_grant = view(slot.dl_grant_outcome_list[0]);
    EXPECT_EQ(seen_grant.bytes, (std::vector<int64_t>{0}));
    EXPECT_EQ(seen_grant.causes, (std::vector<int64_t>{1}));
  }
  EXPECT_EQ(served_in_next_slots(0, 20), 0U) << "A late grant is never executed";

  // A control with a late slot and one in time is acknowledged: the late grant has cause 1.
  e3_send_control(2,
                  pack_control_header(2, 1),
                  pack_scheduling({make_slot(1, {make_grant(1, 0, 24, 10, 15, 300)}),
                                   make_slot(lead_to_full_dl_slot(4), {make_grant(2, 0, 24, 10, 15, 300)})}));
  response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  const dl_sched_ctrl_outcome_s mixed = decode_outcome(response->control_outcome);
  EXPECT_LT(mixed.processing_time_margin, 0) << "The margin is that of the first slot of the control";
  EXPECT_EQ(view(mixed.sched_slot_outcome_list[0].dl_grant_outcome_list[0]).causes, (std::vector<int64_t>{1}));
  EXPECT_TRUE(view(mixed.sched_slot_outcome_list[1].dl_grant_outcome_list[0]).fully);
}

// The release of a channel that the controller drives with grants returns it to the DU, and later grants are refused.
TEST_F(scheduler_llc_grant_test, release_returns_the_bearer_to_the_du_and_later_grants_are_not_executed)
{
  delegate(0, true);
  e3_send_control(2,
                  pack_control_header(2, 1),
                  pack_scheduling({make_slot(lead_to_full_dl_slot(4), {make_grant(1, 0, 24, 10, 15, 300)})}));
  auto response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  e3_send_control(
      1, pack_control_header(1, 1), pack_lc_handling(hold(100, {drb}, slot_after(4), {drb}, slot_after(4))));
  response = e3_wait_answer();
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_GT(served_in_next_slots(0, 30), 0U) << "The DU serves the bearer again";

  e3_send_control(2,
                  pack_control_header(2, 1),
                  pack_scheduling({make_slot(lead_to_full_dl_slot(4), {make_grant(1, 0, 24, 10, 15, 300)})}));
  response = e3_wait_answer(40);
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->response_code, e3ap_response_code::negative);
  EXPECT_NE(response->detail.find("not delegated to this controller"), std::string::npos) << response->detail;
}

// Each DCI field that the node does not serve leaves its grant unexecuted, cause "other", and the failure names it.
TEST_F(scheduler_llc_grant_test, each_dci_field_that_the_node_does_not_serve_is_refused_by_name)
{
  delegate(0, true);
  constexpr unsigned lead      = 6;
  const auto         refuse_as = [this](const dl_grant_item_s& grant, const char* reason) {
    e3_send_control(2, pack_control_header(2, 1), pack_scheduling({make_slot(lead, {grant})}));
    auto response = e3_wait_answer(40);
    ASSERT_TRUE(response.has_value()) << reason;
    EXPECT_EQ(response->response_code, e3ap_response_code::negative) << reason;
    EXPECT_NE(response->detail.find(reason), std::string::npos) << response->detail;
    dl_sched_ctrl_outcome_s outcome = decode_outcome(response->control_outcome);
    ASSERT_EQ(outcome.sched_slot_outcome_list.size(), 1U) << reason;
    ASSERT_EQ(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list.size(), 1U) << reason;
    const grant_view seen = view(outcome.sched_slot_outcome_list[0].dl_grant_outcome_list[0]);
    EXPECT_FALSE(seen.fully) << reason;
    EXPECT_EQ(seen.causes, (std::vector<int64_t>{0})) << reason;
  };
  const auto dci11 = [](dl_grant_item_s& grant) -> dci_11_s& { return std::get<dci_11_s>(grant.dl_ctrl_info_type); };

  dl_grant_item_s grant = make_grant(1, 0, 24, 10, 15, 300);
  grant.bwp_id          = 1;
  refuse_as(grant, "the UE has one DL BWP");

  grant                    = make_grant(1, 0, 24, 10, 15, 300);
  dci11(grant).carrier_ind = 1;
  refuse_as(grant, "cross-carrier scheduling is not served");

  grant                   = make_grant(1, 0, 24, 10, 15, 300);
  dci11(grant).tx_cfg_ind = 1;
  refuse_as(grant, "the UE has no TCI field in its DCI");

  grant                    = make_grant(1, 0, 24, 10, 15, 300);
  dci11(grant).srs_request = bits(1, 2);
  refuse_as(grant, "the DU triggers aperiodic SRS itself");

  grant                              = make_grant(1, 0, 24, 10, 15, 300);
  dci11(grant).prb_bundling_size_ind = 1;
  refuse_as(grant, "static PRB bundling");
  grant                      = make_grant(1, 0, 24, 10, 15, 300);
  dci11(grant).dmrs_seq_init = 1;
  refuse_as(grant, "one DM-RS sequence initialization");

  // A request of SRS with the value zero triggers nothing: it is served.
  grant                    = make_grant(1, 0, 24, 10, 15, 300);
  dci11(grant).srs_request = bits(0, 2);
  e3_send_control(2, pack_control_header(2, 1), pack_scheduling({make_slot(lead_to_full_dl_slot(lead), {grant})}));
  auto served = e3_wait_answer(40);
  ASSERT_TRUE(served.has_value());
  EXPECT_EQ(served->response_code, e3ap_response_code::positive) << served->detail;

  // A logical channel with bytes of a second transport block.
  grant                          = make_grant(1, 0, 24, 10, 15, 300);
  grant.lc_list[0].nof_bytes_tb2 = 10;
  refuse_as(grant, "second transport block");

  // DCI format 1_0: activation of semi-persistent scheduling.
  dci_10_s dci10;
  dci10.use_csi_rnti.emplace();
  grant                   = make_grant(1, 0, 24, 10, 15, 300);
  grant.dl_ctrl_info_type = dci10;
  refuse_as(grant, "with the CS-RNTI is not served");
}

} // namespace
