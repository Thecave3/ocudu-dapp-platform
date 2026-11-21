// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "iq_scaling_table.h"
#include "ocudu/adt/static_vector.h"
#include "ocudu/ocudulog/logger.h"
#include "ocudu/ofh/compression/compression_params.h"
#include "ocudu/ofh/compression/iq_compressor.h"
#include "ocudu/ofh/compression/iq_decompressor.h"
#include "ocudu/support/executors/unique_thread.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

struct ocudu_ofh_compression_handle;

namespace ocudu {
namespace ofh {

bool is_iq_compression_cuda_available();

struct iq_compression_cuda_preallocation_config {
  size_t direct_decompression_concurrency = 0;
  size_t host_buffer_compression_capacity = 0;
};

/// Host memory registered for direct payload writes, shared with the objects that keep its blocks registered.
class registered_payload_memory
{
public:
  /// Adds a registered block.
  void add(span<const uint8_t> block);

  /// Removes the registered block that starts at the given address.
  void remove(const uint8_t* block_start);

  /// Returns true if the payload buffer of every region lies within a registered block.
  bool contains(span<const device_grid_compression_region> regions) const;

  /// Returns true if no block is registered.
  bool empty() const;

private:
  mutable std::mutex               mutex;
  std::vector<span<const uint8_t>> blocks;
};

/// \brief CUDA accelerated IQ data compressor and decompressor.
///
/// A failed CUDA handle is quarantined and operations are retried once on a fresh handle when the destination can be
/// safely overwritten. Host-buffer operations use the equivalent CPU implementation only after recovery fails. Direct
/// device-destination operations return a structured terminal error and never enter host IQ decompression. Handles
/// with asynchronous work in flight are not reused, so a delayed device consumer cannot block the fronthaul receiver.
///
/// A failed handle is never destroyed on the calling (real-time) thread: destroying it waits for its stream without a
/// bound and frees device memory, which waits for the whole device. The asynchronous reclaimer destroys it once its
/// stream is idle. If the stream of a failed handle still had work queued (its wait timed out, the GPU is stalled), the
/// compression path is quarantined until that work has finished and the handle is gone: compression then takes the
/// CPU path at once (host IQ) or reports the device-grid request as not done (the caller falls back), instead of
/// waiting for the stalled GPU again on every call.
class iq_compression_cuda : public iq_compressor, public iq_decompressor
{
public:
  explicit iq_compression_cuda(compression_type                         type_,
                               ocudulog::basic_logger&                  logger_,
                               float                                    iq_scaling_   = 1.0F,
                               std::optional<unsigned>                  fs_offset_    = std::nullopt,
                               iq_compression_cuda_preallocation_config preallocation = {});
  ~iq_compression_cuda() override;

  iq_compression_cuda(const iq_compression_cuda&)            = delete;
  iq_compression_cuda& operator=(const iq_compression_cuda&) = delete;

  void compress(span<uint8_t> buffer, span<const cbf16_t> iq_data, const ru_compression_params& params) override;

  bool compress_device_symbol(span<uint8_t>                buffer,
                              const resource_grid_reader&  grid,
                              unsigned                     port,
                              unsigned                     symbol,
                              unsigned                     start_prb,
                              unsigned                     nof_prbs,
                              const ru_compression_params& params) override;

  bool compress_device_symbols(span<uint8_t>                buffer,
                               unsigned                     port_stride_bytes,
                               const resource_grid_reader&  grid,
                               unsigned                     first_port,
                               unsigned                     nof_ports,
                               unsigned                     symbol,
                               unsigned                     start_prb,
                               unsigned                     nof_prbs,
                               const ru_compression_params& params) override;

  bool compress_device_symbols_to_buffers(span<span<uint8_t>>          buffers,
                                          const resource_grid_reader&  grid,
                                          unsigned                     first_port,
                                          unsigned                     nof_ports,
                                          unsigned                     symbol,
                                          unsigned                     start_prb,
                                          unsigned                     nof_prbs,
                                          const ru_compression_params& params) override;

  bool compress_device_symbol_batch(span<uint8_t>                buffer,
                                    unsigned                     symbol_stride_bytes,
                                    unsigned                     port_stride_bytes,
                                    const resource_grid_reader&  grid,
                                    unsigned                     first_port,
                                    unsigned                     nof_ports,
                                    unsigned                     first_symbol,
                                    unsigned                     nof_symbols,
                                    unsigned                     start_prb,
                                    unsigned                     nof_prbs,
                                    const ru_compression_params& params) override;

  bool compress_device_symbol_batch_to_buffers(span<span<uint8_t>>          buffers,
                                               const resource_grid_reader&  grid,
                                               unsigned                     first_port,
                                               unsigned                     nof_ports,
                                               unsigned                     first_symbol,
                                               unsigned                     nof_symbols,
                                               unsigned                     start_prb,
                                               unsigned                     nof_prbs,
                                               const ru_compression_params& params) override;

  // See interface for documentation.
  bool supports_device_grid_regions(const ru_compression_params& params) const override;

  // See interface for documentation.
  bool compress_device_grid_regions(span<const device_grid_compression_region> regions,
                                    const resource_grid_reader&                grid,
                                    const ru_compression_params&               params) override;

  // See interface for documentation.
  std::shared_ptr<void> register_payload_memory(span<uint8_t> memory) override;

  bool
  decompress(span<cbf16_t> iq_data, span<const uint8_t> compressed_data, const ru_compression_params& params) override;

  bool supports_resource_grid_decompression() const override { return true; }

  bool prefers_full_symbol_decompression(const ru_compression_params& params) const override
  {
    return params.type == type;
  }

  bool supports_prach_buffer_decompression() const override { return true; }

  iq_decompression_result decompress_to_resource_grid(resource_grid_writer&        grid,
                                                      unsigned                     port,
                                                      unsigned                     symbol,
                                                      unsigned                     start_prb,
                                                      unsigned                     nof_prbs,
                                                      span<const uint8_t>          compressed_data,
                                                      const ru_compression_params& params) override;

  /// \brief Queues a decompression into a device-visible resource grid.
  ///
  /// Writes into the same grid, symbol and data width are gathered (payloads copied into the batch input of one
  /// handle, which the GPU reads in place) and submitted by \ref flush_resource_grid_decompressions() with one kernel,
  /// one grid mapping and one completion, instead of one of each per message. A write to another grid, symbol or data
  /// width, or one that does not fit, submits the queued ones first. Writes that cannot be batched (host grid, device
  /// without coherent access to mapped host memory such as discrete PCIe GPUs, batching disabled with
  /// OCUDU_OFH_CUDA_GRID_BATCH=0) take the \ref decompress_to_resource_grid() path, after the queued ones.
  iq_decompression_result enqueue_resource_grid_decompression(resource_grid_writer&        grid,
                                                              unsigned                     port,
                                                              unsigned                     symbol,
                                                              unsigned                     start_prb,
                                                              unsigned                     nof_prbs,
                                                              span<const uint8_t>          compressed_data,
                                                              const ru_compression_params& params) override;

  /// \brief Submits the queued decompressions.
  ///
  /// If the batched submission fails, the queued writes are submitted one by one through
  /// \ref decompress_to_resource_grid() before returning, so a backend failure costs no data.
  iq_decompression_result flush_resource_grid_decompressions() override;

  iq_decompression_result decompress_to_prach_buffer(prach_buffer&                buffer,
                                                     unsigned                     port,
                                                     unsigned                     td_occasion,
                                                     unsigned                     fd_occasion,
                                                     unsigned                     symbol,
                                                     unsigned                     start_re,
                                                     unsigned                     input_start_re,
                                                     unsigned                     nof_re,
                                                     unsigned                     nof_prbs,
                                                     span<const uint8_t>          compressed_data,
                                                     const ru_compression_params& params) override;

  /// Returns true if host-resident IQ (compress() / decompress()) is processed on the GPU, false if on the CPU.
  bool processes_host_iq_on_gpu() const { return host_iq_on_gpu; }

  /// Returns the number of times the accelerated path failed and the CPU implementation was used instead.
  uint64_t get_nof_acceleration_failures() const { return nof_acceleration_failures.load(std::memory_order_relaxed); }

  /// Returns the number of fresh-handle GPU retries attempted after an accelerated backend failure.
  uint64_t get_nof_acceleration_retries() const { return nof_acceleration_retries.load(std::memory_order_relaxed); }

  /// Returns the number of batched resource-grid decompression submissions.
  uint64_t get_nof_grid_batches() const { return nof_grid_batches.load(std::memory_order_relaxed); }

  /// \brief Returns false once resource-grid decompressions are submitted one by one.
  ///
  /// Batching needs a device that reads mapped host memory coherently; the first batch that finds otherwise turns it
  /// off.
  bool is_grid_batching_enabled() const { return grid_batching.load(std::memory_order_relaxed); }

  /// \brief Returns true while the compression path is quarantined.
  ///
  /// The path is quarantined while a failed handle whose stream still had work queued when it failed is waiting for
  /// the asynchronous reclaimer.
  bool is_quarantined() const { return nof_stuck_handles.load(std::memory_order_acquire) != 0; }

  /// Returns the number of failed handles that are waiting to be destroyed by the asynchronous reclaimer.
  unsigned get_nof_discarded_handles() const
  {
    std::lock_guard<std::mutex> lock(mutex);
    return discarded_handles.size();
  }

  // See interface for documentation.
  uint64_t get_nof_payload_handovers(const ru_compression_params& params) const override
  {
    (void)params;
    return nof_payload_handovers.load(std::memory_order_acquire);
  }

  // See interface for documentation.
  bool payload_handovers_finished(const ru_compression_params& params, uint64_t count) const override
  {
    (void)params;
    return count < oldest_unfinished_payload_handover.load(std::memory_order_acquire);
  }

  /// Returns the number of compression requests that took the CPU path or were refused because of the quarantine.
  uint64_t get_nof_quarantined_requests() const { return nof_quarantined_requests.load(std::memory_order_relaxed); }

private:
  ocudu_ofh_compression_handle* acquire_handle();
  void                          release_handle(ocudu_ofh_compression_handle* acquired_handle);
  void                          release_async_handle(ocudu_ofh_compression_handle* acquired_handle);
  /// \brief Hands a failed handle to the asynchronous reclaimer, without waiting.
  /// \param[in] stream_busy Whether the stream of the handle still has work queued (see is_stream_busy()); the path is
  ///                        then quarantined until the reclaimer has destroyed the handle.
  /// \param[in] payload_handover Whether the queued work writes payload buffers of the caller (region path): if the
  ///                             stream is busy, the call counts as a payload handover until the stream is idle.
  void discard_handle(ocudu_ofh_compression_handle* failed_handle, bool stream_busy, bool payload_handover = false);
  /// Hands a failed handle to the asynchronous reclaimer, without waiting, after asking its stream whether it is busy.
  void discard_handle(ocudu_ofh_compression_handle* failed_handle);
  /// \brief Hands a failed handle of a device-grid read to the asynchronous reclaimer, without waiting.
  ///
  /// If its stream still has work queued, the grid read of \c grid_read is handed over to that work first (the grid
  /// then orders its later accesses after it) instead of being released under it.
  template <typename Guard>
  void discard_device_grid_handle(ocudu_ofh_compression_handle* failed_handle,
                                  Guard&                        grid_read,
                                  void*                         stream,
                                  bool                          payload_handover = false);
  /// Counts a compression request that the quarantine sends to the CPU path or refuses, and logs it at a bounded rate.
  void                          note_quarantined_request(const char* operation);
  void                          run_async_handle_reclaimer();

  /// Consumes the one-shot failure injection hook used to exercise fresh-handle recovery.
  bool should_inject_gpu_failure();

  /// Counts a fresh-handle retry and logs the failed CUDA operation at a bounded rate.
  void note_acceleration_retry(const char* operation, const ocudu_ofh_compression_handle* failed_handle, bool injected);

  /// Counts a failure of the accelerated path and logs it at a bounded rate.
  void note_acceleration_failure(const char*                         operation,
                                 const ocudu_ofh_compression_handle* failed_handle = nullptr,
                                 bool                                injected      = false,
                                 const char* recovery_action = "using the CPU implementation for this symbol");

  /// Number of failures between two consecutive log entries. Failures happen once per symbol and eAxC in the worst
  /// case, so logging every one of them would flood the log backend.
  static constexpr uint64_t failure_log_period = 1000;
  /// Initial attempt plus one bounded retry on a fresh CUDA handle.
  static constexpr unsigned max_direct_decompression_attempts = 2;
  /// A pool of 64 covers a full 14-symbol receive burst over four ports or several queued slots for a smaller port
  /// count. It is bounded so exhaustion is reported instead of blocking a real-time path.
  static constexpr unsigned max_nof_handles = 64U;
  /// Polling runs outside the realtime receive executor. This period keeps reclamation comfortably inside the pool
  /// headroom while avoiding continuous CUDA completion queries.
  static constexpr std::chrono::microseconds async_handle_poll_period{50};
  /// Poll period of the failed handles only. Their streams are queried at a lower rate: during a GPU stall every query
  /// takes a driver lock that the threads enqueuing GPU work need as well.
  static constexpr std::chrono::microseconds discarded_handle_poll_period{1000};

  /// A failed handle waiting for the asynchronous reclaimer.
  struct discarded_handle {
    ocudu_ofh_compression_handle* handle;
    /// Whether its stream still had work queued when it failed (it then counts in nof_stuck_handles).
    bool stuck;
    /// Sequence number of the payload handover of the queued work, zero if it writes no payload of the caller.
    uint64_t payload_handover;
  };

  /// Maximum number of regions of a batched resource-grid decompression (OCUDU_OFH_MAX_GRID_REGIONS).
  static constexpr unsigned max_grid_batch_regions = 32;
  /// Number of full-bandwidth ports a batched resource-grid decompression input holds.
  static constexpr unsigned grid_batch_input_ports = 4;

  /// Resource-grid decompressions queued for one grid, symbol and data width.
  struct grid_decompression_batch {
    struct region {
      unsigned port;
      unsigned start_prb;
      unsigned nof_prbs;
      unsigned input_offset;
    };
    /// Handle that owns the batch input; null when nothing is queued.
    ocudu_ofh_compression_handle*                 handle     = nullptr;
    uint8_t*                                      input      = nullptr;
    unsigned                                      input_size = 0;
    resource_grid_writer*                         grid       = nullptr;
    unsigned                                      symbol     = 0;
    unsigned                                      data_width = 0;
    static_vector<region, max_grid_batch_regions> regions;
  };

  /// Submits the queued decompressions; \c grid_batch_mutex must be held.
  iq_decompression_result flush_grid_batch_locked();

  /// Submits the regions of the given batch one by one through decompress_to_resource_grid().
  iq_decompression_result resubmit_grid_batch(const grid_decompression_batch& failed_batch);

  compression_type                           type;
  ocudulog::basic_logger&                    logger;
  float                                      iq_scaling;
  /// O-RAN FS_Offset of the IQ full scale; the OCUDU IQ full scale when not set.
  std::optional<unsigned> fs_offset;
  /// Compression and decompression scaling of every IQ bit width.
  iq_scaling_table                           scaling_table;
  bool                                       force_fallback;
  /// Whether host-resident IQ (compress() / decompress()) goes to the GPU (OCUDU_OFH_CUDA_HOST_IQ=1) or the CPU.
  bool                                       host_iq_on_gpu;
  /// Whether the kernels can write host payload buffers directly (pageable memory access), enabling the region path.
  bool                                       direct_payload_writes = false;
  /// Whether registered payload memory is bound to the NUMA nodes with CPUs, out of automatic NUMA balancing.
  bool bind_payload_memory = true;
  /// Whether a failed binding of payload memory has been reported.
  bool payload_bind_failure_reported = false;
  /// Host memory the region path writes payloads into directly.
  std::shared_ptr<registered_payload_memory> payload_memory = std::make_shared<registered_payload_memory>();
  std::atomic<bool>                          inject_next_gpu_failure;
  std::unique_ptr<iq_compressor>             fallback_compressor;
  std::unique_ptr<iq_decompressor>           fallback_decompressor;
  std::atomic<uint64_t>                      nof_acceleration_retries  = {0};
  std::atomic<uint64_t>                      nof_acceleration_failures = {0};
  std::atomic<uint64_t>                      nof_grid_batches          = {0};
  std::atomic<uint64_t>                      nof_quarantined_requests  = {0};
  /// Number of discarded handles whose stream still had work queued when they failed.
  std::atomic<unsigned> nof_stuck_handles = {0};
  /// Number of region requests that handed their payload buffers to work that had not finished (see interface).
  std::atomic<uint64_t> nof_payload_handovers = {0};
  /// Lowest payload handover sequence number whose work may still write; the maximum when none. Written under \c mutex.
  std::atomic<uint64_t> oldest_unfinished_payload_handover = {std::numeric_limits<uint64_t>::max()};
  /// Batch input capacity in bytes (grid_batch_input_ports full-bandwidth ports at the widest data width).
  unsigned grid_batch_input_capacity = 0;
  /// Resource-grid batching is enabled and the device supports it (cleared on the first handle without batch input).
  std::atomic<bool>                          grid_batching = {false};
  std::mutex                                 grid_batch_mutex;
  grid_decompression_batch                   grid_batch;
  std::vector<ocudu_ofh_compression_handle*> all_handles;
  std::vector<ocudu_ofh_compression_handle*> available_handles;
  std::vector<ocudu_ofh_compression_handle*> pending_handles;
  /// Failed handles waiting for the asynchronous reclaimer. They no longer count in \c nof_handles; no handle is
  /// created while \c handle_capacity of them are waiting, which bounds this list to twice the capacity (reserved
  /// up-front).
  std::vector<discarded_handle>              discarded_handles;
  unsigned                                   handle_capacity = max_nof_handles;
  unsigned                                   nof_handles     = 0;
  bool                                       shutting_down   = false;
  mutable std::mutex                         mutex;
  std::condition_variable                    reclaimer_cv;
  unique_thread                              reclaimer_thread;
};

} // namespace ofh
} // namespace ocudu
