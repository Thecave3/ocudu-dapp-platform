// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "cell_scheduler.h"
#include <algorithm>

using namespace ocudu;

cell_scheduler::cell_scheduler(const scheduler_expert_config&                  sched_cfg,
                               const sched_cell_configuration_request_message& msg,
                               const cell_configuration&                       cell_cfg_,
                               ue_scheduler&                                   ue_sched_,
                               slot_cell_control_impl&                         slot_ctrl_) :
  cell_cfg(cell_cfg_),
  res_grid(cell_cfg),
  event_logger(cell_cfg.cell_index, cell_cfg.params.pci),
  metrics(cell_cfg, msg.metrics),
  result_logger(sched_cfg.log_broadcast_messages, cell_cfg.params.pci),
  cell_tracer(schedtrace::create_cell_tracer(cell_cfg)),
  logger(ocudulog::fetch_basic_logger("SCHED")),
  ssb_sch(cell_cfg),
  pdcch_sch(cell_cfg),
  si_sch(cell_cfg, pdcch_sch, msg),
  csi_sch(cell_cfg),
  prs_sch(cell_cfg),
  pucch_alloc(cell_cfg, sched_cfg.ue.max_pucchs_per_slot, sched_cfg.ue.max_ul_grants_per_slot),
  uci_alloc(cell_cfg, pucch_alloc),
  ra_ue_repo(cell_cfg, logger),
  ue_cell_db(cell_cfg, &metrics),
  ra_sch(cell_cfg, pdcch_sch, pucch_alloc, uci_alloc, ra_ue_repo, ue_cell_db, event_logger, metrics),
  prach_sch(cell_cfg),
  // The SRS allocator is only used if srs_prohibit_time is set.
  srs_alloc(cell_cfg, sched_cfg.ue.srs_prohibit_time),
  srs_sch(cell_cfg, ue_cell_db),
  uci_sch(cell_cfg, uci_alloc, ue_cell_db),
  uci_sel(uci_timeout_fwd,
          uci_indication_selector::DEFAULT_ACK_TIMEOUT_SLOTS,
          MAX_PUCCH_PDUS_PER_SLOT,
          cell_cfg.max_nof_ue_contexts,
          sched_cfg.ue.pucch_sinr_threshold_dB),
  pg_sch(cell_cfg, pdcch_sch),
  // Note: Created before the event manager, which dispatches to the handler that it owns.
  ue_sched(ue_sched_.add_cell(ue_cell_scheduler_creation_request{msg.cell_index,
                                                                 &pdcch_sch,
                                                                 &pucch_alloc,
                                                                 &uci_alloc,
                                                                 &srs_alloc,
                                                                 &srs_sch,
                                                                 &uci_sch,
                                                                 &res_grid,
                                                                 &metrics,
                                                                 &event_logger,
                                                                 &ra_ue_repo,
                                                                 &ue_cell_db,
                                                                 &slot_ctrl_})),
  ev_mng(cell_cfg,
         res_grid,
         ue_cell_db,
         si_sch,
         pg_sch,
         ra_sch,
         srs_sch,
         ue_sched->get_event_handler(),
         ra_ue_repo,
         uci_sel,
         metrics,
         event_logger,
         *cell_tracer,
         logger),
  slot_ctrl(slot_ctrl_)
{
  // The event manager consumes the UCI timeouts detected by the UCI indication handler.
  uci_timeout_fwd.connect(ev_mng);

  // The submitters of sensing actuations need the distance between the decision of an uplink grant and its slot on
  // the air: k2 plus the NTN offset of the cell. The time-domain lists of the UEs are generated with the k2 values of
  // the list of the cell.
  unsigned max_k2 = 0;
  if (cell_cfg.params.ul_cfg_common.init_ul_bwp.pusch_cfg_common.has_value()) {
    for (const pusch_time_domain_resource_allocation& td_res :
         cell_cfg.params.ul_cfg_common.init_ul_bwp.pusch_cfg_common->pusch_td_alloc_list) {
      max_k2 = std::max<unsigned>(max_k2, td_res.k2);
    }
  }
  slot_ctrl.set_ul_grant_lead_slots(max_k2 + cell_cfg.ntn_ul_alloc_delay_slots());
}

void cell_scheduler::handle_pws_si_update_request(const pws_si_scheduling_update_request& msg)
{
  ev_mng.handle_pws_si_update_request(msg);
}

void cell_scheduler::handle_si_update_request(const si_scheduling_update_request& msg)
{
  ev_mng.handle_si_update_request(msg);
}

void cell_scheduler::handle_slice_reconfiguration_request(const du_cell_slice_reconfig_request& slice_reconf_req)
{
  // The reconfiguration reaches the scheduler thread through the slot mailbox, as every slot-targeted control does.
  static_assert(MAX_SLICE_RECONF_POLICIES <= MAX_SLICE_ALLOCATION_ENTRIES,
                "A slice reconfiguration request does not fit a slice allocation actuation");
  slot_actuation actuation;
  actuation.kind                    = slot_actuation_kind::slice_allocation;
  slice_allocation_actuation& alloc = actuation.slice_allocation;
  for (const auto& policy : slice_reconf_req.policies_to_modify) {
    slice_allocation_entry& entry = alloc.slices[alloc.nof_slices++];
    entry.plmn_bcd                = policy.rrc_member.plmn_id.to_bcd();
    entry.sd =
        policy.rrc_member.s_nssai.sd.is_set() ? policy.rrc_member.s_nssai.sd.value() : slice_allocation_entry::no_sd;
    entry.sst     = policy.rrc_member.s_nssai.sst.value();
    entry.ded_rbs = static_cast<uint16_t>(policy.rbs.dedicated());
    entry.min_rbs = static_cast<uint16_t>(policy.rbs.min());
    entry.max_rbs = static_cast<uint16_t>(policy.rbs.max());
  }

  slot_mailbox_client_id client = no_slot_mailbox_client;
  if (slice_reconf_req.slot_control.has_value()) {
    actuation.target     = slice_reconf_req.slot_control->target;
    actuation.request_id = slice_reconf_req.slot_control->request_id;
    client               = slice_reconf_req.slot_control->mailbox_client;
  }
  const slot_submit_result result = slot_ctrl.submit(client, actuation);
  if (result.status != slot_submit_status::queued) {
    logger.warning("cell={}: Discarding slice reconfiguration. Cause: {}",
                   cell_cfg.cell_index,
                   result.status == slot_submit_status::target_slot_missed
                       ? "the target slot is too close or has passed"
                   : result.status == slot_submit_status::mailbox_full ? "the slot mailbox is full"
                                                                       : "the request is invalid");
    // The refusal is reported from the scheduler thread of the cell, which is the one that writes the outcomes.
    slot_ctrl.report_refused(client, actuation, result);
  }
}

slot_actuation_result cell_scheduler::apply(const slot_actuation& actuation) noexcept
{
  switch (actuation.kind) {
    case slot_actuation_kind::slice_allocation: {
      const slice_allocation_actuation& alloc       = actuation.slice_allocation;
      const unsigned                    nof_applied = ue_sched->get_event_handler().apply_slice_allocation(alloc);
      event_logger.enqueue(scheduler_event_logger::slice_reconfiguration_event{cell_cfg.cell_index});
      return nof_applied == alloc.nof_slices ? slot_actuation_result::applied
                                             : slot_actuation_result::applied_partially;
    }
    case slot_actuation_kind::lc_delegation: {
      const lc_delegation_actuation& delegation = actuation.lc_delegation;
      const bool                     applied    = ue_sched->get_event_handler().apply_lc_delegation(
          delegation, slot_ctrl.current_slot().without_hyper_sfn(), actuation.validity_slots);
      // A delegated channel is served by its external scheduler alone: leave a trace of who holds what.
      logger.info("cell={}: Delegation of DL logical channels for {} UEs {}{}",
                  cell_cfg.cell_index,
                  delegation.nof_ues,
                  applied ? "applied" : "refused: it names a UE or a channel that cannot be delegated",
                  applied and delegation.release_others != 0 ? ", other UEs released" : "");
      return applied ? slot_actuation_result::applied : slot_actuation_result::discarded;
    }
    case slot_actuation_kind::quiet_window:
    case slot_actuation_kind::sensing_schedule:
      // The slot control of the cell keeps the sensing state itself; the scheduler policy reads it there.
      break;
    case slot_actuation_kind::dl_grant_set:
      // The slot control keeps the grants by slot and hands them over with apply_dl_grants().
      break;
  }
  return slot_actuation_result::applied_partially;
}

void cell_scheduler::apply_dl_grants(const slot_dl_grant_batch& batch) noexcept
{
  ue_sched->set_external_dl_grants(batch, slot_ctrl.current_slot().without_hyper_sfn());
}

void cell_scheduler::capture(slot_actuation_kind kind, slot_actuation& baseline) noexcept
{
  baseline      = slot_actuation{};
  baseline.kind = kind;
  switch (kind) {
    case slot_actuation_kind::slice_allocation:
      ue_sched->capture_slice_allocation(baseline.slice_allocation);
      break;
    case slot_actuation_kind::lc_delegation:
      // The scheduler keeps the validity of a delegation with its channels: there is no state to restore.
    case slot_actuation_kind::quiet_window:
    case slot_actuation_kind::sensing_schedule:
    case slot_actuation_kind::dl_grant_set:
      break;
  }
}

void cell_scheduler::handle_crc_indication(const ul_crc_indication& crc_ind)
{
  // The cell event manager selects the CRCs of the RA procedure and those of the UEs of this cell.
  ev_mng.handle_crc_indication(crc_ind);
}

sched_slot_result_reader cell_scheduler::run_slot(slot_point_extended sl_tx_ext)
{
  // Mark the start of the slot.
  slot_point sl_tx         = sl_tx_ext.without_hyper_sfn();
  auto       slot_start_tp = std::chrono::steady_clock::now();

  // Publish the slot clock of the cell and apply the controls that target this slot.
  slot_ctrl.on_slot_start(sl_tx_ext, slot_start_tp, *this);

  // If there are skipped slots, handle them. Otherwise, the cell grid and cached results are not correctly cleared.
  if (OCUDU_LIKELY(res_grid.slot_tx().valid())) {
    while (OCUDU_UNLIKELY(res_grid.slot_tx() + 1 != sl_tx)) {
      const slot_point skipped_slot = res_grid.slot_tx() + 1;
      logger.info("cell={}: Detected skipped slot={}.", cell_cfg.cell_index, skipped_slot);

      // Account for the skipped slot in the metrics.
      metrics.handle_skipped_slot(sl_tx_ext - static_cast<uint32_t>(sl_tx - skipped_slot));

      reset_resource_grid(skipped_slot);
    }
  } else {
    if (OCUDU_UNLIKELY(not active)) {
      // Implicitly activate cell on slot_indication.
      start();
    }
  }

  // > Start with clearing old allocations from the grid.
  reset_resource_grid(sl_tx);

  // > Process the events pending for this cell.
  ev_mng.run_slot(sl_tx);

  // > SSB scheduling.
  ssb_sch.run_slot(res_grid, sl_tx);

  // > Schedule CSI-RS.
  csi_sch.run_slot(res_grid[0]);

  // > Schedule DL-PRS.
  prs_sch.run_slot(res_grid);

  // > Schedule SIB1 and SI-message signalling.
  si_sch.run_slot(res_grid, sl_tx_ext.hyper_sfn());

  // > Schedule PRACH PDUs.
  prach_sch.run_slot(res_grid);

  // > Schedule RARs and Msg3.
  ra_sch.run_slot(res_grid);

  // > Schedule Paging.
  pg_sch.run_slot(res_grid, sl_tx_ext.hyper_sfn());

  // > Schedule the periodic UCI (SR and CSI) before any UL grant.
  uci_sch.run_slot(res_grid);

  // > Schedule the periodic SRS before any UE grant.
  srs_sch.run_slot(res_grid);

  // > Schedule UE DL and UL data.
  ue_sched->run_slot(sl_tx);

  // > Update the UCI indication handler with the UCI grants of the finished slot.
  const auto slot_result = res_grid[0].result_reader();
  uci_sel.handle_result(sl_tx, slot_result);

  // > Mark stop of the slot processing
  auto slot_stop_tp = std::chrono::steady_clock::now();
  auto slot_dur     = std::chrono::duration_cast<std::chrono::microseconds>(slot_stop_tp - slot_start_tp);

  // > Log processed events.
  event_logger.log();

  // > Log the scheduler results.
  result_logger.on_scheduler_result(slot_result, slot_dur);
  cell_tracer->on_scheduler_result(sl_tx, slot_result, slot_dur);

  // > Push the scheduler results to the metrics handler.
  metrics.push_result(sl_tx_ext, slot_result, slot_dur);

  // > Publish the snapshot of the slot if it has a reader.
  if (OCUDU_UNLIKELY(slot_ctrl.snapshot_armed())) {
    write_slot_snapshot(sl_tx, slot_result, slot_start_tp, slot_stop_tp);
  }

  // > Publish the lower layers snapshot of the slot if it is due.
  if (slot_ctrl.lower_layers_snapshot_due()) {
    write_lower_layers_snapshot(sl_tx, slot_start_tp);
  }

  return slot_result;
}

/// Counts the transport blocks of a PDSCH in the header of a snapshot: one per codeword.
static void count_snapshot_tbs(slot_snapshot& snapshot, const pdsch_information& pdsch)
{
  for (const pdsch_codeword& cw : pdsch.codewords) {
    ++snapshot.nof_dl_tbs;
    snapshot.nof_dl_new_tbs += cw.new_data ? 1 : 0;
  }
}

/// Counts the transport block of a PUSCH in the header of a snapshot.
static void count_snapshot_tbs(slot_snapshot& snapshot, const pusch_information& pusch)
{
  ++snapshot.nof_ul_tbs;
  snapshot.nof_ul_new_tbs += pusch.new_data ? 1 : 0;
}

/// Returns the number of RBs of a VRB allocation.
static uint16_t nof_snapshot_rbs(const vrb_alloc& rbs)
{
  return static_cast<uint16_t>(rbs.is_type1() ? rbs.type1().length() : rbs.type0().count());
}

/// Counts the RBs and the layers of a PDSCH or a PUSCH in the header of a snapshot.
static void count_snapshot_layers(slot_snapshot& snapshot, bool is_dl, uint16_t nof_rbs, unsigned nof_layers)
{
  const uint8_t layers = static_cast<uint8_t>(nof_layers);
  if (is_dl) {
    snapshot.dl_rbs_used += nof_rbs;
    snapshot.dl_layer_rbs += static_cast<uint32_t>(nof_rbs) * layers;
    snapshot.dl_max_layers = std::max(snapshot.dl_max_layers, layers);
  } else {
    snapshot.ul_rbs_used += nof_rbs;
    snapshot.ul_layer_rbs += static_cast<uint32_t>(nof_rbs) * layers;
    snapshot.ul_max_layers = std::max(snapshot.ul_max_layers, layers);
  }
}

/// Converts a VRB allocation into the plain-data form of a snapshot grant.
static void fill_snapshot_rbs(slot_snapshot_grant& out, const vrb_alloc& rbs)
{
  if (rbs.is_type1()) {
    out.rb_start = static_cast<uint16_t>(rbs.type1().start());
    out.nof_rbs  = static_cast<uint16_t>(rbs.type1().length());
    return;
  }
  const int first = rbs.type0().find_lowest();
  out.rb_start    = static_cast<uint16_t>(first < 0 ? 0 : first);
  out.nof_rbs     = static_cast<uint16_t>(rbs.type0().count());
  out.flags |= slot_snapshot_grant::flag_non_contiguous;
}

void cell_scheduler::write_lower_layers_snapshot(slot_point sl_tx, std::chrono::steady_clock::time_point slot_start_tp)
{
  slot_lower_layers_snapshot& snapshot = slot_ctrl.begin_lower_layers_snapshot();
  snapshot.clock.slot                  = to_slot_time(slot_ctrl.current_slot());
  snapshot.clock.slot_count            = slot_ctrl.current_slot_count();
  snapshot.clock.monotonic_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(slot_start_tp.time_since_epoch()).count();
  snapshot.cell_index = static_cast<uint16_t>(cell_cfg.cell_index);
  ue_sched->fill_lower_layers_snapshot(sl_tx, snapshot);
  slot_ctrl.commit_lower_layers_snapshot();
}

void cell_scheduler::write_slot_snapshot(slot_point                            sl_tx,
                                         const sched_slot_result_reader&       slot_result,
                                         std::chrono::steady_clock::time_point slot_start_tp,
                                         std::chrono::steady_clock::time_point slot_stop_tp)
{
  slot_snapshot& snapshot   = slot_ctrl.begin_snapshot();
  snapshot.clock.slot       = to_slot_time(slot_ctrl.current_slot());
  snapshot.clock.slot_count = slot_ctrl.current_slot_count();
  snapshot.clock.monotonic_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(slot_start_tp.time_since_epoch()).count();
  snapshot.decision_ns =
      static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(slot_stop_tp - slot_start_tp).count());
  snapshot.cell_index      = static_cast<uint16_t>(cell_cfg.cell_index);
  snapshot.cell_nof_dl_rbs = static_cast<uint16_t>(cell_cfg.nof_dl_prbs);
  snapshot.cell_nof_ul_rbs = static_cast<uint16_t>(cell_cfg.nof_ul_prbs);
  snapshot.detail          = slot_ctrl.snapshot_detail();

  if (snapshot.detail == slot_snapshot_detail::summary) {
    // The readers need the RBs in use and no list: no grant, slice or UE is written.
    for (const dl_msg_alloc& grant : slot_result.dl().ue_grants()) {
      count_snapshot_layers(snapshot, true, nof_snapshot_rbs(grant.pdsch_cfg.rbs), grant.pdsch_cfg.nof_layers);
      count_snapshot_tbs(snapshot, grant.pdsch_cfg);
    }
    for (const ul_sched_info& grant : slot_result.ul().puschs()) {
      count_snapshot_layers(snapshot, false, nof_snapshot_rbs(grant.pusch_cfg.rbs), grant.pusch_cfg.nof_layers);
      count_snapshot_tbs(snapshot, grant.pusch_cfg);
    }
    slot_ctrl.commit_snapshot();
    return;
  }

  for (const dl_msg_alloc& grant : slot_result.dl().ue_grants()) {
    count_snapshot_tbs(snapshot, grant.pdsch_cfg);
    if (snapshot.nof_dl_grants == MAX_SLOT_SNAPSHOT_GRANTS) {
      snapshot.flags |= slot_snapshot::flag_grants_truncated;
      break;
    }
    const pdsch_information& pdsch = grant.pdsch_cfg;
    slot_snapshot_grant&     out   = snapshot.dl_grants[snapshot.nof_dl_grants++];
    out                            = {};
    out.rnti                       = static_cast<uint16_t>(pdsch.rnti);
    out.ue_index                   = static_cast<uint16_t>(grant.context.ue_index);
    fill_snapshot_rbs(out, pdsch.rbs);
    out.symbol_start = static_cast<uint8_t>(pdsch.symbols.start());
    out.nof_symbols  = static_cast<uint8_t>(pdsch.symbols.length());
    out.mcs_table    = static_cast<uint8_t>(pdsch.mcs_table);
    out.nof_layers   = static_cast<uint8_t>(pdsch.nof_layers);
    out.harq_id      = static_cast<uint8_t>(pdsch.harq_id);
    out.nof_retxs    = grant.context.nof_retxs;
    out.k            = grant.context.k1;
    if (not pdsch.codewords.empty()) {
      const pdsch_codeword& cw = pdsch.codewords[0];
      out.mcs                  = static_cast<uint8_t>(cw.mcs_index.value());
      out.rv                   = cw.rv_index;
      out.tbs_bytes            = static_cast<uint32_t>(cw.tb_size_bytes.value());
      if (cw.new_data) {
        out.flags |= slot_snapshot_grant::flag_new_data;
      }
    }
    count_snapshot_layers(snapshot, true, out.nof_rbs, out.nof_layers);
  }

  for (const ul_sched_info& grant : slot_result.ul().puschs()) {
    count_snapshot_tbs(snapshot, grant.pusch_cfg);
    if (snapshot.nof_ul_grants == MAX_SLOT_SNAPSHOT_GRANTS) {
      snapshot.flags |= slot_snapshot::flag_grants_truncated;
      break;
    }
    const pusch_information& pusch = grant.pusch_cfg;
    slot_snapshot_grant&     out   = snapshot.ul_grants[snapshot.nof_ul_grants++];
    out                            = {};
    out.rnti                       = static_cast<uint16_t>(pusch.rnti);
    out.ue_index                   = static_cast<uint16_t>(grant.context.ue_index);
    fill_snapshot_rbs(out, pusch.rbs);
    out.symbol_start = static_cast<uint8_t>(pusch.symbols.start());
    out.nof_symbols  = static_cast<uint8_t>(pusch.symbols.length());
    out.mcs          = static_cast<uint8_t>(pusch.mcs_index.value());
    out.mcs_table    = static_cast<uint8_t>(pusch.mcs_table);
    out.nof_layers   = pusch.nof_layers;
    out.harq_id      = static_cast<uint8_t>(pusch.harq_id);
    out.rv           = pusch.rv_index;
    out.nof_retxs    = grant.context.nof_retxs;
    out.k            = grant.context.k2;
    out.tbs_bytes    = static_cast<uint32_t>(pusch.tb_size_bytes.value());
    if (pusch.new_data) {
      out.flags |= slot_snapshot_grant::flag_new_data;
    }
    count_snapshot_layers(snapshot, false, out.nof_rbs, out.nof_layers);
  }

  ue_sched->fill_slot_snapshot(sl_tx, snapshot, snapshot.detail == slot_snapshot_detail::full);
  slot_ctrl.commit_snapshot();
}

void cell_scheduler::handle_error_indication(slot_point sl_tx, scheduler_slot_handler::error_outcome event)
{
  ev_mng.handle_error_indication(sl_tx, event);
}

void cell_scheduler::reset_resource_grid(slot_point sl_tx)
{
  // Reset cell resource grid.
  res_grid.slot_indication(sl_tx);

  // Reset PDCCH slot context.
  pdcch_sch.slot_indication(sl_tx);

  // Reset PUCCH slot context.
  pucch_alloc.slot_indication(sl_tx);

  // Reset UCI slot context.
  uci_alloc.slot_indication(sl_tx);

  // Reset SRS slot context.
  srs_alloc.slot_indication(sl_tx);
}

void cell_scheduler::start()
{
  if (active) {
    return;
  }
  active = true;
  logger.info("cell={}: Cell scheduling was activated.", cell_cfg.cell_index);

  ev_mng.start();
  ue_sched->start();
}

void cell_scheduler::stop()
{
  // From this point onwards, no slot indications are expected until the cell is reenabled.

  if (not active) {
    // Do nothing.
    return;
  }
  active = false;
  logger.info("cell={}: Cell scheduling was deactivated.", cell_cfg.cell_index);

  // Halt any pending events associated with this cell.
  ev_mng.stop();
  slot_ctrl.on_cell_stop();

  // Stop sub-schedulers.
  ssb_sch.stop();
  prs_sch.stop();
  si_sch.stop();
  prach_sch.stop();
  ra_sch.stop();
  pg_sch.stop();
  ue_sched->stop();
  srs_sch.stop();
  uci_sch.stop();

  // Reset resource grid and sub-allocators.
  res_grid.stop();
  pdcch_sch.stop();
  pucch_alloc.stop();
  uci_alloc.stop();

  // Report last metrics.
  metrics.handle_cell_deactivation();
}
