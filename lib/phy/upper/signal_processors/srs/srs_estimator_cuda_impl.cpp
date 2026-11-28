// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "srs_estimator_cuda_impl.h"
#include "../../channel_coding/ldpc/cuda/cuda_rt_utils.h"
#include "cuda/pusch_device_grid_reader_cuda.h"
#include "srs_validator_generic_impl.h"
#include "ocudu/adt/expected.h"
#include "ocudu/adt/static_vector.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/time_alignment_estimator/time_alignment_measurement.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_configuration.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_result.h"
#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/phy_time_unit.h"
#include "ocudu/ran/resource_block.h"
#include "ocudu/ran/srs/srs_channel_matrix.h"
#include "ocudu/ran/srs/srs_constants.h"
#include "ocudu/ran/srs/srs_information.h"
#include "ocudu/support/math/math_utils.h"
#include "ocudu/support/ocudu_assert.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cuda_runtime.h>
#include <limits>
#include <string>
#include <utility>

using namespace ocudu;

namespace {

/// \brief Looks at the output of the validator and, if unsuccessful, fills \c msg with the error message.
[[maybe_unused]] bool handle_validation(std::string& msg, const error_type<std::string>& err)
{
  bool is_success = err.has_value();
  if (!is_success) {
    msg = err.error();
  }
  return is_success;
}

bool is_env_enabled(const char* name)
{
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return false;
  }

  return (std::strcmp(value, "1") == 0) || (std::strcmp(value, "true") == 0) || (std::strcmp(value, "TRUE") == 0) ||
         (std::strcmp(value, "on") == 0) || (std::strcmp(value, "ON") == 0);
}

bool use_windowed_correlation()
{
  if (is_env_enabled("OCUDU_SRS_ACCELERATION_FULL_CORRELATION")) {
    return false;
  }

  const char* value = std::getenv("OCUDU_SRS_ACCELERATION_WINDOWED_CORRELATION");
  if (value == nullptr) {
    return true;
  }

  return is_env_enabled("OCUDU_SRS_ACCELERATION_WINDOWED_CORRELATION");
}

bool force_srs_gpu()
{
  return is_env_enabled("OCUDU_SRS_ACCELERATION_FORCE");
}

/// Number of first GPU estimates of each estimator to trace (OCUDU_SRS_ACCELERATION_TRACE); 0 traces none. When it is
/// set, estimates without a delay or a sounding power are traced too.
unsigned get_srs_gpu_trace_count()
{
  const char* value = std::getenv("OCUDU_SRS_ACCELERATION_TRACE");
  if (value == nullptr) {
    return 0;
  }
  char*         end   = nullptr;
  unsigned long count = std::strtoul(value, &end, 10);
  return (end == value) ? 0 : static_cast<unsigned>(std::min(count, 1000000UL));
}

unsigned get_srs_gpu_min_pilot_re()
{
  const char* value = std::getenv("OCUDU_SRS_ACCELERATION_MIN_PILOT_RE");
  if (value == nullptr) {
    return 4096;
  }

  return static_cast<unsigned>(std::strtoul(value, nullptr, 10));
}

bool is_srs_gpu_workload_large_enough(unsigned nof_rx_ports, unsigned nof_symbols, unsigned sequence_length)
{
  if (force_srs_gpu()) {
    return true;
  }

  unsigned min_pilot_re = get_srs_gpu_min_pilot_re();
  if (min_pilot_re == 0) {
    return true;
  }

  size_t nof_observed_pilots =
      static_cast<size_t>(nof_rx_ports) * static_cast<size_t>(nof_symbols) * static_cast<size_t>(sequence_length);
  return nof_observed_pilots >= min_pilot_re;
}

unsigned get_gpu_ta_dft_size(unsigned nof_required_re)
{
  constexpr unsigned max_dft_size = pow2(log2_ceil(static_cast<unsigned>(MAX_NOF_SUBCARRIERS)));
  const unsigned     min_dft_size = pow2(log2_ceil(static_cast<unsigned>(
      1.0F / (15000 * phy_time_unit::from_timing_advance(1, subcarrier_spacing::kHz15).to_seconds()))));

  ocudu_assert(nof_required_re <= MAX_NOF_SUBCARRIERS,
               "The number of required RE (i.e., {}) is larger than the maximum allowed number of RE (i.e., {}).",
               nof_required_re,
               MAX_NOF_SUBCARRIERS);

  // Match the DFT size selection of time_alignment_estimator_dft_impl::get_idft().
  nof_required_re = (nof_required_re * max_dft_size) / MAX_NOF_SUBCARRIERS;
  return std::max(min_dft_size, pow2(log2_ceil(nof_required_re)));
}

unsigned get_ta_max_samples(unsigned correlation_size, unsigned stride, subcarrier_spacing scs, double max_ta)
{
  phy_time_unit half_cyclic_prefix_duration =
      phy_time_unit::from_units_of_kappa(144) / pow2(to_numerology_value(scs) + 1);
  double   sampling_rate_Hz = correlation_size * scs_to_khz(scs) * 1000 * stride;
  unsigned max_ta_samples   = std::floor(half_cyclic_prefix_duration.to_seconds() * sampling_rate_Hz);
  if (std::isnormal(max_ta)) {
    max_ta_samples = std::min(max_ta_samples, static_cast<unsigned>(std::floor(max_ta * sampling_rate_Hz)));
  }

  return max_ta_samples;
}

unsigned
get_ta_correlation_window_size(unsigned correlation_size, unsigned stride, subcarrier_spacing scs, double max_ta)
{
  unsigned max_ta_samples = get_ta_max_samples(correlation_size, stride, scs, max_ta);

  // The TA estimator only searches the early and late windows. Two guard samples preserve fractional peak fitting.
  return std::min(correlation_size / 2, max_ta_samples + 2U);
}

bool is_success(nr_ldpc_status_t status)
{
  return status == NR_LDPC_SUCCESS;
}

/// \brief Live device read of a resource grid, from its acceptance to the end of the estimation.
///
/// On destruction the read is recorded on the stream, so that a later host access or producer of the grid waits for
/// it. If no record can be made, the stream is drained before the hold is released, so that a host access cannot move
/// the pages of the grid while the estimation still reads them.
class live_grid_reading
{
public:
  live_grid_reading()                                    = default;
  live_grid_reading(const live_grid_reading&)            = delete;
  live_grid_reading& operator=(const live_grid_reading&) = delete;
  ~live_grid_reading()
  {
    if (grid == nullptr) {
      return;
    }
    if (!grid->on_device_grid_reading_enqueued(stream)) {
      static_cast<void>(cudaStreamSynchronize(static_cast<cudaStream_t>(stream)));
      static_cast<void>(cudaGetLastError());
    }
  }

  void arm(const resource_grid_reader& grid_, void* stream_)
  {
    grid   = &grid_;
    stream = stream_;
  }

private:
  const resource_grid_reader* grid   = nullptr;
  void*                       stream = nullptr;
};

} // namespace

srs_estimator_cuda_impl::srs_estimator_cuda_impl(std::unique_ptr<low_papr_sequence_generator> sequence_generator_,
                                                 std::unique_ptr<srs_estimator>               fallback_,
                                                 std::unique_ptr<doa_estimator>               direction_estimator_,
                                                 unsigned                                     max_nof_prb_,
                                                 bool                                         force_gpu_path_,
                                                 int                                          cuda_device_id_,
                                                 std::shared_ptr<cuda_gpu_wait_quarantine>    gpu_wait_quarantine_) :
  sequence_generator(std::move(sequence_generator_)),
  fallback(std::move(fallback_)),
  direction_estimator(std::move(direction_estimator_)),
  max_nof_prb(max_nof_prb_),
  force_gpu_path(force_gpu_path_),
  device_id(cuda_device_id_),
  gpu_wait_quarantine(gpu_wait_quarantine_ ? std::move(gpu_wait_quarantine_)
                                           : std::make_shared<cuda_gpu_wait_quarantine>())
{
  static std::atomic<unsigned> nof_estimators{0};
  trace_id             = nof_estimators.fetch_add(1, std::memory_order_relaxed);
  nof_traced_estimates = get_srs_gpu_trace_count();

  ocudu_assert(sequence_generator, "Invalid sequence generator.");
  ocudu_assert(fallback, "Invalid fallback SRS estimator.");
  ocudu_assert(max_nof_prb != 0, "Maximum number of PRB cannot be zero.");

  int device_count = 0;
  if ((cudaGetDeviceCount(&device_count) != cudaSuccess) || (device_count == 0)) {
    cudaGetLastError();
    return;
  }

  if (cudaSetDevice(device_id) != cudaSuccess) {
    return;
  }

  cudaError_t status = cudaSetDeviceFlags(cudaDeviceScheduleYield);
  if (status == cudaErrorSetOnActiveProcess) {
    cudaGetLastError();
  } else if (status != cudaSuccess) {
    return;
  }

  cudaStream_t cuda_stream = nullptr;
  status                   = ocudu::cudaStreamCreateUpperPhy(&cuda_stream);
  if (status != cudaSuccess) {
    return;
  }
  stream = static_cast<void*>(cuda_stream);

  if (!is_success(srs_estimator_create(&handle))) {
    cudaStreamDestroy(cuda_stream);
    stream = nullptr;
    handle = nullptr;
    return;
  }

  gpu_available = true;
}

srs_estimator_cuda_impl::~srs_estimator_cuda_impl()
{
  std::lock_guard<std::mutex> lock(estimator_mutex);
  if (gpu_available) {
    (void)cudaSetDevice(device_id);
  }
  if (handle != nullptr) {
    srs_estimator_destroy(handle);
    handle = nullptr;
  }
  if (stream != nullptr) {
    cudaStreamDestroy(static_cast<cudaStream_t>(stream));
    stream = nullptr;
  }
}

bool ocudu::is_srs_estimator_cuda_available()
{
  int device_count = 0;
  if ((cudaGetDeviceCount(&device_count) != cudaSuccess) || (device_count == 0)) {
    cudaGetLastError();
    return false;
  }
  return true;
}

srs_estimator_result srs_estimator_cuda_impl::estimate(const resource_grid_reader&        grid,
                                                       const srs_estimator_configuration& config)
{
  std::lock_guard<std::mutex> lock(estimator_mutex);

  // Makes sure the PDU is valid, matching the software estimator contract.
  [[maybe_unused]] std::string msg;
  ocudu_assert(handle_validation(msg, srs_validator_generic_impl(max_nof_prb).is_valid(config)), "{}", msg);

  if (!gpu_available || (handle == nullptr) || (stream == nullptr)) {
    return estimate_without_gpu(grid, config, "the CUDA SRS estimator is not available");
  }
  if (cudaSetDevice(device_id) != cudaSuccess) {
    static_cast<void>(cudaGetLastError());
    return estimate_without_gpu(grid, config, "the CUDA device could not be selected");
  }
  // While the work of a timed-out GPU wait is pending, the GPU stays unused.
  if (!is_gpu_usable()) {
    return estimate_without_gpu(grid, config, "the GPU is out of use after a GPU wait timed out");
  }

  unsigned nof_rx_ports         = config.ports.size();
  auto     nof_antenna_ports    = static_cast<unsigned>(config.resource.nof_antenna_ports);
  auto     nof_symbols          = static_cast<unsigned>(config.resource.nof_symbols);
  unsigned nof_symbols_per_slot = get_nsymb_per_slot(cyclic_prefix::NORMAL);
  ocudu_assert(config.resource.start_symbol.value() + nof_symbols <= nof_symbols_per_slot,
               "The start symbol index (i.e., {}) plus the number of symbols (i.e., {}) exceeds the number of symbols "
               "per slot (i.e., {})",
               config.resource.start_symbol.value(),
               nof_symbols,
               nof_symbols_per_slot);

  subcarrier_spacing scs             = to_subcarrier_spacing(config.slot.numerology());
  auto               comb_size       = static_cast<unsigned>(config.resource.comb_size);
  srs_information    common_info     = get_srs_information(config.resource, 0);
  unsigned           sequence_length = common_info.sequence_length;
  double             max_ta = 1.0 / static_cast<double>(common_info.n_cs_max * scs_to_khz(scs) * 1000 * comb_size);

  if ((sequence_length == 0) || (sequence_length > SRS_ESTIMATOR_MAX_SEQUENCE_LENGTH) ||
      (nof_rx_ports > SRS_ESTIMATOR_MAX_RX_PORTS) || (nof_antenna_ports > SRS_ESTIMATOR_MAX_TX_PORTS)) {
    return estimate_without_gpu(grid, config, "the configuration exceeds the CUDA SRS estimator limits");
  }

  unsigned dft_size = get_gpu_ta_dft_size(sequence_length);
  if (dft_size > SRS_ESTIMATOR_MAX_DFT_SIZE) {
    return estimate_without_gpu(grid, config, "the time alignment DFT exceeds the CUDA SRS estimator limits");
  }

  // Small workloads are faster on the host, but only when the grid lives in host memory. A CUDA-visible grid is
  // already on the device, and reading it on the host costs a snapshot copy, so it stays on the GPU.
  if (!force_gpu_path && !grid.supports_device_grid_reading() &&
      !is_srs_gpu_workload_large_enough(nof_rx_ports, nof_symbols, sequence_length)) {
    return estimate_without_gpu(grid, config, nullptr);
  }

  srs_information info_port0         = get_srs_information(config.resource, /*i_antenna_port=*/0);
  bool            interleaved_pilots = (nof_antenna_ports == 4) && (info_port0.n_cs >= info_port0.n_cs_max / 2);

  srs_estimator_config_t gpu_cfg = {};
  gpu_cfg.nof_rx_ports           = static_cast<int>(nof_rx_ports);
  gpu_cfg.nof_tx_ports           = static_cast<int>(nof_antenna_ports);
  gpu_cfg.nof_symbols            = static_cast<int>(nof_symbols);
  gpu_cfg.start_symbol           = static_cast<int>(config.resource.start_symbol.value());
  gpu_cfg.sequence_length        = static_cast<int>(sequence_length);
  gpu_cfg.comb_size              = static_cast<int>(comb_size);
  gpu_cfg.grid_nof_ports         = static_cast<int>(grid.get_nof_ports());
  gpu_cfg.grid_nof_symbols       = static_cast<int>(grid.get_nof_symbols());
  gpu_cfg.grid_nof_subcarriers   = static_cast<int>(grid.get_nof_subc());
  gpu_cfg.scs_khz                = static_cast<int>(scs_to_khz(scs));
  gpu_cfg.dft_size               = static_cast<int>(dft_size);
  gpu_cfg.correlation_window_size =
      use_windowed_correlation() ? static_cast<int>(get_ta_correlation_window_size(dft_size, comb_size, scs, max_ta))
                                 : 0;
  gpu_cfg.ta_max_samples     = static_cast<int>(get_ta_max_samples(dft_size, comb_size, scs, max_ta));
  gpu_cfg.interleaved_pilots = interleaved_pilots ? 1 : 0;

  for (unsigned i_rx_port_index = 0; i_rx_port_index != nof_rx_ports; ++i_rx_port_index) {
    gpu_cfg.rx_ports[i_rx_port_index] = config.ports[i_rx_port_index];
  }

  std::array<srs_information, SRS_ESTIMATOR_MAX_TX_PORTS> info_per_tx;
  std::vector<int>                                        config_signature;
  config_signature.reserve(32);
  config_signature.insert(config_signature.end(),
                          {gpu_cfg.nof_rx_ports,
                           gpu_cfg.nof_tx_ports,
                           gpu_cfg.nof_symbols,
                           gpu_cfg.start_symbol,
                           gpu_cfg.sequence_length,
                           gpu_cfg.comb_size,
                           gpu_cfg.grid_nof_ports,
                           gpu_cfg.grid_nof_symbols,
                           gpu_cfg.grid_nof_subcarriers,
                           gpu_cfg.scs_khz,
                           gpu_cfg.dft_size,
                           gpu_cfg.correlation_window_size,
                           gpu_cfg.ta_max_samples,
                           gpu_cfg.interleaved_pilots});
  for (unsigned i_rx_port_index = 0; i_rx_port_index != nof_rx_ports; ++i_rx_port_index) {
    config_signature.push_back(gpu_cfg.rx_ports[i_rx_port_index]);
  }

  for (unsigned i_antenna_port = 0; i_antenna_port != nof_antenna_ports; ++i_antenna_port) {
    srs_information info        = get_srs_information(config.resource, i_antenna_port);
    info_per_tx[i_antenna_port] = info;

    gpu_cfg.mapping_initial_subcarrier[i_antenna_port] = static_cast<int>(info.mapping_initial_subcarrier);
    config_signature.insert(config_signature.end(),
                            {static_cast<int>(info.sequence_length),
                             static_cast<int>(info.sequence_group),
                             static_cast<int>(info.sequence_number),
                             static_cast<int>(info.n_cs),
                             static_cast<int>(info.n_cs_max),
                             static_cast<int>(info.mapping_initial_subcarrier),
                             static_cast<int>(info.comb_size)});
  }

  bool needs_configure = !gpu_configured || (config_signature != last_config_signature);
  if (needs_configure) {
    sequences.resize(nof_antenna_ports * sequence_length);
    for (unsigned i_antenna_port = 0; i_antenna_port != nof_antenna_ports; ++i_antenna_port) {
      srs_information info = info_per_tx[i_antenna_port];

      static_vector<cf_t, SRS_ESTIMATOR_MAX_SEQUENCE_LENGTH> sequence(sequence_length);
      sequence_generator->generate(sequence, info.sequence_group, info.sequence_number, info.n_cs, info.n_cs_max);
      for (unsigned i_re = 0; i_re != sequence_length; ++i_re) {
        srs_estimator_cf_t& dst = sequences[i_antenna_port * sequence_length + i_re];
        dst.real                = sequence[i_re].real();
        dst.imag                = sequence[i_re].imag();
      }
    }

    if (!is_success(srs_estimator_configure(handle, &gpu_cfg, sequences.data(), stream))) {
      gpu_configured = false;
      return estimate_without_gpu(grid, config, "the CUDA SRS estimator could not be configured");
    }
    last_config_signature = std::move(config_signature);
    gpu_configured        = true;
  }

  const void*       d_grid_cbf16 = nullptr;
  live_grid_reading live_reading;
  if (grid.supports_device_grid_reading()) {
    // Read the live grid when the grid allows it: its stream waits for the grid producers (the fronthaul
    // decompression), so the read sees every symbol written so far, with no copy. The grid refuses a live read when a
    // host access moved its pages to the host since its last GPU producer (a GPU load of the live managed grid then
    // faults on GB10, Xid 31); the estimator reads a device snapshot of the grid then.
    if (grid.prepare_device_grid_reading(stream)) {
      live_reading.arm(grid, stream);
      d_grid_cbf16 = grid.get_device_grid_cbf16();
    } else {
      // Staging reuses the current snapshot when nothing was written to the grid after it, and copies the grid
      // otherwise. A snapshot that exists is not enough, as it may hold an earlier symbol range or a previous slot of a
      // pooled grid.
      const void* owned       = nullptr;
      void*       owned_ready = nullptr;
      if (grid.stage_owned_snapshot_from_host()) {
        owned       = grid.get_owned_device_snapshot_cbf16();
        owned_ready = grid.get_owned_device_snapshot_ready_event();
      }
      if (owned != nullptr && owned_ready != nullptr &&
          cudaStreamWaitEvent(static_cast<cudaStream_t>(stream), static_cast<cudaEvent_t>(owned_ready), 0) ==
              cudaSuccess) {
        d_grid_cbf16 = owned;
        ++nof_snapshot_reads;
      } else {
        static_cast<void>(cudaGetLastError());
        return estimate_without_gpu(grid, config, "no device snapshot of the CUDA-visible grid is available");
      }
    }
  } else {
    // Host and pinned grids implement no snapshot API, so there is no live managed allocation to
    // protect and nothing to wait on. On a discrete device the uplink grid is pinned, which makes
    // this the ordinary production path there rather than a fallback. Stage the grid into the
    // estimator's own device buffer. Pooled estimators serve every uplink processor, so consecutive calls usually
    // arrive with different grids: rebind the reader rather than rebuild it, since a rebuild costs a cudaMalloc and
    // a device-synchronizing cudaFree per SRS. The staging copy and the estimation kernels share this estimator's
    // stream, so the copy cannot overwrite the buffer while the previous estimation still reads it.
    if (!staged_grid_reader) {
      staged_grid_reader = std::make_unique<pusch_device_grid_reader_cuda>(grid);
    } else if (staged_grid_source != &grid) {
      staged_grid_reader->rebind(grid);
    }
    staged_grid_source = &grid;
    // Stage only the active SRS symbol range and receive ports rather than the full 14-symbol slot grid.
    if (!staged_grid_reader->stage_host_grid_symbols_async(
            stream, config.resource.start_symbol.value(), nof_symbols, config.ports)) {
      // The reader is kept: destroying it would free its device grid, which synchronizes the device on the real-time
      // thread. The next call rebinds it and retries.
      staged_grid_source = nullptr;
      static_cast<void>(cudaGetLastError());
      return estimate_without_gpu(grid, config, "the host grid could not be staged to the device");
    }
    d_grid_cbf16 = staged_grid_reader->get_device_grid_cbf16();
  }

  srs_estimator_metrics_t        metrics            = {};
  srs_estimator_time_alignment_t gpu_time_alignment = {};
  nr_ldpc_status_t               estimate_status    = NR_LDPC_ERROR_INVALID_CONFIG;
  if (d_grid_cbf16 != nullptr) {
    if (direction_estimator) {
      received_port0.resize(nof_rx_ports * nof_symbols * sequence_length);
      estimate_status = srs_estimator_estimate_auto_ta_with_received_port0(handle,
                                                                           d_grid_cbf16,
                                                                           static_cast<float>(max_ta),
                                                                           &gpu_time_alignment,
                                                                           &metrics,
                                                                           received_port0.data(),
                                                                           stream);
    } else {
      estimate_status = srs_estimator_estimate_auto_ta(
          handle, d_grid_cbf16, static_cast<float>(max_ta), &gpu_time_alignment, &metrics, stream);
    }
  }
  if (estimate_status == NR_LDPC_ERROR_TIMEOUT) {
    // The estimation stays queued and may still write the result buffers: the GPU stays unused until it finishes.
    unsigned count = gpu_wait_quarantine->on_wait_timeout(static_cast<cudaStream_t>(stream));
    if (is_gpu_failure_count_logged(count)) {
      ocudulog::fetch_basic_logger("PHY").error("Accelerated SRS estimation: GPU wait timed out; the GPU stays unused "
                                                "until the GPU work finishes ({} timeouts so far)",
                                                count);
    }
    return estimate_without_gpu(grid, config, "the GPU wait timed out");
  }
  if (!is_success(estimate_status)) {
    static_cast<void>(cudaGetLastError());
    return estimate_without_gpu(grid, config, "the CUDA SRS estimation failed");
  }

  srs_estimator_result result;
  result.time_alignment = time_alignment_measurement{.time_alignment = gpu_time_alignment.time_alignment_s,
                                                     .resolution     = gpu_time_alignment.resolution_s,
                                                     .min            = gpu_time_alignment.min_s,
                                                     .max            = gpu_time_alignment.max_s};
  result.channel_matrix = srs_channel_matrix(nof_rx_ports, nof_antenna_ports);
  result.noise_variance = metrics.noise_variance;
  result.epre_dB        = metrics.epre_dB;
  result.rsrp_dB        = metrics.rsrp_dB;

  for (unsigned i_rx_port = 0; i_rx_port != nof_rx_ports; ++i_rx_port) {
    for (unsigned i_antenna_port = 0; i_antenna_port != nof_antenna_ports; ++i_antenna_port) {
      const srs_estimator_cf_t& coefficient = metrics.coeff[i_rx_port * nof_antenna_ports + i_antenna_port];
      result.channel_matrix.set_coefficient({coefficient.real, coefficient.imag}, i_rx_port, i_antenna_port);
    }
  }

  ++nof_gpu_estimates;
  if (nof_traced_estimates != 0) {
    trace_gpu_estimate(d_grid_cbf16, result);
  }

  if (direction_estimator) {
    // The GPU layout, by receive port and then by sample, is the one of the estimator input.
    doa_data.resize({sequence_length * nof_symbols, nof_rx_ports});
    std::transform(received_port0.begin(),
                   received_port0.end(),
                   doa_data.get_data().begin(),
                   [](const srs_estimator_cf_t& sample) { return cf_t(sample.real, sample.imag); });
    result.doa_result = direction_estimator->estimate(doa_data);
  }

  return result;
}

bool srs_estimator_cuda_impl::is_gpu_usable()
{
  cuda_gpu_wait_quarantine::state state = gpu_wait_quarantine->poll();
  if (state == cuda_gpu_wait_quarantine::state::back_on_gpu) {
    ocudulog::fetch_basic_logger("PHY").warning(
        "Accelerated SRS estimation: the GPU work of the timed-out waits has finished; using the GPU again");
  }
  return state != cuda_gpu_wait_quarantine::state::off_gpu;
}

void srs_estimator_cuda_impl::trace_gpu_estimate(const void* d_grid_cbf16, const srs_estimator_result& result)
{
  const float rsrp       = result.rsrp_dB.value_or(std::numeric_limits<float>::quiet_NaN());
  const bool  suspicious = !std::isfinite(rsrp) || std::abs(result.time_alignment.time_alignment) < 1.0e-9;
  if (nof_gpu_estimates > nof_traced_estimates && !suspicious) {
    return;
  }
  srs_estimator_trace_t trace;
  if (!is_success(srs_estimator_read_trace(handle, d_grid_cbf16, &trace, stream))) {
    static_cast<void>(cudaGetLastError());
    ocudulog::fetch_basic_logger("PHY").warning(
        "SRS GPU trace: estimator {} estimate {}: the trace could not be read", trace_id, nof_gpu_estimates);
    return;
  }
  const auto cf = [](const srs_estimator_cf_t* values) {
    return fmt::format("({:+.3e},{:+.3e}) ({:+.3e},{:+.3e}) ({:+.3e},{:+.3e}) ({:+.3e},{:+.3e})",
                       values[0].real,
                       values[0].imag,
                       values[1].real,
                       values[1].imag,
                       values[2].real,
                       values[2].imag,
                       values[3].real,
                       values[3].imag);
  };
  const srs_estimator_config_t& cfg = trace.config;
  ocudulog::fetch_basic_logger("PHY").warning(
      "SRS GPU trace: estimator {} estimate {}{}: ta={:.1f}ns rsrp={:.4f}dB noise={:.4e} | ta_tx0={:.1f}ns | "
      "cfg rx={} tx={} sym={}@{} len={} comb={} k0={} grid={}x{}x{} dft={} win={} ta_max={} | twiddles_valid={} "
      "graph_grid={} grid_ptr={} | corr sum={:.4e} delay_max={:.4e}@{} advance_max={:.4e}@{} | grid {} | lse {} | "
      "twiddles {}",
      trace_id,
      nof_gpu_estimates,
      suspicious ? " SUSPICIOUS" : "",
      result.time_alignment.time_alignment * 1e9,
      rsrp,
      result.noise_variance.value_or(std::numeric_limits<float>::quiet_NaN()),
      trace.time_alignment_tx0.time_alignment_s * 1e9,
      cfg.nof_rx_ports,
      cfg.nof_tx_ports,
      cfg.nof_symbols,
      cfg.start_symbol,
      cfg.sequence_length,
      cfg.comb_size,
      cfg.mapping_initial_subcarrier[0],
      cfg.grid_nof_ports,
      cfg.grid_nof_symbols,
      cfg.grid_nof_subcarriers,
      cfg.dft_size,
      cfg.correlation_window_size,
      cfg.ta_max_samples,
      trace.twiddles_valid,
      trace.graph_grid_cbf16,
      d_grid_cbf16,
      trace.correlation_sum,
      trace.delay_max,
      trace.delay_argmax,
      trace.advance_max,
      trace.advance_argmax,
      cf(trace.grid),
      cf(trace.lse),
      cf(trace.twiddles));
}

srs_estimator_result srs_estimator_cuda_impl::estimate_without_gpu(const resource_grid_reader&        grid,
                                                                   const srs_estimator_configuration& config,
                                                                   const char*                        reason)
{
  if (!force_gpu_path) {
    // Host reads of a CUDA-visible uplink grid are served from its owned snapshot, never from the live managed
    // memory, so the software estimator is safe on every grid type.
    ++nof_host_fallbacks;
    return fallback->estimate(grid, config);
  }

  // The forced GPU path drops the estimate instead of aborting or estimating on the host. The failure is logged on
  // the first occurrence and whenever the count doubles.
  const unsigned count = ++nof_dropped_estimates;
  if ((count & (count - 1)) == 0) {
    ocudulog::fetch_basic_logger("PHY").error(
        "Accelerated SRS estimation failed on the forced GPU path ({}); the estimate was dropped ({} drops so far).",
        (reason != nullptr) ? reason : "unknown reason",
        count);
  }
  return {};
}
