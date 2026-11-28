// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Cost of one record of each product of E3SM-ISAC on the worker of the E3 agent.
///
/// The radio threads make none of the products: the worker derives them from the sensing publications and encodes
/// them. The benchmark times that work for one record of each product, single thread, for two carriers: 20 MHz (51
/// RBs, 306 SRS tones) and 100 MHz (273 RBs, 1638 SRS tones), both with four receive ports at 30 kHz. A product in
/// band is encoded with its tensor; by reference the tensor is copied into the shared region instead, which the
/// benchmark stands in for with one copy.

#include "lib/dapp/e3/ran_functions/isac_processing.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>

using namespace ocudu;
using namespace ocudu::dapp::e3;
using isac_processing::cf_t;

namespace {

std::vector<uint8_t> bytes_of(const std::vector<float>& values)
{
  std::vector<uint8_t> out(values.size() * sizeof(float));
  std::memcpy(out.data(), values.data(), out.size());
  return out;
}

std::vector<uint8_t> bytes_of(const std::vector<cf_t>& values)
{
  std::vector<uint8_t> out(values.size() * sizeof(cf_t));
  std::memcpy(out.data(), values.data(), out.size());
  return out;
}

/// Returns the median time of one call in microseconds.
double time_us(const std::function<void()>& work, unsigned repetitions)
{
  std::vector<double> samples;
  for (unsigned i = 0; i != repetitions; ++i) {
    const auto start = std::chrono::steady_clock::now();
    work();
    samples.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
  }
  std::nth_element(samples.begin(), samples.begin() + samples.size() / 2, samples.end());
  return samples[samples.size() / 2];
}

isac_product_header header()
{
  isac_product_header out;
  out.carrier_frequency_hz  = 3'619'200'000ULL;
  out.bandwidth_hz          = 100'000'000;
  out.subcarrier_spacing_hz = 30000;
  return out;
}

void run(unsigned nof_blocks, unsigned repetitions)
{
  constexpr unsigned              nof_ports       = 4;
  constexpr unsigned              nof_symbols     = 14;
  constexpr unsigned              nof_doppler     = 16;
  const unsigned                  nof_subcarriers = nof_blocks * 12;
  const unsigned                  nof_tones       = nof_subcarriers / 2;
  const unsigned                  nof_fft         = isac_processing::transform_size(nof_tones);
  std::mt19937                    generator(1);
  std::normal_distribution<float> normal(0.0F, 0.01F);

  // A grid in the element type of the receiver, complex bfloat16, and a channel estimate with three paths.
  std::vector<uint8_t> grid(static_cast<std::size_t>(nof_ports) * nof_symbols * nof_subcarriers * 4);
  for (std::size_t i = 0; i + 1 < grid.size(); i += 2) {
    const float value = normal(generator);
    uint32_t    bits;
    std::memcpy(&bits, &value, sizeof(bits));
    const auto half = static_cast<uint16_t>(bits >> 16U);
    std::memcpy(grid.data() + i, &half, sizeof(half));
  }
  std::vector<uint8_t> use(nof_symbols * nof_blocks, isac_expected_use_planned_empty);
  std::vector<cf_t>    channel(static_cast<std::size_t>(nof_ports) * nof_tones);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned k = 0; k != nof_tones; ++k) {
      channel[port * nof_tones + k] = std::polar(1.0F, -0.02F * k - 0.8F * port) +
                                      std::polar(0.5F, -0.11F * k + 1.6F * port) +
                                      cf_t(normal(generator), normal(generator));
    }
  }
  const isac_processing::linear_array array{0.5, false};
  const double                        delay_step = 1.0 / (nof_fft * 60000.0);
  std::size_t                         sink       = 0;

  const auto encode_grid =
      [&](isac_product_kind kind, e3ap_element_type type, std::vector<uint8_t> data, bool in_band) {
        isac_grid_product product;
        product.header            = header();
        product.nof_receive_ports = nof_ports;
        product.expected_use =
            isac_expected_use{static_cast<uint8_t>(nof_symbols), static_cast<uint16_t>(nof_blocks), use, true};
        product.tensor.element_type = type;
        product.tensor.axes         = {{isac_axis_kind::symbol, nof_symbols, std::nullopt, std::nullopt},
                                       {isac_axis_kind::subcarrier, nof_subcarriers, 0.0, 30000.0}};
        if (in_band) {
          product.tensor.data = std::move(data);
        } else {
          // The copy into the row of the shared region.
          std::vector<uint8_t> row(data);
          sink += row.size();
        }
        sink += isac_codec::encode(isac_indication{kind, std::move(product)}).value->size();
      };
  const auto encode_channel = [&](isac_product_kind kind, std::vector<uint8_t> data) {
    isac_channel_product product;
    product.header              = header();
    product.tensor.element_type = e3ap_element_type::complex_fp32;
    product.tensor.axes         = {
        {isac_axis_kind::receive_port, nof_ports, std::nullopt, std::nullopt},
        {isac_axis_kind::transmit_port, 1, std::nullopt, std::nullopt},
        {isac_axis_kind::delay, static_cast<uint32_t>(data.size() / (8 * nof_ports)), 0.0, delay_step}};
    product.tensor.data = std::move(data);
    sink += isac_codec::encode(isac_indication{kind, std::move(product)}).value->size();
  };
  const auto encode_map = [&](isac_product_kind kind, const std::vector<float>& values) {
    isac_map_product product;
    product.header              = header();
    product.tensor.element_type = e3ap_element_type::fp32;
    product.tensor.axes         = {{isac_axis_kind::delay, static_cast<uint32_t>(values.size()), 0.0, delay_step}};
    product.tensor.data         = bytes_of(values);
    sink += isac_codec::encode(isac_indication{kind, std::move(product)}).value->size();
  };
  const auto encode_list = [&](isac_detection_list list) {
    list.header = header();
    sink += isac_codec::encode(isac_indication{isac_product_kind::detections, std::move(list)}).value->size();
  };

  std::vector<std::vector<cf_t>> history(nof_doppler);
  for (auto& item : history) {
    isac_processing::impulse_response(channel, nof_ports, nof_tones, nof_fft, nof_fft, true, item);
  }

  std::printf("Carrier of %u RBs, %u receive ports: microseconds per record on the worker (median of %u)\n",
              nof_blocks,
              nof_ports,
              repetitions);
  std::printf("  iqGrid, %zu KiB, in band                        : %9.1f\n",
              grid.size() / 1024,
              time_us([&] { encode_grid(isac_product_kind::iq_grid, e3ap_element_type::complex_bf16, grid, true); },
                      repetitions));
  std::printf("  iqGrid, by reference                              : %9.1f\n",
              time_us([&] { encode_grid(isac_product_kind::iq_grid, e3ap_element_type::complex_bf16, grid, false); },
                      repetitions));
  std::printf(
      "  powerSpectrum per resource block                  : %9.1f\n",
      time_us(
          [&] {
            std::vector<float> power;
            isac_processing::power_spectrum(
                grid, e3ap_element_type::complex_bf16, 1.0F, nof_ports, nof_symbols, nof_subcarriers, 12, power);
            encode_grid(isac_product_kind::power_spectrum, e3ap_element_type::fp32, bytes_of(power), true);
          },
          repetitions));
  std::printf("  powerSpectrum per subcarrier                      : %9.1f\n",
              time_us(
                  [&] {
                    std::vector<float> power;
                    isac_processing::power_spectrum(
                        grid, e3ap_element_type::complex_bf16, 1.0F, nof_ports, nof_symbols, nof_subcarriers, 1, power);
                    encode_grid(isac_product_kind::power_spectrum, e3ap_element_type::fp32, bytes_of(power), true);
                  },
                  repetitions));
  std::printf(
      "  detections of emitters                            : %9.1f\n",
      time_us(
          [&] {
            std::vector<float> power;
            isac_processing::power_spectrum(
                grid, e3ap_element_type::complex_bf16, 1.0F, nof_ports, nof_symbols, nof_subcarriers, 12, power);
            isac_detection_list list;
            isac_processing::detect_emitters(power, nof_symbols, nof_blocks, use, 360000.0, 10.0, list.detections);
            encode_list(std::move(list));
          },
          repetitions));
  std::printf(
      "  channelFrequencyResponse, %u tones               : %9.1f\n",
      nof_tones,
      time_us([&] { encode_channel(isac_product_kind::channel_frequency_response, bytes_of(channel)); }, repetitions));
  std::printf("  channelImpulseResponse, %u delay bins            : %9.1f\n",
              nof_fft,
              time_us(
                  [&] {
                    std::vector<cf_t> taps;
                    isac_processing::impulse_response(channel, nof_ports, nof_tones, nof_fft, nof_fft, false, taps);
                    encode_channel(isac_product_kind::channel_impulse_response, bytes_of(taps));
                  },
                  repetitions));
  std::printf("  angleSpectrum, 181 angles                         : %9.1f\n",
              time_us(
                  [&] {
                    std::vector<float> spectrum;
                    isac_processing::angle_spectrum(channel, nof_ports, nof_tones, array, 181, spectrum);
                    encode_map(isac_product_kind::angle_spectrum, spectrum);
                  },
                  repetitions));
  std::printf("  detections of paths in one sounding               : %9.1f\n",
              time_us(
                  [&] {
                    std::vector<cf_t> taps;
                    isac_processing::impulse_response(channel, nof_ports, nof_tones, nof_fft, nof_fft, true, taps);
                    isac_detection_list list;
                    isac_processing::detect_paths(
                        taps, nof_ports, 1, nof_fft, delay_step, 10.0, &array, true, list.detections);
                    encode_list(std::move(list));
                  },
                  repetitions));
  std::printf("  delayDopplerMap, %u x %u                       : %9.1f\n",
              nof_doppler,
              nof_fft,
              time_us(
                  [&] {
                    std::vector<cf_t> taps;
                    isac_processing::impulse_response(channel, nof_ports, nof_tones, nof_fft, nof_fft, true, taps);
                    std::vector<float> map;
                    isac_processing::delay_doppler_map(history, nof_ports, nof_fft, map);
                    encode_map(isac_product_kind::delay_doppler_map, map);
                  },
                  repetitions));
  std::printf("  detections of paths in a delay-Doppler map        : %9.1f\n",
              time_us(
                  [&] {
                    std::vector<cf_t> taps;
                    isac_processing::impulse_response(channel, nof_ports, nof_tones, nof_fft, nof_fft, true, taps);
                    std::vector<float> map;
                    std::vector<cf_t>  spectra;
                    isac_processing::delay_doppler_map(history, nof_ports, nof_fft, map, &spectra);
                    isac_detection_list list;
                    isac_processing::detect_moving_paths(map,
                                                         spectra,
                                                         nof_ports,
                                                         1,
                                                         nof_doppler,
                                                         nof_fft,
                                                         delay_step,
                                                         6.25,
                                                         0.083,
                                                         10.0,
                                                         &array,
                                                         true,
                                                         list.detections);
                    encode_list(std::move(list));
                  },
                  repetitions));
  if (sink == 0) {
    std::printf("no work was done\n");
  }
}

} // namespace

int main(int argc, char** argv)
{
  const unsigned repetitions = argc > 1 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : 200;
  run(51, repetitions);
  run(273, repetitions);
  return 0;
}
