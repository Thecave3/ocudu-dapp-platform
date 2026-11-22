// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_cli11_schema.h"
#include "apps/helpers/e2/e2_appconfig.h"
#include "apps/helpers/network/authority_cli11_schema.h"
#include "apps/helpers/network/dtls_cli11_schema.h"
#include "apps/helpers/network/sctp_cli11_schema.h"
#include "ocudu/e2/e2_ric_offer.h"
#include "ocudu/support/cli11_utils.h"

using namespace ocudu;

/// Checks each token of a list of RAN functions offered to a Near-RT RIC.
static const CLI::Validator e2_ran_function_validator(
    [](const std::string& token) -> std::string {
      if (is_e2_ran_function_token(token)) {
        return {};
      }
      return "Invalid RAN function '" + token +
             "': expected kpm, rc, ccc, llc, dapp, an E2SM short name, or a RAN function ID from 0 to 4095";
    },
    "RAN_FUNCTION");

static void configure_cli11_e2_args(CLI::App&          app,
                                    e2_config&         e2_params,
                                    const std::string& option_name,
                                    const std::string& option_description)
{
  add_option(app, option_name, e2_params.enable_unit_e2, option_description)->capture_default_str();
  add_option(app,
             "--addrs,--addr",
             e2_params.ip_addrs,
             "RIC addresses to be used for E2 interface. Multiple addresses can be specified for SCTP multi-homing. "
             "The '--addr' name is a deprecated alias and should not be used.")
      ->capture_default_str();
  add_option(app, "--port", e2_params.port, "RIC port")->range(20000, 40000)->capture_default_str();
  add_option(
      app,
      "--bind_addrs,--bind_addr",
      e2_params.bind_addrs,
      "Local bind addresses to be used for E2 interface. Multiple addresses can be specified for SCTP "
      "multi-homing. If left empty, implicit bind is performed. The '--bind_addr' name is a deprecated alias and "
      "should not be used.")
      ->capture_default_str();
  configure_cli11_sctp_socket_args(app, e2_params.sctp);
  add_option(app,
             "--e2_removal_on_stop",
             e2_params.e2_removal_on_stop,
             "Send an E2 REMOVAL REQUEST to the Near-RT RIC before closing the E2 TNL association on shutdown")
      ->capture_default_str();
  add_option(app, "--e2sm_kpm_enabled", e2_params.e2sm_kpm_enabled, "Enable KPM service module")->capture_default_str();
  add_option(app,
             "--e2sm_kpm_advertise_bin_ranges",
             e2_params.e2sm_kpm_advertise_bin_ranges,
             "State the bins (binRangeDef) of the distribution measurements in the E2SM-KPM RAN Function Definition. "
             "False leaves them out for RICs that do not decode them (FlexRIC); a RIC still asks for a distribution by "
             "its bin labels")
      ->capture_default_str();
  add_option(
      app,
      "--functions",
      e2_params.functions,
      "RAN functions offered to the Near-RT RIC (and to every RIC of 'rics' that lists none): kpm, rc, ccc, llc, "
      "dapp, an E2SM short name or a RAN function ID. Empty: every enabled function")
      ->check(e2_ran_function_validator);
  add_option(app, "--e2sm_rc_enabled", e2_params.e2sm_rc_enabled, "Enable RC service module")->capture_default_str();
  add_option(app,
             "--e2sm_rc_message_copy",
             e2_params.e2sm_rc_message_copy,
             "Serve E2SM-RC REPORT style 1 (Message Copy) on the CU-CP: copies of the RRC, F1AP, NGAP, E1AP and XnAP "
             "messages, which carry UE identities and NAS messages")
      ->capture_default_str();
  add_option(app, "--e2sm_ccc_enabled", e2_params.e2sm_ccc_enabled, "Enable CCC service module")->capture_default_str();
  add_option(app,
             "--e2sm_ccc_cell_structures",
             e2_params.e2sm_ccc_cell_structures,
             "Announce and report O-NRCellDU and O-BWP of every cell in E2SM-CCC besides O-RRMPolicyRatio (DU only). "
             "They add about 15.7 kB per cell to the E2 Setup Request; false offers O-RRMPolicyRatio alone")
      ->capture_default_str();
  add_option(app,
             "--e2sm_dapp_enabled",
             e2_params.e2sm_dapp_enabled,
             "Enable DAPP service module (xApp-dApp relay; needs the E3AP endpoint of the dApp service)")
      ->capture_default_str();
  add_option(app,
             "--e2sm_llc_enabled",
             e2_params.e2sm_llc_enabled,
             "Enable LLC service module (Lower Layers Control REPORT services, DU only)")
      ->capture_default_str();
  add_option(app,
             "--e2sm_llc_control_enabled",
             e2_params.e2sm_llc_control_enabled,
             "Accept the CONTROL services of the LLC service module: the Near-RT RIC may take DL logical channels "
             "from the scheduler of the DU")
      ->capture_default_str();
  add_option(app,
             "--e2sm_llc_delegation_timeout_slots",
             e2_params.e2sm_llc_delegation_timeout_slots,
             "Slots without a grant of the Near-RT RIC after which the DU takes the delegated logical channels of a "
             "UE back (0: never)")
      ->capture_default_str()
      ->check(CLI::Range(0U, 1000000U));
  add_option(app,
             "--e2sm_llc_minimum_lead_slots",
             e2_params.e2sm_llc_minimum_lead_slots,
             "Smallest distance in slots between the arrival of an LLC control and the first slot that it names")
      ->capture_default_str()
      ->check(CLI::Range(1U, 20480U));
  add_option(app,
             "--tx_non_blocking",
             e2_params.tx_non_blocking,
             "Send without blocking on a Near-RT RIC that does not read: E2AP PDUs that cannot be sent wait in the "
             "node, RIC Indications with the bounds below, other PDUs without a bound")
      ->capture_default_str();
  add_option(app,
             "--tx_max_pending_indications",
             e2_params.tx_max_pending_indications,
             "Largest number of RIC Indications of one action that wait to be sent. A new one beyond it drops the "
             "oldest")
      ->capture_default_str()
      ->check(CLI::Range(1U, 4096U));
  add_option(app,
             "--tx_stale_report_periods",
             e2_params.tx_stale_report_periods,
             "Report periods after which a RIC Indication that was not sent yet is dropped (0: never)")
      ->capture_default_str()
      ->check(CLI::Range(0U, 1000U));
  add_option(app,
             "--tx_stale_report_min_age_ms",
             e2_params.tx_stale_report_min_age_ms,
             "Smallest age in milliseconds at which a RIC Indication is dropped as stale")
      ->capture_default_str()
      ->check(CLI::Range(1U, 3600000U));
  add_option(app,
             "--tx_stale_report_max_age_ms",
             e2_params.tx_stale_report_max_age_ms,
             "Largest age in milliseconds at which a RIC Indication is dropped as stale. It also applies while the "
             "report period is not known")
      ->capture_default_str()
      ->check(CLI::Range(1U, 3600000U));
}

static void configure_cli11_e2_ric_args(CLI::App& app, e2_ric_appconfig& ric)
{
  add_option(app, "--addrs", ric.ip_addrs, "Addresses of the Near-RT RIC; several are SCTP multi-homing")->required();
  add_option(app, "--port", ric.port, "Port of the Near-RT RIC")->range(20000, 40000)->capture_default_str();
  add_option(app, "--bind_addrs", ric.bind_addrs, "Local bind addresses; empty takes those of the E2 interface");
  add_option(app,
             "--ric_name",
             ric.ric_name,
             "Name that the DTLS certificate of the Near-RT RIC must carry; the identity to which roles are bound");
  add_option(app,
             "--functions",
             ric.functions,
             "RAN functions offered to this Near-RT RIC: kpm, rc, ccc, llc, dapp, an E2SM short name or a RAN function "
             "ID. Empty: those of e2.functions")
      ->check(e2_ran_function_validator);
  add_option(app,
             "--e2sm_ccc_cell_structures",
             ric.e2sm_ccc_cell_structures,
             "Offer O-NRCellDU and O-BWP of E2SM-CCC to this RIC (DU only). Absent: e2.e2sm_ccc_cell_structures");
  add_option(app,
             "--e2sm_kpm_advertise_bin_ranges",
             ric.e2sm_kpm_advertise_bin_ranges,
             "State the bins of the KPM distributions to this RIC. Absent: e2.e2sm_kpm_advertise_bin_ranges");
}

void ocudu::configure_cli11_with_e2_config_schema(CLI::App&          app,
                                                  e2_config&         config,
                                                  const std::string& option_name,
                                                  const std::string& option_description)
{
  CLI::App* e2_subcmd = add_subcommand(app, "e2", "E2 parameters")->configurable();
  configure_cli11_e2_args(*e2_subcmd, config, option_name, option_description);
  CLI::App* dtls_subcmd =
      add_subcommand(*e2_subcmd, "dtls", "DTLS over SCTP with mutual authentication to the Near-RT RIC")
          ->configurable();
  configure_cli11_dtls_client_args(*dtls_subcmd, config.dtls);
  add_option(*dtls_subcmd,
             "--ric_name",
             config.ric_name,
             "Name that the certificate of the Near-RT RIC must carry; the identity to which roles are bound");
  CLI::App* security_subcmd =
      add_subcommand(*e2_subcmd, "security", "Roles of the Near-RT RIC over the RAN functions of the node")
          ->configurable();
  configure_cli11_authority_args(*security_subcmd, config.authority);
  add_option_object_list<e2_ric_appconfig>(
      *e2_subcmd,
      "--rics",
      config.rics,
      configure_cli11_e2_ric_args,
      "Near-RT RICs that the node connects to, each with its own association, E2 Setup, subscriptions and role. "
      "Empty: the RIC of addrs and port");
  CLI::App* bulk_subcmd =
      add_subcommand(*e2_subcmd, "bulk", "Bulk data by reference to the Near-RT RICs on the host of the DU")
          ->configurable();
  add_option(*bulk_subcmd, "--enabled", config.bulk.enabled, "Offer delivery by reference to co-located RICs")
      ->capture_default_str();
  add_option(*bulk_subcmd,
             "--data_channel_path",
             config.bulk.data_channel_path,
             "Address of the data channel; empty: abstract name of the process, '@name': abstract namespace");
  add_option(*bulk_subcmd, "--data_channel_mode", config.bulk.data_channel_mode, "File mode of the socket, octal")
      ->capture_default_str();
  add_option(*bulk_subcmd,
             "--allowed_uid",
             config.bulk.allowed_uid,
             "User that every process on the data channel must run as; absent: any user that reaches the socket");
  add_option(*bulk_subcmd, "--rows", config.bulk.rows, "Rows of the region of one RAN function for one RIC")
      ->capture_default_str()
      ->check(CLI::Range(1U, 1024U));
  add_option(*bulk_subcmd, "--row_kib", config.bulk.row_kib, "Largest indication message of a row, in KiB")
      ->capture_default_str()
      ->check(CLI::Range(1U, 65536U));
  add_option(*bulk_subcmd,
             "--row_retention_us",
             config.bulk.row_retention_us,
             "Shortest time in microseconds for which a written row keeps its octets")
      ->capture_default_str()
      ->check(CLI::Range(0U, 10000000U));
  add_option(*bulk_subcmd, "--budget_mib", config.bulk.budget_mib, "Memory of all regions together, in MiB")
      ->capture_default_str()
      ->check(CLI::Range(1U, 65536U));
  add_option(*bulk_subcmd,
             "--token_lifetime_s",
             config.bulk.token_lifetime_s,
             "Time in seconds for which the token of an offer admits a connection")
      ->capture_default_str()
      ->check(CLI::Range(1U, 3600U));
}
