// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/e3_test_peer.h"
#include "fixtures/sanitized_build.h"
#include "fixtures/sctp_support.h"
#include "fixtures/synthetic_slot_cell.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/ran_events.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/instrumentation/seams/seam_msg_copy.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <cstdio>
#include <cstring>
#include <gtest/gtest.h>
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

e3ap_capabilities all_capabilities()
{
  return {e3ap_capability::fragmentation, e3ap_capability::subscription_modification, e3ap_capability::radio_time};
}

uint16_t id_of(ran_events_stream stream)
{
  return static_cast<uint16_t>(stream);
}

/// E3 agent with RAN function 17 over the seams of the process and a synthetic cell.
struct events_bench {
  explicit events_bench(bool message_copy = false) :
    plane(create_slot_control_plane()),
    worker(std::make_shared<seams::seam_drain_worker>()),
    cell(*plane, to_du_cell_index(0), slot_point{1, 100, 0})
  {
    e3ap_sctp_server_config config;
    config.transport.port          = 0;
    config.transport.idle_timeout  = std::chrono::seconds(5);
    config.transport.timer_period  = std::chrono::milliseconds(1);
    config.slot_control            = plane;
    config.seams                   = worker;
    config.cell_ids                = {0};
    config.ran_events_message_copy = message_copy;
    created                        = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    worker->start(std::chrono::milliseconds(1));
  }
  ~events_bench()
  {
    created.server.reset();
    worker->stop();
  }

  e3ap_subscription_request request(uint16_t dapp_id, std::vector<ran_events_stream> streams) const
  {
    e3ap_subscription_request result;
    result.dapp_identifier         = dapp_id;
    result.ran_function_identifier = e3ap_ran_function_ran_events;
    for (const auto stream : streams) {
      result.telemetry_identifiers.push_back(id_of(stream));
    }
    return result;
  }

  static std::vector<uint8_t> data(const ran_events_subscription_data& value)
  {
    auto encoded = ran_events_codec::encode(value);
    EXPECT_TRUE(encoded) << encoded.detail;
    return encoded ? *encoded.value : std::vector<uint8_t>{};
  }

  std::shared_ptr<slot_control_plane>       plane;
  std::shared_ptr<seams::seam_drain_worker> worker;
  synthetic_slot_cell                       cell;
  e3ap_sctp_server_create_result            created{nullptr, {}};
};

/// Reads indications until \c nof_records records of the stream arrived, or the peer times out. The indications of
/// the other streams stay with the peer for the next reader: the seam drain worker may deliver the records of two
/// streams in any interleaving, as the slots run before or after one of its passes.
std::vector<ran_events_record> collect(e3_test_peer& peer, ran_events_stream stream, size_t nof_records)
{
  std::vector<ran_events_record>  records;
  std::vector<e3_test_indication> others;
  while (records.size() < nof_records) {
    auto indication = peer.next_indication();
    if (!indication) {
      break;
    }
    EXPECT_EQ(indication->head.ran_function_identifier, e3ap_ran_function_ran_events);
    if (indication->head.telemetry_identifier != std::optional<uint16_t>(id_of(stream))) {
      others.push_back(std::move(*indication));
      continue;
    }
    auto decoded = ran_events_codec::decode_indication(indication->payload);
    EXPECT_TRUE(decoded) << decoded.detail;
    if (!decoded) {
      break;
    }
    for (auto& record : *decoded.value) {
      EXPECT_EQ(ran_events_stream_of(record.body), stream);
      records.push_back(std::move(record));
    }
  }
  peer.put_back(std::move(others));
  return records;
}

template <typename Predicate>
bool wait_until(Predicate&& ready)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    if (ready()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return ready();
}

seams::seam_point point_of(uint16_t rnti, uint16_t slot)
{
  seams::seam_point where;
  where.cell       = 0;
  where.rnti       = rnti;
  where.sfn        = 100;
  where.slot       = slot;
  where.numerology = 1;
  return where;
}

/// Returns the definition of RAN function 17 in a setup response.
const e3ap_ran_function_definition* events_function_of(const std::optional<e3ap_setup_response>& setup)
{
  if (!setup) {
    return nullptr;
  }
  for (const auto& function : setup->ran_functions) {
    if (function.ran_function_identifier == e3ap_ran_function_ran_events) {
      return &function;
    }
  }
  return nullptr;
}

} // namespace

TEST(dapp_e3_ran_events, the_function_advertises_the_streams_that_its_sources_can_feed)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  const e3ap_ran_function_definition* events = nullptr;
  for (const auto& function : setup->ran_functions) {
    if (function.ran_function_identifier == e3ap_ran_function_ran_events) {
      events = &function;
    }
  }
  ASSERT_NE(events, nullptr);
  EXPECT_EQ(events->ran_function_name, "E3SM-OCUDU-RAN-EVENTS");
  EXPECT_EQ(events->ran_function_version, "1.0.0");
  EXPECT_TRUE(events->control_identifiers.empty());
  EXPECT_EQ(events->telemetry_identifiers.size(), 28U);
  auto data = ran_events_codec::decode_function(events->ran_function_data);
  ASSERT_TRUE(data) << data.detail;
  ASSERT_EQ(data.value->streams.size(), 28U);
  EXPECT_EQ(data.value->streams[0].name, "ue.identity");
  EXPECT_EQ(data.value->streams[10].name, "slice.allocation");
  EXPECT_FALSE(data.value->streams[10].slot_aligned);
  EXPECT_EQ(data.value->streams[12].name, "slot.snapshot");
  EXPECT_TRUE(data.value->streams[12].slot_aligned);
  EXPECT_EQ(data.value->streams[13].name, "sched.input");
  EXPECT_EQ(data.value->streams[14].name, "sched.harq");
  EXPECT_EQ(data.value->streams[15].name, "ue.lifecycle");
  EXPECT_EQ(data.value->streams[16].name, "rrc.procedure");
  EXPECT_EQ(data.value->streams[17].name, "ngap.procedure");
  EXPECT_FALSE(data.value->streams[17].has_rnti);
  EXPECT_EQ(data.value->streams[18].name, "e1ap.bearer");
  EXPECT_EQ(data.value->streams[19].name, "pdcp.dl");
  EXPECT_EQ(data.value->streams[20].name, "pdcp.ul");
  EXPECT_EQ(data.value->streams[21].name, "rlc.dl");
  EXPECT_EQ(data.value->streams[22].name, "rlc.ul");
  EXPECT_EQ(data.value->streams[23].name, "pdcp.event");
  EXPECT_EQ(data.value->streams[24].name, "rlc.event");
  EXPECT_EQ(data.value->streams[25].name, "bearer.identity");
  EXPECT_EQ(data.value->streams[26].name, "slot.clock");
  EXPECT_EQ(data.value->streams[26].telemetry_id, 28U);
  EXPECT_EQ(data.value->streams[26].trigger, 1U);
  EXPECT_EQ(data.value->streams[26].record_version, 2U);
  EXPECT_FALSE(data.value->streams[26].slot_aligned);
  EXPECT_FALSE(data.value->streams[26].has_rnti);
  EXPECT_EQ(data.value->streams[27].name, "slot.control_applied");
  EXPECT_EQ(data.value->streams[27].telemetry_id, 29U);
  for (unsigned i = 19; i != 26; ++i) {
    EXPECT_FALSE(data.value->streams[i].has_rnti);
    EXPECT_FALSE(data.value->streams[i].slot_aligned);
  }
  EXPECT_FALSE(data.value->streams[13].slot_aligned);
  EXPECT_EQ(data.value->cells, (std::vector<uint16_t>{0}));

  // Without the seam drain worker the function offers the slot snapshot only; without a plane, the seams only.
  for (const bool with_plane : {true, false}) {
    e3ap_sctp_server_config config;
    config.transport.port = 0;
    if (with_plane) {
      config.slot_control = b.plane;
    } else {
      config.seams = b.worker;
    }
    auto other = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    ASSERT_TRUE(other) << other.detail;
    e3_test_peer second(other.server->port(), all_capabilities());
    auto         answer = second.setup();
    ASSERT_TRUE(answer);
    ASSERT_EQ(answer->ran_functions.size(), 2U);
    EXPECT_EQ(answer->ran_functions[1].telemetry_identifiers,
              with_plane ? std::vector<uint16_t>{13}
                         : (std::vector<uint16_t>{1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 14, 15,
                                                  16, 17, 18, 19, 21, 22, 23, 24, 25, 26, 27, 28, 29}));
  }

  // An agent with neither, or with the function switched off, does not serve function 17.
  e3ap_sctp_server_config off;
  off.transport.port = 0;
  off.slot_control   = b.plane;
  off.seams          = b.worker;
  off.ran_events     = false;
  auto without       = e3ap_sctp_server::create(nullptr, make_test_store(), off);
  ASSERT_TRUE(without) << without.detail;
  e3_test_peer third(without.server->port(), all_capabilities());
  auto         answer = third.setup();
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->ran_functions.size(), 1U);
}

TEST(dapp_e3_ran_events, a_seam_is_armed_only_while_a_subscription_names_it)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  auto& registry = seams::seam_registry::instance();
  ASSERT_FALSE(seams::armed(seams::seam_id::slice_allocation));
  ASSERT_FALSE(seams::armed(seams::seam_id::fapi_crc));

  e3_test_peer first(b.created.server->port(), all_capabilities());
  e3_test_peer second(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(first.setup());
  ASSERT_TRUE(second.setup());
  auto one =
      first.request_as<e3ap_subscription_response>(b.request(first.dapp_id, {ran_events_stream::slice_allocation}));
  ASSERT_TRUE(one);
  ASSERT_EQ(one->response_code, e3ap_response_code::positive) << one->detail;
  EXPECT_TRUE(seams::armed(seams::seam_id::slice_allocation));
  EXPECT_FALSE(seams::armed(seams::seam_id::fapi_crc)) << "only the named seam is armed";
  EXPECT_FALSE(seams::armed(seams::seam_id::fapi_dl_tti));

  auto two = second.request_as<e3ap_subscription_response>(
      b.request(second.dapp_id, {ran_events_stream::slice_allocation, ran_events_stream::fapi_crc}));
  ASSERT_TRUE(two);
  ASSERT_EQ(two->response_code, e3ap_response_code::positive) << two->detail;
  EXPECT_TRUE(seams::armed(seams::seam_id::fapi_crc));

  // The first subscription leaves: the seam that the second still names stays armed.
  ASSERT_TRUE(
      first.request_as<e3ap_subscription_response>(e3ap_subscription_delete{first.dapp_id, *one->subscription_id}));
  EXPECT_TRUE(seams::armed(seams::seam_id::slice_allocation));
  // The second dApp vanishes without a word: the agent disarms what it held.
  ASSERT_NE(second.post(e3ap_release_message{second.dapp_id}), 0U);
  EXPECT_TRUE(wait_until(
      []() { return !seams::armed(seams::seam_id::slice_allocation) && !seams::armed(seams::seam_id::fapi_crc); }));
  EXPECT_EQ(registry.nof_subscribers(seams::seam_id::slice_allocation), 0U);
}

TEST(dapp_e3_ran_events, slice_allocation_records_arrive_typed_with_their_slot_and_time)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  auto response =
      peer.request_as<e3ap_subscription_response>(b.request(peer.dapp_id, {ran_events_stream::slice_allocation}));
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(0)));

  std::vector<slot_point_extended> slots;
  for (unsigned i = 0; i != 5; ++i) {
    slots.push_back(b.cell.run_slot());
  }
  const auto records = collect(peer, ran_events_stream::slice_allocation, 10);
  ASSERT_EQ(records.size(), 10U);
  for (unsigned i = 0; i != records.size(); ++i) {
    const auto& slice = std::get<seams::slice_allocation_record>(records[i].body);
    const auto& slot  = slots[i / 2];
    EXPECT_EQ(slice.sd, i % 2 + 1);
    EXPECT_EQ(slice.sst, 1U);
    EXPECT_EQ(slice.plmn_bcd, plmn_identity::test_value().to_bcd());
    EXPECT_EQ(slice.min_rbs, i % 2 == 0 ? 10U : 0U);
    EXPECT_EQ(slice.max_rbs, i % 2 == 0 ? 20U : 51U);
    EXPECT_EQ(slice.cell_nof_rbs, 51U);
    EXPECT_EQ(records[i].header.cell, std::optional<uint16_t>(0));
    ASSERT_TRUE(records[i].header.radio_time);
    EXPECT_EQ(records[i].header.radio_time->frame, slot.sfn());
    EXPECT_EQ(records[i].header.radio_time->slot, slot.slot_index());
    EXPECT_EQ(records[i].header.radio_time->slots_per_frame, 20U);
    EXPECT_EQ(records[i].header.radio_time->hyper_frame, std::optional<uint16_t>(0));
    EXPECT_TRUE(records[i].header.radio_time->utc_ns);
    EXPECT_NE(records[i].header.monotonic_ns, 0U);
    EXPECT_EQ(records[i].header.dropped, 0U);
    if (i != 0) {
      EXPECT_EQ(records[i].header.sequence, records[i - 1].header.sequence + 1) << "no record is missing";
    }
  }
}

// Streams 28 and 29: the slot clock of every slot, and the outcome of a slot-targeted control with the
// slot of its application, as the dApp that sent the control sees them.
TEST(dapp_e3_ran_events, the_slot_clock_and_the_applied_controls_arrive_with_their_slots)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  auto response = peer.request_as<e3ap_subscription_response>(
      b.request(peer.dapp_id, {ran_events_stream::slot_clock, ran_events_stream::slot_control_applied}));
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  slot_cell_control&               control = *b.plane->cell(to_du_cell_index(0));
  const slot_mailbox_client_id     client  = control.open_mailbox_client();
  std::vector<slot_point_extended> slots;
  slots.push_back(b.cell.run_slot());
  slot_actuation actuation;
  actuation.request_id                  = 0xabc;
  actuation.target                      = slot_target::after(2);
  actuation.kind                        = slot_actuation_kind::slice_allocation;
  actuation.slice_allocation.nof_slices = 1;
  actuation.slice_allocation.slices[0]  = {plmn_identity::test_value().to_bcd(), 1, 1, 0, 0, 12, 30};
  ASSERT_EQ(control.submit(client, actuation).status, slot_submit_status::queued);
  for (unsigned i = 0; i != 3; ++i) {
    slots.push_back(b.cell.run_slot());
  }

  const auto clocks = collect(peer, ran_events_stream::slot_clock, 4);
  ASSERT_EQ(clocks.size(), 4U);
  for (unsigned i = 0; i != clocks.size(); ++i) {
    const auto& clock = std::get<seams::slot_clock_record>(clocks[i].body);
    EXPECT_EQ(clock.slot_count, i);
    EXPECT_EQ(clock.hyper_sfn, slots[i].hyper_sfn());
    EXPECT_NE(clock.realtime_ns, 0U);
    ASSERT_TRUE(clocks[i].header.radio_time);
    EXPECT_EQ(clocks[i].header.cell, std::optional<uint16_t>(0));
    EXPECT_EQ(clocks[i].header.radio_time->frame, slots[i].sfn());
    EXPECT_EQ(clocks[i].header.radio_time->slot, slots[i].slot_index());
    if (i != 0) {
      // One slot of 500 us later on the wall clock, within the time the test took to run it.
      EXPECT_GT(clock.realtime_ns, std::get<seams::slot_clock_record>(clocks[i - 1].body).realtime_ns);
    }
  }

  const auto outcomes = collect(peer, ran_events_stream::slot_control_applied, 1);
  ASSERT_EQ(outcomes.size(), 1U);
  const auto& outcome = std::get<seams::slot_control_applied_record>(outcomes[0].body);
  EXPECT_EQ(outcome.request_id, 0xabcU);
  EXPECT_EQ(outcome.result, static_cast<uint8_t>(slot_actuation_result::applied));
  EXPECT_EQ(outcome.kind, static_cast<uint8_t>(slot_actuation_kind::slice_allocation));
  EXPECT_EQ(outcome.slot_count, 2U);
  EXPECT_EQ(outcome.target_slot_count, 2U);
  EXPECT_EQ(outcome.client, client);
  ASSERT_TRUE(outcomes[0].header.radio_time);
  EXPECT_EQ(outcomes[0].header.radio_time->slot, slots[2].slot_index());
}

TEST(dapp_e3_ran_events, the_rnti_filter_and_the_sampling_select_the_records_of_a_subscription)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer filtered(b.created.server->port(), all_capabilities());
  e3_test_peer sampled(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(filtered.setup());
  ASSERT_TRUE(sampled.setup());

  ran_events_subscription_data only_one_ue;
  only_one_ue.rnti_filter   = {0x4602};
  auto request              = b.request(filtered.dapp_id, {ran_events_stream::fapi_crc, ran_events_stream::fapi_rach});
  request.subscription_data = events_bench::data(only_one_ue);
  auto first                = filtered.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(first);
  ASSERT_EQ(first->response_code, e3ap_response_code::positive) << first->detail;

  ran_events_subscription_data every_third;
  every_third.sample_every_n = 3;
  request                    = b.request(sampled.dapp_id, {ran_events_stream::fapi_crc});
  request.subscription_data  = events_bench::data(every_third);
  auto second                = sampled.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(second);
  ASSERT_EQ(second->response_code, e3ap_response_code::positive) << second->detail;

  // Two UEs alternate; a preamble has no RNTI and passes the filter.
  for (unsigned i = 0; i != 12; ++i) {
    seams::fapi_crc_record crc{};
    crc.rnti    = static_cast<uint16_t>(0x4601 + i % 2);
    crc.handle  = i;
    crc.crc_ok  = 1;
    crc.rapid   = 0xff;
    crc.valid   = seams::fapi_valid_sinr;
    crc.sinr_db = static_cast<float>(i);
    seams::emit(crc, point_of(crc.rnti, static_cast<uint16_t>(i)));
  }
  seams::fapi_rach_record preamble{};
  preamble.preamble_index = 42;
  seams::seam_point where = point_of(seams::seam_point::none, 3);
  seams::emit(preamble, where);

  const auto of_ue = collect(filtered, ran_events_stream::fapi_crc, 6);
  ASSERT_EQ(of_ue.size(), 6U);
  for (unsigned i = 0; i != of_ue.size(); ++i) {
    const auto& crc = std::get<seams::fapi_crc_record>(of_ue[i].body);
    EXPECT_EQ(crc.rnti, 0x4602U);
    EXPECT_EQ(crc.handle, 2 * i + 1);
    EXPECT_EQ(crc.sinr_db, static_cast<float>(2 * i + 1));
    EXPECT_EQ(of_ue[i].header.radio_time->slot, 2 * i + 1);
  }
  const auto preambles = collect(filtered, ran_events_stream::fapi_rach, 1);
  ASSERT_EQ(preambles.size(), 1U);
  EXPECT_EQ(std::get<seams::fapi_rach_record>(preambles[0].body).preamble_index, 42U);

  const auto thinned = collect(sampled, ran_events_stream::fapi_crc, 4);
  ASSERT_EQ(thinned.size(), 4U);
  for (unsigned i = 0; i != thinned.size(); ++i) {
    EXPECT_EQ(std::get<seams::fapi_crc_record>(thinned[i].body).handle, 3 * i);
  }
}

TEST(dapp_e3_ran_events, the_rate_cap_and_the_drop_policy_bound_a_subscription_and_count_what_they_drop)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer capped(b.created.server->port(), all_capabilities());
  e3_test_peer latest(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(capped.setup());
  ASSERT_TRUE(latest.setup());

  // At most 20 records per second: a burst of 200 records in a few milliseconds leaves about 20.
  ran_events_subscription_data cap;
  cap.maximum_records_per_second = 20;
  auto request                   = b.request(capped.dapp_id, {ran_events_stream::fapi_rx_data});
  request.subscription_data      = events_bench::data(cap);
  auto first                     = capped.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(first);
  ASSERT_EQ(first->response_code, e3ap_response_code::positive) << first->detail;

  // Only the latest record between two indications, one indication per 200 ms.
  ran_events_subscription_data coalesce;
  coalesce.drop_policy      = telemetry_drop_policy::coalesce_latest;
  request                   = b.request(latest.dapp_id, {ran_events_stream::fapi_rx_data});
  request.subscription_data = events_bench::data(coalesce);
  request.periodicity       = std::chrono::milliseconds(200);
  auto second               = latest.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(second);
  ASSERT_EQ(second->response_code, e3ap_response_code::positive) << second->detail;
  EXPECT_EQ(second->periodicity, std::optional<std::chrono::microseconds>(std::chrono::milliseconds(200)));

  // The cap needs a second of records to fill its bucket: wait, then burst.
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  for (unsigned i = 0; i != 200; ++i) {
    seams::fapi_rx_data_record data{};
    data.rnti     = 0x4601;
    data.handle   = i;
    data.tb_bytes = 100 + i;
    seams::emit(data, point_of(0x4601, 0));
  }
  capped.set_timeout(std::chrono::milliseconds(300));
  const auto kept = collect(capped, ran_events_stream::fapi_rx_data, 200);
  EXPECT_GE(kept.size(), 15U);
  EXPECT_LE(kept.size(), 25U);
  ASSERT_FALSE(kept.empty());
  EXPECT_EQ(std::get<seams::fapi_rx_data_record>(kept.front().body).handle, 0U);
  // The records after the first refusal say how many the cap removed before them.
  uint64_t highest = 0;
  for (const auto& record : kept) {
    EXPECT_GE(record.header.dropped, highest);
    highest = record.header.dropped;
  }

  latest.set_timeout(std::chrono::milliseconds(600));
  const auto coalesced = collect(latest, ran_events_stream::fapi_rx_data, 3);
  ASSERT_GE(coalesced.size(), 1U);
  EXPECT_LE(coalesced.size(), 2U);
  EXPECT_EQ(std::get<seams::fapi_rx_data_record>(coalesced.back().body).handle, 199U);
}

TEST(dapp_e3_ran_events, the_slot_snapshot_arrives_every_n_slots_at_its_phase)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  b.cell.run_slot();

  auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{5, 2, uint16_t{0}};
  auto response          = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // Five slots of 500 us.
  EXPECT_EQ(response->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(2500)));

  // The test waits for the indication of each aligned slot before it runs the next slot, as a scheduler that
  // leaves a slot of time between two decisions does.
  const auto expect_snapshot_of = [&peer](slot_point_extended slot) {
    auto indication = peer.next_indication();
    ASSERT_TRUE(indication);
    EXPECT_EQ(indication->head.telemetry_identifier, std::optional<uint16_t>(13));
    // The indication states the slot in E3AP's own field.
    ASSERT_TRUE(indication->head.radio_time);
    EXPECT_EQ(indication->head.radio_time->frame, slot.sfn());
    EXPECT_EQ(indication->head.radio_time->slot, slot.slot_index());
    EXPECT_EQ(indication->head.radio_time->cell, std::optional<uint16_t>(0));
    auto decoded = ran_events_codec::decode_indication(indication->payload);
    ASSERT_TRUE(decoded) << decoded.detail;
    ASSERT_EQ(decoded.value->size(), 1U);
    const auto& record = decoded.value->front();
    EXPECT_EQ(record.header.dropped, 0U);
    const auto& body = std::get<ran_events_snapshot>(record.body);
    EXPECT_FALSE(body.has_ues);
    ASSERT_EQ(body.snapshot->nof_slices, 2U);
    EXPECT_EQ(body.snapshot->slices[0].max_rbs, 20U);
    EXPECT_EQ(body.snapshot->cell_nof_dl_rbs, 51U);
    EXPECT_EQ(static_cast<uint32_t>(body.snapshot->clock.slot_count), record.header.sequence);
  };
  unsigned nof_aligned = 0;
  for (unsigned i = 0; i != 40; ++i) {
    const auto slot = b.cell.run_slot();
    if ((slot.sfn() * 20 + slot.slot_index()) % 5 == 2) {
      ++nof_aligned;
      expect_snapshot_of(slot);
    }
  }
  EXPECT_EQ(nof_aligned, 8U);

  // A modification changes the grid in place.
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *response->subscription_id;
  modification.time_alignment  = e3ap_time_alignment{4, 1, uint16_t{0}};
  auto modified                = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  EXPECT_EQ(modified->periodicity, std::optional<std::chrono::microseconds>(std::chrono::microseconds(2000)));
  nof_aligned = 0;
  for (unsigned i = 0; i != 16; ++i) {
    const auto slot = b.cell.run_slot();
    if ((slot.sfn() * 20 + slot.slot_index()) % 4 == 1) {
      ++nof_aligned;
      expect_snapshot_of(slot);
    }
  }
  EXPECT_EQ(nof_aligned, 4U);
  peer.set_timeout(std::chrono::milliseconds(100));
  EXPECT_FALSE(peer.next_indication()) << "nothing arrives off the grid";
  peer.set_timeout(std::chrono::seconds(5));

  // No reader is left once the subscription is gone: the scheduler stops writing snapshots.
  ASSERT_TRUE(
      peer.request_as<e3ap_subscription_response>(e3ap_subscription_delete{peer.dapp_id, *response->subscription_id}));
  EXPECT_FALSE(slot_control_plane_impl::from(*b.plane).cell_impl(to_du_cell_index(0))->snapshot_armed());
}

TEST(dapp_e3_ran_events, a_large_slot_snapshot_goes_by_reference_and_a_small_one_stays_in_band)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3ap_capabilities capabilities = all_capabilities();
  capabilities.set(e3ap_capability::by_reference);
  capabilities.set(e3ap_capability::data_channel);
  e3_test_peer peer(b.created.server->port(), capabilities);
  ASSERT_TRUE(peer.setup());
  ASSERT_TRUE(peer.channel.connected());
  b.cell.run_slot();

  ran_events_subscription_data data;
  data.snapshot_ues                  = true;
  auto request                       = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.subscription_data          = events_bench::data(data);
  request.time_alignment             = e3ap_time_alignment{1, 0, uint16_t{0}};
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = 8192;
  auto response                      = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->shared_region);
  peer.channel.poll(0);
  const auto* mapping = peer.channel.region(response->shared_region->region_name);
  ASSERT_NE(mapping, nullptr) << peer.channel.error();

  // A snapshot of a few UEs is small: it arrives whole, in band.
  b.cell.nof_ues = 3;
  b.cell.run_slot();
  auto indication = peer.next_indication();
  ASSERT_TRUE(indication);
  EXPECT_FALSE(indication->head.by_reference);
  auto decoded = ran_events_codec::decode_indication(indication->payload);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<ran_events_snapshot>(decoded.value->front().body).snapshot->nof_ues, 3U);

  // A snapshot of a thousand UEs goes into a row. The indication carries the record without its UE list.
  b.cell.nof_ues  = 1000;
  const auto slot = b.cell.run_slot();
  indication      = peer.next_indication();
  ASSERT_TRUE(indication);
  ASSERT_TRUE(indication->head.by_reference);
  EXPECT_LT(indication->payload.size(), 4096U);
  ASSERT_TRUE(indication->head.radio_time);
  EXPECT_EQ(indication->head.radio_time->slot, slot.slot_index());
  const auto& descriptor = *indication->head.by_reference;
  EXPECT_EQ(descriptor.memory_domain, e3ap_memory_domain::shared_fd);
  EXPECT_EQ(descriptor.element_type, std::optional<e3ap_element_type>(e3ap_element_type::uint8));
  EXPECT_EQ(descriptor.layout_id, std::optional<uint16_t>(ran_events_layout_complete_indication));
  EXPECT_TRUE(descriptor.lease_expiry_ns);
  EXPECT_GE(descriptor.byte_length, 8192U);
  decoded = ran_events_codec::decode_indication(indication->payload);
  ASSERT_TRUE(decoded) << decoded.detail;
  const auto& abridged = std::get<ran_events_snapshot>(decoded.value->front().body);
  EXPECT_FALSE(abridged.has_ues);
  EXPECT_EQ(abridged.snapshot->nof_slices, 2U);
  const auto&          location = std::get<e3ap_posix_shared_location>(descriptor.location);
  std::vector<uint8_t> row(descriptor.byte_length);
  ASSERT_TRUE(mapping->read(
      location.row_index, location.byte_offset, descriptor.byte_length, descriptor.generation, row.data()));
  auto complete = ran_events_codec::decode_indication(row);
  ASSERT_TRUE(complete) << complete.detail;
  ASSERT_EQ(complete.value->size(), 1U);
  EXPECT_EQ(complete.value->front().header.sequence, decoded.value->front().header.sequence);
  const auto& whole = std::get<ran_events_snapshot>(complete.value->front().body);
  ASSERT_TRUE(whole.has_ues);
  ASSERT_EQ(whole.snapshot->nof_ues, 1000U);
  EXPECT_EQ(whole.snapshot->ues[999].rnti, 0x4601 + 999);

  // The streams of the seams stay in band for a subscription by reference, which then names no region.
  auto seams          = b.request(peer.dapp_id, {ran_events_stream::slice_allocation});
  seams.delivery_mode = e3ap_delivery_mode::by_reference;
  auto seams_response = peer.request_as<e3ap_subscription_response>(seams);
  ASSERT_TRUE(seams_response);
  ASSERT_EQ(seams_response->response_code, e3ap_response_code::positive) << seams_response->detail;
  EXPECT_FALSE(seams_response->shared_region);

  // The region goes with the subscription.
  EXPECT_EQ(b.created.server->metrics().shared_regions, 1U);
  ASSERT_TRUE(
      peer.request_as<e3ap_subscription_response>(e3ap_subscription_delete{peer.dapp_id, *response->subscription_id}));
  EXPECT_EQ(b.created.server->metrics().shared_regions, 0U);
  peer.channel.poll(0);
  EXPECT_EQ(peer.channel.region(response->shared_region->region_name), nullptr);
}

TEST(dapp_e3_ran_events, a_slot_snapshot_with_every_list_full_fits_a_row_of_its_region)
{
  // Every list at its capacity, and values that take the longest encoding: all the bits of the integers, and reals
  // whose mantissa has no trailing zero.
  auto snapshot = std::make_shared<slot_snapshot>();
  std::memset(static_cast<void*>(snapshot.get()), 0xff, sizeof(*snapshot));
  snapshot->clock.slot       = {1, 1023, 1023, 19};
  snapshot->clock.slot_count = ~uint64_t{0};
  snapshot->nof_slices       = MAX_SLOT_SNAPSHOT_SLICES;
  snapshot->nof_dl_grants    = MAX_SLOT_SNAPSHOT_GRANTS;
  snapshot->nof_ul_grants    = MAX_SLOT_SNAPSHOT_GRANTS;
  snapshot->nof_ues          = MAX_SLOT_SNAPSHOT_UES;
  for (auto& slice : snapshot->slices) {
    slice.plmn_bcd = plmn_identity::test_value().to_bcd();
    slice.sst      = 255;
    slice.sd       = 0xfffffe;
  }
  for (unsigned i = 0; i != MAX_SLOT_SNAPSHOT_UES; ++i) {
    slot_snapshot_ue& ue = snapshot->ues[i];
    ue.pusch_snr_db      = -31.415926F - static_cast<float>(i) * 1e-3F;
    ue.dl_olla_db        = 2.7182817F;
    ue.ul_olla_db        = -1.4142135F;
    ue.ph_db             = 17.320508F;
  }
  ran_events_record record;
  record.header.cell         = 65535;
  record.header.monotonic_ns = ~uint64_t{0};
  record.header.sequence     = ~uint32_t{0};
  record.header.dropped      = ~uint64_t{0};
  e3ap_radio_time time;
  time.frame               = 1023;
  time.slot                = 19;
  time.slots_per_frame     = 20;
  time.hyper_frame         = 1023;
  time.cell                = 65535;
  time.utc_ns              = ~uint64_t{0} >> 1U;
  record.header.radio_time = time;
  record.body              = ran_events_snapshot{snapshot, true};
  auto encoded             = ran_events_codec::encode(span<const ran_events_record>(&record, 1));
  ASSERT_TRUE(encoded) << encoded.detail;
  std::printf("SNAPSHOT-ROW the largest slot snapshot encodes into %zu bytes; a row holds %llu\n",
              encoded.value->size(),
              static_cast<unsigned long long>(ran_events_maximum_snapshot_bytes));
  EXPECT_GT(encoded.value->size(), 32U * 1024);
  EXPECT_LE(encoded.value->size(), ran_events_maximum_snapshot_bytes);
  auto decoded = ran_events_codec::decode_indication(*encoded.value);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(std::get<ran_events_snapshot>(decoded.value->front().body).snapshot->nof_ues, MAX_SLOT_SNAPSHOT_UES);
}

TEST(dapp_e3_ran_events, a_reader_sixty_snapshots_behind_copies_them_all_and_one_further_behind_counts_what_it_lost)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  if (test::sanitized_build) {
    GTEST_SKIP() << "the retention of the rows is a wall-clock bound that an instrumented build does not keep up with";
  }
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3ap_capabilities capabilities = all_capabilities();
  capabilities.set(e3ap_capability::by_reference);
  capabilities.set(e3ap_capability::data_channel);
  e3_test_peer peer(b.created.server->port(), capabilities);
  ASSERT_TRUE(peer.setup());
  ASSERT_TRUE(peer.channel.connected());
  b.cell.run_slot();

  ran_events_subscription_data data;
  data.snapshot_ues                  = true;
  auto request                       = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.subscription_data          = events_bench::data(data);
  request.time_alignment             = e3ap_time_alignment{1, 0, uint16_t{0}};
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = 8192;
  auto response                      = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->shared_region);
  // The region of the snapshots is deeper than the eight rows of the other regions of the agent.
  ASSERT_EQ(response->shared_region->nof_rows, ran_events_snapshot_region_rows);
  ASSERT_GE(ran_events_snapshot_region_rows, 64U);
  peer.channel.poll(0);
  const auto* mapping = peer.channel.region(response->shared_region->region_name);
  ASSERT_NE(mapping, nullptr) << peer.channel.error();

  // Snapshots of a thousand UEs, a slot every 1.2 ms so that no row is within its retention when its turn comes.
  // The reader takes the indications and reads no row meanwhile, as a dApp that is held up does.
  b.cell.nof_ues = 1000;
  struct pending {
    e3ap_tensor_descriptor descriptor;
    uint64_t               sequence;
    uint64_t               dropped;
  };
  const auto produce = [&](unsigned count) {
    std::vector<pending> out;
    for (unsigned i = 0; i != count; ++i) {
      b.cell.run_slot();
      std::this_thread::sleep_for(std::chrono::microseconds(1200));
    }
    while (out.size() != count) {
      auto indication = peer.next_indication();
      EXPECT_TRUE(indication);
      if (!indication) {
        break;
      }
      EXPECT_TRUE(indication->head.by_reference) << "snapshot " << out.size() << " travelled in band";
      if (!indication->head.by_reference) {
        break;
      }
      auto decoded = ran_events_codec::decode_indication(indication->payload);
      EXPECT_TRUE(decoded) << decoded.detail;
      out.push_back({*indication->head.by_reference,
                     indication->head.sequence.value_or(0),
                     decoded ? decoded.value->front().header.dropped : ~uint64_t{0}});
    }
    return out;
  };
  const auto read = [&](const pending& item) {
    const auto&          location = std::get<e3ap_posix_shared_location>(item.descriptor.location);
    std::vector<uint8_t> row(item.descriptor.byte_length);
    return mapping->read_checked(
        location.row_index, location.byte_offset, item.descriptor.byte_length, item.descriptor.generation, row.data());
  };

  // Sixty snapshots behind: 30 ms of a 30 kHz cell. Every one is still in its row.
  auto behind = produce(60);
  ASSERT_EQ(behind.size(), 60U);
  for (const auto& item : behind) {
    EXPECT_EQ(read(item), e3_region_read_result::copied) << "indication " << item.sequence;
  }
  EXPECT_EQ(mapping->counters().copied, 60U);
  EXPECT_EQ(mapping->counters().lost(), 0U);
  EXPECT_GT(mapping->counters().oldest_copied_ns, 60U * 1'000'000U);

  // Eighty snapshots behind: the RAN has gone round the region and sixteen rows hold a later snapshot. The reader
  // counts them; the RAN, which made and sent every one, counts no loss.
  behind = produce(80);
  ASSERT_EQ(behind.size(), 80U);
  unsigned copied = 0, overwritten = 0;
  for (const auto& item : behind) {
    const auto result = read(item);
    copied += result == e3_region_read_result::copied ? 1 : 0;
    overwritten += result == e3_region_read_result::overwritten ? 1 : 0;
    EXPECT_EQ(item.dropped, 0U);
  }
  EXPECT_EQ(overwritten, 80U - ran_events_snapshot_region_rows);
  EXPECT_EQ(copied, ran_events_snapshot_region_rows);
  EXPECT_EQ(behind.back().sequence, 140U);
  const auto total = peer.channel.read_counters();
  EXPECT_EQ(total.copied, 60U + copied);
  EXPECT_EQ(total.overwritten, overwritten);
  EXPECT_EQ(total.lost(), overwritten);
  EXPECT_EQ(total.torn, 0U);
  const auto metrics = b.created.server->metrics();
  EXPECT_EQ(metrics.indications_dropped, 0U);
}

TEST(dapp_e3_ran_events, slots_decided_in_a_row_cost_a_slot_aligned_subscription_no_snapshot)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // A scheduler that was held up decides the slots that it owes one after the other, a few microseconds apart, and
  // the sampler of the function is a thread that sleeps between its looks at the cell. Neither may cost a snapshot.
  for (const uint16_t every : {uint16_t{1}, uint16_t{2}, uint16_t{7}}) {
    SCOPED_TRACE(every);
    events_bench b;
    ASSERT_TRUE(b.created) << b.created.detail;
    e3_test_peer peer(b.created.server->port(), all_capabilities());
    ASSERT_TRUE(peer.setup());
    b.cell.run_slot();
    auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
    request.time_alignment = e3ap_time_alignment{every, 0, std::nullopt};
    auto response          = peer.request_as<e3ap_subscription_response>(request);
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

    // Six bursts of fourteen slots, each within the snapshots that the cell keeps, with a pause in which the sampler
    // catches up. The pause lasts until the snapshots of the burst arrived: a fixed pause is not enough on a loaded
    // host, where the sampler may not run before the next burst overwrites the snapshots that the cell keeps.
    std::vector<uint32_t> aligned;
    std::vector<uint32_t> delivered;
    for (unsigned burst = 0; burst != 6; ++burst) {
      for (unsigned i = 0; i != 14; ++i) {
        const auto slot = b.cell.run_slot();
        if ((slot.sfn() * 20 + slot.slot_index()) % every == 0) {
          aligned.push_back(slot.sfn() * 20 + slot.slot_index());
        }
      }
      while (delivered.size() != aligned.size()) {
        auto indication = peer.next_indication();
        ASSERT_TRUE(indication) << "snapshot " << delivered.size() << " of " << aligned.size() << " did not arrive";
        ASSERT_TRUE(indication->head.radio_time);
        delivered.push_back(indication->head.radio_time->frame * 20 + indication->head.radio_time->slot);
        auto decoded = ran_events_codec::decode_indication(indication->payload);
        ASSERT_TRUE(decoded) << decoded.detail;
        EXPECT_EQ(decoded.value->front().header.dropped, 0U);
      }
    }
    EXPECT_EQ(delivered, aligned) << "every slot of the grid, once, in order";
  }
}

// The sampler looks at a cell for the first time after the scheduler decided slots of the subscription: a cell without
// a slot when the subscription is admitted makes the sampler look first only once a burst of slots has run. It takes
// the snapshots that the cell keeps, not only the newest one.
TEST(dapp_e3_ran_events, the_first_look_of_the_sampler_takes_the_snapshots_that_the_cell_keeps)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{1, 0, std::nullopt};
  auto response          = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  std::vector<uint32_t> run;
  for (unsigned i = 0; i != 14; ++i) {
    const auto slot = b.cell.run_slot();
    run.push_back(slot.sfn() * 20 + slot.slot_index());
  }
  std::vector<uint32_t> delivered;
  while (delivered.size() != run.size()) {
    auto indication = peer.next_indication();
    ASSERT_TRUE(indication) << "snapshot " << delivered.size() << " of " << run.size() << " did not arrive";
    ASSERT_TRUE(indication->head.radio_time);
    delivered.push_back(indication->head.radio_time->frame * 20 + indication->head.radio_time->slot);
    auto decoded = ran_events_codec::decode_indication(indication->payload);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_EQ(decoded.value->front().header.dropped, 0U);
  }
  EXPECT_EQ(delivered, run);
}

TEST(dapp_e3_ran_events, a_sampler_further_behind_than_the_cell_keeps_snapshots_counts_what_it_lost)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  b.cell.run_slot();
  auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{1, 0, std::nullopt};
  auto response          = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  // Two hundred slots in a row are far more than the cell keeps: some are lost, and every one of them is counted.
  const unsigned nof_slots = 200;
  for (unsigned i = 0; i != nof_slots; ++i) {
    b.cell.run_slot();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const auto last          = b.cell.run_slot();
  unsigned   nof_delivered = 0;
  uint64_t   dropped       = 0;
  while (auto indication = peer.next_indication()) {
    ++nof_delivered;
    auto decoded = ran_events_codec::decode_indication(indication->payload);
    ASSERT_TRUE(decoded) << decoded.detail;
    EXPECT_GE(decoded.value->front().header.dropped, dropped);
    dropped = decoded.value->front().header.dropped;
    ASSERT_TRUE(indication->head.radio_time);
    if (indication->head.radio_time->frame == last.sfn() && indication->head.radio_time->slot == last.slot_index()) {
      break;
    }
  }
  EXPECT_GE(nof_delivered, SLOT_SNAPSHOT_HISTORY);
  EXPECT_EQ(nof_delivered + dropped, nof_slots + 1) << "delivered " << nof_delivered << ", counted " << dropped;
}

TEST(dapp_e3_ran_events, slots_that_produce_no_snapshot_are_counted_as_dropped)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  b.cell.run_slot();
  auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{1, 0, std::nullopt};
  auto response          = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  b.cell.run_slot();
  auto first = peer.next_indication();
  ASSERT_TRUE(first);
  // The scheduler falls behind and skips seven slots.
  b.cell.skip_slots(7);
  b.cell.run_slot();
  auto second = peer.next_indication();
  ASSERT_TRUE(second);
  auto decoded = ran_events_codec::decode_indication(second->payload);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(decoded.value->front().header.dropped, 7U);
}

TEST(dapp_e3_ran_events, the_sequence_and_the_loss_count_of_a_stream_go_on_across_a_modification)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  b.cell.run_slot();

  // The slot snapshot on every slot. The scheduler skips seven slots: seven snapshots are lost.
  auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{1, 0, std::nullopt};
  auto snapshots         = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(snapshots);
  ASSERT_EQ(snapshots->response_code, e3ap_response_code::positive) << snapshots->detail;
  struct seen {
    uint64_t sequence;
    uint64_t dropped;
  };
  const auto next = [&peer]() {
    auto indication = peer.next_indication();
    EXPECT_TRUE(indication);
    if (!indication) {
      return seen{0, 0};
    }
    auto decoded = ran_events_codec::decode_indication(indication->payload);
    EXPECT_TRUE(decoded) << decoded.detail;
    return seen{indication->head.sequence.value_or(0), decoded ? decoded.value->back().header.dropped : 0};
  };
  b.cell.run_slot();
  auto got = next();
  EXPECT_EQ(got.sequence, 1U);
  EXPECT_EQ(got.dropped, 0U);
  b.cell.skip_slots(7);
  b.cell.run_slot();
  got = next();
  EXPECT_EQ(got.sequence, 2U);
  EXPECT_EQ(got.dropped, 7U);

  // Every second slot from here on. The stream keeps its numbers and its loss count.
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *snapshots->subscription_id;
  modification.time_alignment  = e3ap_time_alignment{2, 0, std::nullopt};
  auto modified                = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  uint64_t sequence = 2;
  for (unsigned i = 0; i != 6; ++i) {
    const auto slot = b.cell.run_slot();
    if ((slot.sfn() * 20 + slot.slot_index()) % 2 == 0) {
      got = next();
      EXPECT_EQ(got.sequence, ++sequence);
      EXPECT_EQ(got.dropped, 7U) << "the count neither restarts nor grows without a loss";
    }
  }
  EXPECT_EQ(sequence, 5U);
  // Four more slots skipped: two of them were on the new grid.
  b.cell.skip_slots(4);
  for (unsigned i = 0; i != 2; ++i) {
    const auto slot = b.cell.run_slot();
    if ((slot.sfn() * 20 + slot.slot_index()) % 2 == 0) {
      got = next();
      EXPECT_EQ(got.sequence, ++sequence);
      EXPECT_EQ(got.dropped, 9U);
    }
  }
  EXPECT_EQ(sequence, 6U);
  ASSERT_TRUE(
      peer.request_as<e3ap_subscription_response>(e3ap_subscription_delete{peer.dapp_id, *snapshots->subscription_id}));

  // An event stream under a rate cap: a burst leaves about twenty records and counts the others as lost.
  ran_events_subscription_data cap;
  cap.maximum_records_per_second = 20;
  request                        = b.request(peer.dapp_id, {ran_events_stream::fapi_rx_data});
  request.subscription_data      = events_bench::data(cap);
  auto events                    = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(events);
  ASSERT_EQ(events->response_code, e3ap_response_code::positive) << events->detail;
  const auto emit = [](unsigned handle) {
    seams::fapi_rx_data_record data{};
    data.rnti     = 0x4601;
    data.handle   = handle;
    data.tb_bytes = 100;
    seams::emit(data, point_of(0x4601, 0));
  };
  for (unsigned i = 0; i != 200; ++i) {
    emit(i);
  }
  peer.set_timeout(std::chrono::milliseconds(300));
  uint64_t indications = 0;
  uint64_t kept        = 0;
  while (auto indication = peer.next_indication()) {
    EXPECT_EQ(indication->head.sequence, std::optional<uint64_t>(++indications));
    auto decoded = ran_events_codec::decode_indication(indication->payload);
    ASSERT_TRUE(decoded) << decoded.detail;
    kept += decoded.value->size();
  }
  ASSERT_GE(kept, 1U);
  ASSERT_LT(kept, 100U);
  peer.set_timeout(std::chrono::seconds(5));

  // A longer batching interval, in place. The next record states every record that the stream lost so far, and
  // its indication is the next of the stream.
  modification                 = {};
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *events->subscription_id;
  modification.periodicity     = std::chrono::microseconds(1000);
  modified                     = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  emit(1000);
  auto indication = peer.next_indication();
  ASSERT_TRUE(indication);
  EXPECT_EQ(indication->head.sequence, std::optional<uint64_t>(indications + 1));
  auto decoded = ran_events_codec::decode_indication(indication->payload);
  ASSERT_TRUE(decoded) << decoded.detail;
  ASSERT_EQ(decoded.value->size(), 1U);
  EXPECT_EQ(std::get<seams::fapi_rx_data_record>(decoded.value->front().body).handle, 1000U);
  EXPECT_EQ(decoded.value->front().header.dropped, 200U - kept);
}

TEST(dapp_e3_ran_events, records_that_wait_for_their_batch_survive_a_modification_of_the_batching_interval)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());

  // A long batching interval: after its first indication the stream holds what arrives for two seconds.
  auto request        = b.request(peer.dapp_id, {ran_events_stream::fapi_rx_data});
  request.periodicity = std::chrono::seconds(2);
  auto events         = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(events);
  ASSERT_EQ(events->response_code, e3ap_response_code::positive) << events->detail;
  const auto emit = [](unsigned handle) {
    seams::fapi_rx_data_record data{};
    data.rnti     = 0x4601;
    data.handle   = handle;
    data.tb_bytes = 100;
    seams::emit(data, point_of(0x4601, 0));
  };
  std::vector<ran_events_record> records;
  const auto                     take = [&](size_t until) {
    while (records.size() < until) {
      auto indication = peer.next_indication();
      if (!indication) {
        break;
      }
      auto decoded = ran_events_codec::decode_indication(indication->payload);
      ASSERT_TRUE(decoded) << decoded.detail;
      for (auto& record : *decoded.value) {
        records.push_back(std::move(record));
      }
    }
  };
  emit(0);
  take(1);
  ASSERT_EQ(records.size(), 1U);

  // Forty records join the batch that is due in two seconds. The seam is drained every millisecond.
  for (unsigned handle = 1; handle != 41; ++handle) {
    emit(handle);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  // A short interval, in place. The records of the open batch are neither lost nor held back by the old interval,
  // and those that follow the modification continue them.
  e3ap_subscription_modification modification;
  modification.dapp_identifier = peer.dapp_id;
  modification.subscription_id = *events->subscription_id;
  modification.periodicity     = std::chrono::microseconds(1000);
  auto modified                = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  for (unsigned handle = 41; handle != 61; ++handle) {
    emit(handle);
  }
  peer.set_timeout(std::chrono::milliseconds(1000));
  take(61);
  ASSERT_EQ(records.size(), 61U) << "records of the batch that was open at the modification are missing";
  for (unsigned i = 0; i != records.size(); ++i) {
    EXPECT_EQ(std::get<seams::fapi_rx_data_record>(records[i].body).handle, i);
    EXPECT_EQ(records[i].header.sequence, records[0].header.sequence + i);
    EXPECT_EQ(records[i].header.dropped, 0U);
  }

  // The other direction: a long interval in place of the short one loses nothing either.
  modification.periodicity = std::chrono::milliseconds(300);
  modified                 = peer.request_as<e3ap_subscription_response>(modification);
  ASSERT_TRUE(modified);
  ASSERT_EQ(modified->response_code, e3ap_response_code::positive) << modified->detail;
  for (unsigned handle = 61; handle != 81; ++handle) {
    emit(handle);
  }
  peer.set_timeout(std::chrono::seconds(5));
  take(81);
  ASSERT_EQ(records.size(), 81U);
  for (unsigned i = 61; i != records.size(); ++i) {
    EXPECT_EQ(std::get<seams::fapi_rx_data_record>(records[i].body).handle, i);
    EXPECT_EQ(records[i].header.dropped, 0U);
  }
}

TEST(dapp_e3_ran_events, a_snapshot_subscription_starts_at_its_own_slot_and_not_at_a_snapshot_left_by_an_earlier_one)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  b.cell.run_slot();
  auto request           = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{1, 0, std::nullopt};
  auto first             = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(first);
  ASSERT_EQ(first->response_code, e3ap_response_code::positive) << first->detail;
  b.cell.run_slot();
  ASSERT_TRUE(peer.next_indication());
  ASSERT_TRUE(
      peer.request_as<e3ap_subscription_response>(e3ap_subscription_delete{peer.dapp_id, *first->subscription_id}));

  // The cell runs on without a reader. The plane keeps the last snapshot that was written for the first subscription.
  for (unsigned i = 0; i != 50; ++i) {
    b.cell.run_slot();
  }
  auto second = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(second);
  ASSERT_EQ(second->response_code, e3ap_response_code::positive) << second->detail;

  // That snapshot is fifty slots older than the subscription: it is not delivered.
  peer.set_timeout(std::chrono::milliseconds(200));
  EXPECT_FALSE(peer.next_indication()) << "a snapshot from before the subscription was delivered";
  peer.set_timeout(std::chrono::seconds(5));

  // The first snapshot is that of the first slot decided for the subscription, and the slots without a reader
  // are not counted as dropped.
  const auto slot       = b.cell.run_slot();
  auto       indication = peer.next_indication();
  ASSERT_TRUE(indication);
  ASSERT_TRUE(indication->head.radio_time);
  EXPECT_EQ(indication->head.radio_time->frame, slot.sfn());
  EXPECT_EQ(indication->head.radio_time->slot, slot.slot_index());
  auto decoded = ran_events_codec::decode_indication(indication->payload);
  ASSERT_TRUE(decoded) << decoded.detail;
  EXPECT_EQ(decoded.value->front().header.dropped, 0U);
}

TEST(dapp_e3_ran_events, requests_that_the_function_cannot_honour_are_refused_with_a_cause)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  const auto refused = [&](const e3ap_subscription_request& request, e3ap_cause cause, const char* text) {
    auto response = peer.request_as<e3ap_subscription_response>(request);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->response_code, e3ap_response_code::negative);
    EXPECT_EQ(response->cause, cause);
    EXPECT_NE(response->detail.find(text), std::string::npos) << response->detail;
  };

  // An event stream cannot be slot aligned, alone or next to the snapshot.
  auto request           = b.request(peer.dapp_id, {ran_events_stream::slice_allocation});
  request.time_alignment = e3ap_time_alignment{10, 0, std::nullopt};
  refused(request, e3ap_cause::invalid_request, "slot aligned");
  request                = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot, ran_events_stream::fapi_crc});
  request.time_alignment = e3ap_time_alignment{10, 0, std::nullopt};
  refused(request, e3ap_cause::invalid_request, "slot aligned");
  // The snapshot is slot aligned only.
  refused(b.request(peer.dapp_id, {ran_events_stream::slot_snapshot}), e3ap_cause::invalid_request, "timeAlignment");
  // A cell that does not exist.
  request                = b.request(peer.dapp_id, {ran_events_stream::slot_snapshot});
  request.time_alignment = e3ap_time_alignment{10, 0, uint16_t{4000}};
  refused(
      request, e3ap_cause::invalid_request, "timeAlignment names cell 4000, which this RAN function does not serve");
  // A cell that the DU could have and this function does not serve: it would never deliver a snapshot or a record.
  request.time_alignment = e3ap_time_alignment{10, 0, uint16_t{1}};
  refused(request,
          e3ap_cause::invalid_request,
          "timeAlignment names cell 1, which this RAN function does not serve (cells: 0)");
  ran_events_subscription_data other_cell;
  other_cell.cell           = 1;
  request.time_alignment    = e3ap_time_alignment{10, 0, std::nullopt};
  request.subscription_data = events_bench::data(other_cell);
  refused(request, e3ap_cause::invalid_request, "RanEvents-SubscriptionData names cell 1");
  request = b.request(peer.dapp_id, {ran_events_stream::fapi_crc, ran_events_stream::slice_allocation});
  request.subscription_data = events_bench::data(other_cell);
  refused(request,
          e3ap_cause::invalid_request,
          "RanEvents-SubscriptionData names cell 1, which this RAN function does not serve");
  // Subscription data of another service model.
  request                   = b.request(peer.dapp_id, {ran_events_stream::fapi_crc});
  request.subscription_data = {0xff, 0xff, 0xff};
  refused(request, e3ap_cause::invalid_request, "RanEvents-SubscriptionData");
  // An unknown stream is refused by the agent itself.
  request                       = b.request(peer.dapp_id, {});
  request.telemetry_identifiers = {999};
  refused(request, e3ap_cause::unsupported_identifier, "telemetry");
  // The function has no control.
  request                     = b.request(peer.dapp_id, {ran_events_stream::fapi_crc});
  request.control_identifiers = {1};
  refused(request, e3ap_cause::unsupported_identifier, "control");

  EXPECT_EQ(b.created.server->metrics().live_subscriptions, 0U);
  EXPECT_FALSE(seams::armed(seams::seam_id::fapi_crc)) << "a refused request arms nothing";
  EXPECT_FALSE(seams::armed(seams::seam_id::slice_allocation));
}

TEST(dapp_e3_ran_events, seam_stats_reports_the_counters_of_the_armed_seams_by_name)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  events_bench b;
  ASSERT_TRUE(b.created) << b.created.detail;
  b.worker->set_stats_period(std::chrono::milliseconds(20));
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  ASSERT_TRUE(peer.setup());
  auto response = peer.request_as<e3ap_subscription_response>(
      b.request(peer.dapp_id, {ran_events_stream::seam_stats, ran_events_stream::slice_allocation}));
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  for (unsigned i = 0; i != 4; ++i) {
    b.cell.run_slot();
  }
  bool found = false;
  for (unsigned attempt = 0; attempt != 50 && !found; ++attempt) {
    for (const auto& record : collect(peer, ran_events_stream::seam_stats, 1)) {
      const auto& stats = std::get<ran_events_seam_stats>(record.body);
      EXPECT_FALSE(record.header.radio_time) << "a counter record has no slot";
      if (stats.name == "slice.allocation" && stats.counters.emitted >= 8) {
        EXPECT_GE(stats.counters.hits, stats.counters.emitted);
        EXPECT_GE(stats.counters.nof_subscribers, 1U);
        found = true;
      }
    }
  }
  EXPECT_TRUE(found);
}

// Stream 20, msg.copy, carries UE identities and NAS messages: the function offers it only when the node is configured
// to, and a subscription to it is refused otherwise. When offered, a copy arrives with its octets, its identifiers and
// its length, also when it is longer than the typed records.
TEST(dapp_e3_ran_events, message_copies_are_offered_only_when_configured_and_arrive_whole)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  {
    events_bench b;
    ASSERT_TRUE(b.created) << b.created.detail;
    e3_test_peer peer(b.created.server->port(), all_capabilities());
    const auto   setup    = peer.setup();
    const auto*  function = events_function_of(setup);
    ASSERT_NE(function, nullptr);
    auto data = ran_events_codec::decode_function(function->ran_function_data);
    ASSERT_TRUE(data) << data.detail;
    for (const auto& stream : data.value->streams) {
      EXPECT_NE(stream.telemetry_id, id_of(ran_events_stream::msg_copy));
    }
    auto refused = peer.request_as<e3ap_subscription_response>(b.request(peer.dapp_id, {ran_events_stream::msg_copy}));
    ASSERT_TRUE(refused);
    EXPECT_NE(refused->response_code, e3ap_response_code::positive);
    EXPECT_FALSE(seams::armed(seams::seam_id::msg_copy));
  }

  events_bench b(true);
  ASSERT_TRUE(b.created) << b.created.detail;
  e3_test_peer peer(b.created.server->port(), all_capabilities());
  const auto   setup    = peer.setup();
  const auto*  function = events_function_of(setup);
  ASSERT_NE(function, nullptr);
  auto data = ran_events_codec::decode_function(function->ran_function_data);
  ASSERT_TRUE(data) << data.detail;
  bool offered = false;
  for (const auto& stream : data.value->streams) {
    if (stream.telemetry_id == id_of(ran_events_stream::msg_copy)) {
      offered = true;
      EXPECT_EQ(stream.name, "msg.copy");
    }
  }
  EXPECT_TRUE(offered);
  auto response = peer.request_as<e3ap_subscription_response>(b.request(peer.dapp_id, {ran_events_stream::msg_copy}));
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(seams::armed(seams::seam_id::msg_copy));

  using rec   = seams::msg_copy_record;
  auto record = std::make_unique<rec>();
  seams::reset_msg_copy(*record, rec::interface_ngap, rec::direction_incoming);
  record->procedure_code = 14;
  record->valid          = rec::valid_amf_ue_ngap_id;
  record->amf_ue_ngap_id = 0x0123456789;
  std::vector<uint8_t> octets(3000);
  for (size_t i = 0; i != octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(i);
  }
  auto message = byte_buffer::create(octets);
  ASSERT_TRUE(message.has_value());
  seams::set_msg_copy_octets(*record, message.value());
  OCUDU_SEAM(msg_copy, seams::emit(*record));

  const auto records = collect(peer, ran_events_stream::msg_copy, 1);
  ASSERT_EQ(records.size(), 1U);
  const auto& copy = std::get<ran_events_msg_copy>(records[0].body);
  EXPECT_EQ(copy.fixed.interface, rec::interface_ngap);
  EXPECT_EQ(copy.fixed.procedure_code, 14U);
  EXPECT_EQ(copy.fixed.amf_ue_ngap_id, 0x0123456789U);
  EXPECT_EQ(copy.fixed.message_bytes, octets.size());
  EXPECT_EQ(copy.octets, octets);
  EXPECT_FALSE(records[0].header.radio_time);
}
