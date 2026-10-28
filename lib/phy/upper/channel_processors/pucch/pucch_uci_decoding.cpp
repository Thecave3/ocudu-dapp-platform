// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/phy/upper/channel_processors/pucch/pucch_uci_decoding.h"
#include "ocudu/ocuduvec/copy.h"
#include "ocudu/ran/uci/uci_info.h"
#include "ocudu/ran/uci/uci_part2_size_calculator.h"
#include "ocudu/support/ocudu_assert.h"
#include <array>
#include <cmath>

using namespace ocudu;

/// Compute the number of soft bits assigned to UCI Part 1 as per TS38.212 Table 6.3.1.4.1-1.
unsigned ocudu::pucch_get_nof_uci_part1_softbits(unsigned nof_bits_part1,
                                                 unsigned nof_softbits,
                                                 float    max_code_rate,
                                                 unsigned mod_order)
{
  ocudu_assert(nof_bits_part1 != 0, "The number of bits of UCI Part 1 cannot be zero.");
  ocudu_assert(nof_softbits != 0, "The total number of softbits of UCI payload cannot be zero.");
  ocudu_assert(max_code_rate > 0.0F, "The maximum code rate cannot be zero.");
  ocudu_assert(mod_order != 0, "The modulation order cannot be zero.");

  // Get the number of bits for UCI Part 1 after codeblock segmentation and CRC attachment.
  unsigned nof_bits_part1_with_crc = nof_bits_part1 + get_uci_nof_crc_bits(nof_bits_part1, nof_softbits);

  // Get the number of rate matched output bits for UCI Part 1.
  unsigned result =
      std::ceil(static_cast<float>(nof_bits_part1_with_crc) / max_code_rate / static_cast<float>(mod_order)) *
      mod_order;

  return std::min(result, nof_softbits);
}

/// Decode UCI payloads containing CSI Part 1 and CSI Part 2 reports.
uci_status ocudu::pucch_decode_uci_payload(uci_decoder&                      decoder,
                                           pucch_uci_message&                message,
                                           span<const log_likelihood_ratio>  llr,
                                           float                             max_code_rate,
                                           const uci_decoder::configuration& decoder_config,
                                           const uci_part2_size_description& csi_part2_size)
{
  // Directly decode the UCI payload if only one part is present.
  if (csi_part2_size.entries.empty()) {
    return decoder.decode(message.get_full_payload(), llr, decoder_config);
  }

  // Compute the UCI Part 1 size from the number of bits for SR, HARQ-ACK and CSI Part 1.
  unsigned nof_bits_uci_part1 = message.get_expected_nof_sr_bits() + message.get_expected_nof_harq_ack_bits() +
                                message.get_expected_nof_csi_part1_bits();

  // Calculate the number of rate matched output bits for UCI Part 1 according to TS38.212 Table 6.3.1.4.1-1.
  unsigned nof_softbits_uci_part1 = pucch_get_nof_uci_part1_softbits(
      nof_bits_uci_part1, llr.size(), max_code_rate, get_bits_per_symbol(decoder_config.modulation));

  // The UCI Part 2 rate matched output bits are the remaining after UCI Part 1.
  unsigned nof_softbits_uci_part2 = llr.size() - nof_softbits_uci_part1;

  // Decode first part. Skip second part if the first part was not decoded successfully or there are no soft bits for
  // Part 2.
  uci_status status = decoder.decode(
      message.get_full_payload().first(nof_bits_uci_part1), llr.first(nof_softbits_uci_part1), decoder_config);
  if ((status != uci_status::valid) || (nof_softbits_uci_part2 == 0)) {
    return status;
  }

  // The CSI Part 2 size depends on the decoded CSI Part 1.
  unsigned nof_bits_part2 =
      uci_part2_get_size(uci_payload_type(message.get_csi_part1_bits().begin(), message.get_csi_part1_bits().end()),
                         csi_part2_size)
          .value();

  message.set_expected_nof_csi_part2_bits(nof_bits_part2);
  if (nof_bits_part2 == 0) {
    return uci_status::valid;
  }

  if (nof_bits_part2 >= 3) {
    return decoder.decode(message.get_csi_part2_bits(), llr.last(nof_softbits_uci_part2), decoder_config);
  }

  // TS38.212 Section 6.3.1.1.3 requires CSI Part 2 bit sequences shorter than 3 bits to be zero-padded to length 3
  // before channel coding.
  std::array<uint8_t, 3> csi_part2_with_padding = {};
  status = decoder.decode(span<uint8_t>(csi_part2_with_padding), llr.last(nof_softbits_uci_part2), decoder_config);
  if (status == uci_status::valid) {
    ocuduvec::copy(message.get_csi_part2_bits(), span<const uint8_t>(csi_part2_with_padding).first(nof_bits_part2));
  }

  return status;
}
