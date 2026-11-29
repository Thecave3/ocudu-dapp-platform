// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.
#pragma once

#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/pusch/pusch_constants.h"
#include "ocudu/ran/resource_block.h"
#include "ocudu/ran/sch/modulation_scheme.h"
#include "ocudu/ran/sch/sch_constants.h"
#include "ocudu/ran/sch/sch_segmentation.h"
#include "ocudu/ran/sch/tbs_calculator.h"
#include <algorithm>
#include <cstddef>
#include <optional>

namespace ocudu {

/// Construction-time storage limits, not a per-grant algorithm selection.
/// No CUDA dependency: geometry and overflow rejection can be tested without a device.
struct pusch_decoder_capacity {
  unsigned codeword_llrs;
  unsigned codeblocks;
  unsigned tb_bytes;

  constexpr bool accepts(std::size_t nof_cbs, std::size_t nof_llrs, std::size_t output_bytes = 0) const
  {
    return nof_cbs > 0 && nof_cbs <= codeblocks && nof_llrs > 0 && nof_llrs <= codeword_llrs &&
           output_bytes <= tb_bytes;
  }
};

/// \brief Returns the storage limits of a PUSCH decoder for a cell.
///
/// The codeword holds at most the configured PRBs x pusch_constants::MAX_NRE_PER_RB data REs x layers, each carrying
/// the bits of the highest modulation of the PUSCH MCS table. The transport block is at most the TBS of TS 38.214,
/// Section 6.1.4.2 for all the PRBs and layers at the highest code rate of the PUSCH MCS tables, 948/1024. It is
/// segmented as per TS 38.212, Section 5.2.2, on the base graph that gives more codeblocks: BG1, or BG2 at a code rate
/// of 1/4 or lower or for payloads of up to 3824 bits (TS 38.212, Section 6.2.2). Changing MCS, BG, lifting size, RV or
/// grant width within this envelope never grows the buffers.
///
/// \param[in] nof_prb        Number of PRBs of the uplink carrier.
/// \param[in] nof_layers     Maximum number of PUSCH layers.
/// \param[in] max_modulation Highest modulation of the PUSCH MCS table of the cell.
/// \return The storage limits, or \c std::nullopt if the dimensions are invalid.
inline std::optional<pusch_decoder_capacity>
make_pusch_decoder_capacity(unsigned          nof_prb,
                            unsigned          nof_layers,
                            modulation_scheme max_modulation = modulation_scheme::QAM256)
{
  unsigned qm = get_bits_per_symbol(max_modulation);
  if (nof_prb == 0 || nof_prb > MAX_NOF_PRBS || nof_layers == 0 || nof_layers > pusch_constants::MAX_NOF_LAYERS ||
      qm == 0 || qm > pusch_constants::MAX_MODULATION_ORDER) {
    return std::nullopt;
  }

  unsigned codeword_bits = pusch_constants::get_codeword_max_symbols(nof_prb, nof_layers) * qm;

  // A full slot with a single DM-RS symbol reaches the 156 REs per PRB that the TBS calculation counts at most.
  auto max_tbs = [&](float target_code_rate) {
    return tbs_calculator_calculate({.nof_symb_sh      = MAX_NSYMB_PER_SLOT,
                                     .nof_dmrs_prb     = static_cast<unsigned>(NOF_SUBCARRIERS_PER_RB),
                                     .nof_oh_prb       = 0,
                                     .mcs_descr        = {max_modulation, target_code_rate},
                                     .nof_layers       = nof_layers,
                                     .tb_scaling_field = 0,
                                     .n_prb            = nof_prb})
        .to_bits();
  };
  units::bits tbs_bg1 = max_tbs(948.0F);
  units::bits tbs_bg2 = max_tbs(256.0F);
  // BG2 also takes payloads of up to 3824 bits at code rates of up to 0.67.
  units::bits tbs_small = std::min(tbs_bg1, units::bits(3824));
  unsigned    cbs       = std::max({compute_nof_codeblocks(tbs_bg1, ldpc_base_graph_type::BG1),
                                    compute_nof_codeblocks(tbs_bg2, ldpc_base_graph_type::BG2),
                                    compute_nof_codeblocks(tbs_small, ldpc_base_graph_type::BG2)});
  if (cbs == 0 || cbs > MAX_NOF_SEGMENTS) {
    return std::nullopt;
  }

  unsigned tbs = std::max(tbs_bg1, tbs_bg2).value();
  return pusch_decoder_capacity{codeword_bits, cbs, (tbs + 24 + 7) / 8};
}

} // namespace ocudu
