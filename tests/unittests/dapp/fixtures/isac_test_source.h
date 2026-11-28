// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/portable_data_store.h"
#include "ocudu/dapp/ipc/class_c_publication_encoder.h"
#include "ocudu/dapp/use_cases/v1/spectrum.h"
#include "ocudu/dapp/use_cases/v1/srs_isac.h"
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <limits>
#include <vector>

/// \file
/// \brief Sensing publications for tests of RAN function 12: what the upper PHY publishes into the portable data
/// store, written by the encoder that the PHY route uses.

namespace ocudu::dapp::e3 {

/// Publishes uplink grids and SRS channel estimates of one cell into a portable data store.
class isac_test_source
{
public:
  using cf_t = std::complex<float>;

  explicit isac_test_source(std::shared_ptr<portable_data_store> store_, uint64_t carrier_frequency_hz = 0) :
    store(std::move(store_))
  {
    for (auto* encoder : {&grid_encoder, &sounding_encoder}) {
      ipc::class_c_encoder_config config;
      config.producer_instance      = {0x4953414354455354ULL, 1};
      config.ran_node               = {0x52414e, 1};
      config.host_object_profile    = ipc::class_c_host_object_profile::embedded_payload;
      config.reference_frequency_hz = carrier_frequency_hz;
      *encoder                      = ipc::class_c_publication_encoder::create(config).encoder;
    }
  }

  bool available() const { return grid_encoder != nullptr && sounding_encoder != nullptr; }

  /// Publishes a grid [port][symbol][subcarrier] with the plan of the scheduler for it, [symbol][resource block].
  bool publish_grid(uint32_t                    cell,
                    uint16_t                    sfn,
                    uint16_t                    slot,
                    const std::vector<cf_t>&    grid,
                    unsigned                    nof_ports,
                    unsigned                    nof_symbols,
                    unsigned                    nof_subcarriers,
                    const std::vector<uint8_t>& expected_use = {},
                    uint32_t                    spacing_hz   = 30000)
  {
    ocudu_dapp_spectrum_slot_metadata_v1 metadata{};
    metadata.struct_size     = sizeof(metadata);
    metadata.abi_major       = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.abi_minor       = OCUDU_DAPP_ABI_MINOR_V1;
    metadata.bandwidth_hz    = static_cast<uint64_t>(nof_subcarriers) * spacing_hz;
    metadata.rx_ports        = nof_ports;
    metadata.symbols         = nof_symbols;
    metadata.subcarriers     = nof_subcarriers;
    metadata.amplitude_scale = 1.0F;
    ocudu_dapp_spectrum_input_v1 input{};
    input.invocation           = invocation(cell, sfn, slot);
    input.uplink_resource_grid = tensor(grid.data(),
                                        grid.size() * sizeof(cf_t),
                                        {nof_ports, nof_symbols, nof_subcarriers},
                                        sizeof(cf_t),
                                        OCUDU_DAPP_ELEMENT_CF32_V1);
    if (!expected_use.empty()) {
      metadata.flags                  = OCUDU_DAPP_SPECTRUM_FLAG_EXPECTED_UL_USE_COMPLETE_V1;
      metadata.source_plan_generation = sequence + 1;
      input.scheduled_re_mask         = tensor(
          expected_use.data(), expected_use.size(), {nof_symbols, nof_subcarriers / 12}, 1, OCUDU_DAPP_ELEMENT_U8_V1);
      input.scheduled_re_mask.layout_id             = OCUDU_DAPP_LAYOUT_EXPECTED_UL_USE_SYMBOL_PRB_U8_V1;
      input.scheduled_re_mask.layout_version        = 1;
      input.scheduled_re_mask.allocation_generation = metadata.source_plan_generation;
    }
    input.slot_metadata   = typed(OCUDU_DAPP_METADATA_SPECTRUM_SLOT_V1, metadata);
    input.source_sequence = ++sequence;
    const auto encoded    = grid_encoder->encode(input, route_epoch, now_ns());
    if (!encoded) {
      last_error = ipc::to_string(encoded.error);
      return false;
    }
    return publish(OCUDU_DAPP_INTERFACE_SPECTRUM_V1, cell, encoded.metadata, grid.data(), grid.size() * sizeof(cf_t));
  }

  /// Publishes a channel estimate [rx port][tx port][tone].
  bool publish_sounding(uint32_t                 cell,
                        uint16_t                 sfn,
                        uint16_t                 slot,
                        uint16_t                 rnti,
                        const std::vector<cf_t>& channel,
                        unsigned                 nof_rx_ports,
                        unsigned                 nof_tx_ports,
                        unsigned                 comb_size        = 2,
                        unsigned                 first_subcarrier = 0,
                        int64_t                  removed_delay_ns = 0,
                        uint32_t                 spacing_hz       = 30000,
                        bool                     measured         = true)
  {
    const unsigned                  nof_tones = channel.size() / (nof_rx_ports * nof_tx_ports);
    ocudu_dapp_srs_isac_metadata_v1 metadata{};
    metadata.struct_size           = sizeof(metadata);
    metadata.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    metadata.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
    metadata.srs_resource_id       = 1;
    metadata.srs_config_id         = 1;
    metadata.rx_ports              = nof_rx_ports;
    metadata.tx_ports              = nof_tx_ports;
    metadata.comb_size             = comb_size;
    metadata.first_subcarrier      = first_subcarrier;
    metadata.subcarrier_spacing_hz = spacing_hz;
    metadata.frequency_points      = nof_tones;
    metadata.noise_variance        = 0.001F;
    metadata.rsrp_db               = -10.0F;
    metadata.epre_db               = -9.0F;
    metadata.timing_advance_ns     = removed_delay_ns;
    metadata.rnti                  = rnti;
    if (!measured) {
      // An occasion that the estimator of the host did not measure (ocudu_dapp_srs_isac_metadata_v1).
      metadata.noise_variance    = std::numeric_limits<float>::quiet_NaN();
      metadata.rsrp_db           = std::numeric_limits<float>::quiet_NaN();
      metadata.epre_db           = std::numeric_limits<float>::quiet_NaN();
      metadata.timing_advance_ns = OCUDU_DAPP_SRS_ISAC_TA_NOT_MEASURED_V1;
    }
    ocudu_dapp_srs_isac_input_v1 input{};
    input.invocation                       = invocation(cell, sfn, slot);
    input.channel_estimates                = tensor(channel.data(),
                                     channel.size() * sizeof(cf_t),
                                                    {nof_rx_ports, nof_tx_ports, nof_tones},
                                     sizeof(cf_t),
                                     OCUDU_DAPP_ELEMENT_CF32_V1);
    input.channel_estimates.layout_id      = OCUDU_DAPP_LAYOUT_SRS_CHANNEL_RX_TX_FREQUENCY_CF32_V1;
    input.channel_estimates.layout_version = 1;
    input.srs_metadata                     = typed(OCUDU_DAPP_METADATA_SRS_ISAC_V1, metadata);
    input.source_sequence                  = ++sequence;
    const auto encoded                     = sounding_encoder->encode(input, route_epoch, now_ns());
    if (!encoded) {
      last_error = ipc::to_string(encoded.error);
      return false;
    }
    return publish(
        OCUDU_DAPP_INTERFACE_SRS_ISAC_V1, cell, encoded.metadata, channel.data(), channel.size() * sizeof(cf_t));
  }

  std::string last_error;

private:
  static uint64_t now_ns()
  {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
  }

  ocudu_dapp_invocation_v1 invocation(uint32_t cell, uint16_t sfn, uint16_t slot) const
  {
    ocudu_dapp_invocation_v1 out{};
    out.struct_size      = sizeof(out);
    out.abi_major        = OCUDU_DAPP_ABI_MAJOR_V1;
    out.abi_minor        = OCUDU_DAPP_ABI_MINOR_V1;
    out.invocation_id    = sequence + 1;
    out.cell_id          = cell;
    out.radio_time       = {sfn, slot, 1, 0};
    out.input_generation = sequence + 1;
    return out;
  }

  template <typename T>
  static ocudu_dapp_typed_metadata_v1 typed(uint32_t schema, T& value)
  {
    ocudu_dapp_typed_metadata_v1 out{};
    out.struct_size             = sizeof(out);
    out.abi_major               = OCUDU_DAPP_ABI_MAJOR_V1;
    out.abi_minor               = OCUDU_DAPP_ABI_MINOR_V1;
    out.metadata_schema_id      = schema;
    out.metadata_schema_version = 1;
    out.metadata                = {&value, sizeof(value), 0};
    return out;
  }

  ocudu_dapp_tensor_view_v1 tensor(const void*           data,
                                   std::size_t           bytes,
                                   std::vector<uint64_t> dimensions,
                                   std::size_t           element,
                                   uint32_t              type) const
  {
    ocudu_dapp_tensor_view_v1 out{};
    out.struct_size           = sizeof(out);
    out.abi_major             = OCUDU_DAPP_ABI_MAJOR_V1;
    out.abi_minor             = OCUDU_DAPP_ABI_MINOR_V1;
    out.domain                = OCUDU_DAPP_MEM_HOST_V1;
    out.backend_id            = OCUDU_DAPP_BACKEND_HOST_V1;
    out.element_type          = type;
    out.rank                  = dimensions.size();
    out.access                = OCUDU_DAPP_ACCESS_READ_V1 | OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1;
    out.allocation_id         = 7;
    out.allocation_generation = 1;
    out.native_handle         = reinterpret_cast<uintptr_t>(data);
    out.byte_length           = bytes;
    uint64_t stride           = element;
    for (std::size_t i = dimensions.size(); i-- != 0;) {
      out.dimensions[i]   = dimensions[i];
      out.byte_strides[i] = stride;
      stride *= dimensions[i];
    }
    out.lease_token = 1;
    return out;
  }

  bool publish(uint32_t interface, uint32_t cell, span<const uint8_t> metadata, const void* data, std::size_t bytes)
  {
    portable_publication_source source;
    source.interface_id         = interface;
    source.cell_id              = cell;
    source.publication_sequence = sequence;
    source.route_epoch          = route_epoch;
    source.metadata             = metadata;
    source.tensor               = {static_cast<const uint8_t*>(data), bytes};
    const auto result           = store->publish(source);
    last_error                  = "store result " + std::to_string(static_cast<int>(result));
    return result == portable_publish_result::published;
  }

  std::shared_ptr<portable_data_store>              store;
  std::unique_ptr<ipc::class_c_publication_encoder> grid_encoder;
  std::unique_ptr<ipc::class_c_publication_encoder> sounding_encoder;
  uint64_t                                          sequence    = 0;
  uint64_t                                          route_epoch = 0x49534143;
};

/// One propagation path of a synthetic sounding.
struct isac_test_path {
  double delay_s;
  double doppler_hz;
  double azimuth_deg;
  double amplitude;
};

/// \brief Channel estimate [rx][tx=1][tone] of a set of paths at one time, for a uniform linear array.
///
/// A path contributes amplitude * exp(-j2pi f delay) * exp(j2pi doppler t) * exp(-j2pi spacing m sin(azimuth)) at
/// element m: a wave from a positive angle reaches element m later than element zero, which is the convention of
/// the angle axis of the service model and of the direction-of-arrival estimator of the PHY.
inline std::vector<std::complex<float>> isac_test_channel(const std::vector<isac_test_path>& paths,
                                                          unsigned                           nof_rx_ports,
                                                          unsigned                           nof_tones,
                                                          double                             tone_hz,
                                                          double                             time_s,
                                                          double                             spacing_wavelengths = 0.5)
{
  constexpr double                 two_pi = 6.283185307179586476925;
  std::vector<std::complex<float>> out(static_cast<std::size_t>(nof_rx_ports) * nof_tones);
  for (unsigned rx = 0; rx != nof_rx_ports; ++rx) {
    for (unsigned k = 0; k != nof_tones; ++k) {
      std::complex<double> sum{};
      for (const auto& path : paths) {
        const double phase = -two_pi * k * tone_hz * path.delay_s + two_pi * path.doppler_hz * time_s -
                             two_pi * spacing_wavelengths * rx * std::sin(path.azimuth_deg * two_pi / 360.0);
        sum += std::polar(path.amplitude, phase);
      }
      out[static_cast<std::size_t>(rx) * nof_tones + k] = std::complex<float>(sum);
    }
  }
  return out;
}

/// \brief Sensing scene of the synthetic RAN of the test agent.
///
/// A cell of 51 RBs at 30 kHz with four receive ports, half a wavelength apart. In slot 9 of every frame it
/// publishes the uplink grid, in slot 19 the SRS channel estimate of UE 0x4601.
/// - Grid: noise of variance 1e-4 per element; uplink data on RBs 0..15 in every frame and on RBs 16..31 in odd
///   frames; an emitter that the RAN does not schedule on RBs 20..23, 20 dB above the noise, in every frame. The
///   plan travels with the grid as the receiver of a RAN makes it: an RB that a sensing task keeps quiet in the slot
///   carries no uplink data and is planned empty. That it was reserved is for the RAN function to state.
/// - Sounding: two paths, see \c paths.
class isac_synthetic_scene
{
public:
  static constexpr unsigned nof_blocks      = 51;
  static constexpr unsigned nof_subcarriers = nof_blocks * 12;
  static constexpr unsigned nof_symbols     = 14;
  static constexpr unsigned nof_grid_ports  = 2;
  static constexpr unsigned nof_rx_ports    = 4;
  static constexpr unsigned nof_tones       = 306;
  static constexpr double   tone_hz         = 60000.0;
  static constexpr uint64_t carrier_hz      = 3'619'200'000ULL;
  static constexpr uint16_t rnti            = 0x4601;
  static constexpr unsigned emitter_first   = 20;
  static constexpr unsigned emitter_blocks  = 4;

  /// Paths of the sounding: delay, Doppler, azimuth, amplitude. The transform of the function has 512 points, thus
  /// a delay bin of 1 / (512 * 60 kHz) = 32.55 ns.
  static std::vector<isac_test_path> paths()
  {
    const double bin = 1.0 / (512.0 * tone_hz);
    return {{2.0 * bin, 0.0, 10.0, 1.0}, {20.4 * bin, 17.0, -40.0, 0.4}};
  }

  explicit isac_synthetic_scene(std::shared_ptr<portable_data_store> store) : source(std::move(store), carrier_hz) {}

  bool available() const { return source.available(); }

  /// \brief Publishes what the cell observes in a slot.
  /// \param[in] quiet_prbs One entry per RB, nonzero for an RB that a sensing task keeps quiet in the slot.
  void on_slot(uint16_t sfn, uint16_t slot, uint64_t slot_count, const std::vector<uint8_t>& quiet_prbs)
  {
    if (slot == 9) {
      grid.resize(static_cast<std::size_t>(nof_grid_ports) * nof_symbols * nof_subcarriers);
      plan.assign(nof_symbols * nof_blocks, OCUDU_DAPP_UL_USE_PLANNED_EMPTY_V1);
      std::vector<uint8_t> use(nof_blocks, OCUDU_DAPP_UL_USE_PLANNED_EMPTY_V1);
      for (unsigned block = 0; block != nof_blocks; ++block) {
        if (block < quiet_prbs.size() && quiet_prbs[block] != 0) {
          // The scheduler grants nothing on a quiet RB, and the receiver, which makes the plan, sees an RB without a
          // transmission: it does not know why. The RAN function adds that from the sensing state of the cell.
          use[block] = OCUDU_DAPP_UL_USE_PLANNED_EMPTY_V1;
        } else if (block < 16 || (block < 32 && sfn % 2 == 1)) {
          use[block] = OCUDU_DAPP_UL_USE_PUSCH_V1;
        }
      }
      for (unsigned port = 0; port != nof_grid_ports; ++port) {
        for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
          cf_t* row = grid.data() + (static_cast<std::size_t>(port) * nof_symbols + symbol) * nof_subcarriers;
          for (unsigned k = 0; k != nof_subcarriers; ++k) {
            const unsigned block = k / 12;
            cf_t           value(noise(), noise());
            if (use[block] == OCUDU_DAPP_UL_USE_PUSCH_V1) {
              value += std::polar(0.3F, 1.5707963F * static_cast<float>((k + symbol + sfn) % 4));
            }
            if (block >= emitter_first && block < emitter_first + emitter_blocks) {
              value += std::polar(0.1F, 0.37F * static_cast<float>(k) + static_cast<float>(symbol + slot_count % 64));
            }
            row[k] = value;
          }
          std::copy(use.begin(), use.end(), plan.begin() + symbol * nof_blocks);
        }
      }
      static_cast<void>(source.publish_grid(0, sfn, slot, grid, nof_grid_ports, nof_symbols, nof_subcarriers, plan));
    }
    if (slot == 19) {
      auto channel =
          isac_test_channel(paths(), nof_rx_ports, nof_tones, tone_hz, static_cast<double>(slot_count) * 0.5e-3);
      for (auto& value : channel) {
        value += cf_t(noise(), noise());
      }
      static_cast<void>(source.publish_sounding(0, sfn, slot, rnti, channel, nof_rx_ports, 1));
    }
  }

private:
  using cf_t = std::complex<float>;

  /// Deterministic noise of variance 0.5e-4 per component: the sum of four uniform values.
  float noise()
  {
    float sum = 0.0F;
    for (unsigned i = 0; i != 4; ++i) {
      state = state * 1664525U + 1013904223U;
      sum += static_cast<float>(state >> 8U) * (1.0F / 16777216.0F) - 0.5F;
    }
    return sum * 0.012247F;
  }

  isac_test_source     source;
  std::vector<cf_t>    grid;
  std::vector<uint8_t> plan;
  uint32_t             state = 12345;
};

} // namespace ocudu::dapp::e3
