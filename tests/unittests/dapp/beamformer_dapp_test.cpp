// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/runtime/abi_validation.h"
#include "ocudu/dapp/runtime/artifact_verifier.h"
#include "ocudu/dapp/runtime/module_loader.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/dapp/runtime/package_manifest.h"
#include "ocudu/dapp/use_cases/v1/beamformer.h"
#include "ocudu/phy/upper/dapp/dl_dapp_beamformer.h"
#include "ocudu/ran/beamforming/beam_weights_codebook_generator.h"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sys/stat.h>

using namespace ocudu;
using namespace ocudu::dapp;

namespace {

std::shared_ptr<native_module_library> load_beamformer_fixture()
{
  const std::string path = (std::filesystem::path(OCUDU_DAPP_TEST_CATALOG) / "dapp_class_a_beamformer_fixture.so").string();
  artifact_verifier verifier(OCUDU_DAPP_TEST_CATALOG);
  auto              inspected = verifier.inspect(path);
  if (!inspected) {
    return {};
  }
  auto approved = verifier.verify(path, inspected.digest);
  if (!approved) {
    return {};
  }
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  auto loaded      = load_native_module(std::move(*approved.artifact), host);
  return loaded.library;
}

TEST(BeamformerDappTest, ValidatesBeamformerInterfaceAndManifest)
{
  auto library = load_beamformer_fixture();
  ASSERT_NE(library, nullptr);
  EXPECT_EQ(validate_module_descriptor(&library->descriptor()), validation_error::none);
  EXPECT_TRUE(is_class_a_interface(OCUDU_DAPP_INTERFACE_BEAMFORMER_V1));

  // Verify manifest parsing with beamformer_profile using the built fixture binary.
  const auto fixture_so =
      std::filesystem::path(OCUDU_DAPP_TEST_CATALOG) / "dapp_class_a_beamformer_fixture.so";
  artifact_verifier verifier(OCUDU_DAPP_TEST_CATALOG);
  const auto        inspected = verifier.inspect(fixture_so.string());
  ASSERT_TRUE(inspected);

  const auto manifest_path = std::filesystem::path(OCUDU_DAPP_TEST_CATALOG) / "beamformer_manifest_test.json";
  ::chmod(manifest_path.c_str(), 0644);
  std::filesystem::remove(manifest_path);
  {
    std::ofstream out(manifest_path);
    out << "{\n"
           "  \"schema_version\": 1,\n"
           "  \"package_id\": \"11111111-1111-4111-8111-111111111111\",\n"
           "  \"global_name\": \"org.ocudu.test.beamformer\",\n"
           "  \"vendor\": \"ocudu\",\n"
           "  \"version\": \"1.0.0\",\n"
           "  \"artifact\": \"dapp_class_a_beamformer_fixture.so\",\n"
           "  \"sha256\": \""
        << to_hex(inspected.digest)
        << "\",\n"
           "  \"placements\": [\"in_process\"],\n"
           "  \"backends\": [\"cpu\"],\n"
           "  \"interfaces\": [{\n"
           "    \"interface_id\": 65547,\n"
           "    \"major\": 1,\n"
           "    \"minor\": 0,\n"
           "    \"class\": \"A\",\n"
           "    \"placements\": [\"in_process\"],\n"
           "    \"threading\": \"per_worker\",\n"
           "    \"binding\": \"required\",\n"
           "    \"capabilities\": 0,\n"
           "    \"beamformer_profile\": {\n"
           "      \"max_antennas\": 8,\n"
           "      \"max_layers\": 2,\n"
           "      \"max_prgs\": 16,\n"
           "      \"mode_mask\": 3\n"
           "    }\n"
           "  }]\n"
           "}\n";
  }
  ::chmod(manifest_path.c_str(), 0444);

  const auto parsed = read_package_manifest(OCUDU_DAPP_TEST_CATALOG, "beamformer_manifest_test.json");
  EXPECT_TRUE(parsed) << parsed.detail;
  if (parsed) {
    ASSERT_EQ(parsed.package->interfaces.size(), 1U);
    ASSERT_TRUE(parsed.package->interfaces[0].beamformer.has_value());
    EXPECT_EQ(parsed.package->interfaces[0].beamformer->max_nof_antennas, 8U);
    EXPECT_EQ(parsed.package->interfaces[0].beamformer->max_nof_layers, 2U);
    EXPECT_EQ(parsed.package->interfaces[0].beamformer->max_nof_prgs, 16U);
    EXPECT_EQ(parsed.package->interfaces[0].beamformer->mode_mask, 3U);
  }
  ::chmod(manifest_path.c_str(), 0644);
  std::filesystem::remove(manifest_path);
}

TEST(BeamformerDappTest, ComputesWeightsAndSelectsCodebookBeamViaHookPoint)
{
  auto library = load_beamformer_fixture();
  ASSERT_NE(library, nullptr);

  ocudu_dapp_host_api_v1 host_api{};
  host_api.struct_size = sizeof(host_api);
  host_api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host_api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;

  auto created = native_instance::create(library, host_api);
  ASSERT_TRUE(created) << created.operation.detail;
  ASSERT_TRUE(created.instance->prepare(nullptr, nullptr));
  ASSERT_TRUE(created.instance->arm(nullptr));
  ASSERT_TRUE(created.instance->enter_shadow());
  ASSERT_TRUE(created.instance->activate());

  auto point_res = native_hook_point::create(OCUDU_DAPP_INTERFACE_BEAMFORMER_V1, 0, 1);
  ASSERT_TRUE(point_res) << point_res.detail;
  std::shared_ptr<native_hook_point> point(std::move(point_res.point));
  ASSERT_EQ(point->activate(*created.instance), OCUDU_DAPP_OK_V1);

  auto target = create_native_dl_dapp_beamformer_target(point);
  ASSERT_NE(target, nullptr);
  dl_dapp_beamformer beamformer(target);

  // Build a 4-antenna DFT codebook (single_panel_two_one = 2x1 with 2 pols = 4 antennas) and pick beam index 5.
  const antenna_topology topology = antenna_topology::single_panel_two_one;
  beam_weights_codebook  codebook = generate_beam_weights_codebook(topology);
  ASSERT_GT(codebook.get_nof_beams(), 5U);
  const beam_identifier expected_beam = to_beam_id(5);

  std::vector<cf_t> channel(4);
  for (uint32_t ant = 0; ant != 4U; ++ant) {
    channel[ant] = std::conj(codebook.get_coefficient(expected_beam, ant));
  }

  dl_dapp_beamformer_request req{};
  req.cell_id           = 0;
  req.rnti              = 0x4601;
  req.nof_antennas      = 4;
  req.nof_tx_ports      = 1;
  req.nof_layers        = 1;
  req.nof_prgs          = 1;
  req.requested_modes   = OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1;
  req.channel_matrix    = channel;
  req.codebook          = &codebook;
  req.topology          = topology;
  req.normalize_weights = true;

  const auto res = beamformer.compute(req);
  EXPECT_TRUE(res.used_dapp);
  EXPECT_EQ(res.valid_modes, OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1);
  ASSERT_EQ(res.beam_ids.size(), 1U);
  EXPECT_EQ(res.beam_ids[0], expected_beam);
  ASSERT_EQ(res.weights.size(), 4U);
  double norm_sq = 0.0;
  for (cf_t w : res.weights) {
    norm_sq += std::norm(w);
  }
  EXPECT_NEAR(norm_sq, 1.0, 1e-4);

  // Verify conversion to OCUDU's precoding_and_beamforming_info.
  const auto precoding = res.to_precoding_and_beamforming_info();
  ASSERT_TRUE(std::holds_alternative<beam_identifier>(precoding));
  EXPECT_EQ(std::get<beam_identifier>(precoding), expected_beam);

  // Out-of-profile request (16 antennas > fixture max 8) falls back cleanly to conventional host beamformer.
  dl_dapp_beamformer_request oop{};
  oop.nof_antennas    = 16;
  oop.nof_layers      = 1;
  oop.nof_prgs        = 1;
  oop.requested_modes = OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1;
  const auto fb       = beamformer.compute(oop);
  EXPECT_FALSE(fb.used_dapp);
  ASSERT_EQ(fb.weights.size(), 16U);
  EXPECT_NEAR(std::abs(fb.weights[0]), 1.0F, 1e-5F);

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  EXPECT_EQ(point->deactivate(deadline), OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(created.instance->drain(deadline));
  EXPECT_TRUE(created.instance->unload());
}

} // namespace
