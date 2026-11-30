// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Resource grid with CUDA-pinned backing memory for zero-copy GPU DMA.

#pragma once

#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/support_factories.h"
#include <array>
#include <cuda_runtime.h>
#include <memory>
#include <mutex>

namespace ocudu {

/// \brief Resource grid factory that pins the grid's backing memory via cudaHostRegister.
///
/// On GH200 and discrete PCIe GPUs, this allows the GPU to DMA directly from the grid tensor without
/// an intermediate host-side staging copy. The grid is created normally via the base factory, then the
/// backing memory is page-locked for GPU access. Owned device snapshots are allocated lazily on first
/// request so GPU-backed dApps (Spectrum, SRS, SRS ISAC) work automatically on discrete GPUs without
/// requiring managed memory or environment overrides.
class resource_grid_pinned_factory : public resource_grid_factory
{
public:
  std::unique_ptr<resource_grid> create(unsigned nof_ports, unsigned nof_symbols, unsigned nof_subc) override
  {
    // Create a standard resource grid via the base factory.
    auto grid = base_factory_->create(nof_ports, nof_symbols, nof_subc);
    if (!grid) {
      return nullptr;
    }

    // Get a pointer to the start of the contiguous tensor data via the reader interface.
    // Port 0, symbol 0 is the base of the tensor's backing store.
    const auto&         reader      = grid->get_reader();
    span<const cbf16_t> base_view   = reader.get_view(0, 0);
    const void*         base_ptr    = base_view.data();
    size_t              total_bytes = nof_ports * nof_symbols * nof_subc * sizeof(cbf16_t);
    if (base_ptr == nullptr || total_bytes == 0) {
      return grid;
    }

    // The direct-DMA fast path assumes the base factory stores the full grid as
    // port-contiguous [subcarrier, symbol, port] memory. Validate that once at
    // startup before registering the whole backing range.
    for (unsigned port = 0; port != nof_ports; ++port) {
      for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
        span<const cbf16_t> view = reader.get_view(port, symbol);
        if (view.data() !=
            static_cast<const cbf16_t*>(base_ptr) + (static_cast<size_t>(port) * nof_symbols + symbol) * nof_subc) {
          return grid;
        }
      }
    }

    // Pin the memory for GPU DMA access. This page-locks the existing heap allocation
    // so cudaMemcpyAsync can DMA directly from it without internal staging.
    cudaError_t err = cudaHostRegister(const_cast<void*>(base_ptr), total_bytes, cudaHostRegisterDefault);
    if (err != cudaSuccess) {
      // Registration failed (e.g., no CUDA context). Grid still works normally: just won't
      // benefit from direct DMA. This is not fatal.
      static_cast<void>(cudaGetLastError());
      return grid;
    }

    // Wrap the grid to ensure we unregister on destruction and support lazy DMA snapshots.
    return std::make_unique<pinned_resource_grid>(std::move(grid), const_cast<void*>(base_ptr), total_bytes);
  }

private:
  std::shared_ptr<resource_grid_factory> base_factory_ = create_resource_grid_factory();

  /// Reader proxy that delegates host reads to the inner grid while providing lazy H2D owned snapshots.
  class pinned_resource_grid_reader final : public resource_grid_reader
  {
  public:
    pinned_resource_grid_reader(const resource_grid_reader& inner, const void* pinned_ptr, size_t total_bytes) :
      inner_(inner), pinned_ptr_(pinned_ptr), total_bytes_(total_bytes)
    {
    }

    ~pinned_resource_grid_reader() override
    {
      if (stage_stream_ != nullptr) {
        static_cast<void>(cudaStreamSynchronize(stage_stream_));
        static_cast<void>(cudaStreamDestroy(stage_stream_));
        stage_stream_ = nullptr;
      }
      for (unsigned i = 0; i != ring_size; ++i) {
        if (ready_event_[i] != nullptr) {
          static_cast<void>(cudaEventDestroy(ready_event_[i]));
          ready_event_[i] = nullptr;
        }
        if (read_done_event_[i] != nullptr) {
          static_cast<void>(cudaEventDestroy(read_done_event_[i]));
          read_done_event_[i] = nullptr;
        }
        if (owned_snapshot_[i] != nullptr) {
          static_cast<void>(cudaFree(owned_snapshot_[i]));
          owned_snapshot_[i] = nullptr;
        }
      }
      static_cast<void>(cudaGetLastError());
    }

    unsigned     get_nof_ports() const override { return inner_.get_nof_ports(); }
    unsigned     get_nof_subc() const override { return inner_.get_nof_subc(); }
    unsigned     get_nof_symbols() const override { return inner_.get_nof_symbols(); }
    bool         is_empty(unsigned port) const override { return inner_.is_empty(port); }
    bool         is_empty() const override { return inner_.is_empty(); }
    crb_interval get_allocation_range(unsigned port, unsigned symbol) const override
    {
      return inner_.get_allocation_range(port, symbol);
    }
    span<cf_t> get(span<cf_t>                                 symbols,
                   unsigned                                   port,
                   unsigned                                   l,
                   unsigned                                   k_init,
                   const bounded_bitset<MAX_NOF_SUBCARRIERS>& mask) const override
    {
      return inner_.get(symbols, port, l, k_init, mask);
    }
    span<cbf16_t> get(span<cbf16_t>                              symbols,
                      unsigned                                   port,
                      unsigned                                   l,
                      unsigned                                   k_init,
                      const bounded_bitset<MAX_NOF_SUBCARRIERS>& mask) const override
    {
      return inner_.get(symbols, port, l, k_init, mask);
    }
    void get(span<cf_t> symbols, unsigned port, unsigned l, unsigned k_init, unsigned stride = 1) const override
    {
      inner_.get(symbols, port, l, k_init, stride);
    }
    void get(span<cbf16_t> symbols, unsigned port, unsigned l, unsigned k_init) const override
    {
      inner_.get(symbols, port, l, k_init);
    }
    span<const cbf16_t> get_view(unsigned port, unsigned l) const override { return inner_.get_view(port, l); }
    span<const cbf16_t> get_buffer() const override { return inner_.get_buffer(); }
    span<const cbf16_t> get_contiguous_view() const override { return inner_.get_contiguous_view(); }

    bool supports_device_grid_reading() const override { return false; }

    bool on_device_grid_reading_enqueued(void* stream) const override
    {
      return on_owned_device_snapshot_reading_enqueued(stream);
    }

    const void* get_owned_device_snapshot_cbf16() const override
    {
      std::lock_guard<std::mutex> lock(mutex_);
      return snapshot_valid_ ? owned_snapshot_[current_index_] : nullptr;
    }

    void* get_owned_device_snapshot_ready_event() const override
    {
      std::lock_guard<std::mutex> lock(mutex_);
      return snapshot_valid_ ? ready_event_[current_index_] : nullptr;
    }

    bool prepare_owned_device_snapshot_reading(void* stream) const override
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!snapshot_valid_ || stream == nullptr || ready_event_[current_index_] == nullptr) {
        return false;
      }
      if (cudaStreamWaitEvent(static_cast<cudaStream_t>(stream), ready_event_[current_index_], 0) != cudaSuccess) {
        static_cast<void>(cudaGetLastError());
        return false;
      }
      return true;
    }

    bool on_owned_device_snapshot_reading_enqueued(void* stream) const override
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!snapshot_valid_ || stream == nullptr || read_done_event_[current_index_] == nullptr) {
        return true;
      }
      if (cudaEventRecord(read_done_event_[current_index_], static_cast<cudaStream_t>(stream)) != cudaSuccess) {
        static_cast<void>(cudaGetLastError());
        return false;
      }
      read_done_enqueued_[current_index_] = true;
      return true;
    }

    void release_owned_device_snapshot_reading() const override {}

    bool stage_owned_snapshot_from_host() const override
    {
      if (pinned_ptr_ == nullptr || total_bytes_ == 0) {
        return false;
      }
      std::lock_guard<std::mutex> lock(mutex_);
      if (!ensure_snapshot_resources_locked()) {
        return false;
      }
      const unsigned next = snapshot_valid_ ? ((current_index_ + 1U) % ring_size) : 0U;
      if (read_done_enqueued_[next]) {
        if (cudaEventSynchronize(read_done_event_[next]) != cudaSuccess) {
          static_cast<void>(cudaGetLastError());
          return false;
        }
        read_done_enqueued_[next] = false;
      }
      if (cudaMemcpyAsync(owned_snapshot_[next], pinned_ptr_, total_bytes_, cudaMemcpyHostToDevice, stage_stream_) !=
              cudaSuccess ||
          cudaEventRecord(ready_event_[next], stage_stream_) != cudaSuccess) {
        static_cast<void>(cudaGetLastError());
        return false;
      }
      current_index_  = next;
      snapshot_valid_ = true;
      return true;
    }

  private:
    static constexpr unsigned ring_size = 2;

    bool ensure_snapshot_resources_locked() const
    {
      if (resources_ready_) {
        return true;
      }
      if (resources_failed_) {
        return false;
      }
      if (cudaStreamCreateWithFlags(&stage_stream_, cudaStreamNonBlocking) != cudaSuccess) {
        static_cast<void>(cudaGetLastError());
        resources_failed_ = true;
        return false;
      }
      for (unsigned i = 0; i != ring_size; ++i) {
        if (cudaMalloc(&owned_snapshot_[i], total_bytes_) != cudaSuccess ||
            cudaEventCreateWithFlags(&ready_event_[i], cudaEventDisableTiming) != cudaSuccess ||
            cudaEventCreateWithFlags(&read_done_event_[i], cudaEventDisableTiming) != cudaSuccess) {
          static_cast<void>(cudaGetLastError());
          for (unsigned j = 0; j <= i; ++j) {
            if (read_done_event_[j] != nullptr) {
              static_cast<void>(cudaEventDestroy(read_done_event_[j]));
              read_done_event_[j] = nullptr;
            }
            if (ready_event_[j] != nullptr) {
              static_cast<void>(cudaEventDestroy(ready_event_[j]));
              ready_event_[j] = nullptr;
            }
            if (owned_snapshot_[j] != nullptr) {
              static_cast<void>(cudaFree(owned_snapshot_[j]));
              owned_snapshot_[j] = nullptr;
            }
          }
          static_cast<void>(cudaStreamDestroy(stage_stream_));
          stage_stream_     = nullptr;
          resources_failed_ = true;
          return false;
        }
      }
      resources_ready_ = true;
      return true;
    }

    const resource_grid_reader&                inner_;
    const void*                                pinned_ptr_;
    size_t                                     total_bytes_;
    mutable std::mutex                         mutex_;
    mutable bool                               resources_ready_  = false;
    mutable bool                               resources_failed_ = false;
    mutable bool                               snapshot_valid_   = false;
    mutable unsigned                           current_index_    = 0;
    mutable cudaStream_t                       stage_stream_     = nullptr;
    mutable std::array<void*, ring_size>       owned_snapshot_{};
    mutable std::array<cudaEvent_t, ring_size> ready_event_{};
    mutable std::array<cudaEvent_t, ring_size> read_done_event_{};
    mutable std::array<bool, ring_size>        read_done_enqueued_{};
  };

  /// Wrapper that unregisters pinned memory on destruction.
  class pinned_resource_grid : public resource_grid
  {
  public:
    pinned_resource_grid(std::unique_ptr<resource_grid> inner, void* pinned_ptr, size_t total_bytes) :
      inner_(std::move(inner)), pinned_ptr_(pinned_ptr), reader_(inner_->get_reader(), pinned_ptr_, total_bytes)
    {
    }

    ~pinned_resource_grid() override
    {
      if (pinned_ptr_) {
        cudaHostUnregister(pinned_ptr_);
      }
    }

    // Forward all interface methods to the inner grid.
    void                        set_all_zero() override { inner_->set_all_zero(); }
    bool                        is_empty() const override { return inner_->is_empty(); }
    resource_grid_writer&       get_writer() override { return inner_->get_writer(); }
    const resource_grid_reader& get_reader() const override { return reader_; }

  private:
    std::unique_ptr<resource_grid> inner_;
    void*                          pinned_ptr_;
    pinned_resource_grid_reader    reader_;
  };
};

} // namespace ocudu
