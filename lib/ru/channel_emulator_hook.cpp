// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/ru/channel_emulator_hook.h"
#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/phy/support/prach_buffer.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/ran/frame_types.h"
#include "ocudu/ran/prach/prach_preamble_information.h"
#include "ocudu/ran/prach/prach_subcarrier_spacing.h"
#include "ocudu/ran/resource_block.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime_api.h>
#endif

using namespace ocudu;

namespace {

bool env_explicitly_disabled(const char* name)
{
  const char* value = std::getenv(name);
  return value != nullptr &&
         (std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0 || std::strcmp(value, "off") == 0 ||
          std::strcmp(value, "no") == 0 || std::strcmp(value, "disabled") == 0);
}

/// Whether the CUDA lower PHY demodulates the whole uplink slot as one batch before its first notification.
bool whole_slot_cuda_rx_batch_configured()
{
  if (env_explicitly_disabled("OCUDU_LOWPHY_RX_ACCELERATION") ||
      env_explicitly_disabled("OCUDU_LOWPHY_PUXCH_DEMODULATION_ACCELERATION") ||
      env_explicitly_disabled("OCUDU_LOWPHY_RX_SYMBOL_BATCH") ||
      env_explicitly_disabled("OCUDU_LOWPHY_PUXCH_SYMBOL_BATCH")) {
    return false;
  }
  const char* size = std::getenv("OCUDU_LOWPHY_RX_SYMBOL_BATCH_SIZE");
  if (size == nullptr || size[0] == '\0') {
    // CUDA lower-PHY default is OCUDU_LOWPHY_PUXCH_RX_MAX_SYMBOLS (14).
    return true;
  }
  char*               end = nullptr;
  const unsigned long n   = std::strtoul(size, &end, 10);
  return end != size && *end == '\0' && n >= 14;
}

/// Strided CBF16 [port, symbol, subcarrier] tensor over \p data; strides in elements.
ocudu_dapp_tensor_view_v1 make_tensor(const void* data,
                                      bool        device,
                                      uint32_t    layout,
                                      uint32_t    access,
                                      uint64_t    allocation_id,
                                      uint64_t    generation,
                                      unsigned    nof_ports,
                                      unsigned    nof_symbols,
                                      unsigned    nof_subcarriers,
                                      uint64_t    port_stride,
                                      uint64_t    symbol_stride)
{
  constexpr uint64_t        word = sizeof(uint32_t);
  ocudu_dapp_tensor_view_v1 tensor{};
  tensor.struct_size           = sizeof(tensor);
  tensor.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  tensor.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
  tensor.domain                = device ? OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1 : OCUDU_DAPP_MEM_HOST_V1;
  tensor.backend_id            = device ? OCUDU_DAPP_BACKEND_CUDA_V1 : OCUDU_DAPP_BACKEND_HOST_V1;
  tensor.element_type          = OCUDU_DAPP_ELEMENT_CBF16_V1;
  tensor.rank                  = 3;
  tensor.access                = access | (device ? 0 : OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1);
  tensor.allocation_id         = allocation_id;
  tensor.allocation_generation = generation;
  tensor.lease_token           = generation;
  tensor.native_handle         = reinterpret_cast<uintptr_t>(data);
  tensor.layout_id             = layout;
  tensor.layout_version        = 1;
  tensor.dimensions[0]         = nof_ports;
  tensor.dimensions[1]         = nof_symbols;
  tensor.dimensions[2]         = nof_subcarriers;
  // A dimension of one takes the dense stride: tensor strides are never zero.
  tensor.byte_strides[2] = word;
  tensor.byte_strides[1] = nof_symbols > 1 ? symbol_stride * word : nof_subcarriers * word;
  tensor.byte_strides[0] = nof_ports > 1 ? port_stride * word : nof_symbols * tensor.byte_strides[1];
  tensor.byte_length =
      (nof_ports - 1) * tensor.byte_strides[0] + (nof_symbols - 1) * tensor.byte_strides[1] + nof_subcarriers * word;
  return tensor;
}

} // namespace

struct channel_emulator_hook::impl {
  std::shared_ptr<channel_emulator_target> target;
  double                                   carrier_frequency_hz = 0.0;
  /// Hook-owned CUDA stream per lane (CUDA backend).
  std::array<void*, nof_channel_emulator_lanes> streams{};
  std::atomic<uint64_t>                         next_invocation{1};

  bool warned_no_device_grid    = false;
  bool warned_ul_requires_batch = false;
  bool warned_no_prach_device   = false;
  bool warned_host_layout       = false;

  // Per-direction bookkeeping. The split-8 RU drives each direction from one thread; the O-FH RU hands over downlink
  // grids from several worker threads, so the slot unwrapping and the lane's invocation are serialized per direction
  // (one uncontended lock per call): unlocked, two threads around an SFN wrap would put slots one wrap back. The
  // per-slot uplink progress stays single-threaded.
  struct direction_state {
    std::mutex mutex;
    // slot_point wraps every 1024 frames; keep a monotonic count so the module's time base never jumps backwards.
    uint32_t last_raw_count = 0;
    uint64_t wrap_offset    = 0;
    // Uplink: symbols already processed for the in-flight slot (one sector).
    slot_point last_slot;
    unsigned   next_symbol = 0;
#ifdef ENABLE_CUDA
    // Lazy device staging buffer for discrete GPUs whose grids/PRACH buffers are host-pinned rather than managed.
    void*  staging_dev   = nullptr;
    size_t staging_bytes = 0;
#endif

    uint64_t unwrap(slot_point slot)
    {
      const uint32_t raw         = slot.count();
      const uint32_t wrap_period = 1024U * slot.nof_slots_per_frame();
      if (raw + wrap_period / 2 < last_raw_count) {
        // Wrapped (tolerating reordering): the tracker restarts below raw so the branch fires once per epoch.
        wrap_offset += wrap_period;
        last_raw_count = raw;
      } else if (wrap_offset >= wrap_period && last_raw_count + wrap_period / 2 < raw) {
        // A stale pre-wrap slot after the wrap: map it into the previous epoch without moving the tracker.
        return wrap_offset - wrap_period + raw;
      } else {
        last_raw_count = std::max(last_raw_count, raw);
      }
      return wrap_offset + raw;
    }
  };
  std::array<direction_state, nof_channel_emulator_lanes> state{};

  /// Allocation identity of the tensors of a lane (grid, mirror).
  static uint64_t allocation(channel_emulator_lane lane, unsigned which)
  {
    return (uint64_t{0xce} << 32U) | (static_cast<uint64_t>(lane) << 8U) | (which + 1U);
  }

#ifdef ENABLE_CUDA
  bool ensure_staging_locked(direction_state& st, size_t bytes) const
  {
    if (bytes == 0) {
      return false;
    }
    if (st.staging_dev != nullptr && st.staging_bytes >= bytes) {
      return true;
    }
    if (st.staging_dev != nullptr) {
      static_cast<void>(cudaFree(st.staging_dev));
      st.staging_dev   = nullptr;
      st.staging_bytes = 0;
    }
    if (cudaMalloc(&st.staging_dev, bytes) != cudaSuccess) {
      static_cast<void>(cudaGetLastError());
      st.staging_dev   = nullptr;
      st.staging_bytes = 0;
      return false;
    }
    st.staging_bytes = bytes;
    return true;
  }

  /// Stages a host-pinned resource grid onto the GPU, runs the CUDA channel emulator, and copies back.
  bool apply_staged_device_grid(resource_grid_writer& wr,
                                slot_point            slot,
                                unsigned              first_symbol,
                                unsigned              end_symbol,
                                channel_emulator_lane lane,
                                void*                 stream)
  {
    const unsigned nof_ports       = wr.get_nof_ports();
    const unsigned nof_subcarriers = wr.get_nof_subc();
    const unsigned nof_symbols     = wr.get_nof_symbols();
    if (stream == nullptr || nof_ports == 0 || nof_symbols == 0 || nof_subcarriers == 0 || first_symbol >= end_symbol ||
        end_symbol > nof_symbols) {
      return false;
    }
    cbf16_t* const base = wr.get_view(0, 0).data();
    if (base == nullptr) {
      return false;
    }
    const size_t symbol_stride = nof_subcarriers;
    const size_t port_stride   = static_cast<size_t>(nof_symbols) * nof_subcarriers;
    for (unsigned port = 0; port != nof_ports; ++port) {
      for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
        if (wr.get_view(port, symbol).data() != base + port * port_stride + symbol * symbol_stride) {
          return false;
        }
      }
    }
    const size_t                total_bytes = static_cast<size_t>(nof_ports) * port_stride * sizeof(cbf16_t);
    direction_state&            st          = state[static_cast<uint32_t>(lane)];
    std::lock_guard<std::mutex> lane_lock(st.mutex);
    if (!ensure_staging_locked(st, total_bytes)) {
      return false;
    }
    auto* cuda_stream = static_cast<cudaStream_t>(stream);
    if (cudaMemcpyAsync(st.staging_dev, base, total_bytes, cudaMemcpyHostToDevice, cuda_stream) != cudaSuccess) {
      static_cast<void>(cudaGetLastError());
      return false;
    }
    const bool     uplink     = lane == channel_emulator_lane::uplink;
    const uint64_t generation = next_invocation.load(std::memory_order_relaxed);
    const auto     metadata =
        grid_metadata(uplink ? OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1 : OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1,
                      slot,
                      st.unwrap(slot),
                      nof_ports,
                      first_symbol,
                      end_symbol - first_symbol,
                      nof_symbols,
                      nof_subcarriers);
    const auto* data = static_cast<const uint32_t*>(st.staging_dev) + static_cast<size_t>(first_symbol) * symbol_stride;
    const auto  tensor = make_tensor(data,
                                    true,
                                    OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                    OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                    allocation(lane, 0),
                                    generation,
                                    nof_ports,
                                    end_symbol - first_symbol,
                                    nof_subcarriers,
                                    port_stride,
                                    symbol_stride);
    if (!invoke(lane, slot, metadata, tensor, ocudu_dapp_tensor_view_v1{}, stream)) {
      return false;
    }
    if (cudaMemcpyAsync(base, st.staging_dev, total_bytes, cudaMemcpyDeviceToHost, cuda_stream) != cudaSuccess ||
        cudaStreamSynchronize(cuda_stream) != cudaSuccess) {
      static_cast<void>(cudaGetLastError());
      return false;
    }
    return true;
  }
#endif

  /// Invokes the module on \p lane with \p grid (and \p mirror when its struct_size is set).
  bool invoke(channel_emulator_lane                          lane,
              slot_point                                     slot,
              const ocudu_dapp_channel_emulator_metadata_v1& metadata,
              const ocudu_dapp_tensor_view_v1&               grid,
              const ocudu_dapp_tensor_view_v1&               mirror,
              void*                                          stream)
  {
    ocudu_dapp_channel_emulator_input_v1 input{};
    auto&                                invocation = input.invocation;
    invocation.struct_size                          = sizeof(invocation);
    invocation.abi_major                            = OCUDU_DAPP_ABI_MAJOR_V1;
    invocation.abi_minor                            = OCUDU_DAPP_ABI_MINOR_V1;
    invocation.invocation_id                        = next_invocation.fetch_add(1, std::memory_order_relaxed);
    invocation.worker_id                            = target->worker_id(static_cast<uint32_t>(lane));
    invocation.execution_stream                     = reinterpret_cast<uintptr_t>(stream);
    invocation.input_generation = invocation.output_generation = grid.allocation_generation;
    if (slot.valid()) {
      invocation.radio_time.sfn        = slot.sfn();
      invocation.radio_time.slot       = slot.slot_index();
      invocation.radio_time.numerology = slot.numerology();
    }
    input.grid                            = grid;
    input.channel.struct_size             = sizeof(input.channel);
    input.channel.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    input.channel.abi_minor               = OCUDU_DAPP_ABI_MINOR_V1;
    input.channel.metadata_schema_id      = OCUDU_DAPP_METADATA_CHANNEL_EMULATOR_V1;
    input.channel.metadata_schema_version = 1;
    input.channel.metadata                = {&metadata, sizeof(metadata), 0};
    ocudu_dapp_channel_emulator_output_v1 output{};
    output.mirror = mirror;
    return target->invoke(static_cast<uint32_t>(lane), input, output);
  }

  /// Metadata of a resource grid of \p nof_ports ports and \p nof_subcarriers subcarriers.
  ocudu_dapp_channel_emulator_metadata_v1 grid_metadata(uint32_t   direction,
                                                        slot_point slot,
                                                        uint64_t   slot_count,
                                                        unsigned   nof_ports,
                                                        unsigned   first_symbol,
                                                        unsigned   nof_symbols,
                                                        unsigned   nof_symbols_per_slot,
                                                        unsigned   nof_subcarriers) const
  {
    ocudu_dapp_channel_emulator_metadata_v1 metadata{};
    metadata.struct_size           = sizeof(metadata);
    metadata.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
    metadata.direction             = direction;
    metadata.nof_ports             = nof_ports;
    metadata.nof_symbols           = nof_symbols;
    metadata.nof_subcarriers       = nof_subcarriers;
    metadata.first_symbol          = first_symbol;
    metadata.nof_symbols_per_slot  = nof_symbols_per_slot;
    metadata.slot_count            = slot_count;
    metadata.subcarrier_spacing_hz = 15e3 * static_cast<double>(1U << slot.numerology());
    metadata.slot_duration_s       = 1e-3 / static_cast<double>(1U << slot.numerology());
    metadata.carrier_frequency_hz  = carrier_frequency_hz;
    metadata.grid_subcarrier_first = 0.0;
    metadata.grid_subcarrier_step  = 1.0;
    metadata.nof_grid_subcarriers  = nof_subcarriers;
    return metadata;
  }
};

channel_emulator_hook& channel_emulator_hook::get()
{
  static channel_emulator_hook instance;
  return instance;
}

channel_emulator_hook::channel_emulator_hook() : pimpl(std::make_unique<impl>()) {}

// The CUDA streams are left to the process exit: this destructor runs at exit, after which libcudart may already be
// torn down.
channel_emulator_hook::~channel_emulator_hook() = default;

void channel_emulator_hook::attach(std::shared_ptr<channel_emulator_target> target, double carrier_frequency_hz)
{
  if (!target || attached.load(std::memory_order_acquire)) {
    return;
  }
  pimpl->target               = std::move(target);
  pimpl->carrier_frequency_hz = carrier_frequency_hz;
#ifdef ENABLE_CUDA
  int count = 0;
  if (cudaGetDeviceCount(&count) == cudaSuccess && count != 0) {
    for (auto& stream : pimpl->streams) {
      cudaStream_t created = nullptr;
      if (cudaStreamCreateWithFlags(&created, cudaStreamNonBlocking) == cudaSuccess) {
        stream = created;
      }
    }
  }
  static_cast<void>(cudaGetLastError());
#endif
  attached.store(true, std::memory_order_release);
}

bool channel_emulator_hook::is_enabled() const
{
  return attached.load(std::memory_order_acquire) && pimpl->target->active();
}

bool channel_emulator_hook::lower_phy_slot_batched()
{
  static const bool batched = whole_slot_cuda_rx_batch_configured();
  return batched;
}

void channel_emulator_hook::apply_uplink(const shared_resource_grid& grid,
                                         slot_point                  slot,
                                         unsigned                    last_symbol,
                                         bool                        slot_batched)
{
  if (!is_enabled()) {
    return;
  }
  const unsigned         nof_symbols = grid.get().get_reader().get_nof_symbols();
  impl::direction_state& st          = pimpl->state[static_cast<uint32_t>(channel_emulator_lane::uplink)];
  if (slot != st.last_slot) {
    st.last_slot   = slot;
    st.next_symbol = 0;
  }
  if (pimpl->target->backend_id() != OCUDU_DAPP_BACKEND_CUDA_V1) {
    // Host grids: the symbols demodulated since the previous notification.
    const unsigned end = std::min(last_symbol + 1, nof_symbols);
    if (end > st.next_symbol) {
      const unsigned first = st.next_symbol;
      st.next_symbol       = end;
      apply_host(grid, slot, first, end, channel_emulator_lane::uplink);
    }
    return;
  }
  // The device path processes an owned snapshot of the whole slot, which the CUDA lower PHY's whole-slot batch
  // provides: its producer event covers all symbols before the first notification. Per-symbol notification would
  // require replacing an asynchronously consumed snapshot several times per slot; the hook fails open there.
  if (!slot_batched) {
    if (!pimpl->warned_ul_requires_batch) {
      pimpl->warned_ul_requires_batch = true;
      ocudulog::fetch_basic_logger("PHY").warning(
          "Channel emulator: uplink bypassed; the device path requires a whole-slot uplink batch");
    }
    return;
  }
  if (st.next_symbol != 0) {
    return;
  }
  st.next_symbol = nof_symbols;
  apply_device(grid, slot, 0, nof_symbols, channel_emulator_lane::uplink);
}

bool channel_emulator_hook::holds_uplink_slots() const
{
  return is_enabled() && pimpl->target->backend_id() == OCUDU_DAPP_BACKEND_CUDA_V1;
}

void channel_emulator_hook::apply_uplink_slot(const shared_resource_grid& grid, slot_point slot)
{
  if (!is_enabled()) {
    return;
  }
  if (pimpl->target->backend_id() != OCUDU_DAPP_BACKEND_CUDA_V1) {
    const unsigned nof_symbols = grid.get().get_reader().get_nof_symbols();
    apply_host(grid, slot, 0, nof_symbols, channel_emulator_lane::uplink);
    return;
  }
  apply_producer(grid, slot, channel_emulator_lane::uplink);
}

void channel_emulator_hook::apply_downlink_slot(const shared_resource_grid& grid, slot_point slot)
{
  if (!is_enabled()) {
    return;
  }
  if (pimpl->target->backend_id() != OCUDU_DAPP_BACKEND_CUDA_V1) {
    apply_downlink(grid, slot);
    return;
  }
  if (grid.get().get_reader().is_empty()) {
    return;
  }
  apply_producer(grid, slot, channel_emulator_lane::downlink);
}

void channel_emulator_hook::apply_producer(const shared_resource_grid& grid,
                                           slot_point                  slot,
                                           channel_emulator_lane       lane)
{
  // The O-FH RU writes the slot as a device-grid producer (the decompression mapped into the live grid, mirrored to its
  // host copy, completion recorded); the module processes it the same way, as one more producer on the live grid.
  // prepare_device_grid_mapping() orders the lane stream after the earlier producers (and refuses where the residency
  // rules forbid a device access), mirror_device_grid_region() keeps the host copy that the host consumers (PUCCH, the
  // O-FH compression) read current, and on_device_grid_mapping_enqueued() makes the consumers wait for the module.
  resource_grid&              rg              = grid.get();
  resource_grid_writer&       wr              = rg.get_writer();
  const resource_grid_reader& rd              = rg.get_reader();
  const unsigned              nof_ports       = rd.get_nof_ports();
  const unsigned              nof_subcarriers = rd.get_nof_subc();
  const unsigned              nof_symbols     = rd.get_nof_symbols();
  void*                       stream          = pimpl->streams[static_cast<uint32_t>(lane)];
  auto&                       logger          = ocudulog::fetch_basic_logger("PHY");
  if (!wr.supports_device_grid_mapping() || stream == nullptr) {
#ifdef ENABLE_CUDA
    if (stream != nullptr && pimpl->apply_staged_device_grid(wr, slot, 0, nof_symbols, lane, stream)) {
      return;
    }
#endif
    if (!pimpl->warned_no_device_grid) {
      pimpl->warned_no_device_grid = true;
      logger.warning("Channel emulator: the resource grid has no device mapping or no CUDA stream; emulation bypassed");
    }
    return;
  }
  impl::direction_state&      st = pimpl->state[static_cast<uint32_t>(lane)];
  std::lock_guard<std::mutex> lane_lock(st.mutex);
  if (!wr.prepare_device_grid_mapping(stream)) {
    static std::atomic<bool> refused{false};
    if (!refused.exchange(true, std::memory_order_relaxed)) {
      logger.warning("Channel emulator: a resource grid refused the device mapping; that slot is left unprocessed");
    }
    return;
  }
  const void* data = wr.get_device_grid_bf16();
  if (data == nullptr) {
    static_cast<void>(wr.cancel_device_grid_mapping());
    return;
  }
  const bool     uplink      = lane == channel_emulator_lane::uplink;
  const uint64_t port_stride = static_cast<uint64_t>(nof_symbols) * nof_subcarriers;
  const auto     metadata =
      pimpl->grid_metadata(uplink ? OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1 : OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1,
                           slot,
                           st.unwrap(slot),
                           nof_ports,
                           0,
                           nof_symbols,
                           nof_symbols,
                           nof_subcarriers);
  const auto tensor = make_tensor(data,
                                  true,
                                  OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                  OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                  impl::allocation(lane, 0),
                                  pimpl->next_invocation.load(std::memory_order_relaxed),
                                  nof_ports,
                                  nof_symbols,
                                  nof_subcarriers,
                                  port_stride,
                                  nof_subcarriers);
  if (!pimpl->invoke(lane, slot, metadata, tensor, ocudu_dapp_tensor_view_v1{}, stream)) {
    static_cast<void>(wr.cancel_device_grid_mapping());
    return;
  }
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      static_cast<void>(wr.mirror_device_grid_region(stream, port, symbol, 0, nof_subcarriers));
    }
  }
  if (!wr.on_device_grid_mapping_enqueued(stream)) {
    static_cast<void>(wr.cancel_device_grid_mapping());
    logger.error(
        "Channel emulator: could not record the module's work on the grid; the slot's consumers are not fenced");
  }
}

void channel_emulator_hook::apply_downlink(const shared_resource_grid& grid, slot_point slot)
{
  if (!is_enabled()) {
    return;
  }
  const unsigned nof_symbols = grid.get().get_reader().get_nof_symbols();
  if (pimpl->target->backend_id() == OCUDU_DAPP_BACKEND_CUDA_V1) {
    apply_device(grid, slot, 0, nof_symbols, channel_emulator_lane::downlink);
  } else {
    apply_host(grid, slot, 0, nof_symbols, channel_emulator_lane::downlink);
  }
}

void channel_emulator_hook::apply_host(const shared_resource_grid& grid,
                                       slot_point                  slot,
                                       unsigned                    first_symbol,
                                       unsigned                    end_symbol,
                                       channel_emulator_lane       lane)
{
  resource_grid_writer& writer          = grid.get().get_writer();
  const unsigned        nof_ports       = writer.get_nof_ports();
  const unsigned        nof_subcarriers = writer.get_nof_subc();
  const unsigned        nof_symbols     = writer.get_nof_symbols();
  // The host grid is one strided buffer: the views of port 0 and 1 and of symbols 0 and 1 give its strides.
  const cbf16_t* base          = writer.get_view(0, first_symbol).data();
  const uint64_t symbol_stride = nof_symbols > 1 ? writer.get_view(0, 1).data() - writer.get_view(0, 0).data() : 0;
  const uint64_t port_stride   = nof_ports > 1 ? writer.get_view(1, 0).data() - writer.get_view(0, 0).data() : 0;
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned symbol = first_symbol; symbol != end_symbol; ++symbol) {
      if (writer.get_view(port, symbol).data() != base + port * port_stride + (symbol - first_symbol) * symbol_stride) {
        if (!pimpl->warned_host_layout) {
          pimpl->warned_host_layout = true;
          ocudulog::fetch_basic_logger("PHY").warning(
              "Channel emulator: host resource grid is not strided; emulation bypassed");
        }
        return;
      }
    }
  }
  impl::direction_state&      st = pimpl->state[static_cast<uint32_t>(lane)];
  std::lock_guard<std::mutex> lane_lock(st.mutex);
  const uint64_t              generation = pimpl->next_invocation.load(std::memory_order_relaxed);
  const uint32_t              direction  = lane == channel_emulator_lane::uplink ? OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1
                                                                                 : OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1;
  const auto                  metadata   = pimpl->grid_metadata(direction,
                                             slot,
                                             st.unwrap(slot),
                                             nof_ports,
                                             first_symbol,
                                             end_symbol - first_symbol,
                                             nof_symbols,
                                             nof_subcarriers);
  const auto                  tensor     = make_tensor(base,
                                  false,
                                  OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                  OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                  impl::allocation(lane, 0),
                                  generation,
                                  nof_ports,
                                  end_symbol - first_symbol,
                                  nof_subcarriers,
                                  port_stride,
                                  symbol_stride);
  static_cast<void>(pimpl->invoke(lane, slot, metadata, tensor, ocudu_dapp_tensor_view_v1{}, nullptr));
}

void channel_emulator_hook::apply_device(const shared_resource_grid& grid,
                                         slot_point                  slot,
                                         unsigned                    first_symbol,
                                         unsigned                    end_symbol,
                                         channel_emulator_lane       lane)
{
  resource_grid&              rg              = grid.get();
  resource_grid_writer&       wr              = rg.get_writer();
  const resource_grid_reader& rd              = rg.get_reader();
  const unsigned              nof_ports       = rd.get_nof_ports();
  const unsigned              nof_subcarriers = rd.get_nof_subc();
  const unsigned              nof_symbols     = rd.get_nof_symbols();
  void*                       stream          = pimpl->streams[static_cast<uint32_t>(lane)];

  if (!wr.supports_device_grid_mapping() || stream == nullptr) {
#ifdef ENABLE_CUDA
    if (stream != nullptr && pimpl->apply_staged_device_grid(wr, slot, first_symbol, end_symbol, lane, stream)) {
      return;
    }
#endif
    if (!pimpl->warned_no_device_grid) {
      pimpl->warned_no_device_grid = true;
      ocudulog::fetch_basic_logger("PHY").warning(
          "Channel emulator: the resource grid has no device mapping or no CUDA stream; emulation bypassed");
    }
    return;
  }

  impl::direction_state&      st = pimpl->state[static_cast<uint32_t>(lane)];
  std::lock_guard<std::mutex> lane_lock(st.mutex);
  const uint64_t              generation    = pimpl->next_invocation.load(std::memory_order_relaxed);
  const uint64_t              port_stride   = static_cast<uint64_t>(nof_symbols) * nof_subcarriers;
  const uint64_t              symbol_stride = nof_subcarriers;
  const bool                  uplink        = lane == channel_emulator_lane::uplink;
  const auto                  metadata =
      pimpl->grid_metadata(uplink ? OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1 : OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1,
                           slot,
                           st.unwrap(slot),
                           nof_ports,
                           first_symbol,
                           end_symbol - first_symbol,
                           nof_symbols,
                           nof_subcarriers);

  // Uplink: never touch the live managed grid. The whole-slot CUDA OFDM producer normally publishes a safe
  // device-owned snapshot; otherwise the host copy is staged into it. The module processes that snapshot in place and
  // writes the result to the mapped host twin as well (the mirror), which the host-side consumers read.
  if (uplink) {
    if (!rd.owned_device_snapshot_is_pusch_compatible() && !rd.stage_owned_snapshot_from_host()) {
      static std::atomic<bool> logged_ul_stage_skip{false};
      if (!logged_ul_stage_skip.exchange(true, std::memory_order_relaxed)) {
        ocudulog::fetch_basic_logger("PHY").warning(
            "Channel emulator: uplink skipped because the host-to-owned snapshot staging failed");
      }
      return;
    }
    void* owned = const_cast<void*>(rd.get_owned_device_snapshot_cbf16());
    if (owned == nullptr || !rd.prepare_owned_device_snapshot_reading(stream)) {
      return;
    }
    const auto* data   = static_cast<const uint32_t*>(owned) + static_cast<size_t>(first_symbol) * symbol_stride;
    const auto  tensor = make_tensor(data,
                                    true,
                                    OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                    OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                    impl::allocation(lane, 0),
                                    generation,
                                    nof_ports,
                                    end_symbol - first_symbol,
                                    nof_subcarriers,
                                    port_stride,
                                    symbol_stride);
    ocudu_dapp_tensor_view_v1 mirror{};
    if (void* twin = rd.get_owned_host_mapped_device_ptr()) {
      mirror = make_tensor(static_cast<const uint32_t*>(twin) + static_cast<size_t>(first_symbol) * symbol_stride,
                           true,
                           OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_MIRROR_CBF16_V1,
                           OCUDU_DAPP_ACCESS_WRITE_V1,
                           impl::allocation(lane, 1),
                           generation,
                           nof_ports,
                           end_symbol - first_symbol,
                           nof_subcarriers,
                           port_stride,
                           symbol_stride);
    }
    if (!pimpl->invoke(lane, slot, metadata, tensor, mirror, stream) || !rd.complete_owned_device_snapshot(stream)) {
      rd.release_owned_device_snapshot_reading();
      return;
    }
    if (!rd.on_owned_device_snapshot_reading_enqueued(stream)) {
      // Fail closed: the snapshot stays held when its completion fence could not be recorded, as reusing it while the
      // stream may still be active would be unsafe.
      ocudulog::fetch_basic_logger("PHY").error(
          "Channel emulator: failed to fence the uplink snapshot completion; snapshot reuse disabled");
    }
    return;
  }

  // Downlink: the stream waits for every producer of the grid, and the grid's consumers wait for the stream.
  if (!rd.prepare_device_grid_reading(stream)) {
    return;
  }
  const auto* data =
      static_cast<const uint32_t*>(wr.get_device_grid_bf16()) + static_cast<size_t>(first_symbol) * symbol_stride;
  const auto tensor = make_tensor(data,
                                  true,
                                  OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                  OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                  impl::allocation(lane, 0),
                                  generation,
                                  nof_ports,
                                  end_symbol - first_symbol,
                                  nof_subcarriers,
                                  port_stride,
                                  symbol_stride);
  if (!pimpl->invoke(lane, slot, metadata, tensor, ocudu_dapp_tensor_view_v1{}, stream)) {
    rd.release_device_grid_reading();
    return;
  }
  rd.on_device_grid_reading_enqueued(stream);
}

void channel_emulator_hook::apply_prach(prach_buffer& buffer, const prach_buffer_context& context)
{
  if (!is_enabled()) {
    return;
  }
  const bool device              = pimpl->target->backend_id() == OCUDU_DAPP_BACKEND_CUDA_V1;
  void*      stream              = pimpl->streams[static_cast<uint32_t>(channel_emulator_lane::prach)];
  const bool staged_prach_device = device && stream != nullptr && !buffer.supports_device_prach_buffer_mapping();
  if (device && stream == nullptr) {
    if (!pimpl->warned_no_prach_device) {
      pimpl->warned_no_prach_device = true;
      ocudulog::fetch_basic_logger("PHY").warning(
          "Channel emulator: the PRACH buffer has no CUDA stream; PRACH stays unprocessed");
    }
    return;
  }
#ifndef ENABLE_CUDA
  if (staged_prach_device) {
    if (!pimpl->warned_no_prach_device) {
      pimpl->warned_no_prach_device = true;
      ocudulog::fetch_basic_logger("PHY").warning(
          "Channel emulator: the PRACH buffer has no device mapping; PRACH stays unprocessed");
    }
    return;
  }
#endif

  // Position of the occasion's subcarriers on the grid axis the channel is generated on.
  const double grid_scs_hz =
      to_numerology_value(context.pusch_scs) >= 0 ? 15e3 * (1U << to_numerology_value(context.pusch_scs)) : 30e3;
  double         ra_scs_hz = grid_scs_hz;
  const unsigned length    = buffer.get_sequence_length();
  if (is_long_preamble(context.format)) {
    ra_scs_hz = (context.format == prach_format_type::three) ? 5e3 : 1.25e3;
  }
  const double   step        = ra_scs_hz / grid_scs_hz;
  const unsigned nof_symbols = buffer.get_max_nof_symbols();
  const unsigned nof_ports   = std::min<unsigned>(context.ports.empty() ? buffer.get_max_nof_ports()
                                                                      : static_cast<unsigned>(context.ports.size()),
                                                OCUDU_DAPP_CHANNEL_EMULATOR_MAX_PORTS_V1);

  if (staged_prach_device) {
#ifdef ENABLE_CUDA
    impl::direction_state&      st = pimpl->state[static_cast<uint32_t>(channel_emulator_lane::prach)];
    std::lock_guard<std::mutex> lane_lock(st.mutex);
    const uint64_t              slot_count    = st.unwrap(context.slot);
    const uint64_t              generation    = pimpl->next_invocation.load(std::memory_order_relaxed);
    const size_t                symbol_stride = length;
    const size_t                port_stride   = static_cast<size_t>(nof_symbols) * length;
    const size_t                total_elems   = static_cast<size_t>(nof_ports) * port_stride;
    const size_t                total_bytes   = total_elems * sizeof(cbf16_t);
    if (!pimpl->ensure_staging_locked(st, total_bytes)) {
      return;
    }
    auto*                cuda_stream = static_cast<cudaStream_t>(stream);
    std::vector<cbf16_t> host_staging(total_elems);
    for (unsigned td = 0; td != context.nof_td_occasions; ++td) {
      for (unsigned fd = 0; fd != context.nof_fd_occasions; ++fd) {
        const double first = static_cast<double>(context.rb_offset) * NOF_SUBCARRIERS_PER_RB +
                             static_cast<double>(fd) * static_cast<double>(length) * step;
        for (unsigned port = 0; port != nof_ports; ++port) {
          for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
            span<cbf16_t> dst = buffer.get_symbol(port, td, fd, symbol);
            std::copy(dst.begin(), dst.end(), host_staging.begin() + port * port_stride + symbol * symbol_stride);
          }
        }
        if (cudaMemcpyAsync(st.staging_dev, host_staging.data(), total_bytes, cudaMemcpyHostToDevice, cuda_stream) !=
            cudaSuccess) {
          static_cast<void>(cudaGetLastError());
          return;
        }
        auto metadata                  = pimpl->grid_metadata(OCUDU_DAPP_CHANNEL_EMULATOR_PRACH_V1,
                                             context.slot,
                                             slot_count,
                                             nof_ports,
                                             context.start_symbol,
                                             nof_symbols,
                                             NOF_OFDM_SYM_PER_SLOT_NORMAL_CP,
                                             length);
        metadata.subcarrier_spacing_hz = grid_scs_hz;
        metadata.grid_subcarrier_first = first;
        metadata.grid_subcarrier_step  = step;
        metadata.nof_grid_subcarriers  = static_cast<uint32_t>(context.nof_prb_ul_grid) * NOF_SUBCARRIERS_PER_RB;
        const auto tensor              = make_tensor(st.staging_dev,
                                        true,
                                        OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                        OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                        impl::allocation(channel_emulator_lane::prach, 0),
                                        generation,
                                        nof_ports,
                                        nof_symbols,
                                        length,
                                        static_cast<uint64_t>(port_stride),
                                        static_cast<uint64_t>(symbol_stride));
        if (!pimpl->invoke(
                channel_emulator_lane::prach, context.slot, metadata, tensor, ocudu_dapp_tensor_view_v1{}, stream)) {
          return;
        }
        if (cudaMemcpyAsync(host_staging.data(), st.staging_dev, total_bytes, cudaMemcpyDeviceToHost, cuda_stream) !=
                cudaSuccess ||
            cudaStreamSynchronize(cuda_stream) != cudaSuccess) {
          static_cast<void>(cudaGetLastError());
          return;
        }
        for (unsigned port = 0; port != nof_ports; ++port) {
          for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
            span<cbf16_t> dst = buffer.get_symbol(port, td, fd, symbol);
            std::copy_n(host_staging.begin() + port * port_stride + symbol * symbol_stride, dst.size(), dst.begin());
          }
        }
      }
    }
#endif
    return;
  }

  uint32_t* device_base = nullptr;
  if (device) {
    if (!buffer.prepare_device_prach_buffer_mapping(stream)) {
      return;
    }
    device_base = static_cast<uint32_t*>(buffer.get_device_prach_buffer_cbf16());
    if (device_base == nullptr) {
      buffer.cancel_device_prach_buffer_mapping();
      return;
    }
  }
  // Element offset of (port, symbol) of occasion (td, fd), in 32-bit words from the device base or the host symbol
  // of port 0 and symbol 0.
  const auto offset = [&](unsigned port, unsigned td, unsigned fd, unsigned symbol) -> int64_t {
    if (device) {
      return buffer.get_device_prach_symbol_offset(port, td, fd, symbol);
    }
    return reinterpret_cast<const uint32_t*>(buffer.get_symbol(port, td, fd, symbol).data()) -
           reinterpret_cast<const uint32_t*>(buffer.get_symbol(0, td, fd, 0).data());
  };

  impl::direction_state&      st = pimpl->state[static_cast<uint32_t>(channel_emulator_lane::prach)];
  std::lock_guard<std::mutex> lane_lock(st.mutex);
  const uint64_t              slot_count = st.unwrap(context.slot);
  const uint64_t              generation = pimpl->next_invocation.load(std::memory_order_relaxed);
  bool                        ok         = true;
  for (unsigned td = 0; td != context.nof_td_occasions && ok; ++td) {
    for (unsigned fd = 0; fd != context.nof_fd_occasions && ok; ++fd) {
      // Occasion fd starts at the PRACH frequency origin plus one occasion bandwidth per previous occasion.
      const double first = static_cast<double>(context.rb_offset) * NOF_SUBCARRIERS_PER_RB +
                           static_cast<double>(fd) * static_cast<double>(length) * step;
      // Every port at once when the occasion's ports and symbols are strided, otherwise one port per invocation.
      const int64_t origin        = offset(0, td, fd, 0);
      const int64_t symbol_stride = nof_symbols > 1 ? offset(0, td, fd, 1) - origin : length;
      const int64_t port_stride   = nof_ports > 1 ? offset(1, td, fd, 0) - origin : nof_symbols * symbol_stride;
      bool          strided       = symbol_stride > 0 && port_stride > 0;
      for (unsigned port = 0; port != nof_ports && strided; ++port) {
        for (unsigned symbol = 0; symbol != nof_symbols && strided; ++symbol) {
          strided = offset(port, td, fd, symbol) == origin + port * port_stride + symbol * symbol_stride;
        }
      }
      const unsigned batch = strided ? nof_ports : 1;
      for (unsigned port = 0; port < nof_ports && ok; port += batch) {
        const uint32_t* data           = device ? device_base + offset(port, td, fd, 0)
                                                : reinterpret_cast<const uint32_t*>(buffer.get_symbol(port, td, fd, 0).data());
        auto            metadata       = pimpl->grid_metadata(OCUDU_DAPP_CHANNEL_EMULATOR_PRACH_V1,
                                             context.slot,
                                             slot_count,
                                             batch,
                                             context.start_symbol,
                                             nof_symbols,
                                             NOF_OFDM_SYM_PER_SLOT_NORMAL_CP,
                                             length);
        metadata.subcarrier_spacing_hz = grid_scs_hz;
        metadata.grid_subcarrier_first = first;
        metadata.grid_subcarrier_step  = step;
        metadata.nof_grid_subcarriers  = static_cast<uint32_t>(context.nof_prb_ul_grid) * NOF_SUBCARRIERS_PER_RB;
        const auto tensor              = make_tensor(data,
                                        device,
                                        OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                                        OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_WRITE_V1,
                                        impl::allocation(channel_emulator_lane::prach, 0),
                                        generation,
                                        batch,
                                        nof_symbols,
                                        length,
                                        static_cast<uint64_t>(port_stride),
                                        static_cast<uint64_t>(symbol_stride));
        ok                             = pimpl->invoke(
            channel_emulator_lane::prach, context.slot, metadata, tensor, ocudu_dapp_tensor_view_v1{}, stream);
      }
    }
  }
  if (device) {
    if (ok) {
      buffer.on_device_prach_buffer_mapping_enqueued(stream);
    } else {
      buffer.cancel_device_prach_buffer_mapping();
    }
  }
}
