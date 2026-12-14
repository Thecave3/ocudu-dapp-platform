// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/runtime/abi_validation.h"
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

using namespace ocudu;
using namespace ocudu::dapp;

namespace {

std::filesystem::path fixture_path(const char* name)
{
  return std::filesystem::path(OCUDU_DAPP_TEST_CATALOG) / name;
}

TEST(BeamformerDappTest, ValidatesBeamformerInterfaceAndManifest)
{
  auto loaded = native_module_library::load(fixture_path("dapp_class_a_beamformer_fixture.so").string());
  ASSERT_EQ(loaded.error, module_load_error::none) << loaded.detail;
  ASSERT_NE(loaded.library, nullptr);
  EXPECT_EQ(validate_module(loaded.library->module()), validation_error::none);
  EXPECT_TRUE(is_class_a_interface(OCUDU_DAPP_INTERFACE_BEAMFORMER_V1));

  // Verify manifest parsing with beamformer_profile.
  const std::filesystem::path temp_dir =
      std::filesystem::temp_directory_path() / "ocudu_dapp_beamformer_manifest_test";
  std::filesystem::create_directories(temp_dir);
  const auto artifact = temp_dir / "libbf.so";
  {
    std::ofstream out(artifact, std::ios::binary);
    out << "stub";
  }
  const auto manifest_path = temp_dir / "manifest.json";
  {
    std::ofstream out(manifest_path);
    out << R"({
      "schema_version": 1,
      "package_id": "11111111-1111-4111-8111-111111111111",
      "global_name": "org.ocudu.test.beamformer",
      "vendor": "ocudu",
      "version": "1.0.0",
      "artifact": "libbf.so",
      "sha256": "0000000000000000000000000000000000000000000000000000000000000000",
      "placements": ["in_process"],
      "backends": [{"backend": "host", "required": true}],
      "interfaces": [{
        "interface_id": 65547,
        "major": 1,
        "minor": 0,
        "class": "A",
        "placements": ["in_process"],
        "threading": "per_worker",
        "binding": "required",
        "capabilities": 0,
        "beamformer_profile": {
          "max_antennas": 8,
          "max_layers": 2,
          "max_prgs": 16,
          "mode_mask": 3
        }
      }],
      "provenance": {"source_commit": "abc123", "build_id": "test"}
    })";
  }
  const auto parsed = load_package_manifest(temp_dir.string(), manifest_path.string());
  EXPECT_TRUE(parsed.ok()) << parsed.detail;
  ASSERT_EQ(parsed.record.interfaces.size(), 1U);
  ASSERT_TRUE(parsed.record.interfaces[0].beamformer.has_value());
  EXPECT_EQ(parsed.record.interfaces[0].beamformer->max_nof_antennas, 8U);
  EXPECT_EQ(parsed.record.interfaces[0].beamformer->max_nof_layers, 2U);
  EXPECT_EQ(parsed.record.interfaces[0].beamformer->max_nof_prgs, 16U);
  EXPECT_EQ(parsed.record.interfaces[0].beamformer->mode_mask, 3U);
  std::filesystem::remove_all(temp_dir);
}

TEST(BeamformerDappTest, ComputesWeightsAndSelectsCodebookBeamViaHookPoint)
{
  auto loaded = native_module_library::load(fixture_path("dapp_class_a_beamformer_fixture.so").string());
  ASSERT_EQ(loaded.error, module_load_error::none) << loaded.detail;

  ocudu_dapp_host_api_v1 host_api{};
  host_api.struct_size = sizeof(host_api);
  host_api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host_api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;

  auto created = native_instance::create(loaded.library, host_api, OCUDU_DAPP_BACKEND_HOST_V1, {});
  ASSERT_EQ(created.status, OCUDU_DAPP_OK_V1) << created.detail;
  ASSERT_EQ(created.instance->prepare().status, OCUDU_DAPP_OK_V1);
  ASSERT_EQ(created.instance->start().status, OCUDU_DAPP_OK_V1);

  auto point = native_hook_point::create(OCUDU_DAPP_INTERFACE_BEAMFORMER_V1, 1);
  ASSERT_NE(point, nullptr);
  ASSERT_EQ(point->bind(*created.instance).status, OCUDU_DAPP_OK_V1);
  ASSERT_EQ(point->activate(), OCUDU_DAPP_OK_V1);

  auto target = create_native_dl_dapp_beamformer_target(point);
  ASSERT_NE(target, nullptr);
  dl_dapp_beamformer beamformer(target);

  // Build a 4-antenna DFT codebook and pick a channel aligned with beam index 5.
  antenna_topology topology{1, 1, 4, 1};
  beam_weights_codebook codebook = generate_beam_weights_codebook(topology);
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

  point->deactivate();
  point->unbind();
  created.instance->stop();
}

} // namespace
