// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ue_scheduler_impl.h"
#include "../configured_grant/configured_grant_type1_sched_impl.h"
#include "../configured_grant/configured_grant_type2_sched_impl.h"
#include "../logging/cell_metrics_handler.h"
#include "../slot_control/slot_cell_control_impl.h"
#include "ocudu/instrumentation/seams/seam.h"

using namespace ocudu;

static std::unique_ptr<configured_grant_scheduler> create_cg_scheduler(const cell_configuration& cell_cfg,
                                                                       uci_allocator&            uci_alloc,
                                                                       ue_repository&            ues,
                                                                       pdcch_resource_allocator& pdcch_alloc)
{
  if (not cell_cfg.params.init_bwp.cg_cfg.has_value()) {
    return nullptr;
  }
  const auto& cell_cg_cfg = *cell_cfg.params.init_bwp.cg_cfg;
  if (cell_cg_cfg.is_type2()) {
    return std::make_unique<configured_grant_type2_sched_impl>(cell_cfg, cell_cg_cfg, uci_alloc, pdcch_alloc, ues);
  }
  return std::make_unique<configured_grant_type1_sched_impl>(cell_cfg, cell_cg_cfg, uci_alloc, ues);
}

ue_scheduler_impl::ue_scheduler_impl(const scheduler_ue_expert_config&             expert_cfg_,
                                     std::shared_ptr<scheduler_dapp_hook_provider> dapp_hooks_) :
  expert_cfg(expert_cfg_),
  dapp_hooks(std::move(dapp_hooks_)),
  logger(ocudulog::fetch_basic_logger("SCHED")),
  ue_db(expert_cfg),
  event_mng(ue_db)
{
}

ue_cell_scheduler* ue_scheduler_impl::do_add_cell(const ue_cell_scheduler_creation_request& params)
{
  // Register the cell UE repository first, so the cell can accept UEs as soon as it exists.
  ue_db.register_cell(*params.ue_cell_db);

  cells.emplace(params.cell_index, *this, params);
  auto& cell = cells[params.cell_index];

  // Create a cell-specific UE event manager.
  cell.ev_handler = event_mng.add_cell(cell_creation_event{*params.cell_res_alloc,
                                                           cell.ue_cell_db,
                                                           cell.fallback_sched,
                                                           *params.uci_sched,
                                                           cell.slice_sched,
                                                           *params.srs_sched,
                                                           cell.cg_sched.get(),
                                                           *params.ra_ue_repo});

  return &cell;
}

void ue_scheduler_impl::do_start_cell(du_cell_index_t cell_index)
{
  ocudu_assert(cells.contains(cell_index), "Cell reference not found in the scheduler");
}

void ue_scheduler_impl::do_stop_cell(du_cell_index_t cell_index)
{
  ocudu_assert(cells.contains(cell_index), "Cell reference not found in the scheduler");
  auto& c = cells[cell_index];

  // The other cells of the group may be running the UE scheduling, which reads the UEs and slices modified below.
  std::unique_lock<std::mutex> lock(cell_group_mutex, std::defer_lock);
  if (cells.size() > 1) {
    lock.lock();
  }

  // Stop sub-schedulers.
  c.fallback_sched.stop();
  if (c.cg_sched != nullptr) {
    c.cg_sched->stop();
  }

  // The UE repository drops every UE that has this cell, even as an SCell, without going through the UE removal event
  // that detaches it from the slice schedulers. Detach it here from the slices and the pending triggered UL grants of
  // each of its cells, or they would keep referencing a destroyed UE.
  for (const ue& u : ue_db) {
    if (u.find_cell(cell_index) == nullptr) {
      continue;
    }
    for (unsigned i = 0, e = u.nof_cells(); i != e; ++i) {
      const du_cell_index_t ue_cell_idx = u.get_cell(to_serv_cell_index(i)).cell_index;
      if (cells.contains(ue_cell_idx)) {
        cells[ue_cell_idx].slice_sched.rem_ue(u.ue_index);
        cells[ue_cell_idx].trig_ul_sched.rem_ue(u.ue_index);
      }
    }
  }

  // Remove UEs from the UE repository associated with this cell.
  ue_db.handle_cell_deactivation(cell_index);
}

void ue_scheduler_impl::do_rem_cell(du_cell_index_t cell_index)
{
  ocudu_assert(cells.contains(cell_index), "Cell reference not found in the scheduler");

  do_stop_cell(cell_index);

  // Remove cell from UE scheduler.
  cells.erase(cell_index);

  ue_db.deregister_cell(cell_index);
}

void ue_scheduler_impl::run_sched_strategy(du_cell_index_t cell_index)
{
  auto& cell = cells[cell_index];

  // Schedule DL first.
  // Note: DL should be scheduled first so that the right DAI value is picked in DCI format 0_1.
  while (auto dl_slice_candidate = cell.slice_sched.get_next_dl_candidate()) {
    scheduler_policy& policy = cell.slice_sched.get_policy(dl_slice_candidate->id());
    cell.intra_slice_sched.dl_sched(dl_slice_candidate.value(), policy);
  }

  while (auto ul_slice_candidate = cell.slice_sched.get_next_ul_candidate()) {
    scheduler_policy& policy = cell.slice_sched.get_policy(ul_slice_candidate->id());
    cell.intra_slice_sched.ul_sched(ul_slice_candidate.value(), policy);
  }
}

[[maybe_unused]] static bool puxch_grant_sanitizer(cell_resource_allocator& cell_alloc, ocudulog::basic_logger& logger)
{
  const unsigned HARQ_SLOT_DELAY = 0;
  const auto&    slot_alloc      = cell_alloc[HARQ_SLOT_DELAY];

  if (not cell_alloc.cfg.is_ul_enabled(slot_alloc.slot)) {
    return true;
  }

  // Spans through the PUCCH grant list and check if there is any PUCCH grant scheduled for a UE that has a PUSCH.
  auto puschs = slot_alloc.result_reader().ul().puschs();
  for (const auto& pucch : slot_alloc.result_reader().ul().pucchs()) {
    const auto pusch_grant = std::find_if(puschs.begin(), puschs.end(), [&pucch](const ul_sched_info& pusch) {
      return pusch.pusch_cfg.rnti == pucch.crnti;
    });

    if (pusch_grant != puschs.end()) {
      logger.error("rnti={}: has both PUCCH and PUSCH grants scheduled at slot {}, PUCCH  format={} with uci_bits={}",
                   pucch.crnti,
                   slot_alloc.slot,
                   static_cast<unsigned>(pucch.format()),
                   pucch.uci_bits);
      return false;
    }
  }
  return true;
}

void ue_scheduler_impl::post_process_results(du_cell_index_t cell_index, slot_point sl_tx)
{
  auto& cell = cells[cell_index];

  // The post processing is done for DL and UL slots.
  cell.intra_slice_sched.post_process_results();

  OCUDU_SEAM(slice_allocation, cell.slice_sched.emit_slice_allocation_seam(sl_tx));

  // Update the PUCCH power control data.
  const auto& slot_alloc = (*cell.cell_res_alloc)[0];
  for (const auto& pucch : slot_alloc.result_reader().ul().pucchs()) {
    ue_cell* ue_cc = cell.ue_cell_db.find_by_rnti(pucch.crnti);
    // The UE may be removed between the PUCCH allocation and its transmission.
    if (ue_cc == nullptr) {
      logger.warning("rnti={}: No UE found in the cell repository. Skipping PUCCH power control update", pucch.crnti);
      continue;
    }
    ue_cc->get_pucch_power_controller().update_pucch_pw_ctrl_state(slot_alloc.slot, pucch);
  }

  // Record UEs needing triggered UL grants based on the finalized DL grant list.
  cell.trig_ul_sched.process_dl_results(sl_tx, (*cell.cell_res_alloc)[0].result_reader());

  ocudu_sanity_check(puxch_grant_sanitizer(*cell.cell_res_alloc, logger),
                     "PUCCH and PUSCH found for the same UE in the same slot");
}

void ue_scheduler_impl::run_slot_impl(slot_point sl_tx)
{
  std::unique_lock<std::mutex> lock(cell_group_mutex, std::defer_lock);
  if (cells.size() > 1) {
    // Only mutex if the cell group has more than one cell (Carrier Aggregation case).
    lock.lock();
  }
  if (last_sl_ind == sl_tx) {
    // This slot has already been processed by a cell of the same cell group.
    return;
  }
  last_sl_ind = sl_tx;

  // Update the state of every UE of the cell group. It also updates the state of the UEs of each of its cells.
  ue_db.slot_indication(sl_tx);

  if (OCUDU_UNLIKELY(not ue_db.logical_channel_sys().dl_delegation_ends().empty())) {
    report_dl_delegation_ends();
  }

  for (auto& group_cell : cells) {
    du_cell_index_t cell_index = group_cell.cell_res_alloc->cfg.cell_index;

    // Schedule configured grant PUSCH opportunities.
    if (group_cell.cg_sched != nullptr) {
      group_cell.cg_sched->run_slot(*group_cell.cell_res_alloc);
    }

    // Run cell-specific SRB0 scheduler.
    group_cell.fallback_sched.run_slot(*group_cell.cell_res_alloc);

    // Inject synthetic BSR for triggered UL grants due this slot.
    // Note: The BSR has to be injected before the slice candidates are computed, as slices without pending data are
    // not candidates.
    group_cell.trig_ul_sched.run_slot(sl_tx);

    // Update slice context and compute slice priorities.
    group_cell.slice_sched.slot_indication(sl_tx, *group_cell.cell_res_alloc);

    // Update intra-slice scheduler context.
    group_cell.intra_slice_sched.slot_indication(sl_tx, group_cell.slice_sched.nof_slice_ids());

    // Place the DL grants of external schedulers before the DU allocates for the logical channels that it serves.
    const bool has_external_grants = OCUDU_UNLIKELY(group_cell.external_grants != nullptr);
    if (has_external_grants) {
      group_cell.run_external_dl_grants(sl_tx);
    }

    // Run slice scheduler policies.
    run_sched_strategy(cell_index);

    // Post process sched results.
    post_process_results(cell_index, sl_tx);

    if (has_external_grants) {
      group_cell.report_external_dl_grants();
    }
  }
}

void ue_scheduler_impl::cell_context::run_external_dl_grants(slot_point sl_tx)
{
  const du_cell_index_t cell_index = cell_res_alloc->cfg.cell_index;
  const bool            late       = external_grants_slot != sl_tx;
  for (unsigned i = 0; i != external_grants->nof_grants; ++i) {
    const slot_dl_grant_batch::entry& entry  = external_grants->grants[i];
    const slot_dl_grant&              grant  = entry.grant;
    slot_dl_grant_result&             result = external_results[i];
    result                                   = {};
    result.grant_id                          = grant.grant_id;
    result.ue_index                          = grant.ue_index;
    result.nof_lcs                           = grant.nof_lcs;
    for (unsigned lc = 0; lc != grant.nof_lcs; ++lc) {
      result.lcs[lc].lcid = grant.lcs[lc].lcid;
    }
    if (late) {
      // The cell group decided this slot before the grants of this cell were handed over.
      result.status = slot_dl_grant_status::too_late;
      continue;
    }
    result.status = slot_dl_grant_status::ue_unavailable;
    ue* u         = parent.ue_db.find(to_du_ue_index(grant.ue_index));
    if (u == nullptr or u->get_pcell().cell_index != cell_index) {
      continue;
    }
    // The grant is placed for the UE in the slice of its first delegated logical channel.
    std::optional<ran_slice_id_t> slice_id;
    const uint64_t                delegated = u->logical_channels().delegated_dl_lcids();
    for (unsigned lc = 0; lc != grant.nof_lcs and not slice_id.has_value(); ++lc) {
      if (((delegated >> grant.lcs[lc].lcid) & 1U) != 0) {
        slice_id = u->logical_channels().get_slice_id(uint_to_lcid(grant.lcs[lc].lcid));
      }
    }
    if (delegated == 0 or not slice_id.has_value()) {
      result.status = slot_dl_grant_status::not_delegated;
      continue;
    }
    const slice_ue_repository& slice_ues = slice_sched.slice_ues(*slice_id);
    if (not slice_ues.contains(u->ue_index)) {
      continue;
    }
    intra_slice_sched.allocate_external_dl_grant(slice_ues[u->ue_index], grant, entry.retx_grace_slots, result);
  }
}

/// Start and number of the RBs of an allocation. A bitmap of RBs is stated by its first RB and its number of RBs.
static void fill_additional_rbs(slot_dl_additional_alloc& out, const pdsch_information& pdsch)
{
  out.start_symbol = static_cast<uint8_t>(pdsch.symbols.start());
  out.nof_symbols  = static_cast<uint8_t>(pdsch.symbols.length());
  if (pdsch.rbs.is_type1()) {
    out.rb_start = static_cast<uint16_t>(pdsch.rbs.type1().start());
    out.nof_rbs  = static_cast<uint16_t>(pdsch.rbs.type1().length());
  } else {
    const int first = pdsch.rbs.type0().find_lowest();
    out.rb_start    = static_cast<uint16_t>(first < 0 ? 0 : first);
    out.nof_rbs     = static_cast<uint16_t>(pdsch.rbs.type0().count());
  }
}

void ue_scheduler_impl::cell_context::report_external_dl_grants()
{
  const slot_dl_grant_batch& batch = *external_grants;
  external_grants                  = nullptr;
  if (slot_ctrl == nullptr or not slot_ctrl->lc_control_records_armed()) {
    return;
  }

  // What the DU allocated in the slot beside the grants: the PDSCHs of the common channels and of the UEs, per
  // logical channel where the bytes are those of one.
  slot_lc_control_record record;
  record.kind                    = slot_lc_control_record_kind::dl_grant_outcome;
  record.dl_grants               = {};
  slot_dl_grant_outcome& outcome = record.dl_grants;
  const auto             add     = [&outcome]() -> slot_dl_additional_alloc* {
    if (outcome.nof_additional == MAX_SLOT_DL_ADDITIONAL_ALLOCS) {
      outcome.additional_truncated = 1;
      return nullptr;
    }
    slot_dl_additional_alloc* out = &outcome.additional[outcome.nof_additional++];
    *out                          = {};
    return out;
  };
  const auto add_common = [&add](const pdsch_information& pdsch) {
    if (slot_dl_additional_alloc* out = add()) {
      out->ue_index  = slot_dl_additional_alloc::no_ue;
      out->nof_bytes = pdsch.codewords[0].tb_size_bytes.value();
      fill_additional_rbs(*out, pdsch);
    }
  };
  const auto dl_result = (*cell_res_alloc)[0].result_reader().dl();
  for (const auto& sib : dl_result.sibs()) {
    add_common(sib.pdsch_cfg);
  }
  for (const auto& rar : dl_result.rar_grants()) {
    add_common(rar.pdsch_cfg);
  }
  for (const auto& paging : dl_result.paging_grants()) {
    add_common(paging.pdsch_cfg);
  }
  for (const dl_msg_alloc& pdsch : dl_result.ue_grants()) {
    // The PDSCH of an executed grant, by its UE and HARQ process.
    const slot_dl_grant* external = nullptr;
    for (unsigned i = 0; i != batch.nof_grants; ++i) {
      if (external_results[i].status == slot_dl_grant_status::executed and
          external_results[i].ue_index == pdsch.context.ue_index and
          external_results[i].harq_id == pdsch.pdsch_cfg.harq_id) {
        external = &batch.grants[i].grant;
      }
    }
    if (pdsch.tb_list.empty()) {
      // A retransmission carries no new bytes of a logical channel.
      if (external == nullptr) {
        if (slot_dl_additional_alloc* out = add()) {
          out->ue_index  = static_cast<uint16_t>(pdsch.context.ue_index);
          out->nof_bytes = pdsch.pdsch_cfg.codewords[0].tb_size_bytes.value();
          fill_additional_rbs(*out, pdsch.pdsch_cfg);
        }
      }
      continue;
    }
    for (const dl_msg_lc_info& lc : pdsch.tb_list[0].lc_chs_to_sched) {
      const bool is_sdu = lc.lcid.is_sdu();
      if (external != nullptr) {
        // In the transport block of a grant, the bytes of the logical channels that the grant names are its own.
        const auto* end   = external->lcs + external->nof_lcs;
        const bool  named = is_sdu and std::any_of(external->lcs, end, [&lc](const slot_dl_grant_lc& granted) {
                             return uint_to_lcid(granted.lcid) == lc.lcid.to_lcid();
                           });
        if (named) {
          continue;
        }
      }
      if (slot_dl_additional_alloc* out = add()) {
        out->ue_index  = static_cast<uint16_t>(pdsch.context.ue_index);
        out->nof_bytes = lc.sched_bytes;
        if (is_sdu) {
          out->lcid = static_cast<uint8_t>(lc.lcid.to_lcid());
        } else {
          fill_additional_rbs(*out, pdsch.pdsch_cfg);
        }
      }
    }
  }

  // One record per set of grants, in the order of the batch. The grants of a set follow each other.
  for (unsigned first = 0; first != batch.nof_grants;) {
    outcome.request_id = batch.grants[first].request_id;
    outcome.nof_grants = 0;
    unsigned next      = first;
    for (; next != batch.nof_grants and batch.grants[next].request_id == outcome.request_id; ++next) {
      outcome.grants[outcome.nof_grants++] = external_results[next];
    }
    slot_ctrl->push_lc_control_record(record);
    first = next;
  }
}

void ue_scheduler_impl::report_dl_delegation_ends()
{
  for (const logical_channel_system::dl_delegation_end& ended : ue_db.logical_channel_sys().dl_delegation_ends()) {
    logger.info("ue={}: Delegated DL logical channels {:#x} returned to the DU. Cause: {}",
                ended.end.ue_index,
                ended.end.dl_lcids,
                ended.end.reason == slot_delegation_end_reason::validity_expired ? "validity expired"
                : ended.end.reason == slot_delegation_end_reason::watchdog       ? "no grant of the external scheduler"
                : ended.end.reason == slot_delegation_end_reason::reconfigured   ? "bearer removed"
                                                                                 : "UE removed");
    if (cells.contains(ended.cell_index) and cells[ended.cell_index].slot_ctrl != nullptr) {
      slot_lc_control_record record;
      record.kind           = slot_lc_control_record_kind::delegation_end;
      record.delegation_end = ended.end;
      cells[ended.cell_index].slot_ctrl->push_lc_control_record(record);
    }
  }
  ue_db.logical_channel_sys().clear_dl_delegation_ends();
}

ue_scheduler_impl::cell_context::cell_context(ue_scheduler_impl&                        parent_,
                                              const ue_cell_scheduler_creation_request& params) :
  parent(parent_),
  cell_res_alloc(params.cell_res_alloc),
  slot_ctrl(params.slot_ctrl),
  ue_cell_db(*params.ue_cell_db),
  fallback_sched(parent.expert_cfg,
                 params.cell_res_alloc->cfg,
                 *params.pdcch_sched,
                 *params.pucch_alloc,
                 *params.uci_alloc,
                 parent.ue_db,
                 *params.ra_ue_repo,
                 *params.cell_metrics),
  slice_sched(params.cell_res_alloc->cfg, parent.ue_db, parent.dapp_hooks),
  intra_slice_sched(parent.expert_cfg,
                    parent.ue_db,
                    *params.ue_cell_db,
                    *params.pdcch_sched,
                    *params.uci_alloc,
                    *params.srs_alloc,
                    *params.cell_res_alloc,
                    *params.cell_metrics,
                    ocudulog::fetch_basic_logger("SCHED")),
  cg_sched(create_cg_scheduler(params.cell_res_alloc->cfg, *params.uci_alloc, parent.ue_db, *params.pdcch_sched)),
  trig_ul_sched(parent.ue_db, params.cell_res_alloc->cfg.cell_index, params.cell_res_alloc->cfg.scs_common())
{
}

ue_scheduler_impl::cell_context::~cell_context() = default;

void ue_scheduler_impl::cell_context::capture_slice_allocation(slice_allocation_actuation& allocation) const
{
  allocation.nof_slices = 0;
  // Every slice that an actuation can change is captured, so that the end of a validity restores it. The slice of
  // the signalling bearers is never changed. The configured slices come first and the default slice of the data
  // bearers last: \c inter_slice_scheduler::apply_slice_allocation() leaves it alone when it does not fit here.
  auto capture_one = [&](ran_slice_id_t slice_id) {
    const slice_rrm_policy_config& cfg = slice_sched.slice_config(slice_id);
    slice_allocation_entry&        out = allocation.slices[allocation.nof_slices++];
    out                                = {};
    out.plmn_bcd                       = cfg.rrc_member.plmn_id.to_bcd();
    out.sd  = cfg.rrc_member.s_nssai.sd.is_set() ? cfg.rrc_member.s_nssai.sd.value() : slice_allocation_entry::no_sd;
    out.sst = cfg.rrc_member.s_nssai.sst.value();
    out.ded_rbs = static_cast<uint16_t>(cfg.rbs.dedicated());
    out.min_rbs = static_cast<uint16_t>(cfg.rbs.min());
    out.max_rbs = static_cast<uint16_t>(cfg.rbs.max());
  };
  for (unsigned i = DEFAULT_DRB_RAN_SLICE_ID.value() + 1, e = slice_sched.nof_slice_ids();
       i != e and allocation.nof_slices != MAX_SLICE_ALLOCATION_ENTRIES;
       ++i) {
    const ran_slice_id_t slice_id{static_cast<uint8_t>(i)};
    if (slice_sched.has_slice(slice_id)) {
      capture_one(slice_id);
    }
  }
  if (allocation.nof_slices != MAX_SLICE_ALLOCATION_ENTRIES and slice_sched.has_slice(DEFAULT_DRB_RAN_SLICE_ID)) {
    capture_one(DEFAULT_DRB_RAN_SLICE_ID);
  }
}

void ue_scheduler_impl::cell_context::fill_lower_layers_snapshot(slot_point                  sl_tx,
                                                                slot_lower_layers_snapshot& snapshot)
{
  // The other cells of the group may be updating the UEs read below.
  std::unique_lock<std::mutex> lock(parent.cell_group_mutex, std::defer_lock);
  if (parent.cells.size() > 1) {
    lock.lock();
  }
  const du_cell_index_t cell_index = cell_res_alloc->cfg.cell_index;

  snapshot.nof_ues = 0;
  snapshot.nof_lcs = 0;
  for (const ue& u : parent.ue_db) {
    const ue_cell* ue_cc = u.find_cell(cell_index);
    if (ue_cc == nullptr) {
      continue;
    }
    if (snapshot.nof_ues == MAX_SLOT_LOWER_LAYERS_UES) {
      snapshot.flags |= slot_lower_layers_snapshot::flag_ues_truncated;
      break;
    }
    slot_lower_layers_ue& out = snapshot.ues[snapshot.nof_ues++];
    out.ue_index              = static_cast<uint16_t>(u.ue_index);
    out.rnti                  = static_cast<uint16_t>(u.crnti);
    out.first_lc              = snapshot.nof_lcs;
    out.nof_lcs               = 0;
    const auto& feedback      = ue_cc->dl_harq_feedback();
    out.dl_harq_acks          = feedback.nof_acks;
    out.dl_harq_nacks         = feedback.nof_nacks;
    out.dl_harq_dtxs          = feedback.nof_dtxs;

    // The logical channels belong to the UE, not to one of its cells: they are listed with its primary cell.
    if (not ue_cc->is_pcell() or u.ue_cfg_dedicated() == nullptr) {
      continue;
    }
    const auto& channels = u.logical_channels();
    for (logical_channel_config_ptr lc : *u.ue_cfg_dedicated()->logical_channels()) {
      if (snapshot.nof_lcs == MAX_SLOT_LOWER_LAYERS_LCS) {
        snapshot.flags |= slot_lower_layers_snapshot::flag_lcs_truncated;
        break;
      }
      slot_lower_layers_lc& lc_out = snapshot.lcs[snapshot.nof_lcs++];
      lc_out                       = {};
      lc_out.lcid                  = static_cast<uint8_t>(lc->lcid);
      // A delegated channel has no bytes for the scheduler of the DU; the report shows what waits in the RLC.
      lc_out.pending_bytes = channels.pending_bytes(lc->lcid) + channels.delegated_pending_bytes(lc->lcid);
      if (lc->qos.has_value()) {
        lc_out.pdb_ms = static_cast<uint16_t>(std::min<unsigned>(lc->qos->qos.packet_delay_budget_ms, UINT16_MAX));
        lc_out.flags |= slot_lower_layers_lc::flag_pdb_valid;
      }
      if (lc_out.pending_bytes != 0) {
        const slot_point hol_toa = channels.hol_toa(lc->lcid);
        if (hol_toa.valid() and sl_tx >= hol_toa) {
          lc_out.hol_age_slots = static_cast<uint32_t>(sl_tx - hol_toa);
          lc_out.flags |= slot_lower_layers_lc::flag_hol_age_valid;
        }
      }
      ++out.nof_lcs;
    }
  }
}

void ue_scheduler_impl::cell_context::fill_slot_snapshot(slot_point sl_tx, slot_snapshot& snapshot, bool with_ues)
{
  // The other cells of the group may be updating the UEs and the slices read below.
  std::unique_lock<std::mutex> lock(parent.cell_group_mutex, std::defer_lock);
  if (parent.cells.size() > 1) {
    lock.lock();
  }
  const du_cell_index_t cell_index = cell_res_alloc->cfg.cell_index;

  snapshot.nof_slices = 0;
  for (unsigned i = 0, e = slice_sched.nof_slice_ids(); i != e and snapshot.nof_slices != MAX_SLOT_SNAPSHOT_SLICES;
       ++i) {
    const ran_slice_id_t slice_id{static_cast<uint8_t>(i)};
    if (not slice_sched.has_slice(slice_id)) {
      continue;
    }
    slice_sched.fill_slice_state(slice_id, sl_tx, snapshot.slices[snapshot.nof_slices++]);
  }

  snapshot.nof_ues = 0;
  if (not with_ues) {
    return;
  }
  for (const ue& u : parent.ue_db) {
    const ue_cell* ue_cc = u.find_cell(cell_index);
    if (ue_cc == nullptr) {
      continue;
    }
    if (snapshot.nof_ues == MAX_SLOT_SNAPSHOT_UES) {
      snapshot.flags |= slot_snapshot::flag_ues_truncated;
      break;
    }
    slot_snapshot_ue& out = snapshot.ues[snapshot.nof_ues++];
    out                   = {};
    out.ue_index          = static_cast<uint16_t>(u.ue_index);
    out.rnti              = static_cast<uint16_t>(u.crnti);
    out.dl_pending_bytes  = u.logical_channels().dl_pending_bytes();
    out.ul_pending_bytes  = static_cast<uint32_t>(u.pending_ul_newtx_bytes().value());
    if (u.logical_channels().has_pending_sr()) {
      out.flags |= slot_snapshot_ue::flag_pending_sr;
    }
    if (ue_cc->is_in_fallback_mode()) {
      out.flags |= slot_snapshot_ue::flag_fallback;
    }
    if (ue_cc->harqs.find_pending_dl_retx().has_value()) {
      out.flags |= slot_snapshot_ue::flag_dl_retx_pending;
    }
    if (ue_cc->harqs.find_pending_ul_retx().has_value()) {
      out.flags |= slot_snapshot_ue::flag_ul_retx_pending;
    }

    const auto& channel  = ue_cc->channel_state_manager();
    const auto& link     = ue_cc->link_adaptation_controller();
    out.wideband_cqi     = static_cast<uint8_t>(channel.get_wideband_cqi().value());
    out.dl_nof_layers    = static_cast<uint8_t>(channel.get_nof_dl_layers());
    out.ul_nof_layers    = static_cast<uint8_t>(channel.get_nof_ul_layers());
    out.pusch_snr_db     = channel.get_pusch_snr();
    out.dl_olla_db       = link.dl_cqi_offset();
    out.ul_olla_db       = link.ul_snr_offset_db();
    const auto& init_bwp = ue_cc->cfg().init_bwp();
    if (not ue_cc->is_in_fallback_mode()) {
      // The MCS tables follow the dedicated configuration, which a UE in fallback mode does not use.
      const pdsch_mcs_table dl_table =
          init_bwp.dl.pdsch().ded() != nullptr ? init_bwp.dl.pdsch().ded()->mcs_table : pdsch_mcs_table::qam64;
      if (const auto mcs = link.calculate_dl_mcs(dl_table); mcs.has_value()) {
        out.dl_mcs = static_cast<uint8_t>(mcs->value());
        out.flags |= slot_snapshot_ue::flag_dl_mcs_valid;
      }
      const pusch_mcs_table ul_table =
          init_bwp.ul.pusch_ded() != nullptr ? init_bwp.ul.pusch_ded()->mcs_table : pusch_mcs_table::qam64;
      out.ul_mcs = static_cast<uint8_t>(
          link.calculate_ul_mcs(ul_table, ue_cc->cfg().use_pusch_transform_precoding_dci_0_1()).value());
      out.flags |= slot_snapshot_ue::flag_ul_mcs_valid;
    }
    if (const auto ph = ue_cc->get_pusch_power_controller().latest_ph_db(); ph.has_value()) {
      out.ph_db = *ph;
      out.flags |= slot_snapshot_ue::flag_ph_valid;
    }
  }
}
