// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Inline receiver extension point of the accelerated PUSCH demodulator.
///
/// An inline receiver runs on the device buffers of a grant, on the demodulator stream, before the conventional
/// accelerated demodulation. It can replace the channel estimation, the equalization or the whole receiver, using the
/// demodulator services to complete the LLRs. The demodulator owns the buffers and the stream; the receiver never
/// allocates or synchronizes on the slot path.

#pragma once

#include "ocudu/phy/upper/acceleration/phy_acceleration.h"
#include "ocudu/phy/upper/channel_processors/pusch/pusch_demodulator.h"
#include <array>
#include <cstdint>

namespace ocudu {

/// Device buffers of a PUSCH grant at the inline receiver boundary of the accelerated demodulator.
struct pusch_inline_receiver_buffers {
  /// Resource grid, one CBF16 word per resource element.
  const void* grid_cbf16{};
  /// Grid offsets of the data resource elements.
  const uint32_t* data_re_indices{};
  /// Equalized symbols, CF32, resource element major and layer minor. Null if the receiver must not write them.
  void* equalized_cf32{};
  /// Post-equalization noise variances, one per equalized symbol.
  void* post_eq_noise_f32{};
  /// Descrambled LLRs, FP16.
  void* llrs_f16{};
  /// Number of receive ports in the grid.
  uint32_t nof_grid_ports{};
  /// Number of OFDM symbols in the grid.
  uint32_t nof_grid_symbols{};
  /// Number of subcarriers in the grid.
  uint32_t nof_grid_subcarriers{};
  /// Number of data resource elements.
  uint32_t nof_data_re{};
  /// Device ordinal.
  uint32_t device_ordinal{};
  /// Completion slot of the demodulator buffers used by this grant.
  uint32_t completion_slot{};
  /// Demodulator stream.
  uint64_t execution_stream{};
  /// Complete codeword of the grant, as the resident decoder consumes it. Required only by completion-aware receivers.
  resident_softbit_buffer codeword{};
  /// Every stream that may consume the buffers of this grant.
  std::array<void*, 3> consumer_streams{};
};

/// Demodulator operations available to an inline receiver for the current grant, enqueued on the demodulator stream.
class pusch_inline_receiver_services
{
public:
  /// Default destructor.
  virtual ~pusch_inline_receiver_services() = default;

  /// \brief Soft-demodulates the equalized symbols with their post-equalization noise variances into the LLRs, and
  /// reverts the data scrambling.
  /// \return True if the work was enqueued.
  virtual bool demodulate_equalized() = 0;

  /// \brief Reverts the data scrambling of the LLRs in place.
  /// \return True if the work was enqueued.
  virtual bool descramble_llrs() = 0;

  /// Queues the optional constellation capture of the equalized symbols.
  virtual void capture_equalized_symbols() = 0;

  /// Invalidates any constellation capture of this grant, for example because its receiver did not complete.
  virtual void discard_captured_symbols() = 0;
};

/// Grant parameters of an inline receiver invocation that are not part of the demodulator configuration.
struct pusch_inline_receiver_grant {
  /// Pilot-only channel state information was requested for every grant.
  bool common_pilot_csi_requested = false;
  /// The grant supports the pilot-only channel state information.
  bool common_pilot_csi_admitted = false;
  /// The constellation of the grant is being captured.
  bool capture_requested = false;
};

/// Outcome of an inline receiver for a grant.
struct pusch_inline_receiver_result {
  /// The receiver produced the complete, descrambled LLRs: the conventional demodulation does not run.
  bool replaced = false;
  /// \brief The input of the grant must be discarded.
  ///
  /// The receiver may have left work in flight on the buffers, so the conventional demodulation must not overwrite
  /// them either. The demodulator drains its streams and discards the transport block.
  bool discard = false;
  /// The post-equalization noise variances are valid.
  bool post_eq_noise_valid = false;
  /// The equalized symbols are valid.
  bool equalized_symbols_valid = false;
};

/// Inline receiver of the accelerated PUSCH demodulator.
class pusch_inline_receiver
{
public:
  /// Default destructor.
  virtual ~pusch_inline_receiver() = default;

  /// \brief Binds the receiver to the demodulator, once, before the first grant and off the slot path.
  /// \param[in] stream          Demodulator stream.
  /// \param[in] metrics_context Accelerated demodulation context that reduces the receiver metrics.
  /// \return True if the receiver can serve the demodulator.
  virtual bool bind(void* stream, void* metrics_context) = 0;

  /// \brief Admits a new grant.
  /// \return False if the storage of a previous grant is still in use: the grant must then be discarded.
  virtual bool begin_grant() = 0;

  /// \brief Runs the receiver on a grant, before the conventional demodulation.
  ///
  /// It is called for every grant; the receiver decides whether it serves the grant.
  virtual pusch_inline_receiver_result process(const pusch_inline_receiver_buffers&    buffers,
                                               const pusch_demodulator::configuration& config,
                                               const pusch_inline_receiver_grant&      grant,
                                               pusch_inline_receiver_services&         services) = 0;

  /// \brief Enqueues the reduction of the metrics of a replaced grant: the post-equalization SINR from the noise
  /// variances and the EVM of the equalized symbols, into the metrics context.
  /// \param[in] post_eq_noise    Post-equalization noise variances, or null if not valid.
  /// \param[in] equalized        Equalized symbols, or null if not valid.
  /// \param[in] nof_values       Number of noise variances and equalized symbols.
  /// \param[in] modulation_bits  Bits per symbol of the data modulation.
  /// \param[in] stream           Demodulator stream.
  /// \return True if the reduction was enqueued.
  virtual bool enqueue_metrics(const float* post_eq_noise,
                               const void*  equalized,
                               unsigned     nof_values,
                               unsigned     modulation_bits,
                               void*        stream) = 0;

  /// \brief Gets the post-equalization SINR of the last replaced grant, once its metrics reduction completed.
  /// \return The SINR in dB, or NaN if not available.
  virtual float get_post_eq_sinr_dB() const = 0;

  /// \brief Notifies the completion token of the grant, or null if there is none.
  virtual void on_completion(void* completion_token) = 0;

  /// Returns the codeword the resident decoder consumes, given the one the demodulator produced.
  virtual resident_softbit_buffer get_softbits(const resident_softbit_buffer& current) const { return current; }

  /// Notifies that the consumers of the grant buffers returned.
  virtual void on_consumers_returned() {}

  /// Notifies that the grant in the given completion slot completed on the device.
  virtual void on_device_completion(unsigned completion_slot) { (void)completion_slot; }

  /// Enables the diagnostic timing of the receiver stages. It must be configured before concurrent processing starts.
  virtual void enable_diagnostic_timing(bool enabled) { (void)enabled; }

  /// Gets the diagnostic timing tokens of a completion slot.
  virtual inline_receiver_diagnostic_timing get_diagnostic_timing(unsigned completion_slot) const
  {
    (void)completion_slot;
    return {};
  }
};

} // namespace ocudu
