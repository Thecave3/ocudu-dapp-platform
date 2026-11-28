// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/rlc/rlc_um_entity.h"
#include "tests/test_doubles/pdcp/pdcp_pdu_generator.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/adt/byte_buffer_recycler.h"
#include "ocudu/rlc/rlc_resource_defaults.h"
#include "ocudu/rlc/rlc_window_seg_pool_factory.h"
#include "ocudu/support/executors/inline_task_executor.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <gtest/gtest.h>

using namespace ocudu;

namespace {

/// Neighbours of the RLC entities under test.
class rlc_seam_frame : public rlc_rx_upper_layer_data_notifier,
                       public rlc_tx_upper_layer_data_notifier,
                       public rlc_tx_upper_layer_control_notifier,
                       public rlc_tx_lower_layer_notifier
{
public:
  void on_new_sdu(byte_buffer_chain sdu) override { ++nof_sdus; }
  void on_transmitted_sdu(uint32_t max_tx_pdcp_sn, uint32_t desired_buf_size) override {}
  void on_delivered_sdu(uint32_t max_deliv_pdcp_sn) override {}
  void on_retransmitted_sdu(uint32_t max_retx_pdcp_sn) override {}
  void on_delivered_retransmitted_sdu(uint32_t max_deliv_retx_pdcp_sn) override {}
  void on_protocol_failure(rb_id_t rb_id) override {}
  void on_max_retx(rb_id_t rb_id) override {}
  void on_buffer_state_update(const rlc_buffer_state& bs) override {}

  unsigned nof_sdus = 0;
};

class rlc_seams_test : public ::testing::Test
{
protected:
  rlc_seams_test()
  {
    config.rx.sn_field_length  = rlc_um_sn_size::size12bits;
    config.rx.t_reassembly     = 5;
    config.tx.sn_field_length  = rlc_um_sn_size::size12bits;
    config.tx.pdcp_sn_len      = pdcp_sn_size::size12bits;
    config.tx.queue_size       = 64;
    config.tx.queue_size_bytes = 64 * 1500;
  }

  std::unique_ptr<rlc_um_entity> make_entity()
  {
    return std::make_unique<rlc_um_entity>(gnb_du_id_t::min,
                                           to_du_ue_index(5),
                                           drb_id_t::drb1,
                                           config,
                                           std::chrono::milliseconds(0),
                                           nullptr,
                                           frame,
                                           frame,
                                           frame,
                                           frame,
                                           pcap,
                                           pcell_worker,
                                           ue_worker,
                                           timers,
                                           pool->get_pool_of_type<rlc_rx_um_sdu_info>(),
                                           recycler);
  }

  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      ue_worker.run_pending_tasks();
      pcell_worker.run_pending_tasks();
    }
  }

  /// Moves two SDUs through a transmitting entity into a receiving one.
  void transfer_two_sdus(rlc_um_entity& tx, rlc_um_entity& rx)
  {
    for (uint32_t sn = 0; sn != 2; ++sn) {
      tx.get_tx_upper_layer_data_interface()->handle_sdu(
          test_helpers::create_pdcp_pdu(pdcp_sn_size::size12bits, false, sn, 100, sn), false);
    }
    ue_worker.run_pending_tasks();
    for (unsigned i = 0; i != 2; ++i) {
      std::array<uint8_t, 256> grant;
      size_t                   len = tx.get_tx_lower_layer_interface()->pull_pdu(grant);
      ASSERT_GT(len, 0U);
      byte_buffer pdu = byte_buffer::create(span<const uint8_t>(grant.data(), len)).value();
      rx.get_rx_lower_layer_interface()->handle_pdu(byte_buffer_slice(std::move(pdu)));
    }
    ue_worker.run_pending_tasks();
    pcell_worker.run_pending_tasks();
  }

  rlc_um_config        config;
  timer_manager        timers;
  manual_task_worker   ue_worker{128};
  manual_task_worker   pcell_worker{128};
  inline_task_executor inline_exec;
  byte_buffer_recycler recycler{inline_exec, rlc_pdu_recycler_size, ocudulog::fetch_basic_logger("RLC", false)};
  std::unique_ptr<rlc_drb_rx_window_seg_pool, rlc_pool_deleter> pool =
      make_rlc_drb_rx_window_seg_pool(rlc_drb_rx_window_seg_pool_size, rlc_drb_rx_window_seg_size);
  rlc_seam_frame frame;
  null_rlc_pcap  pcap;
};

} // namespace

// Unarmed seams leave no record.
TEST_F(rlc_seams_test, unarmed_seams_emit_nothing)
{
  auto tx = make_entity();
  auto rx = make_entity();
  transfer_two_sdus(*tx, *rx);
  tick(20);
  EXPECT_EQ(frame.nof_sdus, 2U);

  seams::seam_collector<seams::rlc_dl_record>    dl;
  seams::seam_collector<seams::rlc_ul_record>    ul;
  seams::seam_collector<seams::rlc_event_record> events;
  EXPECT_EQ(dl.drain(), 0U);
  EXPECT_EQ(ul.drain(), 0U);
  EXPECT_EQ(events.drain(), 0U);
}

// Each side of the transmitting entity and the receiving entity report a window when their timers close it, and the
// events report each SDU and PDU, and one record per discard request.
TEST_F(rlc_seams_test, entities_report_their_windows_and_events)
{
  seams::seam_collector<seams::rlc_dl_record>    dl;
  seams::seam_collector<seams::rlc_ul_record>    ul;
  seams::seam_collector<seams::rlc_event_record> events;

  auto tx = make_entity();
  auto rx = make_entity();
  transfer_two_sdus(*tx, *rx);
  ASSERT_EQ(frame.nof_sdus, 2U);
  // A discard request for two SDUs that already left.
  tx->get_tx_upper_layer_data_interface()->discard_sdu(0, 2);
  ue_worker.run_pending_tasks();

  EXPECT_EQ(dl.drain(), 0U);
  tick(seams::l2_summary_window_ms + 1);

  ASSERT_EQ(dl.drain(), 2U);
  const seams::rlc_dl_record* upper = nullptr;
  const seams::rlc_dl_record* lower = nullptr;
  for (const seams::rlc_dl_record& r : dl.records) {
    EXPECT_EQ(r.du_ue_index, 5U);
    EXPECT_EQ(r.rb_id, 1U);
    EXPECT_EQ(r.rb_type, seams::l2_rb_drb);
    EXPECT_EQ(r.mode, seams::l2_mode_um);
    (r.part == seams::rlc_dl_record::part_upper ? upper : lower) = &r;
  }
  ASSERT_NE(upper, nullptr);
  ASSERT_NE(lower, nullptr);
  EXPECT_EQ(upper->nof_sdus, 2U);
  EXPECT_EQ(upper->sdu_bytes, 2U * 100U);
  EXPECT_EQ(upper->nof_discarded_sdus, 0U);
  EXPECT_EQ(upper->nof_discard_failures, 2U);
  EXPECT_EQ(upper->nof_pdus, 0U);
  EXPECT_EQ(lower->nof_sdus, 0U);
  EXPECT_EQ(lower->nof_pdus, 2U);
  EXPECT_EQ(lower->nof_sdus_sent, 2U);
  EXPECT_EQ(lower->pdu_bytes, 2U * 101U);
  uint32_t nof_delays = 0;
  for (uint32_t bucket : lower->delay_hist) {
    nof_delays += bucket;
  }
  EXPECT_EQ(nof_delays, 2U);

  ASSERT_EQ(ul.drain(), 1U);
  EXPECT_EQ(ul.records[0].du_ue_index, 5U);
  EXPECT_EQ(ul.records[0].nof_pdus, 2U);
  EXPECT_EQ(ul.records[0].pdu_bytes, 2U * 101U);
  EXPECT_EQ(ul.records[0].nof_sdus, 2U);
  EXPECT_EQ(ul.records[0].sdu_bytes, 2U * 100U);
  EXPECT_EQ(ul.records[0].nof_lost_pdus, 0U);

  events.drain();
  unsigned nof_sdu = 0, nof_pdu_tx = 0, nof_sent = 0, nof_rx = 0, nof_delivered = 0, nof_discard = 0;
  for (const seams::rlc_event_record& e : events.records) {
    EXPECT_EQ(e.du_ue_index, 5U);
    switch (e.event) {
      case seams::rlc_event_record::event_sdu:
        ++nof_sdu;
        break;
      case seams::rlc_event_record::event_pdu_tx:
        ++nof_pdu_tx;
        EXPECT_EQ(e.flags, seams::rlc_event_record::flag_first_segment | seams::rlc_event_record::flag_last_segment);
        break;
      case seams::rlc_event_record::event_sdu_sent:
        ++nof_sent;
        break;
      case seams::rlc_event_record::event_pdu_rx:
        ++nof_rx;
        EXPECT_EQ(e.direction, seams::rlc_event_record::direction_ul);
        break;
      case seams::rlc_event_record::event_sdu_delivered:
        ++nof_delivered;
        break;
      case seams::rlc_event_record::event_discard:
        ++nof_discard;
        EXPECT_EQ(e.value, 0U);
        break;
      default:
        ADD_FAILURE() << "Unexpected event " << unsigned(e.event);
    }
  }
  EXPECT_EQ(nof_sdu, 2U);
  EXPECT_EQ(nof_pdu_tx, 2U);
  EXPECT_EQ(nof_sent, 2U);
  EXPECT_EQ(nof_rx, 2U);
  EXPECT_EQ(nof_delivered, 2U);
  EXPECT_EQ(nof_discard, 1U);

  // Idle entities emit nothing.
  tick(30);
  EXPECT_EQ(dl.drain(), 0U);
  EXPECT_EQ(ul.drain(), 0U);
}

// The events that an exchange without loss does not raise (drops, discards, retransmissions, status reports, the
// maximum of retransmissions, losses and malformed PDUs) reach the windows and the events of an AM bearer, and
// stopping an entity closes its windows with the flag stopped.
TEST_F(rlc_seams_test, rare_events_reach_the_windows_and_stopping_closes_them)
{
  seams::seam_collector<seams::rlc_dl_record>    dl;
  seams::seam_collector<seams::rlc_ul_record>    ul;
  seams::seam_collector<seams::rlc_event_record> events;

  timer_factory upper_timers{timers, ue_worker};
  timer_factory lower_timers{timers, pcell_worker};
  rlc_tx_seams  tx(to_du_ue_index(3), srb_id_t::srb1, upper_timers, lower_timers);
  rlc_rx_seams  rx(to_du_ue_index(3), srb_id_t::srb1, upper_timers);
  tx.set_mode(seams::l2_mode_am);
  rx.set_mode(seams::l2_mode_am);

  tx.sdu_dropped(7, 50);
  tx.discard(8, 3, 1);
  tx.pdu(4, 60, true, seams::rlc_event_record::flag_last_segment, 2);
  tx.status_tx(5);
  tx.status_rx(9, 2);
  tx.max_retx(4, 8);
  tx.delivered(8);
  rx.control_pdu(4);
  rx.malformed(11);
  rx.lost(6);

  // Stopping closes the windows at once, before their timers.
  tx.stop_upper();
  tx.stop_lower();
  rx.stop();
  ASSERT_EQ(dl.drain(), 2U);
  for (const seams::rlc_dl_record& r : dl.records) {
    EXPECT_EQ(r.du_ue_index, 3U);
    EXPECT_EQ(r.rb_id, 1U);
    EXPECT_EQ(r.rb_type, seams::l2_rb_srb);
    EXPECT_EQ(r.mode, seams::l2_mode_am);
    EXPECT_NE(r.flags & seams::rlc_dl_record::flag_stopped, 0);
    if (r.part == seams::rlc_dl_record::part_upper) {
      EXPECT_EQ(r.nof_sdus, 1U);
      EXPECT_EQ(r.nof_dropped_sdus, 1U);
      EXPECT_EQ(r.sdu_bytes, 50U);
      EXPECT_EQ(r.nof_discarded_sdus, 3U);
      EXPECT_EQ(r.nof_discard_failures, 1U);
    } else {
      EXPECT_EQ(r.nof_pdus, 0U);
      EXPECT_EQ(r.nof_retx_pdus, 1U);
      EXPECT_EQ(r.retx_bytes, 60U);
      EXPECT_EQ(r.pdu_bytes, 65U);
      EXPECT_EQ(r.nof_status_tx, 1U);
      EXPECT_EQ(r.nof_status_rx, 1U);
      EXPECT_EQ(r.nof_max_retx, 1U);
    }
  }
  ASSERT_EQ(ul.drain(), 1U);
  EXPECT_EQ(ul.records[0].rb_type, seams::l2_rb_srb);
  EXPECT_EQ(ul.records[0].nof_control_pdus, 1U);
  EXPECT_EQ(ul.records[0].pdu_bytes, 4U);
  EXPECT_EQ(ul.records[0].nof_malformed_pdus, 1U);
  EXPECT_EQ(ul.records[0].nof_lost_pdus, 1U);
  EXPECT_NE(ul.records[0].flags & seams::rlc_ul_record::flag_stopped, 0);

  events.drain();
  std::vector<std::pair<uint8_t, uint32_t>> seen;
  for (const seams::rlc_event_record& e : events.records) {
    EXPECT_EQ(e.mode, seams::l2_mode_am);
    seen.emplace_back(e.event, e.value);
  }
  using ev = seams::rlc_event_record;
  // The status report sent is counted in the window only.
  const std::vector<std::pair<uint8_t, uint32_t>> expected = {{ev::event_sdu_dropped, 0},
                                                              {ev::event_discard, 3},
                                                              {ev::event_pdu_retx, 2},
                                                              {ev::event_status_rx, 2},
                                                              {ev::event_max_retx, 8},
                                                              {ev::event_delivered, 0},
                                                              {ev::event_malformed, 0},
                                                              {ev::event_pdu_lost, 0}};
  EXPECT_EQ(seen, expected);
  EXPECT_EQ(events.records[2].flags, ev::flag_last_segment);
  EXPECT_EQ(events.records[6].bytes, 11U);
  EXPECT_EQ(events.records[7].sn, 6U);

  // Nothing is left for the timers.
  tick(seams::l2_summary_window_ms + 1);
  EXPECT_EQ(dl.drain(), 0U);
  EXPECT_EQ(ul.drain(), 0U);
}
