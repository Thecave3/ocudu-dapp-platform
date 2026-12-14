// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "dapp_config_cli11_schema.h"
#include "apps/helpers/network/authority_cli11_schema.h"
#include "ocudu/ran/resource_block.h"
#include "ocudu/support/cli11_utils.h"
#include "ocudu/support/config_parsers.h"
#include <sstream>

using namespace ocudu;
using namespace ocudu::app_services;

namespace {

void configure_local_e3(CLI::App& app, std::optional<dapp_local_e3_config>& config)
{
  config.emplace();
  add_option(app, "--socket_path", config->socket_path, "Absolute path of the credentialed local E3 socket")
      ->required();
  app.add_option_function<uint32_t>(
      "--allowed_uid",
      [&config](uint32_t value) { config->allowed_uid = static_cast<uid_t>(value); },
      "UID permitted to use the local E3 socket; defaults to the DU effective UID");
  app.add_option_function<uint32_t>(
         "--request_timeout_ms",
         [&config](uint32_t value) { config->request_timeout = std::chrono::milliseconds(value); },
         "Maximum time for one local E3 request")
      ->default_str(std::to_string(config->request_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
}

void configure_portable_e3_data(CLI::App& app, std::optional<dapp_portable_e3_data_config>& config)
{
  config.emplace();
  add_option(app, "--maximum_subscriptions", config->maximum_subscriptions, "Maximum live portable data subscriptions")
      ->capture_default_str()
      ->check(CLI::Range(1U, 32U));
  add_option(app, "--maximum_retained_bytes", config->maximum_retained_bytes, "Total preallocated payload queue bytes")
      ->capture_default_str()
      ->check(CLI::Range(UINT64_C(1048576), UINT64_C(1073741824)));
  add_option(app, "--maximum_object_bytes", config->maximum_object_bytes, "Largest tensor admitted to E3 chunking")
      ->capture_default_str()
      ->check(CLI::Range(1U, 64U * 1024U * 1024U));
  add_option(app, "--maximum_metadata_bytes", config->maximum_metadata_bytes, "Largest FlatBuffers metadata envelope")
      ->capture_default_str()
      ->check(CLI::Range(1024U, 64U * 1024U));
  add_option(app, "--minimum_chunk_bytes", config->minimum_chunk_bytes, "Smallest negotiable APER tensor chunk")
      ->capture_default_str()
      ->check(CLI::Range(1024U, 64U * 1024U));
  add_option(app, "--maximum_chunk_bytes", config->maximum_chunk_bytes, "Largest negotiable APER tensor chunk")
      ->capture_default_str()
      ->check(CLI::Range(1024U, 64U * 1024U));
  add_option(app, "--minimum_lease_us", config->minimum_lease_us, "Shortest subscription liveness lease")
      ->capture_default_str()
      ->check(CLI::Range(UINT64_C(1), UINT64_C(60000000)));
  add_option(app, "--maximum_lease_us", config->maximum_lease_us, "Longest subscription liveness lease")
      ->capture_default_str()
      ->check(CLI::Range(UINT64_C(1), UINT64_C(60000000)));
}

void configure_e3ap_sctp(CLI::App& app, std::optional<dapp_e3ap_sctp_config>& config)
{
  config.emplace();
  add_option(app, "--bind_address", config->bind_address, "Literal IPv4/IPv6 address for the E3AP SCTP listener")
      ->capture_default_str();
  add_option(app, "--port", config->port, "SCTP port for E3AP (E3AP-OCUDU-V1)")
      ->capture_default_str()
      ->check(CLI::Range(1U, 65535U));
  add_option(app, "--allowed_peers", config->allowed_peers, "Peer addresses admitted after accept; empty admits all");
  add_option(app, "--maximum_associations", config->maximum_associations, "Concurrent dApp associations")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1024U));
  app.add_option_function<uint32_t>(
         "--idle_timeout_ms",
         [&config](uint32_t value) { config->idle_timeout = std::chrono::milliseconds(value); },
         "Close associations quiet for longer than this")
      ->default_str(std::to_string(config->idle_timeout.count()))
      ->check(CLI::Range(1000U, 3600000U));
  app.add_option_function<uint32_t>(
         "--setup_timeout_ms",
         [&config](uint32_t value) { config->setup_timeout = std::chrono::milliseconds(value); },
         "Close associations that do not complete E3 setup within this time")
      ->default_str(std::to_string(config->setup_timeout.count()))
      ->check(CLI::Range(100U, 600000U));
  add_option(app,
             "--maximum_subscriptions_per_dapp",
             config->maximum_subscriptions_per_dapp,
             "Subscriptions admitted per dApp association")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1024U));
  add_option(app, "--ran_identifier", config->ran_identifier, "RAN identifier returned in E3 setup responses")
      ->capture_default_str();
  add_option(app,
             "--ran_events",
             config->ran_events,
             "Serve RAN function 17 (E3SM-OCUDU-RAN-EVENTS): RAN seams and slot snapshots for subscribed dApps")
      ->capture_default_str();
  app.add_option_function<uint32_t>(
         "--seam_poll_period_us",
         [&config](uint32_t value) { config->seam_poll_period = std::chrono::microseconds(value); },
         "Period at which the records of the armed seams are handed to RAN function 17")
      ->default_str(std::to_string(config->seam_poll_period.count()))
      ->check(CLI::Range(100U, 100000U));
  app.add_option_function<uint32_t>(
         "--indication_period_us",
         [&config](uint32_t value) { config->indication_period = std::chrono::microseconds(value); },
         "Longest an object waits in the E3 agent before it is sent to a subscribed dApp")
      ->default_str(std::to_string(config->indication_period.count()))
      ->check(CLI::Range(100U, 100000U));
  add_option(app,
             "--llc",
             config->llc,
             "Serve RAN function 13 (E3SM-LLC): the REPORT services of O-RAN E2SM-LLC for subscribed dApps")
      ->capture_default_str();
  add_option(app,
             "--llc_control",
             config->llc_control,
             "Accept the controls of RAN function 13: dApps may take DL logical channels from the scheduler of the DU")
      ->capture_default_str();
  add_option(app,
             "--llc_delegation_timeout_slots",
             config->llc_delegation_timeout_slots,
             "Slots without a grant of the dApp after which the DU takes the delegated logical channels of a UE back "
             "(0: never)")
      ->capture_default_str()
      ->check(CLI::Range(0U, 1000000U));
  add_option(app,
             "--llc_minimum_lead_slots",
             config->llc_minimum_lead_slots,
             "Smallest distance in slots between the arrival of a control of RAN function 13 and its first slot")
      ->capture_default_str()
      ->check(CLI::Range(1U, 20480U));
  add_option(app,
             "--kpm",
             config->kpm,
             "Serve RAN function 14 (E3SM-KPM): the REPORT services of O-RAN E2SM-KPM for subscribed dApps")
      ->capture_default_str();
  add_option(app,
             "--rc_control",
             config->rc_control,
             "Serve RAN function 15 (E3SM-RC): dApps may set the PRB quota of slices at a target slot")
      ->capture_default_str();
  add_option(app,
             "--rc_reports",
             config->rc_reports,
             "Serve the E2SM-RC REPORT services of the node (styles 2, 4 and 5; style 1 with message_copy) through RAN "
             "function 15")
      ->capture_default_str();
  add_option(app,
             "--message_copy",
             config->message_copy,
             "Offer copies of the RRC, F1AP, NGAP, E1AP and XnAP messages of the CU-CP (RAN function 17 stream "
             "msg.copy, E2SM-RC REPORT style 1). The copies carry UE identities and NAS messages")
      ->capture_default_str();
  add_option(app,
             "--rc_minimum_lead_slots",
             config->rc_minimum_lead_slots,
             "Smallest distance in slots between the arrival of a control of RAN function 15 and its target slot")
      ->capture_default_str()
      ->check(CLI::Range(1U, 20480U));
  add_option(app,
             "--isac",
             config->isac,
             "Serve RAN function 12 (E3SM-ISAC): sensing products of the uplink grid and of the SRS channel estimates")
      ->capture_default_str();
  app.add_option_function<uint32_t>(
         "--isac_default_interval_us",
         [&config](uint32_t value) { config->isac_default_interval = std::chrono::microseconds(value); },
         "Interval between two records of a sensing product when a subscription states none")
      ->default_str(std::to_string(config->isac_default_interval.count()))
      ->check(CLI::Range(0U, 60000000U));
  app.add_option_function<uint32_t>(
         "--isac_hard_floor_interval_us",
         [&config](uint32_t value) { config->isac_hard_floor_interval = std::chrono::microseconds(value); },
         "Shortest interval between two records of a sensing product that a subscription may ask for")
      ->default_str(std::to_string(config->isac_hard_floor_interval.count()))
      ->check(CLI::Range(0U, 60000000U));
  add_option(app,
             "--isac_tasks",
             config->isac_tasks,
             "Let dApps set the sensing tasks of RAN function 12: quiet windows and the sensing-slot schedule")
      ->capture_default_str();
  add_option(app,
             "--isac_minimum_lead_slots",
             config->isac_minimum_lead_slots,
             "Smallest distance in slots between the arrival of a sensing task and the slot at which the scheduler "
             "takes it up")
      ->capture_default_str()
      ->check(CLI::Range(1U, 20480U));
  add_option(app,
             "--isac_air_lead_slots",
             config->isac_air_lead_slots,
             "Largest distance in slots between a scheduling decision and the uplink slot that it allocates")
      ->capture_default_str()
      ->check(CLI::Range(0U, 1024U));
  add_option(app,
             "--isac_budget_window_slots",
             config->isac_budget_window_slots,
             "Slots over which the share of the uplink that sensing tasks mute is counted")
      ->capture_default_str()
      ->check(CLI::Range(1U, 10240U));
  add_option(app,
             "--isac_maximum_muted_permille",
             config->isac_maximum_muted_permille,
             "Largest share of the uplink RBs of a budget window that sensing tasks may mute, in thousandths")
      ->capture_default_str()
      ->check(CLI::Range(0U, 1000U));
  add_option(app,
             "--isac_maximum_quiet_prbs",
             config->isac_maximum_quiet_prbs,
             "Largest number of RBs that a quiet window may mute in one slot")
      ->capture_default_str()
      ->check(CLI::Range(0U, 275U));
  add_option(app,
             "--spectrum_sm",
             config->spectrum_sm,
             "Serve RAN function 1 (the Spectrum service model of the OpenAirInterface dApp framework) over RAN "
             "function 12")
      ->capture_default_str();
  add_option(app,
             "--data_channel",
             config->data_channel,
             "Serve the local data channel that hands dApps the descriptors of their shared regions; without it no "
             "dApp is granted delivery by reference")
      ->capture_default_str();
  add_option(app,
             "--data_channel_path",
             config->data_channel_path,
             "Address of the data channel socket: empty for an abstract address of the network namespace, or a path "
             "in the file system for dApps in other containers")
      ->capture_default_str();
  app.add_option_function<std::string>(
         "--data_channel_mode",
         [&config](const std::string& value) { config->data_channel_mode = std::stoul(value, nullptr, 8); },
         "File mode of a data channel socket in the file system, in octal")
      ->default_str("0660")
      ->check(CLI::Validator(
          [](std::string& value) {
            return value.empty() || value.size() > 4 || value.find_first_not_of("01234567") != std::string::npos
                       ? std::string("the mode is one to four octal digits")
                       : std::string();
          },
          "OCTAL"));
  app.add_option_function<uint32_t>(
      "--data_channel_uid",
      [&config](uint32_t value) { config->data_channel_uid = value; },
      "User that a peer of the data channel must run as; absent admits every user that can reach the socket");
  add_option(app, "--shared_region_rows", config->shared_region_rows, "Rows of a shared region; each holds one object")
      ->capture_default_str()
      ->check(CLI::Range(1U, 64U));
  app.add_option_function<uint32_t>(
         "--shared_region_row_retention_us",
         [&config](uint32_t value) { config->shared_region_row_retention = std::chrono::microseconds(value); },
         "Shortest time for which a row of a shared region keeps an object; zero gives no such guarantee")
      ->default_str(std::to_string(config->shared_region_row_retention.count()))
      ->check(CLI::Range(0U, 1000000U));
  add_option(app,
             "--shared_region_budget_mib",
             config->shared_region_budget_mib,
             "Memory of all shared regions together, in MiB")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1024U));
  add_option(app, "--shared_regions_per_dapp", config->shared_regions_per_dapp, "Shared regions that one dApp may hold")
      ->capture_default_str()
      ->check(CLI::Range(1U, 64U));
  add_option(app,
             "--shared_region_budget_per_dapp_mib",
             config->shared_region_budget_per_dapp_mib,
             "Memory of the shared regions that one dApp may hold, in MiB")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1024U));
}

void configure_e3ap_dtls(CLI::App& app, dapp_e3ap_security_config& security)
{
  security.dtls.emplace();
  auto& dtls = *security.dtls;
  add_option(app, "--certificate", dtls.certificate, "Certificate of the gNB, PEM")->required();
  add_option(app, "--private_key", dtls.private_key, "Private key of the gNB, PEM")->required();
  add_option(app, "--ca_certificates", dtls.ca_certificates, "Authorities that sign the certificates of the dApps, PEM")
      ->required();
  app.add_option_function<uint32_t>(
         "--handshake_timeout_ms",
         [&dtls](uint32_t value) { dtls.handshake_timeout = std::chrono::milliseconds(value); },
         "Time that a new association has to complete the DTLS handshake")
      ->default_str(std::to_string(dtls.handshake_timeout.count()))
      ->check(CLI::Range(100U, 60000U));
}

void configure_e3ap_security(CLI::App& app, dapp_e3ap_security_config& security)
{
  add_option(app,
             "--bypass",
             security.bypass,
             "Turn the roles off: every dApp holds every function, the management function and the message copies "
             "included. For tests only")
      ->capture_default_str();
  add_option(
      app, "--isolate_regions", security.isolate_regions, "Per-dApp shared regions: auto (on with roles), on, off")
      ->transform(CLI::CheckedTransformer(
          std::map<std::string, dapp_region_isolation>{{"auto", dapp_region_isolation::automatic},
                                                       {"on", dapp_region_isolation::on},
                                                       {"off", dapp_region_isolation::off}}))
      ->default_str("auto");
  configure_cli11_authority_args(app, security.authority);
  CLI::App* dtls =
      add_subcommand(app, "dtls", "DTLS over SCTP with mutual authentication on the E3AP endpoint")->configurable();
  configure_e3ap_dtls(*dtls, security);
}

void configure_sensing_slots(CLI::App& app, std::optional<dapp_sensing_slots_config>& config)
{
  config.emplace();
  add_option(app, "--period_slots", config->schedule.period_slots, "Period of the sensing slots; it must divide 10240")
      ->capture_default_str()
      ->check(CLI::Range(1U, 10240U));
  add_option(app, "--slot_offset", config->schedule.slot_offset, "First sensing slot of each period (an uplink slot)")
      ->capture_default_str()
      ->check(CLI::Range(0U, 10239U));
  add_option(app, "--duration_slots", config->schedule.duration_slots, "Consecutive sensing slots from the offset")
      ->capture_default_str()
      ->check(CLI::Range(1U, 10240U));
  add_option(app, "--quiet_pusch", config->quiet_pusch, "No new PUSCH on any PRB of the sensing slots")
      ->capture_default_str();
  add_option(app,
             "--portable_spectrum_only",
             config->portable_spectrum_only,
             "Portable E3 spectrum subscribers receive the sensing slots only")
      ->capture_default_str();
}

void configure_telemetry(CLI::App& app, dapp_telemetry_config& config)
{
  app.add_option_function<uint32_t>(
         "--telemetry_pusch_symbols_min_interval_ms",
         [&config](uint32_t value) { config.pusch_symbols_minimum_interval = std::chrono::milliseconds(value); },
         "Per-RNTI floor between published PUSCH symbol captures; zero publishes every grant")
      ->default_str("50")
      ->check(CLI::Range(0U, 60000U));
  app.add_option_function<uint32_t>(
         "--telemetry_pusch_crc_min_interval_ms",
         [&config](uint32_t value) { config.pusch_crc_minimum_interval = std::chrono::milliseconds(value); },
         "Per-RNTI floor between published PUSCH CRC outcomes; zero publishes every transport block")
      ->default_str("0")
      ->check(CLI::Range(0U, 60000U));
  app.add_option_function<uint32_t>(
         "--telemetry_srs_channel_min_interval_ms",
         [&config](uint32_t value) { config.srs_channel_minimum_interval = std::chrono::milliseconds(value); },
         "Per-RNTI floor between published SRS channel estimates")
      ->default_str("20")
      ->check(CLI::Range(0U, 60000U));
  app.add_option_function<uint32_t>(
         "--telemetry_pusch_dmrs_min_interval_ms",
         [&config](uint32_t value) { config.pusch_dmrs_minimum_interval = std::chrono::milliseconds(value); },
         "Per-RNTI floor between published PUSCH DM-RS channel estimates")
      ->default_str("20")
      ->check(CLI::Range(0U, 60000U));
  app.add_option_function<uint32_t>(
         "--telemetry_pusch_grid_min_interval_ms",
         [&config](uint32_t value) { config.pusch_grid_minimum_interval = std::chrono::milliseconds(value); },
         "Per-RNTI floor between published raw PUSCH resource-grid captures")
      ->default_str("100")
      ->check(CLI::Range(0U, 60000U));
  // default_ms must match the corresponding dapp_telemetry_config member default.
  const auto hard_floor =
      [&app](const char* name, std::chrono::microseconds& target, const char* stream, const char* default_ms) {
        app.add_option_function<uint32_t>(
               name,
               [&target](uint32_t value) { target = std::chrono::milliseconds(value); },
               std::string("Hard per-stream floor (aggregate across RNTIs) for ") + stream +
                   " that no subscriber may request below; zero allows full-rate subscriptions")
            ->default_str(default_ms)
            ->check(CLI::Range(0U, 60000U));
      };
  hard_floor("--telemetry_pusch_symbols_hard_floor_ms", config.pusch_symbols_hard_floor, "PUSCH symbol captures", "10");
  hard_floor("--telemetry_pusch_crc_hard_floor_ms", config.pusch_crc_hard_floor, "PUSCH CRC outcomes", "1");
  hard_floor("--telemetry_srs_channel_hard_floor_ms", config.srs_channel_hard_floor, "SRS channel estimates", "5");
  hard_floor(
      "--telemetry_pusch_dmrs_hard_floor_ms", config.pusch_dmrs_hard_floor, "PUSCH DM-RS channel estimates", "5");
  // Raw-grid captures read the resource grid on the PUSCH thread (a device->host
  // staging on accelerated grids), so the default hard floor bounds a full-rate
  // subscriber to 50 captures per second per RNTI.
  app.add_option_function<uint32_t>(
         "--telemetry_pusch_grid_hard_floor_ms",
         [&config](uint32_t value) { config.pusch_grid_hard_floor = std::chrono::milliseconds(value); },
         "Hard per-stream floor (aggregate across RNTIs) for raw PUSCH resource-grid captures that no subscriber may "
         "request below")
      ->default_str("20")
      ->check(CLI::Range(0U, 60000U));
}

void configure_initial_instance(CLI::App& app, dapp_initial_instance_config& config)
{
  add_option(app,
             "--package_manifest",
             config.package_manifest,
             "Catalog-relative manifest already present in package_manifests")
      ->required();
  app.add_option_function<std::string>(
         "--placement",
         [&config](const std::string& value) {
           if (value == "in_process") {
             config.placement = OCUDU_DAPP_PLACEMENT_IN_PROCESS_V1;
           } else if (value == "out_of_process") {
             config.placement = OCUDU_DAPP_PLACEMENT_OUT_OF_PROCESS_V1;
           } else {
             throw std::runtime_error("initial instance placement must be in_process or out_of_process");
           }
         },
         "Execution placement")
      ->default_str("in_process");
  app.add_option_function<std::string>(
         "--backend",
         [&config](const std::string& value) {
           if (value == "cpu") {
             config.backend = dapp::management::backend::cpu;
           } else if (value == "cuda") {
             config.backend = dapp::management::backend::cuda;
           } else if (value == "other_accelerator") {
             config.backend = dapp::management::backend::other_accelerator;
           } else {
             throw std::runtime_error("initial instance backend must be cpu, cuda, or other_accelerator");
           }
         },
         "Selected package backend")
      ->default_str("cpu");
  app.add_option_function<std::string>(
         "--target",
         [&config](const std::string& value) {
           if (value == "shadow") {
             config.target = dapp_initial_instance_target::shadow;
           } else if (value == "active") {
             config.target = dapp_initial_instance_target::active;
           } else {
             throw std::runtime_error("initial instance target must be shadow or active");
           }
         },
         "Lifecycle target reached before management ingress opens")
      ->default_str("active");
  app.add_option_function<uint32_t>(
         "--lifecycle_timeout_ms",
         [&config](uint32_t value) { config.lifecycle_timeout = std::chrono::milliseconds(value); },
         "Maximum time for each startup lifecycle transition")
      ->default_str(std::to_string(config.lifecycle_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
}

} // namespace

void ocudu::app_services::configure_cli11_with_dapp_service_config_schema(CLI::App&                           app,
                                                                          std::optional<dapp_service_config>& config)
{
  config.emplace();
  CLI::App* dapp = add_subcommand(app, "dapp", "dApp runtime and embedded E3 configuration")->configurable();
  add_option(*dapp, "--catalog_root", config->catalog_root, "Root directory containing approved dApp artifacts")
      ->required();
  add_option(*dapp,
             "--native_preflight_helper",
             config->native_preflight_helper,
             "Absolute path of the trusted native dApp preflight helper")
      ->required();
  dapp->add_option_function<uint32_t>(
          "--native_preflight_timeout_ms",
          [&config](uint32_t value) { config->native_preflight_timeout = std::chrono::milliseconds(value); },
          "Maximum time for native loader/query/descriptor/lifecycle preflight")
      ->default_str(std::to_string(config->native_preflight_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
  add_option(*dapp,
             "--package_manifests",
             config->package_manifests,
             "Relative catalog manifest paths admitted during DU startup");
  dapp->add_option_function<std::vector<std::string>>(
      "--initial_instances",
      [&config](const std::vector<std::string>& values) {
        config->initial_instances.resize(values.size());
        for (std::size_t index = 0; index != values.size(); ++index) {
          CLI::App item("Initial dApp instance");
          item.config_formatter(create_yaml_config_parser());
          item.allow_config_extras(CLI::config_extras_mode::error);
          configure_initial_instance(item, config->initial_instances[index]);
          std::istringstream input(values[index]);
          item.parse_from_stream(input);
        }
      },
      "Fail-closed dApp instances loaded through the ordinary lifecycle before E3 ingress");
  dapp->add_option_function<std::string>(
          "--package_signature_mode",
          [&config](const std::string& value) {
            if (value == "required") {
              config->package_signatures.mode = ocudu::dapp::package_signature_mode::required;
            } else if (value == "allow_unsigned") {
              config->package_signatures.mode = ocudu::dapp::package_signature_mode::allow_unsigned;
            } else {
              throw std::runtime_error("package_signature_mode must be required or allow_unsigned");
            }
          },
          "Package signature admission policy")
      ->default_str("required");
  add_option(*dapp,
             "--package_trust_store",
             config->package_signatures.trust_store_path,
             "Absolute path of the offline package trust policy");
  add_option(*dapp,
             "--minimum_trust_policy_epoch",
             config->package_signatures.minimum_policy_epoch,
             "Minimum accepted offline package trust-policy epoch")
      ->capture_default_str();
  add_option(
      *dapp, "--max_transactions", config->maximum_transactions, "Maximum retained idempotent management transactions")
      ->capture_default_str()
      ->check(CLI::Range(1U, 65536U));
  add_option(*dapp, "--max_queued_jobs", config->maximum_queued_jobs, "Maximum queued dApp management jobs")
      ->capture_default_str()
      ->check(CLI::Range(1U, 4096U));
  add_option(*dapp, "--max_retained_jobs", config->maximum_retained_jobs, "Maximum retained dApp management jobs")
      ->capture_default_str()
      ->check(CLI::Range(1U, 65536U));
  add_option(*dapp,
             "--max_scheduler_ul_prbs_avoided",
             config->max_scheduler_ul_prbs_avoided,
             "Maximum UL PRBs a scheduler dApp may avoid per invocation; zero disables this authority")
      ->capture_default_str()
      ->check(CLI::Range(0U, static_cast<unsigned>(MAX_NOF_PRBS - 1)));
  add_option(*dapp,
             "--pusch_route_slots",
             config->pusch_route_slots,
             "Instances each Class-A PUSCH hook (channel estimator, equalizer, receiver) can hold at once for "
             "per-UE routing over E3; 1 keeps one instance per hook")
      ->capture_default_str()
      ->check(CLI::Range(1U, static_cast<unsigned>(dapp::pusch_route_table::max_slots_per_hook)));
  dapp->add_flag("--scheduler_evaluation_only",
                 config->scheduler_evaluation_only,
                 "Execute and validate Class-B scheduler output without applying it");
  dapp->add_flag("--scheduler_allow_mcs",
                 config->scheduler_allow_mcs,
                 "Allow Class-B MCS intents (table-clamped) to drive newTx MCS");
  dapp->add_flag("--scheduler_allow_prb_limits",
                 config->scheduler_allow_prb_limits,
                 "Allow Class-B min/max PRB limits on newTx grants");
  dapp->add_flag("--scheduler_allow_prb_preference",
                 config->scheduler_allow_prb_preference,
                 "Allow Class-B soft PRB start/length preferences");
  dapp->add_flag("--scheduler_allow_prb_assignment",
                 config->scheduler_allow_prb_assignment,
                 "Allow Class-B hard multi-UE PRB assignments on free-VRB snapshot");
  dapp->add_flag("--scheduler_allow_tpc", config->scheduler_allow_tpc, "Allow Class-B UL TPC command overrides");
  dapp->add_flag("--scheduler_allow_layers", config->scheduler_allow_layers, "Allow Class-B layer/RI overrides");
  dapp->add_flag(
      "--scheduler_allow_beam", config->scheduler_allow_beam, "Allow Class-B per-UE DL beam identifier overrides");
  add_option(*dapp,
             "--scheduler_max_beam_id",
             config->scheduler_max_beam_id,
             "Optional upper bound on Class-B beam_id overrides (0 = unbounded)");
  add_option(*dapp,
             "--scheduler_max_mcs_delta_from_host",
             config->scheduler_max_mcs_delta_from_host,
             "Maximum |dApp MCS − host LA MCS| accepted when host MCS is valid")
      ->capture_default_str()
      ->check(CLI::Range(0, 28));
  add_option(*dapp,
             "--class_c_process_ring_slots",
             config->class_c_process.ring_slots,
             "Shared-memory slots allocated per isolated Class-C producer route")
      ->capture_default_str()
      ->check(CLI::Range(2U, 64U));
  add_option(*dapp,
             "--class_c_process_payload_capacity_bytes",
             config->class_c_process.payload_capacity_bytes,
             "Maximum metadata and tensor bytes copied into one isolated Class-C route slot")
      ->capture_default_str()
      ->check(CLI::Range(64U * 1024U, 64U * 1024U * 1024U));
  dapp->add_option_function<uint32_t>(
          "--class_c_process_startup_timeout_ms",
          [&config](uint32_t value) { config->class_c_process.startup_timeout = std::chrono::milliseconds(value); },
          "Maximum isolated Class-C worker readiness time")
      ->default_str(std::to_string(config->class_c_process.startup_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
  dapp->add_option_function<uint32_t>(
          "--class_c_process_stop_timeout_ms",
          [&config](uint32_t value) { config->class_c_process.stop_timeout = std::chrono::milliseconds(value); },
          "Grace period before an isolated Class-C worker is killed")
      ->default_str(std::to_string(config->class_c_process.stop_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
  dapp->add_option_function<uint32_t>(
          "--class_c_process_restart_backoff_ms",
          [&config](uint32_t value) { config->class_c_process.restart_backoff = std::chrono::milliseconds(value); },
          "Delay between isolated Class-C worker restart attempts")
      ->default_str(std::to_string(config->class_c_process.restart_backoff.count()))
      ->check(CLI::Range(1U, 60000U));
  dapp->add_option_function<uint32_t>(
          "--class_c_process_heartbeat_period_ms",
          [&config](uint32_t value) { config->class_c_process.heartbeat_period = std::chrono::milliseconds(value); },
          "Interval between authenticated isolated Class-C heartbeat challenges")
      ->default_str(std::to_string(config->class_c_process.heartbeat_period.count()))
      ->check(CLI::Range(1U, 60000U));
  dapp->add_option_function<uint32_t>(
          "--class_c_process_heartbeat_timeout_ms",
          [&config](uint32_t value) { config->class_c_process.heartbeat_timeout = std::chrono::milliseconds(value); },
          "Maximum time for an isolated Class-C heartbeat response")
      ->default_str(std::to_string(config->class_c_process.heartbeat_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
  dapp->add_option_function<uint32_t>(
          "--class_c_process_management_timeout_ms",
          [&config](uint32_t value) { config->class_c_process.management_timeout = std::chrono::milliseconds(value); },
          "Maximum time for one isolated Class-C configuration or model operation")
      ->default_str(std::to_string(config->class_c_process.management_timeout.count()))
      ->check(CLI::Range(1U, 60000U));
  add_option(*dapp,
             "--class_c_process_max_address_space_bytes",
             config->class_c_process.maximum_address_space_bytes,
             "Maximum isolated Class-C virtual address space; zero inherits the host limit")
      ->capture_default_str();
  add_option(*dapp,
             "--class_c_process_max_core_file_bytes",
             config->class_c_process.maximum_core_file_bytes,
             "Maximum isolated Class-C CPU core bytes; zero disables worker core dumps")
      ->capture_default_str();
  dapp->add_flag("--class_c_process_require_seccomp_filter",
                 config->class_c_process.require_seccomp_filter,
                 "Require isolated Class-C workers to install a seccomp filter before route admission");
  add_option(*dapp,
             "--class_c_process_max_open_files",
             config->class_c_process.maximum_open_files,
             "Maximum open descriptors for each isolated Class-C worker")
      ->capture_default_str()
      ->check(CLI::Range(16U, 1048576U));
  add_option(*dapp,
             "--class_c_process_max_restart_attempts",
             config->class_c_process.maximum_restart_attempts,
             "Maximum supervised restart attempts per isolated Class-C worker")
      ->capture_default_str()
      ->check(CLI::Range(0U, 100U));
  add_option(*dapp,
             "--quiet_max_retained_prb_slots",
             config->quiet_reservation.maximum_retained_prb_slots,
             "Maximum retained quiet PRB-slot volume per cell")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1048576U));
  add_option(*dapp,
             "--quiet_max_prbs_per_slot",
             config->quiet_reservation.maximum_prbs_per_slot,
             "Maximum PRBs suppressed by quiet reservations in one slot")
      ->capture_default_str()
      ->check(CLI::Range(1U, static_cast<unsigned>(MAX_NOF_PRBS)));
  add_option(*dapp,
             "--quiet_duty_window_slots",
             config->quiet_reservation.duty_cycle_window_slots,
             "Rolling slot window for quiet-reservation duty accounting")
      ->capture_default_str()
      ->check(CLI::Range(1U, 4096U));
  add_option(*dapp,
             "--quiet_max_prb_slots_per_window",
             config->quiet_reservation.maximum_prb_slots_per_window,
             "Maximum quiet PRB-slot volume in any rolling duty window")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1048576U));
  add_option(*dapp,
             "--quiet_max_source_prb_slots_per_window",
             config->quiet_reservation.maximum_source_prb_slots_per_window,
             "Maximum quiet PRB-slot volume attributed to one dApp instance in any rolling duty window")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1048576U));

  configure_telemetry(*dapp, config->telemetry);

  CLI::App* local = add_subcommand(*dapp, "local_e3", "Credentialed same-host E3 management endpoint")->configurable();
  configure_local_e3(*local, config->local_e3);
  CLI::App* portable =
      add_subcommand(*dapp, "portable_e3_data", "Bounded low-rate Class-C E3 payload fallback")->configurable();
  configure_portable_e3_data(*portable, config->portable_e3_data);
  CLI::App* e3ap = add_subcommand(*dapp, "e3ap_sctp", "E3AP-OCUDU-V1 endpoint over SCTP")->configurable();
  configure_e3ap_sctp(*e3ap, config->e3ap_sctp);
  CLI::App* e3ap_security =
      add_subcommand(*e3ap, "security", "Authentication, roles and isolation of the dApps")->configurable();
  configure_e3ap_security(*e3ap_security, config->e3ap_sctp->security);
  CLI::App* sensing =
      add_subcommand(*dapp, "sensing_slots", "Uplink slots kept for spectrum sensing (no new PUSCH, the E3 spectrum)")
          ->configurable();
  configure_sensing_slots(*sensing, config->sensing_slots);
}

void ocudu::app_services::autoderive_dapp_service_config_after_parsing(CLI::App&                           app,
                                                                       std::optional<dapp_service_config>& config)
{
  CLI::App* dapp = app.get_subcommand("dapp");
  if (dapp->count_all() == 0) {
    config.reset();
    dapp->disabled();
    return;
  }

  CLI::App* local = dapp->get_subcommand("local_e3");
  if (local->count_all() == 0) {
    config->local_e3.reset();
    local->disabled();
  }
  CLI::App* portable = dapp->get_subcommand("portable_e3_data");
  if (portable->count_all() == 0) {
    config->portable_e3_data.reset();
    portable->disabled();
  }
  CLI::App* e3ap = dapp->get_subcommand("e3ap_sctp");
  if (e3ap->count_all() == 0) {
    config->e3ap_sctp.reset();
    e3ap->disabled();
  } else {
    // DTLS exists only when its block is given.
    CLI::App* dtls = e3ap->get_subcommand("security")->get_subcommand("dtls");
    if (dtls->count_all() == 0) {
      config->e3ap_sctp->security.dtls.reset();
    }
  }
  CLI::App* sensing = dapp->get_subcommand("sensing_slots");
  if (sensing->count_all() == 0) {
    config->sensing_slots.reset();
    sensing->disabled();
  }
  // The SCTP carrier publishes through the portable data store; default it when
  // the operator enabled the carrier without tuning the store explicitly.
  if (config->e3ap_sctp && !config->portable_e3_data) {
    config->portable_e3_data.emplace();
  }
}
