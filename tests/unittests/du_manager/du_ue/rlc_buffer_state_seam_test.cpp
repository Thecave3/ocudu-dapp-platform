// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "lib/du/du_high/du_manager/du_ue/du_ue_adapters.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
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
  EXPECT_EQ(collector.records[0].hol_toa_monotonic_ns,
            static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(arrival.time_since_epoch()).count()));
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
