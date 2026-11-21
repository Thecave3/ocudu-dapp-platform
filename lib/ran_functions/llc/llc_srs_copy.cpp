// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "llc_srs_copy.h"
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace ocudu;
using namespace ocudu::llc;

namespace {

constexpr unsigned subcarriers_per_prb = 12;
constexpr unsigned samples_per_prb     = 2 * subcarriers_per_prb;
constexpr unsigned max_iq_width        = 16;

/// Quantizes a value of the grid to a signed integer of the given width, rounding to the nearest with ties to even and
/// saturating at the symmetric full scale (at -32768 below for 16 bits, as the fronthaul does).
int32_t quantize(float value, unsigned width) noexcept
{
  const float full_scale = static_cast<float>((1 << (width - 1)) - 1);
  const float scaled     = std::nearbyint(value * full_scale);
  const float lowest     = width == max_iq_width ? -32768.0F : -full_scale;
  return static_cast<int32_t>(std::clamp(scaled, lowest, full_scale));
}

/// Writes integers of a width back to back, most significant bit first, through a 64-bit accumulator.
class bit_writer
{
public:
  explicit bit_writer(span<uint8_t> out_) : out(out_) {}

  void put(int32_t value, unsigned width) noexcept
  {
    accumulator = (accumulator << width) | (static_cast<uint32_t>(value) & ((1U << width) - 1U));
    nof_bits += width;
    while (nof_bits >= 8) {
      nof_bits -= 8;
      out[position++] = static_cast<uint8_t>(accumulator >> nof_bits);
    }
  }

  /// Writes the bits that do not fill an octet, padded with zeros.
  void flush() noexcept
  {
    if (nof_bits != 0) {
      out[position++] = static_cast<uint8_t>(accumulator << (8 - nof_bits));
      nof_bits        = 0;
    }
  }

private:
  span<uint8_t> out;
  size_t        position    = 0;
  uint64_t      accumulator = 0;
  unsigned      nof_bits    = 0;
};

} // namespace

bool ocudu::llc::srs_copy_format_valid(const srs_copy_format& format) noexcept
{
  return format.iq_width >= 1 and format.iq_width <= max_iq_width and
         (format.compression == srs_copy_format::method::none or
          (format.compression == srs_copy_format::method::block_floating_point and format.iq_width >= 2));
}

uint8_t ocudu::llc::srs_ud_comp_hdr(const srs_copy_format& format) noexcept
{
  // udIqWidth codes 16 bits as 0.
  const unsigned width = format.iq_width == max_iq_width ? 0 : format.iq_width;
  return static_cast<uint8_t>((width << 4U) | static_cast<unsigned>(format.compression));
}

unsigned ocudu::llc::srs_prb_bytes(const srs_copy_format& format) noexcept
{
  const unsigned param = format.compression == srs_copy_format::method::block_floating_point ? 1 : 0;
  return param + (samples_per_prb * format.iq_width + 7) / 8;
}

size_t ocudu::llc::srs_raw_octets(const srs_copy_format& format, unsigned nof_prbs) noexcept
{
  return srs_section_header_bytes + (format.static_compression ? 0 : 2) +
         static_cast<size_t>(nof_prbs) * srs_prb_bytes(format);
}

void ocudu::llc::srs_pack_prbs(span<uint8_t> out, span<const cbf16_t> res, const srs_copy_format& format) noexcept
{
  const unsigned prb_bytes = srs_prb_bytes(format);
  const unsigned nof_prbs  = res.size() / subcarriers_per_prb;
  const bool     bfp       = format.compression == srs_copy_format::method::block_floating_point;
  for (unsigned prb = 0; prb != nof_prbs; ++prb) {
    span<uint8_t>       dst = out.subspan(static_cast<size_t>(prb) * prb_bytes, prb_bytes);
    span<const cbf16_t> src = res.subspan(static_cast<size_t>(prb) * subcarriers_per_prb, subcarriers_per_prb);
    std::array<int32_t, samples_per_prb> samples;
    const unsigned                       quantized_width = bfp ? max_iq_width : format.iq_width;
    for (unsigned i = 0; i != subcarriers_per_prb; ++i) {
      samples[2 * i]     = quantize(to_float(src[i].real), quantized_width);
      samples[2 * i + 1] = quantize(to_float(src[i].imag), quantized_width);
    }
    unsigned exponent = 0;
    if (bfp) {
      // Block floating point, as per O-RAN.WG4.CUS, Annex A.1.2: the 16-bit samples of the PRB share the exponent
      // that brings the largest magnitude into the IQ width; a negative value needs one bit less than its absolute
      // value.
      int32_t largest = 0;
      for (int32_t sample : samples) {
        largest = std::max(largest, sample >= 0 ? sample : -sample - 1);
      }
      unsigned magnitude_bits = 0;
      while ((largest >> magnitude_bits) != 0) {
        ++magnitude_bits;
      }
      exponent = magnitude_bits > format.iq_width - 1 ? magnitude_bits - (format.iq_width - 1) : 0;
      // udCompParam: four reserved bits and the exponent.
      dst[0] = static_cast<uint8_t>(exponent & 0x0fU);
      dst    = dst.last(dst.size() - 1);
    }
    bit_writer writer(dst);
    for (int32_t sample : samples) {
      writer.put(sample >> exponent, format.iq_width);
    }
    writer.flush();
  }
}

bool ocudu::llc::build_srs_copy(asn1::e2sm_llc::srs_s&       out,
                                const seams::srs_raw_record& record,
                                span<const uint8_t>          resource_elements,
                                const srs_copy_format&       format)
{
  const unsigned nof_re   = static_cast<unsigned>(record.nof_prbs) * subcarriers_per_prb;
  const size_t   expected = static_cast<size_t>(record.nof_rx_ports) * record.nof_symbols * nof_re * sizeof(cbf16_t);
  if (record.nof_rx_ports == 0 or record.nof_prbs == 0 or
      (record.nof_symbols != 1 and record.nof_symbols != 2 and record.nof_symbols != 4) ||
      resource_elements.size() != expected or not srs_copy_format_valid(format)) {
    return false;
  }
  // The copy holds the resource elements as the grid does; the bulk area aligns its slots for this view.
  span<const cbf16_t> res(reinterpret_cast<const cbf16_t*>(resource_elements.data()), expected / sizeof(cbf16_t));

  const uint8_t comp_hdr = srs_ud_comp_hdr(format);
  // A section header counts at most 255 PRBs: more is the carrier, with numPrbu 0.
  const bool     carrier   = (record.flags & seams::srs_raw_record::flag_whole_carrier) != 0 or record.nof_prbs > 255;
  const unsigned start_prb = carrier ? 0 : record.start_prb;
  const unsigned num_prbu  = carrier ? 0 : record.nof_prbs;
  const size_t   octets    = srs_raw_octets(format, record.nof_prbs);
  std::vector<uint8_t> section(octets);

  out.srs_receive_ant_list.clear();
  out.srs_receive_ant_list.resize(record.nof_rx_ports);
  for (unsigned port = 0; port != record.nof_rx_ports; ++port) {
    auto& antenna = out.srs_receive_ant_list[port];
    antenna.srs_symbol_list.resize(record.nof_symbols);
    for (unsigned symbol = 0; symbol != record.nof_symbols; ++symbol) {
      // sectionId 0, rb 0, symInc 0, startPrbu (10 bits), numPrbu.
      section[0]    = 0;
      section[1]    = static_cast<uint8_t>((start_prb >> 8U) & 0x03U);
      section[2]    = static_cast<uint8_t>(start_prb & 0xffU);
      section[3]    = static_cast<uint8_t>(num_prbu);
      unsigned head = srs_section_header_bytes;
      if (not format.static_compression) {
        section[head++] = comp_hdr;
        section[head++] = 0;
      }
      srs_pack_prbs(span<uint8_t>(section).last(section.size() - head),
                    res.subspan((static_cast<size_t>(port) * record.nof_symbols + symbol) * nof_re, nof_re),
                    format);
      auto& item = antenna.srs_symbol_list[symbol];
      // The grammar makes the header mandatory; it is the udCompHdr of the copy whether or not the format is static.
      item.srs_compression_hdr = comp_hdr;
      item.raw_srs.clear();
      if (not item.raw_srs.append(span<const uint8_t>(section))) {
        return false;
      }
    }
  }
  return true;
}
