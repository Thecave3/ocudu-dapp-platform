// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Per-occasion latency of the Class-A PRACH dApp detector path, as a gNB runs it.
///
///     prach_dapp_detector_benchmark -m <package.so> [-m <package.so> ...] [-R 20000] [-f B4] [-z 0] [-p 1]
///
/// Each package is verified, loaded and activated by the native runtime and bound to a PRACH hook point; the adapter
/// decorates a host detector, and detect() runs on a PRACH buffer holding one noise occasion (optionally with a
/// preamble). A CUDA package reads a CUDA-visible PRACH buffer from create_phy_acceleration_prach_buffer_short/long,
/// the buffer of an accelerated gNB; a CPU package reads a host PRACH buffer. OCUDU's own detectors (generic host and
/// CUDA resident) run on the same samples for reference. The median, 99th percentile and mean of detect() are
/// reported; a build with -DOCUDU_DAPP_PRACH_PROFILE=ON also reports the median and mean of every adapter and runtime
/// phase.

#include "phy/upper/phy_acceleration_prach_buffer_factory.h"
#include "ocudu/dapp/runtime/artifact_verifier.h"
#include "ocudu/dapp/runtime/module_loader.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/dapp/runtime/prach_probe.h"
#include "ocudu/phy/generic_functions/generic_functions_factories.h"
#include "ocudu/phy/support/prach_buffer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/channel_processors/prach/factories.h"
#include "ocudu/phy/upper/dapp/prach_dapp_detector.h"
#include "ocudu/ran/prach/prach_preamble_information.h"
#include "ocudu/support/error_handling.h"
#include "fmt/format.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <getopt.h>
#include <limits>
#include <numeric>
#include <optional>
#include <pthread.h>
#include <random>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime.h>
#endif

using namespace ocudu;
using namespace std::chrono_literals;

namespace {

struct benchmark_options {
  std::vector<std::string> modules;
  unsigned                 nof_repetitions = 20000;
  unsigned                 nof_warmups     = 2000;
  prach_format_type        format          = prach_format_type::B4;
  unsigned                 zcz             = 0;
  unsigned                 nof_rx_ports    = 1;
  /// Per-sample SNR of the injected preamble in dB; none for a noise-only occasion.
  std::optional<double> preamble_snr_dB;
  bool                  empty_window   = false;
  bool                  copy_results   = false;
  bool                  convert_rx     = false;
  bool                  host_buffer    = false;
  bool                  skip_reference = false;
  int                   cpu            = -1;
  bool                  contention     = false;
  /// Completion poll window of the adapter; the adapter's default when unset.
  std::optional<std::chrono::nanoseconds> completion_poll;
};

void usage(const char* program)
{
  fmt::print("Usage: {} -m <package.so> [options]\n", program);
  fmt::print("\t-m Package to benchmark (repeatable); a file name containing \"cuda\" selects the CUDA backend\n");
  fmt::print("\t-R Measured detections per detector [default 20000]\n");
  fmt::print("\t-W Warm-up detections per detector [default 2000]\n");
  fmt::print("\t-f PRACH format [default B4]\n");
  fmt::print("\t-z Zero-correlation zone index [default 0]\n");
  fmt::print("\t-p Receive ports [default 1]\n");
  fmt::print("\t-s Inject a preamble at this per-sample SNR in dB [default: noise only]\n");
  fmt::print("\t-e All-zero window instead of noise\n");
  fmt::print("\t-c CUDA packages: copy the results from device memory instead of mapping them\n");
  fmt::print("\t-G CUDA packages: convert the PRACH buffer to CF32 even when the module reads it in place\n");
  fmt::print("\t-H CUDA packages: read a host PRACH buffer (host staging) instead of a CUDA-visible one\n");
  fmt::print("\t-P CUDA packages: completion poll window in microseconds, 0 to synchronize [default: adapter's]\n");
  fmt::print("\t-n Skip OCUDU's own detectors\n");
  fmt::print("\t-a Pin the benchmark thread to this CPU\n");
  fmt::print("\t-l With -a, run a busy thread on the same CPU (a gNB core shared with other work)\n");
}

benchmark_options parse_options(int argc, char** argv)
{
  benchmark_options options;
  int               opt = 0;
  while ((opt = getopt(argc, argv, "m:R:W:f:z:p:s:ecGHna:lP:h")) != -1) {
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
        options.format = to_prach_format_type(optarg);
        break;
      case 'z':
        options.zcz = std::strtoul(optarg, nullptr, 10);
        break;
      case 'p':
        options.nof_rx_ports = std::strtoul(optarg, nullptr, 10);
        break;
      case 's':
        options.preamble_snr_dB = std::strtod(optarg, nullptr);
        break;
      case 'e':
        options.empty_window = true;
        break;
      case 'G':
        options.convert_rx = true;
        break;
      case 'c':
        options.copy_results = true;
        break;
      case 'H':
        options.host_buffer = true;
        break;
      case 'n':
        options.skip_reference = true;
        break;
      case 'a':
        options.cpu = std::strtol(optarg, nullptr, 10);
        break;
      case 'P':
        options.completion_poll = std::chrono::microseconds(std::strtoul(optarg, nullptr, 10));
        break;
      case 'l':
        options.contention = true;
        break;
      default:
        usage(argv[0]);
        std::exit(opt == 'h' ? 0 : 1);
    }
  }
  return options;
}

prach_detector::configuration make_configuration(const benchmark_options& options)
{
  prach_detector::configuration config{};
  config.format                = options.format;
  config.root_sequence_index   = 1;
  config.restricted_set        = restricted_set_config::UNRESTRICTED;
  config.zero_correlation_zone = options.zcz;
  config.start_preamble_index  = 0;
  config.nof_preamble_indices  = 64;
  config.nof_rx_ports          = options.nof_rx_ports;
  if (is_long_preamble(options.format)) {
    config.ra_scs =
        options.format == prach_format_type::three ? prach_subcarrier_spacing::kHz5 : prach_subcarrier_spacing::kHz1_25;
  } else {
    config.ra_scs = prach_subcarrier_spacing::kHz30;
  }
  config.slot = slot_point(1, 0, 0);
  return config;
}

/// Samples of one occasion, CF32 [port, symbol, subcarrier]: unit-power noise, plus preamble 5 at 1 us of delay when
/// an SNR is given.
std::vector<cf_t> make_occasion(const benchmark_options& options, const prach_detector::configuration& config)
{
  const bool     long_preamble = is_long_preamble(config.format);
  const unsigned length =
      long_preamble ? prach_constants::LONG_SEQUENCE_LENGTH : prach_constants::SHORT_SEQUENCE_LENGTH;
  const auto        info = long_preamble ? get_prach_preamble_long_info(config.format)
                                         : get_prach_preamble_short_info(config.format, config.ra_scs, false);
  std::vector<cf_t> samples(static_cast<size_t>(config.nof_rx_ports) * info.nof_symbols * length);
  if (options.empty_window) {
    return samples;
  }
  std::mt19937                    rng(1234);
  std::normal_distribution<float> normal(0.0F, std::sqrt(0.5F));
  for (cf_t& sample : samples) {
    sample = {normal(rng), normal(rng)};
  }
  if (!options.preamble_snr_dB) {
    return samples;
  }
  auto                           generator = create_prach_generator_factory_sw()->create();
  prach_generator::configuration preamble{
      config.format, config.root_sequence_index, 5, config.restricted_set, config.zero_correlation_zone};
  const span<const cf_t> sequence  = generator->generate(preamble);
  const double           amplitude = std::sqrt(std::pow(10.0, *options.preamble_snr_dB / 10.0));
  const double           delay_s   = 1e-6;
  const double           scs_hz    = ra_scs_to_Hz(info.scs);
  for (unsigned port = 0; port != config.nof_rx_ports; ++port) {
    for (unsigned symbol = 0; symbol != info.nof_symbols; ++symbol) {
      cf_t* row = samples.data() + (static_cast<size_t>(port) * info.nof_symbols + symbol) * length;
      for (unsigned k = 0; k != length; ++k) {
        const std::complex<double> unit =
            std::complex<double>(sequence[k]) / static_cast<double>(std::abs(sequence[k]));
        const std::complex<double> value = unit * amplitude * std::polar(1.0, -2.0 * M_PI * scs_hz * delay_s * k);
        row[k] += cf_t(value);
      }
    }
  }
  return samples;
}

std::unique_ptr<prach_buffer>
make_buffer(const prach_detector::configuration& config, const std::vector<cf_t>& samples, bool device_visible)
{
  const bool long_preamble = is_long_preamble(config.format);
  auto       buffer = long_preamble ? create_phy_acceleration_prach_buffer_long(config.nof_rx_ports, 1, device_visible)
                                    : create_phy_acceleration_prach_buffer_short(config.nof_rx_ports, 1, 1, device_visible);
  report_fatal_error_if_not(buffer, "Failed to create the PRACH buffer.");
  report_fatal_error_if_not(!device_visible || buffer->supports_device_prach_buffer_reading(),
                            "No CUDA-visible PRACH buffer on this system.");
  const unsigned length      = buffer->get_sequence_length();
  const unsigned nof_symbols = static_cast<unsigned>(samples.size() / config.nof_rx_ports / length);
  for (unsigned port = 0; port != config.nof_rx_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      span<cbf16_t> destination = buffer->get_symbol(port, 0, 0, symbol);
      const cf_t*   source      = samples.data() + (static_cast<size_t>(port) * nof_symbols + symbol) * length;
      for (unsigned k = 0; k != length; ++k) {
        destination[k] = cbf16_t(source[k]);
      }
    }
  }
  return buffer;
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

void print_summary(const std::string& name, const latency_summary& summary, std::optional<size_t> nof_preambles)
{
  fmt::print("{:<48} median {:7.2f} us  p99 {:7.2f} us  mean {:7.2f} us{}\n",
             name,
             summary.median,
             summary.p99,
             summary.mean,
             nof_preambles ? fmt::format("  preambles {}", *nof_preambles) : std::string());
}

#ifdef OCUDU_DAPP_PRACH_PROFILE
/// Phase between two probe points, named for the report.
struct probe_phase {
  const char*             name;
  dapp::prach_probe_point from;
  dapp::prach_probe_point to;
};

using probe_at = dapp::prach_probe_point;

constexpr probe_phase cuda_phases[] = {
    {"describe (metadata)", probe_at::detect_begin, probe_at::described},
    {"roots (generation or cache lookup)", probe_at::described, probe_at::roots_ready},
    {"PRACH buffer device ordering", probe_at::roots_ready, probe_at::buffer_prepared},
    {"gather launch and root staging", probe_at::buffer_prepared, probe_at::inputs_staged},
    {"input staging (both above, or host staging)", probe_at::roots_ready, probe_at::inputs_staged},
    {"tensor views", probe_at::inputs_staged, probe_at::views_ready},
    {"hook dispatch", probe_at::views_ready, probe_at::runtime_entered},
    {"runtime input validation", probe_at::runtime_entered, probe_at::input_validated},
    {"runtime call entry", probe_at::input_validated, probe_at::module_entered},
    {"module invoke (host time)", probe_at::module_entered, probe_at::module_returned},
    {"runtime output validation and exit", probe_at::module_returned, probe_at::runtime_returned},
    {"stream synchronization", probe_at::runtime_returned, probe_at::synchronized},
    {"result mapping", probe_at::synchronized, probe_at::result_mapped},
};

constexpr probe_phase host_phases[] = {
    {"describe (metadata)", probe_at::detect_begin, probe_at::described},
    {"roots (generation or cache lookup)", probe_at::described, probe_at::roots_ready},
    {"empty-window check and conversion", probe_at::roots_ready, probe_at::inputs_staged},
    {"tensor views", probe_at::inputs_staged, probe_at::views_ready},
    {"hook dispatch", probe_at::views_ready, probe_at::runtime_entered},
    {"runtime input validation", probe_at::runtime_entered, probe_at::input_validated},
    {"runtime call entry", probe_at::input_validated, probe_at::module_entered},
    {"module invoke", probe_at::module_entered, probe_at::module_returned},
    {"runtime output validation and exit", probe_at::module_returned, probe_at::runtime_returned},
    {"result mapping", probe_at::runtime_returned, probe_at::result_mapped},
};

template <size_t N>
void print_phases(const probe_phase (&phases)[N], const std::vector<dapp::prach_probe_record>& records)
{
  fmt::print("  {:<44} {:>10} {:>10}\n", "phase", "median us", "mean us");
  double overhead_median = 0.0;
  double overhead_mean   = 0.0;
  for (const auto& phase : phases) {
    std::vector<double> values;
    values.reserve(records.size());
    for (const auto& record : records) {
      const uint64_t from = record.ns[static_cast<unsigned>(phase.from)];
      const uint64_t to   = record.ns[static_cast<unsigned>(phase.to)];
      if (from != 0 && to >= from) {
        values.push_back(static_cast<double>(to - from) / 1000.0);
      }
    }
    if (values.empty()) {
      fmt::print("  {:<44} {:>10} {:>10}\n", phase.name, "-", "-");
      continue;
    }
    const auto summary = summarize(std::move(values));
    fmt::print("  {:<44} {:10.2f} {:10.2f}\n", phase.name, summary.median, summary.mean);
    const bool part = phase.to == probe_at::buffer_prepared || phase.from == probe_at::buffer_prepared;
    if (!part && phase.from != probe_at::module_entered && phase.to != probe_at::synchronized) {
      overhead_median += summary.median;
      overhead_mean += summary.mean;
    }
  }
  fmt::print("  {:<44} {:10.2f} {:10.2f}\n", "adapter and runtime (sum)", overhead_median, overhead_mean);
}
#endif

/// Measures \p detector on \p buffer; returns the detect() latencies in microseconds.
std::vector<double> measure(prach_detector&                        detector,
                            const prach_buffer&                    buffer,
                            const prach_detector::configuration&   config,
                            const benchmark_options&               options,
                            size_t&                                nof_preambles,
                            std::vector<dapp::prach_probe_record>* records)
{
  for (unsigned i = 0; i != options.nof_warmups; ++i) {
    static_cast<void>(detector.detect(buffer, config));
  }
  std::vector<double> latencies;
  latencies.reserve(options.nof_repetitions);
  if (records != nullptr) {
    records->reserve(options.nof_repetitions);
  }
  for (unsigned i = 0; i != options.nof_repetitions; ++i) {
    const auto start  = std::chrono::steady_clock::now();
    const auto result = detector.detect(buffer, config);
    const auto stop   = std::chrono::steady_clock::now();
    latencies.push_back(std::chrono::duration<double, std::micro>(stop - start).count());
    nof_preambles = result.preambles.size();
#ifdef OCUDU_DAPP_PRACH_PROFILE
    if (records != nullptr) {
      records->push_back(dapp::prach_probe);
    }
#endif
  }
  return latencies;
}

std::shared_ptr<prach_detector_factory> host_detector_factory()
{
  auto dft = create_dft_processor_factory();
  if (!dft) {
    dft = create_dft_processor_factory_generic();
  }
  return create_prach_detector_factory_sw(dft, create_prach_generator_factory_sw());
}

/// Forwards to the native target and keeps a copy of the views of the invocation made while \c capture is set.
class capturing_target final : public prach_dapp_detector_target
{
public:
  explicit capturing_target(std::shared_ptr<prach_dapp_detector_target> base_) : base(std::move(base_)) {}

  bool     active() const noexcept override { return base->active(); }
  uint32_t lane_count() const noexcept override { return base->lane_count(); }
  uint32_t worker_id(uint32_t lane) const noexcept override { return base->worker_id(lane); }
  uint32_t backend_id() const noexcept override { return base->backend_id(); }
  uint32_t profile_flags() const noexcept override { return base->profile_flags(); }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_prach_detector_input_v1& input,
                                        ocudu_dapp_prach_detector_output_v1&      output) noexcept override
  {
    if (capture) {
      captured_input  = input;
      captured_output = output;
      metadata        = *static_cast<const ocudu_dapp_prach_detector_metadata_v1*>(input.prach.metadata.data);
      captured_input.prach.metadata.data = &metadata;
      capture                            = false;
    }
    return base->invoke(lane, input, output);
  }

  void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept override
  {
    base->report_invalid_output(lane, invocation);
  }
  void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept override
  {
    base->report_fallback(lane, reason);
  }
  void report_completion_deadline(uint32_t                        lane,
                                  const ocudu_dapp_invocation_v1& invocation,
                                  uint64_t                        observed_latency_ns,
                                  uint64_t                        deadline_ns) noexcept override
  {
    base->report_completion_deadline(lane, invocation, observed_latency_ns, deadline_ns);
  }

  bool                                  capture = false;
  ocudu_dapp_prach_detector_input_v1    captured_input{};
  ocudu_dapp_prach_detector_output_v1   captured_output{};
  ocudu_dapp_prach_detector_metadata_v1 metadata{};

private:
  std::shared_ptr<prach_dapp_detector_target> base;
};

/// \brief Measures the module alone: the captured invocation, on the adapter's staged tensors, through the hook.
///
/// A CUDA module's time includes the synchronization of the invocation's stream.
std::vector<double>
measure_module(dapp::native_hook_point& hook, const capturing_target& target, const benchmark_options& options)
{
  auto input                             = target.captured_input;
  auto output                            = target.captured_output;
  input.invocation.deadline_monotonic_ns = std::numeric_limits<uint64_t>::max();
#ifdef ENABLE_CUDA
  auto stream = reinterpret_cast<cudaStream_t>(static_cast<uintptr_t>(input.invocation.execution_stream));
#endif
  std::vector<double> latencies;
  latencies.reserve(options.nof_repetitions);
  for (unsigned i = 0, end = options.nof_warmups + options.nof_repetitions; i != end; ++i) {
    ++input.invocation.invocation_id;
    const auto start   = std::chrono::steady_clock::now();
    const auto invoked = hook.invoke(0, input, output);
#ifdef ENABLE_CUDA
    if (stream != nullptr) {
      static_cast<void>(cudaStreamSynchronize(stream));
    }
#endif
    const auto stop = std::chrono::steady_clock::now();
    report_fatal_error_if_not(invoked.status == OCUDU_DAPP_OK_V1, "The direct module invocation failed.");
    if (i >= options.nof_warmups) {
      latencies.push_back(std::chrono::duration<double, std::micro>(stop - start).count());
    }
  }
  return latencies;
}

/// Private catalog holding a read-only copy of the package, as the runtime requires.
class staged_module
{
public:
  explicit staged_module(const std::filesystem::path& source)
  {
    char pattern[] = "/tmp/prach-dapp-benchmark-XXXXXX";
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

void benchmark_module(const std::string&                   module,
                      const benchmark_options&             options,
                      const prach_detector::configuration& config,
                      const std::vector<cf_t>&             samples)
{
  const bool     cuda    = std::filesystem::path(module).filename().string().find("cuda") != std::string::npos;
  const uint32_t backend = cuda ? OCUDU_DAPP_BACKEND_CUDA_V1 : OCUDU_DAPP_BACKEND_HOST_V1;

  staged_module           staged(module);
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
  auto& instance = *created.instance;
  report_fatal_error_if_not(instance.prepare(nullptr, nullptr) && instance.arm(nullptr) && instance.enter_shadow() &&
                                instance.activate(),
                            "Failed to activate {}.",
                            module);
  auto created_point = dapp::native_hook_point::create(OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1, 0, 1);
  report_fatal_error_if_not(created_point, "Failed to create the PRACH hook point.");
  std::shared_ptr<dapp::native_hook_point> hook(std::move(created_point.point));
  report_fatal_error_if_not(hook->activate(instance) == OCUDU_DAPP_OK_V1, "Failed to bind {}.", module);

  {
    prach_dapp_detector_config adapter_config{.nof_lanes = 1};
    adapter_config.map_results = !options.copy_results;
    adapter_config.rx_in_place = !options.convert_rx;
    if (options.completion_poll) {
      adapter_config.completion_poll = *options.completion_poll;
    }
    auto target  = std::make_shared<capturing_target>(create_native_prach_dapp_detector_target(hook));
    auto factory = create_prach_dapp_detector_factory(
        host_detector_factory(), target, create_prach_generator_factory_sw(), adapter_config);
    report_fatal_error_if_not(factory, "Failed to create the adapter.");
    auto detector = factory->create();
    report_fatal_error_if_not(detector, "Failed to create the adapter's detector.");
    auto buffer = make_buffer(config, samples, cuda && !options.host_buffer);
    // The host path serves an all-zero window without the module: there is then no invocation to measure alone.
    target->capture = true;
    static_cast<void>(detector->detect(*buffer, config));
    const bool invoked = !target->capture;
    target->capture    = false;

    size_t                                nof_preambles = 0;
    std::vector<dapp::prach_probe_record> records;
    const auto latencies = measure(*detector, *buffer, config, options, nof_preambles, &records);
    print_summary(fmt::format("dApp {}{}",
                              std::filesystem::path(module).filename().string(),
                              cuda ? (options.host_buffer ? " (host buffer)" : "") : ""),
                  summarize(latencies),
                  nof_preambles);
#ifdef OCUDU_DAPP_PRACH_PROFILE
    if (cuda) {
      print_phases(cuda_phases, records);
    } else {
      print_phases(host_phases, records);
    }
#endif
    if (invoked) {
      const auto module_latency = summarize(measure_module(*hook, *target, options));
      print_summary("  module alone (hook invoke + stream sync)", module_latency, std::nullopt);
      fmt::print("  {:<44} {:10.2f} us median\n",
                 "detect() minus module alone",
                 summarize(latencies).median - module_latency.median);
    }
    const auto health    = instance.health();
    uint64_t   fallbacks = 0;
    for (uint64_t count : health.class_a_fallbacks.reasons) {
      fallbacks += count;
    }
    if (fallbacks != 0) {
      // Expected only with a competing thread, whose preemption can outlast the invocation deadline.
      report_fatal_error_if_not(options.contention, "{} detections fell back to the host detector.", fallbacks);
      fmt::print("  {} detections fell back to the host detector\n", fallbacks);
    }
  }

  report_fatal_error_if_not(
      hook->deactivate(std::chrono::steady_clock::now() + 1s) == OCUDU_DAPP_OK_V1, "Failed to unbind {}.", module);
  static_cast<void>(instance.drain(std::chrono::steady_clock::now() + 1s));
  static_cast<void>(instance.unload());
}

void benchmark_reference(const benchmark_options&             options,
                         const prach_detector::configuration& config,
                         const std::vector<cf_t>&             samples)
{
  {
    auto   detector      = host_detector_factory()->create();
    auto   buffer        = make_buffer(config, samples, false);
    size_t nof_preambles = 0;
    print_summary("OCUDU generic (host buffer)",
                  summarize(measure(*detector, *buffer, config, options, nof_preambles, nullptr)),
                  nof_preambles);
  }
  if (!is_prach_detector_acceleration_available()) {
    return;
  }
  auto dft = create_dft_processor_factory();
  if (!dft) {
    dft = create_dft_processor_factory_generic();
  }
  auto factory = create_prach_detector_factory_accelerated(dft, create_prach_generator_factory_sw(), {}, "enabled");
  report_fatal_error_if_not(factory, "Failed to create OCUDU's CUDA PRACH detector.");
  auto   detector      = factory->create();
  auto   buffer        = make_buffer(config, samples, true);
  size_t nof_preambles = 0;
  print_summary("OCUDU CUDA resident (CUDA-visible buffer)",
                summarize(measure(*detector, *buffer, config, options, nof_preambles, nullptr)),
                nof_preambles);
}

} // namespace

void pin_to(int cpu)
{
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  report_fatal_error_if_not(
      pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0, "Failed to pin to CPU {}.", cpu);
}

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
  std::atomic<bool> stop{false};
  std::thread       competitor;
  if (options.contention && options.cpu >= 0) {
    competitor = std::thread([&stop, cpu = options.cpu]() {
      pin_to(cpu);
      while (!stop.load(std::memory_order_relaxed)) {
      }
    });
  }
  const auto config  = make_configuration(options);
  const auto samples = make_occasion(options, config);
  fmt::print("PRACH format {} ZCZ {} {} rx port(s), {}, {} detections after {} warm-up{}\n",
             to_string(config.format),
             config.zero_correlation_zone,
             config.nof_rx_ports,
             options.empty_window      ? "all-zero window"
             : options.preamble_snr_dB ? fmt::format("noise + preamble at {} dB", *options.preamble_snr_dB)
                                       : std::string("noise only"),
             options.nof_repetitions,
             options.nof_warmups,
             competitor.joinable() ? ", busy thread on the same CPU" : "");
#ifndef OCUDU_DAPP_PRACH_PROFILE
  fmt::print("(phase breakdown: build with -DOCUDU_DAPP_PRACH_PROFILE=ON)\n");
#endif
  if (!options.skip_reference) {
    benchmark_reference(options, config, samples);
  }
  for (const auto& module : options.modules) {
    benchmark_module(module, options, config, samples);
  }
  stop = true;
  if (competitor.joinable()) {
    competitor.join();
  }
  return 0;
}
