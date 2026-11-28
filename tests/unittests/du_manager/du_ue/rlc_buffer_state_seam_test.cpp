// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/du/du_high/du_manager/du_ue/du_ue_adapters.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include <array>
#include <gtest/gtest.h>

using namespace ocudu;
using namespace odu;

namespace {

/// MAC that keeps the buffer states it is handed.
class mac_buffer_state_spy : public mac_ue_control_information_handler
{
public:
  void handle_dl_buffer_state_update(const mac_dl_buffer_state_indication_message& dl_bs) override
  {
    updates.push_back(dl_bs);
  }

  std::vector<mac_dl_buffer_state_indication_message> updates;
};

} // namespace

// The seam copies the buffer state that the RLC reports, with the arrival of its head-of-line packet, and leaves the
// update that the MAC receives as it is.
TEST(rlc_buffer_state_seam, buffer_states_reach_the_seam_with_their_head_of_line_arrival)
{
  mac_buffer_state_spy            mac;
  rlc_tx_mac_buffer_state_updater updater;
  updater.connect(to_du_ue_index(3), uint_to_lcid(5), mac);

  const auto       arrival = std::chrono::steady_clock::now() - std::chrono::milliseconds(12);
  rlc_buffer_state state;
  state.pending_bytes = 4321;
  state.hol_toa       = arrival;

  // Unarmed, nothing is emitted.
  updater.on_buffer_state_update(state);
  ASSERT_EQ(mac.updates.size(), 1U);
  EXPECT_FALSE(mac.updates[0].hol_toa.has_value());

  seams::seam_collector<seams::rlc_dl_buffer_state_record> collector;
  EXPECT_EQ(collector.drain(), 0U);

  updater.on_buffer_state_update(state);
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[0].du_ue_index, 3U);
  EXPECT_EQ(collector.records[0].lcid, 5U);
  EXPECT_EQ(collector.records[0].pending_bytes, 4321U);
  EXPECT_EQ(collector.records[0].flags, seams::rlc_dl_buffer_state_record::flag_hol_toa_valid);
  EXPECT_EQ(
      collector.records[0].hol_toa_monotonic_ns,
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(arrival.time_since_epoch()).count()));
  // The MAC is handed the same update as without the seam.
  ASSERT_EQ(mac.updates.size(), 2U);
  EXPECT_EQ(mac.updates[1].bs, 4321U);
  EXPECT_FALSE(mac.updates[1].hol_toa.has_value());

  // A buffer state that the RLC entity holds back from the MAC reaches the seam and not the MAC.
  state.pending_bytes = 900000;
  updater.on_buffer_state_withheld(state);
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[1].pending_bytes, 900000U);
  EXPECT_EQ(collector.records[1].flags, seams::rlc_dl_buffer_state_record::flag_hol_toa_valid);
  EXPECT_EQ(mac.updates.size(), 2U);

  // An empty buffer has no head-of-line packet.
  state.pending_bytes = 0;
  updater.on_buffer_state_update(state);
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[2].pending_bytes, 0U);
  EXPECT_EQ(collector.records[2].flags, 0);

  // The buffer state of a disconnected bearer is reported as empty.
  state.pending_bytes = 100;
  updater.disconnect();
  ASSERT_EQ(collector.drain(), 0U);
  updater.on_buffer_state_update(state);
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[3].pending_bytes, 0U);
}

namespace {

/// RLC entity whose queue of SDUs the test scripts: each pull takes the SDU at the head of the line.
class scripted_rlc_tx final : public rlc_tx_lower_layer_interface
{
public:
  size_t pull_pdu(span<uint8_t> rlc_pdu_buf) override
  {
    if (arrivals.empty()) {
      return 0;
    }
    arrivals.erase(arrivals.begin());
    return rlc_pdu_buf.size();
  }

  rlc_buffer_state get_buffer_state() override
  {
    rlc_buffer_state state;
    state.pending_bytes = static_cast<unsigned>(arrivals.size()) * 1000U;
    if (not arrivals.empty()) {
      state.hol_toa = arrivals.front();
    }
    return state;
  }

  std::vector<std::chrono::steady_clock::time_point> arrivals;
};

uint64_t ns_of(std::chrono::steady_clock::time_point t)
{
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count());
}

} // namespace

// A backlog that drains without new arrivals: the RLC entity reports nothing when the MAC pulls, and the buffer state
// that the MAC reads after its pulls states the packet that is now at the head of the line, as per
// O-RAN.WG3.TS.E2SM-LLC, Section 8.3.21.
TEST(rlc_buffer_state_seam, the_head_of_line_after_each_pull_of_the_mac_reaches_the_seam)
{
  mac_buffer_state_spy            mac;
  rlc_tx_mac_buffer_state_updater updater;
  updater.connect(to_du_ue_index(1), uint_to_lcid(4), mac);
  scripted_rlc_tx    rlc;
  mac_sdu_tx_adapter adapter;
  adapter.connect(rlc, &updater);

  const auto now = std::chrono::steady_clock::now();
  rlc.arrivals   = {now - std::chrono::milliseconds(30), now - std::chrono::milliseconds(20), now};
  std::array<uint8_t, 100> pdu;

  // Unarmed, the buffer state goes to the MAC and nothing to the seam.
  ASSERT_EQ(adapter.on_buffer_state_update().pending_bytes, 3000U);

  seams::seam_collector<seams::rlc_dl_buffer_state_record> collector;
  ASSERT_EQ(adapter.on_new_tx_sdu(pdu), pdu.size());
  ASSERT_EQ(adapter.on_buffer_state_update().pending_bytes, 2000U);
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[0].du_ue_index, 1U);
  EXPECT_EQ(collector.records[0].lcid, 4U);
  EXPECT_EQ(collector.records[0].pending_bytes, 2000U);
  EXPECT_EQ(collector.records[0].flags, seams::rlc_dl_buffer_state_record::flag_hol_toa_valid);
  EXPECT_EQ(collector.records[0].hol_toa_monotonic_ns, ns_of(rlc.arrivals.front()));

  // The same head after another reading: no record.
  adapter.on_buffer_state_update();
  EXPECT_EQ(collector.drain(), 0U);

  ASSERT_EQ(adapter.on_new_tx_sdu(pdu), pdu.size());
  adapter.on_buffer_state_update();
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[1].hol_toa_monotonic_ns, ns_of(now));

  // The buffer is empty: its head-of-line packet is gone.
  ASSERT_EQ(adapter.on_new_tx_sdu(pdu), pdu.size());
  adapter.on_buffer_state_update();
  ASSERT_EQ(collector.drain(), 1U);
  EXPECT_EQ(collector.records[2].pending_bytes, 0U);
  EXPECT_EQ(collector.records[2].flags, 0);
  // The MAC was not handed anything by the updater.
  EXPECT_TRUE(mac.updates.empty());
}
