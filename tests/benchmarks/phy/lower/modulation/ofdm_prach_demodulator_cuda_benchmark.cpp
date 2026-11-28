// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Per-occasion latency of the CUDA PRACH demodulator, enqueue to completion, into a device-resident buffer.

#include "phy_acceleration_prach_buffer_factory.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/phy/lower/modulation/modulation_factories.h"
#include "ocudu/phy/lower/sampling_rate.h"
#include "ocudu/ran/prach/prach_preamble_information.h"
#include "ocudu/support/benchmark_utils.h"
#include <cuda_runtime.h>
#include <getopt.h>
#include <limits>
#include <random>
#include <vector>

using namespace ocudu;

namespace {

struct bench_case {
  const char*       name;
  prach_format_type format;
  double            srate_MHz;
  unsigned          nof_prb_ul_grid;
};

static unsigned nof_repetitions = 200;
static bool     silent          = false;

static void usage(const char* prog)
{
  fmt::print("Usage: {} [-R repetitions] [-s]\n", prog);
  fmt::print("\t-R Repetitions [Default {}]\n", nof_repetitions);
  fmt::print("\t-s Toggle silent operation [Default {}]\n", silent);
  fmt::print("\t-h Show this message\n");
}

static void parse_args(int argc, char** argv)
{
  int opt = 0;
  while ((opt = getopt(argc, argv, "R:sh")) != -1) {
    switch (opt) {
      case 'R':
        nof_repetitions = std::strtol(optarg, nullptr, 10);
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

std::shared_ptr<dft_processor_factory> make_dft_factory()
{
  std::shared_ptr<dft_processor_factory> dft_factory = create_dft_processor_factory();
  if (dft_factory == nullptr) {
    dft_factory = create_dft_processor_factory_generic();
  }
  return dft_factory;
}

void benchmark_case(benchmarker& perf, const bench_case& bc)
{
  const sampling_rate                         srate     = sampling_rate::from_MHz(bc.srate_MHz);
  const ofdm_prach_demodulator::configuration config    = {.slot             = slot_point(1, 0, 0),
                                                           .format           = bc.format,
                                                           .nof_td_occasions = 1,
                                                           .nof_fd_occasions = 1,
                                                           .start_symbol     = 0,
                                                           .rb_offset        = 0,
                                                           .nof_prb_ul_grid  = bc.nof_prb_ul_grid,
                                                           .port             = 0};
  const subcarrier_spacing                    pusch_scs = to_subcarrier_spacing(config.slot.numerology());
  const unsigned                              nof_samples =
      get_prach_window_duration(config.format, pusch_scs, config.start_symbol, config.nof_td_occasions)
          .to_samples(srate.to_Hz());

  std::vector<ci16_t>                    input(nof_samples);
  std::mt19937                           rgen(0);
  std::uniform_int_distribution<int16_t> dist(-1000, 1000);
  for (ci16_t& sample : input) {
    sample = ci16_t(dist(rgen), dist(rgen));
  }

  auto factory =
      create_ofdm_prach_demodulator_factory_accelerated(make_dft_factory(), srate, frequency_range::FR1, "enabled");
  std::unique_ptr<ofdm_prach_demodulator> demodulator = (factory != nullptr) ? factory->create() : nullptr;
  std::unique_ptr<prach_buffer>           buffer      = is_long_preamble(bc.format)
                                                            ? create_phy_acceleration_prach_buffer_long(1, 1, true)
                                                            : create_phy_acceleration_prach_buffer_short(1, 1, 1, true);
  if ((demodulator == nullptr) || (buffer == nullptr) || !buffer->supports_device_prach_buffer_mapping()) {
    fmt::print("{}: the CUDA PRACH demodulator is not available.\n", bc.name);
    return;
  }

  // The buffer is never read on the host, as with the GPU detector: it stays resident on the device.
  auto demodulate_occasion = [&]() {
    demodulator->demodulate(*buffer, input, config);
    if (!buffer->synchronize_device_prach_buffer_mapping()) {
      fmt::print("{}: demodulation failed.\n", bc.name);
    }
  };
  for (unsigned i = 0; i != 10; ++i) {
    demodulate_occasion();
  }
  const unsigned dft_size = srate.get_dft_size(
      is_long_preamble(bc.format)
          ? ra_scs_to_Hz(get_prach_preamble_long_info(bc.format).scs)
          : ra_scs_to_Hz(get_prach_preamble_short_info(bc.format, to_ra_subcarrier_spacing(pusch_scs), true).scs));
  perf.new_measure(fmt::format("{} GPU occasion (DFT {})", bc.name, dft_size), nof_samples, demodulate_occasion);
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
  setenv("OCUDU_UL_CUDA_VISIBLE_PRACH_BUFFER", "managed", 0);

  benchmarker perf("Lower-PHY CUDA PRACH demodulator", nof_repetitions);
  for (const bench_case& bc : {bench_case{"B4 @61.44", prach_format_type::B4, 61.44, 106},
                               bench_case{"B4 @23.04", prach_format_type::B4, 23.04, 51},
                               bench_case{"A1 @30.72", prach_format_type::A1, 30.72, 51},
                               bench_case{"0 @61.44", prach_format_type::zero, 61.44, 106},
                               bench_case{"0 @23.04", prach_format_type::zero, 23.04, 51}}) {
    benchmark_case(perf, bc);
  }

  if (!silent) {
    perf.print_percentiles_time("microseconds", 1e-3);
  }
  return 0;
}
