// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

/// \file
/// \brief Sensing benchmark without a radio.
///
/// A synthetic scene with known scatterers and a known emitter is written into uplink resource grids, where the
/// SRS estimator tests and the channel emulator place their channels. The producers of the RAN run on those grids:
/// the SRS estimator of the PHY, the Class-C data router, the portable E3 target and the store. A dApp on SCTP
/// subscribes to RAN function 12 and the benchmark scores what it receives against the scene: delay, Doppler and
/// angle of every path, and the operating points of the emitter detector. The tolerances follow from the waveform;
/// each test states how. The measured values are printed as lines that start with "ISAC-BENCH".

#include "../../unittests/dapp/fixtures/e3_test_peer.h"
#include "../../unittests/dapp/fixtures/sctp_support.h"
#include "../../unittests/dapp/fixtures/synthetic_slot_cell.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include "ocudu/phy/generic_functions/generic_functions_factories.h"
#include "ocudu/phy/support/resource_grid.h"
#include "ocudu/phy/support/resource_grid_reader.h"
#include "ocudu/phy/support/resource_grid_writer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/support/time_alignment_estimator/time_alignment_estimator_factories.h"
#include "ocudu/phy/upper/dapp/upper_phy_dapp_data_router.h"
#include "ocudu/phy/upper/dapp/upper_phy_dapp_portable_e3_target.h"
#include "ocudu/phy/upper/sequence_generators/sequence_generator_factories.h"
#include "ocudu/phy/upper/signal_processors/srs/doa_estimator_configuration.h"
#include "ocudu/phy/upper/signal_processors/srs/doa_estimator_factory.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_configuration.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_factory.h"
#include "ocudu/phy/upper/signal_processors/srs/srs_estimator_result.h"
#include "ocudu/ran/cyclic_prefix.h"
#include "ocudu/ran/srs/srs_information.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include "ocudu/support/math/complex_normal_random.h"
#include <cmath>
#include <gtest/gtest.h>
#include <map>
#include <random>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

// Waveform: 30 kHz subcarriers, 52 RBs, four receive antennas half a wavelength apart, an SRS over the whole
// carrier on every second subcarrier, one sounding per frame.
constexpr subcarrier_spacing scs             = subcarrier_spacing::kHz30;
constexpr double             scs_hz          = 30000.0;
constexpr unsigned           nof_prbs        = 52;
constexpr unsigned           nof_subcarriers = nof_prbs * NOF_SUBCARRIERS_PER_RB;
constexpr unsigned           nof_antennas    = 4;
constexpr double             carrier_hz      = 3.6192e9;
constexpr unsigned           sounding_slots  = 20;
constexpr double             sounding_s      = sounding_slots * 0.5e-3;
constexpr unsigned           nof_soundings   = 16;
constexpr double             two_pi          = 6.283185307179586476925;

// What the waveform resolves. 312 tones 60 kHz apart span 18.72 MHz: a delay resolution of 53.4 ns, sampled by
// the 512-point transform of the function every 32.55 ns. Sixteen soundings 10 ms apart span 160 ms: a Doppler
// resolution, and bin, of 6.25 Hz within +-50 Hz. Four elements half a wavelength apart have a beam of about 26
// degrees at broadside.
constexpr double delay_bin_ns   = 1e9 / (512.0 * 2.0 * scs_hz);
constexpr double doppler_bin_hz = 1.0 / (nof_soundings * sounding_s);

/// One scatterer of the scene.
struct scatterer {
  double delay_ns;
  double doppler_hz;
  double angle_deg;
  double amplitude;
};

/// The scene: a direct path and two reflections, apart by more than one resolution cell in delay and in Doppler.
/// The delays include a common propagation delay of 150 ns. The SRS estimator measures the delay of the sounding
/// and leaves it in its estimate, so the delays of the products count from the uplink timing of the RAN.
const std::vector<scatterer> scene = {
    {150.0, 0.0, -15.0, 1.0},
    {150.0 + 210.0, 18.0, 30.0, 0.5},
    {150.0 + 520.0, -27.0, -40.0, 0.35},
};

class sensing_bench
{
public:
  sensing_bench() :
    store(make_store()), plane(create_slot_control_plane()), cell(*plane, to_du_cell_index(0), slot_point{1, 0, 0})
  {
    // The producers of the RAN, as the DU creates them: the SRS estimator, and a data router whose routes end in the
    // portable E3 targets of the two sensing interfaces.
    auto dft = create_dft_processor_factory_generic();
    estimator =
        create_srs_estimator_generic_factory(
            create_low_papr_sequence_generator_sw_factory(),
            create_time_alignment_estimator_dft_factory(dft),
            create_doa_estimator_factory(
                {.nof_antennas = nof_antennas, .antenna_distance_over_wavelength = 0.5F, .cross_polarized = false}),
            nof_prbs)
            ->create();
    std::vector<upper_phy_dapp_route_binding> routes;
    for (const uint32_t interface : {OCUDU_DAPP_INTERFACE_SPECTRUM_V1, OCUDU_DAPP_INTERFACE_SRS_ISAC_V1}) {
      ipc::class_c_encoder_config encoder;
      encoder.producer_instance      = {0x42454e4348, interface};
      encoder.ran_node               = {0x52414e, 1};
      encoder.host_object_profile    = ipc::class_c_host_object_profile::embedded_payload;
      encoder.reference_frequency_hz = static_cast<uint64_t>(carrier_hz);
      auto target = create_upper_phy_dapp_portable_e3_target({interface, 0x42000000ULL | interface, encoder, store});
      if (!target) {
        throw std::runtime_error("portable target: " + target.detail);
      }
      routes.push_back({{0, 0, 0}, std::move(target.target), interface == OCUDU_DAPP_INTERFACE_SRS_ISAC_V1});
    }
    auto created = create_upper_phy_dapp_data_router(std::move(routes));
    if (!created) {
      throw std::runtime_error("data router: " + created.detail);
    }
    router = std::move(created.router);

    e3ap_sctp_server_config config;
    config.transport.port         = 0;
    config.transport.idle_timeout = std::chrono::seconds(30);
    config.transport.timer_period = std::chrono::milliseconds(1);
    config.slot_control           = plane;
    config.cell_ids               = {0};
    config.isac.enabled           = true;
    config.isac.spectrum_source   = true;
    config.isac.srs_source        = true;
    config.isac.default_interval  = std::chrono::microseconds(0);
    e3ap_isac_config::cell_config context;
    context.cell                        = 0;
    context.carrier_frequency_hz        = static_cast<uint64_t>(carrier_hz);
    context.subcarrier_spacing_hz       = static_cast<uint32_t>(scs_hz);
    context.nof_prbs                    = nof_prbs;
    context.nof_rx_ports                = nof_antennas;
    context.element_spacing_wavelengths = 0.5F;
    config.isac.cells                   = {context};
    server                              = e3ap_sctp_server::create(nullptr, store, config);
    if (!server) {
      throw std::runtime_error("agent: " + server.detail);
    }
    cell.run_slot();
    grid = create_resource_grid_factory()->create(
        nof_antennas, get_nsymb_per_slot(cyclic_prefix::NORMAL), nof_subcarriers);

    srs_resource_configuration resource;
    resource.nof_antenna_ports = srs_resource_configuration::one_two_four_enum::one;
    resource.nof_symbols       = srs_nof_symbols::n1;
    resource.start_symbol      = 13;
    // C_SRS 14 with B_SRS 0: 52 RBs, as per TS 38.211, Table 6.4.1.4.3-1.
    resource.configuration_index = 14;
    resource.sequence_id         = 5;
    resource.bandwidth_index     = 0;
    resource.comb_size           = tx_comb_size::n2;
    resource.comb_offset         = 0;
    resource.cyclic_shift        = 0;
    resource.freq_position       = 0;
    resource.freq_shift          = 0;
    resource.freq_hopping        = 0;
    resource.hopping             = srs_group_or_sequence_hopping::neither;
    resource.periodicity         = srs_resource_configuration::periodicity_and_offset{0, 0};
    srs_config.resource          = resource;
    srs_config.context           = srs_context(0, to_rnti(0x4601));
    srs_config.slot_offset       = 0;
    for (unsigned port = 0; port != nof_antennas; ++port) {
      srs_config.ports.push_back(static_cast<uint8_t>(port));
    }
    info = get_srs_information(resource, 0);
    sequence.resize(info.sequence_length);
    create_low_papr_sequence_generator_sw_factory()->create()->generate(
        sequence, info.sequence_group, info.sequence_number, info.n_cs, info.n_cs_max);
  }

  /// \brief Receives one sounding of the scene and runs the SRS estimator and the SRS route of the data router.
  /// \param[in] index Number of the sounding: its slot, and its time for the Doppler of the scatterers.
  void sound(unsigned index, double noise_variance, std::mt19937& generator)
  {
    complex_normal_distribution<cf_t> noise;
    const float                       noise_std = static_cast<float>(std::sqrt(noise_variance));
    const double                      time_s    = index * sounding_s;
    std::vector<cbf16_t>              received(info.sequence_length);
    grid->set_all_zero();
    for (unsigned antenna = 0; antenna != nof_antennas; ++antenna) {
      for (unsigned i = 0; i != info.sequence_length; ++i) {
        const unsigned       k = info.mapping_initial_subcarrier + i * info.comb_size;
        std::complex<double> channel{};
        for (const auto& path : scene) {
          // A wave from a positive angle reaches antenna i later than antenna 0.
          const double phase = -two_pi * k * scs_hz * path.delay_ns * 1e-9 + two_pi * path.doppler_hz * time_s -
                               two_pi * 0.5 * antenna * std::sin(path.angle_deg * two_pi / 360.0);
          channel += std::polar(path.amplitude, phase);
        }
        received[i] = to_cbf16(cf_t(channel) * sequence[i] + noise_std * noise(generator));
      }
      grid->get_writer().put(antenna, 13, info.mapping_initial_subcarrier, info.comb_size, received);
    }
    srs_config.slot                   = slot_point(to_numerology_value(scs), (100 + index) % NOF_SFNS, 19);
    const srs_estimator_result result = estimator->estimate(grid->get_reader(), srs_config);
    router->publish_srs_isac({0, 0, 0}, grid->get_reader(), srs_config, result);
  }

  /// \brief Receives one uplink slot without traffic and runs the spectrum route of the data router.
  /// \param[in] emitter_power Power per resource element of an emitter on RBs 20..23, relative to full scale.
  void observe(unsigned index, double noise_variance, double emitter_power, std::mt19937& generator)
  {
    complex_normal_distribution<cf_t> noise;
    const float                       noise_std   = static_cast<float>(std::sqrt(noise_variance));
    const unsigned                    nof_symbols = get_nsymb_per_slot(cyclic_prefix::NORMAL);
    std::vector<cbf16_t>              row(nof_subcarriers);
    for (unsigned antenna = 0; antenna != nof_antennas; ++antenna) {
      for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
        for (unsigned k = 0; k != nof_subcarriers; ++k) {
          cf_t value = noise_std * noise(generator);
          if (k / 12 >= 20 && k / 12 < 24) {
            // The emitter is noise-like: a Gaussian signal of the given power.
            value += static_cast<float>(std::sqrt(emitter_power)) * noise(generator);
          }
          row[k] = to_cbf16(value);
        }
        grid->get_writer().put(antenna, symbol, 0, 1, row);
      }
    }
    // The scheduler planned nothing in the slot, and says so.
    plan.assign(nof_symbols * nof_prbs, OCUDU_DAPP_UL_USE_PLANNED_EMPTY_V1);
    router->publish_spectrum({0, 0, 0},
                             grid->get_reader(),
                             slot_point(to_numerology_value(scs), (300 + index) % NOF_SFNS, 9),
                             {plan, nof_symbols, nof_prbs, true});
  }

  e3ap_subscription_request request(uint16_t dapp_id, uint16_t product, const isac_product_config& config) const
  {
    isac_subscription_data data;
    data.configs.push_back(config);
    data.configs.back().telemetry_id  = product;
    auto                      encoded = isac_codec::encode(data);
    e3ap_subscription_request out;
    out.dapp_identifier         = dapp_id;
    out.ran_function_identifier = e3ap_ran_function_isac;
    out.telemetry_identifiers   = {product};
    out.subscription_data       = *encoded.value;
    return out;
  }

  uint16_t port() const { return server.server->port(); }

private:
  /// A store with room for the queues of the dApps of the benchmark.
  static std::shared_ptr<portable_data_store> make_store()
  {
    portable_data_store_config config;
    config.maximum_subscriptions  = 16;
    config.maximum_retained_bytes = 256 * 1024 * 1024;
    config.maximum_object_bytes   = 4 * 1024 * 1024;
    config.maximum_metadata_bytes = 64 * 1024;
    config.minimum_chunk_bytes    = 1024;
    config.maximum_chunk_bytes    = 64 * 1024;
    config.minimum_lease_us       = 100'000;
    config.maximum_lease_us       = 60'000'000;
    return portable_data_store::create(config).first;
  }

  std::shared_ptr<portable_data_store>        store;
  std::shared_ptr<slot_control_plane>         plane;
  synthetic_slot_cell                         cell;
  std::unique_ptr<srs_estimator>              estimator;
  std::shared_ptr<upper_phy_dapp_data_router> router;
  e3ap_sctp_server_create_result              server{nullptr, {}};
  std::unique_ptr<resource_grid>              grid;
  srs_estimator_configuration                 srs_config;
  srs_information                             info;
  std::vector<cf_t>                           sequence;
  std::vector<uint8_t>                        plan;
};

struct received_list {
  uint16_t            subscription_id;
  isac_detection_list list;
  double              removed_delay_ns;
};

/// Reads the next detection list of the association.
std::optional<std::pair<uint16_t, isac_indication>> next(e3_test_peer& peer)
{
  auto indication = peer.next_indication();
  if (!indication) {
    return std::nullopt;
  }
  auto decoded = isac_codec::decode_indication(indication->payload);
  if (!decoded) {
    ADD_FAILURE() << decoded.detail;
    return std::nullopt;
  }
  return std::make_pair(indication->head.subscription_id.value_or(0), std::move(*decoded.value));
}

uint16_t subscribe(e3_test_peer& peer, const e3ap_subscription_request& request)
{
  auto response = peer.request_as<e3ap_subscription_response>(request);
  EXPECT_TRUE(response && response->response_code == e3ap_response_code::positive)
      << (response ? response->detail : "no response");
  return response && response->subscription_id ? *response->subscription_id : 0;
}

/// Error statistics of one quantity of one scatterer.
struct error_stats {
  double   sum_abs = 0;
  double   sum     = 0;
  double   max_abs = 0;
  unsigned count   = 0;

  void add(double error)
  {
    sum_abs += std::abs(error);
    sum += error;
    max_abs = std::max(max_abs, std::abs(error));
    ++count;
  }
  double mean_abs() const { return count != 0 ? sum_abs / count : 0.0; }
  double bias() const { return count != 0 ? sum / count : 0.0; }
};

} // namespace

TEST(isac_sensing_benchmark, the_paths_of_the_scene_are_found_at_their_delay_doppler_and_angle)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  sensing_bench bench;
  e3_test_peer  peer(bench.port(), e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time});
  ASSERT_TRUE(peer.setup());
  peer.set_timeout(std::chrono::seconds(10));

  // The channel product, for the delay that the estimator removed; the paths of every sounding from its impulse
  // response; the paths of every map of sixteen soundings.
  isac_product_config channel;
  const uint16_t      channel_id =
      subscribe(peer, bench.request(peer.dapp_id, isac_product_channel_impulse_response, channel));
  isac_product_config per_sounding;
  per_sounding.detection_source = isac_detection_source::channel_impulse_response;
  per_sounding.threshold_db     = 15.0;
  const uint16_t sounding_id    = subscribe(peer, bench.request(peer.dapp_id, isac_product_detections, per_sounding));

  // A second dApp for the delay-Doppler detector: one subscription names a product once.
  e3_test_peer second(bench.port(), e3ap_capabilities{e3ap_capability::fragmentation, e3ap_capability::radio_time});
  ASSERT_TRUE(second.setup());
  second.set_timeout(std::chrono::seconds(10));
  isac_product_config moving;
  moving.detection_source  = isac_detection_source::delay_doppler_map;
  moving.nof_doppler_bins  = nof_soundings;
  moving.threshold_db      = 15.0;
  const uint16_t moving_id = subscribe(second, bench.request(second.dapp_id, isac_product_detections, moving));
  ASSERT_TRUE(channel_id != 0 && sounding_id != 0 && moving_id != 0);

  // Signal-to-noise ratio of 20 dB per resource element for the direct path.
  constexpr double   noise_variance = 0.01;
  constexpr unsigned nof_trials     = 20;
  std::mt19937       generator(20261118);

  std::vector<error_stats> delay_cir(scene.size()), angle_cir(scene.size());
  std::vector<error_stats> delay_map(scene.size()), doppler_map(scene.size()), angle_map(scene.size());
  unsigned                 missed_cir = 0, false_cir = 0, missed_map = 0, false_map = 0, lists_cir = 0, lists_map = 0;

  const auto score = [](const isac_detection_list& list,
                        double                     removed_ns,
                        bool                       with_doppler,
                        std::vector<error_stats>&  delay,
                        std::vector<error_stats>*  doppler,
                        std::vector<error_stats>&  angle,
                        unsigned&                  missed,
                        unsigned&                  spurious) {
    std::vector<bool> used(list.detections.size(), false);
    for (std::size_t i = 0; i != scene.size(); ++i) {
      // The detection of a scatterer is the one within a resolution cell of it.
      int best = -1;
      for (std::size_t j = 0; j != list.detections.size(); ++j) {
        const auto&  detection = list.detections[j];
        const double delay_ns  = removed_ns + detection.delay_ns.value_or(1e9);
        if (used[j] || std::abs(delay_ns - scene[i].delay_ns) > 53.4 ||
            (with_doppler && std::abs(detection.doppler_hz.value_or(1e9) - scene[i].doppler_hz) > doppler_bin_hz)) {
          continue;
        }
        if (best < 0 || detection.power_db > list.detections[best].power_db) {
          best = static_cast<int>(j);
        }
      }
      if (best < 0) {
        ++missed;
        continue;
      }
      used[best]            = true;
      const auto& detection = list.detections[best];
      delay[i].add(removed_ns + *detection.delay_ns - scene[i].delay_ns);
      if (doppler != nullptr && detection.doppler_hz) {
        (*doppler)[i].add(*detection.doppler_hz - scene[i].doppler_hz);
      }
      if (detection.azimuth_deg) {
        angle[i].add(*detection.azimuth_deg - scene[i].angle_deg);
      }
    }
    spurious += static_cast<unsigned>(std::count(used.begin(), used.end(), false));
  };

  double      removed_ns = 0.0;
  error_stats measured_delay;
  for (unsigned trial = 0; trial != nof_trials; ++trial) {
    for (unsigned index = 0; index != nof_soundings; ++index) {
      bench.sound(trial * nof_soundings + index, noise_variance, generator);
      // The channel product and the detections of this sounding.
      for (unsigned received = 0; received != 2; ++received) {
        auto item = next(peer);
        ASSERT_TRUE(item.has_value()) << "trial " << trial << " sounding " << index;
        if (item->first == channel_id) {
          const auto& product = std::get<isac_channel_product>(item->second.product);
          removed_ns          = product.sounding.removed_delay_ns.value_or(0.0);
          EXPECT_EQ(product.sounding.ue, std::optional<uint16_t>(0x4601));
          // The estimator measures the delay of the sounding, the power-weighted delay of its paths, to its own
          // resolution; it leaves the delay in the estimate.
          measured_delay.add(product.sounding.measured_delay_ns.value_or(0.0) - 150.0);
        } else {
          ASSERT_EQ(item->first, sounding_id);
          const auto& list = std::get<isac_detection_list>(item->second.product);
          // The channel product of the sounding arrives first: both leave in the order of the subscriptions.
          score(list, removed_ns, false, delay_cir, nullptr, angle_cir, missed_cir, false_cir);
          ++lists_cir;
        }
      }
    }
    // One map per sixteen soundings: the history of the detector holds the last sixteen, so the map of this trial
    // is the last list that it sent.
    std::optional<isac_detection_list> last;
    for (unsigned index = 0; index != (trial == 0 ? 1U : nof_soundings); ++index) {
      auto item = next(second);
      ASSERT_TRUE(item.has_value()) << "trial " << trial;
      last = std::get<isac_detection_list>(item->second.product);
    }
    score(*last, removed_ns, true, delay_map, &doppler_map, angle_map, missed_map, false_map);
    ++lists_map;
  }

  for (std::size_t i = 0; i != scene.size(); ++i) {
    std::printf("ISAC-BENCH path %zu (delay %.0f ns, Doppler %+.0f Hz, angle %+.0f deg, %.1f dB): "
                "impulse response: delay error mean %.2f ns max %.2f ns bias %+.2f ns, angle error mean %.2f deg max "
                "%.2f deg; delay-Doppler map: delay error mean %.2f ns max %.2f ns, Doppler error mean %.3f Hz max "
                "%.3f Hz, angle error mean %.2f deg max %.2f deg\n",
                i,
                scene[i].delay_ns,
                scene[i].doppler_hz,
                scene[i].angle_deg,
                20.0 * std::log10(scene[i].amplitude),
                delay_cir[i].mean_abs(),
                delay_cir[i].max_abs,
                delay_cir[i].bias(),
                angle_cir[i].mean_abs(),
                angle_cir[i].max_abs,
                delay_map[i].mean_abs(),
                delay_map[i].max_abs,
                doppler_map[i].mean_abs(),
                doppler_map[i].max_abs,
                angle_map[i].mean_abs(),
                angle_map[i].max_abs);
  }
  std::printf(
      "ISAC-BENCH delay of the sounding measured by the SRS estimator: %+.1f ns from the direct path on average\n",
      measured_delay.bias());
  std::printf("ISAC-BENCH detections: impulse response %u lists, %u paths missed, %u spurious; delay-Doppler map %u "
              "lists, %u paths missed, %u spurious\n",
              lists_cir,
              missed_cir,
              false_cir,
              lists_map,
              missed_map,
              false_map);

  // Every path of every sounding and of every map is found, and nothing else is reported: the paths are more than
  // one resolution cell apart and at least 11 dB above the noise after the processing gain of 312 tones.
  EXPECT_EQ(missed_cir, 0U);
  EXPECT_EQ(missed_map, 0U);
  EXPECT_EQ(false_cir, 0U);
  EXPECT_EQ(false_map, 0U);
  for (std::size_t i = 0; i != scene.size(); ++i) {
    // Delay: the peak of a path is interpolated between bins of 32.55 ns. A quarter of a bin bounds the error of
    // the interpolation and of the side lobes of the other paths, which lie 31 dB below them; the reflections are
    // up to 9 dB weaker than the direct path, which doubles the bound for them.
    const double delay_bound = (i == 0 ? 0.25 : 0.5) * delay_bin_ns;
    EXPECT_LT(delay_cir[i].max_abs, delay_bound) << "path " << i;
    EXPECT_LT(delay_map[i].max_abs, delay_bound) << "path " << i;
    // Doppler: a quarter of the bin of 6.25 Hz, for the same reason.
    EXPECT_LT(doppler_map[i].max_abs, 0.25 * doppler_bin_hz) << "path " << i;
    // Angle: one path per delay-Doppler cell on four elements. At 20 dB and more after the processing gain the
    // error of a single plane wave is a small fraction of the 26 degree beam: three degrees bound it, also for
    // the reflections under the leakage of the direct path. Per sounding, without the separation in Doppler, the
    // paths leak into each other in delay only: five degrees.
    EXPECT_LT(angle_map[i].max_abs, 3.0) << "path " << i;
    EXPECT_LT(angle_cir[i].max_abs, 5.0) << "path " << i;
  }
}

TEST(isac_sensing_benchmark, the_emitter_detector_operates_on_the_curve_that_its_statistic_predicts)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  sensing_bench bench;
  // One dApp per threshold of the detector: each subscribes to the detections of the same grids.
  const std::vector<double>                  thresholds = {0.25, 0.5, 0.75, 1.0, 1.5};
  std::vector<std::unique_ptr<e3_test_peer>> peers;
  for (const double threshold : thresholds) {
    peers.push_back(std::make_unique<e3_test_peer>(bench.port(), e3ap_capabilities{e3ap_capability::fragmentation}));
    ASSERT_TRUE(peers.back()->setup());
    peers.back()->set_timeout(std::chrono::seconds(10));
    isac_product_config config;
    config.detection_source = isac_detection_source::power_spectrum;
    config.threshold_db     = threshold;
    ASSERT_NE(subscribe(*peers.back(), bench.request(peers.back()->dapp_id, isac_product_detections, config)), 0);
  }

  // Emitter levels per resource element relative to the noise: none, -10 dB and -6 dB.
  const std::vector<double> levels_db      = {-200.0, -10.0, -6.0};
  constexpr double          noise_variance = 1e-4;
  constexpr unsigned        nof_trials     = 300;
  std::mt19937              generator(18112026);
  // Fraction of the trials of each level in which each threshold reported an emitter on RBs 20..23, or, without an
  // emitter, anywhere.
  std::vector<std::vector<unsigned>> hits(levels_db.size(), std::vector<unsigned>(thresholds.size(), 0));
  unsigned                           observation = 0;
  for (std::size_t level = 0; level != levels_db.size(); ++level) {
    const double emitter_power =
        levels_db[level] < -100.0 ? 0.0 : noise_variance * std::pow(10.0, levels_db[level] / 10.0);
    for (unsigned trial = 0; trial != nof_trials; ++trial) {
      bench.observe(observation++, noise_variance, emitter_power, generator);
      for (std::size_t t = 0; t != thresholds.size(); ++t) {
        auto item = next(*peers[t]);
        ASSERT_TRUE(item.has_value()) << "level " << level << " trial " << trial;
        const auto& list  = std::get<isac_detection_list>(item->second.product);
        bool        found = false;
        for (const auto& detection : list.detections) {
          const double centre_rb = *detection.frequency_offset_hz / (12.0 * scs_hz) + 0.5 * nof_prbs;
          const double width_rb  = *detection.occupied_bandwidth_hz / (12.0 * scs_hz);
          const bool   overlaps  = centre_rb + 0.5 * width_rb > 20.0 && centre_rb - 0.5 * width_rb < 24.0;
          found                  = found || level == 0 || overlaps;
        }
        hits[level][t] += found ? 1 : 0;
      }
    }
  }

  // Model: the statistic of an RB is its mean power over 4 antennas x 14 symbols x 12 subcarriers = 672 elements,
  // relative to the median over the RBs. Its relative standard deviation is 1 / sqrt(672) = 3.9 %. An RB without an
  // emitter exceeds a threshold of T dB with probability Q((10^(T/10) - 1) * sqrt(672)); a slot of 52 RBs has a false
  // alarm when any does. An RB with an emitter of relative power p has mean 1 + p and exceeds the threshold with
  // probability Q((10^(T/10) - 1 - p) * sqrt(672) / (1 + p)); the emitter is found when any of its four RBs does.
  const auto q = [](double x) { return 0.5 * std::erfc(x / std::sqrt(2.0)); };
  for (std::size_t t = 0; t != thresholds.size(); ++t) {
    const double ratio             = std::pow(10.0, thresholds[t] / 10.0);
    const double model_false_alarm = 1.0 - std::pow(1.0 - q((ratio - 1.0) * std::sqrt(672.0)), nof_prbs);
    std::printf("ISAC-BENCH emitter threshold %.2f dB: false alarm %.3f (model %.3f)",
                thresholds[t],
                static_cast<double>(hits[0][t]) / nof_trials,
                model_false_alarm);
    // 300 trials estimate a probability to +-3 sigma = +-0.09 at worst; the median floor of 52 RBs adds 0.5 % of
    // level error, which moves the steep part of the curve by up to 0.1.
    EXPECT_NEAR(static_cast<double>(hits[0][t]) / nof_trials, model_false_alarm, 0.2) << "threshold " << thresholds[t];
    for (std::size_t level = 1; level != levels_db.size(); ++level) {
      const double p     = std::pow(10.0, levels_db[level] / 10.0);
      const double block = q((ratio - 1.0 - p) * std::sqrt(672.0) / (1.0 + p));
      const double model = 1.0 - std::pow(1.0 - block, 4);
      const double rate  = static_cast<double>(hits[level][t]) / nof_trials;
      std::printf(", detection at %.0f dB %.3f (model %.3f)", levels_db[level], rate, model);
      EXPECT_NEAR(rate, model, 0.2) << "threshold " << thresholds[t] << " level " << levels_db[level];
    }
    std::printf("\n");
    // The curve is monotonic: a higher threshold detects less, with and without an emitter.
    if (t != 0) {
      for (std::size_t level = 0; level != levels_db.size(); ++level) {
        EXPECT_LE(hits[level][t], hits[level][t - 1] + 15) << "threshold " << thresholds[t] << " level " << level;
      }
    }
  }
  // At the threshold of 1 dB the detector has no false alarm in 300 slots and finds the emitter at -6 dB in at
  // least 8 slots of 10 (the model says 9).
  EXPECT_LE(hits[0][3], 2U);
  EXPECT_GE(hits[2][3], 240U);
}
