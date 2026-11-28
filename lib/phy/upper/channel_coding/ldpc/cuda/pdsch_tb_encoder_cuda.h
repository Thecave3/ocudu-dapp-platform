// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief GPU-accelerated PDSCH Transport Block encoder using CUDA.
///
/// This component performs end-to-end GPU processing for PDSCH transport block encoding:
/// - CRC attachment (CRC24A/CRC16 for TB, CRC24B for CBs)
/// - Code block segmentation
/// - LDPC encoding
/// - Rate matching
/// - Scrambling
/// - Modulation
///
/// The entire chain is executed on GPU with only TB input and symbol output transfers.

#pragma once

#include "pdsch_fused.h"
#include "ocudu/adt/complex.h"
#include "ocudu/adt/span.h"
#include <cstdint>
#include <memory>

namespace ocudu {

class cuda_gpu_wait_quarantine;

/// \brief GPU-accelerated PDSCH Transport Block encoder.
///
/// Performs the complete PDSCH TX chain on GPU from raw transport block bytes
/// to modulated symbols.
class pdsch_tb_encoder_gpu
{
public:
  /// Configuration for TB encoding.
  struct config {
    /// A - Transport block size in bits.
    unsigned tb_size_bits;
    /// Number of MIMO layers.
    unsigned num_layers;
    /// Q_m - Bits per symbol (2,4,6,8).
    unsigned modulation_order;
    /// G - Total number of coded bits.
    unsigned num_coded_bits;
    /// Redundancy version (0-3).
    unsigned rv;
    /// RNTI for scrambling.
    uint16_t n_rnti;
    /// Scrambling identity (0-1023).
    uint16_t n_id;
    /// Codeword index (0 or 1).
    uint8_t cw_index;
    /// LDPC base graph (1 or 2) from segmenter.
    unsigned base_graph;
    /// Number of codeblocks from segmenter.
    unsigned nof_codeblocks;
    /// Z - LDPC lifting size from segmenter.
    unsigned lifting_size;
    /// F - Number of filler bits from segmenter.
    unsigned nof_filler_bits;
    /// Number of CBs with E_short from segmenter.
    unsigned nof_short_segments;
    /// Rate-matched bits for short CBs from segmenter.
    unsigned E_short;
    /// Rate-matched bits for long CBs from segmenter.
    unsigned E_long;
    /// \f$N_{ref}\f$ when it is shorter than the codeblock length, 0 when the full circular buffer is used.
    unsigned n_ref;

    friend bool operator==(const config& left, const config& right)
    {
      return (left.tb_size_bits == right.tb_size_bits) && (left.num_layers == right.num_layers) &&
             (left.modulation_order == right.modulation_order) && (left.num_coded_bits == right.num_coded_bits) &&
             (left.rv == right.rv) && (left.n_rnti == right.n_rnti) && (left.n_id == right.n_id) &&
             (left.cw_index == right.cw_index) && (left.base_graph == right.base_graph) &&
             (left.nof_codeblocks == right.nof_codeblocks) && (left.lifting_size == right.lifting_size) &&
             (left.nof_filler_bits == right.nof_filler_bits) && (left.nof_short_segments == right.nof_short_segments) &&
             (left.E_short == right.E_short) && (left.E_long == right.E_long) && (left.n_ref == right.n_ref);
    }

    /// LDPC/rate-match/modulation shape only (excludes scrambling identity).
    /// Used so RA-RNTI / C-RNTI changes reuse an allocated encoder instead of
    /// paying tb_encoder_create (~10 cudaMalloc + stream/event) on the slot path.
    friend bool same_encode_shape(const config& left, const config& right)
    {
      return (left.tb_size_bits == right.tb_size_bits) && (left.num_layers == right.num_layers) &&
             (left.modulation_order == right.modulation_order) && (left.num_coded_bits == right.num_coded_bits) &&
             (left.rv == right.rv) && (left.cw_index == right.cw_index) && (left.base_graph == right.base_graph) &&
             (left.nof_codeblocks == right.nof_codeblocks) && (left.lifting_size == right.lifting_size) &&
             (left.nof_filler_bits == right.nof_filler_bits) && (left.nof_short_segments == right.nof_short_segments) &&
             (left.E_short == right.E_short) && (left.E_long == right.E_long) && (left.n_ref == right.n_ref);
    }

    friend bool operator!=(const config& left, const config& right) { return !(left == right); }
  };

  /// GPU encoder timing from the previous completed encode call.
  struct timing_stats {
    bool     valid       = false;
    bool     enabled     = false;
    float    h2d_us      = 0.0F;
    float    encode_us   = 0.0F;
    float    d2h_us      = 0.0F;
    float    total_us    = 0.0F;
    unsigned nof_cbs     = 0;
    unsigned nof_symbols = 0;
  };

  virtual ~pdsch_tb_encoder_gpu() = default;

  /// \brief Encode transport block and modulate to symbols.
  ///
  /// Performs the complete PDSCH TX chain on GPU:
  /// 1. Upload TB bytes to GPU
  /// 2. Attach CRC (CRC24A or CRC16)
  /// 3. Segment into code blocks (with CRC24B if needed)
  /// 4. LDPC encode all code blocks
  /// 5. Rate match all code blocks
  /// 6. Scramble
  /// 7. Modulate to symbols
  ///
  /// \param[in] tb_bytes Raw transport block bytes.
  /// \param[in] cfg      Encoding configuration.
  /// \return Number of output symbols.
  virtual unsigned encode(span<const uint8_t> tb_bytes, const config& cfg) = 0;

  /// \brief Encode transport block and map directly into a BF16 device grid.
  ///
  /// This GPU-resident fast path performs the complete encode and maps a
  /// contiguous slice of the resulting symbol stream into real resource-grid
  /// coordinates. It is intended for whole-TB device-grid mapping; unsupported
  /// mapper shapes should use \ref encode and \ref get_device_symbols_int8.
  ///
  /// \param[in] tb_bytes Raw transport block bytes.
  /// \param[in] cfg Encoding configuration.
  /// \param[in] d_re_offsets Device pointer to one-port linear RE offsets.
  /// \param[out] d_grid_bf16 Device pointer to BF16 IQ grid.
  /// \param[in] symbol_offset First encoded symbol to map.
  /// \param[in] nof_re Number of REs to map.
  /// \param[in] nof_ports Number of output ports.
  /// \param[in] nof_layers Number of input layers.
  /// \param[in] nof_grid_re_per_port Number of REs in one full port grid.
  /// \param[in] weight_real Real precoding weight.
  /// \return Number of output symbols in the full encoded TB.
  virtual unsigned encode_to_device_grid(span<const uint8_t> tb_bytes,
                                         const config&       cfg,
                                         const uint32_t*     d_re_offsets,
                                         uint16_t*           d_grid_bf16,
                                         unsigned            symbol_offset,
                                         unsigned            nof_re,
                                         unsigned            nof_ports,
                                         unsigned            nof_layers,
                                         unsigned            nof_grid_re_per_port,
                                         float               weight_real) = 0;

  /// \brief Encode transport block and map it into a BF16 device grid with a complex precoding matrix.
  ///
  /// As \ref encode_to_device_grid, but each port receives the precoded sum of the layer symbols of every RE, as the
  /// host channel precoder computes it. The matrix sets the number of layers and ports.
  ///
  /// \param[in] tb_bytes Raw transport block bytes.
  /// \param[in] cfg Encoding configuration.
  /// \param[in] d_re_offsets Device pointer to one-port linear RE offsets.
  /// \param[out] d_grid_bf16 Device pointer to BF16 IQ grid.
  /// \param[in] symbol_offset First encoded symbol to map.
  /// \param[in] nof_re Number of REs to map.
  /// \param[in] nof_grid_re_per_port Number of REs in one full port grid.
  /// \param[in] weights Precoding matrix, including the modulation and power scaling.
  /// \return Number of output symbols in the full encoded TB.
  virtual unsigned encode_to_device_grid_precoded(span<const uint8_t>              tb_bytes,
                                                  const config&                    cfg,
                                                  const uint32_t*                  d_re_offsets,
                                                  uint16_t*                        d_grid_bf16,
                                                  unsigned                         symbol_offset,
                                                  unsigned                         nof_re,
                                                  unsigned                         nof_grid_re_per_port,
                                                  const pdsch_precoding_weights_t& weights) = 0;

  /// \brief Get modulated symbols from GPU as ci8_t (quantized).
  ///
  /// Copies symbols from GPU to host buffer with float->int8 conversion.
  /// Call after encode().
  ///
  /// \param[out] symbols Output buffer for ci8_t symbols.
  /// \param[in]  offset  Starting symbol offset.
  /// \param[in]  count   Number of symbols to copy.
  /// \return False if the symbols are not known to be complete, for example because the wait for the encode timed
  /// out. The content of \c symbols is then unspecified.
  virtual bool get_symbols(span<ci8_t> symbols, unsigned offset, unsigned count) = 0;

  /// \brief Returns a direct read-only view of the pinned host symbol staging buffer without an extra host copy.
  ///
  /// The returned view stays valid until the next \ref encode call on this encoder instance. Backends without a
  /// contiguous pinned host staging buffer return an empty span, and callers fall back to \ref get_symbols.
  virtual span<const ci8_t> get_pinned_symbols_view(unsigned offset, unsigned count)
  {
    (void)offset;
    (void)count;
    return {};
  }

  /// \brief Get modulated symbols from GPU as cf_t (float).
  ///
  /// Copies symbols from GPU to host buffer without conversion.
  /// Call after encode().
  ///
  /// \param[out] symbols Output buffer for cf_t symbols.
  /// \param[in]  offset  Starting symbol offset.
  /// \param[in]  count   Number of symbols to copy.
  virtual void get_symbols_float(span<cf_t> symbols, unsigned offset, unsigned count) = 0;

  /// \brief Get device pointer to symbols for GPU-resident downstream processing.
  /// \return Device pointer to modulated symbols in the backend-native complex-float layout.
  virtual void* get_device_symbols() const = 0;

  /// \brief Get device pointer to INT8 symbols for GPU-resident downstream processing.
  ///
  /// The fast PDSCH encoder path produces interleaved INT8 IQ symbols, i.e. two
  /// int8 values per modulation symbol. This is the symbol layout consumed by the
  /// host PDSCH resource-grid mapper.
  ///
  /// \return Device pointer to interleaved INT8 IQ symbols.
  virtual const int8_t* get_device_symbols_int8() const = 0;

  /// \brief Enables or disables the eager full-symbol device-to-host copy after encode.
  ///
  /// GPU-resident downstream consumers should disable this copy before calling
  /// \ref encode. Host consumers can leave it enabled so the transfer overlaps
  /// subsequent CPU work.
  virtual void set_defer_symbol_download(bool defer) = 0;

  /// \brief Get the backend execution context used by the previous encode call.
  ///
  /// The return type is intentionally opaque to keep backend runtime types out
  /// of this interface.
  virtual void* get_execution_context() const = 0;

  /// \brief Synchronize the previous encode call and collect pending timing.
  virtual void synchronize() = 0;

  /// \brief Get number of symbols from last encode call.
  virtual unsigned get_num_symbols() const = 0;

  /// \brief Get timing stats from the previous completed encode call.
  virtual const timing_stats& get_last_timing_stats() const = 0;

  /// \brief Check if GPU is available.
  virtual bool is_gpu_available() const = 0;

  /// \brief Tells, without waiting, whether the encoder can use the GPU.
  ///
  /// False while the work of a GPU wait that timed out is still pending, in this encoder or in the encoders sharing its
  /// quarantine.
  virtual bool is_gpu_usable() = 0;

  /// \brief Waits, for at most the GPU wait timeout, for an event recorded on the execution context.
  ///
  /// A timeout takes the encoder off the GPU like a timeout of its own waits. \c stage names the wait for the log.
  /// \return True if the event completed.
  virtual bool wait_for_recorded_work(void* event, const char* stage) = 0;
};

/// \brief Create GPU-accelerated PDSCH TB encoder using CUDA.
/// \param[in] gpu_wait_quarantine Quarantine shared with the other encoders, or nullptr for an own one.
/// \return Unique pointer to TB encoder, or nullptr if GPU not available.
std::unique_ptr<pdsch_tb_encoder_gpu>
create_pdsch_tb_encoder_cuda(std::shared_ptr<cuda_gpu_wait_quarantine> gpu_wait_quarantine = nullptr);

/// \brief Check if GPU PDSCH TB encoding is available.
bool is_pdsch_tb_encoder_gpu_available();

} // namespace ocudu
