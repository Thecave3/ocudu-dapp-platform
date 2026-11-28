// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "lib/pdcp/pdcp_entity_rx.h"
#include "lib/pdcp/pdcp_entity_tx.h"
#include "tests/unittests/instrumentation/seam_test_helpers.h"
#include "ocudu/rohc/rohc_factory.h"
#include "ocudu/support/executors/inline_task_executor.h"
#include "ocudu/support/executors/manual_task_worker.h"
#include <gtest/gtest.h>

using namespace ocudu;

namespace {

/// Lower layer of the transmitting entity and upper layer of the receiving entity.
class pdcp_seam_frame : public pdcp_tx_lower_notifier,
                        public pdcp_tx_upper_control_notifier,
                        public pdcp_rx_upper_data_notifier,
                        public pdcp_rx_upper_control_notifier
{
public:
  void on_new_pdu(byte_buffer pdu, bool is_retx) override { pdus.push_back(std::move(pdu)); }
  void on_discard_pdu(uint32_t pdcp_sn) override { discards.push_back(pdcp_sn); }
  void on_max_count_reached() override {}
  void on_protocol_failure() override {}
  void on_integrity_failure() override {}
  void on_resume_required() override {}
  void on_new_sdu(byte_buffer sdu, bool integrity_verified) override { sdus.push_back(std::move(sdu)); }

  std::vector<byte_buffer> pdus;
  std::vector<uint32_t>    discards;
  std::vector<byte_buffer> sdus;
};

byte_buffer make_sdu(unsigned len)
{
  byte_buffer buf;
  for (unsigned i = 0; i != len; ++i) {
    EXPECT_TRUE(buf.append(static_cast<uint8_t>(i)));
  }
  return buf;
}

security::sec_128_as_config null_security()
{
  security::sec_128_as_config sec_cfg = {};
  sec_cfg.domain                      = security::sec_domain::up;
  sec_cfg.integ_algo                  = security::integrity_algorithm::nia0;
  sec_cfg.cipher_algo                 = security::ciphering_algorithm::nea0;
  return sec_cfg;
}

class pdcp_seams_test : public ::testing::Test
{
protected:
  void tick(unsigned nof_ms)
  {
    for (unsigned i = 0; i != nof_ms; ++i) {
      timers.tick();
      worker.run_pending_tasks();
    }
  }

  std::unique_ptr<pdcp_entity_tx> make_tx(pdcp_rlc_mode mode, pdcp_discard_timer discard_timer)
  {
    pdcp_tx_config cfg         = {};
    cfg.rb_type                = pdcp_rb_type::drb;
    cfg.rlc_mode               = mode;
    cfg.sn_size                = pdcp_sn_size::size18bits;
    cfg.direction              = pdcp_security_direction::downlink;
    cfg.discard_timer          = discard_timer;
    cfg.status_report_required = false;
    auto tx                    = std::make_unique<pdcp_entity_tx>(
        7, drb_id_t::drb2, cfg, frame, frame, timer_factory{timers, worker}, worker, crypto, 1, *rohc, metrics);
    tx->configure_security(null_security(), security::integrity_enabled::off, security::ciphering_enabled::off);
    tx->handle_desired_buffer_size_notification(100000);
    return tx;
  }

  std::unique_ptr<pdcp_entity_rx> make_rx()
  {
    pdcp_rx_config cfg        = {};
    cfg.rb_type               = pdcp_rb_type::drb;
    cfg.rlc_mode              = pdcp_rlc_mode::um;
    cfg.sn_size               = pdcp_sn_size::size18bits;
    cfg.direction             = pdcp_security_direction::downlink;
    cfg.out_of_order_delivery = false;
    cfg.t_reordering          = pdcp_t_reordering::ms20;
    auto rx                   = std::make_unique<pdcp_entity_rx>(
        7, drb_id_t::drb2, cfg, frame, frame, timer_factory{timers, worker}, worker, crypto, 1, *rohc, metrics);
    rx->configure_security(null_security(), security::integrity_enabled::off, security::ciphering_enabled::off);
    return rx;
  }

  timer_manager                       timers{64};
  manual_task_worker                  worker{128};
  inline_task_executor                crypto;
  pdcp_seam_frame                     frame;
  std::unique_ptr<rohc::rohc_factory> rohc = rohc::create_rohc_factory();
  pdcp_metrics_aggregator             metrics{7, drb_id_t::drb2, timer_duration{0}, nullptr, worker};
};

} // namespace

// Unarmed seams leave no record.
TEST_F(pdcp_seams_test, unarmed_seams_emit_nothing)
{
  auto tx = make_tx(pdcp_rlc_mode::um, pdcp_discard_timer::ms50);
  tx->handle_sdu(make_sdu(100));
  worker.run_pending_tasks();
  tick(20);
  ASSERT_EQ(frame.pdus.size(), 1U);

  seams::seam_collector<seams::pdcp_dl_record>    summary;
  seams::seam_collector<seams::pdcp_event_record> events;
  EXPECT_EQ(summary.drain(), 0U);
  EXPECT_EQ(events.drain(), 0U);
}

// The summary of a window counts the SDUs, the PDUs and their delay, and reports the TX window when the timer closes
// it. The events report each SDU, PDU and notification, and one record for the discards of one expiry.
TEST_F(pdcp_seams_test, transmitting_entity_reports_its_windows_and_events)
{
  seams::seam_collector<seams::pdcp_dl_record>    summary;
  seams::seam_collector<seams::pdcp_event_record> events;

  auto tx = make_tx(pdcp_rlc_mode::um, pdcp_discard_timer::ms50);
  for (unsigned i = 0; i != 3; ++i) {
    tx->handle_sdu(make_sdu(100));
  }
  worker.run_pending_tasks();
  ASSERT_EQ(frame.pdus.size(), 3U);
  // The lower layer transmitted the first two PDUs.
  tx->handle_transmit_notification(1);

  // Nothing is emitted before the window closes.
  EXPECT_EQ(summary.drain(), 0U);
  tick(seams::l2_summary_window_ms + 1);
  ASSERT_EQ(summary.drain(), 1U);
  const seams::pdcp_dl_record& r = summary.records[0];
  EXPECT_EQ(r.ue_index, 7U);
  EXPECT_EQ(r.rb_id, 2U);
  EXPECT_EQ(r.rb_type, seams::l2_rb_drb);
  EXPECT_EQ(r.mode, seams::l2_mode_um);
  EXPECT_EQ(r.discard_timer_ms, 50U);
  EXPECT_EQ(r.nof_sdus, 3U);
  EXPECT_EQ(r.sdu_bytes, 300U);
  EXPECT_EQ(r.nof_pdus, 3U);
  EXPECT_EQ(r.nof_retx_pdus, 0U);
  EXPECT_EQ(r.pdu_bytes, 3U * 103U);
  EXPECT_EQ(r.nof_dropped_sdus, 0U);
  EXPECT_EQ(r.nof_discarded_sdus, 0U);
  uint32_t nof_delays = 0;
  for (uint32_t bucket : r.delay_hist) {
    nof_delays += bucket;
  }
  EXPECT_EQ(nof_delays, 3U);
  EXPECT_LE(r.delay_sum_ns / 1000, 3ULL * r.delay_max_us + 3);
  EXPECT_GT(r.window_us, 0U);
  // One SDU awaits its transmission.
  EXPECT_EQ(r.buffer_sdus, 1U);
  EXPECT_EQ(r.buffer_bytes, 100U);
  EXPECT_TRUE(r.flags & seams::pdcp_dl_record::flag_hol_valid);
  EXPECT_NE(r.hol_toa_ns, 0U);

  ASSERT_EQ(events.drain(), 7U);
  std::vector<seams::pdcp_event_record> sdus;
  std::vector<seams::pdcp_event_record> pdus;
  for (unsigned i = 0; i != 6; ++i) {
    EXPECT_EQ(events.records[i].direction, seams::pdcp_event_record::direction_dl);
    (events.records[i].event == seams::pdcp_event_record::event_sdu ? sdus : pdus).push_back(events.records[i]);
  }
  ASSERT_EQ(sdus.size(), 3U);
  ASSERT_EQ(pdus.size(), 3U);
  for (unsigned i = 0; i != 3; ++i) {
    EXPECT_EQ(sdus[i].count, i);
    EXPECT_EQ(sdus[i].bytes, 100U);
    EXPECT_EQ(pdus[i].event, seams::pdcp_event_record::event_pdu_tx);
    EXPECT_EQ(pdus[i].count, i);
    EXPECT_EQ(pdus[i].bytes, 103U);
  }
  EXPECT_EQ(events.records[6].event, seams::pdcp_event_record::event_tx_notified);
  EXPECT_EQ(events.records[6].count, 1U);

  // The discard timer of the last SDU expires: one discard event and a window that reports an empty TX window.
  tick(50);
  ASSERT_EQ(frame.discards.size(), 1U);
  ASSERT_EQ(events.drain(), 1U);
  EXPECT_EQ(events.records[7].event, seams::pdcp_event_record::event_discard);
  EXPECT_EQ(events.records[7].count, 2U);
  EXPECT_EQ(events.records[7].value, 1U);
  EXPECT_EQ(events.records[7].bytes, 100U);
  // The age of the SDU is wall-clock time, which the simulated timers do not advance.
  EXPECT_LT(events.records[7].delay_us, 1000000U);
  ASSERT_EQ(summary.drain(), 1U);
  EXPECT_EQ(summary.records[1].nof_discarded_sdus, 1U);
  EXPECT_EQ(summary.records[1].discarded_bytes, 100U);
  EXPECT_EQ(summary.records[1].nof_sdus, 0U);
  EXPECT_EQ(summary.records[1].buffer_sdus, 0U);
  EXPECT_FALSE(summary.records[1].flags & seams::pdcp_dl_record::flag_hol_valid);

  // An idle entity emits nothing.
  tick(30);
  EXPECT_EQ(summary.drain(), 0U);
}

// SDUs dropped before transmission are counted and reported with their cause; the last window of a stopped entity is
// emitted at once.
TEST_F(pdcp_seams_test, drops_and_stop_are_reported)
{
  seams::seam_collector<seams::pdcp_dl_record>    summary;
  seams::seam_collector<seams::pdcp_event_record> events;

  auto tx = make_tx(pdcp_rlc_mode::am, pdcp_discard_timer::infinity);
  tx->handle_desired_buffer_size_notification(0);
  tx->handle_sdu(make_sdu(40));
  worker.run_pending_tasks();
  EXPECT_TRUE(frame.pdus.empty());
  ASSERT_EQ(events.drain(), 2U);
  EXPECT_EQ(events.records[0].event, seams::pdcp_event_record::event_sdu);
  EXPECT_EQ(events.records[1].event, seams::pdcp_event_record::event_sdu_dropped);
  EXPECT_EQ(events.records[1].value, seams::pdcp_event_record::drop_window_full);

  tx->stop();
  ASSERT_EQ(summary.drain(), 1U);
  EXPECT_EQ(summary.records[0].nof_sdus, 1U);
  EXPECT_EQ(summary.records[0].nof_dropped_sdus, 1U);
  EXPECT_EQ(summary.records[0].mode, seams::l2_mode_am);
  EXPECT_EQ(summary.records[0].discard_timer_ms, seams::pdcp_dl_record::no_discard_timer);
  EXPECT_TRUE(summary.records[0].flags & seams::pdcp_dl_record::flag_stopped);
}

// The receiving entity counts PDUs and delivered SDUs, and the COUNTs that t-Reordering skips.
TEST_F(pdcp_seams_test, receiving_entity_reports_deliveries_and_losses)
{
  // Make three PDUs with the transmitting entity, without seams.
  auto tx = make_tx(pdcp_rlc_mode::um, pdcp_discard_timer::infinity);
  for (unsigned i = 0; i != 3; ++i) {
    tx->handle_sdu(make_sdu(60));
  }
  worker.run_pending_tasks();
  ASSERT_EQ(frame.pdus.size(), 3U);

  seams::seam_collector<seams::pdcp_ul_record>    summary;
  seams::seam_collector<seams::pdcp_event_record> events;
  auto                                            rx = make_rx();

  // The second PDU is lost.
  rx->handle_pdu(byte_buffer_chain::create(std::move(frame.pdus[0])).value());
  rx->handle_pdu(byte_buffer_chain::create(std::move(frame.pdus[2])).value());
  worker.run_pending_tasks();
  ASSERT_EQ(frame.sdus.size(), 1U);
  tick(40);
  ASSERT_EQ(frame.sdus.size(), 2U);

  ASSERT_GE(summary.drain(), 1U);
  seams::pdcp_ul_record total = {};
  for (const seams::pdcp_ul_record& r : summary.records) {
    EXPECT_EQ(r.ue_index, 7U);
    EXPECT_EQ(r.rb_id, 2U);
    total.nof_pdus += r.nof_pdus;
    total.nof_sdus += r.nof_sdus;
    total.sdu_bytes += r.sdu_bytes;
    total.nof_lost_pdus += r.nof_lost_pdus;
    total.nof_reordering_timeouts += r.nof_reordering_timeouts;
  }
  EXPECT_EQ(total.nof_pdus, 2U);
  EXPECT_EQ(total.nof_sdus, 2U);
  EXPECT_EQ(total.sdu_bytes, 120U);
  EXPECT_EQ(total.nof_lost_pdus, 1U);
  EXPECT_EQ(total.nof_reordering_timeouts, 1U);

  events.drain();
  std::vector<uint8_t> kinds;
  for (const seams::pdcp_event_record& e : events.records) {
    EXPECT_EQ(e.direction, seams::pdcp_event_record::direction_ul);
    kinds.push_back(e.event);
  }
  const std::vector<uint8_t> expected = {seams::pdcp_event_record::event_pdu_rx,
                                         seams::pdcp_event_record::event_sdu_delivered,
                                         seams::pdcp_event_record::event_pdu_rx,
                                         seams::pdcp_event_record::event_sdu_delivered,
                                         seams::pdcp_event_record::event_reordering_timeout};
  EXPECT_EQ(kinds, expected);
  EXPECT_EQ(events.records.back().value, 1U);
  EXPECT_EQ(events.records.back().count, 3U);
}
