// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/phy/upper/dapp/pucch_dapp_detector.h"
#include "ocudu/dapp/runtime/abi_validation.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/upper/channel_processors/pucch/factories.h"
#include "ocudu/phy/upper/channel_processors/pucch/pucch_uci_decoding.h"
#include "ocudu/phy/upper/channel_processors/uci/factories.h"
#include "ocudu/phy/upper/log_likelihood_ratio.h"
#include "ocudu/phy/upper/pucch_formats3_4_helpers.h"
#include "ocudu/phy/upper/pucch_helper.h"
#include "ocudu/phy/upper/sequence_generators/sequence_generator_factories.h"
#include "ocudu/ran/pucch/pucch_constants.h"
#include "ocudu/support/math/math_utils.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime.h>
#endif

using namespace ocudu;

namespace {

static_assert(sizeof(cf_t) == 2 * sizeof(float), "CF32 dApp tensors require two adjacent floats");

constexpr unsigned max_nof_rx        = OCUDU_DAPP_PUCCH_MAX_RX_PORTS_V1;
constexpr unsigned max_nof_symbols   = OCUDU_DAPP_PUCCH_MAX_SYMBOLS_V1;
constexpr unsigned max_subcarriers   = OCUDU_DAPP_PUCCH_MAX_PRBS_V1 * NOF_SUBCARRIERS_PER_RB;
constexpr unsigned max_nof_entries   = OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1;
constexpr unsigned nof_fields        = OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1;
constexpr unsigned max_nof_bits      = OCUDU_DAPP_PUCCH_MAX_CODEWORD_BITS_V1;
constexpr size_t   rx_capacity       = static_cast<size_t>(max_nof_rx) * max_nof_symbols * max_subcarriers;
constexpr size_t   ref_capacity      = static_cast<size_t>(max_nof_symbols) * max_subcarriers;
constexpr size_t   decision_capacity = static_cast<size_t>(max_nof_entries) * nof_fields;

/// LLR magnitude mapped to the largest quantized LLR, as in OCUDU's QPSK and pi/2-BPSK soft demappers.
constexpr float llr_range_limit = 24.0F;

static_assert(OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1 == NOF_SUBCARRIERS_PER_RB);
static_assert(max_nof_bits <= pucch_constants::MAX_NOF_LLR, "The longest codeword fits OCUDU's LLR storage");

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
  tensor.native_handle  = reinterpret_cast<uintptr_t>(data);
  tensor.layout_id      = layout_id;
  tensor.layout_version = 1;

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

/// A PUCCH reception as the module sees it, and what the host needs to extract it and build its references.
struct pucch_reception {
  ocudu_dapp_pucch_detector_metadata_v1 metadata{};
  /// Slot of the UE's transmission (the processing slot minus the slot offset).
  slot_point    slot;
  cyclic_prefix cp;
  /// Grid ports read for each rx port of the tensor.
  std::array<uint8_t, max_nof_rx> grid_ports{};
  /// Lowest PRB of each symbol, in the grid.
  std::array<unsigned, max_nof_symbols> first_prb{};
  /// Formats 0 and 1: n_ID of the sequence and cyclic shift hopping. Format 2: n_ID^0 of the DM-RS. Formats 3 and 4:
  /// the hopping identifier.
  unsigned n_id{};
  /// Formats 2, 3 and 4: c_init of the scrambling sequence, as per TS 38.211 Sections 6.3.2.5.1 and 6.3.2.6.1.
  unsigned scrambling_c_init{};
  /// Formats 3 and 4: m_0 of the DM-RS cyclic shift, as per TS 38.211 Table 6.4.1.3.3.1-1.
  unsigned          dmrs_m0{};
  modulation_scheme modulation{modulation_scheme::QPSK};
};

/// Format 4 DM-RS cyclic shift m_0 of each OCC index, as per TS 38.211 Table 6.4.1.3.3.1-1.
constexpr std::array<unsigned, 4> format4_dmrs_m0 = {0, 6, 3, 9};

/// Fills the common metadata fields of a reception.
void describe_common(pucch_reception&        reception,
                     uint32_t                format,
                     slot_point              slot,
                     unsigned                slot_offset,
                     cyclic_prefix           cp,
                     unsigned                nof_rx_ports,
                     unsigned                start_symbol_index,
                     unsigned                nof_symbols,
                     unsigned                nof_prb,
                     unsigned                bwp_start_rb,
                     unsigned                starting_prb,
                     std::optional<unsigned> second_hop_prb,
                     unsigned                hop_symbol)
{
  auto& pucch                 = reception.metadata;
  pucch                       = {};
  pucch.struct_size           = sizeof(pucch);
  pucch.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
  pucch.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
  pucch.format                = format;
  pucch.subcarrier_spacing_hz = 15000U << slot.numerology();
  pucch.nof_rx_ports          = nof_rx_ports;
  pucch.start_symbol_index    = start_symbol_index;
  pucch.nof_symbols           = nof_symbols;
  pucch.nof_prb               = nof_prb;
  pucch.starting_prb          = starting_prb;
  pucch.second_hop_prb        = second_hop_prb.value_or(std::numeric_limits<uint32_t>::max());
  pucch.flags                 = (second_hop_prb ? OCUDU_DAPP_PUCCH_FLAG_INTRA_SLOT_HOPPING_V1 : 0U) |
                (cp == cyclic_prefix::EXTENDED ? OCUDU_DAPP_PUCCH_FLAG_EXTENDED_CP_V1 : 0U);
  reception.slot   = slot - slot_offset;
  reception.cp     = cp;
  pucch.slot_index = reception.slot.slot_index();
  pucch.sfn        = reception.slot.sfn();
  for (unsigned symbol = 0; symbol != std::min(nof_symbols, max_nof_symbols); ++symbol) {
    const bool second_hop       = second_hop_prb.has_value() && symbol >= hop_symbol;
    reception.first_prb[symbol] = bwp_start_rb + (second_hop ? *second_hop_prb : starting_prb);
    pucch.symbol_flags[symbol]  = second_hop ? OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1 : 0U;
  }
}

/// Checks the allocation shared by every format against the interface limits and the grid.
std::optional<dapp::class_a_fallback_reason> check_allocation(const pucch_reception&      reception,
                                                              const resource_grid_reader& grid)
{
  const auto& pucch = reception.metadata;
  if (pucch.nof_rx_ports == 0 || pucch.nof_rx_ports > max_nof_rx) {
    return dapp::class_a_fallback_reason::unsupported_rx_ports;
  }
  if (!reception.slot.valid() || reception.slot.numerology() > 3 || pucch.nof_symbols == 0 ||
      pucch.start_symbol_index + pucch.nof_symbols > get_nsymb_per_slot(reception.cp) || pucch.nof_prb == 0 ||
      pucch.nof_prb > OCUDU_DAPP_PUCCH_MAX_PRBS_V1) {
    return dapp::class_a_fallback_reason::unsupported_metadata;
  }
  for (unsigned port = 0; port != pucch.nof_rx_ports; ++port) {
    if (reception.grid_ports[port] >= grid.get_nof_ports()) {
      return dapp::class_a_fallback_reason::unsupported_rx_ports;
    }
  }
  for (unsigned symbol = 0; symbol != pucch.nof_symbols; ++symbol) {
    if ((reception.first_prb[symbol] + pucch.nof_prb) * NOF_SUBCARRIERS_PER_RB > grid.get_nof_subc()) {
      return dapp::class_a_fallback_reason::unsupported_allocation;
    }
  }
  return std::nullopt;
}

/// Channel-state columns of a decision row, NaN when not provided.
void fill_csi(channel_state_information& csi, const float* fields, channel_state_information::sinr_type sinr_type)
{
  const float sinr = fields[OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1];
  const float epre = fields[OCUDU_DAPP_PUCCH_DECISION_EPRE_DB_V1];
  const float rsrp = fields[OCUDU_DAPP_PUCCH_DECISION_RSRP_DB_V1];
  const float ta   = fields[OCUDU_DAPP_PUCCH_DECISION_TIME_ALIGNMENT_S_V1];
  if (!std::isnan(sinr)) {
    csi.set_sinr_dB(sinr_type, sinr);
  }
  if (!std::isnan(epre)) {
    csi.set_epre(epre);
  }
  if (!std::isnan(rsrp)) {
    csi.set_rsrp_dB(rsrp);
  }
  if (!std::isnan(ta)) {
    csi.set_time_alignment(phy_time_unit::from_seconds(static_cast<double>(ta)));
  } else {
    csi.reset_time_alignment();
  }
}

bool bit_value(float value)
{
  return value >= 0.5F;
}

#ifdef ENABLE_CUDA
/// \brief Tensors and the stream of one lane for a CUDA package.
///
/// With \p map_results, and when the device can map host memory, every tensor lives in mapped pinned host memory
/// (cudaHostAllocMapped): the host extracts the inputs and reads the results in place, so the exchange costs only the
/// stream synchronization. Otherwise the tensors live in device memory and are staged through pinned host buffers.
class device_workspace
{
public:
  explicit device_workspace(bool map_results)
  {
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess || count == 0 || cudaGetDevice(&device) != cudaSuccess ||
        cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking) != cudaSuccess) {
      static_cast<void>(cudaGetLastError());
      return;
    }
    int can_map = 0;
    if (map_results && cudaDeviceGetAttribute(&can_map, cudaDevAttrCanMapHostMemory, device) == cudaSuccess &&
        can_map != 0 && cudaHostAlloc(&host_base, total_bytes, cudaHostAllocMapped) == cudaSuccess &&
        cudaHostGetDevicePointer(&device_base, host_base, 0) == cudaSuccess) {
      mapped = true;
    } else {
      static_cast<void>(cudaGetLastError());
      if (host_base != nullptr) {
        static_cast<void>(cudaFreeHost(host_base));
        host_base = nullptr;
      }
      device_base = nullptr;
      if (cudaMallocHost(&host_base, total_bytes) != cudaSuccess ||
          cudaMalloc(&device_base, total_bytes) != cudaSuccess) {
        static_cast<void>(cudaGetLastError());
        return;
      }
    }
    std::memset(host_base, 0, total_bytes);
    ready = true;
  }

  ~device_workspace()
  {
    if (stream != nullptr) {
      static_cast<void>(cudaStreamSynchronize(stream));
      static_cast<void>(cudaStreamDestroy(stream));
    }
    if (!mapped && device_base != nullptr) {
      static_cast<void>(cudaFree(device_base));
    }
    if (host_base != nullptr) {
      static_cast<void>(cudaFreeHost(host_base));
    }
  }

  device_workspace(const device_workspace&)            = delete;
  device_workspace& operator=(const device_workspace&) = delete;

  template <typename T>
  T* host(size_t offset) const noexcept
  {
    return reinterpret_cast<T*>(static_cast<char*>(host_base) + offset);
  }
  template <typename T>
  T* device_view(size_t offset) const noexcept
  {
    return reinterpret_cast<T*>(static_cast<char*>(device_base) + offset);
  }

  /// Enqueues the upload of the inputs; nothing to enqueue when the tensors are mapped.
  bool enqueue_inputs(size_t rx_bytes, size_t reference_bytes) noexcept
  {
    return mapped ||
           (cudaMemcpyAsync(device_base, host_base, rx_bytes, cudaMemcpyHostToDevice, stream) == cudaSuccess &&
            cudaMemcpyAsync(device_view<char>(reference_offset),
                            host<char>(reference_offset),
                            reference_bytes,
                            cudaMemcpyHostToDevice,
                            stream) == cudaSuccess);
  }

  /// Enqueues the readback of the results; nothing to enqueue when the tensors are mapped.
  bool enqueue_results(size_t decision_bytes, size_t soft_bit_bytes) noexcept
  {
    return mapped || (cudaMemcpyAsync(host<char>(decision_offset),
                                      device_view<char>(decision_offset),
                                      decision_bytes,
                                      cudaMemcpyDeviceToHost,
                                      stream) == cudaSuccess &&
                      (soft_bit_bytes == 0 || cudaMemcpyAsync(host<char>(soft_bit_offset),
                                                              device_view<char>(soft_bit_offset),
                                                              soft_bit_bytes,
                                                              cudaMemcpyDeviceToHost,
                                                              stream) == cudaSuccess));
  }

  static constexpr size_t rx_offset        = 0;
  static constexpr size_t reference_offset = rx_offset + sizeof(cf_t) * rx_capacity;
  static constexpr size_t decision_offset  = reference_offset + sizeof(cf_t) * ref_capacity;
  static constexpr size_t soft_bit_offset  = decision_offset + sizeof(float) * decision_capacity;
  static constexpr size_t total_bytes      = soft_bit_offset + sizeof(float) * max_nof_bits;
  static_assert(reference_offset % 16 == 0 && decision_offset % 16 == 0 && soft_bit_offset % 16 == 0,
                "Every tensor starts 16-byte aligned");

  bool         ready  = false;
  bool         mapped = false;
  int          device{};
  cudaStream_t stream{};

private:
  void* host_base{};
  void* device_base{};
};
#endif

class pucch_processor_decorator final : public pucch_processor
{
public:
  pucch_processor_decorator(std::unique_ptr<pucch_processor>            fallback_,
                            std::shared_ptr<pucch_dapp_detector_target> target_,
                            uint32_t                                    lane_,
                            std::unique_ptr<uci_decoder>                decoder_,
                            const pucch_dapp_detector_config&           config_) :
    fallback(std::move(fallback_)),
    target(std::move(target_)),
    lane(lane_),
    decoder(std::move(decoder_)),
    deadline(config_.deadline),
    completion_deadline(config_.completion_deadline),
    completion_poll(config_.completion_poll),
    helper(create_pseudo_random_generator_sw_factory()->create()),
    prg(create_pseudo_random_generator_sw_factory()->create()),
    rx_symbols(rx_capacity),
    reference(ref_capacity)
  {
    auto lpg_factory   = create_low_papr_sequence_generator_sw_factory();
    low_papr_generator = lpg_factory->create();
    // The collection OCUDU's format 0 and 1 detectors use: the twelve cyclic shifts of one PRB.
    std::array<float, NOF_SUBCARRIERS_PER_RB> alphas;
    std::generate(alphas.begin(), alphas.end(), [n = 0U]() mutable {
      return TWOPI * static_cast<float>(n++) / static_cast<float>(NOF_SUBCARRIERS_PER_RB);
    });
    low_papr = create_low_papr_sequence_collection_sw_factory(lpg_factory)->create(1, 0, alphas);
    ocudu_assert(prg && low_papr && low_papr_generator && decoder, "Invalid PUCCH dApp processor dependencies.");
#ifdef ENABLE_CUDA
    // The lane's CUDA resources are prepared with the processor, so no allocation reaches the slot. Without a device
    // a CUDA package falls back with the device reason.
    int count = 0;
    if (cudaGetDeviceCount(&count) == cudaSuccess && count != 0) {
      workspace = std::make_unique<device_workspace>(config_.map_results);
    }
    static_cast<void>(cudaGetLastError());
#endif
  }

  pucch_processor_result process(const resource_grid_reader& grid, const format0_configuration& config) override
  {
    if (!target->active()) {
      return fallback->process(grid, config);
    }
    pucch_reception reception;
    describe_common(reception,
                    OCUDU_DAPP_PUCCH_FORMAT_0_V1,
                    config.slot,
                    config.slot_offset,
                    config.cp,
                    config.ports.size(),
                    config.start_symbol_index,
                    config.nof_symbols,
                    1,
                    config.bwp_start_rb,
                    config.starting_prb,
                    config.second_hop_prb,
                    1);
    // OCUDU's format 0 detector reads the configured grid ports.
    std::copy(config.ports.begin(), config.ports.end(), reception.grid_ports.begin());
    reception.n_id    = config.n_id;
    auto& pucch       = reception.metadata;
    pucch.nof_entries = 1;
    pucch.entries[0]  = {0,
                         static_cast<uint8_t>(config.nof_harq_ack),
                         static_cast<uint8_t>(config.sr_opportunity ? 1U : 0U),
                         static_cast<uint8_t>(config.initial_cyclic_shift),
                         0,
                         0};
    // OCUDU's format 0 detector generates its sequences for the normal cyclic prefix only.
    std::optional<dapp::class_a_fallback_reason> reason;
    if (config.cp == cyclic_prefix::EXTENDED || config.ports.size() > max_nof_rx || config.nof_symbols < 1 ||
        config.nof_symbols > 2 || config.nof_harq_ack > 2 || (config.nof_harq_ack == 0 && !config.sr_opportunity) ||
        config.initial_cyclic_shift >= NOF_SUBCARRIERS_PER_RB || (config.second_hop_prb && config.nof_symbols != 2)) {
      reason = dapp::class_a_fallback_reason::unsupported_metadata;
    }
    if (!reason) {
      reason = admit(reception, grid);
    }
    if (reason) {
      target->report_fallback(lane, *reason);
      return fallback->process(grid, config);
    }
    if (const float* rows = run(grid, reception)) {
      const float*      fields = rows;
      pucch_uci_message message({config.sr_opportunity ? 1U : 0U, config.nof_harq_ack, 0U, 0U});
      span<uint8_t>     harq = message.get_harq_ack_bits();
      for (unsigned bit = 0; bit != harq.size(); ++bit) {
        harq[bit] = bit_value(fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1 + bit]) ? 1 : 0;
      }
      if (config.sr_opportunity) {
        message.get_sr_bits()[0] = bit_value(fields[OCUDU_DAPP_PUCCH_DECISION_SR_V1]) ? 1 : 0;
      }
      const bool detected = fields[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1] == 1.0F;
      message.set_status(detected ? uci_status::valid : uci_status::invalid);
      // As OCUDU's format 0 detector: a post-equalization SINR and no detection metric.
      pucch_processor_result result;
      result.csi = channel_state_information(channel_state_information::sinr_type::post_equalization);
      fill_csi(result.csi, fields, channel_state_information::sinr_type::post_equalization);
      result.message = message;
      return result;
    }
    return fallback->process(grid, config);
  }

  pucch_format1_map<pucch_processor_result> process(const resource_grid_reader&        grid,
                                                    const format1_batch_configuration& config) override
  {
    if (!target->active()) {
      return fallback->process(grid, config);
    }
    const auto&     common = config.common_config;
    pucch_reception reception;
    // OCUDU's format 1 detector reads the first grid ports, as many as the grid has.
    const unsigned nof_ports = grid.get_nof_ports();
    describe_common(reception,
                    OCUDU_DAPP_PUCCH_FORMAT_1_V1,
                    common.slot,
                    common.slot_offset,
                    common.cp,
                    nof_ports,
                    common.start_symbol_index,
                    common.nof_symbols,
                    1,
                    common.bwp_start_rb,
                    common.starting_prb,
                    common.second_hop_prb,
                    common.nof_symbols / 2);
    for (unsigned port = 0; port != std::min(nof_ports, max_nof_rx); ++port) {
      reception.grid_ports[port] = port;
    }
    reception.n_id = common.n_id;
    auto& pucch    = reception.metadata;
    // DM-RS on the even symbol offsets, as per TS 38.211 Section 6.4.1.3.1.2.
    for (unsigned symbol = 0; symbol < common.nof_symbols; symbol += 2) {
      pucch.symbol_flags[symbol] |= OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1;
    }
    std::array<std::pair<uint8_t, uint8_t>, max_nof_entries> coordinates{};
    std::optional<dapp::class_a_fallback_reason>             reason;
    const unsigned nof_occ = common.nof_symbols / (common.second_hop_prb ? 4U : 2U);
    for (const auto& entry : config.entries) {
      if (pucch.nof_entries == max_nof_entries || entry.value.nof_harq_ack > 2 || entry.time_domain_occ >= nof_occ) {
        reason = dapp::class_a_fallback_reason::unsupported_metadata;
        break;
      }
      coordinates[pucch.nof_entries] = {static_cast<uint8_t>(entry.initial_cyclic_shift),
                                        static_cast<uint8_t>(entry.time_domain_occ)};
      // A format 1 resource without HARQ-ACK bits carries a positive SR, as per TS 38.213 Section 9.2.4.
      pucch.entries[pucch.nof_entries++] = {0,
                                            static_cast<uint8_t>(entry.value.nof_harq_ack),
                                            static_cast<uint8_t>(entry.value.nof_harq_ack == 0 ? 1U : 0U),
                                            static_cast<uint8_t>(entry.initial_cyclic_shift),
                                            static_cast<uint8_t>(entry.time_domain_occ),
                                            0};
    }
    if (!reason && (pucch.nof_entries == 0 || common.nof_symbols < 4 || common.nof_symbols > 14)) {
      reason = dapp::class_a_fallback_reason::unsupported_metadata;
    }
    if (!reason) {
      reason = admit(reception, grid);
    }
    if (reason) {
      target->report_fallback(lane, *reason);
      return fallback->process(grid, config);
    }
    if (const float* rows = run(grid, reception)) {
      pucch_format1_map<pucch_processor_result> results;
      for (unsigned row = 0; row != pucch.nof_entries; ++row) {
        const float*      fields       = rows + static_cast<size_t>(row) * nof_fields;
        const unsigned    nof_harq_ack = pucch.entries[row].nof_harq_ack;
        pucch_uci_message message({0U, nof_harq_ack, 0U, 0U});
        span<uint8_t>     harq = message.get_harq_ack_bits();
        for (unsigned bit = 0; bit != nof_harq_ack; ++bit) {
          harq[bit] = bit_value(fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1 + bit]) ? 1 : 0;
        }
        // An SR-only resource is valid for a positive SR only, as in OCUDU's format 1 detector.
        const bool detected = fields[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1] == 1.0F &&
                              (nof_harq_ack != 0 || bit_value(fields[OCUDU_DAPP_PUCCH_DECISION_SR_V1]));
        message.set_status(detected ? uci_status::valid : uci_status::invalid);
        pucch_processor_result result;
        fill_csi(result.csi, fields, channel_state_information::sinr_type::channel_estimator);
        result.message          = message;
        result.detection_metric = fields[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1];
        results.insert(coordinates[row].first, coordinates[row].second, result);
      }
      return results;
    }
    return fallback->process(grid, config);
  }

  pucch_processor_result process(const resource_grid_reader& grid, const format2_configuration& config) override
  {
    if (!target->active()) {
      return fallback->process(grid, config);
    }
    pucch_reception reception;
    describe_common(reception,
                    OCUDU_DAPP_PUCCH_FORMAT_2_V1,
                    config.slot,
                    config.slot_offset,
                    config.cp,
                    config.ports.size(),
                    config.start_symbol_index,
                    config.nof_symbols,
                    config.prbs.length(),
                    config.bwp_start_rb,
                    config.prbs.start(),
                    config.second_hop_prb,
                    1);
    auto& pucch = reception.metadata;
    // DM-RS and data subcarriers on every symbol, as per TS 38.211 Section 6.4.1.3.2.2.
    for (unsigned symbol = 0; symbol != std::min(config.nof_symbols, max_nof_symbols); ++symbol) {
      pucch.symbol_flags[symbol] |= OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1;
    }
    pucch.nof_codeword_bits = pucch_constants::f2::NOF_DATA_SUBC_PER_RB * config.prbs.length() * config.nof_symbols * 2;
    reception.n_id          = config.n_id_0;
    reception.scrambling_c_init = config.rnti * pow2(15) + config.n_id;
    std::optional<dapp::class_a_fallback_reason> reason;
    if (config.nof_symbols < 1 || config.nof_symbols > 2 || (config.second_hop_prb && config.nof_symbols != 2)) {
      reason = dapp::class_a_fallback_reason::unsupported_metadata;
    }
    return process_coded(grid, config, reception, reason);
  }

  pucch_processor_result process(const resource_grid_reader& grid, const format3_configuration& config) override
  {
    if (!target->active()) {
      return fallback->process(grid, config);
    }
    pucch_reception reception;
    describe_common(reception,
                    OCUDU_DAPP_PUCCH_FORMAT_3_V1,
                    config.slot,
                    config.slot_offset,
                    config.cp,
                    config.ports.size(),
                    config.start_symbol_index,
                    config.nof_symbols,
                    config.prbs.length(),
                    config.bwp_start_rb,
                    config.prbs.start(),
                    config.second_hop_prb,
                    config.nof_symbols / 2);
    std::optional<dapp::class_a_fallback_reason> reason =
        describe_formats3_4(reception, config.nof_symbols, config.additional_dmrs, config.pi2_bpsk, 1);
    reception.n_id              = config.n_id_hopping;
    reception.scrambling_c_init = config.rnti * pow2(15) + config.n_id_scrambling;
    return process_coded(grid, config, reception, reason);
  }

  pucch_processor_result process(const resource_grid_reader& grid, const format4_configuration& config) override
  {
    if (!target->active()) {
      return fallback->process(grid, config);
    }
    pucch_reception reception;
    describe_common(reception,
                    OCUDU_DAPP_PUCCH_FORMAT_4_V1,
                    config.slot,
                    config.slot_offset,
                    config.cp,
                    config.ports.size(),
                    config.start_symbol_index,
                    config.nof_symbols,
                    1,
                    config.bwp_start_rb,
                    config.starting_prb,
                    config.second_hop_prb,
                    config.nof_symbols / 2);
    std::optional<dapp::class_a_fallback_reason> reason;
    if ((config.occ_length != 2 && config.occ_length != 4) || config.occ_index >= config.occ_length) {
      reason = dapp::class_a_fallback_reason::unsupported_metadata;
    } else {
      reason = describe_formats3_4(
          reception, config.nof_symbols, config.additional_dmrs, config.pi2_bpsk, config.occ_length);
    }
    reception.metadata.occ_length = config.occ_length;
    reception.metadata.occ_index  = config.occ_index;
    reception.dmrs_m0             = config.occ_index < format4_dmrs_m0.size() ? format4_dmrs_m0[config.occ_index] : 0;
    reception.n_id                = config.n_id_hopping;
    reception.scrambling_c_init   = config.rnti * pow2(15) + config.n_id_scrambling;
    return process_coded(grid, config, reception, reason);
  }

private:
  /// Fills the format 3 and 4 DM-RS symbols, modulation and codeword length, as OCUDU's demodulators count them.
  static std::optional<dapp::class_a_fallback_reason> describe_formats3_4(pucch_reception& reception,
                                                                          unsigned         nof_symbols,
                                                                          bool             additional_dmrs,
                                                                          bool             pi2_bpsk,
                                                                          unsigned         spreading_factor)
  {
    if (nof_symbols < pucch_constants::f3::MIN_NOF_SYMS || nof_symbols > pucch_constants::f3::MAX_NOF_SYMS) {
      return dapp::class_a_fallback_reason::unsupported_metadata;
    }
    auto&                  pucch = reception.metadata;
    const symbol_slot_mask dmrs =
        get_pucch_formats3_4_dmrs_symbol_mask(nof_symbols, pucch.second_hop_prb != UINT32_MAX, additional_dmrs);
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      if (dmrs.test(symbol)) {
        pucch.symbol_flags[symbol] |= OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1;
      }
    }
    reception.modulation = pi2_bpsk ? modulation_scheme::PI_2_BPSK : modulation_scheme::QPSK;
    pucch.flags |= (pi2_bpsk ? OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1 : 0U) |
                   (additional_dmrs ? OCUDU_DAPP_PUCCH_FLAG_ADDITIONAL_DMRS_V1 : 0U);
    pucch.nof_codeword_bits = NOF_SUBCARRIERS_PER_RB * pucch.nof_prb * (nof_symbols - dmrs.count()) *
                              get_bits_per_symbol(reception.modulation) / spreading_factor;
    return std::nullopt;
  }

  /// Checks the profile and the grid for a described reception; returns why it falls back, if it does.
  std::optional<dapp::class_a_fallback_reason> admit(const pucch_reception& reception, const resource_grid_reader& grid)
  {
    if (const auto reason = check_allocation(reception, grid)) {
      return reason;
    }
    const auto& pucch = reception.metadata;
    if (!target->serves(pucch.format, pucch.nof_rx_ports, pucch.nof_prb)) {
      return dapp::class_a_fallback_reason::unsupported_allocation;
    }
    return std::nullopt;
  }

  /// Serves a format 2, 3 or 4 reception: the module's soft bits are quantized, descrambled and decoded.
  template <typename Config>
  pucch_processor_result process_coded(const resource_grid_reader&                  grid,
                                       const Config&                                config,
                                       pucch_reception&                             reception,
                                       std::optional<dapp::class_a_fallback_reason> reason)
  {
    auto& pucch       = reception.metadata;
    pucch.nof_entries = 1;
    pucch.entries[0]  = {static_cast<uint16_t>(config.rnti),
                         static_cast<uint8_t>(std::min<unsigned>(config.nof_harq_ack, 255U)),
                         0,
                         0,
                         0,
                         0};
    for (unsigned port = 0; port != std::min<unsigned>(config.ports.size(), max_nof_rx); ++port) {
      // OCUDU's format 2, 3 and 4 receivers read the first grid ports.
      reception.grid_ports[port] = port;
    }
    if (!reason && (config.ports.size() > max_nof_rx || pucch.nof_codeword_bits == 0 ||
                    pucch.nof_codeword_bits > max_nof_bits || config.max_code_rate <= 0.0F)) {
      reason = dapp::class_a_fallback_reason::unsupported_metadata;
    }
    if (!reason) {
      reason = admit(reception, grid);
    }
    if (reason) {
      target->report_fallback(lane, *reason);
      return fallback->process(grid, config);
    }
    const float* state = run(grid, reception);
    if (state == nullptr) {
      return fallback->process(grid, config);
    }

    pucch_processor_result result;
    fill_csi(result.csi, state, channel_state_information::sinr_type::channel_estimator);
    result.message = pucch_uci_message({config.nof_sr, config.nof_harq_ack, config.nof_csi_part1, 0U});

    // Quantized as OCUDU's soft demappers do, then descrambled as per TS 38.211 Sections 6.3.2.5.1 and 6.3.2.6.1.
    span<log_likelihood_ratio> llr = span<log_likelihood_ratio>(llrs).first(pucch.nof_codeword_bits);
    for (unsigned bit = 0; bit != pucch.nof_codeword_bits; ++bit) {
      llr[bit] = log_likelihood_ratio::quantize(soft_bits[bit], llr_range_limit);
    }
    prg->init(reception.scrambling_c_init);
    prg->apply_xor(llr, llr);

    uci_decoder::configuration decoder_config;
    decoder_config.modulation = reception.modulation;
    result.message.set_status(pucch_decode_uci_payload(
        *decoder, result.message, llr, config.max_code_rate, decoder_config, config.csi_part2_size));
    return result;
  }

  /// Copies the resource elements of the reception to CF32 [rx_port, symbol, subcarrier].
  static void extract(const resource_grid_reader& grid, const pucch_reception& reception, cf_t* rx)
  {
    const auto&    pucch       = reception.metadata;
    const unsigned subcarriers = pucch.nof_prb * NOF_SUBCARRIERS_PER_RB;
    for (unsigned port = 0; port != pucch.nof_rx_ports; ++port) {
      for (unsigned symbol = 0; symbol != pucch.nof_symbols; ++symbol) {
        span<cf_t> destination(rx + (static_cast<size_t>(port) * pucch.nof_symbols + symbol) * subcarriers,
                               subcarriers);
        grid.get(destination,
                 reception.grid_ports[port],
                 pucch.start_symbol_index + symbol,
                 reception.first_prb[symbol] * NOF_SUBCARRIERS_PER_RB);
      }
    }
  }

  /// \brief Builds the reference sequences of the reception, CF32 [symbol, subcarrier], as OCUDU's receivers do.
  void build_reference(const pucch_reception& reception, cf_t* destination)
  {
    const auto&    pucch       = reception.metadata;
    const unsigned subcarriers = pucch.nof_prb * NOF_SUBCARRIERS_PER_RB;
    std::fill(destination, destination + static_cast<size_t>(pucch.nof_symbols) * subcarriers, cf_t());
    switch (pucch.format) {
      case OCUDU_DAPP_PUCCH_FORMAT_0_V1:
      case OCUDU_DAPP_PUCCH_FORMAT_1_V1: {
        // Group and sequence of TS 38.211 Section 6.3.2.2.1 without hopping, and n_cs(n_s, l) of Section 6.3.2.2.2.
        const auto [u, v] = pucch_helper::compute_group_sequence(pucch_group_hopping::NEITHER, reception.n_id);
        for (unsigned symbol = 0; symbol != pucch.nof_symbols; ++symbol) {
          const unsigned alpha = helper.get_alpha_index(
              reception.slot, reception.cp, reception.n_id, pucch.start_symbol_index + symbol, 0, 0);
          span<const cf_t> sequence = low_papr->get(u, v, alpha);
          std::copy(sequence.begin(), sequence.end(), destination + static_cast<size_t>(symbol) * subcarriers);
        }
        break;
      }
      case OCUDU_DAPP_PUCCH_FORMAT_2_V1: {
        // DM-RS of TS 38.211 Section 6.4.1.3.2.1 at subcarriers 1, 4, 7 and 10 of every PRB.
        std::array<cf_t, OCUDU_DAPP_PUCCH_MAX_PRBS_V1 * 4> dmrs;
        const uint64_t                                     n_id   = reception.n_id;
        const uint64_t                                     n_slot = reception.slot.slot_index();
        for (unsigned symbol = 0; symbol != pucch.nof_symbols; ++symbol) {
          const uint64_t l      = pucch.start_symbol_index + symbol;
          const auto     c_init = static_cast<unsigned>(
              ((get_nsymb_per_slot(reception.cp) * n_slot + l + 1) * (2 * n_id + 1) * pow2(17) + 2 * n_id) % pow2(31));
          span<cf_t> sequence = span<cf_t>(dmrs).first(pucch.nof_prb * 4);
          prg->init(c_init);
          prg->advance(reception.first_prb[symbol] * 4 * 2);
          prg->generate(sequence, M_SQRT1_2);
          cf_t* row = destination + static_cast<size_t>(symbol) * subcarriers;
          for (unsigned index = 0; index != sequence.size(); ++index) {
            row[(index / 4) * NOF_SUBCARRIERS_PER_RB + 1 + 3 * (index % 4)] = sequence[index];
          }
        }
        break;
      }
      default: {
        // DM-RS of TS 38.211 Section 6.4.1.3.3.1 on the DM-RS symbols.
        const auto [u, v] = pucch_helper::compute_group_sequence(pucch_group_hopping::NEITHER, reception.n_id);
        for (unsigned symbol = 0; symbol != pucch.nof_symbols; ++symbol) {
          if ((pucch.symbol_flags[symbol] & OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1) == 0) {
            continue;
          }
          const unsigned alpha = helper.get_alpha_index(
              reception.slot, reception.cp, reception.n_id, pucch.start_symbol_index + symbol, reception.dmrs_m0, 0);
          low_papr_generator->generate(span<cf_t>(destination + static_cast<size_t>(symbol) * subcarriers, subcarriers),
                                       u,
                                       v,
                                       alpha,
                                       NOF_SUBCARRIERS_PER_RB);
        }
        break;
      }
    }
  }

  uint64_t next_generation() noexcept
  {
    uint64_t generation = ++invocation_sequence;
    return generation != 0 ? generation : ++invocation_sequence;
  }

  /// Input and output descriptors of one invocation.
  struct invocation_views {
    ocudu_dapp_pucch_detector_input_v1  input{};
    ocudu_dapp_pucch_detector_output_v1 output{};
  };

  /// Descriptors of an invocation of \p reception over the given memory.
  invocation_views make_views(const pucch_reception& reception,
                              const tensor_memory&   memory,
                              void*                  rx_data,
                              void*                  reference_data,
                              void*                  decision_data,
                              void*                  soft_bit_data,
                              uint64_t               execution_stream) noexcept
  {
    const auto&    pucch           = reception.metadata;
    const uint64_t allocation_base = (static_cast<uint64_t>(target->worker_id(lane)) + 1U) << 8U;
    const uint64_t subcarriers     = static_cast<uint64_t>(pucch.nof_prb) * NOF_SUBCARRIERS_PER_RB;
    const bool sequence = pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_1_V1;
    const uint64_t generation = next_generation();

    invocation_views result;
    auto&            input            = result.input;
    input.invocation.struct_size      = sizeof(input.invocation);
    input.invocation.abi_major        = OCUDU_DAPP_ABI_MAJOR_V1;
    input.invocation.abi_minor        = OCUDU_DAPP_ABI_MINOR_V1;
    input.invocation.worker_id        = target->worker_id(lane);
    input.invocation.execution_stream = execution_stream;
    input.invocation.invocation_id    = generation;
    if (reception.slot.valid()) {
      input.invocation.radio_time.sfn        = reception.slot.sfn();
      input.invocation.radio_time.slot       = reception.slot.slot_index();
      input.invocation.radio_time.numerology = reception.slot.numerology();
    }
    input.invocation.deadline_monotonic_ns = deadline_from_now(deadline);
    input.invocation.input_generation      = generation;
    input.invocation.output_generation     = generation;
    input.rx_symbols                       = make_tensor(static_cast<cf_t*>(rx_data),
                                   memory,
                                   OCUDU_DAPP_ELEMENT_CF32_V1,
                                   OCUDU_DAPP_ACCESS_READ_V1,
                                   OCUDU_DAPP_LAYOUT_PUCCH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                                   allocation_base + 1,
                                                         {pucch.nof_rx_ports, pucch.nof_symbols, subcarriers});
    input.reference                        = make_tensor(static_cast<cf_t*>(reference_data),
                                  memory,
                                  OCUDU_DAPP_ELEMENT_CF32_V1,
                                  OCUDU_DAPP_ACCESS_READ_V1,
                                  OCUDU_DAPP_LAYOUT_PUCCH_REFERENCE_SYMBOL_SUBCARRIER_CF32_V1,
                                  allocation_base + 2,
                                                         {pucch.nof_symbols, subcarriers});
    input.pucch.struct_size                = sizeof(input.pucch);
    input.pucch.abi_major                  = OCUDU_DAPP_ABI_MAJOR_V1;
    input.pucch.abi_minor                  = OCUDU_DAPP_ABI_MINOR_V1;
    input.pucch.metadata_schema_id         = OCUDU_DAPP_METADATA_PUCCH_DETECTOR_V1;
    input.pucch.metadata_schema_version    = 1;
    input.pucch.metadata                   = {&reception.metadata, sizeof(reception.metadata), 0};
    result.output.decisions                = sequence ? make_tensor(static_cast<float*>(decision_data),
                                                     memory,
                                                     OCUDU_DAPP_ELEMENT_F32_V1,
                                                     OCUDU_DAPP_ACCESS_WRITE_V1,
                                                     OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1,
                                                     allocation_base + 3,
                                                                    {pucch.nof_entries, nof_fields})
                                                      : make_tensor(static_cast<float*>(decision_data),
                                                     memory,
                                                     OCUDU_DAPP_ELEMENT_F32_V1,
                                                     OCUDU_DAPP_ACCESS_WRITE_V1,
                                                     OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1,
                                                     allocation_base + 3,
                                                                    {nof_fields});
    if (!sequence) {
      result.output.soft_bits = make_tensor(static_cast<float*>(soft_bit_data),
                                            memory,
                                            OCUDU_DAPP_ELEMENT_F32_V1,
                                            OCUDU_DAPP_ACCESS_WRITE_V1,
                                            OCUDU_DAPP_LAYOUT_PUCCH_SOFT_BITS_F32_V1,
                                            allocation_base + 4,
                                            {pucch.nof_codeword_bits});
    }
    for (ocudu_dapp_tensor_view_v1* tensor :
         {&input.rx_symbols, &input.reference, &result.output.decisions, &result.output.soft_bits}) {
      if (tensor->struct_size != 0) {
        tensor->allocation_generation = generation;
        tensor->lease_token           = generation;
      }
    }
    return result;
  }

  /// \brief Invokes the module and checks it kept the host-owned output storage.
  ///
  /// The module receives a copy of the output descriptor, so the adapter's one is never altered by it.
  bool call(const invocation_views& views) noexcept
  {
    ocudu_dapp_pucch_detector_output_v1 output  = views.output;
    const auto                          invoked = target->invoke(lane, views.input, output);
    if (invoked.status != OCUDU_DAPP_OK_V1 || invoked.invoke_fallback) {
      return false;
    }
    if (!dapp::same_tensor_storage(views.output.decisions, output.decisions) ||
        (views.output.soft_bits.struct_size == 0
             ? output.soft_bits.struct_size != 0
             : !dapp::same_tensor_storage(views.output.soft_bits, output.soft_bits))) {
      target->report_invalid_output(lane, views.input.invocation);
      return false;
    }
    return true;
  }

  /// \brief Checks the module's results in the adapter's host copies.
  ///
  /// Formats 0 and 1: DETECTED in {0, 1}, finite bit columns, a finite non-negative METRIC that is at least 1 on a
  /// detected row. Every format: no infinite channel-state column; formats 2, 3 and 4: no NaN soft bit.
  bool valid_results(const ocudu_dapp_pucch_detector_metadata_v1& pucch) const noexcept
  {
    const bool sequence = pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_1_V1;
    const unsigned nof_rows = sequence ? pucch.nof_entries : 1U;
    for (unsigned row = 0; row != nof_rows; ++row) {
      const float* fields = decisions.data() + static_cast<size_t>(row) * nof_fields;
      for (unsigned column = OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1; column != nof_fields; ++column) {
        if (std::isinf(fields[column])) {
          return false;
        }
      }
      if (!sequence) {
        continue;
      }
      const float detected = fields[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1];
      const float metric   = fields[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1];
      if ((detected != 0.0F && detected != 1.0F) || !std::isfinite(metric) || metric < 0.0F ||
          (detected == 1.0F && metric < 1.0F) || !std::isfinite(fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1]) ||
          !std::isfinite(fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_1_V1]) ||
          !std::isfinite(fields[OCUDU_DAPP_PUCCH_DECISION_SR_V1])) {
        return false;
      }
    }
    return sequence || std::none_of(soft_bits.begin(), soft_bits.begin() + pucch.nof_codeword_bits, [](float value) {
             return std::isnan(value);
           });
  }

  /// \brief Runs the module on a described reception.
  ///
  /// Returns the decision rows (formats 0 and 1) or the channel-state row (formats 2, 3 and 4, with the soft bits in
  /// \c soft_bits), or nullptr when the reception falls back.
  const float* run(const resource_grid_reader& grid, const pucch_reception& reception)
  {
    try {
      const uint32_t backend = target->backend_id();
      bool           served  = false;
      if (backend == OCUDU_DAPP_BACKEND_HOST_V1) {
        served = invoke_host(grid, reception);
#ifdef ENABLE_CUDA
      } else if (backend == OCUDU_DAPP_BACKEND_CUDA_V1) {
        served = invoke_device(grid, reception);
#endif
      } else {
        target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      }
      return served ? decisions.data() : nullptr;
    } catch (...) {
      target->report_fallback(lane, dapp::class_a_fallback_reason::exception);
      return nullptr;
    }
  }

  /// Host tensors for a host package.
  bool invoke_host(const resource_grid_reader& grid, const pucch_reception& reception)
  {
    extract(grid, reception, rx_symbols.data());
    build_reference(reception, reference.data());
    const auto views =
        make_views(reception, host_memory, rx_symbols.data(), reference.data(), decisions.data(), soft_bits.data(), 0);
    if (!call(views)) {
      return false;
    }
    if (!valid_results(reception.metadata)) {
      target->report_invalid_output(lane, views.input.invocation);
      return false;
    }
    return true;
  }

#ifdef ENABLE_CUDA
  /// Makes \p ordinal the calling thread's device; a no-op when it already is.
  static bool select_device(int ordinal) noexcept
  {
    int current = -1;
    return (cudaGetDevice(&current) == cudaSuccess && current == ordinal) || cudaSetDevice(ordinal) == cudaSuccess;
  }

  /// \brief Waits for the lane stream's work to complete.
  ///
  /// The stream is polled until \c completion_poll after \p started, then waited on with a blocking synchronization.
  bool drain(cudaStream_t stream, std::chrono::steady_clock::time_point started) const noexcept
  {
    const auto poll_until = started + completion_poll;
    do {
      const cudaError_t status = cudaStreamQuery(stream);
      if (status == cudaSuccess) {
        return true;
      }
      if (status != cudaErrorNotReady) {
        return false;
      }
    } while (std::chrono::steady_clock::now() < poll_until);
    return cudaStreamSynchronize(stream) == cudaSuccess;
  }

  /// Device-accessible tensors on the lane stream for a CUDA package; the host extracts into the staging memory.
  bool invoke_device(const resource_grid_reader& grid, const pucch_reception& reception)
  {
    if (!workspace || !workspace->ready || !select_device(workspace->device)) {
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return false;
    }
    device_workspace& device = *workspace;
    const auto&       pucch  = reception.metadata;
    const bool sequence = pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_1_V1;
    const size_t res    = static_cast<size_t>(pucch.nof_symbols) * pucch.nof_prb * NOF_SUBCARRIERS_PER_RB;
    extract(grid, reception, device.host<cf_t>(device_workspace::rx_offset));
    build_reference(reception, device.host<cf_t>(device_workspace::reference_offset));
    if (!device.enqueue_inputs(sizeof(cf_t) * res * pucch.nof_rx_ports, sizeof(cf_t) * res)) {
      static_cast<void>(cudaStreamSynchronize(device.stream));
      static_cast<void>(cudaGetLastError());
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return false;
    }
    const tensor_memory memory{
        OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1, OCUDU_DAPP_BACKEND_CUDA_V1, static_cast<uint32_t>(device.device)};
    const auto   views          = make_views(reception,
                                  memory,
                                  device.device_view<cf_t>(device_workspace::rx_offset),
                                  device.device_view<cf_t>(device_workspace::reference_offset),
                                  device.device_view<float>(device_workspace::decision_offset),
                                  device.device_view<float>(device_workspace::soft_bit_offset),
                                  reinterpret_cast<uintptr_t>(device.stream));
    const auto   started        = std::chrono::steady_clock::now();
    const bool   invoked        = call(views);
    const size_t decision_bytes = sizeof(float) * (sequence ? pucch.nof_entries : 1U) * nof_fields;
    const size_t soft_bit_bytes = sequence ? 0 : sizeof(float) * pucch.nof_codeword_bits;
    // The module enqueues on the lane stream and the buffers are reused next reception, so the stream is always
    // drained; the drain also makes mapped results visible to the host.
    const bool copied  = invoked && device.enqueue_results(decision_bytes, soft_bit_bytes);
    const bool drained = drain(device.stream, started);
    if (!invoked) {
      return false;
    }
    // The soft wall covers the module's queued work and the readback; a late result is still used.
    const auto observed =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count();
    if (drained && observed > completion_deadline.count()) {
      target->report_completion_deadline(lane,
                                         views.input.invocation,
                                         static_cast<uint64_t>(observed),
                                         static_cast<uint64_t>(completion_deadline.count()));
    }
    if (!copied || !drained) {
      static_cast<void>(cudaGetLastError());
      target->report_fallback(lane, dapp::class_a_fallback_reason::device);
      return false;
    }
    // One bulk read of the host memory the device wrote; the results are then parsed from cached memory.
    std::memcpy(decisions.data(), device.host<float>(device_workspace::decision_offset), decision_bytes);
    std::memcpy(soft_bits.data(), device.host<float>(device_workspace::soft_bit_offset), soft_bit_bytes);
    if (!valid_results(pucch)) {
      target->report_invalid_output(lane, views.input.invocation);
      return false;
    }
    return true;
  }
#endif

  std::unique_ptr<pucch_processor>            fallback;
  std::shared_ptr<pucch_dapp_detector_target> target;
  const uint32_t                              lane;
  std::unique_ptr<uci_decoder>                decoder;
  const std::chrono::nanoseconds              deadline;
  // Read by the CUDA backend only.
  [[maybe_unused]] const std::chrono::nanoseconds completion_deadline;
  [[maybe_unused]] const std::chrono::nanoseconds completion_poll;
  /// Sequence and cyclic shift hopping of TS 38.211 Section 6.3.2.2.
  pucch_helper helper;
  /// Format 2 DM-RS and scrambling sequences.
  std::unique_ptr<pseudo_random_generator> prg;
  /// Format 0 and 1 sequences: the low-PAPR sequences of one PRB at the twelve cyclic shifts.
  std::unique_ptr<low_papr_sequence_collection> low_papr;
  /// Format 3 and 4 DM-RS sequences.
  std::unique_ptr<low_papr_sequence_generator>   low_papr_generator;
  std::vector<cf_t>                              rx_symbols;
  std::vector<cf_t>                              reference;
  std::array<float, decision_capacity>           decisions{};
  std::array<float, max_nof_bits>                soft_bits{};
  std::array<log_likelihood_ratio, max_nof_bits> llrs{};
  uint64_t                                       invocation_sequence{};
#ifdef ENABLE_CUDA
  std::unique_ptr<device_workspace> workspace;
#endif
};

class pucch_processor_factory_decorator final : public pucch_processor_factory
{
public:
  pucch_processor_factory_decorator(std::shared_ptr<pucch_processor_factory>    fallback_,
                                    std::shared_ptr<pucch_dapp_detector_target> target_,
                                    std::shared_ptr<uci_decoder_factory>        decoders_,
                                    pucch_dapp_detector_config                  config_) :
    fallback(std::move(fallback_)), target(std::move(target_)), decoders(std::move(decoders_)), config(config_)
  {
  }

  // The logging create(logger) of the base class wraps the processors made here.
  using pucch_processor_factory::create;
  std::unique_ptr<pucch_processor> create() override
  {
    std::unique_ptr<pucch_processor> processor = fallback->create();
    if (!processor) {
      return {};
    }
    const uint32_t lane = next_processor.fetch_add(1, std::memory_order_relaxed) % config.nof_lanes;
    if (lane >= target->lane_count()) {
      return processor;
    }
    auto decoder = decoders->create();
    if (!decoder) {
      return {};
    }
    try {
      return std::make_unique<pucch_processor_decorator>(
          std::move(processor), target, lane, std::move(decoder), config);
    } catch (...) {
      return {};
    }
  }

  std::unique_ptr<pucch_pdu_validator> create_validator() override { return fallback->create_validator(); }

private:
  std::shared_ptr<pucch_processor_factory>    fallback;
  std::shared_ptr<pucch_dapp_detector_target> target;
  std::shared_ptr<uci_decoder_factory>        decoders;
  pucch_dapp_detector_config                  config;
  std::atomic<uint32_t>                       next_processor{};
};

class native_pucch_detector_target final : public pucch_dapp_detector_target
{
public:
  explicit native_pucch_detector_target(std::shared_ptr<dapp::native_hook_point> point_) : point(std::move(point_)) {}

  bool     active() const noexcept override { return point->active(); }
  uint32_t lane_count() const noexcept override { return point->lane_count(); }
  uint32_t worker_id(uint32_t lane) const noexcept override { return point->worker_id(lane); }
  uint32_t backend_id() const noexcept override { return point->backend_id(); }

  bool serves(uint32_t format, uint32_t nof_rx_ports, uint32_t nof_prb) const noexcept override
  {
    const dapp::native_profile_limits limits = point->profile_limits();
    return format < OCUDU_DAPP_PUCCH_FORMAT_COUNT_V1 && (limits.format_mask & (1U << format)) != 0 &&
           nof_rx_ports <= limits.max_nof_rx_ports && nof_prb <= limits.max_nof_prb;
  }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_pucch_detector_input_v1& input,
                                        ocudu_dapp_pucch_detector_output_v1&      output) noexcept override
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

std::shared_ptr<pucch_processor_factory>
ocudu::create_pucch_dapp_processor_factory(std::shared_ptr<pucch_processor_factory>    fallback,
                                           std::shared_ptr<pucch_dapp_detector_target> target,
                                           std::shared_ptr<uci_decoder_factory>        decoder_factory,
                                           pucch_dapp_detector_config                  config) noexcept
{
  if (!fallback || !target || !decoder_factory || config.nof_lanes == 0 || config.deadline.count() <= 0 ||
      config.completion_deadline.count() <= 0) {
    return {};
  }
  try {
    return std::make_shared<pucch_processor_factory_decorator>(
        std::move(fallback), std::move(target), std::move(decoder_factory), config);
  } catch (...) {
    return {};
  }
}

std::shared_ptr<pucch_dapp_detector_target>
ocudu::create_native_pucch_dapp_detector_target(std::shared_ptr<dapp::native_hook_point> point) noexcept
{
  if (!point || point->interface_id() != OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1) {
    return {};
  }
  try {
    return std::make_shared<native_pucch_detector_target>(std::move(point));
  } catch (...) {
    return {};
  }
}
