// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief End-to-end parity of a PRACH detector dApp served through the gNB adapter with the module itself.
///
///     export OCUDU_DAPP_PRACH_VECTORS=<workspace>/.build/prach_detector_vectors.bin
///     export OCUDU_DAPP_PRACH_REFERENCE_MODULE=<sdk build>/ref_prach_zc_oscfar_cpu.so
///     export OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE=<sdk build>/ref_prach_zc_oscfar_cuda.so
///     prach_dapp_reference_parity_test
///
/// The module is verified, loaded and activated by the native runtime, bound to a hook point, and served through the
/// Class-A PRACH adapter on the golden occasions, whose received samples are written into a PRACH buffer (so the
/// CBF16 rounding of the buffer applies). Every adapter result is compared with the module invoked directly on the
/// same rounded samples and the golden root sequences, the adapter's metadata and roots with the golden ones, and the
/// preambles sent at high SNR must be detected with their timing advance. The host module reads host PRACH buffers;
/// the CUDA module reads CUDA-visible PRACH buffers in place, the path of an accelerated gNB. A test whose variable is
/// unset is skipped.

#ifdef ENABLE_CUDA
#include "../../../../../lib/phy/upper/phy_acceleration_prach_buffer_factory.h"
#include <cuda_runtime.h>
#endif
#include "ocudu/dapp/runtime/artifact_verifier.h"
#include "ocudu/dapp/runtime/module_loader.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/phy/generic_functions/generic_functions_factories.h"
#include "ocudu/phy/support/prach_buffer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/channel_processors/prach/factories.h"
#include "ocudu/phy/upper/dapp/prach_dapp_detector.h"
#include "ocudu/support/math/math_utils.h"
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <vector>

using namespace ocudu;
using namespace std::chrono_literals;

namespace {

constexpr unsigned nof_fields = OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1;

/// One golden occasion of the vector file (benchmarks/prach_detection/optimization/dapp_vectors.py).
struct golden_occasion {
  ocudu_dapp_prach_detector_metadata_v1 metadata{};
  std::array<int32_t, 4>                sent{};
  std::array<float, 4>                  true_time_advance_s{};
  std::vector<cf_t>                     rx;
  std::vector<cf_t>                     roots;
  /// Raw statistic of the zc_oscfar reference algorithm (the first of the file) for every preamble.
  std::array<float, 64> reference_statistic{};
};

std::vector<golden_occasion> read_vectors(const char* path)
{
  std::ifstream file(path, std::ios::binary);
  const auto    read = [&](void* data, size_t size) {
    file.read(static_cast<char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(file);
  };
  char     magic[8];
  uint32_t header[3];
  if (!read(magic, sizeof(magic)) || std::memcmp(magic, "PRACHVEC", 8) != 0 || !read(header, sizeof(header)) ||
      header[0] != 1) {
    return {};
  }
  std::vector<golden_occasion> occasions(header[1]);
  for (auto& occasion : occasions) {
    uint32_t fields[14];
    double   times[2];
    auto&    prach = occasion.metadata;
    if (!read(fields, sizeof(fields)) || !read(prach.root_u, sizeof(prach.root_u)) || !read(times, sizeof(times)) ||
        !read(occasion.sent.data(), sizeof(occasion.sent)) ||
        !read(occasion.true_time_advance_s.data(), sizeof(occasion.true_time_advance_s))) {
      return {};
    }
    prach.struct_size           = sizeof(prach);
    prach.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    prach.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
    prach.format                = fields[0];
    prach.subcarrier_spacing_hz = fields[1];
    prach.nof_rx_ports          = fields[2];
    prach.nof_symbols           = fields[3];
    prach.sequence_length       = fields[4];
    prach.root_sequence_index   = fields[5];
    prach.zero_correlation_zone = fields[6];
    prach.cyclic_shift_length   = fields[7];
    prach.restricted_set        = fields[8];
    prach.start_preamble_index  = fields[9];
    prach.nof_preamble_indices  = fields[10];
    prach.nof_shifts_per_root   = fields[11];
    prach.nof_roots             = fields[12];
    prach.cyclic_prefix_s       = times[0];
    prach.max_time_advance_s    = times[1];
    occasion.rx.resize(static_cast<size_t>(prach.nof_rx_ports) * prach.nof_symbols * prach.sequence_length);
    occasion.roots.resize(static_cast<size_t>(prach.nof_roots) * prach.sequence_length);
    if (!read(occasion.rx.data(), occasion.rx.size() * sizeof(cf_t)) ||
        !read(occasion.roots.data(), occasion.roots.size() * sizeof(cf_t))) {
      return {};
    }
    // The statistic of the first algorithm; its timing advances and the other algorithms are not needed here.
    if (header[2] == 0 || !read(occasion.reference_statistic.data(), sizeof(occasion.reference_statistic))) {
      return {};
    }
    file.seekg(static_cast<std::streamoff>(2 * header[2] - 1) * 64 * sizeof(float), std::ios::cur);
  }
  return occasions;
}

prach_detector::configuration make_configuration(const ocudu_dapp_prach_detector_metadata_v1& prach)
{
  prach_detector::configuration config{};
  config.root_sequence_index   = prach.root_sequence_index;
  config.format                = static_cast<prach_format_type>(prach.format);
  config.restricted_set        = restricted_set_config::UNRESTRICTED;
  config.zero_correlation_zone = prach.zero_correlation_zone;
  config.start_preamble_index  = prach.start_preamble_index;
  config.nof_preamble_indices  = prach.nof_preamble_indices;
  config.nof_rx_ports          = prach.nof_rx_ports;
  switch (prach.subcarrier_spacing_hz) {
    case 1250:
      config.ra_scs = prach_subcarrier_spacing::kHz1_25;
      break;
    case 5000:
      config.ra_scs = prach_subcarrier_spacing::kHz5;
      break;
    case 15000:
      config.ra_scs = prach_subcarrier_spacing::kHz15;
      break;
    case 30000:
      config.ra_scs = prach_subcarrier_spacing::kHz30;
      break;
    case 60000:
      config.ra_scs = prach_subcarrier_spacing::kHz60;
      break;
    default:
      config.ra_scs = prach_subcarrier_spacing::kHz120;
      break;
  }
  return config;
}

/// A private catalog holding a read-only copy of the module, as the runtime requires.
class staged_module
{
public:
  explicit staged_module(const std::filesystem::path& source)
  {
    char pattern[] = "/tmp/prach-dapp-parity-XXXXXX";
    if (::mkdtemp(pattern) == nullptr) {
      return;
    }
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

/// Forwards to the native target and keeps a copy of the adapter's metadata and roots.
class recording_target final : public prach_dapp_detector_target
{
public:
  explicit recording_target(std::shared_ptr<prach_dapp_detector_target> base_) : base(std::move(base_)) {}

  bool     active() const noexcept override { return base->active(); }
  uint32_t lane_count() const noexcept override { return base->lane_count(); }
  uint32_t worker_id(uint32_t lane) const noexcept override { return base->worker_id(lane); }
  uint32_t backend_id() const noexcept override { return base->backend_id(); }
  uint32_t profile_flags() const noexcept override { return base->profile_flags(); }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_prach_detector_input_v1& input,
                                        ocudu_dapp_prach_detector_output_v1&      output) noexcept override
  {
    metadata   = *static_cast<const ocudu_dapp_prach_detector_metadata_v1*>(input.prach.metadata.data);
    rx_element = input.rx_symbols.element_type;
    roots.resize(input.root_sequences.byte_length / sizeof(cf_t));
    const void* source = reinterpret_cast<const void*>(static_cast<uintptr_t>(input.root_sequences.native_handle));
#ifdef ENABLE_CUDA
    if (input.root_sequences.domain == OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1) {
      auto stream = reinterpret_cast<cudaStream_t>(static_cast<uintptr_t>(input.invocation.execution_stream));
      static_cast<void>(
          cudaMemcpyAsync(roots.data(), source, input.root_sequences.byte_length, cudaMemcpyDeviceToHost, stream));
      static_cast<void>(cudaStreamSynchronize(stream));
    } else
#endif
    {
      std::memcpy(roots.data(), source, input.root_sequences.byte_length);
    }
    ++invocations;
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

  unsigned                              invocations{};
  uint32_t                              rx_element{};
  ocudu_dapp_prach_detector_metadata_v1 metadata{};
  std::vector<cf_t>                     roots;

private:
  std::shared_ptr<prach_dapp_detector_target> base;
};

std::shared_ptr<prach_detector_factory> host_detector_factory()
{
  auto dft = create_dft_processor_factory();
  if (!dft) {
    dft = create_dft_processor_factory_generic();
  }
  return create_prach_detector_factory_sw(dft, create_prach_generator_factory_sw());
}

/// Rows of the module invoked directly through the hook point on host or device copies of \p rx and \p roots.
std::vector<float> invoke_directly(dapp::native_hook_point&                     hook,
                                   uint32_t                                     backend,
                                   const ocudu_dapp_prach_detector_metadata_v1& prach,
                                   const std::vector<cf_t>&                     rx,
                                   const std::vector<cf_t>&                     roots,
                                   uint64_t                                     invocation_id)
{
  std::vector<float> rows(static_cast<size_t>(prach.nof_preamble_indices) * nof_fields);
  void*              rx_data        = const_cast<cf_t*>(rx.data());
  void*              root_data      = const_cast<cf_t*>(roots.data());
  void*              detection_data = rows.data();
  uint64_t           stream_handle  = 0;
  uint32_t           domain         = OCUDU_DAPP_MEM_HOST_V1;
#ifdef ENABLE_CUDA
  cudaStream_t stream = nullptr;
  if (backend == OCUDU_DAPP_BACKEND_CUDA_V1) {
    domain = OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1;
    EXPECT_EQ(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), cudaSuccess);
    EXPECT_EQ(cudaMalloc(&rx_data, rx.size() * sizeof(cf_t)), cudaSuccess);
    EXPECT_EQ(cudaMalloc(&root_data, roots.size() * sizeof(cf_t)), cudaSuccess);
    EXPECT_EQ(cudaMalloc(&detection_data, rows.size() * sizeof(float)), cudaSuccess);
    EXPECT_EQ(cudaMemcpy(rx_data, rx.data(), rx.size() * sizeof(cf_t), cudaMemcpyHostToDevice), cudaSuccess);
    EXPECT_EQ(cudaMemcpy(root_data, roots.data(), roots.size() * sizeof(cf_t), cudaMemcpyHostToDevice), cudaSuccess);
    stream_handle = reinterpret_cast<uintptr_t>(stream);
  }
#endif
  const auto tensor = [&](void*                           data,
                          uint32_t                        element,
                          uint32_t                        size,
                          uint32_t                        access,
                          uint32_t                        layout,
                          std::initializer_list<uint64_t> dimensions,
                          uint64_t                        allocation) {
    ocudu_dapp_tensor_view_v1 view{};
    view.struct_size           = sizeof(view);
    view.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    view.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
    view.domain                = domain;
    view.backend_id            = backend;
    view.element_type          = element;
    view.rank                  = dimensions.size();
    view.access                = access | (domain == OCUDU_DAPP_MEM_HOST_V1 ? OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1 : 0);
    view.allocation_id         = allocation;
    view.allocation_generation = invocation_id;
    view.lease_token           = invocation_id;
    view.native_handle         = reinterpret_cast<uintptr_t>(data);
    view.layout_id             = layout;
    view.layout_version        = 1;
    uint64_t elements          = 1;
    unsigned index             = 0;
    for (uint64_t dimension : dimensions) {
      view.dimensions[index++] = dimension;
      elements *= dimension;
    }
    uint64_t stride = size;
    for (unsigned dimension = view.rank; dimension != 0; --dimension) {
      view.byte_strides[dimension - 1] = stride;
      stride *= view.dimensions[dimension - 1];
    }
    view.byte_length = elements * size;
    return view;
  };
  ocudu_dapp_prach_detector_input_v1 input{};
  input.invocation.struct_size           = sizeof(input.invocation);
  input.invocation.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  input.invocation.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
  input.invocation.invocation_id         = invocation_id;
  input.invocation.worker_id             = hook.worker_id(0);
  input.invocation.deadline_monotonic_ns = std::numeric_limits<uint64_t>::max();
  input.invocation.execution_stream      = stream_handle;
  input.invocation.input_generation      = invocation_id;
  input.invocation.output_generation     = invocation_id;
  input.rx_symbols                       = tensor(rx_data,
                            OCUDU_DAPP_ELEMENT_CF32_V1,
                            sizeof(cf_t),
                            OCUDU_DAPP_ACCESS_READ_V1,
                            OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                                                  {prach.nof_rx_ports, prach.nof_symbols, prach.sequence_length},
                            0x9001);
  input.root_sequences                   = tensor(root_data,
                                OCUDU_DAPP_ELEMENT_CF32_V1,
                                sizeof(cf_t),
                                OCUDU_DAPP_ACCESS_READ_V1,
                                OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1,
                                                  {prach.nof_roots, prach.sequence_length},
                                0x9002);
  input.prach.struct_size                = sizeof(input.prach);
  input.prach.abi_major                  = OCUDU_DAPP_ABI_MAJOR_V1;
  input.prach.abi_minor                  = OCUDU_DAPP_ABI_MINOR_V1;
  input.prach.metadata_schema_id         = OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1;
  input.prach.metadata_schema_version    = 1;
  input.prach.metadata                   = {&prach, sizeof(prach), 0};
  ocudu_dapp_prach_detector_output_v1 output{};
  output.detections  = tensor(detection_data,
                             OCUDU_DAPP_ELEMENT_F32_V1,
                             sizeof(float),
                             OCUDU_DAPP_ACCESS_WRITE_V1,
                             OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1,
                              {prach.nof_preamble_indices, nof_fields},
                             0x9003);
  const auto invoked = hook.invoke(0, input, output);
  EXPECT_EQ(invoked.status, OCUDU_DAPP_OK_V1);
#ifdef ENABLE_CUDA
  if (backend == OCUDU_DAPP_BACKEND_CUDA_V1) {
    EXPECT_EQ(cudaMemcpyAsync(rows.data(), detection_data, rows.size() * sizeof(float), cudaMemcpyDeviceToHost, stream),
              cudaSuccess);
    EXPECT_EQ(cudaStreamSynchronize(stream), cudaSuccess);
    for (void* pointer : {rx_data, root_data, detection_data}) {
      static_cast<void>(cudaFree(pointer));
    }
    static_cast<void>(cudaStreamDestroy(stream));
  }
#endif
  return rows;
}

/// Golden occasions sent at least 10 dB above the operating point of their configuration (see dapp_vectors.py: per
/// configuration, 6 empty occasions, single preambles at +0, 2, 4, 6, 8, 10, 14, 20 dB, pairs at +4, 10, 16, 24 dB).
bool high_snr(unsigned index)
{
  const unsigned slot = index % 18;
  return (slot >= 11 && slot <= 13) || slot >= 15;
}

/// [Implementation-defined] Reference statistic above every calibrated zc_oscfar threshold (at most 35): a preamble
/// beyond it is one the reference algorithm detects. A weak user next to a strong one on a single port can fall short
/// even at high SNR.
constexpr float clear_reference_statistic = 50.0F;

using buffer_maker = std::unique_ptr<prach_buffer> (*)(bool long_preamble, unsigned nof_ports);

/// Serves the golden occasions through \p module on \p backend and compares every result with the module itself.
/// \p rx_element is the element type the module receives the samples in: CBF16 when it reads a CUDA-visible PRACH
/// buffer in place.
void expect_parity(const char*  module,
                   uint32_t     backend,
                   buffer_maker make_buffer,
                   bool         map_results = true,
                   bool         rx_in_place = true,
                   uint32_t     rx_element  = OCUDU_DAPP_ELEMENT_CF32_V1)
{
  const char* vector_path = std::getenv("OCUDU_DAPP_PRACH_VECTORS");
  ASSERT_NE(vector_path, nullptr) << "OCUDU_DAPP_PRACH_VECTORS not set";
  const auto occasions = read_vectors(vector_path);
  ASSERT_FALSE(occasions.empty()) << "unreadable vector file " << vector_path;

  staged_module staged(module);
  ASSERT_FALSE(staged.directory.empty());
  dapp::artifact_verifier verifier(staged.directory.string());
  auto                    inspected = verifier.inspect(staged.path.string());
  ASSERT_TRUE(inspected);
  auto approved = verifier.verify(staged.path.string(), inspected.digest);
  ASSERT_TRUE(approved);
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  auto library     = dapp::load_native_module(std::move(*approved.artifact), host);
  ASSERT_TRUE(library.library) << library.detail;
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  auto created    = dapp::native_instance::create(library.library, api, nullptr, backend);
  ASSERT_TRUE(created) << created.operation.detail;
  auto& instance = *created.instance;
  ASSERT_TRUE(instance.prepare(nullptr, nullptr));
  ASSERT_TRUE(instance.arm(nullptr));
  ASSERT_TRUE(instance.enter_shadow());
  ASSERT_TRUE(instance.activate());

  auto point = dapp::native_hook_point::create(OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1, 0, 1);
  ASSERT_TRUE(point) << point.detail;
  std::shared_ptr<dapp::native_hook_point> hook(std::move(point.point));
  ASSERT_EQ(hook->activate(instance), OCUDU_DAPP_OK_V1);

  auto target = std::make_shared<recording_target>(create_native_prach_dapp_detector_target(hook));
  auto factory =
      create_prach_dapp_detector_factory(host_detector_factory(),
                                         target,
                                         create_prach_generator_factory_sw(),
                                         {.nof_lanes = 1, .map_results = map_results, .rx_in_place = rx_in_place});
  ASSERT_NE(factory, nullptr);
  auto detector = factory->create();
  ASSERT_NE(detector, nullptr);

  unsigned nof_sent = 0;
  for (unsigned index = 0; index != occasions.size(); ++index) {
    SCOPED_TRACE("occasion " + std::to_string(index));
    const auto&    occasion = occasions[index];
    const auto&    golden   = occasion.metadata;
    const unsigned length   = golden.sequence_length;
    const auto     config   = make_configuration(golden);
    auto           buffer   = make_buffer(length == 839, golden.nof_rx_ports);
    ASSERT_NE(buffer, nullptr);

    // The buffer holds CBF16 samples: the module sees the rounded ones.
    std::vector<cf_t> rounded(occasion.rx.size());
    for (unsigned port = 0; port != golden.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != golden.nof_symbols; ++symbol) {
        const size_t  offset      = (static_cast<size_t>(port) * golden.nof_symbols + symbol) * length;
        span<cbf16_t> destination = buffer->get_symbol(port, 0, 0, symbol);
        for (unsigned k = 0; k != length; ++k) {
          destination[k]      = cbf16_t(occasion.rx[offset + k]);
          rounded[offset + k] = to_cf(destination[k]);
        }
      }
    }

    const unsigned before = target->invocations;
    const auto     result = detector->detect(*buffer, config);
    ASSERT_EQ(target->invocations, before + 1);
    EXPECT_EQ(target->rx_element, rx_element);

    // The RSSI is the average power of the rounded samples, however the adapter or the module accumulates it.
    double energy = 0.0;
    for (const cf_t sample : rounded) {
      energy += std::norm(std::complex<double>(sample));
    }
    EXPECT_NEAR(result.rssi_dB, convert_power_to_dB(static_cast<float>(energy / rounded.size())), 1e-3F);

    // The adapter describes the occasion and its roots as the golden vectors do.
    const auto& prach = target->metadata;
    EXPECT_EQ(prach.format, golden.format);
    EXPECT_EQ(prach.subcarrier_spacing_hz, golden.subcarrier_spacing_hz);
    EXPECT_EQ(prach.nof_symbols, golden.nof_symbols);
    EXPECT_EQ(prach.cyclic_shift_length, golden.cyclic_shift_length);
    EXPECT_EQ(prach.nof_shifts_per_root, golden.nof_shifts_per_root);
    ASSERT_EQ(prach.nof_roots, golden.nof_roots);
    for (unsigned root = 0; root != golden.nof_roots; ++root) {
      EXPECT_EQ(prach.root_u[root], golden.root_u[root]) << "root " << root;
    }
    EXPECT_NEAR(prach.cyclic_prefix_s, golden.cyclic_prefix_s, 1e-12);
    EXPECT_NEAR(prach.max_time_advance_s, golden.max_time_advance_s, 1e-12);
    ASSERT_EQ(target->roots.size(), occasion.roots.size());
    float root_error = 0.0F;
    for (size_t k = 0; k != occasion.roots.size(); ++k) {
      root_error = std::max(root_error, std::abs(target->roots[k] - occasion.roots[k]));
    }
    EXPECT_LT(root_error, 1e-3F);

    // The adapter reports exactly the module's detected rows.
    const auto rows = invoke_directly(*hook, backend, golden, rounded, occasion.roots, 1000000 + index);
    unsigned   next = 0;
    for (unsigned row = 0; row != golden.nof_preamble_indices; ++row) {
      const float* fields = rows.data() + static_cast<size_t>(row) * nof_fields;
      if (fields[OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1] != 1.0F) {
        continue;
      }
      ASSERT_LT(next, result.preambles.size());
      const auto& detected = result.preambles[next++];
      EXPECT_EQ(detected.preamble_index, golden.start_preamble_index + row);
      EXPECT_NEAR(detected.detection_metric,
                  fields[OCUDU_DAPP_PRACH_DETECTION_METRIC_V1],
                  1e-4F * fields[OCUDU_DAPP_PRACH_DETECTION_METRIC_V1]);
      EXPECT_NEAR(detected.time_advance.to_seconds(), fields[OCUDU_DAPP_PRACH_DETECTION_TIME_ADVANCE_S_V1], 1e-9);
    }
    EXPECT_EQ(next, result.preambles.size());

    // Preambles sent at high SNR that the reference algorithm clearly detects are detected with their timing advance,
    // within one sample of the sequence.
    if (!high_snr(index)) {
      continue;
    }
    const double sample_s = 1.0 / (static_cast<double>(length) * golden.subcarrier_spacing_hz);
    for (unsigned user = 0; user != occasion.sent.size(); ++user) {
      if (occasion.sent[user] < 0 || occasion.reference_statistic[occasion.sent[user]] < clear_reference_statistic) {
        continue;
      }
      ++nof_sent;
      const auto found = std::find_if(result.preambles.begin(), result.preambles.end(), [&](const auto& preamble) {
        return preamble.preamble_index == static_cast<unsigned>(occasion.sent[user]);
      });
      ASSERT_NE(found, result.preambles.end()) << "preamble " << occasion.sent[user] << " not detected";
      EXPECT_NEAR(found->time_advance.to_seconds(), occasion.true_time_advance_s[user], sample_s);
    }
  }
  EXPECT_GT(nof_sent, 0U);

  // The dApp served every occasion: nothing fell back to the host detector.
  const auto health = instance.health();
  EXPECT_EQ(health.class_a_fallbacks.reasons, dapp::class_a_fallback_snapshot{}.reasons);

  ASSERT_EQ(hook->deactivate(std::chrono::steady_clock::now() + 1s), OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(instance.drain(std::chrono::steady_clock::now() + 1s));
  EXPECT_TRUE(instance.unload());
}

std::unique_ptr<prach_buffer> host_buffer(bool long_preamble, unsigned nof_ports)
{
  return long_preamble ? create_prach_buffer_long(nof_ports, 1) : create_prach_buffer_short(nof_ports, 1, 1);
}

TEST(prach_dapp_reference_parity, the_host_reference_dapp_is_served_unchanged_through_the_gnb_adapter)
{
  const char* module = std::getenv("OCUDU_DAPP_PRACH_REFERENCE_MODULE");
  if (module == nullptr) {
    GTEST_SKIP() << "OCUDU_DAPP_PRACH_REFERENCE_MODULE not set";
  }
  expect_parity(module, OCUDU_DAPP_BACKEND_HOST_V1, host_buffer);
}

TEST(prach_dapp_reference_parity, the_cuda_reference_dapp_reads_the_cuda_visible_prach_buffer)
{
#ifdef ENABLE_CUDA
  const char* module = std::getenv("OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE");
  if (module == nullptr) {
    GTEST_SKIP() << "OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE not set";
  }
  // The PRACH buffers of an accelerated gNB, which the module reads in place (CBF16), or which the adapter converts
  // on the device.
  expect_parity(
      module,
      OCUDU_DAPP_BACKEND_CUDA_V1,
      +[](bool long_preamble, unsigned nof_ports) {
        auto buffer = long_preamble ? create_phy_acceleration_prach_buffer_long(nof_ports, 1, true)
                                    : create_phy_acceleration_prach_buffer_short(nof_ports, 1, 1, true);
        EXPECT_TRUE(buffer && buffer->supports_device_prach_buffer_reading());
        return buffer;
      },
      true,
      true,
      OCUDU_DAPP_ELEMENT_CBF16_V1);
  expect_parity(
      module,
      OCUDU_DAPP_BACKEND_CUDA_V1,
      +[](bool long_preamble, unsigned nof_ports) {
        auto buffer = long_preamble ? create_phy_acceleration_prach_buffer_long(nof_ports, 1, true)
                                    : create_phy_acceleration_prach_buffer_short(nof_ports, 1, 1, true);
        EXPECT_TRUE(buffer && buffer->supports_device_prach_buffer_reading());
        return buffer;
      },
      true,
      false);
#else
  GTEST_SKIP() << "built without CUDA";
#endif
}

#ifdef ENABLE_CUDA
/// The PRACH buffers of an accelerated gNB, which the adapter gathers on the device.
std::unique_ptr<prach_buffer> device_buffer(bool long_preamble, unsigned nof_ports)
{
  auto buffer = long_preamble ? create_phy_acceleration_prach_buffer_long(nof_ports, 1, true)
                              : create_phy_acceleration_prach_buffer_short(nof_ports, 1, 1, true);
  EXPECT_TRUE(buffer && buffer->supports_device_prach_buffer_reading());
  return buffer;
}
#endif

TEST(prach_dapp_reference_parity, the_cuda_reference_dapp_results_are_copied_when_not_mapped)
{
#ifdef ENABLE_CUDA
  const char* module = std::getenv("OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE");
  if (module == nullptr) {
    GTEST_SKIP() << "OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE not set";
  }
  // Device-memory detections and energy partials copied to the host: the path of a device that cannot map host
  // memory.
  expect_parity(module, OCUDU_DAPP_BACKEND_CUDA_V1, device_buffer, false, true, OCUDU_DAPP_ELEMENT_CBF16_V1);
  expect_parity(module, OCUDU_DAPP_BACKEND_CUDA_V1, device_buffer, false, false);
#else
  GTEST_SKIP() << "built without CUDA";
#endif
}

TEST(prach_dapp_reference_parity, the_cuda_reference_dapp_stages_a_host_prach_buffer)
{
#ifdef ENABLE_CUDA
  const char* module = std::getenv("OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE");
  if (module == nullptr) {
    GTEST_SKIP() << "OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE not set";
  }
  // A PRACH buffer the device cannot read: converted on the host and staged through pinned memory, in both result
  // modes.
  expect_parity(module, OCUDU_DAPP_BACKEND_CUDA_V1, host_buffer, true);
  expect_parity(module, OCUDU_DAPP_BACKEND_CUDA_V1, host_buffer, false);
#else
  GTEST_SKIP() << "built without CUDA";
#endif
}

} // namespace
