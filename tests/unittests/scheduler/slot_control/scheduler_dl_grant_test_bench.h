// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "tests/test_doubles/scheduler/cell_config_builder_profiles.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/unittests/scheduler/test_utils/indication_generators.h"
#include "tests/unittests/scheduler/test_utils/result_test_helpers.h"
#include "tests/unittests/scheduler/test_utils/scheduler_test_simulator.h"
#include "ocudu/ran/resource_allocation/resource_allocation_frequency.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <gtest/gtest.h>
#include <map>

namespace ocudu {

/// \brief Scheduler of one TDD cell with two UEs of two data radio bearers each, and the slot mailbox of the cell as
/// an external scheduler uses it: delegation of the second bearer, DL grant sets, their outcomes and records.
///
/// The bench acknowledges every HARQ-ACK that the scheduler expects, unless a test asks for negative ones.
class scheduler_dl_grant_test_bench : public scheduler_test_simulator
{
public:
  static constexpr lcid_t   other_lcid = LCID_MIN_DRB;
  static constexpr lcid_t   held_lcid  = uint_to_lcid(5);
  static constexpr uint64_t held_mask  = uint64_t{1} << 5U;

  scheduler_dl_grant_test_bench() : scheduler_dl_grant_test_bench(create_slot_control_plane()) {}

  ~scheduler_dl_grant_test_bench()
  {
    // The simulator runs slots while it stops: its feedback does not reach the members of the bench any more.
    register_uci_handler([](uci_indication&) {});
  }

  rnti_t rnti(unsigned ue) const { return to_rnti(0x4601 + ue); }

  unsigned nof_bwp_rbs() const { return cell_cfg().params.dl_cfg_common.init_dl_bwp.generic_params.crbs.length(); }

  slot_clock_reading now() const
  {
    slot_clock_reading reading;
    EXPECT_TRUE(control->read_clock(reading));
    return reading;
  }

  /// Delegates the held bearer of a UE at the next slot.
  void delegate(unsigned ue, uint32_t watchdog_slots = 0) { change_delegation(ue, held_mask, 0, watchdog_slots); }

  /// Releases the held bearer of a UE at the next slot.
  void release(unsigned ue) { change_delegation(ue, 0, held_mask, 0); }

  /// \brief Builds a grant of the DCI format of the UEs: a run of VRBs, an MCS, and bytes of the held bearer.
  ///
  /// The time domain resource and the antenna ports are those of a grant of the DU for a full DL slot.
  slot_dl_grant
  make_grant(uint8_t grant_id, unsigned ue, unsigned rb_start, unsigned nof_rbs, uint8_t mcs, uint32_t bytes) const
  {
    slot_dl_grant grant{};
    grant.grant_id      = grant_id;
    grant.ue_index      = static_cast<uint16_t>(ue);
    grant.dci_format    = format;
    grant.time_resource = time_resource;
    grant.antenna_ports = antenna_ports;
    grant.mcs           = mcs;
    grant.rv            = 0;
    const unsigned N    = nof_bwp_rbs();
    grant.freq_resource = ra_frequency_type1_get_riv(ra_frequency_type1_configuration{N, rb_start, nof_rbs});
    if (format == slot_dl_grant::format_1_1) {
      unsigned nof_bits = 0;
      while ((1U << nof_bits) < N * (N + 1) / 2) {
        ++nof_bits;
      }
      if (dynamic_allocation) {
        // The most significant bit selects resource allocation type 1.
        grant.freq_resource |= 1U << nof_bits;
        ++nof_bits;
      }
      grant.nof_freq_resource_bits = static_cast<uint8_t>(nof_bits);
    }
    grant.nof_lcs          = 1;
    grant.lcs[0].lcid      = static_cast<uint8_t>(held_lcid);
    grant.lcs[0].nof_bytes = bytes;
    return grant;
  }

  slot_actuation make_set(uint64_t request_id, const std::vector<slot_dl_grant>& grants) const
  {
    slot_actuation actuation;
    actuation.request_id                    = request_id;
    actuation.kind                          = slot_actuation_kind::dl_grant_set;
    actuation.dl_grant_set                  = {};
    actuation.dl_grant_set.nof_grants       = static_cast<uint32_t>(grants.size());
    actuation.dl_grant_set.retx_grace_slots = retx_grace_slots;
    for (size_t i = 0; i != grants.size(); ++i) {
      actuation.dl_grant_set.grants[i] = grants[i];
    }
    return actuation;
  }

  /// Submits a grant set for the slot that the scheduler decides \c lead slot runs from now.
  slot_submit_result submit(uint64_t request_id, unsigned lead, const std::vector<slot_dl_grant>& grants)
  {
    slot_actuation actuation = make_set(request_id, grants);
    actuation.target         = slot_target::after(lead);
    return control->submit(client, actuation);
  }

  /// Smallest number of slot runs, no less than \c min_lead, after which the scheduler decides a full DL slot without
  /// SSB.
  unsigned lead_to_full_dl_slot(unsigned min_lead) const
  {
    return lead_to([this](slot_point slot) { return cell_cfg().is_fully_dl_enabled(slot) and not has_ssb(slot); },
                   min_lead);
  }
  unsigned lead_to_ssb_slot(unsigned min_lead) const
  {
    return lead_to([this](slot_point slot) { return has_ssb(slot); }, min_lead);
  }
  unsigned lead_to_ul_slot(unsigned min_lead) const
  {
    return lead_to([this](slot_point slot) { return not cell_cfg().is_dl_enabled(slot); }, min_lead);
  }

  /// Runs one slot in which the RLC entities report data for the held bearer, and notes the bytes of new
  /// transmissions that the decision gives to each logical channel of each UE.
  void run_loaded_slot()
  {
    for (unsigned ue = 0; ue != (only_ue0 ? 1U : 2U); ++ue) {
      push_dl_buffer_state(dl_buffer_state_indication_message{to_du_ue_index(ue), held_lcid, hold_backlog});
    }
    run_slot();
    slot_bytes.clear();
    for (const auto& grant : last_sched_result()->dl.ue_grants) {
      const unsigned ue = grant.context.ue_index;
      pending_acks.push_back({last_result_slot() + grant.context.k1, ue, grant.pdsch_cfg.harq_id});
      busy_harqs[ue].insert(grant.pdsch_cfg.harq_id);
      if (not grant.pdsch_cfg.codewords[0].new_data) {
        continue;
      }
      for (const auto& lc : grant.tb_list[0].lc_chs_to_sched) {
        if (lc.lcid.is_sdu()) {
          slot_bytes[{ue, lc.lcid.to_lcid()}] += lc.sched_bytes;
          total_bytes[{ue, lc.lcid.to_lcid()}] += lc.sched_bytes;
        }
      }
    }
  }

  /// Bytes of new transmissions of a logical channel of a UE in the last slot.
  unsigned new_bytes(unsigned ue, lcid_t lcid) const
  {
    const auto it = slot_bytes.find({ue, lcid});
    return it != slot_bytes.end() ? it->second : 0;
  }

  /// Bytes of new transmissions of a logical channel of a UE since the bench started.
  unsigned new_bytes_total(unsigned ue, lcid_t lcid) const
  {
    const auto it = total_bytes.find({ue, lcid});
    return it != total_bytes.end() ? it->second : 0;
  }

  /// Number of DL HARQ processes of a UE whose last transmission the bench has not acknowledged positively.
  unsigned nof_busy_dl_harqs(unsigned ue) const
  {
    const auto it = busy_harqs.find(ue);
    return it != busy_harqs.end() ? static_cast<unsigned>(it->second.size()) : 0;
  }

  /// Outcomes of the grant sets that the mailbox reported.
  std::vector<slot_actuation_outcome> poll_outcomes()
  {
    std::vector<slot_actuation_outcome> out(64);
    out.resize(control->poll_outcomes(client, out));
    return out;
  }

  std::vector<slot_lc_control_record> poll_all_records()
  {
    std::vector<slot_lc_control_record> out;
    slot_lc_control_record              records[4];
    for (size_t count = control->poll_lc_control_records(records); count != 0;
         count        = control->poll_lc_control_records(records)) {
      out.insert(out.end(), records, records + count);
    }
    return out;
  }

  /// Records of the slots in which the scheduler had grants.
  std::vector<slot_lc_control_record> poll_grant_records()
  {
    std::vector<slot_lc_control_record> out;
    for (const auto& record : poll_all_records()) {
      if (record.kind == slot_lc_control_record_kind::dl_grant_outcome) {
        out.push_back(record);
      }
    }
    return out;
  }

  std::shared_ptr<slot_control_plane> plane;
  slot_cell_control*                  control = nullptr;
  slot_mailbox_client_id              client  = no_slot_mailbox_client;
  /// Slots after a HARQ-ACK during which the retransmission is left to the external scheduler.
  unsigned retx_grace_slots = 8;
  /// Bytes that the RLC entity of the held bearer reports in every slot.
  unsigned hold_backlog = 100000;
  /// Only the first UE has data.
  bool only_ue0 = false;
  /// The HARQ-ACKs of the first UE are negative.
  bool nack_ue0 = false;
  /// Whether the UEs are configured for interleaved VRB-to-PRB mapping.
  bool ue_has_interleaving = false;

private:
  struct expected_ack {
    slot_point slot;
    unsigned   ue;
    unsigned   harq_id;
  };

  explicit scheduler_dl_grant_test_bench(std::shared_ptr<slot_control_plane> plane_) :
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
    client  = control->open_mailbox_client();
    EXPECT_TRUE(control->open_lc_control_records());

    // The HARQ-ACKs that the bench generates: negative for the first UE when a test asks for it.
    register_uci_handler([this](uci_indication& indication) {
      for (auto& uci : indication.ucis) {
        const bool nack = nack_ue0 and uci.ue_index == to_du_ue_index(0);
        if (nack) {
          if (auto* pucch = std::get_if<uci_indication::uci_pdu::uci_pucch_f0_or_f1_pdu>(&uci.pdu)) {
            std::fill(pucch->harqs.begin(), pucch->harqs.end(), mac_harq_ack_report_status::nack);
          } else if (auto* pucch2 = std::get_if<uci_indication::uci_pdu::uci_pucch_f2_or_f3_or_f4_pdu>(&uci.pdu)) {
            std::fill(pucch2->harqs.begin(), pucch2->harqs.end(), mac_harq_ack_report_status::nack);
          } else if (auto* pusch = std::get_if<uci_indication::uci_pdu::uci_pusch_pdu>(&uci.pdu)) {
            std::fill(pusch->harqs.begin(), pusch->harqs.end(), mac_harq_ack_report_status::nack);
          }
        }
        // The processes whose HARQ-ACK this slot carries are free once it is positive.
        for (auto it = pending_acks.begin(); it != pending_acks.end();) {
          if (it->slot == indication.slot_rx and to_du_ue_index(it->ue) == uci.ue_index) {
            if (not nack) {
              busy_harqs[it->ue].erase(it->harq_id);
            }
            it = pending_acks.erase(it);
          } else {
            ++it;
          }
        }
      }
    });

    for (unsigned ue = 0; ue != 2; ++ue) {
      auto ue_cfg =
          sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, {other_lcid, held_lcid});
      ue_cfg.crnti    = rnti(ue);
      ue_cfg.ue_index = to_du_ue_index(ue);
      add_ue(ue_cfg);
      uci_indication uci;
      uci.slot_rx    = next_slot_rx();
      uci.cell_index = to_du_cell_index(0);
      uci.ucis.resize(1);
      uci.ucis[0].crnti    = ue_cfg.crnti;
      uci.ucis[0].ue_index = ue_cfg.ue_index;
      uci.ucis[0].pdu      = uci_indication::uci_pdu::uci_pucch_f2_or_f3_or_f4_pdu{
               .csi = csi_report_data{.first_tb_wideband_cqi = 15, .valid = true}};
      sched->handle_uci_indication(uci);
    }
    run_slot();

    // Learn from the DU what a grant for a full DL slot looks like for these UEs, and where the SSB lies.
    bool learned = false;
    for (unsigned i = 0; i != 200; ++i) {
      run_loaded_slot();
      if (not last_sched_result()->dl.bc.ssb_info.empty()) {
        if (ssb_slot.valid() and ssb_period == 0) {
          ssb_period = static_cast<unsigned>(last_result_slot() - ssb_slot);
        }
        ssb_slot = last_result_slot();
      }
      const pdcch_dl_information* pdcch = find_ue_dl_pdcch(rnti(0));
      if (learned or pdcch == nullptr or not cell_cfg().is_fully_dl_enabled(last_result_slot())) {
        continue;
      }
      if (pdcch->dci.type() == dci_dl_rnti_config_type::c_rnti_f1_1) {
        const dci_1_1_configuration& dci = pdcch->dci.as_c_rnti_f1_1();
        format                           = slot_dl_grant::format_1_1;
        time_resource                    = static_cast<uint8_t>(dci.time_resource);
        antenna_ports                    = static_cast<uint8_t>(dci.antenna_ports);
        dynamic_allocation               = dci.dynamic_pdsch_res_allocation_type.has_value();
        ue_has_interleaving              = dci.vrb_prb_mapping.has_value();
      } else {
        const dci_1_0_c_rnti_configuration& dci = pdcch->dci.as_c_rnti_f1_0();
        format                                  = slot_dl_grant::format_1_0;
        time_resource                           = static_cast<uint8_t>(dci.time_resource);
      }
      learned = true;
    }
    EXPECT_TRUE(learned) << "The DU never served the first UE in a full DL slot";
    EXPECT_NE(ssb_period, 0U);
    // Let the HARQ processes of the learning phase be acknowledged.
    const unsigned backlog = hold_backlog;
    hold_backlog           = 0;
    for (unsigned i = 0; i != 40; ++i) {
      run_loaded_slot();
    }
    hold_backlog = backlog;
    total_bytes.clear();
    poll_all_records();
  }

  void change_delegation(unsigned ue, uint64_t add, uint64_t release_mask, uint32_t watchdog_slots)
  {
    slot_actuation actuation;
    actuation.request_id                               = 0xde1e0000 + ue;
    actuation.target                                   = slot_target::next();
    actuation.kind                                     = slot_actuation_kind::lc_delegation;
    actuation.lc_delegation                            = {};
    actuation.lc_delegation.nof_ues                    = 1;
    actuation.lc_delegation.watchdog_slots             = watchdog_slots;
    actuation.lc_delegation.ues[0].ue_index            = static_cast<uint16_t>(ue);
    actuation.lc_delegation.ues[0].dl_lcids_to_add     = add;
    actuation.lc_delegation.ues[0].dl_lcids_to_release = release_mask;
    ASSERT_EQ(control->submit(client, actuation).status, slot_submit_status::queued);
    run_loaded_slot();
    const auto outcomes = poll_outcomes();
    ASSERT_FALSE(outcomes.empty());
    EXPECT_EQ(outcomes.back().result, slot_actuation_result::applied);
  }

  bool has_ssb(slot_point slot) const
  {
    return ssb_period != 0 and (slot - ssb_slot) % static_cast<int>(ssb_period) == 0;
  }

  template <typename Predicate>
  unsigned lead_to(Predicate&& predicate, unsigned min_lead) const
  {
    // Slot run n from now decides the slot n - 1 slots after the next one.
    for (unsigned lead = min_lead; lead != min_lead + 400; ++lead) {
      if (predicate(next_slot.without_hyper_sfn() + (lead - 1))) {
        return lead;
      }
    }
    ADD_FAILURE() << "no such slot";
    return min_lead;
  }

  uint8_t    format             = slot_dl_grant::format_1_1;
  uint8_t    time_resource      = 0;
  uint8_t    antenna_ports      = 0;
  bool       dynamic_allocation = false;
  slot_point ssb_slot;
  unsigned   ssb_period = 0;

  std::map<std::pair<unsigned, lcid_t>, unsigned> slot_bytes;
  std::map<std::pair<unsigned, lcid_t>, unsigned> total_bytes;
  std::vector<expected_ack>                       pending_acks;
  std::map<unsigned, std::set<unsigned>>          busy_harqs;
};

} // namespace ocudu
