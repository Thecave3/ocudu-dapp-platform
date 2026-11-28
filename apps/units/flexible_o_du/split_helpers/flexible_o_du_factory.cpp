// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "flexible_o_du_factory.h"
#ifdef OCUDU_FLEXIBLE_DU_DAPP
#include "apps/services/dapp/dapp_metrics_json_fanout.h"
#include "apps/services/dapp/dapp_service.h"
#include "ocudu/dapp/abi/v1/memory.h"
#include "ocudu/dapp/e3/management_service.h"
#include "ocudu/phy/upper/channel_processors/pusch/factories.h"
#include "ocudu/ran/band_helper.h"
#include "ocudu/ran/bs_channel_bandwidth.h"
#include "ocudu/ran/subcarrier_spacing.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#endif
#include "apps/helpers/e2/e2_config_translators.h"
#include "apps/helpers/e2/e2_metric_connector_manager.h"
#include "apps/helpers/ntn/ntn_config_update_remote_command.h"
#include "apps/services/worker_manager/worker_manager.h"
#include "apps/units/flexible_o_du/flexible_o_du_commands.h"
#include "apps/units/flexible_o_du/o_du_high/du_high/du_high_config_translators.h"
#include "apps/units/flexible_o_du/o_du_high/o_du_high_unit_factory.h"
#include "apps/units/flexible_o_du/o_du_low/o_du_low_unit_factory.h"
#include "flexible_o_du_impl.h"
#include "metrics/flexible_o_du_metrics_builder.h"
#include "ocudu/adt/format.h"
#include "ocudu/du/du_high/du_high.h"
#include "ocudu/du/du_high/du_high_clock_controller.h"
#include "ocudu/du/du_high/du_slice_policy.h"
#include "ocudu/du/o_du_factory.h"
#include "ocudu/e2/e2_du_metrics_connector.h"
#include "ocudu/e2/e2sm/e2sm_dapp_bridge_relay.h"
#include "ocudu/e2/e2sm/kpm_function_core.h"
#include "ocudu/e2/e2sm/rc_report_function_core.h"
#include "ocudu/fapi_adaptor/mac/mac_fapi_fastpath_adaptor.h"
#include "ocudu/fapi_adaptor/mac/mac_fapi_sector_fastpath_adaptor.h"
#include "ocudu/fapi_adaptor/mac/p5/mac_fapi_p5_sector_fastpath_adaptor.h"
#include "ocudu/fapi_adaptor/mac/p7/mac_fapi_p7_sector_fastpath_adaptor.h"
#include "ocudu/fapi_adaptor/phy/p5/phy_fapi_p5_sector_adaptor.h"
#include "ocudu/fapi_adaptor/phy/p7/phy_fapi_p7_sector_fastpath_adaptor.h"
#include "ocudu/fapi_adaptor/phy/phy_fapi_fastpath_adaptor.h"
#include "ocudu/fapi_adaptor/phy/phy_fapi_sector_fastpath_adaptor.h"
#include "ocudu/instrumentation/seams/seam_drain_worker.h"
#include "ocudu/ntn/ntn_configuration_manager.h"
#include "ocudu/ran/ntn_cell_params.h"
#include "ocudu/ran_functions/llc/llc_service.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <algorithm>
#include <numeric>

using namespace ocudu;

#ifdef OCUDU_FLEXIBLE_DU_DAPP
static app_services::dapp_service_config
derive_dapp_service_config(app_services::dapp_service_config               config,
                           span<const o_du_low_unit_config::du_low_config> low_cells,
                           span<const odu::du_cell_config>                 high_cells,
                           const upper_phy_execution_configuration&        execution,
                           bool                                            pusch_acceleration_enabled,
                           const du_low_unit_expert_upper_phy_config&      expert_phy)
{
  config.cells.clear();
  config.cells.reserve(low_cells.size());
  for (uint32_t cell_id = 0; cell_id != low_cells.size(); ++cell_id) {
    const unsigned nof_slots_per_frame =
        get_nof_slots_per_subframe(low_cells[cell_id].scs_common) * NOF_SUBFRAMES_PER_FRAME;
    app_services::dapp_service_cell_config cell;
    cell.cell_id                    = cell_id;
    cell.nof_uplink_producer_shards = nof_slots_per_frame + 1;
    cell.nof_ul_prbs =
        static_cast<uint16_t>(high_cells[cell_id].ran.ul_cfg_common.init_ul_bwp.generic_params.crbs.length());
    // The RBs that the DU applies the PRB ratios of the slice policies to.
    cell.nof_dl_prbs = static_cast<uint16_t>(
        band_helper::get_n_rbs_from_bw(high_cells[cell_id].ran.dl_carrier.carrier_bw,
                                       high_cells[cell_id].ran.dl_cfg_common.init_dl_bwp.generic_params.scs,
                                       band_helper::get_freq_range(high_cells[cell_id].ran.dl_carrier.band)));
    // The uplink carrier center is the RF placement reported on E3 subscription
    // records; a single-cell RU window is centered on the cell, so the offset is zero.
    cell.rf_center_frequency_hz =
        static_cast<uint64_t>(band_helper::nr_arfcn_to_freq(high_cells[cell_id].ran.ul_carrier.arfcn_f_ref));
    // What the configuration states of the receiver, for the sensing products. The geometry of the array is known
    // only when the operator configured it for the direction-of-arrival estimator.
    cell.pci                   = high_cells[cell_id].ran.pci;
    cell.subcarrier_spacing_hz = scs_to_khz(low_cells[cell_id].scs_common) * 1000U;
    cell.nof_rx_ports          = static_cast<uint16_t>(low_cells[cell_id].nof_rx_antennas);
    if (expert_phy.doa_enabled) {
      cell.array_spacing_wavelengths = expert_phy.doa_antenna_distance_over_wavelength;
      cell.array_cross_polarised     = expert_phy.doa_cross_polarized;
    }
    // The placement of the uplink carrier and the TDD pattern, as the Spectrum compatibility function reports them.
    const auto& ul_frequency  = high_cells[cell_id].ran.ul_cfg_common.freq_info_ul;
    cell.ul_point_a_arfcn     = ul_frequency.absolute_freq_point_a.value();
    cell.ul_offset_to_carrier = ul_frequency.scs_carrier_list.empty()
                                    ? 0
                                    : static_cast<uint16_t>(ul_frequency.scs_carrier_list.front().offset_to_carrier);
    if (low_cells[cell_id].tdd_pattern.has_value()) {
      // Full downlink slots, then the slots that are neither, then full uplink slots.
      const auto pattern = [&cell](const tdd_ul_dl_pattern& item) {
        for (unsigned slot = 0; slot != item.dl_ul_tx_period_nof_slots; ++slot) {
          const bool uplink = slot + item.nof_ul_slots >= item.dl_ul_tx_period_nof_slots;
          cell.tdd_pattern += slot < item.nof_dl_slots ? 'D' : uplink ? 'U' : 'S';
        }
      };
      pattern(low_cells[cell_id].tdd_pattern->pattern1);
      if (low_cells[cell_id].tdd_pattern->pattern2.has_value()) {
        pattern(*low_cells[cell_id].tdd_pattern->pattern2);
      }
    }
    config.cells.push_back(cell);
  }
  config.nof_pusch_lanes = 2 * execution.pusch_executor.max_concurrency;
  // One SRS estimator is created per uplink producer shard (nof_ul_rg plus the pool's
  // default processor), not per executor lane: the upper PHY only inserts a pooling SRS
  // factory when srs_executor.max_concurrency > 1, so at concurrency 1 the dApp
  // decorator is asked for one estimator per shard and a concurrency-sized lane budget
  // is exhausted after the first. Size the lanes by the shard count, and never below
  // executor concurrency.
  const uint32_t max_uplink_producer_shards =
      std::accumulate(config.cells.begin(), config.cells.end(), 0U, [](uint32_t acc, const auto& cell) {
        return std::max(acc, cell.nof_uplink_producer_shards);
      });
  config.nof_srs_lanes = std::max<uint32_t>(execution.srs_executor.max_concurrency, max_uplink_producer_shards);
  // The PRACH detector pool holds one detector per concurrent PRACH worker; without a pool the detections run one at
  // a time.
  config.nof_prach_lanes = std::max<uint32_t>(execution.prach_executor.max_concurrency, 1U);
  // Likewise one PUCCH processor per concurrent PUCCH worker.
  config.nof_pucch_lanes = std::max<uint32_t>(execution.pucch_executor.max_concurrency, 1U);
  config.nof_scheduler_lanes =
      std::accumulate(high_cells.begin(), high_cells.end(), 0U, [](unsigned count, const odu::du_cell_config& cell) {
        return count + cell.rrm_policy_members.size() + 2;
      });
  config.backend_mask = uint64_t{1} << OCUDU_DAPP_BACKEND_HOST_V1;
  if (pusch_acceleration_enabled && is_pusch_demodulator_acceleration_available()) {
    config.backend_mask |= uint64_t{1} << OCUDU_DAPP_BACKEND_CUDA_V1;
  }
  return config;
}
#endif

static fapi::carrier_config generate_carrier_config_tlv(const odu::du_cell_config& du_cell)
{
  const subcarrier_spacing scs_common       = du_cell.ran.dl_cfg_common.init_dl_bwp.generic_params.scs;
  unsigned                 grid_size_bw_prb = band_helper::get_n_rbs_from_bw(
      du_cell.ran.dl_carrier.carrier_bw, scs_common, band_helper::get_freq_range(du_cell.ran.dl_carrier.band));

  fapi::carrier_config fapi_config = {};

  fapi_config.dl_grid_size = grid_size_bw_prb;
  fapi_config.ul_grid_size = grid_size_bw_prb;

  // Number of transmit and receive antenna ports.
  fapi_config.num_tx_ant = du_cell.ran.dl_carrier.nof_ant;
  fapi_config.num_rx_ant = du_cell.ran.ul_carrier.nof_ant;

  return fapi_config;
}

static o_du_low_unit_config generate_o_du_low_config(const du_low_unit_config&            du_low_unit_cfg,
                                                     float                                rx_gain_dB,
                                                     span<const odu::du_cell_config>      cells,
                                                     span<const du_high_unit_cell_config> du_hi_cells)
{
  o_du_low_unit_config odu_low_cfg = {du_low_unit_cfg, {}, {}};

  for (unsigned i = 0, e = cells.size(); i != e; ++i) {
    const auto&              cell       = cells[i];
    const auto&              du_hi_cell = du_hi_cells[i];
    const subcarrier_spacing scs_common = cell.ran.dl_cfg_common.init_dl_bwp.generic_params.scs;

    fapi_adaptor::phy_fapi_p5_sector_fastpath_adaptor_config p5_cfg{.sector_id = i};

    fapi_adaptor::phy_fapi_p7_sector_fastpath_adaptor_config p7_cfg = {
        .sector_id                     = i,
        .nof_slots_request_headroom    = du_low_unit_cfg.expert_phy_cfg.nof_slots_request_headroom,
        .allow_request_on_empty_ul_tti = du_low_unit_cfg.expert_phy_cfg.allow_request_on_empty_uplink_slot,
        .scs                           = scs_common,
        .scs_common                    = scs_common,
        .carrier_cfg                   = generate_carrier_config_tlv(cell),
        .tx_ant_topology               = cell.ran.dl_carrier.topology,
        .prach_cfg                     = *cell.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common,
        .prach_ports                   = du_hi_cell.cell.prach_cfg.ports,
        // The SDR Radio Unit gain is known to this application unit, so it is subtracted from the configured
        // '--dbfs_to_dbm_conversion_factor' here. For Open Fronthaul, the receive gain is applied by the externalis
        // applied (rx_gain_dB is 0).
        .dbfs_to_dbm_conversion_factor = du_low_unit_cfg.power_calibration.dbfs_to_dbm_conversion_factor - rx_gain_dB,
        .db_to_dbfs_conversion_factor  = du_low_unit_cfg.power_calibration.db_to_dbfs_conversion_factor,
        .ntn_k_mac_slots =
            get_ntn_k_mac_slots(cell.ran.ntn_params, cell.ran.dl_cfg_common.init_dl_bwp.generic_params.scs)};

    odu_low_cfg.fapi_cfg.sectors.push_back({.p5_config = p5_cfg, .p7_config = p7_cfg});

    report_error_if_not(cell.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common,
                        "RACH configuration for the cell is not present");

    auto&   du_low_cell    = odu_low_cfg.cells.emplace_back();
    nr_band band           = cell.ran.dl_carrier.band;
    du_low_cell.duplex     = band_helper::get_duplex_mode(band);
    du_low_cell.freq_range = band_helper::get_freq_range(band);
    du_low_cell.bw_rb =
        band_helper::get_n_rbs_from_bw(cell.ran.dl_carrier.carrier_bw, scs_common, du_low_cell.freq_range);
    du_low_cell.nof_rx_antennas = cell.ran.ul_carrier.nof_ant;
    du_low_cell.nof_tx_antennas = cell.ran.dl_carrier.nof_ant;
    du_low_cell.tx_ant_topology = cell.ran.dl_carrier.topology;
    du_low_cell.prach_ports     = du_hi_cell.cell.prach_cfg.ports;
    du_low_cell.scs_common      = scs_common;
    du_low_cell.prach_config_index =
        cell.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common->rach_cfg_generic.prach_config_index;
    du_low_cell.max_puschs_per_slot  = du_hi_cell.cell.pusch_cfg.max_puschs_per_slot;
    du_low_cell.pusch_max_nof_layers = cell.ran.init_bwp.pusch.max_nof_layers;
    du_low_cell.pusch_max_modulation = (du_hi_cell.cell.pusch_cfg.mcs_table == pusch_mcs_table::qam256)
                                           ? modulation_scheme::QAM256
                                           : modulation_scheme::QAM64;
    du_low_cell.tdd_pattern          = cell.ran.tdd_cfg;
    if (du_hi_cell.cell.ntn_cfg && du_hi_cell.cell.ntn_cfg->serving) {
      du_low_cell.ntn_cs_koffset = du_hi_cell.cell.ntn_cfg->serving->cell_specific_koffset;
      du_low_cell.ntn_k_mac      = du_hi_cell.cell.ntn_cfg->serving->k_mac;
    }
  }

  return odu_low_cfg;
}

static flexible_o_du_ru_config generate_o_du_ru_config(span<const odu::du_cell_config> cells,
                                                       unsigned                        max_processing_delay,
                                                       unsigned                        prach_nof_ports,
                                                       const std::string&              ru_dft_processor_type)
{
  flexible_o_du_ru_config out_cfg;
  out_cfg.prach_nof_ports      = prach_nof_ports;
  out_cfg.max_processing_delay = max_processing_delay;
  out_cfg.dft_processor_type   = ru_dft_processor_type;

  for (const auto& cell : cells) {
    auto&                    out_cell   = out_cfg.cells.emplace_back();
    const subcarrier_spacing scs_common = cell.ran.dl_cfg_common.init_dl_bwp.generic_params.scs;
    out_cell.nof_tx_antennas            = cell.ran.dl_carrier.nof_ant;
    out_cell.tx_ant_topology            = cell.ran.dl_carrier.topology;
    out_cell.nof_rx_antennas            = cell.ran.ul_carrier.nof_ant;
    out_cell.scs                        = scs_common;
    out_cell.dl_arfcn                   = cell.ran.dl_carrier.arfcn_f_ref.value();
    out_cell.ul_arfcn                   = cell.ran.ul_carrier.arfcn_f_ref.value();
    out_cell.tdd_config                 = cell.ran.tdd_cfg;
    out_cell.bw                         = cell.ran.dl_carrier.carrier_bw;
    out_cell.freq_range                 = band_helper::get_freq_range(cell.ran.dl_carrier.band);
    out_cell.cp                         = cell.ran.dl_cfg_common.init_dl_bwp.generic_params.cp;
  }

  return out_cfg;
}

o_du_unit flexible_o_du_factory::create_flexible_o_du(const o_du_unit_dependencies& dependencies)
{
  o_du_unit      o_du;
  const unsigned nof_cells  = config.odu_high_cfg.du_high_cfg.config.cells_cfg.size();
  o_du.e2_metric_connectors = std::make_unique<
      e2_metric_connector_manager<e2_du_metrics_connector, e2_du_metrics_notifier, e2_du_metrics_interface>>(nof_cells);

  const du_high_unit_config& du_hi = config.odu_high_cfg.du_high_cfg.config;
  const du_low_unit_config&  du_lo = config.du_low_cfg;

  auto du_cells = generate_du_cell_config(du_hi);

  std::vector<pci_t> pci_cell_mapper;

  for (const auto& cell : du_cells) {
    pci_cell_mapper.push_back(cell.ran.pci);
  }

  std::chrono::nanoseconds symbol_duration(
      static_cast<int64_t>(1e6 / (get_nsymb_per_slot(cyclic_prefix::NORMAL) *
                                  get_nof_slots_per_subframe(du_hi.cells_cfg.front().cell.common_scs))));

  std::vector<std::unique_ptr<app_services::toggle_stdout_metrics_app_command::metrics_subcommand>>
      ru_metrics_subcommands;
  // Create flexible O-DU metrics configuration.
  flexible_o_du_metrics_notifier* flexible_odu_metrics_notifier =
      build_flexible_o_du_metrics_config(o_du.metrics,
                                         ru_metrics_subcommands,
                                         dependencies.remote_metrics_gateway,
                                         config.ru_cfg.config,
                                         std::move(pci_cell_mapper),
                                         symbol_duration);

  // Create flexible O-DU implementation.
  auto du_impl = std::make_unique<flexible_o_du_impl>(nof_cells, flexible_odu_metrics_notifier);

  o_du_low_unit_config odu_low_cfg =
      generate_o_du_low_config(du_lo, config.ru_cfg.rx_gain_dB, du_cells, du_hi.cells_cfg);
  // The Lower Layers Control core serves E2SM-LLC through the E2 agent of the DU and E3SM-LLC through the E3AP
  // endpoint of the dApp service. It reads the slot control plane of the DU scheduler and the seams, which are
  // created here when either interface asks for the function. Without a subscription the scheduler writes no
  // snapshot for it and no seam is armed.
  std::shared_ptr<slot_control_plane>                  slot_control;
  std::shared_ptr<seams::seam_drain_worker>            seam_worker = dependencies.seam_worker;
  std::shared_ptr<llc::llc_service>                    llc_service;
  std::shared_ptr<ran_functions::slice_policy_service> slice_policy;
  std::shared_ptr<du_kpm_function_core>                kpm_core;
  bool                                                 llc_wanted =
      config.odu_high_cfg.e2_cfg.base_cfg.enable_unit_e2 and config.odu_high_cfg.e2_cfg.base_cfg.e2sm_llc_enabled;
  // The KPM core serves E2SM-KPM through the E2 agent of the DU and E3SM-KPM through the E3AP endpoint: one
  // collection of the measurements for both.
  bool kpm_wanted =
      config.odu_high_cfg.e2_cfg.base_cfg.enable_unit_e2 and config.odu_high_cfg.e2_cfg.base_cfg.e2sm_kpm_enabled;
  std::chrono::microseconds seam_poll_period{1000};
  // The core executes controls when an interface that serves the function is given the authority. Each interface
  // then accepts controls only under its own switch. With both, the shorter watchdog and the longer lead hold.
  llc::control_config llc_control;
  if (llc_wanted and config.odu_high_cfg.e2_cfg.base_cfg.e2sm_llc_control_enabled) {
    llc_control.enabled                   = true;
    llc_control.delegation_watchdog_slots = config.odu_high_cfg.e2_cfg.base_cfg.e2sm_llc_delegation_timeout_slots;
    llc_control.minimum_lead_slots        = config.odu_high_cfg.e2_cfg.base_cfg.e2sm_llc_minimum_lead_slots;
  }
#ifdef OCUDU_FLEXIBLE_DU_DAPP
  if (config.dapp and config.dapp->e3ap_sctp) {
    const auto& e3ap = *config.dapp->e3ap_sctp;
    llc_wanted       = llc_wanted or e3ap.llc;
    kpm_wanted       = kpm_wanted or e3ap.kpm;
    seam_poll_period = e3ap.seam_poll_period;
    if (e3ap.llc and e3ap.llc_control) {
      if (llc_control.enabled) {
        // A watchdog of zero never fires: it is the longer one.
        if (e3ap.llc_delegation_timeout_slots != 0) {
          llc_control.delegation_watchdog_slots =
              llc_control.delegation_watchdog_slots == 0
                  ? e3ap.llc_delegation_timeout_slots
                  : std::min(llc_control.delegation_watchdog_slots, e3ap.llc_delegation_timeout_slots);
        }
        llc_control.minimum_lead_slots = std::max(llc_control.minimum_lead_slots, e3ap.llc_minimum_lead_slots);
      } else {
        llc_control.enabled                   = true;
        llc_control.delegation_watchdog_slots = e3ap.llc_delegation_timeout_slots;
        llc_control.minimum_lead_slots        = e3ap.llc_minimum_lead_slots;
      }
    }
  }
#endif
  // The PDCP measurements of KPM and LLC read the seams of the CU-UP, which only a gNB that hosts it has.
  const bool pdcp_seams_wanted = dependencies.co_located_cu_up and (llc_wanted or kpm_wanted);
  // One drain worker serves the process: the one of the application, if it has one.
  if ((llc_wanted or pdcp_seams_wanted) and seam_worker == nullptr) {
    seam_worker = std::make_shared<seams::seam_drain_worker>();
    seam_worker->start(seam_poll_period);
  }
  if (llc_wanted) {
    slot_control = create_slot_control_plane();
    llc::service_config llc_config;
    llc_config.slot_control     = slot_control;
    llc_config.seams            = seam_worker;
    llc_config.control          = llc_control;
    llc_config.co_located_cu_up = dependencies.co_located_cu_up;
    for (unsigned i = 0, e = du_cells.size(); i != e; ++i) {
      llc::cell_config cell;
      cell.cell_index = to_du_cell_index(i);
      cell.scs        = du_cells[i].ran.dl_cfg_common.init_dl_bwp.generic_params.scs;
      cell.plmn       = du_cells[i].nr_cgi.plmn_id.to_bytes();
      cell.nci        = du_cells[i].nr_cgi.nci.value();
      // The slots that the scheduler decides are on the air this many slots later.
      cell.processing_delay_slots = du_lo.expert_phy_cfg.max_processing_delay_slots;
      cell.gps_epoch_offset       = config.ru_cfg.gps_epoch_offset;
      llc_config.cells.push_back(cell);
    }
    llc_service = llc::create_llc_service(std::move(llc_config));
  }
  if (kpm_wanted) {
    // The core measures the PRB usage and counts the transport blocks from the summary of the slot snapshots of the
    // DU scheduler. Without a subscription to those measurements the scheduler writes no snapshot for the core.
    if (slot_control == nullptr) {
      slot_control = create_slot_control_plane();
    }
    kpm_function_core_config kpm_config;
    kpm_config.timers       = timer_factory{dependencies.timer_ctrl.get_timer_manager(),
                                      dependencies.workers.get_du_high_executor_mapper().du_e2_executor()};
    kpm_config.slot_control = slot_control;
    kpm_config.rlc_metrics  = du_hi.metrics.layers_cfg.enable_rlc;
    if (pdcp_seams_wanted) {
      kpm_config.pdcp_seams = seam_worker;
    }
    for (unsigned i = 0, e = du_cells.size(); i != e; ++i) {
      kpm_config.cells.push_back(
          kpm_cell_config{to_du_cell_index(i), du_cells[i].ran.tdd_cfg, du_cells[i].nr_cgi.plmn_id});
    }
    kpm_core = create_du_kpm_function_core(std::move(kpm_config));
  }
#ifdef OCUDU_FLEXIBLE_DU_DAPP
  std::unique_ptr<app_services::dapp_service> dapp_service;
  if (config.dapp) {
    auto dapp_config =
        derive_dapp_service_config(*config.dapp,
                                   odu_low_cfg.cells,
                                   du_cells,
                                   dependencies.workers.get_du_low_executor_mapper().get_upper_phy_execution_config(),
                                   du_lo.expert_phy_cfg.pusch_acceleration_mode != "disabled",
                                   du_lo.expert_phy_cfg);
    dapp_config.ran_control = dependencies.dapp_ran_control;
    // The E3AP endpoint shares the slot control plane of the DU scheduler: slot clock, slot snapshots and the slot
    // mailbox. Without the endpoint the scheduler keeps a private plane and nothing else is created.
    if (dapp_config.e3ap_sctp) {
      if (slot_control == nullptr) {
        slot_control = create_slot_control_plane();
      }
      dapp_config.slot_control = slot_control;
      dapp_config.llc_service  = llc_service;
      // The REPORT services of E2SM-RC: the core of the CU-CP of the application, or one of the O-DU for its E3 agent.
      if (dapp_config.e3ap_sctp->rc_reports) {
        dapp_config.rc_report_core = dependencies.rc_report_core;
        if (dapp_config.rc_report_core == nullptr) {
          if (seam_worker == nullptr) {
            seam_worker = std::make_shared<seams::seam_drain_worker>();
            seam_worker->start(dapp_config.e3ap_sctp->seam_poll_period);
          }
          rc_report_function_core_config rc_config;
          rc_config.seams            = seam_worker;
          rc_config.message_copy     = dapp_config.e3ap_sctp->message_copy;
          dapp_config.rc_report_core = create_rc_report_function_core(std::move(rc_config));
        }
      }
      dapp_config.seam_worker = seam_worker;
      // The slice policy core is shared by RAN function 15 of the endpoint, the E2 agent of the DU and its operator
      // command. The endpoint is the one submitter that needs a lead for its transport.
      ran_functions::slice_policy_config slice_policy_cfg;
      slice_policy_cfg.slot_control  = slot_control;
      slice_policy_cfg.cells         = odu::make_slice_policy_cells(du_cells);
      slice_policy_cfg.e3_authorised = dapp_config.e3ap_sctp->rc_control;
      slice_policy_cfg.minimum_lead_slots =
          dapp_config.e3ap_sctp->rc_control ? dapp_config.e3ap_sctp->rc_minimum_lead_slots : 1;
      std::string detail;
      slice_policy = ran_functions::create_slice_policy_service(std::move(slice_policy_cfg), &detail);
      report_fatal_error_if_not(slice_policy, "Unable to create the slice policy core: {}", detail);
      dapp_config.slice_policy = slice_policy;
      // RAN function 14 of the endpoint is the KPM core of the DU, which runs on the E2 executor of the DU.
      if (dapp_config.e3ap_sctp->kpm) {
        dapp_config.kpm_core = kpm_core;
      }
    }
    auto created = app_services::dapp_service::create(std::move(dapp_config));
    report_fatal_error_if_not(created, "Unable to create dApp service: {}", created.detail);
    dapp_service = std::move(created.service);
  }
#endif
  o_du_low_unit_dependencies odu_low_dependencies = {
      .rg_gateway                 = du_impl->get_upper_ru_dl_rg_adapter(),
      .rx_symbol_request_notifier = du_impl->get_upper_ru_ul_request_adapter(),
      .workers                    = dependencies.workers.get_du_low_executor_mapper(),
      .fapi_p5_executor           = dependencies.workers.get_cmd_line_executor(),
#ifdef OCUDU_FLEXIBLE_DU_DAPP
      .dapp_hooks      = dapp_service ? dapp_service->upper_phy_hooks() : nullptr,
      .phy_diagnostics = dapp_service ? dapp_service->phy_diagnostics() : nullptr
#endif
  };
#ifdef OCUDU_FLEXIBLE_DU_DAPP
  if (dapp_service && dependencies.dapp_metrics_fanout != nullptr) {
    dependencies.dapp_metrics_fanout->bind(dapp_service->metrics_json_sink());
  }
#endif
  o_du_low_unit_factory odu_low_factory(du_lo.hal_config);
  auto                  odu_lo_unit = odu_low_factory.create(odu_low_cfg, odu_low_dependencies);

  std::for_each(odu_lo_unit.metrics.begin(), odu_lo_unit.metrics.end(), [&](auto& e) {
    o_du.metrics.emplace_back(std::move(e));
  });

  o_du_high_unit_dependencies odu_hi_unit_dependencies = {.execution_mapper =
                                                              dependencies.workers.get_du_high_executor_mapper(),
                                                          .f1c_client_handler     = dependencies.f1c_client_handler,
                                                          .f1u_teid_allocator     = dependencies.f1u_teid_allocator,
                                                          .f1u_gw                 = dependencies.f1u_gw,
                                                          .timer_ctrl             = dependencies.timer_ctrl,
                                                          .mac_p                  = dependencies.mac_p,
                                                          .rlc_p                  = dependencies.rlc_p,
                                                          .e2_client_handler      = dependencies.e2_client_handler,
                                                          .e2_metric_connectors   = *(o_du.e2_metric_connectors),
                                                          .du_logger              = dependencies.du_logger,
                                                          .remote_metrics_gateway = dependencies.remote_metrics_gateway,
                                                          .sectors                = {},
                                                          .ntn_doppler_handler    = nullptr};
#ifdef OCUDU_FLEXIBLE_DU_DAPP
  if (dapp_service) {
    // The E2 agents of the node relay between xApps and dApps through the E3AP endpoint of the dApp service.
    odu_hi_unit_dependencies.e2sm_dapp_bridge = dapp_service->e2sm_dapp_bridge();
    if (dependencies.e2sm_dapp_relay != nullptr and dapp_service->e2sm_dapp_bridge() != nullptr) {
      dependencies.e2sm_dapp_relay->attach(dapp_service->e2sm_dapp_bridge());
    }
    odu_hi_unit_dependencies.dapp_hooks = dapp_service->scheduler_hooks();
  }
#endif
  // The readings of the slot clock state where the slot boundaries come from.
  if (slot_control != nullptr) {
    for (unsigned i = 0, e = du_cells.size(); i != e; ++i) {
      if (slot_cell_control* cell = slot_control->cell(to_du_cell_index(i))) {
        cell->set_timing_source(config.ru_cfg.slot_timing);
      }
    }
  }
  // The scheduler of the DU shares the slot control plane with its readers. It keeps a private one when there is none.
  odu_hi_unit_dependencies.slot_control = slot_control;
  odu_hi_unit_dependencies.llc_service  = llc_service;
  odu_hi_unit_dependencies.slice_policy = slice_policy;
  odu_hi_unit_dependencies.kpm_core     = kpm_core;
  // The bulk plane delivers large reports by reference to the Near-RT RICs on the host.
  if (config.odu_high_cfg.e2_cfg.base_cfg.enable_unit_e2 and config.odu_high_cfg.e2_cfg.base_cfg.bulk.enabled) {
#ifdef OCUDU_FLEXIBLE_DU_DAPP
    std::string detail;
    odu_hi_unit_dependencies.bulk_plane =
        create_e2_bulk_plane(generate_e2_bulk_plane_config(config.odu_high_cfg.e2_cfg.base_cfg), &detail);
    report_fatal_error_if_not(odu_hi_unit_dependencies.bulk_plane, "Unable to create the E2 bulk plane: {}", detail);
    fmt::print("E2: bulk plane for co-located Near-RT RICs on data channel {}\n",
               odu_hi_unit_dependencies.bulk_plane->path());
#else
    report_fatal_error("e2.bulk needs a build with the dApp library (ENABLE_DAPP)");
#endif
  }

  // Bridge the NTN configuration manager of the DU-high to the RU, which is created further below. The adapter is
  // owned by the flexible O-DU, so it outlives both.
  odu_hi_unit_dependencies.ntn_doppler_handler = &du_impl->get_ru_doppler_adapter();

  // Adjust the dependencies.
  for (unsigned i = 0, e = du_cells.size(); i != e; ++i) {
    odu::o_du_high_sector_dependencies sector_dependencies = {
        .p5_gateway = odu_lo_unit.o_du_lo->get_phy_fapi_fastpath_adaptor()
                          .get_sector_adaptor(i)
                          .get_p5_sector_adaptor()
                          .get_p5_requests_gateway(),
        .p7_gateway = odu_lo_unit.o_du_lo->get_phy_fapi_fastpath_adaptor()
                          .get_sector_adaptor(i)
                          .get_p7_sector_adaptor()
                          .get_p7_requests_gateway(),
        .p7_last_req_notifier = odu_lo_unit.o_du_lo->get_phy_fapi_fastpath_adaptor()
                                    .get_sector_adaptor(i)
                                    .get_p7_sector_adaptor()
                                    .get_p7_last_request_notifier(),
        .timer_mng          = dependencies.timer_ctrl.get_timer_manager(),
        .fapi_ctrl_executor = dependencies.workers.get_cmd_line_executor(),
        .mac_ctrl_executor  = dependencies.workers.get_du_high_executor_mapper().du_control_executor(),
        .fapi_logger        = dependencies.fapi_logger,
    };

    odu_hi_unit_dependencies.sectors.push_back(sector_dependencies);
  }

  o_du_high_unit odu_hi_unit = make_o_du_high_unit(config.odu_high_cfg, odu_hi_unit_dependencies);

  // Connect the adaptors.
  for (unsigned i = 0, e = du_cells.size(); i != e; ++i) {
    auto& p5_phy_adaptor =
        odu_lo_unit.o_du_lo->get_phy_fapi_fastpath_adaptor().get_sector_adaptor(i).get_p5_sector_adaptor();
    auto& p5_mac_adaptor =
        odu_hi_unit.o_du_hi->get_mac_fapi_fastpath_adaptor().get_sector_adaptor(i).get_p5_sector_fastpath_adaptor();

    p5_phy_adaptor.set_p5_responses_notifier(p5_mac_adaptor.get_p5_responses_notifier());
    p5_phy_adaptor.set_error_indication_notifier(p5_mac_adaptor.get_error_indication_notifier());

    auto& p7_phy_adaptor =
        odu_lo_unit.o_du_lo->get_phy_fapi_fastpath_adaptor().get_sector_adaptor(i).get_p7_sector_adaptor();
    auto& p7_mac_adaptor =
        odu_hi_unit.o_du_hi->get_mac_fapi_fastpath_adaptor().get_sector_adaptor(i).get_p7_sector_adaptor();

    // Connect P7 O-DU low with O-DU high.
    p7_phy_adaptor.set_p7_slot_indication_notifier(p7_mac_adaptor.get_p7_slot_indication_notifier());
    p7_phy_adaptor.set_error_indication_notifier(p7_mac_adaptor.get_error_indication_notifier());
    p7_phy_adaptor.set_p7_indications_notifier(p7_mac_adaptor.get_p7_indications_notifier());
  }

  std::for_each(odu_hi_unit.metrics.begin(), odu_hi_unit.metrics.end(), [&](auto& e) {
    o_du.metrics.emplace_back(std::move(e));
  });

  // Manage commands.
  o_du.commands = std::move(odu_hi_unit.commands);

  odu::o_du_dependencies odu_dependencies;
  odu_dependencies.odu_hi           = std::move(odu_hi_unit.o_du_hi);
  odu_dependencies.odu_lo           = std::move(odu_lo_unit.o_du_lo);
  odu_dependencies.metrics_notifier = &du_impl->get_o_du_metrics_notifier();

  auto odu_instance = make_o_du(std::move(odu_dependencies));
  report_error_if_not(odu_instance, "Invalid Distributed Unit");

  flexible_o_du_ru_config       ru_config = generate_o_du_ru_config(du_cells,
                                                              du_lo.expert_phy_cfg.max_processing_delay_slots,
                                                              du_hi.cells_cfg.front().cell.prach_cfg.ports.size(),
                                                              du_lo.expert_phy_cfg.dft_processor_type);
  flexible_o_du_ru_dependencies ru_dependencies{dependencies.workers,
                                                du_impl->get_upper_ru_ul_adapter(),
                                                du_impl->get_upper_ru_timing_adapter(),
                                                du_impl->get_upper_ru_error_adapter()};

  std::unique_ptr<radio_unit> ru = create_radio_unit(ru_config, ru_dependencies);

  ocudu_assert(ru, "Invalid Radio Unit");

#ifdef OCUDU_FLEXIBLE_DU_DAPP
  // Describe the served cells and hand the RU gain controller to the E3 RAN
  // control authority so cell info and gain actions are answerable over E3.
  if (dependencies.dapp_ran_control) {
    std::vector<dapp::e3::cell_descriptor> descriptors;
    for (unsigned cell_index = 0; cell_index != du_cells.size() && cell_index != du_hi.cells_cfg.size(); ++cell_index) {
      const auto&               unit = du_hi.cells_cfg[cell_index].cell;
      const auto&               du   = du_cells[cell_index];
      dapp::e3::cell_descriptor cell;
      cell.cell_id          = static_cast<uint16_t>(cell_index);
      cell.pci              = static_cast<uint16_t>(unit.pci);
      cell.plmn             = unit.plmn;
      cell.tac              = static_cast<uint32_t>(unit.tac);
      cell.nr_cell_identity = du.nr_cgi.nci.value();
      cell.band             = static_cast<uint16_t>(du.ran.dl_carrier.band);
      cell.dl_arfcn         = du.ran.dl_carrier.arfcn_f_ref.value();
      cell.ul_arfcn         = du.ran.ul_carrier.arfcn_f_ref.value();
      cell.dl_center_hz     = static_cast<uint64_t>(band_helper::nr_arfcn_to_freq(du.ran.dl_carrier.arfcn_f_ref));
      cell.ul_center_hz     = static_cast<uint64_t>(band_helper::nr_arfcn_to_freq(du.ran.ul_carrier.arfcn_f_ref));
      cell.bandwidth_mhz    = static_cast<uint16_t>(bs_channel_bandwidth_to_MHz(du.ran.dl_carrier.carrier_bw));
      cell.nof_prbs         = static_cast<uint16_t>(du.ran.ul_cfg_common.init_ul_bwp.generic_params.crbs.length());
      cell.scs_khz          = static_cast<uint16_t>(scs_to_khz(unit.common_scs));
      cell.nof_tx_antennas  = static_cast<uint8_t>(unit.nof_antennas_dl);
      cell.nof_rx_antennas  = static_cast<uint8_t>(unit.nof_antennas_ul);
      cell.barred           = du.cell_barred;
      if (du.ran.tdd_cfg) {
        const auto& pattern = du.ran.tdd_cfg->pattern1;
        cell.tdd            = dapp::e3::cell_tdd_pattern{static_cast<uint16_t>(pattern.dl_ul_tx_period_nof_slots),
                                              static_cast<uint8_t>(pattern.nof_dl_slots),
                                              static_cast<uint8_t>(pattern.nof_dl_symbols),
                                              static_cast<uint8_t>(pattern.nof_ul_slots),
                                              static_cast<uint8_t>(pattern.nof_ul_symbols)};
      }
      if (du.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common) {
        const auto& rach = *du.ran.ul_cfg_common.init_ul_bwp.rach_cfg_common;
        cell.prach       = dapp::e3::cell_prach_config{rach.rach_cfg_generic.prach_config_index,
                                                 rach.prach_root_seq_index,
                                                 rach.rach_cfg_generic.zero_correlation_zone_config,
                                                 rach.total_nof_ra_preambles,
                                                 rach.rach_cfg_generic.msg1_frequency_start};
      }
      cell.rx_gain_db = config.ru_cfg.rx_gain_dB;
      if (config.ru_cfg.srate_MHz) {
        cell.sample_rate_hz = static_cast<uint64_t>(*config.ru_cfg.srate_MHz * 1e6);
      }
      descriptors.push_back(std::move(cell));
    }
    dependencies.dapp_ran_control->set_cells(std::move(descriptors));
    dependencies.dapp_ran_control->attach_ru_gain_controller(ru->get_controller().get_gain_controller());
  }
#endif

  // Add RU metrics subcommands.
  for (auto& subcmd : ru_metrics_subcommands) {
    o_du.commands.cmdline.metrics_subcommands.emplace_back(std::move(subcmd));
  }

  // Add RU command-line commands.
  o_du.commands.cmdline.commands.push_back(std::make_unique<change_log_level_app_command>());

  // Create the RU gain commands.
  if (auto* controller = ru->get_controller().get_gain_controller()) {
    o_du.commands.cmdline.commands.push_back(std::make_unique<tx_gain_app_command>(*controller));
    o_du.commands.cmdline.commands.push_back(std::make_unique<rx_gain_app_command>(*controller));
  }

  // Create the RU CFO command.
  if (auto* controller = ru->get_controller().get_cfo_controller()) {
    o_du.commands.cmdline.commands.push_back(std::make_unique<cfo_app_command>(*controller));
  }

  // Create the RU transmit time offset command.
  if (auto* controller = ru->get_controller().get_tx_time_offset_controller()) {
    o_du.commands.cmdline.commands.push_back(std::make_unique<tx_time_offset_app_command>(*controller));
  }

  // The DU-high creates the NTN configuration manager only when at least one NTN cell is configured.
  if (auto* ntn_manager = odu_instance->get_o_du_high().get_du_high().get_ntn_configuration_manager();
      ntn_manager != nullptr) {
    o_du.commands.remote.push_back(std::make_unique<ocudu_ntn::ntn_config_update_remote_command>(*ntn_manager));
  }

  // Configure the RU and DU in the dynamic DU.
#ifdef OCUDU_FLEXIBLE_DU_DAPP
  if (dapp_service) {
    du_impl->add_dapp_service(std::move(dapp_service));
  }
#endif
  du_impl->add_ru(std::move(ru));
  du_impl->add_du(std::move(odu_instance));

  o_du.unit = std::move(du_impl);

  announce_du_high_cells(du_hi);

  return o_du;
}
