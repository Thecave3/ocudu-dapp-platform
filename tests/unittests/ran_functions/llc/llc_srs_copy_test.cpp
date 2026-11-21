// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "lib/ran_functions/llc/llc_octets.h"
#include "lib/ran_functions/llc/llc_srs_copy.h"
#include "ocudu/instrumentation/seams/seam_bulk_area.h"
#include "ocudu/instrumentation/seams/seam_registry.h"
#include "ocudu/ofh/compression/compression_factory.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_configuration.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_raw_copy.h"
#include "ocudu/ran/cyclic_prefix.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <gtest/gtest.h>
#include <random>

using namespace ocudu;
using namespace ocudu::llc;

namespace {

srs_copy_format make_format(srs_copy_format::method method, unsigned width, bool static_compression)
{
  srs_copy_format format;
  format.compression        = method;
  format.iq_width           = width;
  format.static_compression = static_compression;
  return format;
}

ofh::ru_compression_params to_ofh(const srs_copy_format& format)
{
  return {format.compression == srs_copy_format::method::none ? ofh::compression_type::none
                                                              : ofh::compression_type::BFP,
          format.iq_width};
}

/// Resource elements of a received SRS: Gaussian, at the given RMS, as a fronthaul delivers them.
std::vector<cbf16_t> random_res(unsigned nof_re, float rms, unsigned seed)
{
  std::mt19937                    rng(seed);
  std::normal_distribution<float> dist(0.0F, rms / std::sqrt(2.0F));
  std::vector<cbf16_t>            out(nof_re);
  for (auto& re : out) {
    re = cbf16_t(cf_t(dist(rng), dist(rng)));
  }
  return out;
}

struct golden_vector {
  const char* name;
  const char* type;
  const char* hex;
};

const golden_vector golden_vectors[] = {
#include "tests/unittests/e2/e2sm_llc_golden.inc"
};

std::vector<uint8_t> golden(const std::string& name)
{
  for (const auto& vector : golden_vectors) {
    if (name == vector.name) {
      std::vector<uint8_t> out;
      for (const char* digit = vector.hex; digit[0] != 0 and digit[1] != 0; digit += 2) {
        out.push_back(static_cast<uint8_t>(std::stoul(std::string(digit, 2), nullptr, 16)));
      }
      return out;
    }
  }
  ADD_FAILURE() << "no reference vector " << name;
  return {};
}

/// Resource element of the reference copies, as tests/unittests/e2/e2sm_llc_vectors/generate.py defines it.
cbf16_t reference_re(unsigned port, unsigned symbol, unsigned index)
{
  const int real = static_cast<int>((port * 37 + symbol * 11 + index * 5) % 255) - 127;
  const int imag = static_cast<int>((port * 19 + symbol * 23 + index * 13) % 251) - 125;
  return cbf16_t(cf_t(static_cast<float>(real) / 128.0F, static_cast<float>(imag) / 128.0F));
}

/// Records of seam srs.raw drained from the registry.
struct collected_records final : seams::seam_record_visitor {
  void on_record(const seams::seam_record_header& header, span<const uint8_t> payload) noexcept override
  {
    static_cast<void>(header);
    seams::srs_raw_record record;
    std::memcpy(&record, payload.data(), sizeof(record));
    records.push_back(record);
  }
  std::vector<seams::srs_raw_record> records;
};

} // namespace

// udCompHdr of O-RAN.WG4.CUS, Section 8.3.3.13: the IQ width (16 as 0) in the high nibble, the method in the low.
TEST(llc_srs_copy, compression_header_and_sizes)
{
  EXPECT_EQ(srs_ud_comp_hdr(make_format(srs_copy_format::method::none, 16, true)), 0x00);
  EXPECT_EQ(srs_ud_comp_hdr(make_format(srs_copy_format::method::block_floating_point, 9, true)), 0x91);
  EXPECT_EQ(srs_ud_comp_hdr(make_format(srs_copy_format::method::block_floating_point, 14, true)), 0xe1);
  EXPECT_EQ(srs_prb_bytes(make_format(srs_copy_format::method::none, 16, true)), 48U);
  EXPECT_EQ(srs_prb_bytes(make_format(srs_copy_format::method::block_floating_point, 9, true)), 28U);
  EXPECT_EQ(srs_raw_octets(make_format(srs_copy_format::method::none, 16, true), 273), 4U + 273U * 48U);
  EXPECT_EQ(srs_raw_octets(make_format(srs_copy_format::method::block_floating_point, 9, false), 273), 6U + 273U * 28U);
  EXPECT_FALSE(srs_copy_format_valid(make_format(srs_copy_format::method::block_floating_point, 1, true)));
  EXPECT_FALSE(srs_copy_format_valid(make_format(srs_copy_format::method::none, 17, true)));
}

// The PRB fields are those that the compressor of the fronthaul of the DU writes for the same samples, octet for octet:
// the copy of a grid that the fronthaul decompressed is what the fronthaul would send.
TEST(llc_srs_copy, prbs_are_those_of_the_fronthaul_compressor)
{
  auto& logger = ocudulog::fetch_basic_logger("OFH");
  for (const auto& format : {make_format(srs_copy_format::method::none, 16, true),
                             make_format(srs_copy_format::method::none, 9, true),
                             make_format(srs_copy_format::method::block_floating_point, 9, true),
                             make_format(srs_copy_format::method::block_floating_point, 14, true)}) {
    SCOPED_TRACE(fmt::format("method {} width {}", static_cast<unsigned>(format.compression), format.iq_width));
    auto compressor = ofh::create_iq_compressor(to_ofh(format).type, logger, 1.0F, std::nullopt, "cpu_auto");
    ASSERT_NE(compressor, nullptr);
    for (float rms : {0.002F, 0.05F, 0.3F}) {
      const std::vector<cbf16_t> res = random_res(51 * 12, rms, 3);
      std::vector<uint8_t>       ours(51 * srs_prb_bytes(format));
      std::vector<uint8_t>       theirs(ours.size());
      srs_pack_prbs(ours, res, format);
      compressor->compress(theirs, res, to_ofh(format));
      EXPECT_EQ(ours, theirs) << "rms " << rms;
    }
  }
}

// The PRB fields decompress, with the decompressor of the fronthaul, to the resource elements within the error of the
// format: half a step of the IQ width at the scale of each PRB.
TEST(llc_srs_copy, prbs_decompress_to_the_resource_elements)
{
  auto& logger = ocudulog::fetch_basic_logger("OFH");
  for (const auto& format : {make_format(srs_copy_format::method::none, 16, true),
                             make_format(srs_copy_format::method::block_floating_point, 9, true)}) {
    auto decompressor = ofh::create_iq_decompressor(to_ofh(format).type, logger, std::nullopt, "cpu_auto");
    ASSERT_NE(decompressor, nullptr);
    const std::vector<cbf16_t> res = random_res(273 * 12, 0.1F, 5);
    std::vector<uint8_t>       packed(273 * srs_prb_bytes(format));
    srs_pack_prbs(packed, res, format);
    std::vector<cbf16_t> back(res.size());
    ASSERT_TRUE(decompressor->decompress(back, packed, to_ofh(format)));
    double worst = 0;
    for (unsigned prb = 0; prb != 273; ++prb) {
      float largest = 0;
      for (unsigned i = 0; i != 12; ++i) {
        const cf_t value = to_cf(res[prb * 12 + i]);
        largest          = std::max({largest, std::abs(value.real()), std::abs(value.imag())});
      }
      // One step of the format at the scale of the PRB, and the rounding of BF16 (8 significant bits).
      const float step = format.compression == srs_copy_format::method::none
                             ? 1.0F / 32767.0F
                             : std::max(1.0F / 32767.0F, largest / 255.0F);
      for (unsigned i = 0; i != 12; ++i) {
        const cf_t   want  = to_cf(res[prb * 12 + i]);
        const cf_t   got   = to_cf(back[prb * 12 + i]);
        const double error = std::max(std::abs(want.real() - got.real()), std::abs(want.imag() - got.imag()));
        worst              = std::max(worst, error / (step + largest / 256.0F));
        ASSERT_LE(error, step + largest / 256.0F) << "PRB " << prb;
      }
    }
    std::printf("method %u width %u: worst error %.2f of the bound\n",
                static_cast<unsigned>(format.compression),
                format.iq_width,
                worst);
  }
}

// The SRS of a grid, copied by the PHY, packed by the core and encoded, decompresses back to the grid.
TEST(llc_srs_copy, a_grid_copy_survives_the_chain_to_the_information_element)
{
  seams::seam_bulk_area* area =
      seams::seam_bulk_area::reserve(seams::seam_id::srs_raw, seams::srs_raw_bulk_slots, seams::srs_raw_max_bytes);
  ASSERT_NE(area, nullptr);
  ASSERT_TRUE(seams::seam_registry::instance().arm(seams::seam_id::srs_raw));
  auto& logger = ocudulog::fetch_basic_logger("OFH");

  constexpr unsigned nof_ports = 4;
  constexpr unsigned nof_subc  = 273 * 12;
  auto               grid      = create_resource_grid_factory()->create(nof_ports, MAX_NSYMB_PER_SLOT, nof_subc);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned l = 0; l != MAX_NSYMB_PER_SLOT; ++l) {
      grid->get_writer().put(port, l, 0, 1, random_res(nof_subc, 0.1F, port * 14 + l));
    }
  }

  // C_SRS 60 is 264 PRBs, which a section header cannot count: the copy covers the carrier.
  for (const auto& [c_srs, nof_symbols] : {std::pair<unsigned, srs_nof_symbols>{41, srs_nof_symbols::n4},
                                           std::pair<unsigned, srs_nof_symbols>{60, srs_nof_symbols::n1}}) {
    srs_estimator_configuration config;
    config.slot                         = slot_point(1, 5, 3);
    config.resource.nof_antenna_ports   = srs_resource_configuration::one_two_four_enum::one;
    config.resource.nof_symbols         = nof_symbols;
    config.resource.start_symbol        = 14 - static_cast<unsigned>(nof_symbols);
    config.resource.configuration_index = c_srs;
    config.resource.bandwidth_index     = 0;
    config.resource.sequence_id         = 0;
    config.resource.comb_size           = tx_comb_size::n2;
    config.resource.comb_offset         = 0;
    config.resource.cyclic_shift        = 0;
    config.resource.freq_position       = 0;
    config.resource.freq_shift          = 2;
    config.resource.freq_hopping        = 0;
    config.resource.hopping             = srs_group_or_sequence_hopping::neither;
    config.ports                        = {0, 1, 2, 3};
    ASSERT_TRUE(emit_srs_raw_copy(grid->get_reader(), config, to_rnti(0x4601)));
    collected_records got;
    seams::seam_registry::instance().drain(seams::seam_id::srs_raw, got);
    ASSERT_EQ(got.records.size(), 1U);
    const seams::srs_raw_record& record = got.records[0];
    span<const uint8_t>          res    = area->open(record.bulk_slot, record.bulk_generation, record.bulk_bytes);
    ASSERT_FALSE(res.empty());

    for (const auto& format : {make_format(srs_copy_format::method::none, 16, true),
                               make_format(srs_copy_format::method::block_floating_point, 9, true),
                               make_format(srs_copy_format::method::block_floating_point, 9, false)}) {
      SCOPED_TRACE(fmt::format("C_SRS {}, method {}, static {}",
                               c_srs,
                               static_cast<unsigned>(format.compression),
                               format.static_compression));
      asn1::e2sm_llc::e2sm_llc_ind_msg_s message;
      auto& format1 = message.ric_ind_msg_formats.emplace<asn1::e2sm_llc::e2sm_llc_ind_msg_format1_s>();
      format1.slot_time_stamp.slot_start_time = {};
      // What the worker of the core does with a copy, timed: build the element and encode the message.
      const auto           start = std::chrono::steady_clock::now();
      auto&                srs   = format1.lower_layers_info_type.emplace<asn1::e2sm_llc::srs_s>();
      const bool           built = build_srs_copy(srs, record, res, format);
      std::vector<uint8_t> octets;
      const bool           packed = built and pack_octets(octets, message);
      const auto           elapsed =
          std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
      ASSERT_TRUE(built);
      ASSERT_TRUE(packed);
      std::printf("C_SRS %u, %u PRBs, %u Rx, %u symbols, method %u width %u: %zu octets of raw SRS, %zu octets of "
                  "indication message, built and encoded in %lld us\n",
                  c_srs,
                  record.nof_prbs,
                  record.nof_rx_ports,
                  record.nof_symbols,
                  static_cast<unsigned>(format.compression),
                  format.iq_width,
                  static_cast<size_t>(record.nof_rx_ports) * record.nof_symbols *
                      srs_raw_octets(format, record.nof_prbs),
                  octets.size(),
                  static_cast<long long>(elapsed));

      asn1::e2sm_llc::e2sm_llc_ind_msg_s decoded;
      ASSERT_TRUE(unpack_octets(decoded, octets));
      const auto& copy = std::get<asn1::e2sm_llc::srs_s>(
          std::get<asn1::e2sm_llc::e2sm_llc_ind_msg_format1_s>(decoded.ric_ind_msg_formats).lower_layers_info_type);
      ASSERT_EQ(copy.srs_receive_ant_list.size(), nof_ports);
      auto decompressor = ofh::create_iq_decompressor(to_ofh(format).type, logger, std::nullopt, "cpu_auto");
      for (unsigned port = 0; port != nof_ports; ++port) {
        ASSERT_EQ(copy.srs_receive_ant_list[port].srs_symbol_list.size(), static_cast<unsigned>(nof_symbols));
        for (unsigned symbol = 0; symbol != static_cast<unsigned>(nof_symbols); ++symbol) {
          const auto&                item = copy.srs_receive_ant_list[port].srs_symbol_list[symbol];
          const std::vector<uint8_t> raw(item.raw_srs.begin(), item.raw_srs.end());
          EXPECT_EQ(item.srs_compression_hdr, srs_ud_comp_hdr(format));
          // The section header names the PRBs, or the carrier with numPrbu 0.
          const unsigned start_prb = ((raw[1] & 0x03U) << 8U) | raw[2];
          const unsigned num_prbu  = raw[3];
          const unsigned nof_prbs  = num_prbu == 0 ? 273 : num_prbu;
          EXPECT_EQ(nof_prbs, record.nof_prbs);
          unsigned head = 4;
          if (not format.static_compression) {
            EXPECT_EQ(raw[4], srs_ud_comp_hdr(format));
            EXPECT_EQ(raw[5], 0);
            head = 6;
          }
          ASSERT_EQ(raw.size(), head + nof_prbs * srs_prb_bytes(format));
          std::vector<cbf16_t> back(nof_prbs * 12);
          ASSERT_TRUE(decompressor->decompress(back, span<const uint8_t>(raw).last(raw.size() - head), to_ofh(format)));
          span<const cbf16_t> want  = grid->get_reader().get_view(port, config.resource.start_symbol.value() + symbol);
          double              worst = 0;
          for (unsigned i = 0; i != back.size(); ++i) {
            const cf_t w = to_cf(want[start_prb * 12 + i]);
            const cf_t g = to_cf(back[i]);
            worst        = std::max<double>(worst, std::abs(w - g));
          }
          // RMS 0.1: BFP of 9 bits keeps about 8 bits below the largest sample of the PRB.
          EXPECT_LT(worst, format.compression == srs_copy_format::method::none ? 2e-3 : 1e-2);
        }
      }
    }
    area->close(record.bulk_slot, record.bulk_generation);
  }
  seams::seam_registry::instance().disarm(seams::seam_id::srs_raw);
}

// The indication messages of the core are the reference vectors that asn1c and asn1tools encode from the O-RAN
// module, with the PRB fields that an independent packer writes.
TEST(llc_srs_copy, copies_of_the_core_are_the_reference_vectors)
{
  struct reference_case {
    const char*     name;
    unsigned        nof_ports;
    unsigned        nof_symbols;
    unsigned        start_prb;
    unsigned        nof_prbs;
    srs_copy_format format;
  };
  const reference_case cases[] = {
      {"indication_srs_copy_bfp9_static",
       2,
       2,
       10,
       3,
       make_format(srs_copy_format::method::block_floating_point, 9, true)},
      {"indication_srs_copy_none16_dynamic", 1, 1, 270, 2, make_format(srs_copy_format::method::none, 16, false)},
      {"indication_srs_copy_bfp9_carrier",
       3,
       1,
       0,
       273,
       make_format(srs_copy_format::method::block_floating_point, 9, true)},
  };
  for (const auto& item : cases) {
    SCOPED_TRACE(item.name);
    seams::srs_raw_record record{};
    record.start_prb    = static_cast<uint16_t>(item.start_prb);
    record.nof_prbs     = static_cast<uint16_t>(item.nof_prbs);
    record.nof_rx_ports = static_cast<uint8_t>(item.nof_ports);
    record.nof_symbols  = static_cast<uint8_t>(item.nof_symbols);
    std::vector<cbf16_t> res;
    for (unsigned port = 0; port != item.nof_ports; ++port) {
      for (unsigned symbol = 0; symbol != item.nof_symbols; ++symbol) {
        for (unsigned i = 0; i != item.nof_prbs * 12; ++i) {
          res.push_back(reference_re(port, symbol, i));
        }
      }
    }
    asn1::e2sm_llc::e2sm_llc_ind_msg_s message;
    auto& format1 = message.ric_ind_msg_formats.emplace<asn1::e2sm_llc::e2sm_llc_ind_msg_format1_s>();
    format1.slot_time_stamp.slot_info.sfn        = 100;
    format1.slot_time_stamp.slot_info.scs        = asn1::e2sm_llc::slot_info_s::scs_e::scs_30;
    format1.slot_time_stamp.slot_info.slot_index = 8;
    format1.slot_time_stamp.slot_start_time      = {0xec, 0xc6, 0xc2, 0x20, 0x80, 0x00, 0x00, 0x00};
    auto& srs                                    = format1.lower_layers_info_type.emplace<asn1::e2sm_llc::srs_s>();
    ASSERT_TRUE(
        build_srs_copy(srs,
                       record,
                       span<const uint8_t>(reinterpret_cast<const uint8_t*>(res.data()), res.size() * sizeof(cbf16_t)),
                       item.format));
    std::vector<uint8_t> octets;
    ASSERT_TRUE(pack_octets(octets, message));
    EXPECT_EQ(octets, golden(item.name));
  }
}
