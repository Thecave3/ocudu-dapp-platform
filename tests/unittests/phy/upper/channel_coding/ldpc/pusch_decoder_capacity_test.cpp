// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.
#include "pusch_decoder_capacity.h"
#include "ocudu/ran/pusch/pusch_mcs.h"
#include "ocudu/ran/sch/ldpc_base_graph.h"
#include <gtest/gtest.h>
#include <limits>

using namespace ocudu;

namespace {

/// Highest modulation of a PUSCH MCS table.
modulation_scheme max_modulation_of(pusch_mcs_table table)
{
  return (table == pusch_mcs_table::qam256) ? modulation_scheme::QAM256 : modulation_scheme::QAM64;
}

} // namespace

TEST(pusch_decoder_capacity, configured_geometry_not_independent_maximum_cross_product)
{
  auto small = make_pusch_decoder_capacity(4, 1);
  ASSERT_TRUE(small.has_value());
  EXPECT_EQ(small->codeword_llrs, 4U * 164U * 8U);
  EXPECT_EQ(small->codeblocks, 1U);

  auto sector = make_pusch_decoder_capacity(51, 1);
  ASSERT_TRUE(sector.has_value());
  EXPECT_EQ(sector->codeword_llrs, 66912U);
  EXPECT_LT(sector->codeblocks, 18U);

  auto largest = make_pusch_decoder_capacity(MAX_NOF_PRBS, 4);
  ASSERT_TRUE(largest.has_value());
  EXPECT_EQ(largest->codeword_llrs, MAX_NOF_PRBS * 164U * 4U * 8U);
  EXPECT_LE(largest->codeblocks, MAX_NOF_SEGMENTS);
}

TEST(pusch_decoder_capacity, codeblocks_follow_the_cell_modulation)
{
  // 100 MHz at 30 kHz, 4 layers: the 64-QAM table needs less than a third of the codeblocks of the standard maximum.
  auto qam64 = make_pusch_decoder_capacity(273, 4, modulation_scheme::QAM64);
  ASSERT_TRUE(qam64.has_value());
  EXPECT_LE(qam64->codeblocks, 120U);
  EXPECT_EQ(qam64->codeword_llrs, 273U * 164U * 4U * 6U);

  auto qam256 = make_pusch_decoder_capacity(273, 4, modulation_scheme::QAM256);
  ASSERT_TRUE(qam256.has_value());
  EXPECT_GT(qam256->codeblocks, qam64->codeblocks);
  EXPECT_LT(qam256->codeblocks, MAX_NOF_SEGMENTS / 2);
  EXPECT_GT(qam256->tb_bytes, qam64->tb_bytes);

  auto one_layer = make_pusch_decoder_capacity(273, 1, modulation_scheme::QAM256);
  ASSERT_TRUE(one_layer.has_value());
  EXPECT_LT(one_layer->codeblocks, qam256->codeblocks);
}

TEST(pusch_decoder_capacity, invalid_dimensions_reject_before_multiplication)
{
  for (unsigned invalid : {0U, static_cast<unsigned>(MAX_NOF_PRBS + 1), std::numeric_limits<unsigned>::max()}) {
    EXPECT_FALSE(make_pusch_decoder_capacity(invalid, 1));
  }
  for (unsigned invalid : {0U, 5U, std::numeric_limits<unsigned>::max()}) {
    EXPECT_FALSE(make_pusch_decoder_capacity(51, invalid));
  }
}

TEST(pusch_decoder_capacity, every_schedulable_transport_block_fits)
{
  for (pusch_mcs_table table : {pusch_mcs_table::qam64, pusch_mcs_table::qam256, pusch_mcs_table::qam64LowSe}) {
    for (unsigned cell_prb : {1U, 4U, 24U, 51U, 106U, 273U, static_cast<unsigned>(MAX_NOF_PRBS)}) {
      for (unsigned cell_layers = 1; cell_layers <= pusch_constants::MAX_NOF_LAYERS; ++cell_layers) {
        auto capacity = make_pusch_decoder_capacity(cell_prb, cell_layers, max_modulation_of(table));
        ASSERT_TRUE(capacity);
        for (unsigned prb = 1; prb <= cell_prb; ++prb) {
          for (unsigned mcs = 0; mcs != 29; ++mcs) {
            sch_mcs_description mcs_descr = pusch_mcs_get_config(table, mcs, false, false);
            if (mcs_descr.target_code_rate == 0.0F) {
              continue;
            }
            unsigned qm = get_bits_per_symbol(mcs_descr.modulation);
            for (unsigned nof_symb = 1; nof_symb <= MAX_NSYMB_PER_SLOT; ++nof_symb) {
              for (unsigned nof_dmrs_prb : {6U, 12U, 24U}) {
                if (nof_dmrs_prb >= nof_symb * NOF_SUBCARRIERS_PER_RB) {
                  continue;
                }
                units::bits tbs = tbs_calculator_calculate({.nof_symb_sh      = nof_symb,
                                                            .nof_dmrs_prb     = nof_dmrs_prb,
                                                            .nof_oh_prb       = 0,
                                                            .mcs_descr        = mcs_descr,
                                                            .nof_layers       = cell_layers,
                                                            .tb_scaling_field = 0,
                                                            .n_prb            = prb})
                                      .to_bits();
                if (tbs.value() == 0) {
                  continue;
                }
                ldpc_base_graph_type bg = get_ldpc_base_graph(mcs_descr.get_normalised_target_code_rate(), tbs);
                unsigned nof_llrs       = prb * (nof_symb * NOF_SUBCARRIERS_PER_RB - nof_dmrs_prb) * qm * cell_layers;
                ASSERT_LE(compute_nof_codeblocks(tbs, bg), capacity->codeblocks)
                    << "table " << static_cast<unsigned>(table) << ", cell " << cell_prb << " PRB x " << cell_layers
                    << " layers, grant " << prb << " PRB, MCS " << mcs << ", " << nof_symb << " symbols, TBS "
                    << tbs.value();
                ASSERT_LE(nof_llrs, capacity->codeword_llrs);
                ASSERT_LE(tbs.value() / 8 + 3, capacity->tb_bytes);
              }
            }
          }
        }
      }
    }
  }
}

TEST(pusch_decoder_capacity, out_of_capacity_totals_reject)
{
  auto capacity = *make_pusch_decoder_capacity(51, 1);
  EXPECT_TRUE(capacity.accepts(capacity.codeblocks, capacity.codeword_llrs, capacity.tb_bytes));
  EXPECT_FALSE(capacity.accepts(0, 100));
  EXPECT_FALSE(capacity.accepts(1, 0));
  EXPECT_FALSE(capacity.accepts(capacity.codeblocks + 1, 100));
  EXPECT_FALSE(capacity.accepts(1, capacity.codeword_llrs + 1));
  EXPECT_FALSE(capacity.accepts(1, 100, capacity.tb_bytes + 1));
  EXPECT_FALSE(capacity.accepts(1, std::numeric_limits<std::size_t>::max()));
  EXPECT_FALSE(capacity.accepts(1, 100, std::numeric_limits<std::size_t>::max()));
}
