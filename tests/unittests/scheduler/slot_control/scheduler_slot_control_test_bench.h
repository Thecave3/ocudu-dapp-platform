// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "tests/test_doubles/scheduler/cell_config_builder_profiles.h"
#include "tests/test_doubles/scheduler/scheduler_config_helper.h"
#include "tests/unittests/scheduler/test_utils/scheduler_test_simulator.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <gtest/gtest.h>

namespace ocudu {

/// Scheduler of one TDD cell with two configured slices, driven through a shared slot control plane.
class scheduler_slot_control_test_bench : public scheduler_test_simulator
{
public:
  static constexpr unsigned slice1_min_rbs = 10;
  static constexpr unsigned slice1_max_rbs = 20;

  static s_nssai_t get_nssai(unsigned sst, unsigned sd)
  {
    return s_nssai_t{slice_service_type{static_cast<uint8_t>(sst)}, slice_differentiator::create(sd).value()};
  }

  static rrm_policy_member get_rrm_policy(unsigned sst, unsigned sd)
  {
    return rrm_policy_member{plmn_identity::test_value(), get_nssai(sst, sd)};
  }

  explicit scheduler_slot_control_test_bench(std::optional<slot_point> start_slot = std::nullopt) :
    scheduler_slot_control_test_bench(create_slot_control_plane(), start_slot)
  {
  }

  /// Adds a UE with one DRB in the given slice and reports a high CQI for it.
  rnti_t add_slice_ue(const s_nssai_t& nssai)
  {
    auto ue_cfg = sched_config_helper::create_default_sched_ue_creation_request(cell_cfg().params, {LCID_MIN_DRB});
    auto it     = std::find_if(ue_cfg.cfg.lc_config_list->begin(), ue_cfg.cfg.lc_config_list->end(), [](const auto& l) {
      return l.lcid == LCID_MIN_DRB;
    });
    it->rrm_policy.s_nssai = nssai;
    ue_cfg.crnti           = to_rnti(0x4601 + ue_count);
    ue_cfg.ue_index        = to_du_ue_index(ue_count);
    scheduler_test_simulator::add_ue(ue_cfg);

    uci_indication uci;
    uci.slot_rx    = next_slot_rx();
    uci.cell_index = to_du_cell_index(0);
    uci.ucis.resize(1);
    uci.ucis[0].crnti    = ue_cfg.crnti;
    uci.ucis[0].ue_index = ue_cfg.ue_index;
    uci.ucis[0].pdu      = uci_indication::uci_pdu::uci_pucch_f2_or_f3_or_f4_pdu{
             .csi = csi_report_data{.first_tb_wideband_cqi = 15, .valid = true}};
    sched->handle_uci_indication(uci);

    ++ue_count;
    return ue_cfg.crnti;
  }

  std::shared_ptr<slot_control_plane> plane;
  /// Slot control of the only cell.
  slot_cell_control* control  = nullptr;
  unsigned           ue_count = 0;

private:
  scheduler_slot_control_test_bench(std::shared_ptr<slot_control_plane> plane_, std::optional<slot_point> start_slot) :
    scheduler_test_simulator(scheduler_test_sim_config{.tx_rx_delay  = 4,
                                                       .max_scs      = subcarrier_spacing::kHz30,
                                                       .start_slot   = start_slot,
                                                       .slot_control = plane_}),
    plane(std::move(plane_))
  {
    cell_config_builder_params builder_params = cell_config_builder_profiles::create(duplex_mode::TDD);
    auto sched_cell_cfg_req = sched_config_helper::make_default_sched_cell_configuration_request(builder_params);
    sched_cell_cfg_req.rrm_policy_members = {
        slice_rrm_policy_config{get_rrm_policy(1, 1), {slice1_min_rbs, slice1_max_rbs}},
        slice_rrm_policy_config{get_rrm_policy(1, 2), {0, MAX_NOF_PRBS}}};
    add_cell(sched_cell_cfg_req);
    control = plane->cell(to_du_cell_index(0));
  }
};

} // namespace ocudu
