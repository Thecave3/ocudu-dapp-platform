// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Per-slot latency of the CUDA PDxCH baseband modulator (split-8 transmit), enqueue to completion.

#include "pdxch_baseband_modulator_accelerator.h"
#include "ocudu/gateways/baseband/buffer/baseband_gateway_buffer_dynamic.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/phy/lower/sampling_rate.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/ran/antenna_topology.h"
#include "ocudu/ran/beamforming/beam_weights_codebook_generator.h"
#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/resource_block.h"
#include "ocudu/support/benchmark_utils.h"
#include "ocudu/support/math/math_utils.h"
#include <cuda_runtime.h>
#include <getopt.h>
#include <numeric>
#include <random>
#include <vector>

using namespace ocudu;

namespace {

struct bench_case {
  const char* name;
  unsigned    nof_prb;
  double      srate_MHz;
};

static unsigned nof_repetitions = 200;
static bool     silent          = false;
static unsigned only_nof_prb    = 0;
static unsigned only_nof_ports  = 0;

static void usage(const char* prog)
{
  fmt::print("Usage: {} [-R repetitions] [-B PRB] [-p ports] [-s]\n", prog);
  fmt::print("\t-R Repetitions [Default {}]\n", nof_repetitions);
  fmt::print("\t-B Run only the matching PRB count [Default all]\n");
  fmt::print("\t-p Run only the matching port count [Default all]\n");
  fmt::print("\t-s Toggle silent operation [Default {}]\n", silent);
  fmt::print("\t-h Show this message\n");
}

static void parse_args(int argc, char** argv)
{
  int opt = 0;
  while ((opt = getopt(argc, argv, "R:B:p:sh")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtol(optarg, nullptr, 10);
        break;
      case 'B':
        only_nof_prb = std::strtol(optarg, nullptr, 10);
        break;
      case 'p':
        only_nof_ports = std::strtol(optarg, nullptr, 10);
        break;
      case 's':
        silent = !silent;
        break;
      case 'h':
      default:
        usage(argv[0]);
        std::exit(0);
    }
  }
}

antenna_topology topology_for(unsigned nof_ports)
{
  switch (nof_ports) {
    case 1:
      return antenna_topology::one_port;
    case 2:
      return antenna_topology::two_port;
    default:
      return antenna_topology::four_ports;
  }
}

void benchmark_case(benchmarker& perf, const bench_case& bc, unsigned nof_ports)
{
  const subcarrier_spacing scs           = subcarrier_spacing::kHz30;
  const cyclic_prefix      cp            = cyclic_prefix::NORMAL;
  const sampling_rate      srate         = sampling_rate::from_MHz(bc.srate_MHz);
  const unsigned           nof_symbols   = get_nsymb_per_slot(cp);
  const unsigned           rg_size       = bc.nof_prb * NOF_SUBCARRIERS_PER_RB;
  const unsigned           slot_index_sf = 1;
  const float              gain_dB       = -convert_power_to_dB(static_cast<float>(rg_size)) - 6.0F;
  if (!cp.is_valid(scs, srate.get_dft_size(scs))) {
    return;
  }

  std::vector<unsigned> symbol_sizes(nof_symbols);
  for (unsigned i_symbol = 0; i_symbol != nof_symbols; ++i_symbol) {
    unsigned i_symbol_sf   = slot_index_sf * nof_symbols + i_symbol;
    symbol_sizes[i_symbol] = srate.get_dft_size(scs) + cp.get_length(i_symbol_sf, scs).to_samples(srate.to_Hz());
  }
  const unsigned nof_samples = std::accumulate(symbol_sizes.begin(), symbol_sizes.end(), 0U);

  std::unique_ptr<resource_grid>     grid = create_resource_grid_factory()->create(nof_ports, nof_symbols, rg_size);
  std::mt19937                       rgen(0);
  std::uniform_int_distribution<int> bit_dist(0, 1);
  std::vector<cf_t>                  symbols(rg_size);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned i_symbol = 0; i_symbol != nof_symbols; ++i_symbol) {
      for (cf_t& re : symbols) {
        re = cf_t(bit_dist(rgen) ? M_SQRT1_2 : -M_SQRT1_2, bit_dist(rgen) ? M_SQRT1_2 : -M_SQRT1_2);
      }
      grid->get_writer().put(port, i_symbol, 0, symbols);
    }
  }

  std::unique_ptr<pdxch_baseband_modulator_accelerator> accelerator =
      create_pdxch_baseband_modulator_accelerator_cuda(scs, cp, srate, bc.nof_prb, 3.5e9, nof_ports, gain_dB);
  if ((accelerator == nullptr) ||
      !accelerator->set_beam_weights(generate_beam_weights_codebook(topology_for(nof_ports)))) {
    fmt::print("{} {}p: the CUDA modulator declined the configuration.\n", bc.name, nof_ports);
    return;
  }

  baseband_gateway_buffer_dynamic output(nof_ports, nof_samples);
  output.resize(nof_samples);
  // The lower PHY registers its output buffer once, which lets the modulator copy straight into it.
  accelerator->prepare_output_buffer(output);

  auto modulate_slot = [&]() {
    if (!accelerator->enqueue(output, grid->get_reader(), slot_index_sf * nof_symbols, symbol_sizes) ||
        !accelerator->wait()) {
      fmt::print("{} {}p: modulation failed.\n", bc.name, nof_ports);
    }
  };
  for (unsigned i = 0; i != 10; ++i) {
    modulate_slot();
  }
  perf.new_measure(
      fmt::format(
          "{} {}p GPU slot ({} IDFTs of {})", bc.name, nof_ports, nof_ports * nof_symbols, srate.get_dft_size(scs)),
      nof_samples * nof_ports,
      modulate_slot);
}

} // namespace

int main(int argc, char** argv)
{
  parse_args(argc, argv);

  int device_count = 0;
  if ((cudaGetDeviceCount(&device_count) != cudaSuccess) || (device_count == 0)) {
    cudaGetLastError();
    fmt::print("CUDA is not available.\n");
    return 0;
  }
  ocudulog::init();

  benchmarker perf("Lower-PHY CUDA OFDM modulator", nof_repetitions);
  for (const bench_case& bc : {bench_case{"5MHz", 11, 7.68},
                               bench_case{"10MHz", 24, 15.36},
                               bench_case{"20MHz", 51, 30.72},
                               bench_case{"40MHz", 106, 61.44},
                               bench_case{"100MHz", 273, 122.88},
                               // 3 x 2^k DFT sizes of the 23.04, 46.08, 92.16 and 184.32 MHz sampling rates.
                               bench_case{"20MHz@23.04", 51, 23.04},
                               bench_case{"40MHz@46.08", 106, 46.08},
                               bench_case{"80MHz@92.16", 217, 92.16},
                               bench_case{"100MHz@184.32", 273, 184.32}}) {
    if ((only_nof_prb != 0) && (bc.nof_prb != only_nof_prb)) {
      continue;
    }
    for (unsigned nof_ports : {1U, 2U, 4U}) {
      if ((only_nof_ports != 0) && (nof_ports != only_nof_ports)) {
        continue;
      }
      benchmark_case(perf, bc, nof_ports);
    }
  }

  if (!silent) {
    perf.print_percentiles_time("microseconds", 1e-3);
  }
  return 0;
}
