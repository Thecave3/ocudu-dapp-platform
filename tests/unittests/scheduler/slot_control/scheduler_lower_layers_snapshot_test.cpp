// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "tests/test_doubles/scheduler/cell_config_builder_profiles.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/unittests/scheduler/test_utils/scheduler_test_simulator.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <gtest/gtest.h>
#include "ocudu/ran/qos/five_qi_qos_mapping.h"
#include <array>
#include <map>

using namespace ocudu;

namespace {

/// Numbers of HARQ-ACK reports that the test handed to the scheduler for one UE.
struct feedback_count {
  uint32_t acks  = 0;
  uint32_t nacks = 0;
  uint32_t dtxs  = 0;
};

/// Scheduler of one TDD cell that answers every UCI grant, with a scripted HARQ-ACK value per report.
class scheduler_lower_layers_snapshot_test : public scheduler_test_simulator, public ::testing::Test
{
protected:
  scheduler_lower_layers_snapshot_test() : scheduler_lower_layers_snapshot_test(create_slot_control_plane()) {}

  explicit scheduler_lower_layers_snapshot_test(std::shared_ptr<slot_control_plane> plane_) :
    scheduler_test_simulator(scheduler_test_sim_config{.tx_rx_delay  = 4,
                                                       .max_scs      = subcarrier_spacing::kHz30,
                                                       .auto_uci     = true,
                                                       .auto_crc     = true,
                                                       .slot_control = plane_}),
    plane(std::move(plane_))
  {
    cell_config_builder_params builder_params = cell_config_builder_profiles::create(duplex_mode::TDD);
    add_cell(sched_config_helper::make_default_sched_cell_configuration_request(builder_params));
    control = plane->cell(to_du_cell_index(0));

    // Every HARQ-ACK bit of a UCI takes the value that the test currently scripts.
    register_uci_handler([this](uci_indication& ind) {
      for (auto& uci : ind.ucis) {
        const auto script = [this, &uci](auto& harqs) {
          for (auto& harq : harqs) {
            harq = scripted;
            ++sent[uci.ue_index][static_cast<unsigned>(scripted)];
          }
        };
        if (auto* f0f1 = std::get_if<uci_indication::uci_pdu::uci_pucch_f0_or_f1_pdu>(&uci.pdu)) {
          script(f0f1->harqs);
        } else if (auto* f2 = std::get_if<uci_indication::uci_pdu::uci_pucch_f2_or_f3_or_f4_pdu>(&uci.pdu)) {
          script(f2->harqs);
        } else if (auto* pusch = std::get_if<uci_indication::uci_pdu::uci_pusch_pdu>(&uci.pdu)) {
          script(pusch->harqs);
        }
      }
    });
  }

  ~scheduler_lower_layers_snapshot_test() override
  {
    // The simulator runs slots while it stops: its feedback does not reach the members of the test any more.
    register_uci_handler([](uci_indication&) {});
  }

  /// Adds a UE with the given DRBs. LCID 4 has the QoS of 5QI 9 and the other DRBs that of 5QI 1.
  rnti_t add_ue_with_drbs(std::initializer_list<lcid_t> drbs)
  {
    auto ue_cfg     = sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, drbs);
    ue_cfg.crnti    = to_rnti(0x4601 + ue_count);
    ue_cfg.ue_index = to_du_ue_index(ue_count);
    for (auto& lc : *ue_cfg.cfg.lc_config_list) {
      if (not is_srb(lc.lcid)) {
        lc.qos.emplace();
        lc.qos->qos = *get_5qi_to_qos_characteristics_mapping(uint_to_five_qi(lc.lcid == LCID_MIN_DRB ? 9 : 1));
        pdb_ms[lc.lcid] = lc.qos->qos.packet_delay_budget_ms;
      }
    }
    add_ue(ue_cfg);
    ++ue_count;
    return ue_cfg.crnti;
  }

  const slot_lower_layers_ue* find_ue(uint16_t ue_index) const
  {
    for (unsigned i = 0; i != snapshot->nof_ues; ++i) {
      if (snapshot->ues[i].ue_index == ue_index) {
        return &snapshot->ues[i];
      }
    }
    return nullptr;
  }

  const slot_lower_layers_lc* find_lc(const slot_lower_layers_ue& ue, lcid_t lcid) const
  {
    for (unsigned i = 0; i != ue.nof_lcs; ++i) {
      if (snapshot->lcs[ue.first_lc + i].lcid == lcid) {
        return &snapshot->lcs[ue.first_lc + i];
      }
    }
    return nullptr;
  }

  /// Count of a slot within the hyper frame cycle.
  static uint64_t slot_index(const slot_time& slot) { return to_slot_point_extended(slot).count(); }

  std::shared_ptr<slot_control_plane>                               plane;
  slot_cell_control*                                                control  = nullptr;
  unsigned                                                          ue_count = 0;
  /// Value that the test gives to the HARQ-ACK bits, and the numbers of bits that it sent with each value.
  mac_harq_ack_report_status                       scripted = mac_harq_ack_report_status::ack;
  std::map<du_ue_index_t, std::array<uint32_t, 3>> sent;
  std::map<lcid_t, unsigned>                                        pdb_ms;
  std::unique_ptr<slot_lower_layers_snapshot> snapshot = std::make_unique<slot_lower_layers_snapshot>();
};

TEST_F(scheduler_lower_layers_snapshot_test, no_snapshot_is_written_without_a_period)
{
  add_ue_with_drbs({LCID_MIN_DRB});
  for (unsigned i = 0; i != 40; ++i) {
    run_slot();
  }
  EXPECT_EQ(control->nof_lower_layers_snapshots(), 0U);
  EXPECT_FALSE(control->read_lower_layers_snapshot(1, *snapshot));
}

TEST_F(scheduler_lower_layers_snapshot_test, snapshots_follow_the_period_on_the_slot_grid)
{
  add_ue_with_drbs({LCID_MIN_DRB});
  for (const uint32_t period : {1U, 4U, 20U, 7U}) {
    const uint64_t before = control->nof_lower_layers_snapshots();
    ASSERT_TRUE(control->set_lower_layers_snapshot_period(period));
    unsigned nof_due = 0;
    for (unsigned i = 0; i != 100; ++i) {
      run_slot();
      slot_clock_reading now;
      ASSERT_TRUE(control->read_clock(now));
      const uint64_t published = control->nof_lower_layers_snapshots();
      if (slot_index(now.slot) % period == 0) {
        ++nof_due;
        ASSERT_EQ(published, before + nof_due);
        ASSERT_TRUE(control->read_lower_layers_snapshot(published, *snapshot));
        EXPECT_EQ(snapshot->clock.slot, now.slot);
        EXPECT_EQ(snapshot->clock.slot_count, now.slot_count);
        EXPECT_EQ(snapshot->clock.monotonic_ns, now.monotonic_ns);
        EXPECT_EQ(snapshot->cell_index, 0U);
        EXPECT_EQ(snapshot->flags, 0U);
      } else {
        ASSERT_EQ(published, before + nof_due);
      }
    }
    EXPECT_GE(nof_due, 100U / period - 1);
  }

  // Without a period the scheduler writes no more, and the last snapshots stay readable.
  ASSERT_TRUE(control->set_lower_layers_snapshot_period(0));
  const uint64_t published = control->nof_lower_layers_snapshots();
  for (unsigned i = 0; i != 50; ++i) {
    run_slot();
  }
  EXPECT_EQ(control->nof_lower_layers_snapshots(), published);
  EXPECT_TRUE(control->read_lower_layers_snapshot(published, *snapshot));
  EXPECT_FALSE(control->read_lower_layers_snapshot(published + 1, *snapshot));
  EXPECT_FALSE(control->read_lower_layers_snapshot(0, *snapshot));
  // The cell keeps its last snapshots only.
  EXPECT_TRUE(control->read_lower_layers_snapshot(published - SLOT_LOWER_LAYERS_HISTORY + 1, *snapshot));
  EXPECT_FALSE(control->read_lower_layers_snapshot(published - SLOT_LOWER_LAYERS_HISTORY, *snapshot));
}

TEST_F(scheduler_lower_layers_snapshot_test, snapshot_lists_the_logical_channels_of_every_ue)
{
  const rnti_t rnti0 = add_ue_with_drbs({LCID_MIN_DRB});
  const rnti_t rnti1 = add_ue_with_drbs({LCID_MIN_DRB, uint_to_lcid(5)});
  ASSERT_TRUE(control->set_lower_layers_snapshot_period(1));

  // Nothing is buffered: every logical channel is listed with no pending byte and no head-of-line age.
  run_slot();
  ASSERT_TRUE(control->read_lower_layers_snapshot(control->nof_lower_layers_snapshots(), *snapshot));
  ASSERT_EQ(snapshot->nof_ues, 2U);
  const slot_lower_layers_ue* ue0 = find_ue(0);
  const slot_lower_layers_ue* ue1 = find_ue(1);
  ASSERT_NE(ue0, nullptr);
  ASSERT_NE(ue1, nullptr);
  EXPECT_EQ(ue0->rnti, static_cast<uint16_t>(rnti0));
  EXPECT_EQ(ue1->rnti, static_cast<uint16_t>(rnti1));
  ASSERT_NE(find_lc(*ue0, LCID_MIN_DRB), nullptr);
  ASSERT_NE(find_lc(*ue1, LCID_MIN_DRB), nullptr);
  ASSERT_NE(find_lc(*ue1, uint_to_lcid(5)), nullptr);
  EXPECT_EQ(find_lc(*ue0, uint_to_lcid(5)), nullptr);
  // The signalling radio bearers are listed without a packet delay budget.
  ASSERT_NE(find_lc(*ue0, LCID_SRB1), nullptr);
  EXPECT_EQ(find_lc(*ue0, LCID_SRB1)->flags & slot_lower_layers_lc::flag_pdb_valid, 0);
  for (unsigned i = 0; i != snapshot->nof_lcs; ++i) {
    EXPECT_EQ(snapshot->lcs[i].flags & slot_lower_layers_lc::flag_hol_age_valid, 0);
  }
  const slot_lower_layers_lc* drb = find_lc(*ue1, uint_to_lcid(5));
  EXPECT_NE(drb->flags & slot_lower_layers_lc::flag_pdb_valid, 0);
  EXPECT_EQ(drb->pdb_ms, pdb_ms.at(uint_to_lcid(5)));
  EXPECT_EQ(drb->pending_bytes, 0U);
  EXPECT_EQ(ue0->first_lc + ue0->nof_lcs + ue1->nof_lcs, snapshot->nof_lcs);

  // A buffer status with the arrival of its head-of-line packet, six slots before the slot of the report.
  slot_clock_reading now;
  ASSERT_TRUE(control->read_clock(now));
  const slot_point arrival = to_slot_point_extended(now.slot).without_hyper_sfn() - 5;
  push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), uint_to_lcid(5), 3000000, arrival});
  run_slot();
  ASSERT_TRUE(control->read_lower_layers_snapshot(control->nof_lower_layers_snapshots(), *snapshot));
  ue1 = find_ue(1);
  ASSERT_NE(ue1, nullptr);
  drb = find_lc(*ue1, uint_to_lcid(5));
  ASSERT_NE(drb, nullptr);
  EXPECT_GT(drb->pending_bytes, 2000000U);
  ASSERT_NE(drb->flags & slot_lower_layers_lc::flag_hol_age_valid, 0);
  EXPECT_EQ(drb->hol_age_slots, 6U);
  // The other logical channels have nothing pending.
  EXPECT_EQ(find_lc(*ue1, LCID_MIN_DRB)->pending_bytes, 0U);
  EXPECT_EQ(find_lc(*find_ue(0), LCID_MIN_DRB)->pending_bytes, 0U);

  // The age grows by one per slot while the buffer status stands.
  run_slot();
  ASSERT_TRUE(control->read_lower_layers_snapshot(control->nof_lower_layers_snapshots(), *snapshot));
  drb = find_lc(*find_ue(1), uint_to_lcid(5));
  EXPECT_EQ(drb->hol_age_slots, 7U);

}

TEST_F(scheduler_lower_layers_snapshot_test, harq_counters_are_the_reports_that_the_scheduler_was_handed)
{
  add_ue_with_drbs({LCID_MIN_DRB});
  add_ue_with_drbs({LCID_MIN_DRB});
  ASSERT_TRUE(control->set_lower_layers_snapshot_period(1));

  const auto counters = [this](unsigned ue_index) {
    EXPECT_TRUE(control->read_lower_layers_snapshot(control->nof_lower_layers_snapshots(), *snapshot));
    const slot_lower_layers_ue* ue = find_ue(ue_index);
    EXPECT_NE(ue, nullptr);
    std::array<uint32_t, 3> out{};
    if (ue != nullptr) {
      out[static_cast<unsigned>(mac_harq_ack_report_status::ack)]  = ue->dl_harq_acks;
      out[static_cast<unsigned>(mac_harq_ack_report_status::nack)] = ue->dl_harq_nacks;
      out[static_cast<unsigned>(mac_harq_ack_report_status::dtx)]  = ue->dl_harq_dtxs;
    }
    return out;
  };

  // Phases in which every report is positive, then negative, then not detected. Each phase ends with slots without
  // new data, in which the HARQ processes complete, so that the scheduler has counted every report of the phase.
  std::array<std::array<uint32_t, 3>, 2> before{};
  for (const mac_harq_ack_report_status phase : {mac_harq_ack_report_status::ack,
                                                 mac_harq_ack_report_status::nack,
                                                 mac_harq_ack_report_status::dtx,
                                                 mac_harq_ack_report_status::ack}) {
    const auto sent_before = sent;
    scripted               = phase;
    for (unsigned n = 0; n != 150; ++n) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 20000});
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), LCID_MIN_DRB, 20000});
      run_slot();
    }
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(0), LCID_MIN_DRB, 0});
    push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(1), LCID_MIN_DRB, 0});
    for (unsigned n = 0; n != 200; ++n) {
      run_slot();
    }
    const auto sent_in_phase = sent;
    for (unsigned ue_index = 0; ue_index != 2; ++ue_index) {
      const auto after = counters(ue_index);
      for (unsigned value = 0; value != 3; ++value) {
        const uint32_t nof_sent = sent_in_phase.at(to_du_ue_index(ue_index))[value] -
                                  (sent_before.count(to_du_ue_index(ue_index)) != 0
                                       ? sent_before.at(to_du_ue_index(ue_index))[value]
                                       : 0);
        EXPECT_EQ(after[value] - before[ue_index][value], nof_sent)
            << "ue=" << ue_index << " value=" << value << " phase=" << static_cast<unsigned>(phase);
        if (value == static_cast<unsigned>(phase)) {
          EXPECT_GT(nof_sent, 5U);
        }
      }
      before[ue_index] = after;
    }
  }
}

} // namespace
