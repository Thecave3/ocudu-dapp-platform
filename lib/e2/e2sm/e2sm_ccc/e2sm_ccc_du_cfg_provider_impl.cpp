// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_du_cfg_provider_impl.h"
#include "e2sm_ccc_cfg_defs.h"
#include "e2sm_ccc_report_service.h"
#include "e2sm_ccc_utils.h"
#include "ocudu/ran/bs_channel_bandwidth.h"
#include "ocudu/ran/subcarrier_spacing.h"
#include <algorithm>

using namespace asn1::e2sm_ccc;
using namespace ocudu;

using cell_state_t = odu::du_cell_param_report::state_t;

/// Returns the RAN Configuration Structure of the given name, or nullptr.
static const e2sm_ccc_cfg_structure_t* find_cfg_structure(std::string_view name)
{
  span<const e2sm_ccc_cfg_structure_t> cfg_structures = get_e2sm_ccc_cfg_structures();
  const auto*                          it =
      std::find_if(cfg_structures.begin(), cfg_structures.end(), [name](const e2sm_ccc_cfg_structure_t& cfg_structure) {
        return cfg_structure.name == name;
      });
  return it != cfg_structures.end() ? &*it : nullptr;
}

/// Returns the E2SM-CCC PLMN ID of a PLMN identity.
static plmn_id_s make_plmn_id(const plmn_identity& plmn)
{
  plmn_id_s out;
  out.mcc_present = true;
  out.mcc.from_string(plmn.mcc().to_string());
  out.mnc_present = true;
  out.mnc.from_string(plmn.mnc().to_string());
  return out;
}

/// Returns the E2SM-CCC S-NSSAI of a slice.
static snssai_s make_snssai(const s_nssai_t& s_nssai)
{
  snssai_s out;
  out.sst_present = true;
  out.sst         = s_nssai.sst.value();
  if (s_nssai.sd.is_set()) {
    out.sd_present = true;
    out.sd.from_number(s_nssai.sd.value());
  }
  return out;
}

/// Returns the E2SM-CCC global ID of an NR cell.
static cell_global_id_c make_cell_global_id(const nr_cell_global_id_t& nr_cgi)
{
  cell_global_id_c out;
  nr_cgi_s&        cgi = out.set_nr_cgi();
  cgi.plmn_id          = make_plmn_id(nr_cgi.plmn_id);
  cgi.nr_cell_id.from_number(nr_cgi.nci.value());
  return out;
}

/// Returns the operationalState of a DU cell.
static operational_state_e to_operational_state(cell_state_t state)
{
  operational_state_e out;
  out.value = state == cell_state_t::inactive ? operational_state_opts::disabled : operational_state_opts::enabled;
  return out;
}

/// Returns the administrativeState of a DU cell: the state that a request gave it, else the one of its operating state.
static administrative_state_e to_administrative_state(cell_state_t                              state,
                                                      std::optional<odu::du_cell_admin_state> admin_state)
{
  administrative_state_e out;
  if (admin_state.has_value()) {
    switch (*admin_state) {
      case odu::du_cell_admin_state::locked:
        out.value = administrative_state_opts::locked;
        break;
      case odu::du_cell_admin_state::shutting_down:
        out.value = administrative_state_opts::shuttingdown;
        break;
      case odu::du_cell_admin_state::unlocked:
        out.value = administrative_state_opts::unlocked;
        break;
    }
    return out;
  }
  switch (state) {
    case cell_state_t::active:
      out.value = administrative_state_opts::unlocked;
      break;
    case cell_state_t::deactivating:
      // A deactivating cell serves its UEs and admits no new ones.
      out.value = administrative_state_opts::shuttingdown;
      break;
    case cell_state_t::inactive:
    default:
      out.value = administrative_state_opts::locked;
      break;
  }
  return out;
}

/// Returns the cellState of a DU cell, as per TS 28.541, Section 4.4.1.
static cell_state_e to_cell_state(cell_state_t state)
{
  cell_state_e out;
  // A deactivating cell still serves its UEs. An inactive cell is never IDLE, because the parameters of the DU do not
  // tell whether the gNB-CU knows the cell.
  out.value = state == cell_state_t::inactive ? cell_state_opts::inactive : cell_state_opts::active;
  return out;
}

/// Returns the PLMNs and slices of a DU cell.
static plmn_info_list_l make_plmn_info_list(const odu::du_cell_param_report& cell)
{
  plmn_info_list_l out;
  // The slices of a cell are its RRM policy members, as in the served cell information of the F1 Setup.
  for (const auto& policy : cell.rrm_policies) {
    plmn_info_s info;
    info.plmn_id_present = true;
    info.plmn_id         = make_plmn_id(policy.rrc_member.plmn_id);
    info.snssai_present  = true;
    info.snssai          = make_snssai(policy.rrc_member.s_nssai);
    out.push_back(info);
  }
  if (out.size() == 0) {
    plmn_info_s info;
    info.plmn_id_present = true;
    info.plmn_id         = make_plmn_id(cell.nr_cgi.plmn_id);
    out.push_back(info);
  }
  return out;
}

/// Returns the O-NRCellDU of a DU cell, without its BWPs.
static o_nr_cell_du_s make_nr_cell_du(const odu::du_cell_param_report& cell, unsigned gnb_id_bit_length)
{
  o_nr_cell_du_s out;
  out.cell_local_id_present        = true;
  out.cell_local_id                = cell.nr_cgi.nci.sector_id(nr_cell_identity::nof_bits() - gnb_id_bit_length);
  out.operational_state_present    = true;
  out.operational_state            = to_operational_state(cell.state);
  out.administrative_state_present = true;
  out.administrative_state         = to_administrative_state(cell.state, cell.admin_state);
  out.cell_state_present           = true;
  out.cell_state                   = to_cell_state(cell.state);
  out.plmn_info_list               = make_plmn_info_list(cell);
  out.nr_pci_present               = true;
  out.nr_pci                       = cell.pci;
  out.nr_tac_present               = true;
  out.nr_tac                       = cell.tac;
  out.arfcn_dl_present             = true;
  out.arfcn_dl                     = cell.dl_carrier.arfcn_f_ref.value();
  out.arfcn_ul_present             = true;
  out.arfcn_ul                     = cell.ul_carrier.arfcn_f_ref.value();
  out.bs_ch_bw_dl_present          = true;
  out.bs_ch_bw_dl                  = bs_channel_bandwidth_to_MHz(cell.dl_carrier.carrier_bw);
  out.ssb_freq_present             = true;
  out.ssb_freq                     = cell.ssb_arfcn.value();
  out.ssb_periodicity_present      = true;
  // The enumerators of the SSB periodicity are its values in milliseconds.
  out.ssb_periodicity                 = static_cast<unsigned>(cell.ssb_period);
  out.ssb_sub_carrier_spacing_present = true;
  out.ssb_sub_carrier_spacing         = scs_to_khz(cell.ssb_scs);
  out.bs_ch_bw_ul_present             = true;
  out.bs_ch_bw_ul                     = bs_channel_bandwidth_to_MHz(cell.ul_carrier.carrier_bw);
  return out;
}

/// Returns the O-BWP of an initial BWP.
static o_bwp_s make_bwp(const bwp_configuration& bwp, bwp_context_opts::options context)
{
  o_bwp_s out;
  out.bwp_context_present         = true;
  out.bwp_context.value           = context;
  out.is_init_bwp_present         = true;
  out.is_init_bwp.value           = is_init_bwp_opts::init;
  out.sub_carrier_spacing_present = true;
  out.sub_carrier_spacing         = scs_to_khz(bwp.scs);
  out.start_rb_present            = true;
  out.start_rb                    = bwp.crbs.start();
  out.nof_rbs_present             = true;
  out.nof_rbs                     = bwp.crbs.length();
  return out;
}

/// \brief Returns the ratio of the PRBs of a cell, in percent, that gives a number of PRBs.
///
/// The ratio is that of e2sm_ccc_ratio_of(), which every report of O-RRMPolicyRatio states: the smallest whose PRBs are
/// those of the limit, so that a RIC that writes it back sets the same limit. With more than 100 PRBs a limit that no
/// ratio gives reads as the ratio of the nearest number of PRBs.
static int64_t to_rrm_policy_ratio(unsigned nof_rbs, unsigned nof_cell_prbs)
{
  if (nof_cell_prbs == 0) {
    return 0;
  }
  return e2sm_ccc_ratio_of(nof_rbs, static_cast<uint16_t>(std::min(nof_cell_prbs, 65535U)));
}

/// Returns the O-RRMPolicyRatio of an RRM policy member.
static o_rrm_policy_ratio_s make_rrm_policy_ratio(const du_cell_slice_reconfig_request::rrm_policy_config& policy,
                                                  unsigned nof_cell_prbs)
{
  o_rrm_policy_ratio_s out;
  // The DU counts the PRBs of a policy on the DL carrier, and applies the same PRB limits to the UL.
  out.res_type_present = true;
  out.res_type.value   = res_type_opts::prb_dl;
  rrm_policy_member_s member;
  member.plmn_id_present = true;
  member.plmn_id         = make_plmn_id(policy.rrc_member.plmn_id);
  member.snssai_present  = true;
  member.snssai          = make_snssai(policy.rrc_member.s_nssai);
  out.rrm_policy_member_list.push_back(member);
  out.rrm_policy_max_ratio_present = true;
  out.rrm_policy_max_ratio         = to_rrm_policy_ratio(policy.rbs.max(), nof_cell_prbs);
  out.rrm_policy_min_ratio_present = true;
  out.rrm_policy_min_ratio         = to_rrm_policy_ratio(policy.rbs.min(), nof_cell_prbs);
  out.rrm_policy_ded_ratio_present = true;
  out.rrm_policy_ded_ratio         = to_rrm_policy_ratio(policy.rbs.dedicated(), nof_cell_prbs);
  return out;
}

/// Returns the O-RRMPolicyRatio of the limits in force of an RRM policy member, with the ratios that give them.
static o_rrm_policy_ratio_s make_rrm_policy_ratio(const rrm_policy_member&                  member,
                                                  const ran_functions::slice_policy_ratios& ratios)
{
  o_rrm_policy_ratio_s out;
  // The core counts the RBs of a policy on the DL carrier, and the DU applies the same RB limits to the UL. CONTROL
  // Service Style 2 takes PRB_DL back.
  out.res_type_present = true;
  out.res_type.value   = res_type_opts::prb_dl;
  rrm_policy_member_s item;
  item.plmn_id_present = true;
  item.plmn_id         = make_plmn_id(member.plmn_id);
  item.snssai_present  = true;
  item.snssai          = make_snssai(member.s_nssai);
  out.rrm_policy_member_list.push_back(item);
  out.rrm_policy_max_ratio_present = true;
  out.rrm_policy_max_ratio         = ratios.maximum;
  out.rrm_policy_min_ratio_present = true;
  out.rrm_policy_min_ratio         = ratios.minimum;
  out.rrm_policy_ded_ratio_present = true;
  out.rrm_policy_ded_ratio         = ratios.dedicated;
  return out;
}

e2sm_ccc_du_cfg_provider_impl::e2sm_ccc_du_cfg_provider_impl(
    const e2ap_config&                                   e2ap_cfg,
    task_executor&                                       e2_exec_,
    std::shared_ptr<ran_functions::slice_policy_service> slice_policy_) :
  gnb_id_bit_length(e2ap_cfg.gnb_id.bit_length),
  gnb_id(e2ap_cfg.gnb_id.id),
  cell_structures(e2ap_cfg.e2sm_ccc_cell_structures),
  e2_exec(e2_exec_),
  logger(ocudulog::fetch_basic_logger("E2SM-CCC")),
  link(std::make_shared<link_state>()),
  slice_policy(std::move(slice_policy_))
{
  link->provider = this;
  if (slice_policy == nullptr) {
    return;
  }
  // The limits before any request are those that the cells are configured with. A core that reports no change gives
  // nothing to follow them by, and the provider takes the RRM policy members that the DU notifies instead.
  if (not slice_policy->reports_changes()) {
    slice_policy.reset();
    return;
  }
  for (const ran_functions::slice_policy_cell& cell : slice_policy->cells()) {
    policy_cell_state& state = policy_cells.emplace_back();
    state.cell_global_id     = make_cell_global_id(cell.nr_cgi);
    state.nof_prbs           = cell.nof_prbs;
    for (const ran_functions::slice_policy_limits& limits : cell.configured) {
      state.members.push_back(policy_member_state{limits.rrc_member, limits.rbs, std::nullopt});
    }
  }
  listener_id = slice_policy->add_change_listener(
      [this](const ran_functions::slice_policy_change& change) { handle_slice_policy_change(change); });
}

e2sm_ccc_du_cfg_provider_impl::~e2sm_ccc_du_cfg_provider_impl()
{
  // The core calls the listener no more once it is removed.
  if (slice_policy != nullptr and listener_id != 0) {
    slice_policy->remove_change_listener(listener_id);
  }
  // A notification that waits for the E2 execution context finds no provider from now on. One that runs holds the
  // mutex, so the provider outlives it.
  std::lock_guard<std::mutex> lock(link->mutex);
  link->provider = nullptr;
}

std::vector<std::string> e2sm_ccc_du_cfg_provider_impl::get_supported_cfg_structure_names(e2sm_ccc_cfg_level level)
{
  std::vector<std::string> names;
  for (const e2sm_ccc_cfg_structure_t& cfg_structure : get_e2sm_ccc_cfg_structures()) {
    if (not cell_structures and cfg_structure.name != E2SM_CCC_RRM_POLICY_RATIO_NAME) {
      continue;
    }
    if (cfg_structure.level == level) {
      names.emplace_back(cfg_structure.name);
    }
  }
  return names;
}

std::vector<std::string>
e2sm_ccc_du_cfg_provider_impl::get_supported_attribute_names(const std::string& cfg_structure_name)
{
  std::vector<std::string>        names;
  const e2sm_ccc_cfg_structure_t* cfg_structure = find_cfg_structure(cfg_structure_name);
  if (cfg_structure == nullptr or (not cell_structures and cfg_structure->name != E2SM_CCC_RRM_POLICY_RATIO_NAME)) {
    return names;
  }
  // Every cell fills every attribute of its structures.
  for (std::string_view attribute : cfg_structure->attributes) {
    names.emplace_back(attribute);
  }
  return names;
}

std::vector<cell_global_id_c> e2sm_ccc_du_cfg_provider_impl::get_cells()
{
  std::vector<cell_global_id_c> cell_global_ids;
  if (not cell_structures) {
    // The cells of the slice policy core, which states O-RRMPolicyRatio.
    std::lock_guard<std::mutex> lock(policy_mutex);
    for (const policy_cell_state& cell : policy_cells) {
      cell_global_ids.push_back(cell.cell_global_id);
    }
    return cell_global_ids;
  }
  for (const cell_cfg_structures& cell : cells) {
    cell_global_ids.push_back(cell.cell_global_id);
  }
  return cell_global_ids;
}

bool e2sm_ccc_du_cfg_provider_impl::get_cell_cfg_structures(const cell_global_id_c& cell,
                                                            const std::string&      cfg_structure_name,
                                                            std::vector<e2sm_ccc_ran_cfg_structure_c>& values)
{
  values.clear();
  if (not cell_structures) {
    return cfg_structure_name == E2SM_CCC_RRM_POLICY_RATIO_NAME and get_core_rrm_policy_ratios(cell, values) and
           not values.empty();
  }
  const auto it = std::find_if(cells.begin(), cells.end(), [&cell](const cell_cfg_structures& held) {
    return is_same_nr_cell(held.cell_global_id, cell);
  });
  if (it == cells.end()) {
    return false;
  }
  if (cfg_structure_name == E2SM_CCC_NR_CELL_DU_NAME) {
    values.emplace_back().set_o_nr_cell_du() = it->nr_cell_du;
  } else if (cfg_structure_name == E2SM_CCC_BWP_NAME) {
    for (const o_bwp_s& bwp : it->bwps) {
      values.emplace_back().set_o_bwp() = bwp;
    }
  } else if (cfg_structure_name == E2SM_CCC_RRM_POLICY_RATIO_NAME) {
    // One source for the ratios that every interface reads and writes: the slice policy core, when it controls the
    // cell. The parameters of the DU state the stored configuration, not a limit with a validity that is in force.
    if (get_core_rrm_policy_ratios(cell, values)) {
      return not values.empty();
    }
    for (const o_rrm_policy_ratio_s& rrm_policy_ratio : it->rrm_policy_ratios) {
      values.emplace_back().set_o_rrm_policy_ratio() = rrm_policy_ratio;
    }
  }
  return not values.empty();
}

void e2sm_ccc_du_cfg_provider_impl::on_new_param_report(const odu::du_param_report& report)
{
  // Without the cell-level structures, the parameters of the DU give nothing that the provider holds.
  if (not cell_structures) {
    return;
  }
  if (not e2_exec.defer([state = link, report]() {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->provider != nullptr) {
          state->provider->handle_param_report(report);
        }
      })) {
    logger.warning("Discarded the parameters of the DU cells. Cause: the E2 executor did not accept them");
  }
}

void e2sm_ccc_du_cfg_provider_impl::handle_param_report(const odu::du_param_report& report)
{
  std::vector<cell_cfg_structures> next_cells;
  for (const odu::du_cell_param_report& cell : report.cells) {
    cell_cfg_structures& out = next_cells.emplace_back();
    out.cell_global_id       = make_cell_global_id(cell.nr_cgi);
    out.bwps.push_back(make_bwp(cell.init_dl_bwp, bwp_context_opts::dl));
    out.bwps.push_back(make_bwp(cell.init_ul_bwp, bwp_context_opts::ul));
    out.nr_cell_du = make_nr_cell_du(cell, gnb_id_bit_length);
    for (const o_bwp_s& bwp : out.bwps) {
      out.nr_cell_du.bwp_list.push_back(bwp);
    }
    for (const auto& policy : cell.rrm_policies) {
      out.rrm_policy_ratios.push_back(make_rrm_policy_ratio(policy, cell.nof_rrm_policy_prbs));
    }
  }
  o_gnb_du_function_s next_node;
  next_node.gnb_du_id_present = true;
  next_node.gnb_du_id         = static_cast<uint64_t>(report.gnb_du_id);
  if (not report.gnb_du_name.empty()) {
    next_node.gnb_du_name_present = true;
    next_node.gnb_du_name.from_string(report.gnb_du_name.substr(0, 150));
  }
  next_node.gnb_id_present     = true;
  next_node.gnb_id             = gnb_id;
  next_node.gnb_id_len_present = true;
  next_node.gnb_id_len         = gnb_id_bit_length;

  // The changes are found only for a receiver: without a subscription the notification costs the copy alone.
  std::vector<e2sm_ccc_cfg_change> changes;
  if (not change_listeners.empty()) {
    find_changes(next_cells, next_node, changes);
  }
  const bool cells_changed =
      next_cells.size() != cells.size() or
      not std::equal(next_cells.begin(), next_cells.end(), cells.begin(), [](const auto& lhs, const auto& rhs) {
        return is_same_nr_cell(lhs.cell_global_id, rhs.cell_global_id);
      });
  cells           = std::move(next_cells);
  gnb_du_function = next_node;
  logger.debug("Updated the configuration structures of {} cells", cells.size());

  // The RIC Service Update of a new definition goes before the REPORTs of the change: a RIC learns of a new cell from
  // the RAN function definition before it receives the report of the cell. The update is scheduled on the
  // procedures of the E2 agent, and sent at once when no other procedure runs.
  if (cells_changed) {
    // The notification holds the mutex of the link, which guards the receivers.
    for (const auto& listener : definition_listeners) {
      listener.second();
    }
  }
  if (not changes.empty()) {
    // A listener may remove itself while it is called.
    const auto listeners = change_listeners;
    for (const auto& listener : listeners) {
      listener.second(changes);
    }
  }
}

/// Appends the change of one instance of a structure, if any.
static void add_change(std::vector<e2sm_ccc_cfg_change>&                 changes,
                       const std::optional<cell_global_id_c>&            cell,
                       std::string_view                                  name,
                       const std::optional<e2sm_ccc_ran_cfg_structure_c>& before,
                       const std::optional<e2sm_ccc_ran_cfg_structure_c>& after)
{
  e2sm_ccc_cfg_change change;
  change.cell               = cell;
  change.cfg_structure_name = std::string(name);
  change.old_values         = before;
  change.new_values         = after;
  if (not before.has_value()) {
    change.type = e2sm_ccc_cfg_change::type_t::addition;
  } else if (not after.has_value()) {
    change.type = e2sm_ccc_cfg_change::type_t::deletion;
  } else {
    const std::optional<nlohmann::ordered_json> old_json = e2sm_ccc_values_to_json(name, *before);
    const std::optional<nlohmann::ordered_json> new_json = e2sm_ccc_values_to_json(name, *after);
    if (not old_json.has_value() or not new_json.has_value()) {
      return;
    }
    change.changed_attributes = e2sm_ccc_changed_attributes(*old_json, *new_json);
    if (change.changed_attributes.empty()) {
      return;
    }
  }
  if (change.type != e2sm_ccc_cfg_change::type_t::modification) {
    // Every attribute of an instance that appears or disappears changes.
    const std::optional<nlohmann::ordered_json> json = e2sm_ccc_values_to_json(name, after.has_value() ? *after : *before);
    if (json.has_value()) {
      for (auto it = json->begin(); it != json->end(); ++it) {
        change.changed_attributes.push_back(it.key());
      }
    }
  }
  changes.push_back(std::move(change));
}

/// Returns a structure that holds an O-NRCellDU.
static e2sm_ccc_ran_cfg_structure_c wrap(const o_nr_cell_du_s& value)
{
  e2sm_ccc_ran_cfg_structure_c out;
  out.set_o_nr_cell_du() = value;
  return out;
}

/// Returns a structure that holds an O-BWP.
static e2sm_ccc_ran_cfg_structure_c wrap(const o_bwp_s& value)
{
  e2sm_ccc_ran_cfg_structure_c out;
  out.set_o_bwp() = value;
  return out;
}

void e2sm_ccc_du_cfg_provider_impl::find_changes(const std::vector<cell_cfg_structures>& next_cells,
                                                 const std::optional<o_gnb_du_function_s>& next_node,
                                                 std::vector<e2sm_ccc_cfg_change>&        changes) const
{
  std::optional<e2sm_ccc_ran_cfg_structure_c> node_before;
  std::optional<e2sm_ccc_ran_cfg_structure_c> node_after;
  if (gnb_du_function.has_value()) {
    node_before.emplace().set_o_gnb_du_function() = *gnb_du_function;
  }
  if (next_node.has_value()) {
    node_after.emplace().set_o_gnb_du_function() = *next_node;
  }
  if (node_before.has_value() or node_after.has_value()) {
    add_change(changes, std::nullopt, E2SM_CCC_GNB_DU_FUNCTION_NAME, node_before, node_after);
  }

  auto find_cell = [](const std::vector<cell_cfg_structures>& list, const cell_global_id_c& id) {
    return std::find_if(list.begin(), list.end(), [&id](const cell_cfg_structures& held) {
      return is_same_nr_cell(held.cell_global_id, id);
    });
  };
  // An O-BWP is told apart from the other instances of its cell by its context and by whether it is initial.
  auto same_bwp = [](const o_bwp_s& lhs, const o_bwp_s& rhs) {
    return lhs.bwp_context.value == rhs.bwp_context.value and lhs.is_init_bwp.value == rhs.is_init_bwp.value;
  };

  for (const cell_cfg_structures& next : next_cells) {
    const auto prev = find_cell(cells, next.cell_global_id);
    if (prev == cells.end()) {
      add_change(changes, next.cell_global_id, E2SM_CCC_NR_CELL_DU_NAME, std::nullopt, wrap(next.nr_cell_du));
      for (const o_bwp_s& bwp : next.bwps) {
        add_change(changes, next.cell_global_id, E2SM_CCC_BWP_NAME, std::nullopt, wrap(bwp));
      }
      continue;
    }
    add_change(changes, next.cell_global_id, E2SM_CCC_NR_CELL_DU_NAME, wrap(prev->nr_cell_du), wrap(next.nr_cell_du));
    for (const o_bwp_s& bwp : next.bwps) {
      const auto old_bwp = std::find_if(
          prev->bwps.begin(), prev->bwps.end(), [&](const o_bwp_s& held) { return same_bwp(held, bwp); });
      add_change(changes,
                 next.cell_global_id,
                 E2SM_CCC_BWP_NAME,
                 old_bwp != prev->bwps.end() ? std::optional<e2sm_ccc_ran_cfg_structure_c>(wrap(*old_bwp))
                                             : std::nullopt,
                 wrap(bwp));
    }
    for (const o_bwp_s& bwp : prev->bwps) {
      if (std::none_of(next.bwps.begin(), next.bwps.end(), [&](const o_bwp_s& held) { return same_bwp(held, bwp); })) {
        add_change(changes, next.cell_global_id, E2SM_CCC_BWP_NAME, wrap(bwp), std::nullopt);
      }
    }
  }
  for (const cell_cfg_structures& prev : cells) {
    if (find_cell(next_cells, prev.cell_global_id) == next_cells.end()) {
      add_change(changes, prev.cell_global_id, E2SM_CCC_NR_CELL_DU_NAME, wrap(prev.nr_cell_du), std::nullopt);
      for (const o_bwp_s& bwp : prev.bwps) {
        add_change(changes, prev.cell_global_id, E2SM_CCC_BWP_NAME, wrap(bwp), std::nullopt);
      }
    }
  }
}

bool e2sm_ccc_du_cfg_provider_impl::get_node_cfg_structures(const std::string&                         cfg_structure_name,
                                                            std::vector<e2sm_ccc_ran_cfg_structure_c>& values)
{
  values.clear();
  if (not cell_structures or not gnb_du_function.has_value() or
      not is_same_e2sm_ccc_name(cfg_structure_name, E2SM_CCC_GNB_DU_FUNCTION_NAME)) {
    return false;
  }
  values.emplace_back().set_o_gnb_du_function() = *gnb_du_function;
  return true;
}

uint64_t e2sm_ccc_du_cfg_provider_impl::add_change_listener(e2sm_ccc_cfg_change_listener listener)
{
  // Without the cell-level structures the provider builds nothing from the parameters of the DU.
  if (not cell_structures or not listener) {
    return 0;
  }
  const uint64_t id = next_listener_id++;
  change_listeners.emplace_back(id, std::move(listener));
  return id;
}

void e2sm_ccc_du_cfg_provider_impl::remove_change_listener(uint64_t id)
{
  change_listeners.erase(std::remove_if(change_listeners.begin(),
                                        change_listeners.end(),
                                        [id](const auto& listener) { return listener.first == id; }),
                         change_listeners.end());
}

uint64_t e2sm_ccc_du_cfg_provider_impl::add_definition_change_listener(std::function<void()> listener)
{
  if (not listener) {
    return 0;
  }
  // The receivers are added and removed by the E2 agents, from any thread, and called by a notification that holds the
  // mutex of the link.
  std::lock_guard<std::mutex> lock(link->mutex);
  const uint64_t              id = next_definition_listener_id++;
  definition_listeners.emplace_back(id, std::move(listener));
  return id;
}

void e2sm_ccc_du_cfg_provider_impl::remove_definition_change_listener(uint64_t id)
{
  std::lock_guard<std::mutex> lock(link->mutex);
  definition_listeners.erase(std::remove_if(definition_listeners.begin(),
                                            definition_listeners.end(),
                                            [id](const auto& listener) { return listener.first == id; }),
                             definition_listeners.end());
}

void e2sm_ccc_du_cfg_provider_impl::handle_slice_policy_change(const ran_functions::slice_policy_change& change)
{
  const cell_global_id_c      cell_global_id = make_cell_global_id(change.nr_cgi);
  std::lock_guard<std::mutex> lock(policy_mutex);
  auto                        cell =
      std::find_if(policy_cells.begin(), policy_cells.end(), [&cell_global_id](const policy_cell_state& state) {
        return is_same_nr_cell(state.cell_global_id, cell_global_id);
      });
  if (cell == policy_cells.end()) {
    return;
  }
  cell->nof_prbs = change.nof_prbs;
  for (const ran_functions::slice_policy_member_change& changed : change.members) {
    auto member = std::find_if(cell->members.begin(), cell->members.end(), [&changed](const policy_member_state& s) {
      return s.member == changed.member;
    });
    if (member == cell->members.end()) {
      cell->members.push_back(policy_member_state{changed.member, changed.after, changed.after_ratios});
    } else {
      member->limits = changed.after;
      member->ratios = changed.after_ratios;
    }
  }
}

bool e2sm_ccc_du_cfg_provider_impl::get_core_rrm_policy_ratios(const cell_global_id_c&                    cell,
                                                               std::vector<e2sm_ccc_ran_cfg_structure_c>& values)
{
  if (slice_policy == nullptr) {
    return false;
  }
  // The core finds the changes, the expiry of a validity among them, when someone collects the outcomes of the
  // scheduler. It never blocks on the scheduler, and calls the listener of this provider from this thread.
  slice_policy->poll();

  std::lock_guard<std::mutex> lock(policy_mutex);
  const auto                  it = std::find_if(
      policy_cells.begin(), policy_cells.end(), [&cell](const policy_cell_state& state) {
        return is_same_nr_cell(state.cell_global_id, cell);
      });
  if (it == policy_cells.end()) {
    return false;
  }
  for (const policy_member_state& member : it->members) {
    values.emplace_back().set_o_rrm_policy_ratio() =
        make_rrm_policy_ratio(member.member, e2sm_ccc_ratios_of(member.limits, member.ratios, it->nof_prbs));
  }
  return true;
}
