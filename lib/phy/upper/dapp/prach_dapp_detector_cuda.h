// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include <cstdint>

namespace ocudu::dapp {

/// \brief PRACH symbols to gather from a CBF16 device PRACH buffer.
///
/// The (rx port, symbol) sequence starts at element first_offset + port * port_stride + symbol * symbol_stride of the
/// buffer, in 32-bit unsigned arithmetic.
struct prach_rx_symbol_gather_config {
  uint32_t nof_rx_ports{};
  uint32_t nof_symbols{};
  uint32_t sequence_length{};
  uint32_t first_offset{};
  uint32_t symbol_stride{};
  uint32_t port_stride{};
};

/// \brief Enqueues on \p stream the conversion of the PRACH symbols into CF32 [rx_port, symbol, subcarrier].
///
/// The energy of each (rx port, symbol) sequence, the sum of its squared magnitudes, is written to
/// \p device_energy[port * nof_symbols + symbol].
bool launch_prach_rx_symbol_gather(const void*                          device_buffer_cbf16,
                                   void*                                device_rx_symbols_cf32,
                                   float*                               device_energy,
                                   const prach_rx_symbol_gather_config& config,
                                   void*                                stream) noexcept;

} // namespace ocudu::dapp
