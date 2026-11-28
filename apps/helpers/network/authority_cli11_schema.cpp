// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "authority_cli11_schema.h"
#include "ocudu/ran_functions/authority.h"
#include "ocudu/support/cli11_utils.h"

using namespace ocudu;
using namespace ocudu::ran_functions;

static void configure_cli11_function_scope_args(CLI::App& app, function_scope& scope)
{
  add_option(
      app, "--ran_function", scope.ran_function, "Identifier of the RAN function (0: named by ran_function_name)");
  add_option(app,
             "--ran_function_name",
             scope.ran_function_name,
             "Name of the RAN function (E3: setup response name, "
             "E2: RAN function short name)");
  add_option(app,
             "--all_telemetry",
             scope.all_telemetry,
             "Every telemetry identifier (E2: REPORT style) except the "
             "protected ones");
  add_option(app,
             "--telemetry",
             scope.telemetry,
             "Telemetry identifiers (E2: REPORT styles); a protected one is "
             "granted only here");
  add_option(app,
             "--all_controls",
             scope.all_controls,
             "Every control identifier (E2: CONTROL style) except the "
             "protected ones");
  add_option(app, "--controls", scope.controls, "Control identifiers (E2: CONTROL styles)");
}

static void configure_cli11_role_args(CLI::App& app, role_config& role)
{
  add_option(app, "--name", role.name, "Name of the role")->required();
  add_option(app, "--operator", role.operator_role, "The role of the operator: may use the dApp management function");
  add_option(app,
             "--all_functions",
             role.all_functions,
             "Every RAN function that the node offers, except what is "
             "protected");
  add_option(app, "--by_reference", role.by_reference, "E3: delivery by reference and the data channel");
  add_option_object_list<function_scope>(
      app, "--functions", role.functions, configure_cli11_function_scope_args, "RAN functions of the role");
}

static void configure_cli11_binding_args(CLI::App& app, role_binding& binding)
{
  add_option(app, "--role", binding.role, "Role that the binding gives")->required();
  app.add_option_function<std::string>(
         "--interface",
         [&binding](const std::string& value) {
           binding.interface = value == "e2" ? control_interface::e2 : control_interface::e3;
         },
         "Interface of the peer (e2 or e3); absent: any")
      ->check(CLI::IsMember({"e2", "e3"}));
  add_option(app, "--common_name", binding.common_name, "Common name of the certificate of the peer");
  add_option(app, "--subject", binding.subject, "Subject of the certificate of the peer, RFC 2253");
  add_option(
      app, "--alt_name", binding.alt_name, "Subject alternative name of the certificate (dns:<name>, uri:<uri>)");
  app.add_option_function<uint32_t>(
      "--uid", [&binding](uint32_t value) { binding.uid = value; }, "User of a local peer (SO_PEERCRED)");
  add_option(app, "--address", binding.address, "Transport address of the peer; not authentication");
  app.add_option_function<uint32_t>(
      "--data_channel_uid",
      [&binding](uint32_t value) { binding.data_channel_uid = value; },
      "E3: user that the data channel of the peer must run as");
}

void ocudu::configure_cli11_authority_args(CLI::App& app, authority_config& config)
{
  add_option_object_list<role_config>(app, "--roles", config.roles, configure_cli11_role_args, "Roles of the peers");
  add_option_object_list<role_binding>(
      app, "--bindings", config.bindings, configure_cli11_binding_args, "Bindings of peers to roles, first match wins");
  add_option(app, "--default_role", config.default_role, "Role of a peer that no binding names; empty refuses it");
}
