// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/phy/upper/channel_processors/pucch/pucch_uci_message.h"
#include "ocudu/phy/upper/channel_processors/uci/uci_decoder.h"
#include "ocudu/phy/upper/log_likelihood_ratio.h"
#include "ocudu/ran/uci/uci_part2_size_description.h"

namespace ocudu {

/// \brief Decodes the UCI payload of a PUCCH Format 2, 3 or 4 codeword into \p message.
///
/// \p llr holds the descrambled soft bits of the whole codeword. Without CSI Part 2 the payload is decoded in one
/// piece. Otherwise the codeword is split as per TS 38.212 Table 6.3.1.4.1-1, CSI Part 1 is decoded first and the CSI
/// Part 2 size follows from it.
/// \return The decoding status.
uci_status pucch_decode_uci_payload(uci_decoder&                      decoder,
                                    pucch_uci_message&                message,
                                    span<const log_likelihood_ratio>  llr,
                                    float                             max_code_rate,
                                    const uci_decoder::configuration& decoder_config,
                                    const uci_part2_size_description& csi_part2_size);

/// Computes the number of soft bits assigned to UCI Part 1 as per TS 38.212 Table 6.3.1.4.1-1.
unsigned pucch_get_nof_uci_part1_softbits(unsigned nof_bits_part1,
                                          unsigned nof_softbits,
                                          float    max_code_rate,
                                          unsigned mod_order);

} // namespace ocudu
