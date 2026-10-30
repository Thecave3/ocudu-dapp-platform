// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Compares the CUDA PDSCH DM-RS processor with the host processor on a device-mapped resource grid.

#include "resource_grid_cuda_visible_impl.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/sequence_generators/sequence_generator_factories.h"
#include "ocudu/phy/upper/signal_processors/pdsch/factories.h"
#include "ocudu/ran/beamforming/beam_identifier_helpers.h"
#include "ocudu/ran/precoding/precoding_codebooks.h"
#include "ocudu/ran/precoding_beamforming_configuration.h"
#include "ocudu/ran/resource_block.h"
#include <cuda_runtime.h>
#include <cstdlib>
#include <gtest/gtest.h>
#include <optional>
#include <random>
#include <string>

using namespace ocudu;

namespace {

struct test_case {
  dmrs_config_type      type;
  unsigned              nof_layers;
  unsigned              nof_ports;
  std::vector<unsigned> dmrs_symbols;
  unsigned              first_rb;
  unsigned              nof_rb;
  bool                  gap;      // leaves a hole of resource blocks in the allocation
  bool                  n_scid;
  unsigned              ref_point; // reference point in resource blocks
  bool                  random_weights;
  /// DM-RS antenna port of each layer; empty for ports 0 to nof_layers - 1.
  std::vector<unsigned> dmrs_ports = {};
};

std::ostream& operator<<(std::ostream& os, const test_case& tc)
{
  os << ((tc.type == dmrs_config_type::type1) ? "type1" : "type2") << " layers" << tc.nof_layers << " ports"
     << tc.nof_ports << " symbols" << tc.dmrs_symbols.size() << " rb" << tc.first_rb << "+" << tc.nof_rb
     << (tc.gap ? " gap" : "") << " nscid" << tc.n_scid << " ref" << tc.ref_point
     << (tc.random_weights ? " random" : " identity");
  for (unsigned port : tc.dmrs_ports) {
    os << " p" << port;
  }
  return os;
}

bool cuda_available()
{
  int nof_devices = 0;
  if ((cudaGetDeviceCount(&nof_devices) != cudaSuccess) || (nof_devices == 0)) {
    cudaGetLastError();
    return false;
  }
  return true;
}

class DmrsPdschProcessorCudaTest : public ::testing::TestWithParam<test_case>
{
protected:
  static constexpr unsigned nof_symbols = 14;
  static constexpr unsigned nof_subc    = 273 * NOF_SUBCARRIERS_PER_RB;

  void SetUp() override
  {
    if (!cuda_available()) {
      GTEST_SKIP() << "CUDA is not available.";
    }
    // The device path needs a grid whose device mapping is the host grid itself.
    const char* grid_mode = std::getenv("OCUDU_DL_CUDA_VISIBLE_GRID");
    if (grid_mode != nullptr) {
      saved_grid_mode = grid_mode;
    }
    setenv("OCUDU_DL_CUDA_VISIBLE_GRID", "managed", 1);
    std::shared_ptr<pseudo_random_generator_factory> prg_factory = create_pseudo_random_generator_sw_factory();
    std::shared_ptr<channel_precoder_factory>        precoder_factory = create_channel_precoder_factory("auto");
    std::shared_ptr<resource_grid_mapper_factory>    mapper_factory =
        create_resource_grid_mapper_factory(precoder_factory);
    std::shared_ptr<dmrs_pdsch_processor_factory> host_factory =
        create_dmrs_pdsch_processor_factory_sw(prg_factory, mapper_factory);
    ASSERT_NE(host_factory, nullptr);
    host_processor = host_factory->create();
    cuda_processor = create_dmrs_pdsch_processor_factory_cuda(host_factory, 0)->create();
    ASSERT_NE(host_processor, nullptr);
    ASSERT_NE(cuda_processor, nullptr);
  }

  dmrs_pdsch_processor::config_t make_config(const test_case& tc)
  {
    dmrs_pdsch_processor::config_t config = {};
    config.slot                           = slot_point(1, 3, 7);
    config.reference_point_k_rb           = tc.ref_point;
    config.type                           = tc.type;
    config.scrambling_id                  = 123;
    config.n_scid                         = tc.n_scid;
    config.amplitude                      = 0.75F;
    for (unsigned symbol : tc.dmrs_symbols) {
      config.symbols_mask.set(symbol);
    }
    config.dmrs_ports.resize(dmrs_max_ports_type(tc.type));
    if (tc.dmrs_ports.empty()) {
      config.dmrs_ports.fill(0, tc.nof_layers);
    } else {
      for (unsigned port : tc.dmrs_ports) {
        config.dmrs_ports.set(port);
      }
    }
    config.rb_mask.resize(273);
    for (unsigned rb = tc.first_rb; rb != tc.first_rb + tc.nof_rb; ++rb) {
      if (tc.gap && (rb > tc.first_rb + 3) && (rb < tc.first_rb + 8)) {
        continue;
      }
      config.rb_mask.set(rb);
    }

    precoding_weight_matrix weights(tc.nof_layers, tc.nof_ports);
    std::mt19937            rgen(7);
    std::uniform_real_distribution<float> dist(-1.0F, 1.0F);
    for (unsigned i_layer = 0; i_layer != tc.nof_layers; ++i_layer) {
      for (unsigned i_port = 0; i_port != tc.nof_ports; ++i_port) {
        cf_t weight = (i_layer == i_port) ? cf_t(1.0F, 0.0F) : cf_t(0.0F, 0.0F);
        if (tc.random_weights) {
          weight = cf_t(dist(rgen), dist(rgen));
        }
        weights.set_coefficient(weight, i_layer, i_port);
      }
    }
    config.precoding_and_beamforming = precoding_beamforming_configuration::make_wideband(
        precoding_beamforming_composite{weights, get_default_beam_list(tc.nof_ports)});
    return config;
  }

  void TearDown() override
  {
    if (saved_grid_mode.has_value()) {
      setenv("OCUDU_DL_CUDA_VISIBLE_GRID", saved_grid_mode->c_str(), 1);
    } else {
      unsetenv("OCUDU_DL_CUDA_VISIBLE_GRID");
    }
  }

  std::unique_ptr<dmrs_pdsch_processor> host_processor;
  std::unique_ptr<dmrs_pdsch_processor> cuda_processor;
  std::optional<std::string>            saved_grid_mode;
};

TEST_P(DmrsPdschProcessorCudaTest, DeviceGridMatchesHost)
{
  const test_case& tc = GetParam();

  std::unique_ptr<resource_grid> host_grid = create_resource_grid_factory()->create(tc.nof_ports, nof_symbols, nof_subc);
  resource_grid_cuda_visible_factory cuda_factory(resource_grid_cuda_visible_factory::direction::downlink);
  std::unique_ptr<resource_grid>     cuda_grid = cuda_factory.create(tc.nof_ports, nof_symbols, nof_subc);
  ASSERT_TRUE(cuda_grid->get_writer().supports_device_grid_mapping());
  host_grid->set_all_zero();
  cuda_grid->set_all_zero();

  const dmrs_pdsch_processor::config_t config = make_config(tc);
  ASSERT_TRUE(cuda_grid->get_writer().device_grid_mapping_aliases_host_grid());
  ASSERT_TRUE(cuda_processor->maps_on_device(cuda_grid->get_writer(), config));
  ASSERT_FALSE(cuda_processor->maps_on_device(host_grid->get_writer(), config));
  host_processor->map(host_grid->get_writer(), config);
  cuda_processor->map(cuda_grid->get_writer(), config);
  ASSERT_TRUE(cuda_grid->get_writer().synchronize_device_grid_mapping());

  unsigned nof_written = 0;
  for (unsigned port = 0; port != tc.nof_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      span<const cbf16_t> expected = host_grid->get_reader().get_view(port, symbol);
      span<const cbf16_t> actual   = cuda_grid->get_reader().get_view(port, symbol);
      ASSERT_EQ(expected.size(), actual.size());
      for (unsigned k = 0; k != expected.size(); ++k) {
        const cf_t e = to_cf(expected[k]);
        const cf_t a = to_cf(actual[k]);
        ASSERT_NEAR(e.real(), a.real(), 0.004F) << "port " << port << " symbol " << symbol << " subcarrier " << k;
        ASSERT_NEAR(e.imag(), a.imag(), 0.004F) << "port " << port << " symbol " << symbol << " subcarrier " << k;
        nof_written += (e != cf_t()) ? 1 : 0;
      }
    }
  }
  ASSERT_GT(nof_written, 0U);
}

INSTANTIATE_TEST_SUITE_P(DmrsPdschProcessorCuda,
                         DmrsPdschProcessorCudaTest,
                         ::testing::Values(test_case{dmrs_config_type::type1, 1, 1, {2}, 0, 52, false, false, 0, false},
                                           test_case{dmrs_config_type::type1, 2, 2, {2, 11}, 10, 100, false, true, 0, false},
                                           test_case{dmrs_config_type::type1, 4, 4, {2, 3}, 0, 273, false, false, 0, false},
                                           test_case{dmrs_config_type::type1, 4, 4, {2, 3, 10, 11}, 20, 150, true, true, 20, true},
                                           test_case{dmrs_config_type::type1, 2, 4, {2, 7, 11}, 5, 60, true, false, 0, true},
                                           test_case{dmrs_config_type::type2, 1, 2, {2}, 0, 52, false, true, 0, true},
                                           test_case{dmrs_config_type::type2, 4, 4, {2, 3}, 30, 200, false, false, 30, false},
                                           test_case{dmrs_config_type::type2, 3, 4, {2, 9}, 0, 273, true, true, 0, true},
                                           test_case{dmrs_config_type::type1, 2, 2, {2}, 0, 106, false, false, 0, true, {1, 3}},
                                           test_case{dmrs_config_type::type1, 2, 4, {2, 3}, 0, 106, false, true, 0, true, {2, 5}},
                                           test_case{dmrs_config_type::type2, 2, 2, {2}, 0, 106, false, false, 0, true, {3, 4}},
                                           test_case{dmrs_config_type::type2, 3, 4, {2, 3}, 0, 106, true, false, 0, true, {0, 7, 10}}));

} // namespace
