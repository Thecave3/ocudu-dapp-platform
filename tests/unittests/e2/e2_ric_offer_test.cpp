// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Tests of what an E2 node offers to each Near-RT RIC: the tokens that name RAN functions and the
/// configuration of the agent of one RIC.

#include "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_dapp/e2sm_dapp_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_llc/e2sm_llc_asn1_packer.h"
#include "lib/e2/e2sm/e2sm_rc/e2sm_rc_asn1_packer.h"
#include "ocudu/e2/e2_ric_offer.h"
#include <gtest/gtest.h>

using namespace ocudu;

namespace {

e2ap_ric_offer offer_of(std::vector<std::string> functions)
{
  e2ap_ric_offer offer;
  offer.functions = std::move(functions);
  return offer;
}

} // namespace

// The names of the configuration are those under which the service models announce themselves.
TEST(e2_ric_offer_test, the_service_model_names_are_those_of_the_packers)
{
  const std::vector<std::pair<uint32_t, std::string>> packers = {
      {e2sm_kpm_asn1_packer::ran_func_id, e2sm_kpm_asn1_packer::short_name},
      {e2sm_rc_asn1_packer::ran_func_id, e2sm_rc_asn1_packer::short_name},
      {e2sm_ccc_asn1_packer::ran_func_id, e2sm_ccc_asn1_packer::short_name},
      {e2sm_llc_asn1_packer::ran_func_id, e2sm_llc_asn1_packer::short_name},
      {e2sm_dapp_asn1_packer::ran_func_id, e2sm_dapp_asn1_packer::short_name}};
  ASSERT_EQ(packers.size(), e2_service_model_names.size());
  for (unsigned i = 0; i != packers.size(); ++i) {
    EXPECT_EQ(packers[i].first, e2_service_model_names[i].ran_function_id) << e2_service_model_names[i].key;
    EXPECT_EQ(packers[i].second, e2_service_model_names[i].short_name) << e2_service_model_names[i].key;
  }
}

TEST(e2_ric_offer_test, a_token_is_a_key_a_short_name_or_a_ran_function_id)
{
  for (const char* token :
       {"kpm", "rc", "ccc", "llc", "dapp", "KPM", "ORAN-E2SM-KPM", "oran-e2sm-llc", "E2SM-DAPP", "0", "77", "4095"}) {
    EXPECT_TRUE(is_e2_ran_function_token(token)) << token;
  }
  for (const char* token : {"", "kmp", "4096", "-1", "2x", "ORAN-E2SM", " kpm"}) {
    EXPECT_FALSE(is_e2_ran_function_token(token)) << token;
  }
}

TEST(e2_ric_offer_test, an_offer_includes_the_functions_that_its_tokens_name)
{
  // Without a list, every function.
  EXPECT_TRUE(e2_ric_offer_includes(e2ap_ric_offer{}, 2, "ORAN-E2SM-KPM"));
  EXPECT_TRUE(e2_ric_offer_includes(e2ap_ric_offer{}, 77, "OCUDU-TEST-CORE"));

  const e2ap_ric_offer offer = offer_of({"kpm", "77", "ocudu-test-other"});
  EXPECT_TRUE(e2_ric_offer_includes(offer, 2, "ORAN-E2SM-KPM"));
  EXPECT_TRUE(e2_ric_offer_includes(offer, 77, "OCUDU-TEST-CORE"));
  // A core by its short name.
  EXPECT_TRUE(e2_ric_offer_includes(offer, 78, "OCUDU-TEST-OTHER"));
  EXPECT_FALSE(e2_ric_offer_includes(offer, 3, "ORAN-E2SM-RC"));
  EXPECT_FALSE(e2_ric_offer_includes(offer, 255, "E2SM-DAPP"));
  // A key names the service model by its short name: a core of another function under the ID 2 is not KPM.
  EXPECT_FALSE(e2_ric_offer_includes(offer_of({"kpm"}), 2, "OCUDU-TEST-CORE"));
  // An empty list offers nothing.
  EXPECT_FALSE(e2_ric_offer_includes(offer_of({}), 2, "ORAN-E2SM-KPM"));
}

TEST(e2_ric_offer_test, the_agent_of_a_ric_serves_the_offered_service_models_with_their_overrides)
{
  e2ap_config cfg;
  cfg.e2sm_kpm_enabled              = true;
  cfg.e2sm_rc_enabled               = true;
  cfg.e2sm_ccc_enabled              = true;
  cfg.e2sm_llc_enabled              = true;
  cfg.e2sm_dapp_enabled             = false;
  cfg.e2sm_ccc_cell_structures      = true;
  cfg.e2sm_kpm_advertise_bin_ranges = true;

  // Without an offer the configuration is that of the node.
  e2ap_config out = apply_e2_ric_offer(cfg);
  EXPECT_TRUE(out.e2sm_kpm_enabled and out.e2sm_rc_enabled and out.e2sm_ccc_enabled and out.e2sm_llc_enabled);
  EXPECT_FALSE(out.e2sm_dapp_enabled);
  EXPECT_TRUE(out.e2sm_ccc_cell_structures);
  EXPECT_TRUE(out.e2sm_kpm_advertise_bin_ranges);

  cfg.ric_offer                               = offer_of({"kpm", "ccc", "dapp"});
  cfg.ric_offer.e2sm_ccc_cell_structures      = false;
  cfg.ric_offer.e2sm_kpm_advertise_bin_ranges = false;
  out                                         = apply_e2_ric_offer(cfg);
  EXPECT_TRUE(out.e2sm_kpm_enabled);
  EXPECT_FALSE(out.e2sm_rc_enabled);
  EXPECT_TRUE(out.e2sm_ccc_enabled);
  EXPECT_FALSE(out.e2sm_llc_enabled);
  // A function is offered only if the node enables it.
  EXPECT_FALSE(out.e2sm_dapp_enabled);
  EXPECT_FALSE(out.e2sm_ccc_cell_structures);
  EXPECT_FALSE(out.e2sm_kpm_advertise_bin_ranges);
}
