// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Inline receiver of the accelerated PUSCH demodulator served by a resident Class-A dApp.

#pragma once

#include "ocudu/phy/upper/channel_processors/pusch/pusch_inline_receiver.h"
#include "ocudu/phy/upper/dapp/pusch_resident_dapp.h"
#include <memory>

namespace ocudu {

/// \brief Serves the inline receiver of the accelerated PUSCH demodulator with a resident Class-A dApp.
///
/// For every grant, it routes the UE to its dApp instance and, according to the mode of the instance, lets it replace
/// the channel estimation, the equalization or the whole receiver. The demodulator completes the replaced part:
/// equalization after a dApp channel estimate, soft demodulation after a dApp equalizer, and descrambling after a dApp
/// receiver. A failed replacement falls back to the conventional demodulation, unless the dApp may still be writing the
/// buffers, in which case the grant is discarded.
class pusch_dapp_inline_receiver : public pusch_inline_receiver
{
public:
  /// Creates the inline receiver of a resident dApp.
  explicit pusch_dapp_inline_receiver(std::shared_ptr<pusch_resident_dapp> dapp_);

  // See interface for documentation.
  bool bind(void* stream, void* metrics_context) override;

  // See interface for documentation.
  bool begin_grant() override { return dapp->begin_grant(); }

  // See interface for documentation.
  pusch_inline_receiver_result process(const pusch_inline_receiver_buffers&    buffers,
                                       const pusch_demodulator::configuration& config,
                                       const pusch_inline_receiver_grant&      grant,
                                       pusch_inline_receiver_services&         services) override;

  // See interface for documentation.
  bool enqueue_metrics(const float* post_eq_noise,
                       const void*  equalized,
                       unsigned     nof_values,
                       unsigned     modulation_bits,
                       void*        stream) override;

  // See interface for documentation.
  float get_post_eq_sinr_dB() const override;

  // See interface for documentation.
  void on_completion(void* completion_token) override { dapp->on_completion(completion_token); }

  // See interface for documentation.
  resident_softbit_buffer get_softbits(const resident_softbit_buffer& current) const override
  {
    return dapp->receiver_softbits(current);
  }

  // See interface for documentation.
  void on_consumers_returned() override { dapp->receiver_consumers_returned(); }

  // See interface for documentation.
  void on_device_completion(unsigned completion_slot) override { dapp->observe_inline_completion(completion_slot); }

  // See interface for documentation.
  void enable_diagnostic_timing(bool enabled) override { dapp->enable_diagnostic_timing(enabled); }

  // See interface for documentation.
  inline_receiver_diagnostic_timing get_diagnostic_timing(unsigned completion_slot) const override
  {
    return dapp->diagnostic_timing(completion_slot);
  }

private:
  /// Resident dApp.
  std::shared_ptr<pusch_resident_dapp> dapp;
  /// Accelerated PUSCH context into which the metrics are reduced.
  void* metrics_context = nullptr;
};

} // namespace ocudu
