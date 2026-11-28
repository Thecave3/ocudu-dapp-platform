// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "isac_processing.h"
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace ocudu;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::e3::isac_processing;

namespace {

constexpr double pi = 3.14159265358979323846;

/// [Implementation-defined] Largest number of detections of one record.
constexpr std::size_t maximum_detections = 64;

/// [Implementation-defined] Level below the strongest path under which a peak is not reported, in dB. The side lobes
/// of the Hann window lie 31 dB below a path: a weaker peak cannot be told from the leakage of a stronger one.
constexpr double path_dynamic_range_db = 28.0;

float hann(unsigned index, unsigned size) noexcept
{
  return size < 2 ? 1.0F
                  : static_cast<float>(0.5 - 0.5 * std::cos(2.0 * pi * (static_cast<double>(index) + 0.5) / size));
}

float bf16_to_float(uint16_t value) noexcept
{
  const uint32_t bits = static_cast<uint32_t>(value) << 16U;
  float          out;
  std::memcpy(&out, &bits, sizeof(out));
  return out;
}

double to_db(double power) noexcept
{
  return 10.0 * std::log10(std::max(power, 1e-30));
}

/// Offset of the vertex of the parabola through three points, in bins from the middle one.
double vertex(double left, double middle, double right) noexcept
{
  const double denominator = left - 2.0 * middle + right;
  if (denominator >= 0.0) {
    return 0.0;
  }
  return std::clamp(0.5 * (left - right) / denominator, -0.5, 0.5);
}

uint8_t confidence_of(double snr_db, double threshold_db) noexcept
{
  // Heuristic: a detection at the threshold is as likely noise as not.
  return static_cast<uint8_t>(std::clamp(50.0 + 5.0 * (snr_db - threshold_db), 0.0, 100.0));
}

/// \brief Steering phase of element \c element of a uniform linear array towards the sine of an angle.
///
/// A wave from a positive angle reaches element i later than element zero, which is the convention of the
/// direction-of-arrival estimator of the PHY.
cf_t steering(const linear_array& array, unsigned element, double sine) noexcept
{
  const double phase = -2.0 * pi * array.spacing_wavelengths * element * sine;
  return {static_cast<float>(std::cos(phase)), static_cast<float>(std::sin(phase))};
}

/// Angle in degrees of the plane wave that best explains one vector of port amplitudes.
double angle_of(span<const cf_t> ports, const linear_array& array)
{
  std::vector<float> spectrum;
  angle_spectrum(ports, ports.size(), 1, array, 361, spectrum);
  return peak_angle(spectrum);
}

} // namespace

void isac_processing::fft(span<cf_t> data, bool inverse) noexcept
{
  const std::size_t size = data.size();
  for (std::size_t i = 1, j = 0; i < size; ++i) {
    std::size_t bit = size >> 1U;
    for (; (j & bit) != 0; bit >>= 1U) {
      j ^= bit;
    }
    j ^= bit;
    if (i < j) {
      std::swap(data[i], data[j]);
    }
  }
  for (std::size_t length = 2; length <= size; length <<= 1U) {
    const double angle = (inverse ? 2.0 : -2.0) * pi / static_cast<double>(length);
    const cf_t   root(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)));
    for (std::size_t start = 0; start < size; start += length) {
      cf_t factor(1.0F, 0.0F);
      for (std::size_t k = 0; k != length / 2; ++k) {
        const cf_t even              = data[start + k];
        const cf_t odd               = data[start + k + length / 2] * factor;
        data[start + k]              = even + odd;
        data[start + k + length / 2] = even - odd;
        factor *= root;
      }
    }
  }
}

unsigned isac_processing::transform_size(unsigned size) noexcept
{
  unsigned out = 16;
  while (out < size) {
    out <<= 1U;
  }
  return out;
}

bool isac_processing::power_spectrum(span<const uint8_t> grid,
                                     e3ap_element_type   type,
                                     float               scale,
                                     unsigned            nof_ports,
                                     unsigned            nof_symbols,
                                     unsigned            nof_subcarriers,
                                     unsigned            bin,
                                     std::vector<float>& power)
{
  const std::size_t element = type == e3ap_element_type::complex_fp32   ? 8U
                              : type == e3ap_element_type::complex_bf16 ? 4U
                                                                        : 0U;
  const std::size_t count   = static_cast<std::size_t>(nof_ports) * nof_symbols * nof_subcarriers;
  if (element == 0 || bin == 0 || nof_ports == 0 || count == 0 || grid.size() != count * element ||
      nof_subcarriers % bin != 0) {
    return false;
  }
  const unsigned nof_bins = nof_subcarriers / bin;
  power.assign(static_cast<std::size_t>(nof_symbols) * nof_bins, 0.0F);
  const float weight = scale * scale / static_cast<float>(nof_ports * bin);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      const uint8_t* row =
          grid.data() + (static_cast<std::size_t>(port) * nof_symbols + symbol) * nof_subcarriers * element;
      float* out = power.data() + static_cast<std::size_t>(symbol) * nof_bins;
      for (unsigned k = 0; k != nof_subcarriers; ++k) {
        float re;
        float im;
        if (element == 8) {
          std::memcpy(&re, row + k * 8U, 4);
          std::memcpy(&im, row + k * 8U + 4, 4);
        } else {
          uint16_t raw[2];
          std::memcpy(raw, row + k * 4U, 4);
          re = bf16_to_float(raw[0]);
          im = bf16_to_float(raw[1]);
        }
        out[k / bin] += (re * re + im * im) * weight;
      }
    }
  }
  return true;
}

void isac_processing::impulse_response(span<const cf_t>   frequency_response,
                                       unsigned           nof_pairs,
                                       unsigned           nof_tones,
                                       unsigned           nof_fft,
                                       unsigned           nof_delay_bins,
                                       bool               windowed,
                                       std::vector<cf_t>& response)
{
  response.assign(static_cast<std::size_t>(nof_pairs) * nof_delay_bins, cf_t{});
  std::vector<cf_t>  work(nof_fft);
  std::vector<float> window(nof_tones, 1.0F);
  double             gain = 0.0;
  for (unsigned k = 0; k != nof_tones; ++k) {
    if (windowed) {
      window[k] = hann(k, nof_tones);
    }
    gain += window[k];
  }
  const float scale = static_cast<float>(1.0 / gain);
  for (unsigned pair = 0; pair != nof_pairs; ++pair) {
    std::fill(work.begin(), work.end(), cf_t{});
    for (unsigned k = 0; k != nof_tones; ++k) {
      work[k] = frequency_response[static_cast<std::size_t>(pair) * nof_tones + k] * window[k];
    }
    fft(work, true);
    for (unsigned d = 0; d != nof_delay_bins; ++d) {
      response[static_cast<std::size_t>(pair) * nof_delay_bins + d] = work[d] * scale;
    }
  }
}

void isac_processing::delay_doppler_map(span<const std::vector<cf_t>> history,
                                        unsigned                      nof_pairs,
                                        unsigned                      nof_delay_bins,
                                        std::vector<float>&           map,
                                        std::vector<cf_t>*            spectra)
{
  const unsigned nof_doppler = history.size();
  map.assign(static_cast<std::size_t>(nof_doppler) * nof_delay_bins, 0.0F);
  if (spectra != nullptr) {
    spectra->assign(static_cast<std::size_t>(nof_pairs) * nof_doppler * nof_delay_bins, cf_t{});
  }
  std::vector<cf_t>  work(nof_doppler);
  std::vector<float> window(nof_doppler);
  double             gain = 0.0;
  for (unsigned m = 0; m != nof_doppler; ++m) {
    window[m] = hann(m, nof_doppler);
    gain += window[m];
  }
  const float scale = static_cast<float>(1.0 / gain);
  for (unsigned pair = 0; pair != nof_pairs; ++pair) {
    for (unsigned d = 0; d != nof_delay_bins; ++d) {
      for (unsigned m = 0; m != nof_doppler; ++m) {
        work[m] = history[m][static_cast<std::size_t>(pair) * nof_delay_bins + d] * window[m];
      }
      fft(work, false);
      for (unsigned m = 0; m != nof_doppler; ++m) {
        // Bin zero of the output is the most negative Doppler shift.
        const unsigned bin   = (m + nof_doppler / 2) % nof_doppler;
        const cf_t     value = work[m] * scale;
        map[static_cast<std::size_t>(bin) * nof_delay_bins + d] += std::norm(value);
        if (spectra != nullptr) {
          (*spectra)[(static_cast<std::size_t>(pair) * nof_doppler + bin) * nof_delay_bins + d] = value;
        }
      }
    }
  }
}

void isac_processing::angle_spectrum(span<const cf_t>    snapshots,
                                     unsigned            nof_rx_ports,
                                     unsigned            nof_snapshots,
                                     const linear_array& array,
                                     unsigned            nof_angles,
                                     std::vector<float>& spectrum)
{
  spectrum.assign(nof_angles, 0.0F);
  const unsigned nof_groups   = array.cross_polarised ? 2 : 1;
  const unsigned nof_elements = nof_rx_ports / nof_groups;
  if (nof_elements == 0 || nof_snapshots == 0 || nof_angles < 2) {
    return;
  }
  // The scan is a quadratic form of the covariance of the elements, one covariance per polarisation.
  std::vector<std::complex<double>> covariance(static_cast<std::size_t>(nof_elements) * nof_elements);
  for (unsigned group = 0; group != nof_groups; ++group) {
    std::fill(covariance.begin(), covariance.end(), std::complex<double>{});
    for (unsigned a = 0; a != nof_elements; ++a) {
      const cf_t* row_a = snapshots.data() + static_cast<std::size_t>(a * nof_groups + group) * nof_snapshots;
      for (unsigned b = a; b != nof_elements; ++b) {
        const cf_t* row_b = snapshots.data() + static_cast<std::size_t>(b * nof_groups + group) * nof_snapshots;
        std::complex<double> sum{};
        for (unsigned k = 0; k != nof_snapshots; ++k) {
          sum += std::complex<double>(row_a[k]) * std::conj(std::complex<double>(row_b[k]));
        }
        covariance[a * nof_elements + b] = sum / static_cast<double>(nof_snapshots);
        covariance[b * nof_elements + a] = std::conj(covariance[a * nof_elements + b]);
      }
    }
    for (unsigned angle = 0; angle != nof_angles; ++angle) {
      const double         degrees = -90.0 + 180.0 * angle / (nof_angles - 1);
      const double         sine    = std::sin(degrees * pi / 180.0);
      std::complex<double> value{};
      for (unsigned a = 0; a != nof_elements; ++a) {
        for (unsigned b = 0; b != nof_elements; ++b) {
          value += std::conj(std::complex<double>(steering(array, a, sine))) * covariance[a * nof_elements + b] *
                   std::complex<double>(steering(array, b, sine));
        }
      }
      spectrum[angle] +=
          static_cast<float>(value.real() / (static_cast<double>(nof_elements) * nof_elements * nof_groups));
    }
  }
}

double isac_processing::peak_angle(span<const float> spectrum) noexcept
{
  if (spectrum.size() < 2) {
    return 0.0;
  }
  const std::size_t best = std::max_element(spectrum.begin(), spectrum.end()) - spectrum.begin();
  const double      step = 180.0 / static_cast<double>(spectrum.size() - 1);
  double            fine = 0.0;
  if (best != 0 && best + 1 != spectrum.size()) {
    fine = vertex(spectrum[best - 1], spectrum[best], spectrum[best + 1]);
  }
  return -90.0 + (static_cast<double>(best) + fine) * step;
}

float isac_processing::noise_floor(std::vector<float>& values) noexcept
{
  if (values.empty()) {
    return 0.0F;
  }
  const auto middle = values.begin() + values.size() / 2;
  std::nth_element(values.begin(), middle, values.end());
  return *middle;
}

void isac_processing::detect_emitters(span<const float>            power,
                                      unsigned                     nof_symbols,
                                      unsigned                     nof_blocks,
                                      span<const uint8_t>          expected_use,
                                      double                       block_hz,
                                      double                       threshold_db,
                                      std::vector<isac_detection>& detections)
{
  // Mean power of each block over the symbols in which the scheduler planned nothing on it.
  const bool         planned = expected_use.size() == static_cast<std::size_t>(nof_symbols) * nof_blocks;
  std::vector<float> level(nof_blocks, -1.0F);
  std::vector<float> candidates;
  for (unsigned block = 0; block != nof_blocks; ++block) {
    double   sum   = 0.0;
    unsigned count = 0;
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      const std::size_t at = static_cast<std::size_t>(symbol) * nof_blocks + block;
      if (planned && expected_use[at] != isac_expected_use_planned_empty &&
          expected_use[at] != isac_expected_use_reserved_quiet) {
        continue;
      }
      sum += power[at];
      ++count;
    }
    if (count != 0) {
      level[block] = static_cast<float>(sum / count);
      candidates.push_back(level[block]);
    }
  }
  if (candidates.size() < 4) {
    return;
  }
  const double floor = noise_floor(candidates);
  if (floor <= 0.0) {
    return;
  }
  const double limit = floor * std::pow(10.0, threshold_db / 10.0);
  for (unsigned block = 0; block != nof_blocks && detections.size() < maximum_detections;) {
    if (level[block] < limit) {
      ++block;
      continue;
    }
    unsigned end  = block;
    double   sum  = 0.0;
    double   peak = 0.0;
    while (end != nof_blocks && level[end] >= limit) {
      sum += level[end];
      peak = std::max<double>(peak, level[end]);
      ++end;
    }
    isac_detection detection;
    detection.kind                  = isac_detection_kind::emitter;
    detection.frequency_offset_hz   = (0.5 * (block + end) - 0.5 * nof_blocks) * block_hz;
    detection.occupied_bandwidth_hz = (end - block) * block_hz;
    detection.power_db              = to_db(sum);
    detection.snr_db                = to_db(peak / floor);
    detection.confidence            = confidence_of(*detection.snr_db, threshold_db);
    detections.push_back(detection);
    block = end;
  }
}

void isac_processing::detect_paths(span<const cf_t>             response,
                                   unsigned                     nof_rx_ports,
                                   unsigned                     nof_tx_ports,
                                   unsigned                     nof_delay_bins,
                                   double                       delay_step,
                                   double                       threshold_db,
                                   const linear_array*          array,
                                   bool                         wraps,
                                   std::vector<isac_detection>& detections)
{
  const unsigned nof_pairs = nof_rx_ports * nof_tx_ports;
  if (nof_pairs == 0 || nof_delay_bins < 4) {
    return;
  }
  std::vector<float> power(nof_delay_bins, 0.0F);
  for (unsigned pair = 0; pair != nof_pairs; ++pair) {
    for (unsigned d = 0; d != nof_delay_bins; ++d) {
      power[d] += std::norm(response[static_cast<std::size_t>(pair) * nof_delay_bins + d]) / nof_pairs;
    }
  }
  std::vector<float> sorted = power;
  const double       floor  = noise_floor(sorted);
  const double       peak   = *std::max_element(power.begin(), power.end());
  if (floor <= 0.0 || peak <= 0.0) {
    return;
  }
  const double limit =
      std::max(floor * std::pow(10.0, threshold_db / 10.0), peak * std::pow(10.0, -path_dynamic_range_db / 10.0));
  std::vector<cf_t> ports(nof_rx_ports);
  for (unsigned d = 0; d != nof_delay_bins && detections.size() < maximum_detections; ++d) {
    // The response is periodic: the neighbours of the first and the last bin are each other.
    const float left  = power[(d + nof_delay_bins - 1) % nof_delay_bins];
    const float right = power[(d + 1) % nof_delay_bins];
    if (power[d] < limit || power[d] < left || power[d] <= right) {
      continue;
    }
    const double fine = vertex(to_db(left), to_db(power[d]), to_db(right));
    // The second half of a whole response holds the paths that arrive before the delay that the RAN removed.
    const double   bin = (wraps && d >= nof_delay_bins / 2 ? static_cast<double>(d) - nof_delay_bins : d) + fine;
    isac_detection detection;
    detection.kind       = isac_detection_kind::target;
    detection.delay_ns   = bin * delay_step * 1e9;
    detection.range_m    = bin * delay_step * speed_of_light;
    detection.power_db   = to_db(power[d] / peak);
    detection.snr_db     = to_db(power[d] / floor);
    detection.confidence = confidence_of(*detection.snr_db, threshold_db);
    if (array != nullptr && nof_rx_ports > 1) {
      for (unsigned rx = 0; rx != nof_rx_ports; ++rx) {
        ports[rx] = response[static_cast<std::size_t>(rx) * nof_tx_ports * nof_delay_bins + d];
      }
      detection.azimuth_deg = angle_of(ports, *array);
    }
    detections.push_back(detection);
  }
}

void isac_processing::detect_moving_paths(span<const float>            map,
                                          span<const cf_t>             spectra,
                                          unsigned                     nof_rx_ports,
                                          unsigned                     nof_tx_ports,
                                          unsigned                     nof_doppler_bins,
                                          unsigned                     nof_delay_bins,
                                          double                       delay_step,
                                          double                       doppler_step,
                                          double                       wavelength,
                                          double                       threshold_db,
                                          const linear_array*          array,
                                          bool                         wraps,
                                          std::vector<isac_detection>& detections)
{
  if (nof_doppler_bins < 2 || nof_delay_bins < 4 ||
      map.size() != static_cast<std::size_t>(nof_doppler_bins) * nof_delay_bins) {
    return;
  }
  std::vector<float> sorted(map.begin(), map.end());
  const double       floor = noise_floor(sorted);
  const double       peak  = *std::max_element(map.begin(), map.end());
  if (floor <= 0.0 || peak <= 0.0) {
    return;
  }
  const double limit =
      std::max(floor * std::pow(10.0, threshold_db / 10.0), peak * std::pow(10.0, -path_dynamic_range_db / 10.0));
  const auto at = [&](unsigned doppler, unsigned delay) {
    return map[static_cast<std::size_t>(doppler % nof_doppler_bins) * nof_delay_bins + delay % nof_delay_bins];
  };
  std::vector<cf_t> ports(nof_rx_ports);
  for (unsigned v = 0; v != nof_doppler_bins; ++v) {
    for (unsigned d = 0; d != nof_delay_bins && detections.size() < maximum_detections; ++d) {
      const float value = at(v, d);
      if (value < limit) {
        continue;
      }
      // A peak exceeds its eight neighbours; both axes are periodic.
      bool is_peak = true;
      for (int dv = -1; dv <= 1 && is_peak; ++dv) {
        for (int dd = -1; dd <= 1; ++dd) {
          if (dv == 0 && dd == 0) {
            continue;
          }
          const float other = at(v + nof_doppler_bins + dv, d + nof_delay_bins + dd);
          if (other > value || (other == value && (dv < 0 || (dv == 0 && dd < 0)))) {
            is_peak = false;
            break;
          }
        }
      }
      if (!is_peak) {
        continue;
      }
      const double fine_delay   = vertex(to_db(at(v, d + nof_delay_bins - 1)), to_db(value), to_db(at(v, d + 1)));
      const double fine_doppler = vertex(to_db(at(v + nof_doppler_bins - 1, d)), to_db(value), to_db(at(v + 1, d)));
      const double bin = (wraps && d >= nof_delay_bins / 2 ? static_cast<double>(d) - nof_delay_bins : d) + fine_delay;
      isac_detection detection;
      detection.kind       = isac_detection_kind::target;
      detection.delay_ns   = bin * delay_step * 1e9;
      detection.range_m    = bin * delay_step * speed_of_light;
      detection.doppler_hz = (static_cast<double>(v) + fine_doppler - nof_doppler_bins / 2) * doppler_step;
      if (wavelength > 0.0) {
        detection.velocity_mps = *detection.doppler_hz * wavelength;
      }
      detection.power_db   = to_db(value / peak);
      detection.snr_db     = to_db(value / floor);
      detection.confidence = confidence_of(*detection.snr_db, threshold_db);
      if (array != nullptr && nof_rx_ports > 1 &&
          spectra.size() == static_cast<std::size_t>(nof_rx_ports) * nof_tx_ports * map.size()) {
        for (unsigned rx = 0; rx != nof_rx_ports; ++rx) {
          ports[rx] =
              spectra[(static_cast<std::size_t>(rx) * nof_tx_ports * nof_doppler_bins + v) * nof_delay_bins + d];
        }
        detection.azimuth_deg = angle_of(ports, *array);
      }
      detections.push_back(detection);
    }
  }
}
