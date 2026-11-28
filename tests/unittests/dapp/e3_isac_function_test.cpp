// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "fixtures/e3_test_peer.h"
#include "fixtures/isac_test_source.h"
#include "fixtures/sanitized_build.h"
#include "fixtures/sctp_support.h"
#include "fixtures/synthetic_slot_cell.h"
#include "ocudu/dapp/e3/e3ap_sctp_server.h"
#include "ocudu/dapp/e3/e3sm_isac.h"
#include "ocudu/scheduler/dapp/quiet_reservation.h"
#include "ocudu/scheduler/slot_control/slot_control.h"
#include <gtest/gtest.h>
#include <random>
#include <thread>

using namespace ocudu;
using namespace ocudu::dapp;
using namespace ocudu::dapp::e3;

namespace {

using cf_t = std::complex<float>;

constexpr unsigned nof_blocks      = 51;
constexpr unsigned nof_subcarriers = nof_blocks * 12;
constexpr unsigned nof_symbols     = 14;
constexpr uint64_t carrier_hz      = 3'619'200'000ULL;

/// E3 agent with RAN function 12 over a store that the test publishes into.
struct isac_bench {
  explicit isac_bench(bool                                       spectrum     = true,
                      bool                                       srs          = true,
                      bool                                       array        = true,
                      bool                                       tasks        = false,
                      std::shared_ptr<quiet_reservation_manager> reservations = {}) :
    store(make_test_store()),
    source(store, carrier_hz),
    plane(create_slot_control_plane()),
    cell(*plane, to_du_cell_index(0), slot_point{1, 200, 0})
  {
    e3ap_sctp_server_config config;
    config.transport.port         = 0;
    config.transport.idle_timeout = std::chrono::seconds(5);
    config.transport.timer_period = std::chrono::milliseconds(1);
    config.slot_control           = plane;
    config.cell_ids               = {0};
    config.isac.enabled           = true;
    config.isac.spectrum_source   = spectrum;
    config.isac.srs_source        = srs;
    config.isac.default_interval  = std::chrono::microseconds(0);
    config.isac.reservations      = std::move(reservations);
    e3ap_isac_config::cell_config context;
    context.cell                  = 0;
    context.pci                   = 1;
    context.carrier_frequency_hz  = carrier_hz;
    context.subcarrier_spacing_hz = 30000;
    context.nof_prbs              = nof_blocks;
    context.nof_rx_ports          = 4;
    if (array) {
      context.element_spacing_wavelengths = 0.5F;
    }
    config.isac.cells = {context};
    if (tasks) {
      // A lead of two slots for the mailbox and of eight for the grants on their way to the air; at most a tenth of
      // the uplink muted over 100 slots.
      config.isac.tasks_enabled          = true;
      config.isac.minimum_lead_slots     = 2;
      config.isac.air_lead_slots         = 8;
      config.isac.budget_window_slots    = 100;
      config.isac.maximum_muted_permille = 100;
      config.isac.maximum_quiet_prbs     = 16;
      config.isac.configured_schedule    = {200, 9, 1};
    }
    created = e3ap_sctp_server::create(nullptr, store, config);
    cell.run_slot();
  }

  e3ap_subscription_request
  request(uint16_t dapp_id, std::vector<uint16_t> ids, const isac_subscription_data& data = {})
  {
    e3ap_subscription_request out;
    out.dapp_identifier         = dapp_id;
    out.ran_function_identifier = e3ap_ran_function_isac;
    out.telemetry_identifiers   = std::move(ids);
    if (!data.configs.empty()) {
      auto encoded = isac_codec::encode(data);
      EXPECT_TRUE(encoded) << encoded.detail;
      out.subscription_data = *encoded.value;
    }
    return out;
  }

  e3ap_dapp_control_action task(uint16_t dapp_id, const isac_task_request& request, uint16_t control_id) const
  {
    auto encoded = isac_codec::encode(request);
    EXPECT_TRUE(encoded) << encoded.detail;
    e3ap_dapp_control_action action;
    action.dapp_identifier         = dapp_id;
    action.ran_function_identifier = e3ap_ran_function_isac;
    action.control_identifier      = control_id;
    action.action_data             = encoded ? *encoded.value : std::vector<uint8_t>{0};
    action.request_ack             = true;
    return action;
  }

  e3ap_dapp_control_action quiet_window(uint16_t dapp_id, uint16_t first_prb, uint16_t nof_prbs) const
  {
    isac_task_request request;
    request.cell = 0;
    request.task = nof_prbs != 0 ? isac_quiet_window{{{first_prb, nof_prbs}}, isac_quietness::no_new_uplink_data}
                                 : isac_quiet_window{};
    return task(dapp_id, request, isac_task_quiet_window);
  }

  /// Posts a control and returns once the agent handed it to its function.
  uint32_t post(e3_test_peer& peer, const e3ap_dapp_control_action& control)
  {
    const uint64_t before = created.server->metrics().control_requests;
    const uint32_t id     = peer.post(control);
    EXPECT_NE(id, 0U);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (created.server->metrics().control_requests == before && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return id;
  }

  slot_clock_reading now() const
  {
    slot_clock_reading reading;
    EXPECT_TRUE(plane->cell(to_du_cell_index(0))->read_clock(reading));
    return reading;
  }

  /// RBs that the scheduler keeps quiet in the slot \c ahead slots after the one that it decides.
  unsigned quiet_prbs(unsigned ahead) const
  {
    std::vector<uint8_t> mask(nof_blocks, 0);
    plane->cell(to_du_cell_index(0))
        ->mark_quiet_prbs(to_slot_point_extended(now().slot).without_hyper_sfn() + ahead, {}, false, mask);
    return static_cast<unsigned>(std::count(mask.begin(), mask.end(), 1));
  }

  std::shared_ptr<portable_data_store> store;
  isac_test_source                     source;
  std::shared_ptr<slot_control_plane>  plane;
  synthetic_slot_cell                  cell;
  e3ap_sctp_server_create_result       created{nullptr, {}};
};

e3ap_capabilities capabilities()
{
  return {e3ap_capability::fragmentation,
          e3ap_capability::by_reference,
          e3ap_capability::radio_time,
          e3ap_capability::data_channel};
}

/// Grid of noise of variance 1e-4 per element, uplink data on blocks 0..9 and an emitter 20 dB above the noise on
/// blocks 20..23, with the plan of the scheduler for it.
std::vector<cf_t> make_grid(unsigned nof_ports, std::vector<uint8_t>& expected_use, bool emitter = true)
{
  std::mt19937                    generator(7);
  std::normal_distribution<float> noise(0.0F, std::sqrt(0.5e-4F));
  std::vector<cf_t>               grid(static_cast<std::size_t>(nof_ports) * nof_symbols * nof_subcarriers);
  expected_use.assign(nof_symbols * nof_blocks, isac_expected_use_planned_empty);
  for (unsigned port = 0; port != nof_ports; ++port) {
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      for (unsigned k = 0; k != nof_subcarriers; ++k) {
        cf_t           value(noise(generator), noise(generator));
        const unsigned block = k / 12;
        if (block < 10) {
          value += cf_t(0.3F, 0.0F);
          expected_use[symbol * nof_blocks + block] = 2;
        } else if (emitter && block >= 20 && block < 24) {
          value += std::polar(0.1F, 0.37F * k + symbol);
        }
        grid[(static_cast<std::size_t>(port) * nof_symbols + symbol) * nof_subcarriers + k] = value;
      }
    }
  }
  return grid;
}

template <typename Product>
std::optional<Product> next_product(e3_test_peer& peer, uint16_t telemetry_id, e3_test_indication* raw = nullptr)
{
  for (unsigned attempt = 0; attempt != 64; ++attempt) {
    auto indication = peer.next_indication();
    if (!indication) {
      return std::nullopt;
    }
    EXPECT_EQ(indication->head.ran_function_identifier, e3ap_ran_function_isac);
    if (indication->head.telemetry_identifier != std::optional<uint16_t>(telemetry_id)) {
      continue;
    }
    auto decoded = isac_codec::decode_indication(indication->payload);
    EXPECT_TRUE(decoded) << decoded.detail;
    if (!decoded) {
      return std::nullopt;
    }
    if (raw != nullptr) {
      *raw = *indication;
    }
    return std::get<Product>(decoded.value->product);
  }
  return std::nullopt;
}

std::vector<float> floats(const isac_tensor& tensor)
{
  std::vector<float> out(tensor.data.size() / sizeof(float));
  std::memcpy(out.data(), tensor.data.data(), out.size() * sizeof(float));
  return out;
}

} // namespace

TEST(dapp_e3_isac_function, the_function_advertises_the_products_that_it_has_a_source_for)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  {
    isac_bench bench;
    ASSERT_TRUE(bench.created) << bench.created.detail;
    e3_test_peer peer(bench.created.server->port(), capabilities());
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    const e3ap_ran_function_definition* function = nullptr;
    for (const auto& item : setup->ran_functions) {
      if (item.ran_function_identifier == e3ap_ran_function_isac) {
        function = &item;
      }
    }
    ASSERT_NE(function, nullptr);
    EXPECT_EQ(function->ran_function_name, "E3SM-ISAC");
    EXPECT_EQ(function->ran_function_version, "1.0.0");
    EXPECT_EQ(function->telemetry_identifiers, (std::vector<uint16_t>{1, 2, 3, 4, 5, 6, 7, 8}));
    auto data = isac_codec::decode_function(function->ran_function_data);
    ASSERT_TRUE(data) << data.detail;
    ASSERT_EQ(data.value->cells.size(), 1U);
    const auto& cell = data.value->cells[0];
    EXPECT_EQ(cell.carrier_frequency_hz, std::optional<uint64_t>(carrier_hz));
    EXPECT_EQ(cell.bandwidth_hz, std::optional<uint32_t>(nof_subcarriers * 30000));
    EXPECT_EQ(cell.array.layout, isac_array_layout::uniform_linear);
    ASSERT_EQ(cell.array.ports.size(), 4U);
    // Half a wavelength at the carrier between two elements; nothing is known of polarisation or calibration.
    ASSERT_TRUE(cell.array.ports[3].position.has_value());
    EXPECT_NEAR(cell.array.ports[3].position->x, 1.5 * 299792458.0 / carrier_hz, 1e-9);
    EXPECT_EQ(cell.array.ports[3].polarisation, isac_polarisation::unknown);
    EXPECT_EQ(cell.array.ports[3].calibration, isac_calibration_state::unknown);
  }
  {
    // Without a known array there is no angle product, and without a sounding source no channel product.
    isac_bench   bench(true, true, false);
    e3_test_peer peer(bench.created.server->port(), capabilities());
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    for (const auto& item : setup->ran_functions) {
      if (item.ran_function_identifier == e3ap_ran_function_isac) {
        EXPECT_EQ(item.telemetry_identifiers, (std::vector<uint16_t>{1, 2, 3, 4, 5, 7, 8}));
        auto data = isac_codec::decode_function(item.ran_function_data);
        ASSERT_TRUE(data);
        EXPECT_EQ(data.value->cells[0].array.layout, isac_array_layout::unknown);
        EXPECT_FALSE(data.value->cells[0].array.ports[1].position.has_value());
      }
    }
    isac_bench   spectrum_only(true, false);
    e3_test_peer other(spectrum_only.created.server->port(), capabilities());
    setup = other.setup();
    ASSERT_TRUE(setup);
    for (const auto& item : setup->ran_functions) {
      if (item.ran_function_identifier == e3ap_ran_function_isac) {
        EXPECT_EQ(item.telemetry_identifiers, (std::vector<uint16_t>{1, 2, 7, 8}));
      }
    }
  }
  {
    // Off by default.
    e3ap_sctp_server_config config;
    config.transport.port = 0;
    auto         created  = e3ap_sctp_server::create(nullptr, make_test_store(), config);
    e3_test_peer peer(created.server->port(), capabilities());
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    for (const auto& item : setup->ran_functions) {
      EXPECT_NE(item.ran_function_identifier, e3ap_ran_function_isac);
    }
  }
}

TEST(dapp_e3_isac_function, a_grid_becomes_the_iq_grid_the_power_spectrum_and_the_emitters)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench bench;
  ASSERT_TRUE(bench.source.available());
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  isac_subscription_data data;
  isac_product_config    by_block;
  by_block.telemetry_id         = isac_product_power_spectrum;
  by_block.frequency_resolution = isac_frequency_resolution::resource_block;
  data.configs.push_back(by_block);
  auto response = peer.request_as<e3ap_subscription_response>(
      bench.request(peer.dapp_id, {isac_product_iq_grid, isac_product_power_spectrum, isac_product_detections}, data));
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;

  std::vector<uint8_t> expected_use;
  const auto           grid = make_grid(2, expected_use);
  ASSERT_TRUE(bench.source.publish_grid(0, 200, 7, grid, 2, nof_symbols, nof_subcarriers, expected_use))
      << bench.source.last_error;

  e3_test_indication raw;
  auto               iq = next_product<isac_grid_product>(peer, isac_product_iq_grid, &raw);
  ASSERT_TRUE(iq);
  // The slot travels in the E3AP envelope.
  ASSERT_TRUE(raw.head.radio_time);
  EXPECT_EQ(raw.head.radio_time->frame, 200);
  EXPECT_EQ(raw.head.radio_time->slot, 7);
  EXPECT_EQ(raw.head.radio_time->slots_per_frame, 20);
  EXPECT_EQ(iq->header.carrier_frequency_hz, std::optional<uint64_t>(carrier_hz));
  EXPECT_EQ(iq->header.bandwidth_hz, nof_subcarriers * 30000U);
  EXPECT_EQ(iq->header.subcarrier_spacing_hz, 30000U);
  EXPECT_EQ(iq->header.resource.nof_subcarriers, nof_subcarriers);
  EXPECT_EQ(iq->header.calibration.state, isac_calibration_state::uncalibrated);
  EXPECT_EQ(iq->nof_receive_ports, 2);
  EXPECT_EQ(iq->tensor.element_type, e3ap_element_type::complex_fp32);
  ASSERT_EQ(iq->tensor.axes.size(), 3U);
  EXPECT_EQ(iq->tensor.axes[2].size, nof_subcarriers);
  EXPECT_DOUBLE_EQ(*iq->tensor.axes[2].start, -0.5 * nof_subcarriers * 30000.0);
  ASSERT_EQ(iq->tensor.data.size(), grid.size() * sizeof(cf_t));
  EXPECT_EQ(std::memcmp(iq->tensor.data.data(), grid.data(), iq->tensor.data.size()), 0);
  ASSERT_TRUE(iq->expected_use);
  EXPECT_EQ(iq->expected_use->use, expected_use);
  EXPECT_TRUE(iq->expected_use->complete);

  auto power = next_product<isac_grid_product>(peer, isac_product_power_spectrum);
  ASSERT_TRUE(power);
  EXPECT_EQ(power->tensor.unit, isac_unit::power);
  ASSERT_EQ(power->tensor.axes.size(), 2U);
  EXPECT_EQ(power->tensor.axes[1].kind, isac_axis_kind::resource_block);
  EXPECT_EQ(power->tensor.axes[1].size, nof_blocks);
  const auto values = floats(power->tensor);
  ASSERT_EQ(values.size(), nof_symbols * nof_blocks);
  // Noise 1e-4, data 0.09 + noise, emitter 0.01 + noise.
  EXPECT_NEAR(values[3 * nof_blocks + 40], 1e-4, 5e-5);
  EXPECT_NEAR(values[3 * nof_blocks + 5], 0.09, 5e-3);
  EXPECT_NEAR(values[3 * nof_blocks + 21], 0.0101, 1e-3);

  auto list = next_product<isac_detection_list>(peer, isac_product_detections);
  ASSERT_TRUE(list);
  EXPECT_EQ(list->source, isac_detection_source::power_spectrum);
  // The emitter is reported; the uplink data that the scheduler planned is not.
  ASSERT_EQ(list->detections.size(), 1U);
  const auto& emitter = list->detections[0];
  EXPECT_EQ(emitter.kind, isac_detection_kind::emitter);
  EXPECT_DOUBLE_EQ(*emitter.occupied_bandwidth_hz, 4 * 360000.0);
  EXPECT_DOUBLE_EQ(*emitter.frequency_offset_hz, (22.0 - 25.5) * 360000.0);
  EXPECT_NEAR(*emitter.snr_db, 20.0, 1.0);
  EXPECT_EQ(emitter.confidence, 100);

  // No emitter, no detection.
  const auto quiet = make_grid(2, expected_use, false);
  ASSERT_TRUE(bench.source.publish_grid(0, 200, 8, quiet, 2, nof_symbols, nof_subcarriers, expected_use))
      << bench.source.last_error;
  list = next_product<isac_detection_list>(peer, isac_product_detections);
  ASSERT_TRUE(list);
  EXPECT_TRUE(list->detections.empty());
}

TEST(dapp_e3_isac_function, a_sounding_becomes_the_channel_products_and_the_paths)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  isac_subscription_data data;
  isac_product_config    detections;
  detections.telemetry_id     = isac_product_detections;
  detections.detection_source = isac_detection_source::channel_impulse_response;
  detections.threshold_db     = 25.0;
  data.configs.push_back(detections);
  auto response = peer.request_as<e3ap_subscription_response>(bench.request(peer.dapp_id,
                                                                            {isac_product_channel_frequency_response,
                                                                             isac_product_channel_impulse_response,
                                                                             isac_product_angle_spectrum,
                                                                             isac_product_detections},
                                                                            data));
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;

  // 306 tones 60 kHz apart: a transform of 512 points, 32.55 ns per delay bin.
  constexpr unsigned                nof_tones  = 306;
  constexpr double                  tone_hz    = 60000.0;
  const double                      delay_step = 1.0 / (512 * tone_hz);
  const std::vector<isac_test_path> paths      = {{0.0, 0.0, -20.0, 1.0}, {10.3 * delay_step, 0.0, 35.0, 0.5}};
  const auto                        channel    = isac_test_channel(paths, 4, nof_tones, tone_hz, 0.0);
  ASSERT_TRUE(bench.source.publish_sounding(0, 200, 9, 0x4601, channel, 4, 1, 2, 1, 65)) << bench.source.last_error;

  auto response_f = next_product<isac_channel_product>(peer, isac_product_channel_frequency_response);
  ASSERT_TRUE(response_f);
  EXPECT_EQ(response_f->sounding.ue, std::optional<uint16_t>(0x4601));
  EXPECT_EQ(response_f->sounding.measured_delay_ns, std::optional<double>(65.0));
  EXPECT_EQ(response_f->sounding.reference_power_db, std::optional<double>(-10.0));
  EXPECT_EQ(response_f->sounding.received_power_db, std::optional<double>(-9.0));
  EXPECT_NEAR(response_f->sounding.noise_variance.value_or(-1.0), 0.001, 1e-9);
  EXPECT_FALSE(response_f->sounding.removed_delay_ns.has_value());
  EXPECT_EQ(response_f->header.resource.subcarrier_step, 2);
  EXPECT_EQ(response_f->header.resource.first_subcarrier, 1);
  ASSERT_EQ(response_f->tensor.axes.size(), 3U);
  EXPECT_EQ(response_f->tensor.axes[0].size, 4U);
  EXPECT_DOUBLE_EQ(*response_f->tensor.axes[2].step, tone_hz);
  EXPECT_DOUBLE_EQ(*response_f->tensor.axes[2].start, 30000.0 - 0.5 * nof_subcarriers * 30000.0);
  ASSERT_EQ(response_f->tensor.data.size(), channel.size() * sizeof(cf_t));
  EXPECT_EQ(std::memcmp(response_f->tensor.data.data(), channel.data(), response_f->tensor.data.size()), 0);

  auto response_t = next_product<isac_channel_product>(peer, isac_product_channel_impulse_response);
  ASSERT_TRUE(response_t);
  ASSERT_EQ(response_t->tensor.axes.size(), 3U);
  EXPECT_EQ(response_t->tensor.axes[2].kind, isac_axis_kind::delay);
  EXPECT_EQ(response_t->tensor.axes[2].size, 512U);
  EXPECT_DOUBLE_EQ(*response_t->tensor.axes[2].step, delay_step);
  std::vector<cf_t> taps(4 * 512);
  ASSERT_EQ(response_t->tensor.data.size(), taps.size() * sizeof(cf_t));
  std::memcpy(taps.data(), response_t->tensor.data.data(), response_t->tensor.data.size());
  // The first path has unit gain at delay zero.
  EXPECT_NEAR(std::abs(taps[0]), 1.0, 0.05);
  EXPECT_NEAR(std::abs(taps[10]), 0.5, 0.15);

  auto angles = next_product<isac_map_product>(peer, isac_product_angle_spectrum);
  ASSERT_TRUE(angles);
  ASSERT_EQ(angles->tensor.axes.size(), 1U);
  EXPECT_EQ(angles->tensor.axes[0].size, 181U);
  const auto spectrum = floats(angles->tensor);
  const auto best     = std::max_element(spectrum.begin(), spectrum.end()) - spectrum.begin();
  // The stronger path arrives from -20 degrees; four elements resolve it to a few degrees next to the other.
  EXPECT_NEAR(-90.0 + best, -20.0, 5.0);

  auto list = next_product<isac_detection_list>(peer, isac_product_detections);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->detections.size(), 2U);
  EXPECT_NEAR(*list->detections[0].delay_ns, 0.0, 2.0);
  EXPECT_NEAR(*list->detections[0].azimuth_deg, -20.0, 1.0);
  EXPECT_DOUBLE_EQ(list->detections[0].power_db, 0.0);
  EXPECT_NEAR(*list->detections[1].delay_ns, 10.3 * delay_step * 1e9, 3.0);
  EXPECT_NEAR(*list->detections[1].range_m, 10.3 * delay_step * 299792458.0, 1.0);
  EXPECT_NEAR(*list->detections[1].azimuth_deg, 35.0, 1.0);
  EXPECT_NEAR(list->detections[1].power_db, -6.0, 0.5);
  EXPECT_EQ(list->detections[1].ue, std::optional<uint16_t>(0x4601));
  EXPECT_FALSE(list->detections[1].doppler_hz.has_value());
}

TEST(dapp_e3_isac_function, an_occasion_that_the_ran_did_not_measure_states_no_power_noise_or_delay)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  // On the live cell, one sounding record in four stated a delay, a power and a noise of zero while the channel
  // estimate was the one of every other record: the estimator of the PHY had measured nothing for it. Such an
  // occasion arrives with the quantities absent, and the channel products are still made from its estimate.
  isac_bench   bench;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  auto response = peer.request_as<e3ap_subscription_response>(
      bench.request(peer.dapp_id, {isac_product_channel_frequency_response}));
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;
  const auto channel = isac_test_channel({{0.0, 0.0, 0.0, 1.0}}, 4, 306, 60000.0, 0.0);
  ASSERT_TRUE(bench.source.publish_sounding(0, 200, 9, 0x4601, channel, 4, 1, 2, 1, 260, 30000, true))
      << bench.source.last_error;
  ASSERT_TRUE(bench.source.publish_sounding(0, 201, 9, 0x4601, channel, 4, 1, 2, 1, 260, 30000, false))
      << bench.source.last_error;
  auto measured = next_product<isac_channel_product>(peer, isac_product_channel_frequency_response);
  ASSERT_TRUE(measured);
  EXPECT_EQ(measured->sounding.measured_delay_ns, std::optional<double>(260.0));
  EXPECT_EQ(measured->sounding.reference_power_db, std::optional<double>(-10.0));
  auto unmeasured = next_product<isac_channel_product>(peer, isac_product_channel_frequency_response);
  ASSERT_TRUE(unmeasured);
  EXPECT_FALSE(unmeasured->sounding.measured_delay_ns.has_value());
  EXPECT_FALSE(unmeasured->sounding.reference_power_db.has_value());
  EXPECT_FALSE(unmeasured->sounding.received_power_db.has_value());
  EXPECT_FALSE(unmeasured->sounding.noise_variance.has_value());
  EXPECT_EQ(unmeasured->sounding.ue, std::optional<uint16_t>(0x4601));
  EXPECT_EQ(unmeasured->tensor.data, measured->tensor.data);
}

TEST(dapp_e3_isac_function, soundings_at_one_interval_become_a_delay_doppler_map_and_moving_paths)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  if (test::sanitized_build) {
    GTEST_SKIP() << "the soundings arrive at a real-time rate that an instrumented build does not keep up with";
  }
  isac_bench   bench;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  isac_subscription_data data;
  isac_product_config    map;
  map.telemetry_id     = isac_product_delay_doppler_map;
  map.nof_doppler_bins = 16;
  map.nof_delay_bins   = 64;
  data.configs.push_back(map);
  isac_product_config detections;
  detections.telemetry_id     = isac_product_detections;
  detections.detection_source = isac_detection_source::delay_doppler_map;
  detections.nof_doppler_bins = 16;
  detections.nof_delay_bins   = 64;
  detections.threshold_db     = 30.0;
  data.configs.push_back(detections);
  auto response = peer.request_as<e3ap_subscription_response>(
      bench.request(peer.dapp_id, {isac_product_delay_doppler_map, isac_product_detections}, data));
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;

  constexpr unsigned nof_tones  = 306;
  constexpr double   tone_hz    = 60000.0;
  const double       delay_step = 1.0 / (512 * tone_hz);
  // One sounding every 20 slots of 0.5 ms: Doppler bins of 6.25 Hz between -50 and +50 Hz.
  const std::vector<isac_test_path> paths = {{2.0 * delay_step, 0.0, 10.0, 1.0}, {20.4 * delay_step, 17.0, -40.0, 0.4}};
  for (unsigned n = 0; n != 16; ++n) {
    const auto channel = isac_test_channel(paths, 4, nof_tones, tone_hz, n * 0.01);
    ASSERT_TRUE(bench.source.publish_sounding(0, 300 + n, 4, 0x4601, channel, 4, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
  auto product = next_product<isac_map_product>(peer, isac_product_delay_doppler_map);
  ASSERT_TRUE(product);
  EXPECT_EQ(product->nof_observations, 16);
  EXPECT_DOUBLE_EQ(*product->observation_interval, 0.01);
  ASSERT_EQ(product->tensor.axes.size(), 2U);
  EXPECT_EQ(product->tensor.axes[0].kind, isac_axis_kind::doppler);
  EXPECT_DOUBLE_EQ(*product->tensor.axes[0].start, -50.0);
  EXPECT_DOUBLE_EQ(*product->tensor.axes[0].step, 6.25);
  EXPECT_EQ(product->tensor.axes[1].size, 64U);
  const auto values = floats(product->tensor);
  ASSERT_EQ(values.size(), 16U * 64U);
  const auto best = std::max_element(values.begin(), values.end()) - values.begin();
  EXPECT_EQ(best / 64, 8) << "the strongest path does not move";
  EXPECT_EQ(best % 64, 2);

  auto list = next_product<isac_detection_list>(peer, isac_product_detections);
  ASSERT_TRUE(list);
  EXPECT_EQ(list->source, isac_detection_source::delay_doppler_map);
  ASSERT_EQ(list->detections.size(), 2U);
  const auto* still  = &list->detections[0];
  const auto* moving = &list->detections[1];
  if (std::abs(*still->doppler_hz) > std::abs(*moving->doppler_hz)) {
    std::swap(still, moving);
  }
  EXPECT_NEAR(*still->doppler_hz, 0.0, 0.5);
  EXPECT_NEAR(*still->delay_ns, 2.0 * delay_step * 1e9, 3.0);
  EXPECT_NEAR(*still->azimuth_deg, 10.0, 1.0);
  EXPECT_NEAR(*moving->doppler_hz, 17.0, 1.0);
  EXPECT_NEAR(*moving->velocity_mps, 17.0 * 299792458.0 / carrier_hz, 0.1);
  EXPECT_NEAR(*moving->delay_ns, 20.4 * delay_step * 1e9, 3.0);
  EXPECT_NEAR(*moving->azimuth_deg, -40.0, 1.5);

  // A sounding off the interval starts the history again: no map until sixteen more arrived.
  const auto channel = isac_test_channel(paths, 4, nof_tones, tone_hz, 0.0);
  ASSERT_TRUE(bench.source.publish_sounding(0, 400, 9, 0x4601, channel, 4, 1));
  peer.set_timeout(std::chrono::milliseconds(200));
  EXPECT_FALSE(next_product<isac_map_product>(peer, isac_product_delay_doppler_map));
}

TEST(dapp_e3_isac_function, a_large_tensor_travels_by_reference_and_small_products_stay_in_band)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  ASSERT_TRUE(peer.channel.connected());
  auto request                       = bench.request(peer.dapp_id, {isac_product_iq_grid, isac_product_detections});
  request.delivery_mode              = e3ap_delivery_mode::by_reference;
  request.minimum_by_reference_bytes = 4096;
  auto response                      = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->shared_region);
  peer.channel.poll(0);
  const auto* mapping = peer.channel.region(response->shared_region->region_name);
  ASSERT_NE(mapping, nullptr) << peer.channel.error();

  // A second subscription by reference of the function uses the same region.
  auto second                       = bench.request(peer.dapp_id, {isac_product_power_spectrum});
  second.delivery_mode              = e3ap_delivery_mode::by_reference;
  second.minimum_by_reference_bytes = 1U << 20U;
  auto second_response              = peer.request_as<e3ap_subscription_response>(second);
  ASSERT_TRUE(second_response);
  ASSERT_TRUE(second_response->response_code == e3ap_response_code::positive) << second_response->detail;
  ASSERT_TRUE(second_response->shared_region);
  EXPECT_EQ(second_response->shared_region->region_name, response->shared_region->region_name);

  std::vector<uint8_t> expected_use;
  const auto           grid = make_grid(2, expected_use);
  ASSERT_TRUE(bench.source.publish_grid(0, 200, 7, grid, 2, nof_symbols, nof_subcarriers, expected_use));
  e3_test_indication raw;
  auto               iq = next_product<isac_grid_product>(peer, isac_product_iq_grid, &raw);
  ASSERT_TRUE(iq);
  // The record describes the tensor; the octets are in the region.
  EXPECT_TRUE(iq->tensor.data.empty());
  EXPECT_EQ(iq->tensor.axes[2].size, nof_subcarriers);
  ASSERT_TRUE(raw.head.by_reference);
  EXPECT_EQ(raw.head.by_reference->byte_length, grid.size() * sizeof(cf_t));
  EXPECT_EQ(raw.head.by_reference->element_type, std::optional<e3ap_element_type>(e3ap_element_type::complex_fp32));
  EXPECT_EQ(raw.head.by_reference->dimensions, (std::vector<uint32_t>{2, nof_symbols, nof_subcarriers}));
  EXPECT_LT(raw.payload.size(), 2048U);
  // The row is a sealed memory file that arrived on the data channel, and holds the grid as it was published.
  EXPECT_EQ(raw.head.by_reference->memory_domain, e3ap_memory_domain::shared_fd);
  EXPECT_TRUE(raw.head.by_reference->lease_expiry_ns);
  const auto&       location = std::get<e3ap_posix_shared_location>(raw.head.by_reference->location);
  std::vector<cf_t> row(grid.size());
  ASSERT_TRUE(mapping->read(location.row_index,
                            location.byte_offset,
                            raw.head.by_reference->byte_length,
                            raw.head.by_reference->generation,
                            reinterpret_cast<uint8_t*>(row.data())));
  EXPECT_EQ(std::memcmp(row.data(), grid.data(), grid.size() * sizeof(cf_t)), 0);
  auto list = next_product<isac_detection_list>(peer, isac_product_detections, &raw);
  ASSERT_TRUE(list);
  EXPECT_FALSE(raw.head.by_reference);
}

TEST(dapp_e3_isac_function, a_subscription_by_reference_without_a_tensor_product_takes_no_region)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  auto request          = bench.request(peer.dapp_id, {isac_product_detections});
  request.delivery_mode = e3ap_delivery_mode::by_reference;
  auto response         = peer.request_as<e3ap_subscription_response>(request);
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;
  EXPECT_FALSE(response->shared_region);
}

TEST(dapp_e3_isac_function, filters_and_rates_apply_per_product)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  isac_subscription_data data;
  isac_product_config    filtered;
  filtered.telemetry_id = isac_product_channel_frequency_response;
  filtered.ue_filter    = {0x4602};
  data.configs.push_back(filtered);
  isac_product_config sampled;
  sampled.telemetry_id   = isac_product_channel_impulse_response;
  sampled.sample_every_n = 2;
  sampled.nof_delay_bins = 32;
  data.configs.push_back(sampled);
  auto response = peer.request_as<e3ap_subscription_response>(bench.request(
      peer.dapp_id, {isac_product_channel_frequency_response, isac_product_channel_impulse_response}, data));
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->response_code == e3ap_response_code::positive) << response->detail;

  const auto channel = isac_test_channel({{0.0, 0.0, 0.0, 1.0}}, 4, 306, 60000.0, 0.0);
  for (unsigned n = 0; n != 4; ++n) {
    ASSERT_TRUE(bench.source.publish_sounding(0, 200, n, n < 2 ? 0x4601 : 0x4602, channel, 4, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
  }
  unsigned              responses = 0;
  std::vector<uint64_t> taps;
  const auto            count = [&](const e3_test_indication& indication) {
    auto decoded = isac_codec::decode_indication(indication.payload);
    ASSERT_TRUE(decoded);
    if (decoded.value->kind == isac_product_kind::channel_frequency_response) {
      EXPECT_EQ(std::get<isac_channel_product>(decoded.value->product).sounding.ue, std::optional<uint16_t>(0x4602));
      ++responses;
    } else {
      const auto& product = std::get<isac_channel_product>(decoded.value->product);
      EXPECT_EQ(product.tensor.axes[2].size, 32U);
      taps.push_back(product.header.source_sequence);
    }
  };
  // The products that the filters let through arrive within the default timeout, and nothing follows them.
  while (responses + taps.size() < 4) {
    auto indication = peer.next_indication();
    if (!indication) {
      break;
    }
    count(*indication);
  }
  peer.set_timeout(std::chrono::milliseconds(300));
  while (auto indication = peer.next_indication()) {
    count(*indication);
  }
  EXPECT_EQ(responses, 2U);
  EXPECT_EQ(taps, (std::vector<uint64_t>{1, 3}));
}

TEST(dapp_e3_isac_function, requests_that_the_function_cannot_serve_are_refused_with_a_reason)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench(true, false);
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  const auto refused = [&](e3ap_subscription_request request, e3ap_cause cause, const char* text) {
    auto response = peer.request_as<e3ap_subscription_response>(std::move(request));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->response_code, e3ap_response_code::negative);
    EXPECT_EQ(response->cause, std::optional<e3ap_cause>(cause));
    EXPECT_NE(response->detail.find(text), std::string::npos) << response->detail;
  };
  auto aligned           = bench.request(peer.dapp_id, {isac_product_power_spectrum});
  aligned.time_alignment = e3ap_time_alignment{20, 0, std::nullopt};
  refused(aligned, e3ap_cause::invalid_request, "slot aligned");
  // Detections of paths need the sounding source, which this RAN does not have.
  isac_subscription_data data;
  isac_product_config    config;
  config.telemetry_id     = isac_product_detections;
  config.detection_source = isac_detection_source::channel_impulse_response;
  data.configs.push_back(config);
  refused(
      bench.request(peer.dapp_id, {isac_product_detections}, data), e3ap_cause::unsupported_identifier, "no source");
  data.configs[0].detection_source.reset();
  data.configs[0].cell = 3;
  refused(bench.request(peer.dapp_id, {isac_product_detections}, data), e3ap_cause::invalid_request, "cell 3");
  data.configs[0].cell.reset();
  data.configs[0].telemetry_id = isac_product_iq_grid;
  refused(bench.request(peer.dapp_id, {isac_product_detections}, data), e3ap_cause::invalid_request, "does not name");
  auto garbage              = bench.request(peer.dapp_id, {isac_product_power_spectrum});
  garbage.subscription_data = {0xff, 0xff, 0xff};
  refused(garbage, e3ap_cause::invalid_request, "ISAC-SubscriptionData");
  // The agent refuses a product that the function does not advertise.
  refused(bench.request(peer.dapp_id, {isac_product_channel_impulse_response}), e3ap_cause::unsupported_identifier, "");
}

TEST(dapp_e3_isac_function, tasks_are_served_only_when_the_configuration_gives_dapps_that_authority)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  {
    isac_bench   bench;
    e3_test_peer peer(bench.created.server->port(), capabilities());
    auto         setup = peer.setup();
    ASSERT_TRUE(setup);
    for (const auto& item : setup->ran_functions) {
      if (item.ran_function_identifier == e3ap_ran_function_isac) {
        EXPECT_TRUE(item.control_identifiers.empty());
        auto data = isac_codec::decode_function(item.ran_function_data);
        ASSERT_TRUE(data);
        EXPECT_TRUE(data.value->tasks.empty());
        EXPECT_FALSE(data.value->cells[0].budget.has_value());
      }
    }
    auto refused = peer.request_as<e3ap_control_response>(bench.quiet_window(peer.dapp_id, 10, 4));
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
    EXPECT_EQ(refused->cause, std::optional<e3ap_cause>(e3ap_cause::unsupported_ran_function));
  }
  isac_bench   bench(true, true, true, true);
  e3_test_peer peer(bench.created.server->port(), capabilities());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  for (const auto& item : setup->ran_functions) {
    if (item.ran_function_identifier == e3ap_ran_function_isac) {
      // The sounding request of the service model is not served and not advertised.
      EXPECT_EQ(item.control_identifiers, (std::vector<uint16_t>{isac_task_sensing_schedule, isac_task_quiet_window}));
      auto data = isac_codec::decode_function(item.ran_function_data);
      ASSERT_TRUE(data);
      ASSERT_EQ(data.value->tasks.size(), 2U);
      EXPECT_TRUE(data.value->tasks[1].slot_targeted);
      EXPECT_EQ(data.value->tasks[1].quietness, std::vector<isac_quietness>{isac_quietness::no_new_uplink_data});
      EXPECT_EQ(data.value->cells[0].minimum_lead_slots, std::optional<uint16_t>(10));
      ASSERT_TRUE(data.value->cells[0].budget.has_value());
      EXPECT_EQ(data.value->cells[0].budget->maximum_muted_permille, 100);
      EXPECT_EQ(data.value->cells[0].budget->maximum_quiet_prbs_per_slot, 16);
    }
  }
  isac_task_request sounding;
  sounding.task = isac_sounding_request{isac_sounding_signal::uplink_sounding, 0x4601, 1, 20};
  auto refused = peer.request_as<e3ap_control_response>(bench.task(peer.dapp_id, sounding, isac_task_sounding_request));
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->cause, std::optional<e3ap_cause>(e3ap_cause::unsupported_identifier));
}

TEST(dapp_e3_isac_function, a_quiet_window_opens_at_its_target_slot_on_the_air_and_closes_after_its_validity)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench bench(true, true, true, true);
  ASSERT_TRUE(bench.created) << bench.created.detail;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  auto subscribed =
      peer.request_as<e3ap_subscription_response>(bench.request(peer.dapp_id, {isac_product_sensing_tasks}));
  ASSERT_TRUE(subscribed);
  ASSERT_EQ(subscribed->response_code, e3ap_response_code::positive) << subscribed->detail;
  // The state before any task: the schedule of the configuration, nothing quiet.
  auto state = next_product<isac_task_state>(peer, isac_product_sensing_tasks);
  ASSERT_TRUE(state);
  ASSERT_TRUE(state->sensing_schedule.has_value());
  EXPECT_EQ(state->sensing_schedule->period_slots, 200);
  EXPECT_EQ(state->schedule_origin, std::optional<isac_task_origin>(isac_task_origin::configuration));
  EXPECT_TRUE(state->quiet_windows.empty());
  EXPECT_EQ(state->muted_permille, 5);

  // RBs 20..23 from the slot 20 slots ahead, for 30 slots.
  static constexpr unsigned lead     = 20;
  static constexpr unsigned validity = 30;
  const slot_point_extended start    = to_slot_point_extended(bench.now().slot);
  const slot_point_extended target   = start + lead;
  e3ap_radio_time           time;
  time.frame            = static_cast<uint16_t>(target.sfn());
  time.slot             = static_cast<uint16_t>(target.slot_index());
  time.slots_per_frame  = 20;
  time.hyper_frame      = static_cast<uint16_t>(target.hyper_sfn());
  auto action           = bench.quiet_window(peer.dapp_id, 20, 4);
  action.target_time    = e3ap_time_target{time};
  action.validity_slots = validity;
  const uint32_t id     = bench.post(peer, action);

  std::optional<e3ap_control_response> response;
  for (unsigned i = 1; i != lead + validity + 12; ++i) {
    bench.cell.run_slot();
    // The scheduler allocates uplink slots up to eight slots ahead of the one that it decides. The slot `i + ahead`
    // slots after the start is quiet exactly when it lies in the window.
    for (unsigned ahead : {0U, 3U, 8U}) {
      const bool in_window = i + ahead >= lead && i + ahead < lead + validity;
      EXPECT_EQ(bench.quiet_prbs(ahead), in_window ? 4U : 0U) << "slot " << i << " + " << ahead;
    }
    if (i == lead - 8 - 1) {
      // The scheduler takes the record up eight slots before the target, and the answer follows that.
      peer.set_timeout(std::chrono::milliseconds(50));
      EXPECT_FALSE(peer.receive_as<e3ap_control_response>());
      peer.set_timeout(std::chrono::seconds(5));
    }
    if (i == lead - 8) {
      response = peer.receive_as<e3ap_control_response>();
      ASSERT_TRUE(response);
      state = next_product<isac_task_state>(peer, isac_product_sensing_tasks);
      ASSERT_TRUE(state);
      ASSERT_EQ(state->quiet_windows.size(), 1U);
      const auto& window = state->quiet_windows[0];
      EXPECT_EQ(window.origin, isac_task_origin::e3_task);
      EXPECT_EQ(window.dapp_identifier, std::optional<uint16_t>(peer.dapp_id));
      ASSERT_EQ(window.prb_ranges.size(), 1U);
      EXPECT_EQ(window.prb_ranges[0].first_prb, 20);
      EXPECT_EQ(window.prb_ranges[0].nof_prbs, 4);
      EXPECT_EQ(window.start_frame, std::optional<uint16_t>(target.sfn()));
      EXPECT_EQ(window.start_slot, std::optional<uint16_t>(target.slot_index()));
      EXPECT_EQ(window.duration_slots, std::optional<uint32_t>(validity));
      // 4 of 51 RBs for 30 of 100 slots, and the configured sensing slot: 24 + 5 thousandths.
      EXPECT_EQ(state->muted_permille, 29);
    }
  }
  ASSERT_TRUE(response);
  EXPECT_EQ(response->request_id, id);
  EXPECT_EQ(response->ran_function_identifier, e3ap_ran_function_isac);
  EXPECT_EQ(response->control_identifier, isac_task_quiet_window);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // The answer names the first quiet slot on the air: the target.
  ASSERT_TRUE(response->applied_time);
  EXPECT_EQ(response->applied_time->frame, target.sfn());
  EXPECT_EQ(response->applied_time->slot, target.slot_index());
  EXPECT_EQ(response->applied_time->hyper_frame, std::optional<uint16_t>(target.hyper_sfn()));
  auto outcome = isac_codec::decode_outcome(response->control_outcome);
  ASSERT_TRUE(outcome) << outcome.detail;
  EXPECT_EQ(outcome.value->result, isac_task_result::applied);
  EXPECT_EQ(outcome.value->muted_prbs, std::optional<uint16_t>(4));
  EXPECT_EQ(outcome.value->muted_permille, std::optional<uint16_t>(29));
  EXPECT_EQ(outcome.value->budget_permille, std::optional<uint16_t>(100));
  // After the window the product reports that nothing is quiet.
  for (unsigned attempt = 0; attempt != 4 && state && !state->quiet_windows.empty(); ++attempt) {
    state = next_product<isac_task_state>(peer, isac_product_sensing_tasks);
  }
  ASSERT_TRUE(state);
  EXPECT_TRUE(state->quiet_windows.empty());
}

TEST(dapp_e3_isac_function, the_plan_of_a_grid_states_reserved_quiet_on_exactly_the_blocks_that_a_window_keeps_quiet)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench bench(true, true, true, true);
  ASSERT_TRUE(bench.created) << bench.created.detail;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  isac_subscription_data data;
  isac_product_config    by_block;
  by_block.telemetry_id         = isac_product_power_spectrum;
  by_block.frequency_resolution = isac_frequency_resolution::resource_block;
  data.configs.push_back(by_block);
  auto subscribed =
      peer.request_as<e3ap_subscription_response>(bench.request(peer.dapp_id, {isac_product_power_spectrum}, data));
  ASSERT_TRUE(subscribed);
  ASSERT_EQ(subscribed->response_code, e3ap_response_code::positive) << subscribed->detail;

  // RBs 20..23 quiet from the slot 14 slots ahead, for 6 slots.
  static constexpr unsigned lead     = 14;
  static constexpr unsigned validity = 6;
  const slot_point_extended start    = to_slot_point_extended(bench.now().slot);
  auto                      action   = bench.quiet_window(peer.dapp_id, 20, 4);
  action.target_time                 = e3ap_time_target{e3ap_relative_slots{lead}};
  action.validity_slots              = validity;
  bench.post(peer, action);
  // The scheduler runs past the window before the receiver hands over the first grid of it, and further: the window
  // has ended, and the scheduler has restored what preceded it, when the plans of its slots are read.
  std::optional<e3ap_control_response> response;
  for (unsigned i = 1; i != lead + validity + 9; ++i) {
    bench.cell.run_slot();
    if (i == lead - 8) {
      response = peer.receive_as<e3ap_control_response>();
    }
  }
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;

  // The plan as the receiver makes it: uplink data on RBs 0..9, nothing elsewhere. In the third slot of the window a
  // retransmission occupies the quiet RB 21, which a quiet resource does not exclude.
  std::vector<uint8_t> plan;
  const auto           grid = make_grid(2, plan, false);
  for (int offset = -2; offset != static_cast<int>(validity) + 2; ++offset) {
    const slot_point_extended slot = start + static_cast<int>(lead) + offset;
    std::vector<uint8_t>      sent = plan;
    if (offset == 2) {
      for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
        sent[symbol * nof_blocks + 21] = 2;
      }
    }
    ASSERT_TRUE(bench.source.publish_grid(0,
                                          static_cast<uint16_t>(slot.sfn()),
                                          static_cast<uint16_t>(slot.slot_index()),
                                          grid,
                                          2,
                                          nof_symbols,
                                          nof_subcarriers,
                                          sent))
        << bench.source.last_error;
    e3_test_indication raw;
    auto               power = next_product<isac_grid_product>(peer, isac_product_power_spectrum, &raw);
    ASSERT_TRUE(power) << "slot " << offset;
    ASSERT_TRUE(raw.head.radio_time);
    EXPECT_EQ(raw.head.radio_time->slot, slot.slot_index());
    ASSERT_TRUE(power->expected_use);
    ASSERT_EQ(power->expected_use->use.size(), nof_symbols * nof_blocks);
    EXPECT_TRUE(power->expected_use->complete);
    const bool in_window = offset >= 0 && offset < static_cast<int>(validity);
    for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
      for (unsigned block = 0; block != nof_blocks; ++block) {
        uint8_t expected = sent[symbol * nof_blocks + block];
        if (in_window && block >= 20 && block < 24 && expected == isac_expected_use_planned_empty) {
          expected = isac_expected_use_reserved_quiet;
        }
        ASSERT_EQ(power->expected_use->use[symbol * nof_blocks + block], expected)
            << "slot " << offset << " of the window, symbol " << symbol << ", block " << block;
      }
    }
  }
}

TEST(dapp_e3_isac_function, a_task_is_taken_up_as_far_ahead_of_the_air_as_the_scheduler_decides_its_uplink_grants)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench bench(true, true, true, true);
  ASSERT_TRUE(bench.created) << bench.created.detail;
  // The scheduler of the cell states that it decides an uplink grant up to eleven slots before its slot on the air:
  // three more than the eight slots of the configuration (isac.air_lead_slots).
  slot_control_plane_impl::from(*bench.plane).cell_impl(to_du_cell_index(0))->set_ul_grant_lead_slots(11);
  bench.cell.run_slot();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));

  // A dApp that sets up from then on reads the lead that the RAN applies: two slots of the mailbox and eleven.
  e3_test_peer peer(bench.created.server->port(), capabilities());
  auto         setup = peer.setup();
  ASSERT_TRUE(setup);
  uint16_t advertised = 0;
  for (const auto& item : setup->ran_functions) {
    if (item.ran_function_identifier == e3ap_ran_function_isac) {
      auto data = isac_codec::decode_function(item.ran_function_data);
      ASSERT_TRUE(data) << data.detail;
      ASSERT_EQ(data.value->cells.size(), 1U);
      advertised = data.value->cells[0].minimum_lead_slots.value_or(0);
    }
  }
  EXPECT_EQ(advertised, 13);

  // A target twelve slots ahead leaves the scheduler ten: a grant may be out for it. Refused, with the slot seen.
  const slot_clock_reading now  = bench.now();
  auto                     late = bench.quiet_window(peer.dapp_id, 10, 4);
  late.target_time              = e3ap_time_target{e3ap_relative_slots{12}};
  auto refused                  = peer.request_as<e3ap_control_response>(late);
  ASSERT_TRUE(refused);
  EXPECT_EQ(refused->response_code, e3ap_response_code::negative);
  EXPECT_EQ(refused->cause, std::optional<e3ap_cause>(e3ap_cause::target_time_missed)) << refused->detail;
  ASSERT_TRUE(refused->applied_time);
  EXPECT_EQ(refused->applied_time->slot, now.slot.slot);
  EXPECT_NE(refused->detail.find("13 slots"), std::string::npos) << refused->detail;

  // Thirteen slots ahead: the scheduler takes the window up eleven slots before the target, and from that slot on it
  // keeps the RBs free in the target slot, which it may allocate from then.
  static constexpr unsigned lead          = 13;
  const slot_point_extended target        = to_slot_point_extended(now.slot) + lead;
  auto                      action        = bench.quiet_window(peer.dapp_id, 10, 4);
  action.target_time                      = e3ap_time_target{e3ap_relative_slots{lead}};
  action.validity_slots                   = 5;
  const uint32_t                       id = bench.post(peer, action);
  std::optional<e3ap_control_response> response;
  for (unsigned i = 1; i != lead + 8; ++i) {
    bench.cell.run_slot();
    for (unsigned ahead : {0U, 4U, 11U}) {
      const bool in_window = i + ahead >= lead && i + ahead < lead + 5;
      // The window is known to the scheduler from the slot at which it takes it up.
      EXPECT_EQ(bench.quiet_prbs(ahead), in_window && i >= lead - 11 ? 4U : 0U) << "slot " << i << " + " << ahead;
    }
    if (i == lead - 11) {
      response = peer.receive_as<e3ap_control_response>();
      ASSERT_TRUE(response);
    }
  }
  ASSERT_TRUE(response);
  EXPECT_EQ(response->request_id, id);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->applied_time);
  EXPECT_EQ(response->applied_time->frame, target.sfn());
  EXPECT_EQ(response->applied_time->slot, target.slot_index());
}

TEST(dapp_e3_isac_function, the_reservations_that_the_host_granted_to_its_applications_are_listed_in_the_sensing_tasks)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  std::array<uint16_t, 2> widths{52, 24};
  auto                    reservations = create_quiet_reservation_manager(widths);
  ASSERT_NE(reservations, nullptr);

  const uint64_t now = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
  quiet_reservation_request request{};
  request.intent.struct_size         = sizeof(request.intent);
  request.intent.abi_major           = OCUDU_DAPP_ABI_MAJOR_V1;
  request.intent.request_id[0]       = 4;
  request.intent.earliest_start      = {10, 8, 0, 0};
  request.intent.latest_start        = request.intent.earliest_start;
  request.intent.duration_slots      = 1;
  request.intent.repeat_period_slots = 0;
  request.intent.repeat_count        = 1;
  request.intent.first_prb           = 3;
  request.intent.nof_prbs            = 2;
  request.intent.confidence_q16      = 1U << 15U;
  request.intent.expiry_monotonic_ns = now + 1'000'000'000;
  request.source_instance_id         = {45, 0};
  request.source_generation          = 2;
  request.source_sequence            = 3;
  request.cell_id                    = 0;
  request.observed_slot              = slot_point{0, 10, 4};
  request.publish_monotonic_ns       = now;
  ASSERT_EQ(reservations->submit(request).result, quiet_reservation_result::accepted);
  // A second reservation of the same application, which repeats once after ten slots.
  request.intent.request_id[0]       = 5;
  request.intent.repeat_period_slots = 10;
  request.intent.repeat_count        = 2;
  request.intent.first_prb           = 30;
  request.intent.nof_prbs            = 4;
  request.source_sequence            = 4;
  ASSERT_EQ(reservations->submit(request).result, quiet_reservation_result::accepted);

  isac_bench bench(true, true, true, false, reservations);
  ASSERT_TRUE(bench.created) << bench.created.detail;
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  auto subscribed =
      peer.request_as<e3ap_subscription_response>(bench.request(peer.dapp_id, {isac_product_sensing_tasks}));
  ASSERT_TRUE(subscribed);
  ASSERT_EQ(subscribed->response_code, e3ap_response_code::positive) << subscribed->detail;
  auto state = next_product<isac_task_state>(peer, isac_product_sensing_tasks);
  ASSERT_TRUE(state);
  EXPECT_EQ(state->cell, 0);
  EXPECT_FALSE(state->sensing_schedule.has_value());
  ASSERT_EQ(state->quiet_windows.size(), 2U);
  const bool  single_first = state->quiet_windows[0].prb_ranges.at(0).first_prb == 3;
  const auto& single       = state->quiet_windows[single_first ? 0 : 1];
  const auto& repeated     = state->quiet_windows[single_first ? 1 : 0];

  EXPECT_EQ(single.origin, isac_task_origin::host_application);
  EXPECT_FALSE(single.dapp_identifier.has_value());
  ASSERT_EQ(single.prb_ranges.size(), 1U);
  EXPECT_EQ(single.prb_ranges[0].first_prb, 3);
  EXPECT_EQ(single.prb_ranges[0].nof_prbs, 2);
  EXPECT_EQ(single.quietness, isac_quietness::no_new_uplink_data);
  EXPECT_EQ(single.start_frame, std::optional<uint16_t>(10));
  EXPECT_EQ(single.start_slot, std::optional<uint16_t>(8));
  EXPECT_EQ(single.duration_slots, std::optional<uint32_t>(1));
  EXPECT_FALSE(single.repeat_period_slots.has_value());
  EXPECT_FALSE(single.repeat_count.has_value());

  EXPECT_EQ(repeated.origin, isac_task_origin::host_application);
  ASSERT_EQ(repeated.prb_ranges.size(), 1U);
  EXPECT_EQ(repeated.prb_ranges[0].first_prb, 30);
  EXPECT_EQ(repeated.prb_ranges[0].nof_prbs, 4);
  EXPECT_EQ(repeated.start_frame, std::optional<uint16_t>(10));
  EXPECT_EQ(repeated.start_slot, std::optional<uint16_t>(8));
  EXPECT_EQ(repeated.duration_slots, std::optional<uint32_t>(1));
  EXPECT_EQ(repeated.repeat_period_slots, std::optional<uint16_t>(10));
  EXPECT_EQ(repeated.repeat_count, std::optional<uint16_t>(2));
}

TEST(dapp_e3_isac_function, a_task_without_a_target_applies_at_the_first_slot_the_ran_can_keep_and_stays_until_cleared)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench(true, true, true, true);
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  const slot_point_extended start = to_slot_point_extended(bench.now().slot);
  const uint32_t            id    = bench.post(peer, bench.quiet_window(peer.dapp_id, 0, 4));
  for (unsigned i = 0; i != 4; ++i) {
    bench.cell.run_slot();
  }
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  EXPECT_EQ(response->request_id, id);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  // Two slots for the mailbox and eight for the grants that are already out.
  const slot_point_extended first = start + 10;
  ASSERT_TRUE(response->applied_time);
  EXPECT_EQ(response->applied_time->frame, first.sfn());
  EXPECT_EQ(response->applied_time->slot, first.slot_index());
  for (unsigned i = 0; i != 300; ++i) {
    bench.cell.run_slot();
  }
  EXPECT_EQ(bench.quiet_prbs(0), 4U);
  // An empty list clears the window.
  bench.post(peer, bench.quiet_window(peer.dapp_id, 0, 0));
  for (unsigned i = 0; i != 12; ++i) {
    bench.cell.run_slot();
  }
  response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  EXPECT_EQ(bench.quiet_prbs(0), 0U);
}

TEST(dapp_e3_isac_function, a_task_that_is_late_over_budget_or_unsupported_is_refused_and_changes_nothing)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench(true, true, true, true);
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  const auto refused = [&](e3ap_dapp_control_action action, e3ap_cause cause, std::optional<isac_task_result> result) {
    auto response = peer.request_as<e3ap_control_response>(std::move(action));
    EXPECT_TRUE(response.has_value());
    if (!response) {
      return e3ap_control_response{};
    }
    EXPECT_EQ(response->response_code, e3ap_response_code::negative);
    EXPECT_EQ(response->cause, std::optional<e3ap_cause>(cause)) << response->detail;
    if (result) {
      auto outcome = isac_codec::decode_outcome(response->control_outcome);
      EXPECT_TRUE(outcome) << outcome.detail;
      if (outcome) {
        EXPECT_EQ(outcome.value->result, *result);
      }
    }
    return *response;
  };
  // Closer than the ten slots that the RAN needs: refused with the slot that it is in.
  const slot_clock_reading now  = bench.now();
  auto                     late = bench.quiet_window(peer.dapp_id, 10, 4);
  late.target_time              = e3ap_time_target{e3ap_relative_slots{9}};
  auto response                 = refused(late, e3ap_cause::target_time_missed, isac_task_result::not_applied);
  ASSERT_TRUE(response.applied_time);
  EXPECT_EQ(response.applied_time->frame, now.slot.sfn);
  EXPECT_EQ(response.applied_time->slot, now.slot.slot);

  // 6 of 51 RBs without an end mute 118 thousandths of the uplink, with the sensing slot 123: over the 100 allowed.
  response = refused(
      bench.quiet_window(peer.dapp_id, 10, 6), e3ap_cause::resource_exhausted, isac_task_result::budget_exceeded);
  auto outcome = isac_codec::decode_outcome(response.control_outcome);
  ASSERT_TRUE(outcome);
  EXPECT_EQ(outcome.value->muted_permille, std::optional<uint16_t>(123));
  EXPECT_EQ(outcome.value->budget_permille, std::optional<uint16_t>(100));
  // The same RBs for 50 of 100 slots fit; 17 RBs in a slot do not, whatever their duration.
  auto wide           = bench.quiet_window(peer.dapp_id, 0, 17);
  wide.validity_slots = 1;
  refused(wide, e3ap_cause::resource_exhausted, isac_task_result::budget_exceeded);
  refused(bench.quiet_window(peer.dapp_id, 48, 4), e3ap_cause::invalid_request, isac_task_result::unsupported);

  isac_task_request silence;
  silence.cell = 0;
  silence.task = isac_quiet_window{{{10, 2}}, isac_quietness::radio_silence};
  response     = refused(bench.task(peer.dapp_id, silence, isac_task_quiet_window),
                     e3ap_cause::invalid_request,
                     isac_task_result::unsupported);
  EXPECT_NE(response.detail.find("noNewUplinkData"), std::string::npos);

  isac_task_request dense;
  dense.task = isac_sensing_schedule{20, 3, 4, isac_quietness::no_new_uplink_data};
  refused(bench.task(peer.dapp_id, dense, isac_task_sensing_schedule),
          e3ap_cause::resource_exhausted,
          isac_task_result::budget_exceeded);
  // A task under the identifier of another, a cell that is not served, octets that are no task.
  refused(bench.task(peer.dapp_id, dense, isac_task_quiet_window),
          e3ap_cause::invalid_request,
          isac_task_result::not_applied);
  silence.cell = 4;
  silence.task = isac_quiet_window{{{10, 2}}, isac_quietness::no_new_uplink_data};
  refused(bench.task(peer.dapp_id, silence, isac_task_quiet_window),
          e3ap_cause::invalid_request,
          isac_task_result::not_applied);
  auto garbage        = bench.quiet_window(peer.dapp_id, 10, 4);
  garbage.action_data = {0xff, 0xff, 0xff};
  refused(garbage, e3ap_cause::invalid_request, std::nullopt);

  for (unsigned i = 0; i != 30; ++i) {
    bench.cell.run_slot();
    EXPECT_EQ(bench.quiet_prbs(8), 0U);
  }
  slot_sensing_state state;
  ASSERT_TRUE(bench.plane->cell(to_du_cell_index(0))->read_sensing_state(state));
  EXPECT_EQ(state.generation, 0U);
}

TEST(dapp_e3_isac_function, a_sensing_schedule_task_replaces_the_configured_schedule_from_its_target_slot)
{
  OCUDU_SKIP_WITHOUT_SCTP();
  isac_bench   bench(true, true, true, true);
  e3_test_peer peer(bench.created.server->port(), capabilities());
  ASSERT_TRUE(peer.setup());
  ASSERT_TRUE(peer.request_as<e3ap_subscription_response>(bench.request(peer.dapp_id, {isac_product_sensing_tasks})));
  ASSERT_TRUE(next_product<isac_task_state>(peer, isac_product_sensing_tasks));

  // One slot in 40 from 12 slots ahead: 25 thousandths of the uplink.
  isac_task_request request;
  request.task                     = isac_sensing_schedule{40, 7, 1, isac_quietness::no_new_uplink_data};
  auto action                      = bench.task(peer.dapp_id, request, isac_task_sensing_schedule);
  action.target_time               = e3ap_time_target{e3ap_relative_slots{12}};
  const slot_point_extended target = to_slot_point_extended(bench.now().slot) + 12;
  bench.post(peer, action);
  for (unsigned i = 0; i != 6; ++i) {
    bench.cell.run_slot();
  }
  auto response = peer.receive_as<e3ap_control_response>();
  ASSERT_TRUE(response);
  ASSERT_EQ(response->response_code, e3ap_response_code::positive) << response->detail;
  ASSERT_TRUE(response->applied_time);
  EXPECT_EQ(response->applied_time->slot, target.slot_index());
  auto state = next_product<isac_task_state>(peer, isac_product_sensing_tasks);
  ASSERT_TRUE(state);
  ASSERT_TRUE(state->sensing_schedule.has_value());
  EXPECT_EQ(state->sensing_schedule->period_slots, 40);
  EXPECT_EQ(state->sensing_schedule->offset_slots, 7);
  EXPECT_EQ(state->schedule_origin, std::optional<isac_task_origin>(isac_task_origin::e3_task));
  EXPECT_EQ(state->muted_permille, 25);
  // From the target on, every slot whose count is 7 modulo 40 is kept free; none before.
  unsigned sensing_slots = 0;
  for (unsigned i = 0; i != 120; ++i) {
    const slot_point_extended slot  = bench.cell.run_slot();
    const bool                quiet = bench.quiet_prbs(0) == nof_blocks;
    EXPECT_EQ(quiet, slot >= target && slot.without_hyper_sfn().count() % 40 == 7)
        << slot.sfn() << "." << slot.slot_index();
    sensing_slots += quiet ? 1 : 0;
  }
  EXPECT_GE(sensing_slots, 2U);
}
