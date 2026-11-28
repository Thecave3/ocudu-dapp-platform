// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include <complex>
#include <vector>

/// \file
/// \brief Signal processing behind the derived products of E3SM-ISAC. It runs on the worker of the E3 agent.

namespace ocudu::dapp::e3::isac_processing {

using cf_t = std::complex<float>;

/// Speed of light in metres per second.
constexpr double speed_of_light = 299792458.0;

/// Computes the discrete Fourier transform of a power-of-two number of samples in place, without normalisation.
void fft(span<cf_t> data, bool inverse) noexcept;

/// Returns the smallest power of two that is not below \c size and not below 16.
unsigned transform_size(unsigned size) noexcept;

/// \brief Computes the received power per symbol and frequency bin, averaged over the receive ports.
/// \param[in] grid       Elements [port][symbol][subcarrier] of type \c type.
/// \param[in] bin        Subcarriers per bin: one, or twelve for a resource block.
/// \return False if the element type is not complex bfloat16 or complex float, or the sizes disagree.
bool power_spectrum(span<const uint8_t> grid,
                    e3ap_element_type   type,
                    float               scale,
                    unsigned            nof_ports,
                    unsigned            nof_symbols,
                    unsigned            nof_subcarriers,
                    unsigned            bin,
                    std::vector<float>& power);

/// \brief Computes the impulse response of each port pair from its frequency response.
///
/// The inverse transform has \c nof_fft points and is scaled by the number of tones, thus a path of gain g peaks at g.
/// \param[in] windowed Applies a Hann window over the tones, which widens a path and lowers its side lobes to -31 dB.
/// \param[out] response Elements [pair][delay], \c nof_delay_bins per pair.
void impulse_response(span<const cf_t>   frequency_response,
                      unsigned           nof_pairs,
                      unsigned           nof_tones,
                      unsigned           nof_fft,
                      unsigned           nof_delay_bins,
                      bool               windowed,
                      std::vector<cf_t>& response);

/// \brief Computes the power per Doppler and delay bin from consecutive impulse responses.
/// \param[in] history   \c nof_observations responses, oldest first, each [pair][delay] with \c nof_delay_bins.
/// \param[out] map      Elements [doppler][delay]; Doppler bin zero is the most negative shift.
/// \param[out] spectra  If not null, the complex Doppler spectra [pair][doppler][delay] behind the map.
void delay_doppler_map(span<const std::vector<cf_t>> history,
                       unsigned                      nof_pairs,
                       unsigned                      nof_delay_bins,
                       std::vector<float>&           map,
                       std::vector<cf_t>*            spectra = nullptr);

/// Geometry of a uniform linear array, as far as the angle estimate needs it.
struct linear_array {
  /// Distance between elements in wavelengths.
  double spacing_wavelengths{0.5};
  /// Ports 2i and 2i+1 share an element.
  bool cross_polarised{false};
};

/// \brief Computes the conventional (Bartlett) beam scan over \c nof_angles angles between -90 and +90 degrees.
/// \param[in] snapshots Elements [rx port][snapshot].
/// \param[out] spectrum Power per angle, normalised so that one plane wave of unit power per port peaks at one.
void angle_spectrum(span<const cf_t>    snapshots,
                    unsigned            nof_rx_ports,
                    unsigned            nof_snapshots,
                    const linear_array& array,
                    unsigned            nof_angles,
                    std::vector<float>& spectrum);

/// Returns the angle in degrees of the largest value of an angle spectrum, refined between its bins.
double peak_angle(span<const float> spectrum) noexcept;

/// Returns the median of the values, which the detectors take as the noise floor. The values are reordered.
float noise_floor(std::vector<float>& values) noexcept;

/// \brief Finds the emitters: runs of resource blocks, planned empty, whose power exceeds the noise floor.
/// \param[in] power        Power [symbol][resource block].
/// \param[in] expected_use Use per symbol and resource block, or empty when the plan is unknown: every block is then
///                         a candidate.
/// \param[in] block_hz     Width of a resource block.
void detect_emitters(span<const float>            power,
                     unsigned                     nof_symbols,
                     unsigned                     nof_blocks,
                     span<const uint8_t>          expected_use,
                     double                       block_hz,
                     double                       threshold_db,
                     std::vector<isac_detection>& detections);

/// \brief Finds the propagation paths in the windowed impulse responses of the port pairs of one sounding.
/// \param[in] response   Elements [rx][tx][delay].
/// \param[in] delay_step Seconds per delay bin.
/// \param[in] array      Geometry for the angle of each path, or null when it is not known.
/// \param[in] wraps      The response covers the whole unambiguous delay: its second half holds negative delays.
void detect_paths(span<const cf_t>             response,
                  unsigned                     nof_rx_ports,
                  unsigned                     nof_tx_ports,
                  unsigned                     nof_delay_bins,
                  double                       delay_step,
                  double                       threshold_db,
                  const linear_array*          array,
                  bool                         wraps,
                  std::vector<isac_detection>& detections);

/// \brief Finds the paths in a delay-Doppler map.
/// \param[in] spectra      Complex Doppler spectra [rx][tx][doppler][delay] of the map, for the angle of each path.
/// \param[in] doppler_step Hertz per Doppler bin. Bin \c nof_doppler_bins / 2 is zero shift.
/// \param[in] wavelength   Metres, or zero when the carrier is not known.
void detect_moving_paths(span<const float>            map,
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
                         std::vector<isac_detection>& detections);

} // namespace ocudu::dapp::e3::isac_processing
