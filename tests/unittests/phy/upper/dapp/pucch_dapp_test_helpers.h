// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief OCUDU PUCCH processors, reception configurations and transmissions shared by the PUCCH dApp tests and the
/// adapter benchmark.

#pragma once

#include "ocudu/phy/generic_functions/generic_functions_factories.h"
#include "ocudu/phy/generic_functions/transform_precoding/transform_precoding_factories.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/support/time_alignment_estimator/time_alignment_estimator_factories.h"
#include "ocudu/phy/upper/channel_coding/channel_coding_factories.h"
#include "ocudu/phy/upper/channel_coding/short/short_block_encoder.h"
#include "ocudu/phy/upper/channel_processors/pucch/factories.h"
#include "ocudu/phy/upper/channel_processors/uci/factories.h"
#include "ocudu/phy/upper/pucch_formats3_4_helpers.h"
#include "ocudu/phy/upper/pucch_helper.h"
#include "ocudu/phy/upper/pucch_orthogonal_sequence.h"
#include "ocudu/phy/upper/sequence_generators/sequence_generator_factories.h"
#include "ocudu/phy/upper/signal_processors/channel_estimator/factories.h"
#include "ocudu/ran/pucch/pucch_constants.h"
#include "ocudu/support/math/math_utils.h"
#include "ocudu/support/transform_optional.h"
#include <cmath>
#include <complex>
#include <memory>
#include <random>
#include <variant>

namespace ocudu::pucch_dapp_test {

/// Subcarrier spacing and grid of the test receptions: 30 kHz, 52 PRBs.
constexpr unsigned numerology  = 1;
constexpr unsigned bwp_size_rb = 52;

/// UCI decoder factory of OCUDU's upper PHY.
inline std::shared_ptr<uci_decoder_factory> make_uci_decoder_factory()
{
  return create_uci_decoder_factory_generic(
      create_short_block_detector_factory_sw(), create_polar_factory_sw(), create_crc_calculator_factory_sw("auto"));
}

/// DFT factory: FFTW when available, the generic one otherwise.
inline std::shared_ptr<dft_processor_factory> make_dft_factory()
{
  auto dft = create_dft_processor_factory();
  return dft ? dft : create_dft_processor_factory_generic();
}

/// OCUDU's PUCCH processor factory, built as the upper PHY builds it.
inline std::shared_ptr<pucch_processor_factory> make_ocudu_pucch_processor_factory(unsigned nof_rx_ports)
{
  auto dft       = make_dft_factory();
  auto equalizer = create_channel_equalizer_generic_factory();
  auto prg       = create_pseudo_random_generator_sw_factory();
  auto lpg       = create_low_papr_sequence_generator_sw_factory();
  auto lpc       = create_low_papr_sequence_collection_sw_factory(lpg);
  auto precoder  = create_dft_transform_precoder_factory(dft, pucch_constants::f3::MAX_NOF_RBS + 1);
  auto demodulator =
      create_pucch_demodulator_factory_sw(equalizer, create_demodulation_mapper_factory(), prg, precoder);
  auto estimator = create_dmrs_pucch_estimator_factory_sw(
      prg, lpc, lpg, create_port_channel_estimator_factory_sw(create_time_alignment_estimator_dft_factory(dft)));
  auto                                          detector   = create_pucch_detector_factory_sw(lpc, prg, equalizer, dft);
  channel_estimate::channel_estimate_dimensions dimensions = {.nof_prb       = bwp_size_rb,
                                                              .nof_symbols   = MAX_NSYMB_PER_SLOT,
                                                              .nof_rx_ports  = nof_rx_ports,
                                                              .nof_tx_layers = pucch_constants::NOF_LAYERS};
  return create_pucch_processor_factory_sw(estimator, detector, demodulator, make_uci_decoder_factory(), dimensions);
}

inline std::unique_ptr<resource_grid> make_grid(unsigned nof_rx_ports)
{
  return create_resource_grid_factory()->create(nof_rx_ports, MAX_NSYMB_PER_SLOT, bwp_size_rb * NOF_SUBCARRIERS_PER_RB);
}

inline slot_point test_slot(unsigned slot_index = 7)
{
  return slot_point(numerology, slot_index);
}

inline static_vector<uint8_t, MAX_PORTS> port_list(unsigned nof_rx_ports)
{
  static_vector<uint8_t, MAX_PORTS> ports;
  for (unsigned port = 0; port != nof_rx_ports; ++port) {
    ports.push_back(port);
  }
  return ports;
}

inline pucch_processor::format0_configuration
format0(unsigned nof_rx_ports, unsigned nof_harq_ack, bool sr, bool hopping, unsigned initial_cyclic_shift = 3)
{
  return {.context              = std::nullopt,
          .slot                 = test_slot(),
          .slot_offset          = 0,
          .cp                   = cyclic_prefix::NORMAL,
          .bwp_size_rb          = bwp_size_rb,
          .bwp_start_rb         = 0,
          .starting_prb         = 2,
          .second_hop_prb       = hopping ? std::optional<unsigned>(40) : std::nullopt,
          .start_symbol_index   = 12,
          .nof_symbols          = 2,
          .initial_cyclic_shift = initial_cyclic_shift,
          .n_id                 = 101,
          .nof_harq_ack         = static_cast<uint16_t>(nof_harq_ack),
          .sr_opportunity       = sr,
          .ports                = port_list(nof_rx_ports)};
}

inline pucch_processor::format1_configuration format1(unsigned nof_rx_ports,
                                                      unsigned nof_harq_ack,
                                                      bool     hopping,
                                                      unsigned initial_cyclic_shift = 0,
                                                      unsigned time_domain_occ      = 0,
                                                      unsigned nof_symbols          = 14)
{
  return {.context              = std::nullopt,
          .slot                 = test_slot(),
          .slot_offset          = 0,
          .bwp_size_rb          = bwp_size_rb,
          .bwp_start_rb         = 0,
          .cp                   = cyclic_prefix::NORMAL,
          .starting_prb         = 1,
          .second_hop_prb       = hopping ? std::optional<unsigned>(50) : std::nullopt,
          .n_id                 = 1,
          .nof_harq_ack         = static_cast<uint16_t>(nof_harq_ack),
          .ports                = port_list(nof_rx_ports),
          .initial_cyclic_shift = initial_cyclic_shift,
          .nof_symbols          = nof_symbols,
          .start_symbol_index   = 14 - nof_symbols,
          .time_domain_occ      = time_domain_occ};
}

inline pucch_processor::format2_configuration
format2(unsigned nof_rx_ports, unsigned nof_prb, unsigned nof_harq_ack, unsigned nof_csi_part1, bool hopping)
{
  return {.context            = std::nullopt,
          .slot               = test_slot(),
          .slot_offset        = 0,
          .cp                 = cyclic_prefix::NORMAL,
          .ports              = port_list(nof_rx_ports),
          .bwp_size_rb        = bwp_size_rb,
          .bwp_start_rb       = 0,
          .prbs               = {4, 4 + nof_prb},
          .second_hop_prb     = hopping ? std::optional<unsigned>(30) : std::nullopt,
          .start_symbol_index = 12,
          .nof_symbols        = 2,
          .rnti               = 0x4601,
          .n_id               = 77,
          .n_id_0             = 33,
          .nof_harq_ack       = static_cast<uint16_t>(nof_harq_ack),
          .nof_sr             = 0,
          .nof_csi_part1      = nof_csi_part1,
          .csi_part2_size     = {},
          .max_code_rate      = pucch_constants::f2::MAX_CODE_RATE};
}

inline pucch_processor::format3_configuration format3(unsigned nof_rx_ports,
                                                      unsigned nof_prb,
                                                      unsigned nof_symbols,
                                                      unsigned nof_harq_ack,
                                                      unsigned nof_csi_part1,
                                                      bool     hopping,
                                                      bool     additional_dmrs,
                                                      bool     pi2_bpsk)
{
  return {.context            = std::nullopt,
          .slot               = test_slot(),
          .slot_offset        = 0,
          .cp                 = cyclic_prefix::NORMAL,
          .ports              = port_list(nof_rx_ports),
          .bwp_size_rb        = bwp_size_rb,
          .bwp_start_rb       = 0,
          .prbs               = {6, 6 + nof_prb},
          .second_hop_prb     = hopping ? std::optional<unsigned>(32) : std::nullopt,
          .start_symbol_index = 14 - nof_symbols,
          .nof_symbols        = nof_symbols,
          .rnti               = 0x4602,
          .n_id_hopping       = 12,
          .n_id_scrambling    = 500,
          .nof_harq_ack       = static_cast<uint16_t>(nof_harq_ack),
          .nof_sr             = 0,
          .nof_csi_part1      = nof_csi_part1,
          .csi_part2_size     = {},
          .additional_dmrs    = additional_dmrs,
          .pi2_bpsk           = pi2_bpsk,
          .max_code_rate      = pucch_constants::f3::MAX_CODE_RATE};
}

inline pucch_processor::format4_configuration format4(unsigned nof_rx_ports,
                                                      unsigned nof_symbols,
                                                      unsigned nof_harq_ack,
                                                      unsigned nof_csi_part1,
                                                      bool     hopping,
                                                      unsigned occ_length,
                                                      unsigned occ_index,
                                                      bool     pi2_bpsk)
{
  return {.context            = std::nullopt,
          .slot               = test_slot(),
          .slot_offset        = 0,
          .cp                 = cyclic_prefix::NORMAL,
          .ports              = port_list(nof_rx_ports),
          .bwp_size_rb        = bwp_size_rb,
          .bwp_start_rb       = 0,
          .starting_prb       = 9,
          .second_hop_prb     = hopping ? std::optional<unsigned>(44) : std::nullopt,
          .start_symbol_index = 14 - nof_symbols,
          .nof_symbols        = nof_symbols,
          .rnti               = 0x4603,
          .n_id_hopping       = 20,
          .n_id_scrambling    = 321,
          .nof_harq_ack       = static_cast<uint16_t>(nof_harq_ack),
          .nof_sr             = 0,
          .nof_csi_part1      = nof_csi_part1,
          .csi_part2_size     = {},
          .additional_dmrs    = false,
          .pi2_bpsk           = pi2_bpsk,
          .occ_index          = occ_index,
          .occ_length         = occ_length,
          .max_code_rate      = pucch_constants::f4::MAX_CODE_RATE};
}

/// Fills every port of \p grid with complex Gaussian noise of variance \p noise_var.
inline void fill_noise(resource_grid& grid, unsigned nof_rx_ports, float noise_var, std::mt19937& rng)
{
  std::normal_distribution<float> normal(0.0F, std::sqrt(noise_var / 2.0F));
  for (unsigned port = 0; port != nof_rx_ports; ++port) {
    for (unsigned symbol = 0; symbol != MAX_NSYMB_PER_SLOT; ++symbol) {
      span<cbf16_t> view = grid.get_writer().get_view(port, symbol);
      for (cbf16_t& value : view) {
        value = cbf16_t(cf_t(normal(rng), normal(rng)));
      }
    }
  }
}

/// \brief Adds a PUCCH Format 0 or Format 1 transmission of one UE to every port of \p grid.
///
/// Each port sees the transmission through an independent flat Rayleigh coefficient of unit average power. Format 0
/// sends the cyclic shift \p m_cs (TS 38.211 Section 6.3.2.3); format 1 sends the modulation symbol of \p bits with the
/// UE's time-domain OCC (Section 6.3.2.4).
class sequence_transmitter
{
public:
  sequence_transmitter() :
    helper(create_pseudo_random_generator_sw_factory()->create()),
    generator(create_low_papr_sequence_generator_sw_factory()->create())
  {
  }

  void add_format0(resource_grid&                                grid,
                   const pucch_processor::format0_configuration& config,
                   unsigned                                      m_cs,
                   float                                         amplitude,
                   std::mt19937&                                 rng)
  {
    const auto [u, v] = pucch_helper::compute_group_sequence(pucch_group_hopping::NEITHER, config.n_id);
    const auto gains  = channel(config.ports.size(), amplitude, rng);
    for (unsigned symbol = 0; symbol != config.nof_symbols; ++symbol) {
      const unsigned l   = config.start_symbol_index + symbol;
      const unsigned prb = (symbol != 0 && config.second_hop_prb) ? *config.second_hop_prb : config.starting_prb;
      const unsigned alpha =
          helper.get_alpha_index(config.slot, config.cp, config.n_id, l, config.initial_cyclic_shift, m_cs);
      std::array<cf_t, NOF_SUBCARRIERS_PER_RB> sequence;
      generator->generate(sequence, u, v, alpha, NOF_SUBCARRIERS_PER_RB);
      add(grid, config.ports.size(), l, (config.bwp_start_rb + prb) * NOF_SUBCARRIERS_PER_RB, sequence, gains, 1.0F);
    }
  }

  /// \p bits holds one (BPSK) or two (QPSK) bits; an SR-only transmission sends the single bit 0.
  void add_format1(resource_grid&                                grid,
                   const pucch_processor::format1_configuration& config,
                   span<const uint8_t>                           bits,
                   float                                         amplitude,
                   std::mt19937&                                 rng)
  {
    const unsigned u     = config.n_id % 30;
    const auto     gains = channel(config.ports.size(), amplitude, rng);
    // Modulation symbol as per TS 38.211 Sections 5.1.2 and 5.1.3.
    cf_t       d = bits.size() == 1 ? cf_t(1.0F - 2.0F * bits[0], 1.0F - 2.0F * bits[0]) * static_cast<float>(M_SQRT1_2)
                                    : cf_t(1.0F - 2.0F * bits[0], 1.0F - 2.0F * bits[1]) * static_cast<float>(M_SQRT1_2);
    const bool hopping = config.second_hop_prb.has_value();
    const unsigned n   = config.nof_symbols;
    // Symbols of each hop and their DM-RS (even offsets) and data split, as per TS 38.211 Table 6.3.2.4.1-1.
    const unsigned hop0 = hopping ? n / 2 : n;
    for (unsigned symbol = 0; symbol != n; ++symbol) {
      const bool     second = hopping && symbol >= hop0;
      const unsigned begin  = second ? hop0 : 0;
      const unsigned end    = second ? n : hop0;
      const bool     dmrs   = symbol % 2 == 0;
      // Length of the hop's OCC of this symbol type, and the symbol's index in it.
      unsigned length = 0;
      unsigned index  = 0;
      for (unsigned other = begin; other != end; ++other) {
        if ((other % 2 == 0) == dmrs) {
          index += other < symbol ? 1 : 0;
          ++length;
        }
      }
      const cf_t     w = occ.get_sequence_value(length, config.time_domain_occ, index);
      const unsigned l = config.start_symbol_index + symbol;
      const unsigned alpha =
          helper.get_alpha_index(config.slot, config.cp, config.n_id, l, config.initial_cyclic_shift, 0);
      std::array<cf_t, NOF_SUBCARRIERS_PER_RB> sequence;
      generator->generate(sequence, u, 0, alpha, NOF_SUBCARRIERS_PER_RB);
      const unsigned prb = second ? *config.second_hop_prb : config.starting_prb;
      add(grid,
          config.ports.size(),
          l,
          (config.bwp_start_rb + prb) * NOF_SUBCARRIERS_PER_RB,
          sequence,
          gains,
          dmrs ? w : w * d);
    }
  }

  /// Independent flat Rayleigh coefficients of average power \p amplitude squared, one per port.
  static std::array<cf_t, MAX_PORTS> channel(unsigned nof_ports, float amplitude, std::mt19937& rng)
  {
    std::normal_distribution<float> normal(0.0F, static_cast<float>(M_SQRT1_2));
    std::array<cf_t, MAX_PORTS>     gains{};
    for (unsigned port = 0; port != nof_ports; ++port) {
      gains[port] = amplitude * cf_t(normal(rng), normal(rng));
    }
    return gains;
  }

  static void add(resource_grid&                     grid,
                  unsigned                           nof_ports,
                  unsigned                           symbol,
                  unsigned                           first_subcarrier,
                  span<const cf_t>                   sequence,
                  const std::array<cf_t, MAX_PORTS>& gains,
                  cf_t                               factor)
  {
    for (unsigned port = 0; port != nof_ports; ++port) {
      span<cbf16_t> view = grid.get_writer().get_view(port, symbol).subspan(first_subcarrier, sequence.size());
      for (unsigned k = 0; k != sequence.size(); ++k) {
        view[k] = cbf16_t(to_cf(view[k]) + gains[port] * factor * sequence[k]);
      }
    }
  }

private:
  pucch_helper                                 helper;
  std::unique_ptr<low_papr_sequence_generator> generator;
  pucch_orthogonal_sequence_format1            occ;
};

/// \brief Adds a PUCCH Format 2, 3 or 4 transmission of a UCI payload of at most 11 bits to every port of \p grid.
///
/// The payload is block coded and rate matched (TS 38.212 Sections 5.3.3 and 5.4.3), scrambled, modulated, spread
/// (format 4) and transform precoded (formats 3 and 4) as per TS 38.211 Sections 6.3.2.5 and 6.3.2.6, and sent with its
/// DM-RS (Sections 6.4.1.3.2 and 6.4.1.3.3) through a flat Rayleigh channel per port.
class coded_transmitter
{
public:
  coded_transmitter() :
    helper(create_pseudo_random_generator_sw_factory()->create()),
    prg(create_pseudo_random_generator_sw_factory()->create()),
    generator(create_low_papr_sequence_generator_sw_factory()->create())
  {
  }

  void add(resource_grid&                                grid,
           const pucch_processor::format2_configuration& config,
           span<const uint8_t>                           payload,
           float                                         amplitude,
           std::mt19937&                                 rng)
  {
    const unsigned    nof_prb  = config.prbs.length();
    const unsigned    nof_bits = 16 * nof_prb * config.nof_symbols;
    std::vector<cf_t> data     = modulate(payload, nof_bits, config.rnti * pow2(15) + config.n_id, false);
    const auto        gains    = sequence_transmitter::channel(config.ports.size(), amplitude, rng);
    unsigned          next     = 0;
    for (unsigned symbol = 0; symbol != config.nof_symbols; ++symbol) {
      const unsigned l = config.start_symbol_index + symbol;
      const unsigned prb =
          config.bwp_start_rb + ((symbol != 0 && config.second_hop_prb) ? *config.second_hop_prb : config.prbs.start());
      // DM-RS sequence as per TS 38.211 Section 6.4.1.3.2.1.
      const uint64_t n_id = config.n_id_0;
      const uint64_t c_init =
          ((get_nsymb_per_slot(config.cp) * static_cast<uint64_t>(config.slot.slot_index()) + l + 1) * (2 * n_id + 1) *
               pow2(17) +
           2 * n_id) %
          pow2(31);
      std::vector<cf_t> dmrs(4 * nof_prb);
      prg->init(static_cast<unsigned>(c_init));
      prg->advance(prb * 4 * 2);
      prg->generate(dmrs, M_SQRT1_2);
      std::vector<cf_t> symbols(12 * nof_prb);
      for (unsigned k = 0, i_dmrs = 0; k != symbols.size(); ++k) {
        symbols[k] = (k % 3 == 1) ? dmrs[i_dmrs++] : data[next++];
      }
      sequence_transmitter::add(grid, config.ports.size(), l, prb * NOF_SUBCARRIERS_PER_RB, symbols, gains, 1.0F);
    }
  }

  void add(resource_grid&                                grid,
           const pucch_processor::format3_configuration& config,
           span<const uint8_t>                           payload,
           float                                         amplitude,
           std::mt19937&                                 rng)
  {
    add_formats3_4(grid,
                   config.slot,
                   config.cp,
                   config.ports.size(),
                   config.bwp_start_rb + config.prbs.start(),
                   transform_optional(config.second_hop_prb, std::plus(), config.bwp_start_rb),
                   config.prbs.length(),
                   config.start_symbol_index,
                   config.nof_symbols,
                   config.additional_dmrs,
                   config.pi2_bpsk,
                   config.n_id_hopping,
                   config.rnti * pow2(15) + config.n_id_scrambling,
                   1,
                   0,
                   payload,
                   amplitude,
                   rng);
  }

  void add(resource_grid&                                grid,
           const pucch_processor::format4_configuration& config,
           span<const uint8_t>                           payload,
           float                                         amplitude,
           std::mt19937&                                 rng)
  {
    add_formats3_4(grid,
                   config.slot,
                   config.cp,
                   config.ports.size(),
                   config.bwp_start_rb + config.starting_prb,
                   transform_optional(config.second_hop_prb, std::plus(), config.bwp_start_rb),
                   1,
                   config.start_symbol_index,
                   config.nof_symbols,
                   config.additional_dmrs,
                   config.pi2_bpsk,
                   config.n_id_hopping,
                   config.rnti * pow2(15) + config.n_id_scrambling,
                   config.occ_length,
                   config.occ_index,
                   payload,
                   amplitude,
                   rng);
  }

private:
  /// Codeword of \p payload, scrambled with \p c_init and modulated (QPSK or pi/2-BPSK, TS 38.211 Section 5.1).
  std::vector<cf_t> modulate(span<const uint8_t> payload, unsigned nof_bits, unsigned c_init, bool pi2_bpsk)
  {
    std::vector<uint8_t> codeword(nof_bits);
    create_short_block_encoder()->encode(
        codeword, payload, pi2_bpsk ? modulation_scheme::PI_2_BPSK : modulation_scheme::QPSK);
    std::vector<uint8_t> scrambled(nof_bits);
    prg->init(c_init);
    prg->apply_xor(scrambled, codeword);
    const float       scale = static_cast<float>(M_SQRT1_2);
    std::vector<cf_t> symbols;
    if (pi2_bpsk) {
      for (unsigned i = 0; i != nof_bits; ++i) {
        const float sign = 1.0F - 2.0F * scrambled[i];
        symbols.push_back(std::polar(1.0F, static_cast<float>(M_PI) / 2.0F * (i % 2)) * cf_t(sign, sign) * scale);
      }
    } else {
      for (unsigned i = 0; i != nof_bits; i += 2) {
        symbols.emplace_back((1.0F - 2.0F * scrambled[i]) * scale, (1.0F - 2.0F * scrambled[i + 1]) * scale);
      }
    }
    return symbols;
  }

  void add_formats3_4(resource_grid&          grid,
                      slot_point              slot,
                      cyclic_prefix           cp,
                      unsigned                nof_ports,
                      unsigned                first_prb,
                      std::optional<unsigned> second_hop_prb,
                      unsigned                nof_prb,
                      unsigned                start_symbol_index,
                      unsigned                nof_symbols,
                      bool                    additional_dmrs,
                      bool                    pi2_bpsk,
                      unsigned                n_id_hopping,
                      unsigned                c_init,
                      unsigned                occ_length,
                      unsigned                occ_index,
                      span<const uint8_t>     payload,
                      float                   amplitude,
                      std::mt19937&           rng)
  {
    const symbol_slot_mask dmrs_mask =
        get_pucch_formats3_4_dmrs_symbol_mask(nof_symbols, second_hop_prb.has_value(), additional_dmrs);
    const unsigned nof_data = nof_symbols - dmrs_mask.count();
    const unsigned M        = 12 * nof_prb;
    const unsigned bits     = M * nof_data * (pi2_bpsk ? 1 : 2) / occ_length;
    const auto     d        = modulate(payload, bits, c_init, pi2_bpsk);
    const auto     gains    = sequence_transmitter::channel(nof_ports, amplitude, rng);
    const auto [u, v]       = pucch_helper::compute_group_sequence(pucch_group_hopping::NEITHER, n_id_hopping);
    static constexpr std::array<unsigned, 4> m0_table = {0, 6, 3, 9};
    const unsigned                           m0       = occ_length > 1 ? m0_table[occ_index] : 0;
    span<const cf_t>                         wn =
        occ_length > 1 ? pucch_orthogonal_sequence_format4::get_sequence(occ_length, occ_index) : span<const cf_t>();
    unsigned data_symbol = 0;
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      const unsigned    l   = start_symbol_index + symbol;
      const unsigned    prb = (second_hop_prb && symbol >= nof_symbols / 2) ? *second_hop_prb : first_prb;
      std::vector<cf_t> values(M);
      if (dmrs_mask.test(symbol)) {
        generator->generate(values, u, v, helper.get_alpha_index(slot, cp, n_id_hopping, l, m0, 0), 12);
      } else {
        // Block-wise spreading (format 4, TS 38.211 Section 6.3.2.6.3), then transform precoding (Section 6.3.2.6.4).
        std::vector<cf_t> y(M);
        const unsigned    per_symbol = M / occ_length;
        for (unsigned k = 0; k != M; ++k) {
          const cf_t value = d[data_symbol * per_symbol + (k % per_symbol)];
          y[k]             = occ_length > 1 ? wn[k] * value : value;
        }
        for (unsigned k = 0; k != M; ++k) {
          std::complex<double> sum;
          for (unsigned i = 0; i != M; ++i) {
            sum += std::complex<double>(y[i]) * std::polar(1.0, -2.0 * M_PI * i * k / M);
          }
          values[k] = cf_t(sum / std::sqrt(static_cast<double>(M)));
        }
        ++data_symbol;
      }
      sequence_transmitter::add(grid, nof_ports, l, prb * NOF_SUBCARRIERS_PER_RB, values, gains, 1.0F);
    }
  }

  pucch_helper                                 helper;
  std::unique_ptr<pseudo_random_generator>     prg;
  std::unique_ptr<low_papr_sequence_generator> generator;
};

} // namespace ocudu::pucch_dapp_test
