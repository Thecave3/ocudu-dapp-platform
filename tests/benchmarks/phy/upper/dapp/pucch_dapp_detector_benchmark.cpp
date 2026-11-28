// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Per-reception latency of the Class-A PUCCH dApp detector path, as a gNB runs it.
///
///     pucch_dapp_detector_benchmark -m <package.so> [-m <package.so> ...] [-R 20000] [-W 2000] [-f all] [-p 2]
///
/// Each package is verified, loaded and activated by the native runtime and bound to a PUCCH hook point; the adapter
/// decorates OCUDU's PUCCH processor, and process() runs on a resource grid holding one transmission of the format
/// over noise. OCUDU's own processor runs on the same grids for reference. For each format and configuration the
/// median, 99th percentile and mean of process() are reported, for OCUDU's processor and for every package.

#include "../../../../unittests/phy/upper/dapp/pucch_dapp_test_helpers.h"
#include "ocudu/dapp/runtime/artifact_verifier.h"
#include "ocudu/dapp/runtime/module_loader.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/phy/upper/dapp/pucch_dapp_detector.h"
#include "ocudu/support/error_handling.h"
#include "fmt/format.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <getopt.h>
#include <numeric>
#include <optional>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime.h>
#endif

using namespace ocudu;
using namespace ocudu::pucch_dapp_test;
using namespace std::chrono_literals;

namespace {

struct benchmark_options {
  std::vector<std::string> modules;
  unsigned                 nof_repetitions = 20000;
  unsigned                 nof_warmups     = 2000;
  /// Format to measure (0 to 4); all of them when unset.
  std::optional<unsigned> format;
  unsigned                nof_rx_ports = 2;
  /// Per-RE SNR of the transmission in dB.
  float snr_dB         = 10.0F;
  bool  copy_results   = false;
  bool  skip_reference = false;
  int   cpu            = -1;
  /// Completion poll window of the adapter; the adapter's default when unset.
  std::optional<std::chrono::nanoseconds> completion_poll;
};

void usage(const char* program)
{
  fmt::print("Usage: {} -m <package.so> [options]\n", program);
  fmt::print("\t-m Package to benchmark (repeatable); a file name containing \"cuda\" selects the CUDA backend\n");
  fmt::print("\t-R Measured receptions per configuration [default 20000]\n");
  fmt::print("\t-W Warm-up receptions per configuration [default 2000]\n");
  fmt::print("\t-f PUCCH format, 0 to 4 [default: all]\n");
  fmt::print("\t-p Receive ports, 1 to 4 [default 2]\n");
  fmt::print("\t-s Per-resource-element SNR of the transmission in dB [default 10]\n");
  fmt::print("\t-c CUDA packages: copy the tensors to and from device memory instead of mapping them\n");
  fmt::print("\t-P CUDA packages: completion poll window in microseconds, 0 to synchronize [default: adapter's]\n");
  fmt::print("\t-n Skip OCUDU's own processor\n");
  fmt::print("\t-a Pin the benchmark thread to this CPU\n");
}

benchmark_options parse_options(int argc, char** argv)
{
  benchmark_options options;
  int               opt = 0;
  while ((opt = getopt(argc, argv, "m:R:W:f:p:s:cP:na:h")) != -1) {
    switch (opt) {
      case 'm':
        options.modules.emplace_back(optarg);
        break;
      case 'R':
        options.nof_repetitions = std::strtoul(optarg, nullptr, 10);
        break;
      case 'W':
        options.nof_warmups = std::strtoul(optarg, nullptr, 10);
        break;
      case 'f':
        if (std::string(optarg) != "all") {
          options.format = std::strtoul(optarg, nullptr, 10);
        }
        break;
      case 'p':
        options.nof_rx_ports = std::strtoul(optarg, nullptr, 10);
        break;
      case 's':
        options.snr_dB = std::strtof(optarg, nullptr);
        break;
      case 'c':
        options.copy_results = true;
        break;
      case 'P':
        options.completion_poll = std::chrono::microseconds(std::strtoul(optarg, nullptr, 10));
        break;
      case 'n':
        options.skip_reference = true;
        break;
      case 'a':
        options.cpu = std::strtol(optarg, nullptr, 10);
        break;
      case 'h':
      default:
        usage(argv[0]);
        std::exit(opt == 'h' ? 0 : 1);
    }
  }
  report_fatal_error_if_not(options.nof_rx_ports >= 1 && options.nof_rx_ports <= 4, "Invalid number of ports.");
  report_fatal_error_if_not(!options.format || *options.format < 5, "Invalid PUCCH format.");
  report_fatal_error_if_not(options.nof_repetitions != 0, "At least one measured reception is required.");
  return options;
}

double percentile(const std::vector<double>& sorted, double fraction)
{
  if (sorted.empty()) {
    return 0.0;
  }
  const size_t index = std::min(sorted.size() - 1, static_cast<size_t>(std::ceil(fraction * sorted.size())) - 1);
  return sorted[index];
}

struct latency_summary {
  double median;
  double p99;
  double mean;
};

latency_summary summarize(std::vector<double> values)
{
  std::sort(values.begin(), values.end());
  const double mean = values.empty() ? 0.0 : std::accumulate(values.begin(), values.end(), 0.0) / values.size();
  return {percentile(values, 0.5), percentile(values, 0.99), mean};
}

void print_summary(const std::string& name, const latency_summary& summary)
{
  fmt::print(
      "  {:<46} median {:7.2f} us  p99 {:7.2f} us  mean {:7.2f} us\n", name, summary.median, summary.p99, summary.mean);
}

/// One measured configuration: its name, the grid it is received on and the call to time.
struct benchmark_case {
  std::string                                                        name;
  unsigned                                                           format;
  std::unique_ptr<resource_grid>                                     grid;
  std::function<void(pucch_processor&, const resource_grid_reader&)> process;
};

/// The configurations of every requested format, each with one transmission over noise.
std::vector<benchmark_case> make_cases(const benchmark_options& options)
{
  std::vector<benchmark_case> cases;
  std::mt19937                rng(11);
  sequence_transmitter        sequences;
  coded_transmitter           coded;
  const unsigned              ports     = options.nof_rx_ports;
  const float                 amplitude = std::sqrt(convert_dB_to_power(options.snr_dB));
  const auto                  wanted    = [&](unsigned format) { return !options.format || *options.format == format; };
  const auto                  new_grid  = [&]() {
    auto grid = make_grid(ports);
    fill_noise(*grid, ports, 1.0F, rng);
    return grid;
  };
  const std::array<uint8_t, 11> payload = {1, 0, 0, 1, 1, 1, 0, 1, 0, 1, 1};

  if (wanted(0)) {
    const auto config = format0(ports, 2, true, true);
    auto       grid   = new_grid();
    sequences.add_format0(*grid, config, 7, amplitude, rng);
    cases.push_back({"format 0, 2 HARQ-ACK + SR, hopping", 0, std::move(grid), [config](auto& p, const auto& g) {
                       static_cast<void>(p.process(g, config));
                     }});
  }
  if (wanted(1)) {
    for (const unsigned nof_ues : {1U, 3U}) {
      const auto                                   config = format1(ports, 2, true, 0, 0, 14);
      pucch_processor::format1_batch_configuration batch(config);
      if (nof_ues > 1) {
        batch.entries.insert(6, 0, {.context = std::nullopt, .nof_harq_ack = 1});
        batch.entries.insert(3, 1, {.context = std::nullopt, .nof_harq_ack = 0});
      }
      const std::array<uint8_t, 2> bits = {1, 0};
      auto                         grid = new_grid();
      sequences.add_format1(*grid, config, bits, amplitude, rng);
      cases.push_back({fmt::format("format 1, 14 symbols, hopping, {} UE(s)", nof_ues),
                       1,
                       std::move(grid),
                       [batch](auto& p, const auto& g) { static_cast<void>(p.process(g, batch)); }});
    }
  }
  if (wanted(2)) {
    for (const unsigned nof_prb : {1U, 4U}) {
      const auto config = format2(ports, nof_prb, 2, nof_prb == 1 ? 2 : 9, true);
      auto       grid   = new_grid();
      coded.add(*grid,
                config,
                span<const uint8_t>(payload).first(config.nof_harq_ack + config.nof_csi_part1),
                amplitude,
                rng);
      cases.push_back(
          {fmt::format("format 2, {} PRB, {} bits, hopping", nof_prb, config.nof_harq_ack + config.nof_csi_part1),
           2,
           std::move(grid),
           [config](auto& p, const auto& g) { static_cast<void>(p.process(g, config)); }});
    }
  }
  if (wanted(3)) {
    for (const unsigned nof_prb : {1U, 3U}) {
      const auto config = format3(ports, nof_prb, 14, 2, 9, true, false, false);
      auto       grid   = new_grid();
      coded.add(*grid, config, span<const uint8_t>(payload).first(11), amplitude, rng);
      cases.push_back({fmt::format("format 3, {} PRB, 14 symbols, 11 bits, hopping", nof_prb),
                       3,
                       std::move(grid),
                       [config](auto& p, const auto& g) { static_cast<void>(p.process(g, config)); }});
    }
  }
  if (wanted(4)) {
    const auto config = format4(ports, 14, 2, 9, true, 2, 1, false);
    auto       grid   = new_grid();
    coded.add(*grid, config, span<const uint8_t>(payload).first(11), amplitude, rng);
    cases.push_back(
        {"format 4, 14 symbols, OCC 2, 11 bits, hopping", 4, std::move(grid), [config](auto& p, const auto& g) {
           static_cast<void>(p.process(g, config));
         }});
  }
  return cases;
}

std::vector<double> measure(pucch_processor& processor, const benchmark_case& entry, const benchmark_options& options)
{
  const resource_grid_reader& reader = entry.grid->get_reader();
  for (unsigned i = 0; i != options.nof_warmups; ++i) {
    entry.process(processor, reader);
  }
  std::vector<double> latencies;
  latencies.reserve(options.nof_repetitions);
  for (unsigned i = 0; i != options.nof_repetitions; ++i) {
    const auto start = std::chrono::steady_clock::now();
    entry.process(processor, reader);
    const auto stop = std::chrono::steady_clock::now();
    latencies.push_back(std::chrono::duration<double, std::micro>(stop - start).count());
  }
  return latencies;
}

/// A private catalog holding a read-only copy of the package, as the runtime requires.
class staged_module
{
public:
  explicit staged_module(const std::filesystem::path& source)
  {
    char pattern[] = "/tmp/pucch-dapp-benchmark-XXXXXX";
    report_fatal_error_if_not(::mkdtemp(pattern) != nullptr, "Failed to create a catalog directory.");
    directory = pattern;
    path      = directory / source.filename();
    std::filesystem::copy_file(source, path);
    ::chmod(path.c_str(), 0555);
  }

  ~staged_module()
  {
    std::error_code error;
    std::filesystem::permissions(path, std::filesystem::perms::owner_all, error);
    std::filesystem::remove_all(directory, error);
  }

  std::filesystem::path directory;
  std::filesystem::path path;
};

/// A package loaded, activated and bound to a one-lane PUCCH hook point.
class bound_package
{
public:
  bound_package(const std::string& module, uint32_t backend) : staged(module)
  {
    dapp::artifact_verifier verifier(staged.directory.string());
    auto                    inspected = verifier.inspect(staged.path.string());
    report_fatal_error_if_not(inspected, "Failed to inspect {}.", module);
    auto approved = verifier.verify(staged.path.string(), inspected.digest);
    report_fatal_error_if_not(approved, "Failed to verify {}.", module);
    ocudu_dapp_host_info_v1 host{};
    host.struct_size = sizeof(host);
    host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
    host.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
    auto library     = dapp::load_native_module(std::move(*approved.artifact), host);
    report_fatal_error_if_not(library.library, "Failed to load {}: {}.", module, library.detail);
    ocudu_dapp_host_api_v1 api{};
    api.struct_size = sizeof(api);
    api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
    api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
    auto created    = dapp::native_instance::create(library.library, api, nullptr, backend);
    report_fatal_error_if_not(created, "Failed to create the instance of {}.", module);
    instance = std::move(created.instance);
    report_fatal_error_if_not(instance->prepare(nullptr, nullptr) && instance->arm(nullptr) &&
                                  instance->enter_shadow() && instance->activate(),
                              "Failed to activate {}.",
                              module);
    auto point = dapp::native_hook_point::create(OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1, 0, 1);
    report_fatal_error_if_not(point, "Failed to create the PUCCH hook point.");
    hook = std::move(point.point);
    report_fatal_error_if_not(hook->activate(*instance) == OCUDU_DAPP_OK_V1, "Failed to bind {}.", module);
  }

  ~bound_package()
  {
    static_cast<void>(hook->deactivate(std::chrono::steady_clock::now() + 1s));
    static_cast<void>(instance->drain(std::chrono::steady_clock::now() + 1s));
    static_cast<void>(instance->unload());
  }

  /// Fallbacks so far, per dapp::class_a_fallback_reason.
  dapp::class_a_fallback_snapshot fallbacks() const { return instance->health().class_a_fallbacks; }

  staged_module                            staged;
  std::unique_ptr<dapp::native_instance>   instance;
  std::shared_ptr<dapp::native_hook_point> hook;
};

void pin_to(int cpu)
{
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  report_fatal_error_if_not(
      pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0, "Failed to pin to CPU {}.", cpu);
}

} // namespace

int main(int argc, char** argv)
{
  const benchmark_options options = parse_options(argc, argv);
#ifdef ENABLE_CUDA
  // The scheduling policy OCUDU's CUDA L1 selects.
  static_cast<void>(cudaSetDeviceFlags(cudaDeviceScheduleYield));
  static_cast<void>(cudaGetLastError());
#endif
  if (options.cpu >= 0) {
    pin_to(options.cpu);
  }
  const auto cases = make_cases(options);
  fmt::print("PUCCH, {} rx port(s), SNR {} dB, {} receptions after {} warm-up per configuration\n",
             options.nof_rx_ports,
             options.snr_dB,
             options.nof_repetitions,
             options.nof_warmups);

  auto                                        ocudu_factory = make_ocudu_pucch_processor_factory(options.nof_rx_ports);
  std::vector<std::unique_ptr<bound_package>> packages;
  std::vector<std::unique_ptr<pucch_processor>> adapters;
  std::vector<std::string>                      names;
  for (const auto& module : options.modules) {
    const bool     cuda    = std::filesystem::path(module).filename().string().find("cuda") != std::string::npos;
    const uint32_t backend = cuda ? OCUDU_DAPP_BACKEND_CUDA_V1 : OCUDU_DAPP_BACKEND_HOST_V1;
    packages.push_back(std::make_unique<bound_package>(module, backend));
    pucch_dapp_detector_config config{.nof_lanes = 1};
    config.map_results = !options.copy_results;
    if (options.completion_poll) {
      config.completion_poll = *options.completion_poll;
    }
    auto factory = create_pucch_dapp_processor_factory(make_ocudu_pucch_processor_factory(options.nof_rx_ports),
                                                       create_native_pucch_dapp_detector_target(packages.back()->hook),
                                                       make_uci_decoder_factory(),
                                                       config);
    report_fatal_error_if_not(factory, "Failed to create the adapter.");
    adapters.push_back(factory->create());
    report_fatal_error_if_not(adapters.back(), "Failed to create the adapter's processor.");
    names.push_back(fmt::format("dApp {}{}",
                                std::filesystem::path(module).filename().string(),
                                cuda && options.copy_results ? " (copied tensors)" : ""));
  }

  auto ocudu = ocudu_factory->create();
  for (const auto& entry : cases) {
    fmt::print("{}\n", entry.name);
    if (!options.skip_reference) {
      print_summary("OCUDU PUCCH processor", summarize(measure(*ocudu, entry, options)));
    }
    for (unsigned index = 0; index != adapters.size(); ++index) {
      const auto before    = packages[index]->fallbacks();
      const auto latencies = measure(*adapters[index], entry, options);
      print_summary(names[index], summarize(latencies));
      const auto after = packages[index]->fallbacks();
      for (unsigned reason = 0; reason != dapp::nof_class_a_fallback_reasons; ++reason) {
        if (after.reasons[reason] != before.reasons[reason]) {
          // Expected only when the benchmark thread is preempted beyond the invocation deadline.
          fmt::print("    {} receptions fell back to OCUDU's processor (class_a_fallback_reason {})\n",
                     after.reasons[reason] - before.reasons[reason],
                     reason);
        }
      }
    }
  }
  adapters.clear();
  packages.clear();
  return 0;
}
