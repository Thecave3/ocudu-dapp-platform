// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_config_yaml_writer.h"
#include "apps/helpers/e2/e2_appconfig.h"
#include "apps/helpers/network/authority_config_yaml_writer.h"
#include "apps/helpers/network/sctp_config_yaml_writer.h"

using namespace ocudu;

void ocudu::fill_e2_config_in_yaml_schema(YAML::Node node, const e2_config& config)
{
  node["addrs"]      = config.ip_addrs;
  node["port"]       = config.port;
  node["bind_addrs"] = config.bind_addrs;
  fill_sctp_config_in_yaml_schema(node, config.sctp);
  node["e2_removal_on_stop"]            = config.e2_removal_on_stop;
  node["e2sm_kpm_enabled"]              = config.e2sm_kpm_enabled;
  node["e2sm_kpm_advertise_bin_ranges"] = config.e2sm_kpm_advertise_bin_ranges;
  if (not config.functions.empty()) {
    node["functions"] = config.functions;
  }
  node["e2sm_rc_enabled"]                   = config.e2sm_rc_enabled;
  node["e2sm_rc_message_copy"]              = config.e2sm_rc_message_copy;
  node["e2sm_ccc_enabled"]                  = config.e2sm_ccc_enabled;
  node["e2sm_ccc_cell_structures"]          = config.e2sm_ccc_cell_structures;
  node["e2sm_dapp_enabled"]                 = config.e2sm_dapp_enabled;
  node["e2sm_llc_enabled"]                  = config.e2sm_llc_enabled;
  node["e2sm_llc_control_enabled"]          = config.e2sm_llc_control_enabled;
  node["e2sm_llc_delegation_timeout_slots"] = config.e2sm_llc_delegation_timeout_slots;
  node["e2sm_llc_minimum_lead_slots"]       = config.e2sm_llc_minimum_lead_slots;
  node["tx_non_blocking"]                   = config.tx_non_blocking;
  node["tx_max_pending_indications"]        = config.tx_max_pending_indications;
  node["tx_stale_report_periods"]           = config.tx_stale_report_periods;
  node["tx_stale_report_min_age_ms"]        = config.tx_stale_report_min_age_ms;
  node["tx_stale_report_max_age_ms"]        = config.tx_stale_report_max_age_ms;
  if (not config.dtls.cert_filename.empty()) {
    YAML::Node dtls          = node["dtls"];
    dtls["cert_filename"]    = config.dtls.cert_filename;
    dtls["key_filename"]     = config.dtls.key_filename;
    dtls["ca_cert_filename"] = config.dtls.ca_cert_filename;
    dtls["ric_name"]         = config.ric_name;
  }
  if (config.bulk.enabled) {
    YAML::Node bulk           = node["bulk"];
    bulk["enabled"]           = config.bulk.enabled;
    bulk["data_channel_path"] = config.bulk.data_channel_path;
    bulk["data_channel_mode"] = config.bulk.data_channel_mode;
    if (config.bulk.allowed_uid.has_value()) {
      bulk["allowed_uid"] = *config.bulk.allowed_uid;
    }
    bulk["rows"]             = config.bulk.rows;
    bulk["row_kib"]          = config.bulk.row_kib;
    bulk["row_retention_us"] = config.bulk.row_retention_us;
    bulk["budget_mib"]       = config.bulk.budget_mib;
    bulk["token_lifetime_s"] = config.bulk.token_lifetime_s;
  }
  for (const e2_ric_appconfig& ric : config.rics) {
    YAML::Node item;
    item["addrs"] = ric.ip_addrs;
    item["port"]  = ric.port;
    if (not ric.bind_addrs.empty()) {
      item["bind_addrs"] = ric.bind_addrs;
    }
    if (not ric.ric_name.empty()) {
      item["ric_name"] = ric.ric_name;
    }
    if (not ric.functions.empty()) {
      item["functions"] = ric.functions;
    }
    if (ric.e2sm_ccc_cell_structures.has_value()) {
      item["e2sm_ccc_cell_structures"] = *ric.e2sm_ccc_cell_structures;
    }
    if (ric.e2sm_kpm_advertise_bin_ranges.has_value()) {
      item["e2sm_kpm_advertise_bin_ranges"] = *ric.e2sm_kpm_advertise_bin_ranges;
    }
    node["rics"].push_back(item);
  }
  if (not config.authority.roles.empty() or not config.authority.bindings.empty() or
      not config.authority.default_role.empty()) {
    fill_authority_config_in_yaml_schema(node["security"], config.authority);
  }
}
