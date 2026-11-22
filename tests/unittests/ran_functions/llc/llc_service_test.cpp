// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "lib/ran_functions/llc/llc_slot_start.h"
#include "llc_test_doubles.h"
#include "ocudu/adt/complex.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_point_helpers.h"
#include "ocudu/instrumentation/seams/seam_records.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <gtest/gtest.h>
#include <map>

using namespace ocudu;
using namespace ocudu::llc;
using namespace asn1::e2sm_llc;

namespace {

/// Seconds between the prime epoch of NTP and the Unix epoch.
constexpr uint64_t ntp_unix_offset_s = 2208988800ULL;

uint64_t ntp_seconds(const std::array<uint8_t, 8>& stamp)
{
  return (static_cast<uint64_t>(stamp[0]) << 24U) | (static_cast<uint64_t>(stamp[1]) << 16U) |
         (static_cast<uint64_t>(stamp[2]) << 8U) | stamp[3];
}

uint64_t ntp_fraction(const std::array<uint8_t, 8>& stamp)
{
  return (static_cast<uint64_t>(stamp[4]) << 24U) | (static_cast<uint64_t>(stamp[5]) << 16U) |
         (static_cast<uint64_t>(stamp[6]) << 8U) | stamp[7];
}

/// UTC of a slot time stamp in nanoseconds since the Unix epoch.
uint64_t utc_ns_of(const slot_time_stamp_s& stamp)
{
  return (ntp_seconds(stamp.slot_start_time) - ntp_unix_offset_s) * 1'000'000'000ULL +
         ((ntp_fraction(stamp.slot_start_time) * 1'000'000'000ULL) >> 32U);
}

/// Core over a scripted slot control plane with one cell of 30 kHz, and the seams of the process.
class llc_service_test : public ::testing::Test
{
protected:
  llc_service_test()
  {
    ue_ids.ids = {{to_du_ue_index(0), 100}, {to_du_ue_index(1), 101}, {to_du_ue_index(2), 102}};
    // The slots of the scripted cells follow each other in real time, as those of a radio.
    for (auto& scripted : plane->cells) {
      scripted.paced = true;
    }
    drain->start(std::chrono::microseconds(200));
    make_service();
  }

  ~llc_service_test() override
  {
    service.reset();
    drain->stop();
  }

  /// Waits until the drain worker has handed to the core every record emitted before the call.
  void wait_for_drain() const
  {
    // The round in progress may have begun before the records: the one after it drains them.
    const uint64_t done     = drain->nof_rounds() + 2;
    const auto     deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (drain->nof_rounds() < done and std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_GE(drain->nof_rounds(), done);
  }

  void make_service(bool with_seams = true, bool with_plane = true, bool co_located_cu_up = false)
  {
    service_config config;
    config.slot_control     = with_plane ? plane : nullptr;
    config.seams            = with_seams ? drain : nullptr;
    config.co_located_cu_up = co_located_cu_up;
    cell_config cell;
    cell.cell_index = to_du_cell_index(0);
    cell.scs        = subcarrier_spacing::kHz30;
    cell.plmn       = {0x00, 0xf1, 0x10};
    cell.nci        = 0x00066c001ULL;
    cell.processing_delay_slots = processing_delay_slots;
    cell.gps_epoch_offset       = gps_epoch_offset;
    config.cells.push_back(cell);
    config.maximum_indication_bytes = max_bytes;
    config.host_clock_utc_offset    = utc_offset;
    service                         = create_llc_service(std::move(config));
    service->set_ue_id_resolver(&ue_ids);
  }

  scripted_cell_control& cell() { return plane->cells[0]; }

  admission subscribe(std::vector<uint8_t>           trigger,
                      std::vector<uint8_t>           action,
                      report_sink&                   sink,
                      std::optional<slot_alignment>  alignment  = std::nullopt,
                      std::optional<du_cell_index_t> cell_index = std::nullopt)
  {
    subscription_request request;
    request.event_trigger     = trigger;
    request.action_definition = action;
    request.alignment         = alignment;
    request.cell              = cell_index;
    return service->subscribe(request, sink);
  }

  refusal check(const std::vector<uint8_t>& trigger, const std::vector<uint8_t>& action)
  {
    subscription_request request;
    request.event_trigger     = trigger;
    request.action_definition = action;
    return service->check(request, &detail);
  }

  /// Snapshot with the given number of UEs, each with SRB1 and one DRB of LCID 4 with a budget of 300 ms.
  static std::unique_ptr<slot_lower_layers_snapshot> make_snapshot(unsigned nof_ues)
  {
    auto snapshot = std::make_unique<slot_lower_layers_snapshot>();
    std::memset(static_cast<void*>(snapshot.get()), 0, offsetof(slot_lower_layers_snapshot, ues));
    for (unsigned i = 0; i != nof_ues; ++i) {
      auto& ue    = snapshot->ues[snapshot->nof_ues++];
      ue          = {};
      ue.ue_index = static_cast<uint16_t>(i);
      ue.rnti     = static_cast<uint16_t>(0x4601 + i);
      ue.first_lc = snapshot->nof_lcs;
      ue.nof_lcs  = 2;
      auto& srb   = snapshot->lcs[snapshot->nof_lcs++];
      srb         = {};
      srb.lcid    = 1;
      auto& drb   = snapshot->lcs[snapshot->nof_lcs++];
      drb         = {};
      drb.lcid    = 4;
      drb.flags   = slot_lower_layers_lc::flag_pdb_valid;
      drb.pdb_ms  = 300;
    }
    return snapshot;
  }

  /// Runs the scheduler of the test for one slot: the clock moves to the slot, and its snapshot is published when
  /// the slot is on the grid that the core asked for.
  slot_clock_reading run_slot(uint64_t index, const slot_lower_layers_snapshot& content)
  {
    const slot_clock_reading clock  = cell().start_slot(index);
    const uint32_t           period = cell().current_period();
    if (period != 0 and index % period == 0) {
      cell().publish(content);
    }
    return clock;
  }

  static const e2sm_llc_ind_msg_format2_s& format2(const e2sm_llc_ind_msg_s& message)
  {
    return std::get<e2sm_llc_ind_msg_format2_s>(message.ric_ind_msg_formats);
  }

  std::shared_ptr<scripted_control_plane>   plane = std::make_shared<scripted_control_plane>();
  std::shared_ptr<seams::seam_drain_worker> drain = std::make_shared<seams::seam_drain_worker>();
  scripted_ue_ids                           ue_ids;
  uint32_t                                  max_bytes = 8000;
  std::chrono::seconds                      utc_offset{0};
  unsigned                                  processing_delay_slots = 0;
  std::chrono::nanoseconds                  gps_epoch_offset{0};
  std::shared_ptr<llc_service>              service;
  std::string                               detail;
};

// The function definition names the function and lists the styles whose sources the core has.
TEST_F(llc_service_test, function_definition_lists_the_styles_that_the_core_serves)
{
  e2sm_llc_ran_function_definition_s def;
  ASSERT_TRUE(unpack_llc(def, service->ran_function_definition()));
  EXPECT_EQ(def.ran_function_name.ran_function_short_name.to_string(), "ORAN-E2SM-LLC");
  EXPECT_EQ(def.ran_function_name.ran_function_e2sm_o_id.to_string(), "1.3.6.1.4.1.53148.1.1.2.5");
  EXPECT_EQ(def.ran_function_name.ran_function_description.to_string(), "Lower Layers Control");
  ASSERT_EQ(def.ric_event_trigger_style_list.size(), 2U);
  EXPECT_EQ(def.ric_event_trigger_style_list[0].ric_event_trigger_style_type, 1);
  EXPECT_EQ(def.ric_event_trigger_style_list[0].ric_event_trigger_format_type, 1);
  EXPECT_EQ(def.ric_event_trigger_style_list[1].ric_event_trigger_style_type, 2);
  EXPECT_EQ(def.ric_event_trigger_style_list[1].ric_event_trigger_format_type, 2);
  ASSERT_EQ(def.ric_report_style_list.size(), 2U);
  EXPECT_EQ(def.ric_report_style_list[0].ric_report_style_name.to_string(), "Lower Layers Information Copy");
  EXPECT_EQ(def.ric_report_style_list[0].ric_supported_event_trigger_style_type, 1);
  EXPECT_EQ(def.ric_report_style_list[0].ric_report_action_format_type, 1);
  EXPECT_EQ(def.ric_report_style_list[0].ric_ind_hdr_format_type, 1);
  EXPECT_EQ(def.ric_report_style_list[0].ric_ind_msg_format_type, 1);
  EXPECT_EQ(def.ric_report_style_list[1].ric_report_style_name.to_string(), "Lower Layers Measurements");
  EXPECT_EQ(def.ric_report_style_list[1].ric_supported_event_trigger_style_type, 2);
  EXPECT_EQ(def.ric_report_style_list[1].ric_report_action_format_type, 2);
  EXPECT_EQ(def.ric_report_style_list[1].ric_ind_hdr_format_type, 1);
  EXPECT_EQ(def.ric_report_style_list[1].ric_ind_msg_format_type, 2);
  // No CONTROL service is implemented.
  EXPECT_TRUE(def.ric_ctrl_style_list.empty());
  EXPECT_TRUE(service->offers(report_style::information_copy));
  EXPECT_TRUE(service->offers(report_style::measurements));

  // Without the seams there is no source of CSI copies: style 1 is neither offered nor listed.
  make_service(false, true);
  ASSERT_TRUE(unpack_llc(def, service->ran_function_definition()));
  ASSERT_EQ(def.ric_report_style_list.size(), 1U);
  EXPECT_EQ(def.ric_report_style_list[0].ric_report_style_type, 2);
  ASSERT_EQ(def.ric_event_trigger_style_list.size(), 1U);
  EXPECT_EQ(def.ric_event_trigger_style_list[0].ric_event_trigger_style_type, 2);
  EXPECT_FALSE(service->offers(report_style::information_copy));
  EXPECT_EQ(check(csi_trigger(), copy_action()), refusal::event_trigger_not_supported);

  // Without the slot control plane there is no source at all.
  make_service(true, false);
  ASSERT_TRUE(unpack_llc(def, service->ran_function_definition()));
  EXPECT_TRUE(def.ric_report_style_list.empty());
  EXPECT_TRUE(def.ric_event_trigger_style_list.empty());
  EXPECT_FALSE(service->offers(report_style::measurements));
  EXPECT_EQ(check(periodic_trigger(10), measurements_action({lower_layers_meas_type_e::slot_time_stamp})),
            refusal::event_trigger_not_supported);
}

// What the core cannot evaluate or report is refused with a cause, and nothing is reserved for it.
TEST_F(llc_service_test, requests_that_cannot_be_served_are_refused)
{
  const auto rlc_action = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status});

  // Valid requests.
  EXPECT_EQ(check(periodic_trigger(10), rlc_action), refusal::none) << detail;
  EXPECT_EQ(check(csi_trigger(), copy_action()), refusal::none) << detail;
  // An event trigger alone is checked without its action.
  EXPECT_EQ(check(periodic_trigger(10), {}), refusal::none) << detail;

  // Octets that are not the elements.
  EXPECT_EQ(check({0xff, 0xff, 0xff}, rlc_action), refusal::event_trigger_not_supported);
  EXPECT_EQ(check({}, rlc_action), refusal::event_trigger_not_supported);
  EXPECT_EQ(check(periodic_trigger(10), {0xff, 0xff}), refusal::action_not_supported);

  // The copy is of the information whose arrival triggers it, of one type.
  e2sm_llc_event_trigger_s trigger;
  auto&                    event = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>();
  event.msg_list.push_back({1, lower_layers_info_type_e::srs, std::nullopt, std::nullopt});
  EXPECT_EQ(check(pack_llc(trigger), copy_action(lower_layers_info_type_e::srs)), refusal::none) << detail;
  EXPECT_EQ(check(pack_llc(trigger), copy_action()), refusal::action_not_supported);
  EXPECT_EQ(check(csi_trigger(), copy_action(lower_layers_info_type_e::srs)), refusal::action_not_supported);
  event.msg_list[0].logical_or = logical_or_e::true_value;
  event.msg_list.push_back({2, lower_layers_info_type_e::csi, std::nullopt, std::nullopt});
  EXPECT_EQ(check(pack_llc(trigger), copy_action(lower_layers_info_type_e::srs)), refusal::event_trigger_not_supported);
  EXPECT_NE(detail.find("SRS"), std::string::npos);

  // Two events connected by "and".
  event.msg_list.clear();
  event.msg_list.push_back({1, lower_layers_info_type_e::csi, std::nullopt, logical_or_e::false_value});
  event.msg_list.push_back({2, lower_layers_info_type_e::csi, std::nullopt, std::nullopt});
  EXPECT_EQ(check(pack_llc(trigger), copy_action()), refusal::event_trigger_not_supported);
  // The same events connected by "or" are served.
  event.msg_list[0].logical_or = logical_or_e::true_value;
  EXPECT_EQ(check(pack_llc(trigger), copy_action()), refusal::none) << detail;

  // A UE that is not identified as a UE of a gNB-DU.
  event_trigger_ue_info_item_s item;
  asn1::e2sm::ue_id_c           gnb_ue;
  gnb_ue.set(asn1::e2sm::ue_id_c::types::gnb_cu_up_ue_id);
  item.ue_type = gnb_ue;
  e2sm_llc_event_trigger_s periodic;
  auto& format         = periodic.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format2_s>();
  format.report_period = 10;
  format.associated_ue_info.emplace().ue_info_list.push_back(item);
  EXPECT_EQ(check(pack_llc(periodic), rlc_action), refusal::event_trigger_not_supported);

  // A group of UEs of a cell that the DU does not serve, and a group that names nothing.
  group_of_ues_s group;
  group.cell_global_id.emplace().set(asn1::e2sm::cgi_c::types::nr_cgi);
  group.cell_global_id->nr_cgi().plmn_id.from_number(0x00f110);
  group.cell_global_id->nr_cgi().nr_cell_id.from_number(0x123456789ULL);
  format.associated_ue_info->ue_info_list[0].ue_type = group;
  EXPECT_EQ(check(pack_llc(periodic), rlc_action), refusal::event_trigger_not_supported);
  format.associated_ue_info->ue_info_list[0].ue_type = group_of_ues_s{};
  EXPECT_EQ(check(pack_llc(periodic), rlc_action), refusal::event_trigger_not_supported);
  // The cell of the DU is accepted.
  group.cell_global_id->nr_cgi().nr_cell_id.from_number(0x00066c001ULL);
  format.associated_ue_info->ue_info_list[0].ue_type = group;
  EXPECT_EQ(check(pack_llc(periodic), rlc_action), refusal::none) << detail;

  // A DU without its CU-UP in the process has no PDCP.
  EXPECT_EQ(check(periodic_trigger(10),
                  measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status,
                                       lower_layers_meas_type_e::dl_pdcp_buffer_status})),
            refusal::action_not_supported);
  EXPECT_NE(detail.find("PDCP"), std::string::npos);

  // A style with the trigger or the format of the other.
  EXPECT_EQ(check(periodic_trigger(10), copy_action()), refusal::action_not_supported);
  EXPECT_EQ(check(csi_trigger(), rlc_action), refusal::action_not_supported);
  e2sm_llc_action_definition_s wrong_style;
  wrong_style.ric_style_type = 1;
  wrong_style.ric_action_definition_formats.emplace<e2sm_llc_action_definition_format2_s>().meas_to_report_list = {
      lower_layers_meas_type_e::slot_time_stamp};
  EXPECT_EQ(check(periodic_trigger(10), pack_llc(wrong_style)), refusal::action_not_supported);

  // Slot alignments and cells.
  collecting_sink sink;
  EXPECT_EQ(subscribe(periodic_trigger(10), rlc_action, sink, slot_alignment{0, 0}).cause, refusal::invalid_request);
  EXPECT_EQ(subscribe(periodic_trigger(10), rlc_action, sink, slot_alignment{4, 4}).cause, refusal::invalid_request);
  EXPECT_EQ(subscribe(csi_trigger(), copy_action(), sink, slot_alignment{4, 0}).cause, refusal::invalid_request);
  EXPECT_EQ(subscribe(periodic_trigger(10), rlc_action, sink, std::nullopt, to_du_cell_index(1)).cause,
            refusal::invalid_request);

  // Nothing was reserved by the refused requests.
  EXPECT_EQ(service->stats().nof_streams, 0U);
  EXPECT_TRUE(cell().periods.empty());
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::uci_csi_raw), 0U);
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::srs_raw), 0U);
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::rlc_dl_buffer_state), 0U);
}

// A periodic report holds the buffer of every data radio bearer of every UE at a slot of
// the report grid, with its time to live and the time stamp of that slot.
TEST_F(llc_service_test, periodic_buffer_status_reports_follow_the_slot_grid)
{
  collecting_sink sink;
  auto            admitted =
      subscribe(periodic_trigger(10), measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  EXPECT_EQ(admitted.admitted->style(), report_style::measurements);
  // 10 ms are 20 slots of 30 kHz.
  EXPECT_EQ(admitted.admitted->period(), std::chrono::microseconds(10000));
  EXPECT_EQ(cell().current_period(), 20U);

  auto snapshot = make_snapshot(3);
  // UE 0: 1500 bytes whose head-of-line packet is 21 slots old, which is 10.5 ms.
  snapshot->lcs[1].pending_bytes = 1500;
  snapshot->lcs[1].hol_age_slots = 21;
  snapshot->lcs[1].flags |= slot_lower_layers_lc::flag_hol_age_valid;
  // UE 1: a head-of-line packet older than its budget of 300 ms.
  snapshot->lcs[3].pending_bytes = 4000000;
  snapshot->lcs[3].hol_age_slots = 700;
  snapshot->lcs[3].flags |= slot_lower_layers_lc::flag_hol_age_valid;
  // UE 2: nothing buffered, and a budget above the largest time to live.
  snapshot->lcs[5].pdb_ms = 2000;
  // The signalling bearer of UE 2 has data and no budget.
  snapshot->lcs[4].pending_bytes = 77;

  // Slots 12340 to 12379: two of them, 12340 and 12360, are on the grid of 20 slots.
  std::vector<slot_clock_reading> due;
  for (uint64_t index = 12340; index != 12380; ++index) {
    const slot_clock_reading clock = run_slot(index, *snapshot);
    if (index % 20 == 0) {
      due.push_back(clock);
      ASSERT_TRUE(sink.wait_for(due.size()));
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  const auto reports = sink.take();
  ASSERT_EQ(reports.size(), 2U);

  for (size_t n = 0; n != reports.size(); ++n) {
    const auto& got = reports[n];
    EXPECT_EQ(got.style, report_style::measurements);
    EXPECT_EQ(got.cell_index, to_du_cell_index(0));
    EXPECT_EQ(got.slot, due[n].slot);

    // The header is of format 1 and names no condition.
    e2sm_llc_ind_hdr_s header;
    ASSERT_TRUE(unpack_llc(header, got.header));
    EXPECT_FALSE(header.ric_event_trigger_condition_id.has_value());

    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, got.message));
    const auto& items = format2(message).lower_layers_meas_list;
    ASSERT_EQ(items.size(), 1U);

    // Slot time stamp: frame, slot of 30 kHz, and the UTC of the start of the slot on the air, which is the start of
    // its decision for a cell without a processing delay.
    const auto& stamp = items[0].slot_time_stamp;
    EXPECT_EQ(stamp.slot_info.sfn, due[n].slot.sfn);
    EXPECT_EQ(stamp.slot_info.scs, slot_info_s::scs_e::scs_30);
    EXPECT_EQ(stamp.slot_info.slot_index, due[n].slot.slot);
    const int64_t error = static_cast<int64_t>(utc_ns_of(stamp)) - static_cast<int64_t>(due[n].realtime_ns);
    EXPECT_LT(std::abs(error), 200'000) << "the time stamp is the start of the slot";
    EXPECT_EQ(stamp.slot_start_time, to_ntp_timestamp(got.utc_ns));

    const auto& rlc = std::get<dl_rlc_buffer_status_s>(items[0].lower_layers_meas_type);
    ASSERT_EQ(rlc.dl_rlc_ue_ids_list.size(), 3U);
    for (unsigned ue = 0; ue != 3; ++ue) {
      const auto& entry = rlc.dl_rlc_ue_ids_list[ue];
      EXPECT_EQ(entry.ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 100U + ue);
      ASSERT_TRUE(entry.ue_id.gnb_du_ue_id().cell_rnti.is_present());
      EXPECT_EQ(entry.ue_id.gnb_du_ue_id().cell_rnti->c_rnti, 0x4601U + ue);
      EXPECT_EQ(entry.ue_id.gnb_du_ue_id().cell_rnti->cell_global_id.nr_cgi().nr_cell_id.to_number(), 0x00066c001ULL);
      EXPECT_EQ(entry.ue_id.gnb_du_ue_id().cell_rnti->cell_global_id.nr_cgi().plmn_id.to_number(), 0x00f110U);
      // SRB1 and the data radio bearer, in the order of the scheduler.
      ASSERT_EQ(entry.dl_rlc_ue_bearers_list.size(), 2U);
      EXPECT_EQ(entry.dl_rlc_ue_bearers_list[0].lc_id, 1);
      EXPECT_EQ(entry.dl_rlc_ue_bearers_list[1].lc_id, 4);
    }
    // 300 ms less 10.5 ms, in units of 0.5 ms.
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[1].dl_rlc_buffer_occupancy, 1500);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[1].dl_rlc_hol_time_to_live, 600 - 21);
    // The budget is spent: the time to live is zero, not negative.
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[1].dl_rlc_ue_bearers_list[1].dl_rlc_buffer_occupancy, 4000000);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[1].dl_rlc_ue_bearers_list[1].dl_rlc_hol_time_to_live, 0);
    // An empty buffer has its whole budget, which is clamped to 1023.
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[2].dl_rlc_ue_bearers_list[1].dl_rlc_buffer_occupancy, 0);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[2].dl_rlc_ue_bearers_list[1].dl_rlc_hol_time_to_live, 1023);
    // A signalling radio bearer has no budget to violate: the largest time to live, with its buffer.
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[2].dl_rlc_ue_bearers_list[0].dl_rlc_buffer_occupancy, 77);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[2].dl_rlc_ue_bearers_list[0].dl_rlc_hol_time_to_live, 1023);
    EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[0].dl_rlc_buffer_occupancy, 0);
  }
  EXPECT_EQ(service->stats().nof_collections, 2U);
  EXPECT_EQ(service->stats().nof_indications, 2U);

  // The end of the subscription stops the snapshots of the scheduler.
  admitted.admitted.reset();
  EXPECT_EQ(cell().current_period(), 0U);
  EXPECT_EQ(service->stats().nof_streams, 0U);
}

// Where the scheduler was not told the arrival of the head-of-line packet, the core takes it from the
// buffer states that the RLC entities report; where the DU has none, the time to live is the whole budget.
TEST_F(llc_service_test, head_of_line_arrival_comes_from_the_rlc_seam)
{
  collecting_sink sink;
  auto            admitted =
      subscribe(periodic_trigger(1), measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  EXPECT_EQ(cell().current_period(), 2U);
  // The seam is armed for the life of the subscription.
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::rlc_dl_buffer_state), 1U);

  auto snapshot                  = make_snapshot(2);
  snapshot->lcs[1].pending_bytes = 9000;
  snapshot->lcs[3].pending_bytes = 500;

  // The RLC entity of UE 0, LCID 4 reports a head-of-line packet that arrived 40 ms ago.
  const uint64_t now_ns = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
  seams::rlc_dl_buffer_state_record record{};
  record.du_ue_index          = 0;
  record.lcid                 = 4;
  record.pending_bytes        = 9000;
  record.flags                = seams::rlc_dl_buffer_state_record::flag_hol_toa_valid;
  record.hol_toa_monotonic_ns = now_ns - 40'000'000ULL;
  ASSERT_TRUE(seams::armed(seams::seam_id::rlc_dl_buffer_state));
  seams::emit(record);
  wait_for_drain();

  const slot_clock_reading clock = run_slot(2000, *snapshot);
  ASSERT_TRUE(sink.wait_for(1));
  const auto         reports = sink.take();
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  const auto& rlc = std::get<dl_rlc_buffer_status_s>(format2(message).lower_layers_meas_list[0].lower_layers_meas_type);
  ASSERT_EQ(rlc.dl_rlc_ue_ids_list.size(), 2U);
  // 300 ms less the age of the packet at the slot of the report, in units of 0.5 ms.
  const uint64_t age = (clock.monotonic_ns - record.hol_toa_monotonic_ns) / 500'000U;
  EXPECT_GE(age, 80U);
  EXPECT_EQ(rlc.dl_rlc_ue_ids_list[0].dl_rlc_ue_bearers_list[1].dl_rlc_hol_time_to_live, age < 600 ? 600 - age : 0);
  // No arrival is known for the buffer of UE 1: its whole budget, and the core counts it.
  EXPECT_EQ(rlc.dl_rlc_ue_ids_list[1].dl_rlc_ue_bearers_list[1].dl_rlc_buffer_occupancy, 500);
  EXPECT_EQ(rlc.dl_rlc_ue_ids_list[1].dl_rlc_ue_bearers_list[1].dl_rlc_hol_time_to_live, 600);
  EXPECT_EQ(service->stats().nof_unknown_hol, 1U);

  admitted.admitted.reset();
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::rlc_dl_buffer_state), 0U);
}

// The HARQ statistics of a report are the counts since the previous report of the stream.
TEST_F(llc_service_test, harq_statistics_count_since_the_last_report)
{
  collecting_sink sink;
  auto            admitted =
      subscribe(periodic_trigger(1), measurements_action({lower_layers_meas_type_e::dl_harq_statistics}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;

  const auto harq_of = [](const received_report& got) {
    e2sm_llc_ind_msg_s message;
    EXPECT_TRUE(unpack_llc(message, got.message));
    const auto& items = std::get<e2sm_llc_ind_msg_format2_s>(message.ric_ind_msg_formats).lower_layers_meas_list;
    EXPECT_EQ(items.size(), 1U);
    return std::get<dl_harq_statistics_s>(items[0].lower_layers_meas_type);
  };

  auto snapshot = make_snapshot(2);
  // The UEs were active before the subscription.
  snapshot->ues[0].dl_harq_acks  = 1000;
  snapshot->ues[0].dl_harq_nacks = 50;
  snapshot->ues[1].dl_harq_acks  = 0xfffffff0U;

  // The first collection is the start of the counts: it has no statistics to report.
  run_slot(100, *snapshot);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(sink.size(), 0U);
  EXPECT_EQ(service->stats().nof_collections, 1U);

  // Second collection: the difference, also across the wrap of a counter.
  snapshot->ues[0].dl_harq_acks  = 1090;
  snapshot->ues[0].dl_harq_nacks = 58;
  snapshot->ues[0].dl_harq_dtxs  = 2;
  snapshot->ues[1].dl_harq_acks  = 0x00000010U;
  run_slot(102, *snapshot);
  ASSERT_TRUE(sink.wait_for(1));
  auto reports = sink.take();
  auto harq    = harq_of(reports[0]);
  ASSERT_EQ(harq.dl_harq_ue_id_list.size(), 2U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].harq_ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 100U);
  // One codeword: the scheduler transmits one per PDSCH.
  ASSERT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list.size(), 1U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_ack_count, 90);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_nack_count, 8);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_dtx_count, 2);
  // There is no MU-MIMO: its counts are zero.
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_mu_ack_count, 0);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_mu_nack_count, 0);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_mu_dtx_count, 0);
  EXPECT_EQ(harq.dl_harq_ue_id_list[1].dl_harq_codeword_list[0].dl_su_ack_count, 0x20);

  // Third collection: only UE 1 had feedback, and a UE was created since the last report, whose counts start at
  // zero. A UE without feedback is left out.
  snapshot->ues[1].dl_harq_acks = 0x00000015U;
  auto with_new                 = make_snapshot(3);
  with_new->ues[0]              = snapshot->ues[0];
  with_new->ues[1]              = snapshot->ues[1];
  with_new->ues[2].dl_harq_acks = 7;
  with_new->ues[2].dl_harq_dtxs = 1;
  run_slot(104, *with_new);
  ASSERT_TRUE(sink.wait_for(1));
  reports = sink.take();
  harq    = harq_of(reports[0]);
  ASSERT_EQ(harq.dl_harq_ue_id_list.size(), 2U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].harq_ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_ack_count, 5);
  EXPECT_EQ(harq.dl_harq_ue_id_list[1].harq_ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 102U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[1].dl_harq_codeword_list[0].dl_su_ack_count, 7);
  EXPECT_EQ(harq.dl_harq_ue_id_list[1].dl_harq_codeword_list[0].dl_su_dtx_count, 1);

  // Fourth collection: the UE index 0 now belongs to another UE (another C-RNTI), whose counts start at zero.
  with_new->ues[0].rnti          = 0x4700;
  with_new->ues[0].dl_harq_acks  = 3;
  with_new->ues[0].dl_harq_nacks = 0;
  with_new->ues[0].dl_harq_dtxs  = 0;
  run_slot(106, *with_new);
  ASSERT_TRUE(sink.wait_for(1));
  reports = sink.take();
  harq    = harq_of(reports[0]);
  ASSERT_EQ(harq.dl_harq_ue_id_list.size(), 1U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].harq_ue_id.gnb_du_ue_id().cell_rnti->c_rnti, 0x4700U);
  EXPECT_EQ(harq.dl_harq_ue_id_list[0].dl_harq_codeword_list[0].dl_su_ack_count, 3);

  // Fifth collection: nothing happened, and no indication is sent.
  run_slot(108, *with_new);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(sink.size(), 0U);
}

// The measurements of an indication follow the order of the action definition, and the slot time
// stamp measurement states the slot at the time the indication is made.
TEST_F(llc_service_test, measurements_follow_the_action_definition)
{
  collecting_sink sink;
  auto            admitted = subscribe(periodic_trigger(1),
                                       measurements_action({lower_layers_meas_type_e::slot_time_stamp,
                                                            lower_layers_meas_type_e::dl_harq_statistics,
                                                            lower_layers_meas_type_e::dl_rlc_buffer_status,
                                                            lower_layers_meas_type_e::slot_time_stamp}),
                                       sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;

  auto snapshot = make_snapshot(1);
  // First report: no HARQ statistics yet.
  const slot_clock_reading first = run_slot(500, *snapshot);
  ASSERT_TRUE(sink.wait_for(1));
  auto               reports = sink.take();
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  ASSERT_EQ(format2(message).lower_layers_meas_list.size(), 2U);
  EXPECT_TRUE(std::holds_alternative<slot_time_stamp_meas_s>(
      format2(message).lower_layers_meas_list[0].lower_layers_meas_type));
  EXPECT_EQ(format2(message).lower_layers_meas_list[0].slot_time_stamp.slot_info.slot_index, first.slot.slot);
  EXPECT_TRUE(std::holds_alternative<dl_rlc_buffer_status_s>(
      format2(message).lower_layers_meas_list[1].lower_layers_meas_type));

  snapshot->ues[0].dl_harq_acks = 4;
  run_slot(502, *snapshot);
  ASSERT_TRUE(sink.wait_for(1));
  reports = sink.take();
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  const auto& items = format2(message).lower_layers_meas_list;
  ASSERT_EQ(items.size(), 3U);
  EXPECT_TRUE(std::holds_alternative<slot_time_stamp_meas_s>(items[0].lower_layers_meas_type));
  EXPECT_TRUE(std::holds_alternative<dl_harq_statistics_s>(items[1].lower_layers_meas_type));
  EXPECT_TRUE(std::holds_alternative<dl_rlc_buffer_status_s>(items[2].lower_layers_meas_type));
  // The measurements carry the slot of the collected data.
  EXPECT_EQ(items[1].slot_time_stamp, items[2].slot_time_stamp);
  EXPECT_EQ(items[1].slot_time_stamp.slot_info.sfn, (502 / 20) % 1024);
  EXPECT_EQ(items[1].slot_time_stamp.slot_info.slot_index, 502 % 20);
}

// The associated UE information of the trigger selects the UEs of the reports.
TEST_F(llc_service_test, associated_ue_information_selects_the_ues)
{
  const auto action = measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status});
  collecting_sink two_ues;
  collecting_sink whole_cell;
  auto            first = subscribe(periodic_trigger(1, {102, 100, 555}), action, two_ues);
  ASSERT_NE(first.admitted, nullptr) << first.detail;

  e2sm_llc_event_trigger_s trigger;
  auto& format         = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format2_s>();
  format.report_period = 1;
  group_of_ues_s group;
  group.cell_global_id.emplace().set(asn1::e2sm::cgi_c::types::nr_cgi);
  group.cell_global_id->nr_cgi().plmn_id.from_number(0x00f110);
  group.cell_global_id->nr_cgi().nr_cell_id.from_number(0x00066c001ULL);
  event_trigger_ue_info_item_s item;
  item.ue_type = group;
  format.associated_ue_info.emplace().ue_info_list.push_back(item);
  auto second = subscribe(pack_llc(trigger), action, whole_cell);
  ASSERT_NE(second.admitted, nullptr) << second.detail;
  EXPECT_EQ(service->stats().nof_streams, 2U);

  // UE 3 has no identifier yet: the CU has not answered. It is left out and counted.
  auto snapshot = make_snapshot(4);
  run_slot(40, *snapshot);
  ASSERT_TRUE(two_ues.wait_for(1));
  ASSERT_TRUE(whole_cell.wait_for(1));

  const auto ues_of = [](const received_report& got) {
    e2sm_llc_ind_msg_s message;
    EXPECT_TRUE(unpack_llc(message, got.message));
    std::vector<uint64_t> ids;
    for (const auto& ue : std::get<dl_rlc_buffer_status_s>(std::get<e2sm_llc_ind_msg_format2_s>(
                                                               message.ric_ind_msg_formats)
                                                               .lower_layers_meas_list[0]
                                                               .lower_layers_meas_type)
                              .dl_rlc_ue_ids_list) {
      ids.push_back(ue.ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
    }
    return ids;
  };
  EXPECT_EQ(ues_of(two_ues.take()[0]), (std::vector<uint64_t>{100, 102}));
  EXPECT_EQ(ues_of(whole_cell.take()[0]), (std::vector<uint64_t>{100, 101, 102}));
  EXPECT_EQ(service->stats().nof_ues_without_id, 2U);

  // The identifier arrives: the UE is in the next report of the cell.
  ue_ids.ids[to_du_ue_index(3)] = 103;
  run_slot(42, *snapshot);
  ASSERT_TRUE(whole_cell.wait_for(1));
  EXPECT_EQ(ues_of(whole_cell.take()[0]), (std::vector<uint64_t>{100, 101, 102, 103}));
  // An identifier is looked up once per UE, not once per report.
  const unsigned lookups = ue_ids.nof_lookups;
  run_slot(44, *snapshot);
  ASSERT_TRUE(whole_cell.wait_for(1));
  EXPECT_EQ(ue_ids.nof_lookups, lookups);
}

// One service core: subscriptions that ask for the same report share one collection and receive the same octets;
// the scheduler writes its snapshot at the greatest common divisor of the grids.
TEST_F(llc_service_test, identical_subscriptions_share_one_collection)
{
  const auto action = measurements_action(
      {lower_layers_meas_type_e::dl_rlc_buffer_status, lower_layers_meas_type_e::slot_time_stamp});
  collecting_sink e2;
  collecting_sink e3;
  collecting_sink other;
  auto            first  = subscribe(periodic_trigger(10), action, e2);
  auto            second = subscribe(periodic_trigger(10), action, e3);
  ASSERT_NE(first.admitted, nullptr);
  ASSERT_NE(second.admitted, nullptr);
  EXPECT_EQ(service->stats().nof_streams, 1U);
  EXPECT_EQ(cell().current_period(), 20U);

  // A grid of 20 slots stated in slots is the same grid: the subscription joins the stream.
  collecting_sink aligned;
  auto            same = subscribe(periodic_trigger(3), action, aligned, slot_alignment{20, 0});
  ASSERT_NE(same.admitted, nullptr);
  EXPECT_EQ(service->stats().nof_streams, 1U);
  same.admitted.reset();

  // A subscription on a grid of 8 slots, phase 4: the scheduler now writes every 4 slots.
  auto third = subscribe(periodic_trigger(10), action, other, slot_alignment{8, 4});
  ASSERT_NE(third.admitted, nullptr);
  EXPECT_EQ(third.admitted->period(), std::chrono::microseconds(4000));
  EXPECT_EQ(service->stats().nof_streams, 2U);
  EXPECT_EQ(cell().current_period(), 4U);

  auto snapshot                  = make_snapshot(2);
  snapshot->lcs[1].pending_bytes = 100;
  for (uint64_t index = 0; index != 41; ++index) {
    run_slot(index, *snapshot);
    if (index % 4 == 0) {
      // Let the worker take the snapshot before the scheduler of the test runs ahead of it.
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
  }
  ASSERT_TRUE(e2.wait_for(3));
  ASSERT_TRUE(e3.wait_for(3));
  ASSERT_TRUE(other.wait_for(5));
  const auto from_e2    = e2.take();
  const auto from_e3    = e3.take();
  const auto from_other = other.take();
  // Slots 0, 20 and 40 for the grid of 20 slots; 4, 12, 20, 28 and 36 for the grid of 8 slots, phase 4.
  ASSERT_EQ(from_e2.size(), 3U);
  ASSERT_EQ(from_e3.size(), 3U);
  ASSERT_EQ(from_other.size(), 5U);
  for (size_t i = 0; i != 3; ++i) {
    EXPECT_EQ(from_e2[i].message, from_e3[i].message);
    EXPECT_EQ(from_e2[i].header, from_e3[i].header);
    EXPECT_EQ(from_e2[i].slot, from_e3[i].slot);
    EXPECT_EQ(from_e2[i].utc_ns, from_e3[i].utc_ns);
    EXPECT_EQ(from_e2[i].slot.sfn * 20U + from_e2[i].slot.slot, i * 20U);
  }
  for (size_t i = 0; i != 5; ++i) {
    EXPECT_EQ(from_other[i].slot.sfn * 20U + from_other[i].slot.slot, 4U + i * 8U);
  }
  // Eight collections for eleven indications.
  EXPECT_EQ(service->stats().nof_collections, 8U);
  EXPECT_EQ(service->stats().nof_indications, 11U);

  // Each subscription that leaves gives back what only it needed.
  third.admitted.reset();
  EXPECT_EQ(cell().current_period(), 20U);
  first.admitted.reset();
  EXPECT_EQ(cell().current_period(), 20U);
  EXPECT_EQ(service->stats().nof_streams, 1U);
  run_slot(60, *snapshot);
  ASSERT_TRUE(e3.wait_for(1));
  EXPECT_EQ(e2.size(), 0U);
  second.admitted.reset();
  EXPECT_EQ(cell().current_period(), 0U);
}

// A report on more UEs than fit an indication travels as several indications, each within the limit.
TEST_F(llc_service_test, a_large_report_is_split_into_several_indications)
{
  max_bytes = 2000;
  make_service();
  for (unsigned i = 0; i != 300; ++i) {
    ue_ids.ids[to_du_ue_index(i)] = 1000 + i;
  }
  collecting_sink sink;
  auto            admitted = subscribe(periodic_trigger(1),
                                       measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status,
                                                            lower_layers_meas_type_e::slot_time_stamp}),
                                       sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;

  auto snapshot = make_snapshot(300);
  run_slot(10, *snapshot);
  // The slot time stamp travels with the last indication of the report: the report is whole once it arrives.
  const auto carries_stamp = [](const received_report& report) {
    e2sm_llc_ind_msg_s message;
    if (!unpack_llc(message, report.message)) {
      return false;
    }
    const auto& items = format2(message).lower_layers_meas_list;
    return std::any_of(items.begin(), items.end(), [](const auto& item) {
      return std::get_if<dl_rlc_buffer_status_s>(&item.lower_layers_meas_type) == nullptr;
    });
  };
  std::vector<received_report> reports;
  const auto                   deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::none_of(reports.begin(), reports.end(), carries_stamp) && std::chrono::steady_clock::now() < deadline) {
    sink.wait_for(1, std::chrono::milliseconds(100));
    for (auto& report : sink.take()) {
      reports.push_back(std::move(report));
    }
  }
  // Nothing follows the last indication.
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  for (auto& report : sink.take()) {
    reports.push_back(std::move(report));
  }
  std::vector<uint64_t> ues;
  unsigned              nof_stamps = 0;
  for (size_t n = 0; n != reports.size(); ++n) {
    EXPECT_LE(reports[n].message.size(), 2000U);
    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, reports[n].message));
    const auto& items = format2(message).lower_layers_meas_list;
    EXPECT_LE(items.size(), maxnoof_meass);
    for (const auto& item : items) {
      if (const auto* rlc = std::get_if<dl_rlc_buffer_status_s>(&item.lower_layers_meas_type)) {
        for (const auto& ue : rlc->dl_rlc_ue_ids_list) {
          ues.push_back(ue.ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id);
        }
      } else {
        ++nof_stamps;
        // The slot time stamp travels with the last indication of the report.
        EXPECT_EQ(n + 1, reports.size());
      }
    }
  }
  EXPECT_GE(reports.size(), 4U);
  EXPECT_EQ(nof_stamps, 1U);
  ASSERT_EQ(ues.size(), 300U);
  for (unsigned i = 0; i != 300; ++i) {
    EXPECT_EQ(ues[i], 1000U + i);
  }
}

// A CSI report that the MAC receives is copied with its bits, its report configuration and its channel,
// under the condition of the trigger that its UE satisfies.
TEST_F(llc_service_test, csi_reports_are_copied_as_received)
{
  // Two conditions: the CSI of UE 101, and the CSI of any UE.
  e2sm_llc_event_trigger_s trigger;
  auto&                    event = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>();
  event.msg_list.push_back({7, lower_layers_info_type_e::csi, std::nullopt, logical_or_e::true_value});
  event.msg_list[0].associated_ue_info.emplace().ue_info_list.resize(1);
  event.msg_list[0].associated_ue_info->ue_info_list[0].ue_type = du_ue_id(101);
  event.msg_list.push_back({9, lower_layers_info_type_e::csi, std::nullopt, std::nullopt});

  collecting_sink sink;
  EXPECT_FALSE(seams::armed(seams::seam_id::uci_csi_raw));
  auto admitted = subscribe(pack_llc(trigger), copy_action(), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  EXPECT_EQ(admitted.admitted->style(), report_style::information_copy);
  EXPECT_FALSE(admitted.admitted->period().has_value());
  ASSERT_TRUE(seams::armed(seams::seam_id::uci_csi_raw));
  // A copy needs no snapshot of the scheduler.
  EXPECT_TRUE(cell().periods.empty());

  // The scheduler is at frame 100, slot 12. The UCIs below were received in slot 8 of that frame.
  const slot_clock_reading clock = cell().start_slot(100 * 20 + 12);
  const slot_point         sl_rx(subcarrier_spacing::kHz30, 100, 8);

  const auto emit_csi = [&sl_rx](uint16_t ue_index, uint8_t channel, uint8_t cfg_id, uint8_t first, uint16_t bits) {
    seams::uci_csi_raw_record record{};
    record.du_ue_index    = ue_index;
    record.rnti           = static_cast<uint16_t>(0x4601 + ue_index);
    record.report_cfg_id  = cfg_id;
    record.channel        = channel;
    record.part1_nof_bits = bits;
    record.part1[0]       = first;
    if (channel == seams::uci_csi_raw_record::channel_pusch) {
      record.flags          = seams::uci_csi_raw_record::flag_part2_present;
      record.part2_nof_bits = 11;
      record.part2[0]       = 0xab;
      record.part2[1]       = 0xc0;
    }
    seams::emit(record, seams::make_seam_point(0, sl_rx, to_rnti(record.rnti)));
  };
  emit_csi(0, seams::uci_csi_raw_record::channel_pucch, 0, 0xb4, 7);
  emit_csi(1, seams::uci_csi_raw_record::channel_pusch, 3, 0xf8, 5);
  emit_csi(2, seams::uci_csi_raw_record::channel_pucch, 0, 0x80, 4);
  // UE 5 has no identifier: its report is not copied.
  emit_csi(5, seams::uci_csi_raw_record::channel_pucch, 0, 0x00, 4);

  ASSERT_TRUE(sink.wait_for(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const auto reports = sink.take();
  // The reports of a slot that reach the core together travel in one indication per condition. The drain worker may
  // hand them over in two turns, thus the copies are gathered per condition here.
  ASSERT_GE(reports.size(), 2U);
  ASSERT_LE(reports.size(), 3U);
  std::map<uint32_t, std::vector<csi_ue_id_item_s>> copies;
  for (const auto& got : reports) {
    EXPECT_EQ(got.style, report_style::information_copy);
    e2sm_llc_ind_hdr_s header;
    ASSERT_TRUE(unpack_llc(header, got.header));
    ASSERT_TRUE(header.ric_event_trigger_condition_id.has_value());
    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, got.message));
    const auto* format1 = std::get_if<e2sm_llc_ind_msg_format1_s>(&message.ric_ind_msg_formats);
    ASSERT_NE(format1, nullptr);
    // The slot in which the reports were received.
    EXPECT_EQ(format1->slot_time_stamp.slot_info.sfn, 100);
    EXPECT_EQ(format1->slot_time_stamp.slot_info.scs, slot_info_s::scs_e::scs_30);
    EXPECT_EQ(format1->slot_time_stamp.slot_info.slot_index, 8);
    // Four slots of 0.5 ms before the slot that the scheduler is deciding.
    const int64_t error = static_cast<int64_t>(clock.realtime_ns) - 2'000'000 -
                          static_cast<int64_t>(utc_ns_of(format1->slot_time_stamp));
    EXPECT_LT(std::abs(error), 200'000);
    EXPECT_EQ(got.slot.sfn, 100);
    EXPECT_EQ(got.slot.slot, 8);
    for (const auto& ue : std::get<csi_s>(format1->lower_layers_info_type).csi_ue_id_list) {
      copies[*header.ric_event_trigger_condition_id].push_back(ue);
    }
  }
  ASSERT_EQ(copies.size(), 2U);

  // Condition 7 holds the report of UE 101, received on PUSCH with a second part.
  const auto& first = copies[7];
  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
  EXPECT_EQ(first[0].ue_id.gnb_du_ue_id().cell_rnti->c_rnti, 0x4602U);
  EXPECT_EQ(first[0].ch_carrying_uci, csi_ue_id_item_s::ch_carrying_uci_e::pusch);
  ASSERT_EQ(first[0].csi_report_list.size(), 1U);
  EXPECT_EQ(first[0].csi_report_list[0].csi_report_cfg_id, 3);
  EXPECT_EQ(first[0].csi_report_list[0].csi_fields_csi_report_part1.nof_bits, 5U);
  EXPECT_EQ(first[0].csi_report_list[0].csi_fields_csi_report_part1.octets, (std::vector<uint8_t>{0xf8}));
  ASSERT_TRUE(first[0].csi_report_list[0].csi_fields_csi_report_part2.has_value());
  EXPECT_EQ(first[0].csi_report_list[0].csi_fields_csi_report_part2->nof_bits, 11U);
  EXPECT_EQ(first[0].csi_report_list[0].csi_fields_csi_report_part2->octets, (std::vector<uint8_t>{0xab, 0xc0}));

  // Condition 9 holds the reports of the two other UEs, received on PUCCH in one part.
  const auto& others = copies[9];
  ASSERT_EQ(others.size(), 2U);
  EXPECT_EQ(others[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 100U);
  EXPECT_EQ(others[0].ch_carrying_uci, csi_ue_id_item_s::ch_carrying_uci_e::pucch);
  EXPECT_EQ(others[0].csi_report_list[0].csi_report_cfg_id, 0);
  EXPECT_EQ(others[0].csi_report_list[0].csi_fields_csi_report_part1.nof_bits, 7U);
  EXPECT_EQ(others[0].csi_report_list[0].csi_fields_csi_report_part1.octets, (std::vector<uint8_t>{0xb4}));
  EXPECT_FALSE(others[0].csi_report_list[0].csi_fields_csi_report_part2.has_value());
  EXPECT_EQ(others[1].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 102U);
  EXPECT_EQ(service->stats().nof_ues_without_id, 1U);

  // The seam is armed only while a subscription wants copies.
  admitted.admitted.reset();
  EXPECT_FALSE(seams::armed(seams::seam_id::uci_csi_raw));
}

/// Sink that sends indications of at most a given size, as the E2 agent does.
class limited_sink final : public report_sink
{
public:
  explicit limited_sink(size_t limit_) : limit(limit_) {}
  void   on_report(const report& indication) noexcept override { inner.on_report(indication); }
  size_t maximum_report_bytes() const noexcept override { return limit; }

  collecting_sink inner;
  const size_t    limit;
};

/// Reports that the DU UE manager made a UE with a C-RNTI in cell 0.
void emit_du_ue(uint32_t ue_index, uint16_t crnti, uint8_t event = seams::ue_identity_record::event_add)
{
  seams::ue_identity_record record{};
  record.source = seams::ue_identity_record::source_du;
  record.event  = event;
  record.valid  = seams::ue_identity_record::valid_du_ue_index | seams::ue_identity_record::valid_crnti |
                 seams::ue_identity_record::valid_pcell_index;
  record.du_ue_index = ue_index;
  record.crnti       = crnti;
  record.pcell_index = 0;
  seams::emit(record);
}

/// Value of a resource element of an SRS copy.
cbf16_t srs_value(unsigned port, unsigned symbol, unsigned re)
{
  return cbf16_t(cf_t(0.25F * std::cos(0.1F * static_cast<float>(re + 7 * symbol)) / static_cast<float>(port + 1),
                      0.25F * std::sin(0.1F * static_cast<float>(re + 3 * port))));
}

/// Emits a copy of an SRS reception as the PHY does: the resource elements in a slot of the bulk area, the record in
/// the ring.
bool emit_srs(uint16_t   rnti,
              slot_point slot,
              unsigned   nof_ports,
              unsigned   nof_symbols,
              unsigned   start_prb,
              unsigned   nof_prbs)
{
  // The PHY copies behind the hook of the seam.
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  if (area == nullptr or not seams::armed(seams::seam_id::srs_raw)) {
    return false;
  }
  const unsigned nof_re = nof_prbs * 12;
  const size_t   bytes  = static_cast<size_t>(nof_ports) * nof_symbols * nof_re * sizeof(cbf16_t);
  auto           held   = area->acquire(bytes);
  if (not held.has_value()) {
    return false;
  }
  auto* out = reinterpret_cast<cbf16_t*>(held->bytes.data());
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      for (unsigned re = 0; re != nof_re; ++re) {
        *out++ = srs_value(port, symbol, re);
      }
    }
  }
  area->publish(*held);
  seams::srs_raw_record record{};
  record.bulk_slot       = held->slot;
  record.bulk_generation = held->generation;
  record.bulk_bytes      = static_cast<uint32_t>(bytes);
  record.start_prb       = static_cast<uint16_t>(start_prb);
  record.nof_prbs        = static_cast<uint16_t>(nof_prbs);
  record.grid_prbs       = 273;
  record.start_symbol    = 12;
  record.nof_symbols     = static_cast<uint8_t>(nof_symbols);
  record.nof_rx_ports    = static_cast<uint8_t>(nof_ports);
  record.nof_tx_ports    = 1;
  record.comb_size       = 2;
  for (unsigned port = 0; port != nof_ports; ++port) {
    record.rx_ports[port] = static_cast<uint8_t>(port);
  }
  if (not seams::try_emit(record, seams::make_seam_point(0, slot, to_rnti(rnti)))) {
    area->cancel(*held);
    return false;
  }
  return true;
}

// An SRS reception of a UE that a condition names is copied per receive antenna and SRS symbol, as U-plane
// sections, under the identifier of the condition; the copy of a UE that no condition names is not made.
TEST_F(llc_service_test, srs_receptions_are_copied_per_antenna_and_symbol)
{
  // UE 101 has DU UE index 1 and C-RNTI 0x4602; UE 100 has index 0 and C-RNTI 0x4601.
  emit_du_ue(0, 0x4601);
  emit_du_ue(1, 0x4602);
  e2sm_llc_event_trigger_s trigger;
  auto&                    event = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>();
  event.msg_list.push_back({7, lower_layers_info_type_e::srs, std::nullopt, std::nullopt});
  event.msg_list[0].associated_ue_info.emplace().ue_info_list.resize(1);
  event.msg_list[0].associated_ue_info->ue_info_list[0].ue_type = du_ue_id(101);

  collecting_sink sink;
  limited_sink    small(100);
  EXPECT_FALSE(seams::armed(seams::seam_id::srs_raw));
  auto admitted = subscribe(pack_llc(trigger), copy_action(lower_layers_info_type_e::srs), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  EXPECT_EQ(admitted.admitted->style(), report_style::information_copy);
  ASSERT_TRUE(seams::armed(seams::seam_id::srs_raw));
  EXPECT_FALSE(seams::armed(seams::seam_id::uci_csi_raw));
  // The same report through a sink that cannot send it.
  auto second = subscribe(pack_llc(trigger), copy_action(lower_layers_info_type_e::srs), small);
  ASSERT_NE(second.admitted, nullptr) << second.detail;
  EXPECT_EQ(service->stats().nof_streams, 1U);
  seams::seam_bulk_area* area = seams::seam_bulk_area::of(seams::seam_id::srs_raw);
  ASSERT_NE(area, nullptr);

  cell().start_slot(100 * 20 + 12);
  const slot_point sl_rx(subcarrier_spacing::kHz30, 100, 8);
  // The identity of the UEs reaches the core first: the drain worker may wait for up to 100 ms with UE records only.
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ASSERT_TRUE(emit_srs(0x4602, sl_rx, 4, 2, 10, 51));
  // UE 100 is named by no condition, and C-RNTI 0x4999 by no UE.
  ASSERT_TRUE(emit_srs(0x4601, sl_rx, 4, 2, 10, 51));
  ASSERT_TRUE(emit_srs(0x4999, sl_rx, 4, 2, 10, 51));

  ASSERT_TRUE(sink.wait_for(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const auto reports = sink.take();
  ASSERT_EQ(reports.size(), 1U);
  EXPECT_EQ(reports[0].style, report_style::information_copy);
  EXPECT_EQ(reports[0].slot.sfn, 100);
  EXPECT_EQ(reports[0].slot.slot, 8);
  e2sm_llc_ind_hdr_s header;
  ASSERT_TRUE(unpack_llc(header, reports[0].header));
  EXPECT_EQ(header.ric_event_trigger_condition_id, 7);
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  const auto& format1 = std::get<e2sm_llc_ind_msg_format1_s>(message.ric_ind_msg_formats);
  EXPECT_EQ(format1.slot_time_stamp.slot_info.sfn, 100);
  EXPECT_EQ(format1.slot_time_stamp.slot_info.slot_index, 8);
  const auto& srs = std::get<srs_s>(format1.lower_layers_info_type);
  ASSERT_EQ(srs.srs_receive_ant_list.size(), 4U);
  for (const auto& antenna : srs.srs_receive_ant_list) {
    ASSERT_EQ(antenna.srs_symbol_list.size(), 2U);
    for (const auto& symbol : antenna.srs_symbol_list) {
      // Block floating point of 9 bits, static: udCompHdr 0x91 in the element, and not in the section.
      EXPECT_EQ(symbol.srs_compression_hdr, 0x91);
      const std::vector<uint8_t> raw(symbol.raw_srs.begin(), symbol.raw_srs.end());
      ASSERT_EQ(raw.size(), 4U + 51U * 28U);
      // sectionId 0, rb 0, symInc 0, startPrbu 10, numPrbu 51.
      EXPECT_EQ(raw[0], 0x00);
      EXPECT_EQ(raw[1], 0x00);
      EXPECT_EQ(raw[2], 10);
      EXPECT_EQ(raw[3], 51);
    }
  }
  // Two sections of different content.
  EXPECT_NE(std::vector<uint8_t>(srs.srs_receive_ant_list[0].srs_symbol_list[0].raw_srs.begin(),
                                 srs.srs_receive_ant_list[0].srs_symbol_list[0].raw_srs.end()),
            std::vector<uint8_t>(srs.srs_receive_ant_list[1].srs_symbol_list[0].raw_srs.begin(),
                                 srs.srs_receive_ant_list[1].srs_symbol_list[0].raw_srs.end()));

  const service_stats stats = service->stats();
  EXPECT_EQ(stats.nof_srs_copies, 1U);
  EXPECT_EQ(stats.nof_srs_without_ue, 1U);
  EXPECT_EQ(stats.nof_oversized_reports, 1U);
  EXPECT_EQ(small.inner.size(), 0U);
  // Every slot of the bulk area went back to the PHY.
  EXPECT_EQ(area->nof_busy(), 0U);

  // The seam is armed only while a subscription wants copies.
  admitted.admitted.reset();
  EXPECT_TRUE(seams::armed(seams::seam_id::srs_raw));
  second.admitted.reset();
  EXPECT_FALSE(seams::armed(seams::seam_id::srs_raw));
  EXPECT_FALSE(emit_srs(0x4602, sl_rx, 1, 1, 0, 1));
  EXPECT_EQ(area->nof_busy(), 0U);
}

// An SRS copy of a UE whose C-RNTI changed, or that left, follows the DU UE manager.
TEST_F(llc_service_test, srs_copies_follow_the_c_rnti_of_the_ue)
{
  emit_du_ue(2, 0x4603);
  e2sm_llc_event_trigger_s trigger;
  auto&                    event = trigger.ric_event_trigger_formats.emplace<e2sm_llc_event_trigger_format1_s>();
  event.msg_list.push_back({3, lower_layers_info_type_e::srs, std::nullopt, std::nullopt});
  collecting_sink sink;
  auto            admitted = subscribe(pack_llc(trigger), copy_action(lower_layers_info_type_e::srs), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  cell().start_slot(10 * 20 + 2);
  const slot_point sl_rx(subcarrier_spacing::kHz30, 10, 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ASSERT_TRUE(emit_srs(0x4603, sl_rx, 1, 1, 0, 4));
  ASSERT_TRUE(sink.wait_for(1));
  // The UE takes C-RNTI 0x4700: the old one names nobody.
  emit_du_ue(2, 0x4700, seams::ue_identity_record::event_update);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ASSERT_TRUE(emit_srs(0x4603, sl_rx, 1, 1, 0, 4));
  ASSERT_TRUE(emit_srs(0x4700, sl_rx, 1, 4, 0, 4));
  ASSERT_TRUE(sink.wait_for(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(sink.size(), 2U);
  EXPECT_EQ(service->stats().nof_srs_without_ue, 1U);
  // The UE leaves.
  emit_du_ue(2, 0x4700, seams::ue_identity_record::event_remove);
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  ASSERT_TRUE(emit_srs(0x4700, sl_rx, 1, 1, 0, 4));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(sink.size(), 2U);
  EXPECT_EQ(service->stats().nof_srs_without_ue, 2U);
}

// A cell whose lower layers snapshots cannot be allocated refuses the subscription and keeps nothing of it.
TEST_F(llc_service_test, a_subscription_whose_sources_cannot_be_reserved_is_refused)
{
  cell().fail_allocation = true;
  collecting_sink sink;
  auto admitted = subscribe(periodic_trigger(10), measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status}),
                            sink);
  EXPECT_EQ(admitted.admitted, nullptr);
  EXPECT_EQ(admitted.cause, refusal::resources_unavailable);
  EXPECT_EQ(service->stats().nof_streams, 0U);
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::rlc_dl_buffer_state), 0U);

  cell().fail_allocation = false;
  admitted = subscribe(periodic_trigger(10), measurements_action({lower_layers_meas_type_e::dl_rlc_buffer_status}),
                       sink);
  EXPECT_NE(admitted.admitted, nullptr) << admitted.detail;
}

// The time stamp is UTC in the 64-bit format of NTP; a host clock that keeps TAI is corrected.
TEST(llc_time_stamp, ntp_format_and_utc)
{
  // The Unix epoch is 2208988800 s after the prime epoch of NTP.
  EXPECT_EQ(to_ntp_timestamp(0), (std::array<uint8_t, 8>{0x83, 0xaa, 0x7e, 0x80, 0, 0, 0, 0}));
  // Half a second is 2^31 units of the fraction.
  EXPECT_EQ(to_ntp_timestamp(1'500'000'000ULL), (std::array<uint8_t, 8>{0x83, 0xaa, 0x7e, 0x81, 0x80, 0, 0, 0}));
  // 2026-11-18 10:00:00.25 UTC.
  EXPECT_EQ(to_ntp_timestamp(1794996000'250'000'000ULL),
            (std::array<uint8_t, 8>{0xee, 0xa7, 0xf5, 0xa0, 0x40, 0, 0, 0}));
  // One nanosecond is 4 units of the fraction, rounded down.
  EXPECT_EQ(to_ntp_timestamp(1), (std::array<uint8_t, 8>{0x83, 0xaa, 0x7e, 0x80, 0, 0, 0, 4}));
  // The seconds wrap on 2036-02-07 06:28:16 UTC, when NTP era 1 begins.
  EXPECT_EQ(to_ntp_timestamp(2085978496'000'000'000ULL), (std::array<uint8_t, 8>{0, 0, 0, 0, 0, 0, 0, 0}));
  EXPECT_EQ(to_ntp_timestamp(2085978495'999'999'999ULL)[0], 0xff);
}

TEST_F(llc_service_test, a_host_clock_that_keeps_tai_is_corrected_to_utc)
{
  utc_offset = std::chrono::seconds(37);
  make_service();
  collecting_sink sink;
  auto admitted = subscribe(periodic_trigger(1), measurements_action({lower_layers_meas_type_e::slot_time_stamp}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  auto                     snapshot = make_snapshot(0);
  const slot_clock_reading clock    = run_slot(8, *snapshot);
  ASSERT_TRUE(sink.wait_for(1));
  const auto         reports = sink.take();
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  const auto&   stamp = format2(message).lower_layers_meas_list[0].slot_time_stamp;
  const int64_t error = static_cast<int64_t>(clock.realtime_ns) - 37'000'000'000LL -
                        static_cast<int64_t>(utc_ns_of(stamp));
  EXPECT_LT(std::abs(error), 200'000);
}

// The slot start time is the start of the slot on the air, as per O-RAN.WG3.TS.E2SM-LLC, Section 8.3.18. For a
// radio that sets the slot boundaries, the scheduler decides a slot the processing delay ahead of it, and late by the
// time it takes to start the decision: the stamp depends on the slot only, not on when it was decided.
TEST_F(llc_service_test, slot_start_time_is_the_start_of_the_slot_on_the_air_whatever_its_decision_time)
{
  processing_delay_slots = 4;
  make_service();
  collecting_sink sink;
  auto            admitted =
      subscribe(periodic_trigger(1), measurements_action({lower_layers_meas_type_e::slot_time_stamp}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  ASSERT_EQ(cell().current_period(), 2U);

  const auto now_ns = [](auto clock_now) {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(clock_now.time_since_epoch()).count());
  };
  // Slot 6000 is decided at its earliest; the others between 90 and 410 us later than that.
  const int64_t                mono0    = now_ns(std::chrono::steady_clock::now());
  const int64_t                real0    = now_ns(std::chrono::system_clock::now());
  const std::array<int64_t, 6> late     = {0, 410'000, 90'000, 250'000, 330'000, 170'000};
  auto                         snapshot = make_snapshot(0);
  for (unsigned i = 0; i != late.size(); ++i) {
    const uint64_t index = 6000 + 2 * i;
    const int64_t  shift = static_cast<int64_t>(index - 6000) * 500'000 + late[i];
    cell().start_slot_at(index, index, mono0 + shift, real0 + shift);
    cell().publish(*snapshot);
    ASSERT_TRUE(sink.wait_for(i + 1));
  }
  const auto reports = sink.take();
  ASSERT_EQ(reports.size(), late.size());
  for (unsigned i = 0; i != late.size(); ++i) {
    e2sm_llc_ind_msg_s message;
    ASSERT_TRUE(unpack_llc(message, reports[i].message));
    const auto&    stamp = format2(message).lower_layers_meas_list[0].slot_time_stamp;
    const uint64_t index = 6000 + 2 * i;
    EXPECT_EQ(stamp.slot_info.sfn, (index / 20) % 1024);
    EXPECT_EQ(stamp.slot_info.slot_index, index % 20);
    EXPECT_EQ(stamp.slot_start_time, to_ntp_timestamp(reports[i].utc_ns));
    // The slot is on the air four slots after the slot of its decision, placed by the earliest decision.
    const int64_t expected = real0 + static_cast<int64_t>(index + 4 - 6000) * 500'000;
    const int64_t error    = static_cast<int64_t>(reports[i].utc_ns) - expected;
    EXPECT_LT(std::abs(error), 50'000) << "slot " << index << " decided " << late[i] << " ns late";
    if (i != 0) {
      // Two slots apart, whatever the decision times. The distance between the monotonic clock and UTC is read once
      // per turn of the worker, to the resolution of the clocks.
      EXPECT_NEAR(static_cast<double>(reports[i].utc_ns - reports[i - 1].utc_ns), 1'000'000.0, 2'000.0);
    }
  }
}

// When the slot boundaries follow the wall clock of the host from the GPS epoch, as the Open Fronthaul counts
// them, the start of a slot follows from its number alone.
TEST_F(llc_service_test, slot_start_time_of_a_cell_on_the_gps_grid_follows_from_the_slot_number)
{
  gps_epoch_offset = std::chrono::microseconds(250);
  make_service();
  collecting_sink sink;
  auto            admitted =
      subscribe(periodic_trigger(1), measurements_action({lower_layers_meas_type_e::slot_time_stamp}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;

  const int64_t real = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
  const int64_t mono = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
  // The slot of the grid that is on the air now, and the even slot that is decided some slots ahead of it.
  const int64_t origin  = static_cast<int64_t>(unix_to_gps_epoch_seconds) * 1'000'000'000LL + 250'000;
  const int64_t on_air  = (real - origin) / 500'000;
  const int64_t decided = (on_air + 5) & ~int64_t{1};
  const int64_t cycle   = 1024LL * 1024LL * 20LL;
  // Decided 300 us into the slot on the air, which the stamp does not depend on.
  cell().start_slot_at(static_cast<uint64_t>(decided % cycle),
                       77,
                       static_cast<uint64_t>(mono + 300'000),
                       static_cast<uint64_t>(real + 300'000),
                       slot_timing_source::host_clock_gps_epoch);
  cell().publish(*make_snapshot(0));
  ASSERT_TRUE(sink.wait_for(1));
  const auto reports = sink.take();
  EXPECT_EQ(reports[0].utc_ns, static_cast<uint64_t>(origin + decided * 500'000));
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  const auto& stamp = format2(message).lower_layers_meas_list[0].slot_time_stamp;
  EXPECT_EQ(stamp.slot_info.sfn, (decided / 20) % 1024);
  EXPECT_EQ(stamp.slot_info.slot_index, decided % 20);
  EXPECT_EQ(stamp.slot_start_time, to_ntp_timestamp(reports[0].utc_ns));
}

// The occurrence of a slot of the GPS grid is the one closest to the time given, in the cycle of hyper frames.
TEST(llc_slot_start, gps_grid_places_a_slot_in_the_closest_cycle_of_hyper_frames)
{
  const int64_t origin = static_cast<int64_t>(unix_to_gps_epoch_seconds) * 1'000'000'000LL;
  // Slot 3 of numerology 1, in the cycle that starts at the GPS epoch and in the fourth one after it.
  EXPECT_EQ(gps_grid_slot_start_ns(3, 1, origin, std::chrono::nanoseconds(0)), origin + 1'500'000);
  const int64_t fourth = origin + 4 * hyper_frame_cycle_ns;
  EXPECT_EQ(gps_grid_slot_start_ns(3, 1, fourth + 10'000'000, std::chrono::nanoseconds(0)), fourth + 1'500'000);
  // The last slot of a cycle, seen from just after the start of the next one.
  const uint64_t last = 1024ULL * 1024ULL * 20ULL - 1;
  EXPECT_EQ(gps_grid_slot_start_ns(last, 1, fourth + 1'000'000, std::chrono::nanoseconds(0)), fourth - 500'000);
  // GPS beta of 2 frames and GPS alpha of 1228.8 units, 1 us.
  EXPECT_EQ(gps_grid_slot_start_ns(0, 0, fourth, std::chrono::milliseconds(20) + std::chrono::microseconds(1)),
            fourth + 20'001'000);
}

// The estimate of the slot boundaries of a radio is the earliest decision, and follows a radio that drifts.
TEST(llc_slot_start, the_boundaries_of_a_radio_follow_the_earliest_decisions)
{
  slot_boundary_estimator estimator;
  EXPECT_FALSE(estimator.start_ns(0, 0).has_value());
  slot_clock_reading clock;
  clock.slot.numerology = 0;
  const auto decide     = [&](uint64_t count, int64_t monotonic_ns) {
    clock.slot_count   = count;
    clock.monotonic_ns = static_cast<uint64_t>(monotonic_ns);
    estimator.observe(clock);
  };
  const int64_t t0 = 1'000'000'000'000;
  decide(100, t0 + 100 * 1'000'000LL + 300'000);
  decide(101, t0 + 101 * 1'000'000LL + 20'000);
  decide(102, t0 + 102 * 1'000'000LL + 500'000);
  // Slot 102, decided 2 slots ahead of the air.
  EXPECT_EQ(estimator.start_ns(102, 2), t0 + 104 * 1'000'000LL + 20'000);
  // The radio runs 50 us slow over the next two seconds: the estimate takes its decisions once the window of the
  // earliest one has passed.
  decide(1101, t0 + 1101 * 1'000'000LL + 60'000);
  decide(2101, t0 + 2101 * 1'000'000LL + 70'000);
  decide(3101, t0 + 3101 * 1'000'000LL + 70'000);
  EXPECT_EQ(estimator.start_ns(3101, 0), t0 + 3101 * 1'000'000LL + 70'000);
  // A cell that starts again starts the estimate again.
  decide(5, t0 + 9'000'000'000LL);
  EXPECT_EQ(estimator.start_ns(5, 0), t0 + 9'000'000'000LL);
}

} // namespace

// A DU that runs with its CU-UP reports, per UE and DRB, the bytes of the PDCP TX window and what is left of
// the packet delay budget of the DRB for its oldest SDU, as per O-RAN.WG3.TS.E2SM-LLC, Section 8.3.22, from the PDCP
// seams of the CU-UP joined to the UEs of the DU.
TEST_F(llc_service_test, pdcp_buffer_status_comes_from_the_pdcp_seams_of_a_co_located_cu_up)
{
  service.reset();
  make_service(true, true, true);
  // The DRBs are joined from their setup, before any subscription.
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::bearer_identity), 1U);
  seams::bearer_identity_record bearer{};
  bearer.event = seams::bearer_identity_record::event_setup;
  for (uint8_t drb = 1; drb != 3; ++drb) {
    bearer.source      = seams::bearer_identity_record::source_cu_up;
    bearer.ue_index    = 70;
    bearer.drb_id      = drb;
    bearer.lcid        = seams::bearer_identity_record::no_lcid;
    bearer.f1u_ul_teid = 200 + drb;
    seams::emit(bearer);
    bearer.source   = seams::bearer_identity_record::source_du;
    bearer.ue_index = 1;
    bearer.lcid     = drb + 3;
    seams::emit(bearer);
  }

  collecting_sink sink;
  auto            admitted =
      subscribe(periodic_trigger(1), measurements_action({lower_layers_meas_type_e::dl_pdcp_buffer_status}), sink);
  ASSERT_NE(admitted.admitted, nullptr) << admitted.detail;
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::pdcp_dl), 1U);

  const uint64_t now_ns = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
  // DRB 1 holds 4500 bytes whose oldest SDU arrived 30 ms ago; its discard timer of 10 ms, which has expired, is not
  // the budget. DRB 2 is empty. A third DRB belongs to no UE of the DU.
  seams::pdcp_dl_record record{};
  record.ue_index         = 70;
  record.rb_id            = 1;
  record.rb_type          = seams::l2_rb_drb;
  record.discard_timer_ms = 10;
  record.buffer_bytes     = 4500;
  record.buffer_sdus      = 3;
  record.flags            = seams::pdcp_dl_record::flag_hol_valid;
  record.hol_toa_ns       = now_ns - 30'000'000ULL;
  seams::emit(record);
  seams::pdcp_dl_record empty{};
  empty.ue_index         = 70;
  empty.rb_id            = 2;
  empty.rb_type          = seams::l2_rb_drb;
  empty.discard_timer_ms = seams::pdcp_dl_record::no_discard_timer;
  seams::emit(empty);
  empty.ue_index = 71;
  seams::emit(empty);
  wait_for_drain();

  const slot_clock_reading clock = run_slot(2000, *make_snapshot(2));
  ASSERT_TRUE(sink.wait_for(1));
  const auto         reports = sink.take();
  e2sm_llc_ind_msg_s message;
  ASSERT_TRUE(unpack_llc(message, reports[0].message));
  const auto& pdcp =
      std::get<dl_pdcp_buffer_status_s>(format2(message).lower_layers_meas_list[0].lower_layers_meas_type);
  // Only UE 1 of the snapshot has DRBs in the CU-UP.
  ASSERT_EQ(pdcp.dl_pdcp_ue_ids_list.size(), 1U);
  EXPECT_EQ(pdcp.dl_pdcp_ue_ids_list[0].ue_id.gnb_du_ue_id().gnb_cu_ue_f1ap_id, 101U);
  const auto& drbs = pdcp.dl_pdcp_ue_ids_list[0].dl_pdcp_ue_bearers_list;
  ASSERT_EQ(drbs.size(), 2U);
  EXPECT_EQ(drbs[0].drb_id, 1U);
  EXPECT_EQ(drbs[0].dl_pdcp_buffer_occupancy, 4500);
  const uint64_t age = (clock.monotonic_ns - record.hol_toa_ns) / 500'000U;
  EXPECT_GE(age, 60U);
  // The budget of 300 ms of the 5QI of the logical channel of DRB 1 (LCID 4), less the age of the SDU.
  EXPECT_EQ(drbs[0].dl_pdcp_hol_time_to_live, age < 600 ? 600 - age : 0);
  EXPECT_EQ(drbs[1].drb_id, 2U);
  EXPECT_EQ(drbs[1].dl_pdcp_buffer_occupancy, 0);
  // The logical channel of DRB 2 (LCID 5) has no packet delay budget in the scheduler, as for a 5QI that is not
  // standardised: the largest time to live of clause 8.3.22.
  EXPECT_EQ(drbs[1].dl_pdcp_hol_time_to_live, 1023U);
  EXPECT_GE(service->stats().nof_unattributed_pdcp, 1U);

  admitted.admitted.reset();
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::pdcp_dl), 0U);
  service.reset();
  EXPECT_EQ(seams::seam_registry::instance().nof_subscribers(seams::seam_id::bearer_identity), 0U);
}
