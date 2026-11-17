// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2sm_ccc_du_cfg_provider_impl.h"
#include "e2sm_ccc_cfg_defs.h"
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

/// Checks if two global IDs name the same NR cell.
static bool is_same_nr_cell(const cell_global_id_c& lhs, const cell_global_id_c& rhs)
{
  if (lhs.type() != cell_global_id_c::types::nr_cgi or rhs.type() != cell_global_id_c::types::nr_cgi) {
    return false;
  }
  const nr_cgi_s& lhs_cgi = lhs.nr_cgi();
  const nr_cgi_s& rhs_cgi = rhs.nr_cgi();
  return lhs_cgi.plmn_id.mcc.to_string() == rhs_cgi.plmn_id.mcc.to_string() and
         lhs_cgi.plmn_id.mnc.to_string() == rhs_cgi.plmn_id.mnc.to_string() and
         lhs_cgi.nr_cell_id.to_number() == rhs_cgi.nr_cell_id.to_number();
}

/// Returns the operationalState of a DU cell.
static operational_state_e to_operational_state(cell_state_t state)
{
  operational_state_e out;
  out.value = state == cell_state_t::inactive ? operational_state_opts::disabled : operational_state_opts::enabled;
  return out;
}

/// Returns the administrativeState of a DU cell.
static administrative_state_e to_administrative_state(cell_state_t state)
{
  administrative_state_e out;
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
  out.administrative_state         = to_administrative_state(cell.state);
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

/// Returns the smallest ratio of the PRBs of a cell, in percent, that gives a number of PRBs.
static int64_t to_rrm_policy_ratio(unsigned nof_rbs, unsigned nof_cell_prbs)
{
  if (nof_cell_prbs == 0) {
    return 0;
  }
  // The DU rounds down when it turns a ratio into PRBs, so a ratio rounded up gives back the same PRB limit when the
  // RIC writes it back.
  uint64_t ratio = (100 * uint64_t{nof_rbs} + nof_cell_prbs - 1) / nof_cell_prbs;
  return std::min<uint64_t>(ratio, 100);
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

e2sm_ccc_du_cfg_provider_impl::e2sm_ccc_du_cfg_provider_impl(const e2ap_config& e2ap_cfg, task_executor& e2_exec_) :
  gnb_id_bit_length(e2ap_cfg.gnb_id.bit_length), e2_exec(e2_exec_), logger(ocudulog::fetch_basic_logger("E2SM-CCC"))
{
}

e2sm_ccc_du_cfg_provider_impl::~e2sm_ccc_du_cfg_provider_impl()
{
  // The notifications that wait for the E2 execution context refer to this provider.
  stop_ctrl.stop();
}

std::vector<std::string> e2sm_ccc_du_cfg_provider_impl::get_supported_cfg_structure_names(e2sm_ccc_cfg_level level)
{
  std::vector<std::string> names;
  for (const e2sm_ccc_cfg_structure_t& cfg_structure : get_e2sm_ccc_cfg_structures()) {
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
  if (cfg_structure == nullptr) {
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
    for (const o_rrm_policy_ratio_s& rrm_policy_ratio : it->rrm_policy_ratios) {
      values.emplace_back().set_o_rrm_policy_ratio() = rrm_policy_ratio;
    }
  }
  return not values.empty();
}

void e2sm_ccc_du_cfg_provider_impl::on_new_param_report(const odu::du_param_report& report)
{
  stop_event_token token = stop_ctrl.get_token();
  if (token.is_stop_requested()) {
    return;
  }
  // The token makes the destructor wait until the E2 execution context has handled the notification.
  if (not e2_exec.defer([this, report, token = std::move(token)]() { handle_param_report(report); })) {
    logger.warning("Discarded the parameters of the DU cells. Cause: the E2 executor did not accept them");
  }
}

void e2sm_ccc_du_cfg_provider_impl::handle_param_report(const odu::du_param_report& report)
{
  cells.clear();
  for (const odu::du_cell_param_report& cell : report.cells) {
    cell_cfg_structures& out = cells.emplace_back();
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
  logger.debug("Updated the cell-level configuration structures of {} cells", cells.size());
}
