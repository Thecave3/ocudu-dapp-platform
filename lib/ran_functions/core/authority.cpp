// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/ran_functions/authority.h"
#include <algorithm>
#include <set>

using namespace ocudu;
using namespace ocudu::ran_functions;

const char* ocudu::ran_functions::to_string(identity_kind kind) noexcept
{
  switch (kind) {
    case identity_kind::none:
      return "none";
    case identity_kind::address:
      return "address";
    case identity_kind::certificate:
      return "certificate";
    case identity_kind::unix_credentials:
      return "unix_credentials";
  }
  return "unknown";
}

const char* ocudu::ran_functions::to_string(control_interface interface) noexcept
{
  switch (interface) {
    case control_interface::e2:
      return "e2";
    case control_interface::e3:
      return "e3";
    case control_interface::local:
      return "local";
  }
  return "unknown";
}

std::string peer_identity::describe() const
{
  switch (kind) {
    case identity_kind::certificate:
      if (not common_name.empty()) {
        return "cn=" + common_name;
      }
      return "subject=" + subject;
    case identity_kind::unix_credentials:
      return "uid=" + (uid ? std::to_string(*uid) : std::string("?"));
    case identity_kind::address:
      return "addr=" + address;
    case identity_kind::none:
      break;
  }
  return "none";
}

std::string peer_identity::key() const
{
  return std::string(to_string(kind)) + ":" + describe();
}

namespace {

bool contains(const std::vector<uint16_t>& sorted, uint16_t value) noexcept
{
  return std::binary_search(sorted.begin(), sorted.end(), value);
}

void sort_unique(std::vector<uint16_t>& values)
{
  std::sort(values.begin(), values.end());
  values.erase(std::unique(values.begin(), values.end()), values.end());
}

bool matches(const role_binding& binding, const peer_identity& peer)
{
  if (binding.interface and *binding.interface != peer.interface) {
    return false;
  }
  const bool certificate = peer.kind == identity_kind::certificate;
  if (not binding.common_name.empty() and (not certificate or binding.common_name != peer.common_name)) {
    return false;
  }
  if (not binding.subject.empty() and (not certificate or binding.subject != peer.subject)) {
    return false;
  }
  if (not binding.alt_name.empty() and
      (not certificate or
       std::find(peer.alt_names.begin(), peer.alt_names.end(), binding.alt_name) == peer.alt_names.end())) {
    return false;
  }
  if (binding.uid and (peer.kind != identity_kind::unix_credentials or peer.uid != binding.uid)) {
    return false;
  }
  if (not binding.address.empty() and binding.address != peer.address) {
    return false;
  }
  return true;
}

bool has_criterion(const role_binding& binding)
{
  return binding.interface or not binding.common_name.empty() or not binding.subject.empty() or
         not binding.alt_name.empty() or binding.uid or not binding.address.empty();
}

} // namespace

authority_grant authority_grant::unrestricted()
{
  authority_grant grant;
  grant.unrestricted_flag = true;
  grant.role_name         = "unrestricted";
  return grant;
}

const authority_grant::entry* authority_grant::find(uint16_t ran_function) const noexcept
{
  auto it = std::lower_bound(entries.begin(), entries.end(), ran_function, [](const entry& item, uint16_t id) {
    return item.ran_function < id;
  });
  return it != entries.end() and it->ran_function == ran_function ? &*it : nullptr;
}

bool authority_grant::may_use(uint16_t ran_function) const noexcept
{
  return unrestricted_flag or find(ran_function) != nullptr;
}

bool authority_grant::may_subscribe(uint16_t ran_function, uint16_t telemetry) const noexcept
{
  if (unrestricted_flag) {
    return true;
  }
  const entry* item = find(ran_function);
  if (item == nullptr) {
    return false;
  }
  if (item->all_telemetry) {
    return not contains(item->telemetry, telemetry) or contains(item->telemetry_added, telemetry);
  }
  return contains(item->telemetry, telemetry);
}

bool authority_grant::may_control(uint16_t ran_function, uint16_t control) const noexcept
{
  if (unrestricted_flag) {
    return true;
  }
  const entry* item = find(ran_function);
  if (item == nullptr) {
    return false;
  }
  if (item->all_controls) {
    return not contains(item->controls, control) or contains(item->controls_added, control);
  }
  return contains(item->controls, control);
}

bool authority_grant::may_control_all(uint16_t ran_function) const noexcept
{
  if (unrestricted_flag) {
    return true;
  }
  const entry* item = find(ran_function);
  if (item == nullptr or not item->all_controls) {
    return false;
  }
  // Every protected control that the wildcard leaves out must be added back.
  return std::all_of(
      item->controls.begin(), item->controls.end(), [item](uint16_t id) { return contains(item->controls_added, id); });
}

expected<authority_policy, std::string> authority_policy::create(authority_config config)
{
  std::set<std::string> names;
  for (const auto& role : config.roles) {
    if (role.name.empty()) {
      return make_unexpected(std::string("a role has no name"));
    }
    if (not names.insert(role.name).second) {
      return make_unexpected("role '" + role.name + "' is defined twice");
    }
    for (const auto& scope : role.functions) {
      if (scope.ran_function == 0 and scope.ran_function_name.empty()) {
        return make_unexpected("a function of role '" + role.name + "' has neither an identifier nor a name");
      }
    }
  }
  for (const auto& binding : config.bindings) {
    if (names.count(binding.role) == 0) {
      return make_unexpected("a binding names role '" + binding.role + "', which is not defined");
    }
    if (not has_criterion(binding)) {
      return make_unexpected("the binding of role '" + binding.role + "' gives no criterion");
    }
  }
  if (not config.default_role.empty() and names.count(config.default_role) == 0) {
    return make_unexpected("the default role '" + config.default_role + "' is not defined");
  }
  return authority_policy(std::move(config));
}

authority_policy authority_policy::default_policy()
{
  authority_config config;
  role_config      role;
  role.name          = "default";
  role.all_functions = true;
  config.roles.push_back(std::move(role));
  config.default_role = "default";
  return authority_policy(std::move(config));
}

std::optional<authority_grant>
authority_policy::resolve(const peer_identity& peer, span<const served_function> functions, std::string* detail) const
{
  const role_binding* bound = nullptr;
  for (const auto& binding : cfg.bindings) {
    if (matches(binding, peer)) {
      bound = &binding;
      break;
    }
  }
  const std::string& role_name = bound != nullptr ? bound->role : cfg.default_role;
  if (role_name.empty()) {
    if (detail != nullptr) {
      *detail = "no role is bound to peer " + peer.describe();
    }
    return std::nullopt;
  }
  const auto role_it =
      std::find_if(cfg.roles.begin(), cfg.roles.end(), [&](const role_config& item) { return item.name == role_name; });
  if (role_it == cfg.roles.end()) {
    if (detail != nullptr) {
      *detail = "role '" + role_name + "' is not defined";
    }
    return std::nullopt;
  }
  const role_config& role = *role_it;

  authority_grant grant;
  grant.role_name         = role.name;
  grant.operator_flag     = role.operator_role;
  grant.by_reference_flag = role.by_reference;
  if (bound != nullptr) {
    grant.channel_uid = bound->data_channel_uid;
  }
  for (const auto& function : functions) {
    if (function.operator_only and not role.operator_role) {
      continue;
    }
    authority_grant::entry entry;
    entry.ran_function = function.id;
    bool granted       = false;
    if (role.all_functions) {
      granted             = true;
      entry.all_telemetry = true;
      entry.all_controls  = true;
    }
    for (const auto& scope : role.functions) {
      const bool same =
          scope.ran_function != 0 ? scope.ran_function == function.id : scope.ran_function_name == function.name;
      if (not same) {
        continue;
      }
      granted = true;
      entry.all_telemetry |= scope.all_telemetry;
      entry.all_controls |= scope.all_controls;
      // An explicit identifier grants also a protected one.
      entry.telemetry_added.insert(entry.telemetry_added.end(), scope.telemetry.begin(), scope.telemetry.end());
      entry.controls_added.insert(entry.controls_added.end(), scope.controls.begin(), scope.controls.end());
    }
    if (not granted) {
      continue;
    }
    sort_unique(entry.telemetry_added);
    sort_unique(entry.controls_added);
    if (entry.all_telemetry) {
      entry.telemetry = function.protected_telemetry;
    } else {
      entry.telemetry = entry.telemetry_added;
      entry.telemetry_added.clear();
    }
    if (entry.all_controls) {
      entry.controls = function.protected_controls;
    } else {
      entry.controls = entry.controls_added;
      entry.controls_added.clear();
    }
    sort_unique(entry.telemetry);
    sort_unique(entry.controls);
    grant.entries.push_back(std::move(entry));
  }
  std::sort(grant.entries.begin(), grant.entries.end(), [](const auto& a, const auto& b) {
    return a.ran_function < b.ran_function;
  });
  if (detail != nullptr) {
    *detail = role.name;
  }
  return grant;
}
