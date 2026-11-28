// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Cost of the authority checks of the E2 and E3 agents.
///
/// Reports the time and the heap allocations of a check per control and per subscription against a resolved grant,
/// which the agents make on their own threads for every admission and every control, and of the resolution of a
/// grant, which they make once per association.

#include "allocation_counter.h"
#include "ocudu/ran_functions/authority.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace ocudu;
using namespace ocudu::ran_functions;

namespace {

/// Keeps the compiler from removing the checks.
volatile unsigned sink = 0;

int64_t now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/// The functions of a gNB with every RAN function of the E3 agent.
std::vector<served_function> agent_functions()
{
  return {{1, "Spectrum", false, {}, {}},
          {10, "E3SM-OCUDU-PHY-DATA", false, {}, {}},
          {11, "E3SM-OCUDU-DAPP-MGMT", true, {}, {}},
          {12, "E3SM-ISAC", false, {}, {}},
          {13, "E3SM-LLC", false, {}, {}},
          {14, "E3SM-KPM", false, {}, {}},
          {15, "E3SM-RC", false, {1}, {}},
          {17, "E3SM-OCUDU-RAN-EVENTS", false, {20}, {}}};
}

authority_policy lab_policy()
{
  authority_config config;
  role_config      scheduler;
  scheduler.name = "scheduler";
  scheduler.functions.push_back({13, {}, true, {}, false, {1, 2}});
  scheduler.functions.push_back({15, {}, true, {}, true, {}});
  scheduler.functions.push_back({17, {}, true, {}, false, {}});
  role_config observer;
  observer.name          = "observer";
  observer.all_functions = true;
  config.roles           = {scheduler, observer};
  for (unsigned i = 0; i != 16; ++i) {
    role_binding binding;
    binding.role        = i == 15 ? "scheduler" : "observer";
    binding.common_name = "dapp-" + std::to_string(i);
    config.bindings.push_back(binding);
  }
  return *authority_policy::create(config);
}

} // namespace

int main(int argc, char** argv)
{
  const unsigned nof_checks = argc > 1 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : 10'000'000;
  const auto     functions  = agent_functions();
  const auto     policy     = lab_policy();
  peer_identity  peer;
  peer.interface   = control_interface::e3;
  peer.kind        = identity_kind::certificate;
  peer.common_name = "dapp-15";

  // Resolution, once per association: the last binding matches.
  const unsigned nof_resolutions = 100'000;
  uint64_t       allocations     = dapp::bench::allocation_counter::thread_count();
  int64_t        started         = now_ns();
  for (unsigned i = 0; i != nof_resolutions; ++i) {
    auto grant = policy.resolve(peer, functions);
    sink       = sink + (grant ? 1 : 0);
  }
  const double resolve_ns = static_cast<double>(now_ns() - started) / nof_resolutions;
  const double resolve_allocations =
      static_cast<double>(dapp::bench::allocation_counter::thread_count() - allocations) / nof_resolutions;

  const auto grant = *policy.resolve(peer, functions);
  // Per control: an LLC control, granted, and an RC control, granted by a wildcard; per subscription: a RAN events
  // stream, and the protected message copy, refused.
  allocations = dapp::bench::allocation_counter::thread_count();
  started     = now_ns();
  for (unsigned i = 0; i != nof_checks; ++i) {
    sink = sink + grant.may_control(13, static_cast<uint16_t>(1 + (i & 1))) + grant.may_control(15, 2);
  }
  const double control_ns          = static_cast<double>(now_ns() - started) / (2.0 * nof_checks);
  const auto   control_allocations = dapp::bench::allocation_counter::thread_count() - allocations;

  allocations = dapp::bench::allocation_counter::thread_count();
  started     = now_ns();
  for (unsigned i = 0; i != nof_checks; ++i) {
    sink = sink + grant.may_subscribe(17, static_cast<uint16_t>(1 + (i % 27))) + grant.may_subscribe(17, 20);
  }
  const double subscription_ns          = static_cast<double>(now_ns() - started) / (2.0 * nof_checks);
  const auto   subscription_allocations = dapp::bench::allocation_counter::thread_count() - allocations;

  const auto unrestricted = authority_grant::unrestricted();
  started                 = now_ns();
  for (unsigned i = 0; i != nof_checks; ++i) {
    sink = sink + unrestricted.may_control(13, static_cast<uint16_t>(1 + (i & 1)));
  }
  const double bypass_ns = static_cast<double>(now_ns() - started) / nof_checks;

  std::printf("authority checks=%u bindings=16 functions=%zu\n", nof_checks, functions.size());
  std::printf("authority resolve_ns_per_association=%.1f resolve_allocations_per_association=%.1f\n",
              resolve_ns,
              resolve_allocations);
  std::printf("authority check_ns_per_control=%.2f allocations=%llu\n",
              control_ns,
              static_cast<unsigned long long>(control_allocations));
  std::printf("authority check_ns_per_subscription_item=%.2f allocations=%llu\n",
              subscription_ns,
              static_cast<unsigned long long>(subscription_allocations));
  std::printf("authority check_ns_without_policy=%.2f\n", bypass_ns);
  return control_allocations == 0 && subscription_allocations == 0 ? 0 : 1;
}
