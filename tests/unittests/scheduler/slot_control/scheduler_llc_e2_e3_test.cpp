// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief The Lower Layers Control REPORT services of a scheduler, seen by an xApp over E2 and by a dApp over E3.

#include "scheduler_llc_e2_e3_test_bench.h"

namespace {

// The E3 agent advertises the function by the name E3SM-LLC, the version of the specification and the
// O-RAN object identifier, with the E2SM-LLC RAN function definition as its data.
TEST_F(scheduler_llc_e2_e3_test, e3_setup_advertises_e3sm_llc_with_the_e2sm_llc_function_definition)
{
  const auto response = dapp->setup();
  ASSERT_TRUE(response.has_value());
  const e3ap_ran_function_definition* function = nullptr;
  for (const auto& candidate : response->ran_functions) {
    if (candidate.ran_function_name == "E3SM-LLC") {
      function = &candidate;
    }
  }
  ASSERT_NE(function, nullptr);
  EXPECT_EQ(function->ran_function_identifier, 13);
  EXPECT_EQ(function->ran_function_version, "01.00.05");
  EXPECT_EQ(function->ran_function_oid, (std::vector<uint32_t>{1, 3, 6, 1, 4, 1, 53148, 1, 1, 2, 5}));
  // One telemetry identifier per REPORT style, and no control.
  EXPECT_EQ(function->telemetry_identifiers, (std::vector<uint16_t>{1, 2}));
  EXPECT_TRUE(function->control_identifiers.empty());
  // The function data is the RAN function definition that the E2 Setup Request carries.
  EXPECT_EQ(function->ran_function_data, golden("ran_function_definition_report"));
  EXPECT_EQ(function->ran_function_data, service->ran_function_definition());
}

// What the function cannot serve is refused with a cause and a text, and reserves nothing.
TEST_F(scheduler_llc_e2_e3_test, e3_subscriptions_that_cannot_be_served_are_refused)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto trigger = periodic_trigger(5);
  const auto action  = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status});
  const auto refused = [](const std::optional<e3ap_subscription_response>& response, e3ap_cause cause) {
    EXPECT_TRUE(response.has_value());
    if (response.has_value()) {
      EXPECT_EQ(response->response_code, e3ap_response_code::negative);
      EXPECT_EQ(response->cause, std::optional<e3ap_cause>(cause));
      EXPECT_FALSE(response->detail.empty());
    }
  };

  // No subscription data, and data that is not the container.
  refused(e3_subscribe(2, {}), e3ap_cause::invalid_request);
  refused(e3_subscribe(2, {0xff, 0xff, 0xff}), e3ap_cause::invalid_request);
  // The telemetry identifier is not the style of the action.
  refused(e3_subscribe(1, subscription_data(trigger, action)), e3ap_cause::invalid_request);
  // A period other than that of the event trigger.
  refused(e3_subscribe(2, subscription_data(trigger, action), {}, std::chrono::microseconds(7000)),
          e3ap_cause::invalid_request);
  // SRS, DL PDCP buffer status, and events connected by "and".
  refused(e3_subscribe(1, subscription_data(golden("event_trigger_csi_any_ue"), golden("action_definition_srs"))),
          e3ap_cause::invalid_request);
  refused(e3_subscribe(2, subscription_data(trigger, golden("action_definition_all_measurements"))),
          e3ap_cause::invalid_request);
  refused(e3_subscribe(
              1, subscription_data(golden("event_trigger_srs_or_csi_global_group"), golden("action_definition_csi"))),
          e3ap_cause::invalid_request);
  // A slot grid for a report that follows events.
  refused(e3_subscribe(1,
                       subscription_data(golden("event_trigger_csi_any_ue"), golden("action_definition_csi")),
                       e3ap_time_alignment{4, 0, std::nullopt}),
          e3ap_cause::invalid_request);
  // A cell that the DU does not serve.
  refused(e3_subscribe(2, subscription_data(trigger, action), e3ap_time_alignment{4, 0, uint16_t{3}}),
          e3ap_cause::invalid_request);
  EXPECT_EQ(service->stats().nof_streams, 0U);

  // The same request without the fault is admitted, and the response states its period in microseconds.
  auto response = e3_subscribe(2, subscription_data(trigger, action), {}, std::chrono::microseconds(5000));
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->response_code, e3ap_response_code::positive);
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(5000)));
  EXPECT_EQ(service->stats().nof_streams, 1U);
}

// Parity: for the same report, the octets of the RIC Indication header and message that the xApp receives over E2
// are the octets that the dApp receives in protocolData over E3, for every slot of the report grid.
TEST_F(scheduler_llc_e2_e3_test, e2_and_e3_receive_the_same_octets_for_the_same_slot)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto trigger = periodic_trigger(5);
  const auto action  = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status,
                                            lower_layers_meas_type_e::dl_harq_statistics,
                                            lower_layers_meas_type_e::slot_time_stamp});

  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, e2_subscribe(7, trigger, action).pdu.type().value);
  auto response = e3_subscribe(2, subscription_data(trigger, action));
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(5000)));
  // One stream for the two subscribers.
  EXPECT_EQ(service->stats().nof_streams, 1U);

  unsigned nof_reports     = 0;
  int64_t  nof_acks        = 0;
  int64_t  largest_buffer  = 0;
  uint64_t previous_e3_seq = 0;
  for (unsigned n = 0; n != 400; ++n) {
    // UE 0 has a full buffer, UE 1 a small one that the scheduler empties.
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 500000});
    if (n % 40 == 0) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), LCID_MIN_DRB, 300});
    }
    run_slot();
    const uint64_t index = current_index();
    // 5 ms are 10 slots of 30 kHz.
    if (index % 10 != 0) {
      continue;
    }
    const auto over_e2 = next_e2_indication();
    const auto over_e3 = next_e3_indication();
    ASSERT_TRUE(over_e2.has_value()) << "slot " << index;
    ASSERT_TRUE(over_e3.has_value()) << "slot " << index;
    ++nof_reports;

    // The octets are the same.
    EXPECT_EQ(to_octets((*over_e2)->ric_ind_msg), over_e3->message) << "slot " << index;
    EXPECT_EQ(to_octets((*over_e2)->ric_ind_hdr), over_e3->header) << "slot " << index;
    EXPECT_EQ((*over_e2)->ran_function_id, e2_ran_function_id);
    EXPECT_EQ(over_e3->telemetry_id, 2);
    // The agent numbers the indications of the subscription without a gap.
    EXPECT_EQ(over_e3->sequence, previous_e3_seq + 1);
    previous_e3_seq = over_e3->sequence;

    // The radio time of the E3 indication is the slot of the measurements, and the slot that the scheduler decided.
    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, over_e3->message));
    const auto& items = std::get<e2sm_llc_ind_msg_format2_s>(message.ric_ind_msg_formats).lower_layers_meas_list;
    ASSERT_GE(items.size(), 2U);
    ASSERT_LE(items.size(), 3U);
    const auto& stamp = items[0].slot_time_stamp;
    EXPECT_EQ(over_e3->time.frame, stamp.slot_info.sfn);
    EXPECT_EQ(over_e3->time.slot, stamp.slot_info.slot_index);
    EXPECT_EQ(over_e3->time.slots_per_frame, 20);
    EXPECT_EQ(over_e3->time.cell, std::optional<uint16_t>(0));
    EXPECT_EQ((static_cast<uint64_t>(over_e3->time.hyper_frame.value_or(0)) * 1024U + over_e3->time.frame) * 20U +
                  over_e3->time.slot,
              index);
    ASSERT_TRUE(over_e3->time.utc_ns.has_value());
    EXPECT_EQ(stamp.slot_start_time, to_ntp_timestamp(*over_e3->time.utc_ns));

    // The contents are those of the scheduler: the buffers of the two UEs, and the HARQ feedback of UE 0.
    const auto& rlc = std::get<dl_rlc_buffer_status_s>(items[0].lower_layers_meas_type);
    ASSERT_EQ(rlc.dl_rlc_ue_ids_list.size(), 2U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 100U);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].ue_id.gnb_du_ue_id().cell_rnti->c_rnti, 0x4601U);
    // The signalling radio bearers with the largest time to live, and the data radio bearer last.
    const auto& bearers = rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list;
    ASSERT_GE(bearers.size(), 2U);
    for (size_t b = 0; b + 1 != bearers.size(); ++b) {
      EXPECT_LT(bearers[b].lc_id, 4);
      EXPECT_EQ(bearers[b].dl_rlc_hol_time_to_live, 1023);
    }
    EXPECT_EQ(bearers.back().lc_id, 4);
    largest_buffer = std::max(largest_buffer, bearers.back().dl_rlc_buffer_occupancy);
    EXPECT_GT(bearers.back().dl_rlc_buffer_occupancy, 100000);
    // The scheduler was told no arrival time: the whole budget of 5QI 9, 300 ms.
    EXPECT_EQ(bearers.back().dl_rlc_hol_time_to_live, 600);
    for (const auto& item : items) {
      if (const auto* harq = std::get_if<dl_harq_statistics_s>(&item.lower_layers_meas_type)) {
        for (const auto& ue : harq->dl_harq_ue_id_list) {
          ASSERT_EQ(ue.dl_harq_codeword_list.size(), 1U);
          nof_acks += ue.dl_harq_codeword_list[0].dl_su_ack_count;
          EXPECT_EQ(ue.dl_harq_codeword_list[0].dl_mu_ack_count, 0);
        }
      }
    }
    EXPECT_TRUE(std::holds_alternative<slot_time_stamp_meas_s>(items.back().lower_layers_meas_type));
  }
  EXPECT_EQ(nof_reports, 40U);
  EXPECT_GT(nof_acks, 20);
  EXPECT_GT(largest_buffer, 400000);
  // One collection per slot of the grid, for the two subscribers.
  EXPECT_EQ(service->stats().nof_collections, 40U);
  EXPECT_EQ(service->stats().nof_indications, 80U);
  EXPECT_EQ(service->stats().nof_missed_snapshots, 0U);
}

// COH-ENH (d): a dApp that states its period in slots, with timeAlignment, joins the stream of an xApp whose period
// in milliseconds is the same grid.
TEST_F(scheduler_llc_e2_e3_test, a_slot_aligned_e3_subscription_shares_the_report_of_an_e2_subscription)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto action =
      measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status, lower_layers_meas_type_e::slot_time_stamp});
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, e2_subscribe(7, periodic_trigger(2), action).pdu.type().value);
  // The reporting period of the trigger is replaced by the grid: 4 slots of 30 kHz are the 2 ms of the xApp.
  auto response =
      e3_subscribe(2, subscription_data(periodic_trigger(1000), action), e3ap_time_alignment{4, 0, uint16_t{0}});
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(2000)));
  EXPECT_EQ(service->stats().nof_streams, 1U);

  unsigned nof_reports = 0;
  for (unsigned n = 0; n != 40; ++n) {
    run_slot();
    if (current_index() % 4 != 0) {
      continue;
    }
    const auto over_e2 = next_e2_indication();
    const auto over_e3 = next_e3_indication();
    ASSERT_TRUE(over_e2.has_value());
    ASSERT_TRUE(over_e3.has_value());
    EXPECT_EQ(to_octets((*over_e2)->ric_ind_msg), over_e3->message);
    EXPECT_EQ(over_e3->time.slot % 4, 0);
    ++nof_reports;
  }
  EXPECT_EQ(nof_reports, 10U);
}

// Over both interfaces, the copy of a CSI report reaches the xApp and the dApp with the same octets.
TEST_F(scheduler_llc_e2_e3_test, csi_copies_reach_e2_and_e3_with_the_same_octets)
{
  ASSERT_TRUE(dapp->setup().has_value());
  const auto trigger = golden("event_trigger_csi_any_ue");
  const auto action  = golden("action_definition_csi");
  ASSERT_EQ(e2ap_pdu_c::types_opts::successful_outcome, e2_subscribe(9, trigger, action).pdu.type().value);
  auto response = e3_subscribe(1, subscription_data(trigger, action));
  ASSERT_TRUE(response.has_value());
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // A report that follows events has no period.
  EXPECT_FALSE(response->periodicity.has_value());

  run_slot();
  slot_clock_reading clock;
  ASSERT_TRUE(control->read_clock(clock));
  // A UCI received four slots before the slot that the scheduler decides.
  const slot_point sl_rx = to_slot_point_extended(clock.slot).without_hyper_sfn() - 4;

  seams::uci_csi_raw_record record{};
  record.du_ue_index    = 1;
  record.rnti           = 0x4602;
  record.report_cfg_id  = 0;
  record.channel        = seams::uci_csi_raw_record::channel_pucch;
  record.part1_nof_bits = 7;
  record.part1[0]       = 0xb4;
  seams::emit(record, seams::make_seam_point(0, sl_rx, to_rnti(0x4602)));

  const auto over_e2 = next_e2_indication();
  const auto over_e3 = next_e3_indication();
  ASSERT_TRUE(over_e2.has_value());
  ASSERT_TRUE(over_e3.has_value());
  EXPECT_EQ(to_octets((*over_e2)->ric_ind_msg), over_e3->message);
  EXPECT_EQ(to_octets((*over_e2)->ric_ind_hdr), over_e3->header);
  EXPECT_EQ(over_e3->telemetry_id, 1);
  EXPECT_EQ(over_e3->time.frame, sl_rx.sfn());
  EXPECT_EQ(over_e3->time.slot, sl_rx.slot_index());

  e2sm_llc_ind_hdr_s header;
  ASSERT_TRUE(unpack_llc(header, over_e3->header));
  EXPECT_EQ(header.ric_event_trigger_condition_id, 1U);
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, over_e3->message));
  const auto& format1 = std::get<e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats);
  EXPECT_EQ(format1.slot_time_stamp.slot_info.sfn, sl_rx.sfn());
  EXPECT_EQ(format1.slot_time_stamp.slot_info.slot_index, sl_rx.slot_index());
  const auto& csi = std::get<csi_s>(format1.lower_layers_info_type);
  ASSERT_EQ(csi.csi_ue_id_list.size(), 1U);
  EXPECT_EQ(csi.csi_ue_id_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
  EXPECT_EQ(csi.csi_ue_id_list[0].csi_report_list[0].csi_fields_csi_report_part1.octets, (std::vector<uint8_t>{0xb4}));
}

} // namespace
