// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Authority of the peers of the RAN functions, shared by the E2 agent and the E3 agent.
///
/// The authority of a peer over a RAN function has two levels:
/// - the node offers a function, its telemetry and its controls to an interface. The switches of the configuration
///   decide it (\c e2sm_llc_control_enabled, \c e3ap_sctp.llc_control, \c rc_control, \c isac_tasks,
///   \c message_copy, ...): what an interface is not offered, no peer of it can use;
/// - a role, bound to the identity of a peer, decides which of the offered functions, telemetry identifiers (E2:
///   REPORT styles) and control identifiers (E2: CONTROL styles) that peer may use.
///
/// The agent resolves the role of a peer once, when its association is set up, into an \c authority_grant. A check
/// against a grant is a lookup in a few sorted vectors: it allocates nothing and takes no lock.

#pragma once

#include "ocudu/adt/expected.h"
#include "ocudu/adt/span.h"
#include "ocudu/ran_functions/ran_function_core.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ocudu {
namespace ran_functions {

/// How a peer showed who it is.
enum class identity_kind : uint8_t {
  /// Nothing beyond the transport: a peer of a carrier without addresses.
  none,
  /// The transport address of the peer. It is not authentication: whoever can send from the address has it.
  address,
  /// An X.509 certificate that the peer proved in a mutual DTLS handshake, and that chains to the configured CA.
  certificate,
  /// The credentials of the process at the other end of a local socket (\c SO_PEERCRED).
  unix_credentials
};

const char* to_string(identity_kind kind) noexcept;
const char* to_string(control_interface interface) noexcept;

/// Identity of a peer of an agent.
struct peer_identity {
  control_interface interface = control_interface::local;
  identity_kind     kind      = identity_kind::none;
  /// Transport address of the peer, when it has one.
  std::string address;
  /// Subject of the certificate, one line (RFC 2253).
  std::string subject;
  /// Common name of the subject of the certificate.
  std::string common_name;
  /// DNS names and URIs of the subject alternative names of the certificate.
  std::vector<std::string> alt_names;
  /// Credentials of a local peer.
  std::optional<uint32_t> uid;
  std::optional<uint32_t> gid;

  /// True when the identity was proven, not merely claimed by an address.
  bool authenticated() const noexcept
  {
    return kind == identity_kind::certificate or kind == identity_kind::unix_credentials;
  }

  /// Short text for logs and the audit log: "cn=<name>", "uid=<n>", "addr=<address>" or "none".
  std::string describe() const;

  /// Text that names the identity among those of its interface: "<kind>:<describe()>".
  std::string key() const;
};

/// What a role may use of one RAN function.
struct function_scope {
  /// Identifier of the function on its interface. Zero: the function is named by \c ran_function_name.
  uint16_t ran_function = 0;
  /// Name of the function (E3: the RAN function name of the setup response; E2: the RAN function short name).
  std::string ran_function_name;
  /// Every telemetry identifier (E2: REPORT style) of the function, except the protected ones.
  bool all_telemetry = false;
  /// Telemetry identifiers (E2: REPORT styles). A protected identifier is granted only when listed here.
  std::vector<uint16_t> telemetry;
  /// Every control identifier (E2: CONTROL style) of the function, except the protected ones.
  bool all_controls = false;
  /// Control identifiers (E2: CONTROL styles). A protected identifier is granted only when listed here.
  std::vector<uint16_t> controls;
};

/// A named set of permissions.
struct role_config {
  std::string name;
  /// The role of the operator: it may use the functions that only the operator may use (E3: the dApp management
  /// function).
  bool operator_role = false;
  /// Every function that the node offers, with every telemetry and control, except what is protected.
  bool all_functions = false;
  /// Functions in addition to, or in the place of, \c all_functions.
  std::vector<function_scope> functions;
  /// E3: delivery by reference, thus the data channel. Without it a subscription by reference is refused.
  bool by_reference = true;
};

/// \brief Binds peers to a role.
///
/// Every criterion that is given must match; a binding gives at least one. Criteria on the certificate match only an
/// identity of kind \c certificate, \c uid only one of kind \c unix_credentials.
struct role_binding {
  std::string role;
  /// Interface of the peer. Absent: any.
  std::optional<control_interface> interface;
  std::string                      common_name;
  std::string                      subject;
  /// One of the subject alternative names of the certificate.
  std::string             alt_name;
  std::optional<uint32_t> uid;
  /// Transport address of the peer. Not authentication: use it for a peer that cannot authenticate, or together with
  /// a criterion of its certificate.
  std::string address;
  /// E3: user that the process at the other end of the data channel of this peer must run as (\c SO_PEERCRED).
  /// Absent: the rule of the data channel itself.
  std::optional<uint32_t> data_channel_uid;
};

/// Roles and the bindings of peers to them.
struct authority_config {
  std::vector<role_config>  roles;
  std::vector<role_binding> bindings;
  /// Role of a peer that no binding names. Empty: such a peer is refused.
  std::string default_role;
};

/// \brief A RAN function as an agent serves it, with what of it needs an explicit grant.
///
/// The agent states the protected items, which a wildcard (\c all_functions, \c all_telemetry, \c all_controls) never
/// grants: the message copies (UE identities and NAS messages) and the functions of the operator.
struct served_function {
  uint16_t    id = 0;
  std::string name;
  /// Only a role with \c operator_role may use the function.
  bool                  operator_only = false;
  std::vector<uint16_t> protected_telemetry;
  std::vector<uint16_t> protected_controls;
};

/// \brief Resolved authority of one peer.
///
/// Built once per association; every check is a lookup that allocates nothing.
class authority_grant
{
public:
  /// A grant that permits everything: the agent was configured without a policy (the bypass for tests).
  static authority_grant unrestricted();

  /// True when the grant permits everything.
  bool                    is_unrestricted() const noexcept { return unrestricted_flag; }
  const std::string&      role() const noexcept { return role_name; }
  bool                    operator_role() const noexcept { return unrestricted_flag or operator_flag; }
  bool                    by_reference() const noexcept { return unrestricted_flag or by_reference_flag; }
  std::optional<uint32_t> data_channel_uid() const noexcept { return channel_uid; }

  /// True when the peer may use any part of the function.
  bool may_use(uint16_t ran_function) const noexcept;
  /// True when the peer may subscribe to the telemetry identifier (E2: REPORT style) of the function.
  bool may_subscribe(uint16_t ran_function, uint16_t telemetry) const noexcept;
  /// True when the peer may send the control identifier (E2: CONTROL style) of the function.
  bool may_control(uint16_t ran_function, uint16_t control) const noexcept;
  /// True when the peer may send every control of the function: for a control whose style is not known before its
  /// service model decodes it.
  bool may_control_all(uint16_t ran_function) const noexcept;

private:
  friend class authority_policy;

  struct entry {
    uint16_t ran_function  = 0;
    bool     all_telemetry = false;
    bool     all_controls  = false;
    /// Sorted. With a wildcard: the identifiers that the wildcard leaves out. Without: those granted.
    std::vector<uint16_t> telemetry;
    std::vector<uint16_t> controls;
    /// Sorted protected identifiers that an explicit grant added on top of a wildcard.
    std::vector<uint16_t> telemetry_added;
    std::vector<uint16_t> controls_added;
  };

  const entry* find(uint16_t ran_function) const noexcept;

  bool                    unrestricted_flag = false;
  bool                    operator_flag     = false;
  bool                    by_reference_flag = false;
  std::string             role_name;
  std::optional<uint32_t> channel_uid;
  /// Sorted by function.
  std::vector<entry> entries;
};

/// \brief Validated roles and bindings.
class authority_policy
{
public:
  /// Validates the configuration: unique role names, bindings that name an existing role and give a criterion, a
  /// default role that exists.
  static expected<authority_policy, std::string> create(authority_config config);

  /// \brief The policy of a node that is given no roles.
  ///
  /// One role, \c default, holds every function with every telemetry and control except what is protected, and every
  /// peer has it: the behaviour of a node without roles, with the message copies and the functions of the operator
  /// off.
  static authority_policy default_policy();

  /// \brief Resolves the authority of a peer over the functions that an agent serves.
  /// \return The grant, or nullopt when no binding names the peer and there is no default role. The name of the
  /// matched role, or the reason of a refusal, goes to \c detail when given.
  std::optional<authority_grant>
  resolve(const peer_identity& peer, span<const served_function> functions, std::string* detail = nullptr) const;

  const authority_config& config() const noexcept { return cfg; }

private:
  explicit authority_policy(authority_config config_) : cfg(std::move(config_)) {}

  authority_config cfg;
};

} // namespace ran_functions
} // namespace ocudu
