// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/phy/upper/dapp/prach_dapp_detector.h"
#include "ocudu/dapp/runtime/abi_validation.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/prach_probe.h"
#include "ocudu/ocuduvec/conversion.h"
#include "ocudu/ocuduvec/dot_prod.h"
#include "ocudu/phy/support/prach_buffer.h"
#include "ocudu/phy/upper/channel_processors/prach/factories.h"
#include "ocudu/ran/prach/prach_constants.h"
#include "ocudu/ran/prach/prach_cyclic_shifts.h"
#include "ocudu/ran/prach/prach_preamble_information.h"
#include "ocudu/support/math/math_utils.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <vector>
#ifdef ENABLE_CUDA
#include "prach_dapp_detector_cuda.h"
#include <cuda_gpu_wait_timeout.h>
#include <cuda_runtime.h>
#endif

using namespace ocudu;

namespace {

static_assert(sizeof(cf_t) == 2 * sizeof(float), "CF32 dApp tensors require two adjacent floats");
static_assert(sizeof(cbf16_t) == sizeof(uint32_t), "The device gather reads one CBF16 sample as 32 bits");

constexpr unsigned max_nof_rx      = OCUDU_DAPP_PRACH_MAX_RX_PORTS_V1;
constexpr unsigned max_nof_symbols = OCUDU_DAPP_PRACH_MAX_SYMBOLS_V1;
constexpr unsigned max_length      = OCUDU_DAPP_PRACH_LONG_SEQUENCE_LENGTH_V1;
constexpr unsigned max_nof_roots   = OCUDU_DAPP_PRACH_MAX_ROOTS_V1;
constexpr unsigned nof_fields      = OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1;
constexpr unsigned max_nof_rows    = OCUDU_DAPP_PRACH_MAX_PREAMBLES_V1;

/// Correlation IDFT sizes of OCUDU's PRACH detectors, which set the reported time resolution.
constexpr unsigned long_dft_size  = 1024;
constexpr unsigned short_dft_size = 256;

/// Memory of the tensors of one invocation.
struct tensor_memory {
  uint32_t domain;
  uint32_t backend;
  uint32_t device;
};

constexpr tensor_memory host_memory{OCUDU_DAPP_MEM_HOST_V1, OCUDU_DAPP_BACKEND_HOST_V1, 0};

template <typename T>
ocudu_dapp_tensor_view_v1 make_tensor(T*                              data,
                                      const tensor_memory&            memory,
                                      uint32_t                        element_type,
                                      uint32_t                        access,
                                      uint32_t                        layout_id,
                                      uint64_t                        allocation_id,
                                      uint64_t                        generation,
                                      std::initializer_list<uint64_t> dimensions) noexcept
{
  ocudu_dapp_tensor_view_v1 tensor{};
  tensor.struct_size    = sizeof(tensor);
  tensor.abi_major      = OCUDU_DAPP_ABI_MAJOR_V1;
  tensor.abi_minor      = OCUDU_DAPP_ABI_MINOR_V1;
  tensor.domain         = memory.domain;
  tensor.backend_id     = memory.backend;
  tensor.device_ordinal = memory.device;
  tensor.element_type   = element_type;
  tensor.rank           = dimensions.size();
  tensor.access         = access | (memory.domain == OCUDU_DAPP_MEM_HOST_V1 ? OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1 : 0);
  tensor.allocation_id  = allocation_id;
  tensor.allocation_generation = generation;
  tensor.native_handle         = reinterpret_cast<uintptr_t>(data);
  tensor.lease_token           = generation;
  tensor.layout_id             = layout_id;
  tensor.layout_version        = 1;

  uint64_t elements = 1;
  unsigned index    = 0;
  for (uint64_t dimension : dimensions) {
    tensor.dimensions[index++] = dimension;
    elements *= dimension;
  }
  uint64_t stride = sizeof(T);
  for (unsigned dimension = tensor.rank; dimension != 0; --dimension) {
    tensor.byte_strides[dimension - 1] = stride;
    stride *= tensor.dimensions[dimension - 1];
  }
  tensor.byte_length = elements * sizeof(T);
  return tensor;
}

uint64_t deadline_from_now(std::chrono::nanoseconds budget) noexcept
{
  const auto now =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (now < 0 || budget.count() < 0) {
    return 0;
  }
  const uint64_t value = static_cast<uint64_t>(now);
  const uint64_t delta = static_cast<uint64_t>(budget.count());
  return delta > std::numeric_limits<uint64_t>::max() - value ? std::numeric_limits<uint64_t>::max() : value + delta;
}

/// A PRACH occasion as the module sees it, and the result fields the host reports for it.
struct prach_occasion {
  ocudu_dapp_prach_detector_metadata_v1 metadata{};
  /// Correlation sampling rate of OCUDU's detectors, in hertz.
  double sampling_rate_hz{};
  /// Largest delay OCUDU's detectors report, in correlation samples.
  unsigned max_delay_samples{};
};

/// Identity of a root set: the rows follow from the sequence length, the first logical root and the row count.
struct root_key {
  unsigned sequence_length;
  unsigned root_sequence_index;
  unsigned nof_roots;

  bool operator==(const root_key& other) const noexcept
  {
    return sequence_length == other.sequence_length && root_sequence_index == other.root_sequence_index &&
           nof_roots == other.nof_roots;
  }
};

/// Configuration fields and PRACH buffer geometry an occasion description depends on.
struct occasion_key {
  prach_format_type        format;
  prach_subcarrier_spacing ra_scs;
  restricted_set_config    restricted_set;
  unsigned                 zero_correlation_zone;
  unsigned                 root_sequence_index;
  unsigned                 start_preamble_index;
  unsigned                 nof_preamble_indices;
  unsigned                 nof_rx_ports;
  unsigned                 max_nof_ports;
  unsigned                 max_nof_symbols;
  unsigned                 sequence_length;
  bool                     has_occasions;

  bool operator==(const occasion_key& other) const noexcept
  {
    return format == other.format && ra_scs == other.ra_scs && restricted_set == other.restricted_set &&
           zero_correlation_zone == other.zero_correlation_zone && root_sequence_index == other.root_sequence_index &&
           start_preamble_index == other.start_preamble_index && nof_preamble_indices == other.nof_preamble_indices &&
           nof_rx_ports == other.nof_rx_ports && max_nof_ports == other.max_nof_ports &&
           max_nof_symbols == other.max_nof_symbols && sequence_length == other.sequence_length &&
           has_occasions == other.has_occasions;
  }
};

occasion_key make_occasion_key(const prach_buffer& input, const prach_detector::configuration& config) noexcept
{
  return {config.format,
          config.ra_scs,
          config.restricted_set,
          config.zero_correlation_zone,
          config.root_sequence_index,
          config.start_preamble_index,
          config.nof_preamble_indices,
          config.nof_rx_ports,
          input.get_max_nof_ports(),
          input.get_max_nof_symbols(),
          input.get_sequence_length(),
          input.get_max_nof_td_occasions() != 0 && input.get_max_nof_fd_occasions() != 0};
}

/// Root sequences of one root set, CF32 [root, subcarrier].
struct root_set {
  std::optional<root_key> key;
  std::vector<cf_t>       sequences;
};

#ifdef ENABLE_CUDA
/// Device tensors and the stream of one lane, plus pinned staging for the host-side transfers.
class device_workspace
{
public:
  /// \brief Allocates the lane's stream, device tensors and staging.
  ///
  /// With \p map_results, and when the device can map host memory, the detections and the per-sequence energy
  /// partials live in mapped pinned host memory (cudaHostAllocMapped): the kernels write them straight to host memory,
  /// so reading the result costs only the stream synchronization, on discrete GPUs (over PCIe) and on integrated or
  /// coherent ones (Jetson Thor, DGX Spark, GH200) alike. Otherwise, or when the mapped allocation fails, they live
  /// in device memory and are copied to pinned host buffers after the module's work.
  explicit device_workspace(bool map_results)
  {
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess || count == 0 || cudaGetDevice(&device) != cudaSuccess) {
      static_cast<void>(cudaGetLastError());
      return;
    }
    const size_t rx_bytes   = sizeof(cf_t) * max_nof_rx * max_nof_symbols * max_length;
    const size_t root_bytes = sizeof(cf_t) * max_nof_roots * max_length;
    if (cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) != cudaSuccess ||
        cudaEventCreateWithFlags(&timed_out_work, cudaEventDisableTiming) != cudaSuccess ||
        cudaMalloc(&rx_symbols, rx_bytes) != cudaSuccess || cudaMalloc(&roots, root_bytes) != cudaSuccess ||
        cudaMallocHost(&host_rx_symbols, rx_bytes) != cudaSuccess ||
        cudaMallocHost(&host_roots, root_bytes) != cudaSuccess) {
      static_cast<void>(cudaGetLastError());
      return;
    }
    int can_map = 0;
    if (map_results && cudaDeviceGetAttribute(&can_map, cudaDevAttrCanMapHostMemory, device) == cudaSuccess &&
        can_map != 0 && allocate_mapped_results()) {
      mapped_results = true;
    } else {
      static_cast<void>(cudaGetLastError());
      release_results(true);
      if (!allocate_device_results()) {
        static_cast<void>(cudaGetLastError());
        return;
      }
    }
    ready = warm_up();
  }

  ~device_workspace()
  {
    if (stream != nullptr) {
      static_cast<void>(cudaStreamSynchronize(stream));
      static_cast<void>(cudaStreamDestroy(stream));
    }
    if (timed_out_work != nullptr) {
      static_cast<void>(cudaEventDestroy(timed_out_work));
    }
    for (void* pointer : {rx_symbols, roots}) {
      static_cast<void>(cudaFree(pointer));
    }
    for (void* pointer : {host_rx_symbols, host_roots}) {
      static_cast<void>(cudaFreeHost(pointer));
    }
    release_results(mapped_results);
  }

  device_workspace(const device_workspace&)            = delete;
  device_workspace& operator=(const device_workspace&) = delete;

  /// \brief Enqueues the copy of the module's detections (and the energy: the gather's partials, or the window energy
  /// of a module that reads the buffer in place) to the host buffers.
  ///
  /// Nothing to enqueue when the results are mapped: the stream synchronization makes them visible to the host. The
  /// partials precede the detections in one allocation, so both take a single copy.
  bool enqueue_result_readback(size_t nof_detection_bytes, bool with_energy) noexcept
  {
    if (mapped_results) {
      return true;
    }
    return with_energy
               ? cudaMemcpyAsync(host_results,
                                 device_results,
                                 partial_bytes + nof_detection_bytes,
                                 cudaMemcpyDeviceToHost,
                                 stream) == cudaSuccess
               : cudaMemcpyAsync(host_detections, detections, nof_detection_bytes, cudaMemcpyDeviceToHost, stream) ==
                     cudaSuccess;
  }

  bool         ready          = false;
  bool         mapped_results = false;
  int          device{};
  cudaStream_t stream{};
  void*        rx_symbols{};
  void*        roots{};
  /// Device-visible detections: the device view of host_detections when mapped, a device buffer otherwise.
  void* detections{};
  /// Device-visible energy of each (rx port, symbol) sequence, written by the gather, or in its first word the window
  /// energy of a module that reads the buffer in place; mapped like the detections.
  void* energy{};
  void* host_rx_symbols{};
  void* host_roots{};
  void* host_detections{};
  void* host_energy{};
  /// Root set held by the device root tensor.
  std::optional<root_key> device_roots;

  /// \brief Takes the lane off the GPU after a wait on its stream timed out.
  ///
  /// The timed-out work stays queued and may still write the lane's tensors, so the lane serves its occasions with the
  /// fallback detector until that work has finished.
  void on_wait_timeout() noexcept
  {
    off_gpu = true;
    if (cudaEventRecord(timed_out_work, stream) != cudaSuccess) {
      // The work is never known to have finished: the lane stays off the GPU.
      static_cast<void>(cudaGetLastError());
      never_drains = true;
    }
  }

  /// Tells, without waiting, whether the lane may use the GPU: no timed-out work of the lane is still queued.
  bool on_gpu() noexcept
  {
    if (!off_gpu) {
      return true;
    }
    if (never_drains) {
      return false;
    }
    const cudaError_t status = cudaEventQuery(timed_out_work);
    if (status == cudaSuccess) {
      off_gpu = false;
      return true;
    }
    if (status != cudaErrorNotReady) {
      // The context has failed: the queued work is never known to have finished.
      static_cast<void>(cudaGetLastError());
      never_drains = true;
    }
    return false;
  }

private:
  /// Runs the gather kernel once on zeroed device memory (the root tensor), so its module is loaded before the slot.
  bool warm_up() noexcept
  {
    dapp::prach_rx_symbol_gather_config gather;
    gather.nof_rx_ports    = 1;
    gather.nof_symbols     = 1;
    gather.sequence_length = max_length;
    const bool ok =
        cudaMemsetAsync(roots, 0, sizeof(cf_t) * max_length, stream) == cudaSuccess &&
        dapp::launch_prach_rx_symbol_gather(roots, rx_symbols, static_cast<float*>(energy), gather, stream) &&
        cudaStreamSynchronize(stream) == cudaSuccess;
    static_cast<void>(cudaGetLastError());
    return ok;
  }

  static constexpr size_t detection_bytes = sizeof(float) * max_nof_rows * nof_fields;
  static constexpr size_t partial_bytes   = sizeof(float) * max_nof_rx * max_nof_symbols;
  static_assert(partial_bytes % 16 == 0, "The detections follow the partials 16-byte aligned");

  /// Recorded on the stream when a wait timed out; completes once the timed-out work has finished.
  cudaEvent_t timed_out_work{};
  bool        off_gpu      = false;
  bool        never_drains = false;

  bool allocate_mapped_results() noexcept
  {
    if (cudaHostAlloc(&host_results, partial_bytes + detection_bytes, cudaHostAllocMapped) != cudaSuccess ||
        cudaHostGetDevicePointer(&device_results, host_results, 0) != cudaSuccess) {
      return false;
    }
    split_results();
    return true;
  }

  bool allocate_device_results() noexcept
  {
    if (cudaMalloc(&device_results, partial_bytes + detection_bytes) != cudaSuccess ||
        cudaMallocHost(&host_results, partial_bytes + detection_bytes) != cudaSuccess) {
      return false;
    }
    split_results();
    return true;
  }

  /// Points the energy partials at the start of the result allocations and the detections after them.
  void split_results() noexcept
  {
    energy          = device_results;
    detections      = static_cast<char*>(device_results) + partial_bytes;
    host_energy     = host_results;
    host_detections = static_cast<char*>(host_results) + partial_bytes;
  }

  /// Frees the result allocations; \p mapped says whether the device allocation is the view of the host one.
  void release_results(bool mapped) noexcept
  {
    if (!mapped) {
      static_cast<void>(cudaFree(device_results));
    }
    static_cast<void>(cudaFreeHost(host_results));
    device_results = host_results = detections = energy = host_detections = host_energy = nullptr;
  }

  /// Energy partials followed by the detections: device-visible, and their host copy (the same memory when mapped).
  void* device_results{};
  void* host_results{};
};
#endif

class prach_detector_decorator final : public prach_detector
{
public:
  prach_detector_decorator(std::unique_ptr<prach_detector>             fallback_,
                           std::shared_ptr<prach_dapp_detector_target> target_,
                           uint32_t                                    lane_,
                           std::unique_ptr<prach_generator>            generator_,
                           const prach_dapp_detector_config&           config_) :
    fallback(std::move(fallback_)),
    target(std::move(target_)),
    lane(lane_),
    generator(std::move(generator_)),
    deadline(config_.deadline),
    completion_deadline(config_.completion_deadline),
    map_results(config_.map_results),
    completion_poll(config_.completion_poll),
    rx_in_place(config_.rx_in_place),
    rx_symbols(static_cast<size_t>(max_nof_rx) * max_nof_symbols * max_length)
  {
    // Root storage of the largest root set, so the host root tensor keeps its address.
    roots.sequences.reserve(static_cast<size_t>(max_nof_roots) * max_length);
    power_scratch.reserve(max_length);
    power_ramp.reserve(max_length);
#ifdef ENABLE_CUDA
    // The lane's CUDA resources and the gather kernel are prepared with the detector, not on the first occasion a
    // CUDA package serves, so no allocation or lazy kernel load reaches the slot. Without a device there is nothing
    // to prepare and a CUDA package falls back with the device reason.
    int count = 0;
    if (cudaGetDeviceCount(&count) == cudaSuccess && count != 0) {
      workspace = std::make_unique<device_workspace>(map_results);
    }
    static_cast<void>(cudaGetLastError());
#endif
  }

  prach_detection_result detect(const prach_buffer& input, const configuration& config) override
  {
    OCUDU_DAPP_PRACH_PROBE_BEGIN();
    if (!target->active()) {
      return fallback->detect(input, config);
    }
    // The description depends on the configuration and the buffer geometry only: it is kept across occasions.
    const occasion_key key = make_occasion_key(input, config);
    if (!described_key || !(*described_key == key)) {
      described_key.reset();
      cached_views.reset();
      if (const auto reason = describe(input, config, described_occasion)) {
        target->report_fallback(lane, *reason);
        return fallback->detect(input, config);
      }
      described_key = key;
    }
    const prach_occasion& occasion = described_occasion;
    OCUDU_DAPP_PRACH_PROBE(described);
    std::optional<prach_detection_result> result;
    try {
      generate_roots(config, occasion.metadata);
      OCUDU_DAPP_PRACH_PROBE(roots_ready);
      const uint32_t backend = target->backend_id();
      if (backend == OCUDU_DAPP_BACKEND_HOST_V1) {
        result = invoke_host(input, config, occasion);
#ifdef ENABLE_CUDA
      } else if (backend == OCUDU_DAPP_BACKEND_CUDA_V1) {
        result = invoke_device(input, config, occasion);
#endif
      } else {
        target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      }
    } catch (...) {
      target->report_fallback(lane, dapp::class_a_fallback_reason::exception);
    }
    OCUDU_DAPP_PRACH_PROBE(result_mapped);
    return result ? *std::move(result) : fallback->detect(input, config);
  }

private:
  /// Builds the module's view of the occasion, or says why the adapter cannot serve it.
  static std::optional<dapp::class_a_fallback_reason>
  describe(const prach_buffer& input, const configuration& config, prach_occasion& occasion)
  {
    if (config.format > prach_format_type::C2 || !is_scs_valid(config.ra_scs) ||
        (is_short_preamble(config.format) && is_long_preamble(config.ra_scs))) {
      return dapp::class_a_fallback_reason::unsupported_allocation;
    }
    // The host generates unrestricted root sequences only.
    if (config.restricted_set != restricted_set_config::UNRESTRICTED) {
      return dapp::class_a_fallback_reason::unsupported_allocation;
    }
    if (config.nof_rx_ports == 0 || config.nof_rx_ports > max_nof_rx ||
        config.nof_rx_ports > input.get_max_nof_ports()) {
      return dapp::class_a_fallback_reason::unsupported_rx_ports;
    }
    const bool     long_preamble = is_long_preamble(config.format);
    const auto     info          = long_preamble ? get_prach_preamble_long_info(config.format)
                                                 : get_prach_preamble_short_info(config.format, config.ra_scs, false);
    const unsigned length =
        long_preamble ? prach_constants::LONG_SEQUENCE_LENGTH : prach_constants::SHORT_SEQUENCE_LENGTH;
    const unsigned n_cs = prach_cyclic_shifts_get(config.ra_scs, config.restricted_set, config.zero_correlation_zone);
    if (n_cs == PRACH_CYCLIC_SHIFTS_RESERVED || config.root_sequence_index >= length - 1 ||
        config.nof_preamble_indices == 0 ||
        config.start_preamble_index + config.nof_preamble_indices > prach_constants::MAX_NUM_PREAMBLES) {
      return dapp::class_a_fallback_reason::unsupported_metadata;
    }
    if (info.nof_symbols == 0 || info.nof_symbols > max_nof_symbols || info.nof_symbols > input.get_max_nof_symbols() ||
        input.get_sequence_length() != length || input.get_max_nof_td_occasions() == 0 ||
        input.get_max_nof_fd_occasions() == 0) {
      return dapp::class_a_fallback_reason::unsupported_allocation;
    }

    // Shifts and roots as OCUDU's generic detector counts them.
    unsigned nof_shifts = 1;
    unsigned nof_roots  = prach_constants::MAX_NUM_PREAMBLES;
    if (n_cs != 0) {
      nof_shifts = std::min(prach_constants::MAX_NUM_PREAMBLES, length / n_cs);
      nof_roots  = divide_ceil(prach_constants::MAX_NUM_PREAMBLES, nof_shifts);
    }
    const double   scs_hz   = ra_scs_to_Hz(info.scs);
    const double   cp_s     = info.cp_length.to_seconds();
    const unsigned cp_prach = static_cast<unsigned>(std::floor(cp_s * length * scs_hz));
    const unsigned dft_size = long_preamble ? long_dft_size : short_dft_size;

    auto& prach                 = occasion.metadata;
    prach.struct_size           = sizeof(prach);
    prach.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    prach.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
    prach.format                = static_cast<uint32_t>(config.format);
    prach.subcarrier_spacing_hz = static_cast<uint32_t>(scs_hz);
    prach.nof_rx_ports          = config.nof_rx_ports;
    prach.nof_symbols           = info.nof_symbols;
    prach.sequence_length       = length;
    prach.root_sequence_index   = config.root_sequence_index;
    prach.zero_correlation_zone = config.zero_correlation_zone;
    prach.cyclic_shift_length   = n_cs;
    prach.restricted_set        = static_cast<uint32_t>(config.restricted_set);
    prach.start_preamble_index  = config.start_preamble_index;
    prach.nof_preamble_indices  = config.nof_preamble_indices;
    prach.nof_shifts_per_root   = nof_shifts;
    prach.nof_roots             = nof_roots;
    // Row q holds the root of preamble q * nof_shifts, logical root root_sequence_index + q.
    for (unsigned root = 0; root != nof_roots; ++root) {
      prach.root_u[root] = prach_get_sequence_number(config.root_sequence_index + root, long_preamble);
    }
    prach.cyclic_prefix_s = cp_s;
    prach.max_time_advance_s =
        static_cast<double>(std::min(n_cs != 0 ? n_cs : length, cp_prach) + 1) / (static_cast<double>(length) * scs_hz);

    occasion.sampling_rate_hz = static_cast<double>(dft_size) * scs_hz;
    occasion.max_delay_samples =
        ((n_cs == 0) ? cp_prach : std::min(std::max(n_cs, 1U) - 1U, cp_prach)) * dft_size / length;
    return std::nullopt;
  }

  /// Root sequences y_{u,0} of every row, unit magnitude (TS 38.211 Section 6.3.3.1), regenerated on a new root set.
  void generate_roots(const configuration& config, const ocudu_dapp_prach_detector_metadata_v1& prach)
  {
    const root_key key{prach.sequence_length, prach.root_sequence_index, prach.nof_roots};
    if (roots.key == key) {
      return;
    }
    roots.key.reset();
    roots.sequences.resize(static_cast<size_t>(prach.nof_roots) * prach.sequence_length);
    for (unsigned root = 0; root != prach.nof_roots; ++root) {
      prach_generator::configuration generator_config;
      generator_config.format                = config.format;
      generator_config.root_sequence_index   = config.root_sequence_index;
      generator_config.preamble_index        = root * prach.nof_shifts_per_root;
      generator_config.restricted_set        = config.restricted_set;
      generator_config.zero_correlation_zone = config.zero_correlation_zone;
      span<const cf_t> sequence              = generator->generate(generator_config);
      // The generator's amplitude is sqrt(L_RA).
      std::transform(sequence.begin(),
                     sequence.begin() + prach.sequence_length,
                     roots.sequences.begin() + static_cast<size_t>(root) * prach.sequence_length,
                     [](cf_t value) { return value / std::abs(value); });
    }
    roots.key = key;
  }

  uint64_t next_generation() noexcept
  {
    uint64_t generation = ++invocation_sequence;
    return generation != 0 ? generation : ++invocation_sequence;
  }

  /// Input and output descriptors of one invocation over the given memory.
  struct invocation_views {
    ocudu_dapp_prach_detector_input_v1  input{};
    ocudu_dapp_prach_detector_output_v1 output{};
  };

  /// \brief Descriptors of the occasion's invocations over the given memory, without the per-invocation fields.
  ///
  /// The tensors' memory, shapes and storage, and the metadata, are fixed for an occasion description and a lane.
  invocation_views make_views(const tensor_memory& memory,
                              void*                rx_data,
                              void*                root_data,
                              void*                detection_data,
                              uint64_t             execution_stream) noexcept
  {
    const auto&    prach           = described_occasion.metadata;
    const uint64_t allocation_base = (static_cast<uint64_t>(target->worker_id(lane)) + 1U) << 8U;

    invocation_views result;
    auto&            input              = result.input;
    input.invocation.struct_size        = sizeof(input.invocation);
    input.invocation.abi_major          = OCUDU_DAPP_ABI_MAJOR_V1;
    input.invocation.abi_minor          = OCUDU_DAPP_ABI_MINOR_V1;
    input.invocation.worker_id          = target->worker_id(lane);
    input.invocation.execution_stream   = execution_stream;
    input.rx_symbols                    = make_tensor(static_cast<cf_t*>(rx_data),
                                   memory,
                                   OCUDU_DAPP_ELEMENT_CF32_V1,
                                   OCUDU_DAPP_ACCESS_READ_V1,
                                   OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                                   allocation_base + 1,
                                   0,
                                                      {prach.nof_rx_ports, prach.nof_symbols, prach.sequence_length});
    input.root_sequences                = make_tensor(static_cast<cf_t*>(root_data),
                                       memory,
                                       OCUDU_DAPP_ELEMENT_CF32_V1,
                                       OCUDU_DAPP_ACCESS_READ_V1,
                                       OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1,
                                       allocation_base + 2,
                                       0,
                                                      {prach.nof_roots, prach.sequence_length});
    input.prach.struct_size             = sizeof(input.prach);
    input.prach.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    input.prach.abi_minor               = OCUDU_DAPP_ABI_MINOR_V1;
    input.prach.metadata_schema_id      = OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1;
    input.prach.metadata_schema_version = 1;
    input.prach.metadata                = {&described_occasion.metadata, sizeof(described_occasion.metadata), 0};

    result.output.detections = make_tensor(static_cast<float*>(detection_data),
                                           memory,
                                           OCUDU_DAPP_ELEMENT_F32_V1,
                                           OCUDU_DAPP_ACCESS_WRITE_V1,
                                           OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1,
                                           allocation_base + 3,
                                           0,
                                           {prach.nof_preamble_indices, nof_fields});
    return result;
  }

  /// \brief Descriptors of the next invocation: the lane's cached ones for \p backend, stamped for this occasion.
  ///
  /// \p make builds the cached descriptors when the occasion description or the backend changed.
  template <typename Maker>
  invocation_views& next_views(const configuration& config, uint32_t backend, Maker&& make) noexcept
  {
    if (!cached_views || cached_views_backend != backend) {
      cached_views         = make();
      cached_views_backend = backend;
    }
    const uint64_t generation = next_generation();
    auto&          invocation = cached_views->input.invocation;
    invocation.invocation_id  = generation;
    invocation.radio_time     = {};
    if (config.slot.valid()) {
      invocation.radio_time.sfn        = config.slot.sfn();
      invocation.radio_time.slot       = config.slot.slot_index();
      invocation.radio_time.numerology = config.slot.numerology();
    }
    invocation.deadline_monotonic_ns = deadline_from_now(deadline);
    invocation.input_generation      = generation;
    invocation.output_generation     = generation;
    for (ocudu_dapp_tensor_view_v1* tensor :
         {&cached_views->input.rx_symbols, &cached_views->input.root_sequences, &cached_views->output.detections}) {
      tensor->allocation_generation = generation;
      tensor->lease_token           = generation;
    }
    return *cached_views;
  }

  /// \brief Invokes the module and checks it kept the host-owned output storage.
  ///
  /// The module receives a copy of the output descriptor, so the cached one is never altered by it.
  bool call(const invocation_views& views) noexcept
  {
    ocudu_dapp_prach_detector_output_v1 output  = views.output;
    const auto                          invoked = target->invoke(lane, views.input, output);
    OCUDU_DAPP_PRACH_PROBE(runtime_returned);
    if (invoked.status != OCUDU_DAPP_OK_V1 || invoked.invoke_fallback) {
      return false;
    }
    if (!dapp::same_tensor_storage(views.output.detections, output.detections) ||
        (views.output.window_energy.struct_size != 0 &&
         !dapp::same_tensor_storage(views.output.window_energy, output.window_energy))) {
      target->report_invalid_output(lane, views.input.invocation);
      return false;
    }
    return true;
  }

  /// Result fields that do not depend on the detections, as OCUDU's generic detector reports them.
  static prach_detection_result make_result(const prach_occasion& occasion, float rssi)
  {
    prach_detection_result result;
    result.rssi_dB         = convert_power_to_dB(rssi);
    result.time_resolution = phy_time_unit::from_seconds(1.0 / occasion.sampling_rate_hz);
    result.time_advance_max =
        phy_time_unit::from_seconds(static_cast<double>(occasion.max_delay_samples) * 0.8 / occasion.sampling_rate_hz);
    result.preambles.clear();
    return result;
  }

  /// Average power of the occasion's PRACH symbols, as OCUDU's generic detector computes it.
  static float host_rssi(const prach_buffer& input, const ocudu_dapp_prach_detector_metadata_v1& prach)
  {
    float rssi = 0.0F;
    for (unsigned port = 0; port != prach.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != prach.nof_symbols; ++symbol) {
        rssi += ocuduvec::average_power(input.get_symbol(port, 0, 0, symbol));
      }
    }
    return rssi / static_cast<float>(prach.nof_rx_ports * prach.nof_symbols);
  }

  /// Whether every PRACH sample of time-domain and frequency-domain occasion 0 is zero, read as raw CBF16 words (an
  /// all-zero window, which most occasions without a transmitting UE are, is recognized without converting it).
  static bool all_zero(const prach_buffer& input, const ocudu_dapp_prach_detector_metadata_v1& prach)
  {
    static_assert(sizeof(cbf16_t) == sizeof(uint32_t), "a CBF16 sample is one 32-bit word");
    for (unsigned port = 0; port != prach.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != prach.nof_symbols; ++symbol) {
        const span<const cbf16_t> samples = input.get_symbol(port, 0, 0, symbol);
        uint32_t                  any     = 0;
        for (const cbf16_t& sample : samples) {
          uint32_t word;
          std::memcpy(&word, &sample, sizeof(word));
          any |= word;
        }
        if (any != 0) {
          return false;
        }
      }
    }
    return true;
  }

  /// Average power per sample of a window of \p energy, the RSSI OCUDU's generic detector reports.
  static float rssi_from_energy(double energy, const ocudu_dapp_prach_detector_metadata_v1& prach)
  {
    return static_cast<float>(energy /
                              static_cast<double>(prach.nof_rx_ports * prach.nof_symbols * prach.sequence_length));
  }

  /// Converts the PRACH symbols of time-domain and frequency-domain occasion 0 to CF32 [rx_port, symbol, subcarrier].
  /// Returns the energy of the converted samples.
  static double convert_symbols(const prach_buffer& input, const ocudu_dapp_prach_detector_metadata_v1& prach, cf_t* rx)
  {
    const unsigned length = prach.sequence_length;
    double         energy = 0.0;
    for (unsigned port = 0; port != prach.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != prach.nof_symbols; ++symbol) {
        span<cf_t> destination(rx + (static_cast<size_t>(port) * prach.nof_symbols + symbol) * length, length);
        ocuduvec::convert(destination, input.get_symbol(port, 0, 0, symbol));
        // The average power of each sequence, as OCUDU's generic detector measures it.
        energy += static_cast<double>(ocuduvec::average_power(destination)) * length;
      }
    }
    return energy;
  }

  /// Host tensors for a host package, converted from the host view of the PRACH buffer (host-L1 gNB).
  std::optional<prach_detection_result>
  invoke_host(const prach_buffer& input, const configuration& config, const prach_occasion& occasion)
  {
    const auto& prach = occasion.metadata;
    // An empty window holds no preamble; OCUDU's detectors skip it too.
    if (all_zero(input, prach)) {
      return make_result(occasion, 0.0F);
    }
    const double energy = convert_symbols(input, prach, rx_symbols.data());
    if (energy == 0.0) {
      return make_result(occasion, 0.0F);
    }
    OCUDU_DAPP_PRACH_PROBE(inputs_staged);
    const auto& invocation = next_views(config, OCUDU_DAPP_BACKEND_HOST_V1, [this]() {
      return make_views(host_memory, rx_symbols.data(), roots.sequences.data(), detections.data(), 0);
    });
    OCUDU_DAPP_PRACH_PROBE(views_ready);
    if (!call(invocation)) {
      return std::nullopt;
    }
    OCUDU_DAPP_PRACH_PROBE(synchronized);
    return to_result(input, occasion, detections.data(), rssi_from_energy(energy, prach), invocation.input.invocation);
  }

#ifdef ENABLE_CUDA
  /// \brief Describes the device layout of the occasion's PRACH symbols by a first offset and two strides.
  ///
  /// Returns false when the buffer's symbol offsets are not of that form.
  static bool strided_layout(const prach_buffer&                          input,
                             const ocudu_dapp_prach_detector_metadata_v1& prach,
                             dapp::prach_rx_symbol_gather_config&         gather)
  {
    gather.nof_rx_ports    = prach.nof_rx_ports;
    gather.nof_symbols     = prach.nof_symbols;
    gather.sequence_length = prach.sequence_length;
    gather.first_offset    = input.get_device_prach_symbol_offset(0, 0, 0, 0);
    gather.symbol_stride =
        prach.nof_symbols > 1 ? input.get_device_prach_symbol_offset(0, 0, 0, 1) - gather.first_offset : 0;
    gather.port_stride =
        prach.nof_rx_ports > 1 ? input.get_device_prach_symbol_offset(1, 0, 0, 0) - gather.first_offset : 0;
    for (unsigned port = 0; port != prach.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != prach.nof_symbols; ++symbol) {
        if (input.get_device_prach_symbol_offset(port, 0, 0, symbol) !=
            gather.first_offset + port * gather.port_stride + symbol * gather.symbol_stride) {
          return false;
        }
      }
    }
    return true;
  }

  /// \brief Enqueues the CF32 PRACH symbols of the occasion into the lane's device rx tensor.
  ///
  /// A CUDA-readable PRACH buffer with a strided layout is gathered and converted on the device, which also accumulates
  /// the received energy; any other buffer is converted on the host and copied. Returns the RSSI when the host computed
  /// it.
  std::optional<float> stage_symbols(device_workspace&                            device,
                                     const prach_buffer&                          input,
                                     const ocudu_dapp_prach_detector_metadata_v1& prach,
                                     bool&                                        staged,
                                     std::optional<ocudu_dapp_tensor_view_v1>&    in_place)
  {
    staged = false;
    in_place.reset();
    if (input.supports_device_prach_buffer_reading() && input.prepare_device_prach_buffer_reading(device.stream)) {
      OCUDU_DAPP_PRACH_PROBE(buffer_prepared);
      dapp::prach_rx_symbol_gather_config gather;
      if (strided_layout(input, prach, gather)) {
        if (rx_in_place && (target->profile_flags() & OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1) != 0) {
          in_place = in_place_rx_tensor(device, input.get_device_prach_buffer_cbf16(), prach, gather);
          staged   = true;
          return std::nullopt;
        }
        staged = dapp::launch_prach_rx_symbol_gather(input.get_device_prach_buffer_cbf16(),
                                                     device.rx_symbols,
                                                     static_cast<float*>(device.energy),
                                                     gather,
                                                     device.stream);
        return std::nullopt;
      }
    }
    const double energy = convert_symbols(input, prach, static_cast<cf_t*>(device.host_rx_symbols));
    const size_t bytes  = sizeof(cf_t) * prach.nof_rx_ports * prach.nof_symbols * prach.sequence_length;
    staged = cudaMemcpyAsync(device.rx_symbols, device.host_rx_symbols, bytes, cudaMemcpyHostToDevice, device.stream) ==
             cudaSuccess;
    return rssi_from_energy(energy, prach);
  }

  /// \brief The CBF16 rx tensor over the PRACH buffer itself, for a module that reads it in place.
  ///
  /// The tensor starts at the occasion's first symbol; a port or symbol dimension of one takes the dense stride, as
  /// tensor strides are never zero.
  ocudu_dapp_tensor_view_v1 in_place_rx_tensor(const device_workspace&                      device,
                                               const void*                                  buffer,
                                               const ocudu_dapp_prach_detector_metadata_v1& prach,
                                               const dapp::prach_rx_symbol_gather_config&   gather) const noexcept
  {
    constexpr uint64_t word = sizeof(uint32_t);
    const uint64_t     symbol_stride =
        gather.symbol_stride != 0 ? gather.symbol_stride * word : prach.sequence_length * word;
    const uint64_t port_stride =
        gather.port_stride != 0 ? gather.port_stride * word : prach.nof_symbols * symbol_stride;
    const tensor_memory memory{
        OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1, OCUDU_DAPP_BACKEND_CUDA_V1, static_cast<uint32_t>(device.device)};
    ocudu_dapp_tensor_view_v1 tensor = make_tensor(static_cast<const uint32_t*>(buffer) + gather.first_offset,
                                                   memory,
                                                   OCUDU_DAPP_ELEMENT_CBF16_V1,
                                                   OCUDU_DAPP_ACCESS_READ_V1,
                                                   OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1,
                                                   (static_cast<uint64_t>(target->worker_id(lane)) + 1U) << 8U | 4U,
                                                   1,
                                                   {prach.nof_rx_ports, prach.nof_symbols, prach.sequence_length});
    tensor.byte_strides[0]           = port_stride;
    tensor.byte_strides[1]           = symbol_stride;
    tensor.byte_length =
        (prach.nof_rx_ports - 1) * port_stride + (prach.nof_symbols - 1) * symbol_stride + prach.sequence_length * word;
    return tensor;
  }

  /// Energy of the gathered window: the sum of the per-sequence partials the gather wrote to the mapped host buffer.
  static double device_energy(const device_workspace& device, const ocudu_dapp_prach_detector_metadata_v1& prach)
  {
    const auto* partials = static_cast<const float*>(device.host_energy);
    double      energy   = 0.0;
    for (unsigned row = 0, rows = prach.nof_rx_ports * prach.nof_symbols; row != rows; ++row) {
      energy += partials[row];
    }
    return energy;
  }

  /// Enqueues the upload of the root sequences unless the device already holds this root set.
  bool stage_roots(device_workspace& device)
  {
    if (device.device_roots == roots.key) {
      return true;
    }
    std::copy(roots.sequences.begin(), roots.sequences.end(), static_cast<cf_t*>(device.host_roots));
    device.device_roots.reset();
    if (cudaMemcpyAsync(device.roots,
                        device.host_roots,
                        sizeof(cf_t) * roots.sequences.size(),
                        cudaMemcpyHostToDevice,
                        device.stream) != cudaSuccess) {
      return false;
    }
    device.device_roots = roots.key;
    return true;
  }

  /// Makes \p ordinal the calling thread's device; a no-op when it already is.
  static bool select_device(int ordinal) noexcept
  {
    int current = -1;
    return (cudaGetDevice(&current) == cudaSuccess && current == ordinal) || cudaSetDevice(ordinal) == cudaSuccess;
  }

  /// \brief Waits for the lane stream's work to complete, for at most the GPU wait timeout.
  ///
  /// The stream is polled continuously until \p poll after \p started, then with the paced, bounded GPU wait. Either
  /// way the completion is the stream's, which orders the module's writes before the host reads them. A wait that times
  /// out takes the lane off the GPU until the timed-out work has finished.
  static bool
  drain(device_workspace& device, std::chrono::steady_clock::time_point started, std::chrono::nanoseconds poll) noexcept
  {
    const auto poll_until = started + poll;
    do {
      const cudaError_t status = cudaStreamQuery(device.stream);
      if (status == cudaSuccess) {
        return true;
      }
      if (status != cudaErrorNotReady) {
        return false;
      }
    } while (std::chrono::steady_clock::now() < poll_until);
    const cudaError_t status = ocudu_cuda_stream_wait_bounded(device.stream);
    if (status == cudaErrorTimeout) {
      device.on_wait_timeout();
    }
    return status == cudaSuccess;
  }

  std::optional<prach_detection_result>
  invoke_device(const prach_buffer& input, const configuration& config, const prach_occasion& occasion)
  {
    if (!workspace) {
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return std::nullopt;
    }
    device_workspace& device = *workspace;
    if (!device.ready || !select_device(device.device) || !device.on_gpu()) {
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return std::nullopt;
    }
    const auto&                              prach  = occasion.metadata;
    bool                                     staged = false;
    std::optional<ocudu_dapp_tensor_view_v1> in_place;
    const auto                               rssi = stage_symbols(device, input, prach, staged, in_place);
    if (!staged || !stage_roots(device)) {
      static_cast<void>(drain(device, std::chrono::steady_clock::now(), std::chrono::nanoseconds(0)));
      static_cast<void>(cudaGetLastError());
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return std::nullopt;
    }
    OCUDU_DAPP_PRACH_PROBE(inputs_staged);

    const auto& invocation = next_views(config, OCUDU_DAPP_BACKEND_CUDA_V1, [this, &device]() {
      const tensor_memory memory{
          OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1, OCUDU_DAPP_BACKEND_CUDA_V1, static_cast<uint32_t>(device.device)};
      return make_views(
          memory, device.rx_symbols, device.roots, device.detections, reinterpret_cast<uintptr_t>(device.stream));
    });
    // The in-place rx tensor follows the occasion's buffer: the invocation takes a copy of the cached views with it,
    // and the window energy output over the first word of the lane's energy buffer.
    std::optional<invocation_views> direct;
    if (in_place) {
      const uint64_t generation = invocation.input.invocation.input_generation;
      direct.emplace(invocation);
      direct->input.rx_symbols                       = *in_place;
      direct->input.rx_symbols.allocation_generation = generation;
      direct->input.rx_symbols.lease_token           = generation;
      const tensor_memory memory{
          OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1, OCUDU_DAPP_BACKEND_CUDA_V1, static_cast<uint32_t>(device.device)};
      direct->output.window_energy = make_tensor(static_cast<float*>(device.energy),
                                                 memory,
                                                 OCUDU_DAPP_ELEMENT_F32_V1,
                                                 OCUDU_DAPP_ACCESS_WRITE_V1,
                                                 OCUDU_DAPP_LAYOUT_PRACH_WINDOW_ENERGY_F32_V1,
                                                 ((static_cast<uint64_t>(target->worker_id(lane)) + 1U) << 8U) | 5U,
                                                 generation,
                                                 {1});
    }
    OCUDU_DAPP_PRACH_PROBE(views_ready);
    const auto started = std::chrono::steady_clock::now();
    const bool invoked = call(direct ? *direct : invocation);
    // The module enqueues on the lane stream; its buffers are reused next occasion, so always drain the stream, which
    // also makes mapped results visible to the host.
    const size_t detection_bytes = sizeof(float) * prach.nof_preamble_indices * nof_fields;
    const bool   copied          = invoked && device.enqueue_result_readback(detection_bytes, !rssi);
    const bool   drained         = drain(device, started, completion_poll);
    OCUDU_DAPP_PRACH_PROBE(synchronized);
    if (!invoked) {
      return std::nullopt;
    }
    // The soft wall covers the module's queued work and the readback; a late result is still used.
    const auto observed =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
    if (drained && observed > completion_deadline.count()) {
      target->report_completion_deadline(lane,
                                         invocation.input.invocation,
                                         static_cast<uint64_t>(observed),
                                         static_cast<uint64_t>(completion_deadline.count()));
    }
    if (!copied || !drained) {
      static_cast<void>(cudaGetLastError());
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return std::nullopt;
    }
    // One bulk read of the host buffer the device wrote; the rows are then parsed from cached memory.
    std::memcpy(detections.data(), device.host_detections, detection_bytes);
    float occasion_rssi = 0.0F;
    if (rssi) {
      occasion_rssi = *rssi;
    } else if (in_place) {
      // The module reports the window energy when it reads the buffer in place.
      const float energy = *static_cast<const float*>(device.host_energy);
      if (!std::isfinite(energy) || energy < 0.0F) {
        target->report_invalid_output(lane, invocation.input.invocation);
        return std::nullopt;
      }
      occasion_rssi = rssi_from_energy(energy, prach);
    } else {
      occasion_rssi = rssi_from_energy(device_energy(device, prach), prach);
    }
    return to_result(input, occasion, detections.data(), occasion_rssi, invocation.input.invocation);
  }
#endif

  /// \brief Received power of a detected preamble, in normalized dB units, as OCUDU's generic detector scales it.
  ///
  /// The correlation of every port and symbol with the preamble's root at its cyclic shift and timing advance,
  /// averaged over the ports and symbols and normalized so that a unit-power preamble reads 0 dB.
  float estimate_power_dB(const prach_buffer&                          input,
                          const ocudu_dapp_prach_detector_metadata_v1& prach,
                          unsigned                                     preamble,
                          double                                       time_advance_s)
  {
    const unsigned length = prach.sequence_length;
    const unsigned root   = preamble / prach.nof_shifts_per_root;
    const unsigned shift  = (preamble % prach.nof_shifts_per_root) * prach.cyclic_shift_length;
    // Phase slope of the preamble's cyclic shift and delay across the subcarriers, in cycles per subcarrier.
    const double           slope = time_advance_s * prach.subcarrier_spacing_hz - static_cast<double>(shift) / length;
    std::vector<cf_t>&     row   = power_scratch;
    const span<const cf_t> x(roots.sequences.data() + static_cast<size_t>(root) * length, length);
    row.resize(length);
    // The phase ramp depends on the subcarrier only, so it is computed once for every port and symbol.
    std::vector<std::complex<double>>& ramp = power_ramp;
    ramp.resize(length);
    for (unsigned k = 0; k != length; ++k) {
      ramp[k] = std::polar(1.0, 2.0 * M_PI * std::fmod(slope * k, 1.0));
    }
    double power = 0.0;
    for (unsigned port = 0; port != prach.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != prach.nof_symbols; ++symbol) {
        ocuduvec::convert(row, input.get_symbol(port, 0, 0, symbol));
        std::complex<double> sum;
        for (unsigned k = 0; k != length; ++k) {
          sum += std::complex<double>(row[k] * std::conj(x[k])) * ramp[k];
        }
        power += std::norm(sum);
      }
    }
    power /= static_cast<double>(prach.nof_rx_ports) * prach.nof_symbols * length * length;
    return convert_power_to_dB(static_cast<float>(power));
  }

  /// \brief Maps the detected rows to the detection result.
  ///
  /// A non-finite or negative metric, a detection flag other than 0 or 1, a detected row below the threshold or with
  /// a timing advance outside [0, max_time_advance_s], or an infinite power is an invalid output.
  std::optional<prach_detection_result> to_result(const prach_buffer&             input,
                                                  const prach_occasion&           occasion,
                                                  const float*                    rows,
                                                  float                           rssi,
                                                  const ocudu_dapp_invocation_v1& invocation)
  {
    const auto& prach = occasion.metadata;
    // The module stores the bound as a float: allow its rounding.
    const double           max_time_advance = prach.max_time_advance_s * (1.0 + 1e-6);
    prach_detection_result result           = make_result(occasion, rssi);
    for (unsigned row = 0; row != prach.nof_preamble_indices; ++row) {
      const float* fields   = rows + static_cast<size_t>(row) * nof_fields;
      const float  detected = fields[OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1];
      const float  metric   = fields[OCUDU_DAPP_PRACH_DETECTION_METRIC_V1];
      const float  ta       = fields[OCUDU_DAPP_PRACH_DETECTION_TIME_ADVANCE_S_V1];
      const float  power    = fields[OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1];
      if ((detected != 0.0F && detected != 1.0F) || !std::isfinite(metric) || metric < 0.0F) {
        target->report_invalid_output(lane, invocation);
        return std::nullopt;
      }
      if (detected == 0.0F) {
        continue;
      }
      if (metric < 1.0F || !std::isfinite(ta) || ta < 0.0F || ta > max_time_advance || std::isinf(power)) {
        target->report_invalid_output(lane, invocation);
        return std::nullopt;
      }
      const unsigned                               preamble = prach.start_preamble_index + row;
      prach_detection_result::preamble_indication& info     = result.preambles.emplace_back();
      info.preamble_index                                   = preamble;
      info.time_advance                                     = phy_time_unit::from_seconds(static_cast<double>(ta));
      info.detection_metric                                 = metric;
      info.preamble_power_dB = std::isnan(power) ? estimate_power_dB(input, prach, preamble, ta) : power;
    }
    return result;
  }

  std::unique_ptr<prach_detector>             fallback;
  std::shared_ptr<prach_dapp_detector_target> target;
  const uint32_t                              lane;
  std::unique_ptr<prach_generator>            generator;
  const std::chrono::nanoseconds              deadline;
  // Read by the CUDA backend only.
  [[maybe_unused]] const std::chrono::nanoseconds completion_deadline;
  [[maybe_unused]] const bool                     map_results;
  [[maybe_unused]] const std::chrono::nanoseconds completion_poll;
  [[maybe_unused]] const bool                     rx_in_place;
  std::vector<cf_t>                               rx_symbols;
  std::array<float, max_nof_rows * nof_fields>    detections{};
  root_set                                        roots;
  std::vector<cf_t>                               power_scratch;
  std::vector<std::complex<double>>               power_ramp;
  uint64_t                                        invocation_sequence{};
  /// Configuration and buffer geometry \c described_occasion describes.
  std::optional<occasion_key> described_key;
  /// Description of the last served occasion.
  prach_occasion described_occasion;
  /// Invocation descriptors of \c described_occasion on this lane, for \c cached_views_backend.
  std::optional<invocation_views> cached_views;
  uint32_t                        cached_views_backend{};
#ifdef ENABLE_CUDA
  std::unique_ptr<device_workspace> workspace;
#endif
};

class prach_detector_factory_decorator final : public prach_detector_factory
{
public:
  prach_detector_factory_decorator(std::shared_ptr<prach_detector_factory>     fallback_,
                                   std::shared_ptr<prach_dapp_detector_target> target_,
                                   std::shared_ptr<prach_generator_factory>    generators_,
                                   prach_dapp_detector_config                  config_) :
    fallback(std::move(fallback_)), target(std::move(target_)), generators(std::move(generators_)), config(config_)
  {
  }

  // The logging create(logger, log_all_opportunities) of the base class wraps the detectors made here.
  using prach_detector_factory::create;
  std::unique_ptr<prach_detector> create() override
  {
    std::unique_ptr<prach_detector> detector = fallback->create();
    if (!detector) {
      return {};
    }
    const uint32_t lane = next_detector.fetch_add(1, std::memory_order_relaxed) % config.nof_lanes;
    if (lane >= target->lane_count()) {
      return detector;
    }
    auto generator = generators->create();
    if (!generator) {
      return {};
    }
    try {
      return std::make_unique<prach_detector_decorator>(
          std::move(detector), target, lane, std::move(generator), config);
    } catch (...) {
      return {};
    }
  }

  std::unique_ptr<prach_detector_validator> create_validator() override { return fallback->create_validator(); }

private:
  std::shared_ptr<prach_detector_factory>     fallback;
  std::shared_ptr<prach_dapp_detector_target> target;
  std::shared_ptr<prach_generator_factory>    generators;
  prach_dapp_detector_config                  config;
  std::atomic<uint32_t>                       next_detector{};
};

class native_prach_detector_target final : public prach_dapp_detector_target
{
public:
  explicit native_prach_detector_target(std::shared_ptr<dapp::native_hook_point> point_) : point(std::move(point_)) {}

  bool     active() const noexcept override { return point->active(); }
  uint32_t lane_count() const noexcept override { return point->lane_count(); }
  uint32_t worker_id(uint32_t lane) const noexcept override { return point->worker_id(lane); }
  uint32_t backend_id() const noexcept override { return point->backend_id(); }
  uint32_t profile_flags() const noexcept override { return point->profile_flags(); }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_prach_detector_input_v1& input,
                                        ocudu_dapp_prach_detector_output_v1&      output) noexcept override
  {
    return point->invoke(lane, input, output);
  }

  void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept override
  {
    point->report_failure(lane, invocation, OCUDU_DAPP_INVALID_OUTPUT_V1);
  }

  void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept override
  {
    point->record_class_a_fallback(lane, reason);
  }

  void report_completion_deadline(uint32_t                        lane,
                                  const ocudu_dapp_invocation_v1& invocation,
                                  uint64_t                        observed_latency_ns,
                                  uint64_t                        deadline_ns) noexcept override
  {
    point->report_completion_deadline(lane, invocation, observed_latency_ns, deadline_ns);
  }

private:
  std::shared_ptr<dapp::native_hook_point> point;
};

} // namespace

std::shared_ptr<prach_detector_factory>
ocudu::create_prach_dapp_detector_factory(std::shared_ptr<prach_detector_factory>     fallback,
                                          std::shared_ptr<prach_dapp_detector_target> target,
                                          std::shared_ptr<prach_generator_factory>    generator_factory,
                                          prach_dapp_detector_config                  config) noexcept
{
  if (!fallback || !target || !generator_factory || config.nof_lanes == 0 || config.deadline.count() <= 0 ||
      config.completion_deadline.count() <= 0) {
    return {};
  }
  try {
    return std::make_shared<prach_detector_factory_decorator>(
        std::move(fallback), std::move(target), std::move(generator_factory), config);
  } catch (...) {
    return {};
  }
}

std::shared_ptr<prach_dapp_detector_target>
ocudu::create_native_prach_dapp_detector_target(std::shared_ptr<dapp::native_hook_point> point) noexcept
{
  if (!point || point->interface_id() != OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1) {
    return {};
  }
  try {
    return std::make_shared<native_prach_detector_target>(std::move(point));
  } catch (...) {
    return {};
  }
}
