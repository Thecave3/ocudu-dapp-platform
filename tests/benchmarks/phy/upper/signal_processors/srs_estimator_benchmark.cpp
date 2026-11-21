// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/adt/format.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_configuration.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_factory.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_result.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_raw_copy.h"
#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/srs/srs_resource_formatter.h"
#include "ocudu/support/benchmark_utils.h"
#include "ocudu/support/error_handling.h"
#include "ocudu/support/math/complex_normal_random.h"
#include <cstring>
#include <getopt.h>
#include <random>
#ifdef ENABLE_CUDA
#include "phy_acceleration_resource_grid_factory.h"
#include <cstdlib>
#include <cuda_runtime.h>
#endif

using namespace ocudu;

static unsigned nof_repetitions = 1000;
static unsigned nof_rb          = MAX_NOF_PRBS;
static bool     silent          = false;
/// What follows each estimate, as in the SRS task of the uplink processor: nothing ("off", the tree before seam
/// srs.raw), the hook of the unarmed seam ("unarmed"), the hook of the armed seam and its copy ("armed"), or the copy
/// alone ("copy").
static std::string copy_mode        = "off";
static unsigned    nof_rx_ports_arg = 4;
static unsigned    nof_symbols_arg  = 4;
static unsigned    c_srs_arg        = 63;
/// Grid of the copy: a host grid, or a CUDA-visible grid written by a GPU producer ("cuda_visible").
static std::string grid_kind = "host";

struct channel_topology {
  unsigned nof_tx_ports;
  unsigned nof_rx_ports;
};

static std::vector<channel_topology> channel_topology_list{{1, 1}, {2, 2}, {3, 3}, {4, 4}};

static void usage(const char* prog)
{
  fmt::print("Usage: {} [-n number of RB] [-R repetitions] [-s silent]\n", prog);
  fmt::print("\t-n Number of resource blocks [Default {}]\n", nof_rb);
  fmt::print("\t-R Repetitions [Default {}]\n", nof_repetitions);
  fmt::print("\t-s Toggle silent operation [Default {}]\n", silent);
  fmt::print("\t-c SRS copy mode: off, unarmed, armed or copy [Default {}]\n", copy_mode);
  fmt::print("\t-x Receive ports [Default {}]\n", nof_rx_ports_arg);
  fmt::print("\t-y SRS symbols [Default {}]\n", nof_symbols_arg);
  fmt::print("\t-b C_SRS [Default {}]\n", c_srs_arg);
  fmt::print("\t-g Grid: host or cuda_visible [Default {}]\n", grid_kind);
  fmt::print("\t-h Show this message\n");
}

static void parse_args(int argc, char** argv)
{
  int opt = 0;
  while ((opt = getopt(argc, argv, "n:R:c:x:y:b:g:sh")) != -1) {
    switch (opt) {
      case 'n':
        nof_rb = std::strtol(optarg, nullptr, 10);
        break;
      case 'R':
        nof_repetitions = std::strtol(optarg, nullptr, 10);
        break;
      case 's':
        silent = (!silent);
        break;
      case 'c':
        copy_mode = optarg;
        break;
      case 'x':
        nof_rx_ports_arg = std::strtol(optarg, nullptr, 10);
        break;
      case 'y':
        nof_symbols_arg = std::strtol(optarg, nullptr, 10);
        break;
      case 'b':
        c_srs_arg = std::strtol(optarg, nullptr, 10);
        break;
      case 'g':
        grid_kind = optarg;
        break;
      case 'h':
      default:
        usage(argv[0]);
        std::exit(0);
    }
  }
}

// Creates a resource grid.
static std::unique_ptr<resource_grid> create_resource_grid(unsigned nof_ports, unsigned nof_symbols, unsigned nof_subc)
{
  std::shared_ptr<channel_precoder_factory> precoding_factory = create_channel_precoder_factory("auto");
  report_fatal_error_if_not(precoding_factory != nullptr, "Invalid channel precoder factory.");
  std::shared_ptr<resource_grid_factory> rg_factory = create_resource_grid_factory();
  report_fatal_error_if_not(rg_factory != nullptr, "Invalid resource grid factory.");

#ifdef ENABLE_CUDA
  if (grid_kind == "cuda_visible") {
    ::setenv("OCUDU_UL_CUDA_VISIBLE_GRID", "managed", 1);
    auto factory = create_phy_acceleration_resource_grid_factory(
        rg_factory, phy_acceleration_resource_grid_direction::uplink, true);
    report_fatal_error_if_not(factory != nullptr, "Invalid CUDA-visible resource grid factory.");
    return factory->create(nof_ports, nof_symbols, nof_subc);
  }
#endif
  report_fatal_error_if_not(grid_kind == "host", "Grid {} is not available in this build.", grid_kind);
  return rg_factory->create(nof_ports, nof_symbols, nof_subc);
}

/// Writes a host grid into a CUDA-visible grid from the device, as the fronthaul decompression does.
static void write_from_device(resource_grid& grid, const resource_grid_reader& source)
{
#ifdef ENABLE_CUDA
  cudaStream_t stream = nullptr;
  report_fatal_error_if_not(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) == cudaSuccess, "stream");
  const size_t         plane = static_cast<size_t>(source.get_nof_symbols()) * source.get_nof_subc();
  std::vector<cbf16_t> payload(source.get_nof_ports() * plane);
  for (unsigned port = 0; port != source.get_nof_ports(); ++port) {
    for (unsigned symbol = 0; symbol != source.get_nof_symbols(); ++symbol) {
      span<const cbf16_t> view = source.get_view(port, symbol);
      std::copy(view.begin(), view.end(), payload.begin() + port * plane + symbol * source.get_nof_subc());
    }
  }
  resource_grid_writer& writer = grid.get_writer();
  report_fatal_error_if_not(writer.prepare_device_grid_mapping(stream), "device mapping");
  report_fatal_error_if_not(cudaMemcpyAsync(writer.get_device_grid_bf16(),
                                            payload.data(),
                                            payload.size() * sizeof(cbf16_t),
                                            cudaMemcpyHostToDevice,
                                            stream) == cudaSuccess,
                            "device write");
  // The mirror of the grid follows the device write, as the fronthaul decompression mirrors what it writes.
  for (unsigned port = 0; port != source.get_nof_ports(); ++port) {
    for (unsigned symbol = 0; symbol != source.get_nof_symbols(); ++symbol) {
      writer.mirror_device_grid_region(stream, port, symbol, 0, source.get_nof_subc());
    }
  }
  report_fatal_error_if_not(writer.on_device_grid_mapping_enqueued(stream), "device mapping enqueued");
  report_fatal_error_if_not(cudaStreamSynchronize(stream) == cudaSuccess, "device write sync");
  cudaStreamDestroy(stream);
#else
  static_cast<void>(grid);
  static_cast<void>(source);
#endif
}

int main(int argc, char** argv)
{
  std::mt19937 rgen(0);

  parse_args(argc, argv);

  std::shared_ptr<low_papr_sequence_generator_factory> low_papr_seq_gen_factory =
      create_low_papr_sequence_generator_sw_factory();
  report_fatal_error_if_not(low_papr_seq_gen_factory, "low_papr_seq_gen_factory");

  std::shared_ptr<dft_processor_factory> dft_factory = create_dft_processor_factory();
  if (!dft_factory) {
    dft_factory = create_dft_processor_factory_generic();
  }
  report_fatal_error_if_not(dft_factory, "dft_factory");

  std::shared_ptr<time_alignment_estimator_factory> ta_est_factory =
      create_time_alignment_estimator_dft_factory(dft_factory);
  report_fatal_error_if_not(low_papr_seq_gen_factory, "low_papr_seq_gen_factory");

  std::shared_ptr<srs_estimator_factory> srs_est_factory =
      create_srs_estimator_generic_factory(low_papr_seq_gen_factory, ta_est_factory, nullptr, MAX_NOF_PRBS);

  std::unique_ptr<srs_estimator> estimator = srs_est_factory->create();
  report_fatal_error_if_not(estimator, "estimator");

  // Precoding weight distribution.
  std::uniform_real_distribution<float> weight_dist(-1.0F, 1.0F);

  benchmarker perf_meas("SRS channel estimator", nof_repetitions);

  // Grid dimensions for all test cases.
  unsigned grid_nof_symbols = get_nsymb_per_slot(cyclic_prefix::NORMAL);
  unsigned grid_nof_subcs   = MAX_NOF_SUBCARRIERS;

  unsigned           nof_rx_ports    = nof_rx_ports_arg;
  unsigned           nof_tx_ports    = 4;
  unsigned           nof_symbols     = nof_symbols_arg;
  unsigned           start_symbol    = 0;
  unsigned           bw_config_index = c_srs_arg;
  unsigned           sequence_id     = 0;
  unsigned           bw_index        = 0;
  subcarrier_spacing scs             = subcarrier_spacing::kHz30;

  // Create resource grid. The values go into a host grid first, which a CUDA-visible grid takes from the device.
  const std::string requested_grid    = grid_kind;
  grid_kind                           = "host";
  std::unique_ptr<resource_grid> grid = create_resource_grid(nof_rx_ports, grid_nof_symbols, grid_nof_subcs);
  report_fatal_error_if_not(grid, "grid");

  unsigned nof_grid_re = grid_nof_subcs * grid_nof_symbols * nof_rx_ports;

  // Create a vector to hold the randomly generated RE.
  std::vector<cf_t> random_re(nof_grid_re);

  // Standard complex normal distribution with zero mean.
  complex_normal_distribution<cf_t> c_normal_dist = {};

  // Generate random RE.
  std::generate(random_re.begin(), random_re.end(), [&rgen, &c_normal_dist]() { return c_normal_dist(rgen); });

  // Generate a RE mask and set all elements to true.
  bounded_bitset<MAX_NOF_SUBCARRIERS> re_mask = ~bounded_bitset<MAX_NOF_SUBCARRIERS>(grid_nof_subcs);

  // Fill the grid with the random RE.
  span<const cf_t> re_view(random_re);
  for (unsigned i_rx_port = 0; i_rx_port != nof_rx_ports; ++i_rx_port) {
    for (unsigned i_symbol = 0; i_symbol != grid_nof_symbols; ++i_symbol) {
      re_view = grid->get_writer().put(i_rx_port, i_symbol, 0, re_mask, re_view);
    }
  }

  std::unique_ptr<resource_grid> host_grid;
  if (requested_grid != "host") {
    grid_kind = requested_grid;
    host_grid = std::move(grid);
    grid      = create_resource_grid(nof_rx_ports, grid_nof_symbols, grid_nof_subcs);
    write_from_device(*grid, host_grid->get_reader());
  }

  srs_resource_configuration srs_resource;
  srs_resource.nof_antenna_ports   = static_cast<srs_resource_configuration::one_two_four_enum>(nof_tx_ports);
  srs_resource.nof_symbols         = static_cast<srs_nof_symbols>(nof_symbols);
  srs_resource.start_symbol        = start_symbol;
  srs_resource.configuration_index = bw_config_index;
  srs_resource.sequence_id         = sequence_id;
  srs_resource.bandwidth_index     = bw_index;
  srs_resource.comb_size           = tx_comb_size::n4;
  srs_resource.comb_offset         = 0;
  srs_resource.cyclic_shift        = 0;
  srs_resource.freq_position       = 0;
  srs_resource.freq_shift          = 0;
  srs_resource.freq_hopping        = 0;
  srs_resource.hopping             = srs_group_or_sequence_hopping::neither;
  srs_resource.periodicity         = srs_resource_configuration::periodicity_and_offset{0, 0};

  srs_estimator_configuration srs_config;
  srs_config.slot = slot_point(to_numerology_value(scs), 0);
  srs_config.ports.resize(nof_rx_ports);
  srs_config.resource = srs_resource;
  std::iota(srs_config.ports.begin(), srs_config.ports.end(), 0);

  fmt::memory_buffer str_buffer;
  fmt::format_to(std::back_inserter(str_buffer), "{}", srs_resource);

  std::string meas_descr = to_string(str_buffer);

  // The consumer of the copies gives every slot back between two repetitions, outside the measurement.
  seams::seam_bulk_area* area = nullptr;
  if (copy_mode == "armed" or copy_mode == "copy") {
    area = seams::seam_bulk_area::reserve(seams::seam_id::srs_raw, seams::srs_raw_bulk_slots, seams::srs_raw_max_bytes);
    report_fatal_error_if_not(area != nullptr and seams::seam_registry::instance().arm(seams::seam_id::srs_raw),
                              "seam srs.raw cannot be armed");
  }
  struct discarding_consumer final : seams::seam_record_visitor {
    void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
    {
      static_cast<void>(header);
      seams::srs_raw_record record;
      std::memcpy(&record, payload.data(), sizeof(record));
      bytes = record.bulk_bytes;
      area->discard(record.bulk_slot, record.bulk_generation);
      ++nof_copies;
    }
    seams::seam_bulk_area* area       = nullptr;
    uint64_t               nof_copies = 0;
    uint32_t               bytes      = 0;
  } consumer;
  consumer.area         = area;
  const auto consume    = [&consumer]() { seams::seam_registry::instance().drain(seams::seam_id::srs_raw, consumer); };
  constexpr rnti_t rnti = to_rnti(0x4601);

  meas_descr = fmt::format("{} copy={} grid={}", meas_descr, copy_mode, requested_grid);
  if (copy_mode == "off") {
    perf_meas.new_measure(
        meas_descr, 1, [&estimator, &grid, &srs_config]() { estimator->estimate(grid->get_reader(), srs_config); });
  } else if (copy_mode == "unarmed" or copy_mode == "armed") {
    perf_meas.new_measure(
        meas_descr,
        1,
        [&estimator, &grid, &srs_config]() {
          estimator->estimate(grid->get_reader(), srs_config);
          // The statement of the SRS task of the uplink processor.
          OCUDU_SEAM(srs_raw, emit_srs_raw_copy(grid->get_reader(), srs_config, rnti));
        },
        consume);
  } else if (copy_mode == "copy") {
    perf_meas.new_measure(
        meas_descr, 1, [&grid, &srs_config]() { emit_srs_raw_copy(grid->get_reader(), srs_config, rnti); }, consume);
  } else {
    report_fatal_error("Unknown copy mode {}", copy_mode);
  }
  if (area != nullptr) {
    seams::seam_registry::instance().disarm(seams::seam_id::srs_raw);
    fmt::print(
        "copies={} bytes per copy={} exhausted={}\n", consumer.nof_copies, consumer.bytes, area->stats().exhausted);
  }

  if (!silent) {
    perf_meas.print_percentiles_time("microseconds", 1e-3);
  }

  return 0;
}
