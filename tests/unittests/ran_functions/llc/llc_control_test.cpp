// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Control executor of the Lower Layers Control core over the slot mailbox of a cell whose scheduler the test
/// plays: validation, authority, translation of a Logical Channel Handling Control (O-RAN.WG3.TS.E2SM-LLC, clause
/// 8.3.25) into actuations, outcomes, ownership, rollback.

#include "lib/scheduler/slot_control/slot_control_plane_impl.h"
#include "llc_control_test_helpers.h"
#include <gtest/gtest.h>

using namespace ocudu;
using namespace ocudu::llc;
using namespace asn1::e2sm_llc;

namespace {

class llc_control_test : public ::testing::Test
{
protected:
  static constexpr uint64_t ric  = 1;
  static constexpr uint64_t dapp = 2;

  explicit llc_control_test(bool enabled = true, unsigned nof_cells = 1)
  {
    plane = create_slot_control_plane();
    service_config config;
    config.slot_control                      = plane;
    config.control.enabled                   = enabled;
    config.control.delegation_watchdog_slots = 200;
    config.control.minimum_lead_slots        = 2;
    config.control.outcome_grace             = std::chrono::milliseconds(300);
    for (unsigned i = 0; i != nof_cells; ++i) {
      cell_config cell;
      cell.cell_index = to_du_cell_index(i);
      cell.scs        = subcarrier_spacing::kHz30;
      cell.plmn       = {0x00, 0xf1, 0x10};
      cell.nci        = 0x66c000 + i;
      config.cells.push_back(cell);
      cells.push_back(slot_control_plane_impl::from(*plane).cell_impl(cell.cell_index));
    }
    service = create_llc_service(std::move(config));
    service->set_ue_id_resolver(&ue_ids);
    // UE index n has gNB-CU UE F1AP ID 100 + n.
    for (unsigned i = 0; i != 20; ++i) {
      ue_ids.ids[to_du_ue_index(i)] = 100 + i;
    }
    run_slots(1);
  }

  ~llc_control_test() override { service->set_ue_id_resolver(nullptr); }

  /// Runs the slot starts of the scheduler of every cell.
  void run_slots(unsigned count)
  {
    for (unsigned i = 0; i != count; ++i) {
      ++slot;
      scheduler.now = slot;
      for (auto* cell : cells) {
        cell->on_slot_start(slot, std::chrono::steady_clock::now(), scheduler);
      }
    }
  }

  slot_info_s slot_after(int lead) const
  {
    const slot_point_extended target =
        lead >= 0 ? slot + static_cast<unsigned>(lead) : slot - static_cast<unsigned>(-lead);
    slot_info_s info;
    info.sfn        = static_cast<uint16_t>(target.sfn());
    info.scs        = slot_info_s::scs_e::scs_30;
    info.slot_index = static_cast<uint8_t>(target.slot_index());
    return info;
  }

  /// Sends a control and returns the collector of its outcome.
  std::shared_ptr<control_waiter> send(const lc_handling_ctrl_s&      message,
                                       uint64_t                       controller = ric,
                                       std::optional<slot_target>     target     = std::nullopt,
                                       uint32_t                       validity   = 0,
                                       std::optional<du_cell_index_t> cell       = std::nullopt)
  {
    return send_octets(pack_control_header(1, 1), pack_lc_handling(message), controller, target, validity, cell);
  }

  std::shared_ptr<control_waiter> send_octets(const std::vector<uint8_t>&    header,
                                              const std::vector<uint8_t>&    message,
                                              uint64_t                       controller = ric,
                                              std::optional<slot_target>     target     = std::nullopt,
                                              uint32_t                       validity   = 0,
                                              std::optional<du_cell_index_t> cell       = std::nullopt)
  {
    auto            waiter = std::make_shared<control_waiter>();
    control_request request;
    request.controller     = controller;
    request.header         = header;
    request.message        = message;
    request.target         = target;
    request.validity_slots = validity;
    request.cell           = cell;
    service->execute_control(request, [waiter](control_outcome&& outcome) { waiter->set(std::move(outcome)); });
    return waiter;
  }

  /// Runs slots until the control is answered.
  control_outcome wait(const std::shared_ptr<control_waiter>& waiter, unsigned max_slots = 400)
  {
    for (unsigned i = 0; i != max_slots and not waiter->done(); ++i) {
      run_slots(1);
      waiter->wait_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(waiter->wait_for(std::chrono::milliseconds(2000))) << "The control was never answered";
    return waiter->take();
  }

  /// Waits until the executor has taken what the scheduler wrote.
  template <typename Predicate>
  bool eventually(Predicate&& predicate)
  {
    for (unsigned i = 0; i != 2000; ++i) {
      if (predicate()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
  }

  std::shared_ptr<slot_control_plane>  plane;
  std::vector<slot_cell_control_impl*> cells;
  scripted_ue_ids                      ue_ids;
  scripted_scheduler                   scheduler;
  std::shared_ptr<llc_service>         service;
  slot_point_extended                  slot{subcarrier_spacing::kHz30, 1000};
};

class llc_control_disabled_test : public llc_control_test
{
protected:
  llc_control_disabled_test() : llc_control_test(false) {}
};

class llc_control_two_cell_test : public llc_control_test
{
protected:
  llc_control_two_cell_test() : llc_control_test(true, 2) {}
};

TEST_F(llc_control_disabled_test, without_the_authority_the_core_offers_and_executes_no_control)
{
  EXPECT_FALSE(service->offers(control_style::logical_channel_handling));
  EXPECT_FALSE(service->offers(control_style::scheduling_parameters));
  EXPECT_EQ(service->ran_function_definition(true), service->ran_function_definition(false));

  const control_outcome outcome = wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4))));
  EXPECT_FALSE(outcome.success);
  EXPECT_EQ(outcome.cause, control_cause::not_enabled);
  EXPECT_TRUE(scheduler.applied.empty());
  EXPECT_EQ(service->get_control_stats().nof_refused, 1U);
}

TEST_F(llc_control_test, the_definition_lists_the_control_style_only_for_the_adapter_that_asks)
{
  ASSERT_TRUE(service->offers(control_style::logical_channel_handling));
  e2sm_llc_ran_function_definition_s without;
  e2sm_llc_ran_function_definition_s with;
  ASSERT_TRUE(unpack(without, service->ran_function_definition(false)));
  ASSERT_TRUE(unpack(with, service->ran_function_definition(true)));
  EXPECT_TRUE(without.ric_ctrl_style_list.empty());
  ASSERT_EQ(with.ric_ctrl_style_list.size(), service->offers(control_style::scheduling_parameters) ? 2U : 1U);
  EXPECT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_style_type, 1);
  EXPECT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_style_name.to_string(), "Logical Channels Handling Control");
  ASSERT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_action_list.size(), 1U);
  EXPECT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_action_list[0].ric_ctrl_action_id, 1U);
  EXPECT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_hdr_format_type, 1);
  EXPECT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_msg_format_type, 1);
  EXPECT_EQ(with.ric_ctrl_style_list[0].ric_ctrl_outcome_format_type, 1);
}

TEST_F(llc_control_test, hold_and_release_become_two_actuations_at_their_slots)
{
  const slot_point_extended hold_slot    = slot + 4;
  const slot_point_extended release_slot = slot + 30;
  const auto                waiter       = send(hold(103, {5, 7}, slot_after(4), {5, 7}, slot_after(30)));
  EXPECT_FALSE(waiter->done()) << "The answer waits for the scheduler";

  const control_outcome outcome = wait(waiter);
  ASSERT_TRUE(outcome.success) << outcome.detail;
  // The control took effect at its first slot. The answer comes when the scheduler has passed its last one.
  EXPECT_EQ(outcome.slot, to_slot_time(hold_slot));
  EXPECT_GE(slot, release_slot);
  EXPECT_NE(outcome.slot_monotonic_ns, 0U);

  ASSERT_EQ(scheduler.applied.size(), 2U);
  const applied_actuation& first = scheduler.applied[0];
  EXPECT_EQ(first.slot, hold_slot);
  EXPECT_EQ(first.actuation.kind, slot_actuation_kind::lc_delegation);
  EXPECT_EQ(first.actuation.validity_slots, 0U);
  ASSERT_EQ(first.actuation.lc_delegation.nof_ues, 1U);
  EXPECT_EQ(first.actuation.lc_delegation.ues[0].ue_index, 3U);
  EXPECT_EQ(first.actuation.lc_delegation.ues[0].dl_lcids_to_add, (uint64_t{1} << 5U) | (uint64_t{1} << 7U));
  EXPECT_EQ(first.actuation.lc_delegation.ues[0].dl_lcids_to_release, 0U);
  EXPECT_EQ(first.actuation.lc_delegation.watchdog_slots, 200U);
  const applied_actuation& second = scheduler.applied[1];
  EXPECT_EQ(second.slot, release_slot);
  EXPECT_EQ(second.actuation.lc_delegation.ues[0].dl_lcids_to_add, 0U);
  EXPECT_EQ(second.actuation.lc_delegation.ues[0].dl_lcids_to_release, (uint64_t{1} << 5U) | (uint64_t{1} << 7U));

  // The outcome is the received timestamp of clause 8.3.24.
  e2sm_llc_ctrl_outcome_s decoded;
  ASSERT_TRUE(unpack(decoded, outcome.outcome));
  EXPECT_EQ(decoded.ctrl_type, e2sm_llc_ctrl_outcome_s::ctrl_type_e::lc_handling);
  const uint64_t seconds = (uint64_t{decoded.received_timestamp[0]} << 24U) | (decoded.received_timestamp[1] << 16U) |
                           (decoded.received_timestamp[2] << 8U) | decoded.received_timestamp[3];
  const uint64_t now_ntp = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
                                                     std::chrono::system_clock::now().time_since_epoch())
                                                     .count()) +
                           2208988800ULL;
  EXPECT_NEAR(static_cast<double>(seconds), static_cast<double>(now_ntp & 0xffffffffU), 5.0);

  const control_stats stats = service->get_control_stats();
  EXPECT_EQ(stats.nof_controls, 1U);
  EXPECT_EQ(stats.nof_executed, 1U);
  EXPECT_EQ(stats.nof_delegated_channels, 0U);
  EXPECT_EQ(stats.nof_pending, 0U);
}

TEST_F(llc_control_test, ues_with_different_starting_slots_get_one_actuation_per_slot)
{
  // UEs 0 and 1 start at one slot and share an actuation, UE 2 starts later. SRB 1 is the release that the grammar
  // asks of a control that only adds.
  lc_handling_ctrl_s message = hold(100, {4}, slot_after(5), {1}, slot_after(5));
  append(message, hold(101, {4, 6}, slot_after(5), {1}, slot_after(5)));
  append(message, hold(102, {9}, slot_after(12), {1}, slot_after(12)));
  const slot_point_extended first_slot  = slot + 5;
  const slot_point_extended second_slot = slot + 12;

  const control_outcome outcome = wait(send(message));
  ASSERT_TRUE(outcome.success) << outcome.detail;
  ASSERT_EQ(scheduler.applied.size(), 2U);
  EXPECT_EQ(scheduler.applied[0].slot, first_slot);
  ASSERT_EQ(scheduler.applied[0].actuation.lc_delegation.nof_ues, 2U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[0].ue_index, 0U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[1].ue_index, 1U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[1].dl_lcids_to_add, (uint64_t{1} << 4U) | (1U << 6U));
  // The release of a signalling bearer changes nothing and is not handed to the scheduler.
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[0].dl_lcids_to_release, 0U);
  EXPECT_EQ(scheduler.applied[1].slot, second_slot);
  ASSERT_EQ(scheduler.applied[1].actuation.lc_delegation.nof_ues, 1U);
  EXPECT_EQ(scheduler.applied[1].actuation.lc_delegation.ues[0].ue_index, 2U);
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 4U);
}

TEST_F(llc_control_test, more_ues_than_an_actuation_names_are_split)
{
  lc_handling_ctrl_s message;
  for (unsigned ue = 0; ue != 18; ++ue) {
    append(message, hold(100 + ue, {4}, slot_after(6), {1}, slot_after(6)));
  }
  // The cell of the test holds delegated channels of any number of UEs: the split is what is looked at.
  const control_outcome outcome = wait(send(message));
  ASSERT_TRUE(outcome.success) << outcome.detail;
  ASSERT_EQ(scheduler.applied.size(), 2U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.nof_ues, 16U);
  EXPECT_EQ(scheduler.applied[1].actuation.lc_delegation.nof_ues, 2U);
  EXPECT_EQ(scheduler.applied[0].slot, scheduler.applied[1].slot);
}

TEST_F(llc_control_test, target_and_validity_of_the_envelope_replace_the_starting_slots)
{
  // The starting slots of the message lie in the past: with a target they are not read.
  const slot_info_s         stale   = slot_after(0);
  const slot_point_extended target  = slot + 9;
  const control_outcome     outcome = wait(send(hold(104, {5}, stale, {2}, stale), dapp, slot_target::after(9), 40));
  ASSERT_TRUE(outcome.success) << outcome.detail;
  ASSERT_EQ(scheduler.applied.size(), 1U);
  EXPECT_EQ(scheduler.applied[0].slot, target);
  EXPECT_EQ(scheduler.applied[0].actuation.validity_slots, 40U);
  EXPECT_EQ(outcome.slot, to_slot_time(target));

  // An absolute target with its hyper frame.
  const slot_point_extended exact  = slot + 20;
  const control_outcome     second = wait(send(
      hold(104, {6}, stale, {2}, stale), dapp, slot_target::at(exact.hyper_sfn(), exact.sfn(), exact.slot_index())));
  ASSERT_TRUE(second.success) << second.detail;
  EXPECT_EQ(scheduler.applied.back().slot, exact);
}

TEST_F(llc_control_test, late_control_is_refused_with_the_slot_seen_and_nothing_reaches_the_scheduler)
{
  const slot_time seen = to_slot_time(slot);
  // One slot ahead is closer than the minimum lead of two slots; the slot of now and an earlier one have passed.
  for (const int lead : {1, 0, -3}) {
    const auto waiter = send(hold(100, {5}, slot_after(lead), {1}, slot_after(lead)));
    ASSERT_TRUE(waiter->done()) << "A late control is answered at once";
    const control_outcome outcome = waiter->take();
    EXPECT_FALSE(outcome.success);
    EXPECT_EQ(outcome.cause, control_cause::target_missed) << "lead " << lead;
    EXPECT_EQ(outcome.slot, seen);
    EXPECT_FALSE(outcome.outcome.empty()) << "The received timestamp accompanies the failure";
  }
  const auto relative = send(hold(100, {5}, slot_after(9), {1}, slot_after(9)), dapp, slot_target::after(1));
  ASSERT_TRUE(relative->done());
  EXPECT_EQ(relative->take().cause, control_cause::target_missed);
  run_slots(20);
  EXPECT_TRUE(scheduler.applied.empty());
  EXPECT_EQ(service->get_control_stats().nof_refused, 4U);
}

TEST_F(llc_control_test, controls_that_cannot_be_read_or_served_are_refused_with_their_cause)
{
  const std::vector<uint8_t> header  = pack_control_header(1, 1);
  const std::vector<uint8_t> message = pack_lc_handling(hold(100, {5}, slot_after(6), {1}, slot_after(6)));
  const auto                 refused = [this](const std::vector<uint8_t>& hdr, const std::vector<uint8_t>& msg) {
    const auto waiter = send_octets(hdr, msg);
    EXPECT_TRUE(waiter->done());
    const control_outcome outcome = waiter->take();
    EXPECT_FALSE(outcome.success);
    EXPECT_FALSE(outcome.detail.empty());
    return outcome.cause;
  };
  EXPECT_EQ(refused({0xff}, message), control_cause::header_invalid);
  EXPECT_EQ(refused({}, message), control_cause::header_invalid);
  EXPECT_EQ(refused(pack_control_header(3, 1), message), control_cause::not_supported);
  EXPECT_EQ(refused(pack_control_header(1, 2), message), control_cause::not_supported);
  EXPECT_EQ(refused(header, {0xff, 0xff}), control_cause::message_invalid);
  EXPECT_EQ(refused(header, {}), control_cause::message_invalid);
  // Every truncation of a valid message is refused or, where the grammar ends early, read as a valid one.
  for (size_t length = 0; length != message.size(); ++length) {
    const auto waiter = send_octets(header, {message.begin(), message.begin() + length});
    if (waiter->done()) {
      EXPECT_FALSE(waiter->take().success) << "length " << length;
    } else {
      wait(waiter);
    }
  }

  // A signalling bearer is never delegated.
  for (const uint8_t srb : {1, 2, 3}) {
    const auto waiter = send(hold(100, {srb}, slot_after(6), {1}, slot_after(6)));
    ASSERT_TRUE(waiter->done());
    EXPECT_EQ(waiter->take().cause, control_cause::message_invalid);
  }
  // A starting slot of another subcarrier spacing, or beyond the slots of a frame.
  slot_info_s wrong = slot_after(6);
  wrong.scs         = slot_info_s::scs_e::scs_15;
  wrong.slot_index  = 3;
  auto waiter       = send(hold(100, {5}, wrong, {1}, wrong));
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::message_invalid);
  // A UE that the DU does not have, and a UE that is not identified as a UE of a DU.
  waiter = send(hold(999, {5}, slot_after(6), {1}, slot_after(6)));
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::ue_unknown);
  lc_handling_ctrl_s other = hold(100, {5}, slot_after(6), {1}, slot_after(6));
  other.lc_ue_id_list[0].ue_id.set(asn1::e2sm::ue_id_c::types::gnb_cu_up_ue_id);
  other.lc_ue_id_list[0].ue_id.gnb_cu_up_ue_id().gnb_cu_cp_ue_e1ap_id = 4;
  waiter                                                              = send(other);
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::ue_unknown);

  run_slots(10);
  EXPECT_TRUE(scheduler.applied.empty()) << "Nothing of a refused control reaches the scheduler";
}

TEST_F(llc_control_test, a_channel_in_both_lists_from_one_slot_is_released)
{
  ASSERT_TRUE(wait(send(hold(100, {5, 6}, slot_after(4), {1}, slot_after(4)))).success);
  scheduler.applied.clear();
  // The grammar asks for a channel to add: a control that only releases names the channel in both lists.
  ASSERT_TRUE(wait(send(hold(100, {5}, slot_after(4), {5}, slot_after(4)))).success);
  ASSERT_EQ(scheduler.applied.size(), 1U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[0].dl_lcids_to_add, 0U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[0].dl_lcids_to_release, uint64_t{1} << 5U);
  EXPECT_EQ(scheduler.delegated(0), uint64_t{1} << 6U);
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 1U);
}

TEST_F(llc_control_test, a_channel_belongs_to_the_controller_that_delegated_it)
{
  ASSERT_TRUE(wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), ric)).success);
  ASSERT_EQ(service->get_control_stats().nof_delegated_channels, 1U);

  // Another controller neither adds nor releases the channel.
  auto waiter = send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), dapp);
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::not_owner);
  waiter = send(hold(100, {6}, slot_after(4), {5}, slot_after(4)), dapp);
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::not_owner);
  // It may take another channel of the same UE.
  ASSERT_TRUE(wait(send(hold(100, {6}, slot_after(4), {1}, slot_after(4)), dapp)).success);
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 2U);

  // Once the owner has released the channel, the other controller may take it.
  ASSERT_TRUE(wait(send(hold(100, {7}, slot_after(4), {5}, slot_after(4)), ric)).success);
  ASSERT_TRUE(wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), dapp)).success);
}

TEST_F(llc_control_test, what_the_scheduler_ends_on_its_own_frees_the_channel_for_other_controllers)
{
  ASSERT_TRUE(wait(send(hold(100, {5, 6}, slot_after(4), {1}, slot_after(4)), ric)).success);
  ASSERT_EQ(service->get_control_stats().nof_delegated_channels, 2U);

  // The scheduler reports that the watchdog took channel 5 back.
  slot_lc_control_record record;
  record.kind                    = slot_lc_control_record_kind::delegation_end;
  record.delegation_end.ue_index = 0;
  record.delegation_end.reason   = slot_delegation_end_reason::watchdog;
  record.delegation_end.dl_lcids = uint64_t{1} << 5U;
  cells[0]->push_lc_control_record(record);
  ASSERT_TRUE(eventually([this]() { return service->get_control_stats().nof_delegated_channels == 1; }));
  EXPECT_EQ(service->get_control_stats().nof_watchdog_ends, 1U);
  EXPECT_EQ(service->get_control_stats().nof_delegation_ends, 1U);
  EXPECT_TRUE(wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), dapp)).success);
}

TEST_F(llc_control_test, a_control_that_the_scheduler_refuses_fails_and_leaves_nothing_delegated)
{
  // The first actuation applies, the second names a channel that the scheduler does not know.
  scheduler.refuse_lcid      = 9;
  lc_handling_ctrl_s message = hold(100, {5}, slot_after(4), {1}, slot_after(4));
  append(message, hold(101, {9}, slot_after(8), {1}, slot_after(8)));
  const slot_point_extended refused_slot = slot + 8;

  const control_outcome outcome = wait(send(message));
  EXPECT_FALSE(outcome.success);
  EXPECT_EQ(outcome.cause, control_cause::refused);
  EXPECT_EQ(outcome.slot, to_slot_time(refused_slot));
  EXPECT_FALSE(outcome.outcome.empty());

  // What the first actuation delegated is taken back at the next slot.
  run_slots(3);
  ASSERT_EQ(scheduler.applied.size(), 2U);
  EXPECT_EQ(scheduler.applied[0].actuation.lc_delegation.ues[0].dl_lcids_to_add, uint64_t{1} << 5U);
  const applied_actuation& rollback = scheduler.applied[1];
  ASSERT_EQ(rollback.actuation.lc_delegation.nof_ues, 1U);
  EXPECT_EQ(rollback.actuation.lc_delegation.ues[0].ue_index, 0U);
  EXPECT_EQ(rollback.actuation.lc_delegation.ues[0].dl_lcids_to_add, 0U);
  EXPECT_EQ(rollback.actuation.lc_delegation.ues[0].dl_lcids_to_release, uint64_t{1} << 5U);
  EXPECT_EQ(scheduler.delegated(0), 0U);

  const control_stats stats = service->get_control_stats();
  EXPECT_EQ(stats.nof_failed, 1U);
  EXPECT_EQ(stats.nof_rollbacks, 1U);
  EXPECT_EQ(stats.nof_delegated_channels, 0U);
}

TEST_F(llc_control_test, rollback_keeps_what_the_controller_held_before_the_control)
{
  ASSERT_TRUE(wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4)))).success);
  scheduler.applied.clear();
  scheduler.refuse_lcid = 9;
  // The control adds channel 5 again, with channel 6, and then fails.
  lc_handling_ctrl_s message = hold(100, {5, 6}, slot_after(4), {1}, slot_after(4));
  append(message, hold(101, {9}, slot_after(8), {1}, slot_after(8)));
  EXPECT_FALSE(wait(send(message)).success);
  run_slots(3);
  EXPECT_EQ(scheduler.delegated(0), uint64_t{1} << 5U) << "Channel 5 was held before the failed control";
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 1U);
}

TEST_F(llc_control_test, a_scheduler_that_never_reports_ends_the_control_with_a_timeout)
{
  const auto waiter = send(hold(100, {5}, slot_after(4), {1}, slot_after(4)));
  ASSERT_FALSE(waiter->done());
  // No slot runs: the scheduler has stopped.
  ASSERT_TRUE(waiter->wait_for(std::chrono::milliseconds(3000)));
  const control_outcome outcome = waiter->take();
  EXPECT_FALSE(outcome.success);
  EXPECT_EQ(outcome.cause, control_cause::timeout);
  EXPECT_FALSE(outcome.slot.valid());

  // When it runs again and applies the actuation, the executor takes the channel back.
  run_slots(6);
  ASSERT_TRUE(eventually([this]() { return service->get_control_stats().nof_rollbacks == 1; }));
  run_slots(2);
  EXPECT_EQ(scheduler.delegated(0), 0U);
}

TEST_F(llc_control_test, a_controller_that_goes_away_gets_its_channels_released_at_the_next_slot)
{
  ASSERT_TRUE(wait(send(hold(100, {5, 6}, slot_after(4), {1}, slot_after(4)), dapp)).success);
  ASSERT_TRUE(wait(send(hold(101, {4}, slot_after(4), {1}, slot_after(4)), dapp)).success);
  ASSERT_TRUE(wait(send(hold(102, {8}, slot_after(4), {1}, slot_after(4)), ric)).success);
  service->release_controller(dapp);
  run_slots(2);
  EXPECT_EQ(scheduler.delegated(0), 0U);
  EXPECT_EQ(scheduler.delegated(1), 0U);
  EXPECT_EQ(scheduler.delegated(2), uint64_t{1} << 8U);
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 1U);
}

TEST_F(llc_control_two_cell_test, the_cell_of_a_ue_comes_from_its_identifier_or_from_the_envelope)
{
  // Without a cell the UE cannot be placed in a DU with two cells.
  auto waiter = send(hold(100, {5}, slot_after(4), {1}, slot_after(4)));
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::ue_unknown);

  // cell-RNTI names the second cell.
  lc_handling_ctrl_s message = hold(100, {5}, slot_after(4), {1}, slot_after(4));
  set_cell(message.lc_ue_id_list[0].ue_id, {0x00, 0xf1, 0x10}, 0x66c001);
  control_outcome outcome = wait(send(message));
  ASSERT_TRUE(outcome.success) << outcome.detail;
  EXPECT_EQ(outcome.cell, to_du_cell_index(1));
  ASSERT_EQ(scheduler.applied.size(), 1U);

  // A cell that the DU does not serve.
  set_cell(message.lc_ue_id_list[0].ue_id, {0x00, 0xf1, 0x10}, 0x77);
  waiter = send(message);
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::ue_unknown);

  // The envelope names the first cell.
  outcome = wait(send(hold(101, {5}, slot_after(4), {1}, slot_after(4)), ric, std::nullopt, 0, to_du_cell_index(0)));
  ASSERT_TRUE(outcome.success) << outcome.detail;
  EXPECT_EQ(outcome.cell, to_du_cell_index(0));
}

} // namespace

// Two Near-RT RICs are two controllers (the E2 agent gives the RIC of index i the controller 1 + i). The first
// that delegates a channel holds it; the refusal of the other names the holder; the channel returns when the holder's
// association goes.
TEST_F(llc_control_test, a_channel_that_one_ric_holds_is_refused_to_another_ric_by_name)
{
  constexpr uint64_t ric_0 = 1;
  constexpr uint64_t ric_1 = 2;
  ASSERT_TRUE(wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), ric_0)).success);

  auto waiter = send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), ric_1);
  ASSERT_TRUE(waiter->done());
  control_outcome refused = waiter->take();
  EXPECT_EQ(refused.cause, control_cause::not_owner);
  EXPECT_NE(refused.detail.find("Near-RT RIC 0 of E2"), std::string::npos) << refused.detail;

  // A dApp is named by its association.
  constexpr uint64_t dapp_association_3 = (uint64_t{1} << 32U) + 3;
  waiter                                = send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), dapp_association_3);
  ASSERT_TRUE(waiter->done());
  EXPECT_EQ(waiter->take().cause, control_cause::not_owner);

  // RIC 0 loses its association: the agent releases its controller and RIC 1 takes the channel.
  service->release_controller(ric_0);
  run_slots(2);
  EXPECT_EQ(service->get_control_stats().nof_delegated_channels, 0U);
  ASSERT_TRUE(wait(send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), ric_1)).success);
  waiter = send(hold(100, {5}, slot_after(4), {1}, slot_after(4)), ric_0);
  ASSERT_TRUE(waiter->done());
  refused = waiter->take();
  EXPECT_EQ(refused.cause, control_cause::not_owner);
  EXPECT_NE(refused.detail.find("Near-RT RIC 1 of E2"), std::string::npos) << refused.detail;
}
