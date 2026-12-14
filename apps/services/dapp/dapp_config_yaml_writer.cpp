// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "dapp_config_yaml_writer.h"
#include "apps/helpers/network/authority_config_yaml_writer.h"
#include "fmt/format.h"
#include <chrono>

using namespace ocudu::app_services;

namespace {

const char* placement_name(ocudu_dapp_placement_v1 placement) noexcept
{
  switch (placement) {
    case OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1:
      return "in_process";
    case OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1:
      return "out_of_process";
  }
  return "invalid";
}

const char* backend_name(ocudu::dapp::management::backend backend) noexcept
{
  switch (backend) {
    case ocudu::dapp::management::backend::cpu:
      return "cpu";
    case ocudu::dapp::management::backend::cuda:
      return "cuda";
    case ocudu::dapp::management::backend::other_accelerator:
      return "other_accelerator";
  }
  return "invalid";
}

const char* target_name(dapp_initial_instance_target target) noexcept
{
  switch (target) {
    case dapp_initial_instance_target::shadow:
      return "shadow";
    case dapp_initial_instance_target::active:
      return "active";
  }
  return "invalid";
}

YAML::Node initial_instance_node(const dapp_initial_instance_config& config)
{
  YAML::Node node;
  node["package_manifest"]     = config.package_manifest;
  node["placement"]            = placement_name(config.placement);
  node["backend"]              = backend_name(config.backend);
  node["target"]               = target_name(config.target);
  node["lifecycle_timeout_ms"] = config.lifecycle_timeout.count();
  return node;
}

} // namespace

void ocudu::app_services::fill_dapp_service_config_in_yaml_schema(YAML::Node&                               node,
                                                                  const std::optional<dapp_service_config>& config)
{
  if (!config) {
    return;
  }

  YAML::Node dapp                     = node["dapp"];
  dapp["catalog_root"]                = config->catalog_root;
  dapp["native_preflight_helper"]     = config->native_preflight_helper;
  dapp["native_preflight_timeout_ms"] = config->native_preflight_timeout.count();
  dapp["package_signature_mode"] =
      config->package_signatures.mode == ocudu::dapp::package_signature_mode::required ? "required" : "allow_unsigned";
  if (!config->package_signatures.trust_store_path.empty()) {
    dapp["package_trust_store"] = config->package_signatures.trust_store_path;
  }
  dapp["minimum_trust_policy_epoch"]              = config->package_signatures.minimum_policy_epoch;
  dapp["max_transactions"]                        = config->maximum_transactions;
  dapp["max_queued_jobs"]                         = config->maximum_queued_jobs;
  dapp["max_retained_jobs"]                       = config->maximum_retained_jobs;
  dapp["max_scheduler_ul_prbs_avoided"]           = config->max_scheduler_ul_prbs_avoided;
  dapp["pusch_route_slots"]                       = config->pusch_route_slots;
  dapp["scheduler_evaluation_only"]               = config->scheduler_evaluation_only;
  dapp["scheduler_allow_mcs"]                     = config->scheduler_allow_mcs;
  dapp["scheduler_allow_prb_limits"]              = config->scheduler_allow_prb_limits;
  dapp["scheduler_allow_prb_preference"]          = config->scheduler_allow_prb_preference;
  dapp["scheduler_allow_prb_assignment"]          = config->scheduler_allow_prb_assignment;
  dapp["scheduler_allow_tpc"]                     = config->scheduler_allow_tpc;
  dapp["scheduler_allow_layers"]                  = config->scheduler_allow_layers;
  dapp["scheduler_allow_beam"]                    = config->scheduler_allow_beam;
  dapp["scheduler_max_beam_id"]                   = config->scheduler_max_beam_id;
  dapp["scheduler_max_mcs_delta_from_host"]       = config->scheduler_max_mcs_delta_from_host;
  dapp["class_c_process_ring_slots"]              = config->class_c_process.ring_slots;
  dapp["class_c_process_payload_capacity_bytes"]  = config->class_c_process.payload_capacity_bytes;
  dapp["class_c_process_startup_timeout_ms"]      = config->class_c_process.startup_timeout.count();
  dapp["class_c_process_stop_timeout_ms"]         = config->class_c_process.stop_timeout.count();
  dapp["class_c_process_restart_backoff_ms"]      = config->class_c_process.restart_backoff.count();
  dapp["class_c_process_heartbeat_period_ms"]     = config->class_c_process.heartbeat_period.count();
  dapp["class_c_process_heartbeat_timeout_ms"]    = config->class_c_process.heartbeat_timeout.count();
  dapp["class_c_process_management_timeout_ms"]   = config->class_c_process.management_timeout.count();
  dapp["class_c_process_max_address_space_bytes"] = config->class_c_process.maximum_address_space_bytes;
  dapp["class_c_process_max_core_file_bytes"]     = config->class_c_process.maximum_core_file_bytes;
  dapp["class_c_process_require_seccomp_filter"]  = config->class_c_process.require_seccomp_filter;
  dapp["class_c_process_max_open_files"]          = config->class_c_process.maximum_open_files;
  dapp["class_c_process_max_restart_attempts"]    = config->class_c_process.maximum_restart_attempts;
  dapp["quiet_max_retained_prb_slots"]            = config->quiet_reservation.maximum_retained_prb_slots;
  dapp["quiet_max_prbs_per_slot"]                 = config->quiet_reservation.maximum_prbs_per_slot;
  dapp["quiet_duty_window_slots"]                 = config->quiet_reservation.duty_cycle_window_slots;
  dapp["quiet_max_prb_slots_per_window"]          = config->quiet_reservation.maximum_prb_slots_per_window;
  dapp["quiet_max_source_prb_slots_per_window"]   = config->quiet_reservation.maximum_source_prb_slots_per_window;
  if (!config->package_manifests.empty()) {
    YAML::Node manifests = dapp["package_manifests"];
    for (const auto& manifest : config->package_manifests) {
      manifests.push_back(manifest);
    }
  }
  if (!config->initial_instances.empty()) {
    YAML::Node instances = dapp["initial_instances"];
    for (const auto& instance : config->initial_instances) {
      instances.push_back(initial_instance_node(instance));
    }
  }
  if (config->portable_e3_data) {
    YAML::Node portable                = dapp["portable_e3_data"];
    portable["maximum_subscriptions"]  = config->portable_e3_data->maximum_subscriptions;
    portable["maximum_retained_bytes"] = config->portable_e3_data->maximum_retained_bytes;
    portable["maximum_object_bytes"]   = config->portable_e3_data->maximum_object_bytes;
    portable["maximum_metadata_bytes"] = config->portable_e3_data->maximum_metadata_bytes;
    portable["minimum_chunk_bytes"]    = config->portable_e3_data->minimum_chunk_bytes;
    portable["maximum_chunk_bytes"]    = config->portable_e3_data->maximum_chunk_bytes;
    portable["minimum_lease_us"]       = config->portable_e3_data->minimum_lease_us;
    portable["maximum_lease_us"]       = config->portable_e3_data->maximum_lease_us;
  }
  dapp["telemetry_pusch_symbols_min_interval_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_symbols_minimum_interval).count();
  dapp["telemetry_pusch_crc_min_interval_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_crc_minimum_interval).count();
  dapp["telemetry_srs_channel_min_interval_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.srs_channel_minimum_interval).count();
  dapp["telemetry_pusch_dmrs_min_interval_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_dmrs_minimum_interval).count();
  dapp["telemetry_pusch_symbols_hard_floor_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_symbols_hard_floor).count();
  dapp["telemetry_pusch_crc_hard_floor_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_crc_hard_floor).count();
  dapp["telemetry_srs_channel_hard_floor_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.srs_channel_hard_floor).count();
  dapp["telemetry_pusch_dmrs_hard_floor_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_dmrs_hard_floor).count();
  dapp["telemetry_pusch_grid_min_interval_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_grid_minimum_interval).count();
  dapp["telemetry_pusch_grid_hard_floor_ms"] =
      std::chrono::duration_cast<std::chrono::milliseconds>(config->telemetry.pusch_grid_hard_floor).count();
  if (config->e3ap_sctp) {
    YAML::Node e3ap                        = dapp["e3ap_sctp"];
    e3ap["bind_address"]                   = config->e3ap_sctp->bind_address;
    e3ap["port"]                           = config->e3ap_sctp->port;
    e3ap["maximum_associations"]           = config->e3ap_sctp->maximum_associations;
    e3ap["idle_timeout_ms"]                = config->e3ap_sctp->idle_timeout.count();
    e3ap["setup_timeout_ms"]               = config->e3ap_sctp->setup_timeout.count();
    e3ap["maximum_subscriptions_per_dapp"] = config->e3ap_sctp->maximum_subscriptions_per_dapp;
    e3ap["ran_identifier"]                 = config->e3ap_sctp->ran_identifier;
    e3ap["ran_events"]                     = config->e3ap_sctp->ran_events;
    e3ap["seam_poll_period_us"]            = config->e3ap_sctp->seam_poll_period.count();
    e3ap["indication_period_us"]           = config->e3ap_sctp->indication_period.count();
    e3ap["llc"]                            = config->e3ap_sctp->llc;
    e3ap["llc_control"]                    = config->e3ap_sctp->llc_control;
    e3ap["llc_delegation_timeout_slots"]   = config->e3ap_sctp->llc_delegation_timeout_slots;
    e3ap["llc_minimum_lead_slots"]         = config->e3ap_sctp->llc_minimum_lead_slots;
    e3ap["kpm"]                            = config->e3ap_sctp->kpm;
    e3ap["rc_control"]                     = config->e3ap_sctp->rc_control;
    e3ap["rc_minimum_lead_slots"]          = config->e3ap_sctp->rc_minimum_lead_slots;
    e3ap["rc_reports"]                     = config->e3ap_sctp->rc_reports;
    e3ap["message_copy"]                   = config->e3ap_sctp->message_copy;
    e3ap["isac"]                           = config->e3ap_sctp->isac;
    e3ap["isac_default_interval_us"]       = config->e3ap_sctp->isac_default_interval.count();
    e3ap["isac_hard_floor_interval_us"]    = config->e3ap_sctp->isac_hard_floor_interval.count();
    e3ap["isac_tasks"]                     = config->e3ap_sctp->isac_tasks;
    e3ap["isac_minimum_lead_slots"]        = config->e3ap_sctp->isac_minimum_lead_slots;
    e3ap["isac_air_lead_slots"]            = config->e3ap_sctp->isac_air_lead_slots;
    e3ap["isac_budget_window_slots"]       = config->e3ap_sctp->isac_budget_window_slots;
    e3ap["isac_maximum_muted_permille"]    = config->e3ap_sctp->isac_maximum_muted_permille;
    e3ap["isac_maximum_quiet_prbs"]        = config->e3ap_sctp->isac_maximum_quiet_prbs;
    e3ap["spectrum_sm"]                    = config->e3ap_sctp->spectrum_sm;
    e3ap["data_channel"]                   = config->e3ap_sctp->data_channel;
    e3ap["data_channel_path"]              = config->e3ap_sctp->data_channel_path;
    e3ap["data_channel_mode"]              = fmt::format("{:04o}", config->e3ap_sctp->data_channel_mode);
    if (config->e3ap_sctp->data_channel_uid) {
      e3ap["data_channel_uid"] = *config->e3ap_sctp->data_channel_uid;
    }
    e3ap["shared_region_rows"]                = config->e3ap_sctp->shared_region_rows;
    e3ap["shared_region_row_retention_us"]    = config->e3ap_sctp->shared_region_row_retention.count();
    e3ap["shared_region_budget_mib"]          = config->e3ap_sctp->shared_region_budget_mib;
    e3ap["shared_regions_per_dapp"]           = config->e3ap_sctp->shared_regions_per_dapp;
    e3ap["shared_region_budget_per_dapp_mib"] = config->e3ap_sctp->shared_region_budget_per_dapp_mib;
    {
      const auto& security             = config->e3ap_sctp->security;
      YAML::Node  security_node        = e3ap["security"];
      security_node["bypass"]          = security.bypass;
      security_node["isolate_regions"] = security.isolate_regions == dapp_region_isolation::on    ? "on"
                                         : security.isolate_regions == dapp_region_isolation::off ? "off"
                                                                                                  : "auto";
      if (security.dtls) {
        YAML::Node dtls              = security_node["dtls"];
        dtls["certificate"]          = security.dtls->certificate;
        dtls["private_key"]          = security.dtls->private_key;
        dtls["ca_certificates"]      = security.dtls->ca_certificates;
        dtls["handshake_timeout_ms"] = security.dtls->handshake_timeout.count();
      }
      ocudu::fill_authority_config_in_yaml_schema(security_node, security.authority);
    }
    if (!config->e3ap_sctp->allowed_peers.empty()) {
      YAML::Node peers = e3ap["allowed_peers"];
      for (const auto& peer : config->e3ap_sctp->allowed_peers) {
        peers.push_back(peer);
      }
    }
  }
  if (config->sensing_slots) {
    YAML::Node sensing                = dapp["sensing_slots"];
    sensing["period_slots"]           = config->sensing_slots->schedule.period_slots;
    sensing["slot_offset"]            = config->sensing_slots->schedule.slot_offset;
    sensing["duration_slots"]         = config->sensing_slots->schedule.duration_slots;
    sensing["quiet_pusch"]            = config->sensing_slots->quiet_pusch;
    sensing["portable_spectrum_only"] = config->sensing_slots->portable_spectrum_only;
  }
  if (!config->local_e3) {
    return;
  }

  YAML::Node local            = dapp["local_e3"];
  local["socket_path"]        = config->local_e3->socket_path;
  local["request_timeout_ms"] = config->local_e3->request_timeout.count();
  if (config->local_e3->allowed_uid) {
    local["allowed_uid"] = static_cast<uint64_t>(*config->local_e3->allowed_uid);
  }
}
