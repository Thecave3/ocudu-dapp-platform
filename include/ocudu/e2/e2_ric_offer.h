// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief RAN functions that an E2 node offers to each Near-RT RIC.

#pragma once

#include "ocudu/e2/e2ap_config.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <string_view>

namespace ocudu {

/// Service model that the E2 agent serves itself, as the configuration names it.
struct e2_service_model_name {
  /// Key of the configuration.
  std::string_view key;
  /// RAN function ID under which the E2 node announces it.
  uint16_t ran_function_id;
  /// RAN function short name of the E2SM.
  std::string_view short_name;
};

/// Service models that the E2 agent serves itself.
inline constexpr std::array<e2_service_model_name, 5> e2_service_model_names = {{{"kpm", 2, "ORAN-E2SM-KPM"},
                                                                                 {"rc", 3, "ORAN-E2SM-RC"},
                                                                                 {"ccc", 4, "ORAN-E2SM-CCC"},
                                                                                 {"llc", 5, "ORAN-E2SM-LLC"},
                                                                                 {"dapp", 255, "E2SM-DAPP"}}};

/// Largest RAN function ID of E2AP.
inline constexpr unsigned e2_max_ran_function_id = 4095;

namespace detail {

inline bool equal_ignore_case(std::string_view lhs, std::string_view rhs)
{
  return lhs.size() == rhs.size() and std::equal(lhs.begin(), lhs.end(), rhs.begin(), [](char a, char b) {
           return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
         });
}

/// Returns the RAN function ID that a token states in decimal, if it is one.
inline std::optional<uint16_t> parse_ran_function_id(std::string_view token)
{
  unsigned value          = 0;
  const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);
  if (token.empty() or error != std::errc{} or end != token.data() + token.size() or value > e2_max_ran_function_id) {
    return std::nullopt;
  }
  return static_cast<uint16_t>(value);
}

} // namespace detail

/// \brief Whether a token of \c e2ap_ric_offer::functions names a RAN function.
///
/// A token is the key of a service model of the agent (\c kpm, \c rc, \c ccc, \c llc, \c dapp), its short name, or a
/// RAN function ID from 0 to 4095, the way to name a function that a RAN function core serves.
inline bool is_e2_ran_function_token(std::string_view token)
{
  return detail::parse_ran_function_id(token).has_value() or
         std::any_of(e2_service_model_names.begin(), e2_service_model_names.end(), [token](const auto& model) {
           return detail::equal_ignore_case(token, model.key) or detail::equal_ignore_case(token, model.short_name);
         });
}

/// \brief Whether the node offers a RAN function to a Near-RT RIC.
/// \param[in] offer           What the node offers to the RIC.
/// \param[in] ran_function_id RAN function ID under which the node announces the function.
/// \param[in] short_name      RAN function short name of the function.
inline bool e2_ric_offer_includes(const e2ap_ric_offer& offer, uint16_t ran_function_id, std::string_view short_name)
{
  if (not offer.functions.has_value()) {
    return true;
  }
  return std::any_of(offer.functions->begin(), offer.functions->end(), [&](const std::string& token) {
    if (detail::parse_ran_function_id(token) == ran_function_id) {
      return true;
    }
    if (detail::equal_ignore_case(token, short_name)) {
      return true;
    }
    return std::any_of(e2_service_model_names.begin(), e2_service_model_names.end(), [&](const auto& model) {
      return detail::equal_ignore_case(token, model.key) and detail::equal_ignore_case(short_name, model.short_name);
    });
  });
}

/// \brief Whether the node offers a service model of the agent to a Near-RT RIC.
/// \param[in] offer What the node offers to the RIC.
/// \param[in] key   Key of the service model in \c e2_service_model_names.
inline bool e2_ric_offer_includes_model(const e2ap_ric_offer& offer, std::string_view key)
{
  const auto* model = std::find_if(e2_service_model_names.begin(),
                                   e2_service_model_names.end(),
                                   [key](const e2_service_model_name& item) { return item.key == key; });
  return model != e2_service_model_names.end() and
         e2_ric_offer_includes(offer, model->ran_function_id, model->short_name);
}

/// \brief Returns the configuration of the agent of one Near-RT RIC, as \c e2ap_config::ric_offer states it.
///
/// The service models that the node does not offer to the RIC are disabled, and the overrides of the offer replace the
/// values of the node. The RAN function cores are left to the factory, which offers each by its ID and short name.
inline e2ap_config apply_e2_ric_offer(const e2ap_config& cfg)
{
  e2ap_config           out     = cfg;
  const e2ap_ric_offer& offer   = cfg.ric_offer;
  auto                  offered = [&offer](std::string_view key) { return e2_ric_offer_includes_model(offer, key); };
  out.e2sm_kpm_enabled          = cfg.e2sm_kpm_enabled and offered("kpm");
  out.e2sm_rc_enabled           = cfg.e2sm_rc_enabled and offered("rc");
  out.e2sm_ccc_enabled          = cfg.e2sm_ccc_enabled and offered("ccc");
  out.e2sm_llc_enabled          = cfg.e2sm_llc_enabled and offered("llc");
  out.e2sm_dapp_enabled         = cfg.e2sm_dapp_enabled and offered("dapp");
  if (offer.e2sm_ccc_cell_structures.has_value()) {
    out.e2sm_ccc_cell_structures = *offer.e2sm_ccc_cell_structures;
  }
  if (offer.e2sm_kpm_advertise_bin_ranges.has_value()) {
    out.e2sm_kpm_advertise_bin_ranges = *offer.e2sm_kpm_advertise_bin_ranges;
  }
  return out;
}

} // namespace ocudu
