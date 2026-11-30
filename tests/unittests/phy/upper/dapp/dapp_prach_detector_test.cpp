// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "ocudu/ocudulog/ocudulog.h"
#include "ocudu/ocuduvec/conversion.h"
#include "ocudu/ocuduvec/dot_prod.h"
#include "ocudu/phy/support/prach_buffer.h"
#include "ocudu/phy/support/support_factories.h"
#include "ocudu/phy/upper/channel_processors/prach/factories.h"
#include "ocudu/phy/upper/dapp/prach_dapp_detector.h"
#include "ocudu/phy/upper/dapp/upper_phy_dapp_data_router.h"
#include "ocudu/phy/upper/dapp/upper_phy_dapp_hook_provider.h"
#include "ocudu/ran/prach/prach_constants.h"
#include "ocudu/ran/prach/prach_cyclic_shifts.h"
#include "ocudu/ran/prach/prach_preamble_information.h"
#include "ocudu/support/math/math_utils.h"
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime.h>
#endif

using namespace ocudu;

namespace {

constexpr float    not_provided = std::numeric_limits<float>::quiet_NaN();
constexpr unsigned nof_fields   = OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1;

/// Records every invocation and answers with scripted rows, or with a zero-lag correlation detector.
class scripted_target final : public prach_dapp_detector_target
{
public:
  bool     active() const noexcept override { return is_active; }
  uint32_t lane_count() const noexcept override { return 2; }
  uint32_t worker_id(uint32_t lane) const noexcept override { return 20 + lane; }
  uint32_t backend_id() const noexcept override { return backend; }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_prach_detector_input_v1& input,
                                        ocudu_dapp_prach_detector_output_v1&      output) noexcept override
  {
    ++invocations;
    last_lane  = lane;
    metadata   = *static_cast<const ocudu_dapp_prach_detector_metadata_v1*>(input.prach.metadata.data);
    rx_tensor  = input.rx_symbols;
    rx_symbols = read(input.rx_symbols, input.invocation.execution_stream);
    roots      = read(input.root_sequences, input.invocation.execution_stream);
    if (status != OCUDU_DAPP_OK_V1) {
      return {status, true};
    }
    std::vector<float> values(static_cast<size_t>(metadata.nof_preamble_indices) * nof_fields, 0.0F);
    for (unsigned row = 0; row != metadata.nof_preamble_indices; ++row) {
      float* fields = values.data() + static_cast<size_t>(row) * nof_fields;
      if (correlate) {
        // Scale-invariant zero-lag correlation of port 0, symbol 0 with the preamble's root.
        const unsigned length = metadata.sequence_length;
        const unsigned root   = (metadata.start_preamble_index + row) / metadata.nof_shifts_per_root;
        cf_t           sum;
        float          energy = 0.0F;
        for (unsigned k = 0; k != length; ++k) {
          sum += rx_symbols[k] * std::conj(roots[root * length + k]);
          energy += std::norm(rx_symbols[k]);
        }
        const float metric                             = 2.0F * std::norm(sum) / (static_cast<float>(length) * energy);
        fields[OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1] = metric >= 1.0F ? 1.0F : 0.0F;
        fields[OCUDU_DAPP_PRACH_DETECTION_METRIC_V1]   = metric;
        fields[OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1] = 0.0F;
      } else {
        std::copy(rows[row].begin(), rows[row].end(), fields);
      }
    }
    write(output.detections, values);
    if (replace_output) {
      ++output.detections.allocation_id;
    }
    return {OCUDU_DAPP_OK_V1, false};
  }

  void report_completion_deadline(uint32_t, const ocudu_dapp_invocation_v1&, uint64_t, uint64_t) noexcept override
  {
    ++completion_misses;
  }
  void report_invalid_output(uint32_t, const ocudu_dapp_invocation_v1&) noexcept override { ++invalid_outputs; }
  void report_fallback(uint32_t, dapp::class_a_fallback_reason reason) noexcept override
  {
    ++fallbacks;
    last_reason = reason;
  }

  /// Every row not detected, with a finite metric.
  void reset_rows()
  {
    for (auto& row : rows) {
      row.fill(0.0F);
      row[OCUDU_DAPP_PRACH_DETECTION_METRIC_V1]   = 0.25F;
      row[OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1] = not_provided;
      row[OCUDU_DAPP_PRACH_DETECTION_SNR_DB_V1]   = not_provided;
    }
  }

  void detect_row(unsigned row, float time_advance_s, float metric, float power_dB)
  {
    rows[row][OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1]       = 1.0F;
    rows[row][OCUDU_DAPP_PRACH_DETECTION_TIME_ADVANCE_S_V1] = time_advance_s;
    rows[row][OCUDU_DAPP_PRACH_DETECTION_METRIC_V1]         = metric;
    rows[row][OCUDU_DAPP_PRACH_DETECTION_POWER_DB_V1]       = power_dB;
  }

  scripted_target() { reset_rows(); }

  bool                                          is_active      = true;
  uint32_t                                      backend        = OCUDU_DAPP_BACKEND_HOST_V1;
  ocudu_dapp_status_v1                          status         = OCUDU_DAPP_OK_V1;
  bool                                          correlate      = false;
  bool                                          replace_output = false;
  std::array<std::array<float, nof_fields>, 64> rows{};
  unsigned                                      invocations{};
  unsigned                                      invalid_outputs{};
  unsigned                                      fallbacks{};
  unsigned                                      completion_misses{};
  uint32_t                                      last_lane{};
  dapp::class_a_fallback_reason                 last_reason{};
  ocudu_dapp_prach_detector_metadata_v1         metadata{};
  ocudu_dapp_tensor_view_v1                     rx_tensor{};
  std::vector<cf_t>                             rx_symbols;
  std::vector<cf_t>                             roots;

private:
  static std::vector<cf_t> read(const ocudu_dapp_tensor_view_v1& tensor, uint64_t stream)
  {
    std::vector<cf_t> values(tensor.byte_length / sizeof(cf_t));
    const void*       source = reinterpret_cast<const void*>(static_cast<uintptr_t>(tensor.native_handle));
#ifdef ENABLE_CUDA
    if (tensor.domain == OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1) {
      // The adapter enqueued the tensor on the invocation stream.
      EXPECT_EQ(cudaStreamSynchronize(reinterpret_cast<cudaStream_t>(static_cast<uintptr_t>(stream))), cudaSuccess);
      EXPECT_EQ(cudaMemcpy(values.data(), source, tensor.byte_length, cudaMemcpyDeviceToHost), cudaSuccess);
      return values;
    }
#endif
    static_cast<void>(stream);
    std::copy_n(static_cast<const cf_t*>(source), values.size(), values.begin());
    return values;
  }

  static void write(const ocudu_dapp_tensor_view_v1& tensor, const std::vector<float>& values)
  {
    void* destination = reinterpret_cast<void*>(static_cast<uintptr_t>(tensor.native_handle));
#ifdef ENABLE_CUDA
    if (tensor.domain == OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1) {
      EXPECT_EQ(cudaMemcpy(destination, values.data(), tensor.byte_length, cudaMemcpyHostToDevice), cudaSuccess);
      return;
    }
#endif
    std::copy_n(values.begin(), tensor.byte_length / sizeof(float), static_cast<float*>(destination));
  }
};

/// Host detector stand-in with a recognisable result.
class fallback_detector final : public prach_detector
{
public:
  explicit fallback_detector(unsigned& calls_) : calls(calls_) {}

  prach_detection_result detect(const prach_buffer&, const configuration&) override
  {
    ++calls;
    prach_detection_result result;
    result.rssi_dB = 42.0F;
    return result;
  }

private:
  unsigned& calls;
};

class fallback_factory final : public prach_detector_factory
{
public:
  using prach_detector_factory::create;
  std::unique_ptr<prach_detector>           create() override { return std::make_unique<fallback_detector>(calls); }
  std::unique_ptr<prach_detector_validator> create_validator() override { return nullptr; }

  unsigned calls{};
};

/// A short preamble occasion: format B4 at 30 kHz.
prach_detector::configuration short_configuration(unsigned nof_rx_ports = 2, unsigned zcz = 0)
{
  prach_detector::configuration config{};
  config.root_sequence_index   = 10;
  config.format                = prach_format_type::B4;
  config.restricted_set        = restricted_set_config::UNRESTRICTED;
  config.zero_correlation_zone = zcz;
  config.start_preamble_index  = 0;
  config.nof_preamble_indices  = 64;
  config.ra_scs                = prach_subcarrier_spacing::kHz30;
  config.nof_rx_ports          = nof_rx_ports;
  config.slot                  = slot_point(1, 123, 7);
  return config;
}

/// A long preamble occasion: format 0 at 1.25 kHz.
prach_detector::configuration long_configuration(unsigned zcz)
{
  prach_detector::configuration config = short_configuration(2, zcz);
  config.root_sequence_index           = 400;
  config.format                        = prach_format_type::zero;
  config.ra_scs                        = prach_subcarrier_spacing::kHz1_25;
  return config;
}

prach_preamble_information preamble_info(const prach_detector::configuration& config)
{
  return is_long_preamble(config.format) ? get_prach_preamble_long_info(config.format)
                                         : get_prach_preamble_short_info(config.format, config.ra_scs, false);
}

/// Unit-magnitude frequency-domain root sequence of a preamble index (cyclic shift included).
std::vector<cf_t> preamble_sequence(const prach_detector::configuration& config, unsigned preamble)
{
  auto                           generator = create_prach_generator_factory_sw()->create();
  prach_generator::configuration generator_config{
      config.format, config.root_sequence_index, preamble, config.restricted_set, config.zero_correlation_zone};
  span<const cf_t>  sequence = generator->generate(generator_config);
  const unsigned    length   = preamble_info(config).sequence_length;
  std::vector<cf_t> result(sequence.begin(), sequence.begin() + length);
  for (cf_t& value : result) {
    value /= std::abs(value);
  }
  return result;
}

/// Fills every port and symbol of occasion 0 with \p generate(port, symbol, subcarrier).
template <typename Generator>
void fill(prach_buffer& buffer, const prach_detector::configuration& config, Generator&& generate)
{
  const auto info = preamble_info(config);
  for (unsigned port = 0; port != config.nof_rx_ports; ++port) {
    for (unsigned symbol = 0; symbol != info.nof_symbols; ++symbol) {
      span<cbf16_t> destination = buffer.get_symbol(port, 0, 0, symbol);
      for (unsigned k = 0; k != info.sequence_length; ++k) {
        destination[k] = cbf16_t(generate(port, symbol, k));
      }
    }
  }
}

std::unique_ptr<prach_buffer> make_buffer(const prach_detector::configuration& config, unsigned nof_ports = 2)
{
  return is_long_preamble(config.format) ? create_prach_buffer_long(nof_ports, 1)
                                         : create_prach_buffer_short(nof_ports, 1, 1);
}

/// Pseudo-random samples, a different value on each port, symbol and subcarrier.
cf_t pattern(unsigned port, unsigned symbol, unsigned k)
{
  const float phase =
      0.37F * static_cast<float>(k) + 1.1F * static_cast<float>(symbol) + 2.3F * static_cast<float>(port);
  return {0.1F * std::cos(phase) + 0.01F * port, 0.1F * std::sin(phase) - 0.003F * symbol};
}

struct adapter_fixture {
  explicit adapter_fixture(prach_detector::configuration config_ = short_configuration()) : config(config_)
  {
    buffer = make_buffer(config);
    fill(*buffer, config, pattern);
    factory =
        create_prach_dapp_detector_factory(fallback, target, create_prach_generator_factory_sw(), {.nof_lanes = 2});
    EXPECT_NE(factory, nullptr);
    detector = factory->create();
    EXPECT_NE(detector, nullptr);
  }

  prach_detection_result detect() { return detector->detect(*buffer, config); }

  prach_detector::configuration           config;
  std::unique_ptr<prach_buffer>           buffer;
  std::shared_ptr<scripted_target>        target   = std::make_shared<scripted_target>();
  std::shared_ptr<fallback_factory>       fallback = std::make_shared<fallback_factory>();
  std::shared_ptr<prach_detector_factory> factory;
  std::unique_ptr<prach_detector>         detector;
};

/// RSSI as OCUDU's generic detector computes it.
float expected_rssi_dB(const prach_buffer& buffer, const prach_detector::configuration& config)
{
  const auto info = preamble_info(config);
  float      rssi = 0.0F;
  for (unsigned port = 0; port != config.nof_rx_ports; ++port) {
    for (unsigned symbol = 0; symbol != info.nof_symbols; ++symbol) {
      rssi += ocuduvec::average_power(buffer.get_symbol(port, 0, 0, symbol));
    }
  }
  return convert_power_to_dB(rssi / static_cast<float>(config.nof_rx_ports * info.nof_symbols));
}

void expect_tensors_of(const scripted_target& target, prach_buffer& buffer, const prach_detector::configuration& config)
{
  const auto     info   = preamble_info(config);
  const unsigned length = info.sequence_length;
  ASSERT_EQ(target.rx_symbols.size(), static_cast<size_t>(config.nof_rx_ports) * info.nof_symbols * length);
  std::vector<cf_t> expected(length);
  for (unsigned port = 0; port != config.nof_rx_ports; ++port) {
    for (unsigned symbol = 0; symbol != info.nof_symbols; ++symbol) {
      ocuduvec::convert(expected, buffer.get_symbol(port, 0, 0, symbol));
      for (unsigned k = 0; k != length; ++k) {
        ASSERT_EQ(target.rx_symbols[(port * info.nof_symbols + symbol) * length + k], expected[k]);
      }
    }
  }
  const auto& prach = target.metadata;
  ASSERT_EQ(target.roots.size(), static_cast<size_t>(prach.nof_roots) * length);
  for (unsigned root = 0; root != prach.nof_roots; ++root) {
    const auto sequence = preamble_sequence(config, root * prach.nof_shifts_per_root);
    for (unsigned k = 0; k != length; ++k) {
      ASSERT_EQ(target.roots[root * length + k], sequence[k]);
      ASSERT_NEAR(std::abs(target.roots[root * length + k]), 1.0F, 1e-6F);
    }
  }
}

TEST(prach_dapp_detector, hands_the_module_the_prach_symbols_roots_and_occasion_metadata)
{
  adapter_fixture test;
  test.detect();
  ASSERT_EQ(test.target->invocations, 1U);
  EXPECT_EQ(test.target->last_lane, 0U);
  EXPECT_EQ(test.fallback->calls, 0U);

  const auto& prach = test.target->metadata;
  const auto  info  = preamble_info(test.config);
  EXPECT_EQ(prach.format, OCUDU_DAPP_PRACH_FORMAT_B4_V1);
  EXPECT_EQ(prach.subcarrier_spacing_hz, 30000U);
  EXPECT_EQ(prach.nof_rx_ports, 2U);
  EXPECT_EQ(prach.nof_symbols, 12U);
  EXPECT_EQ(prach.sequence_length, 139U);
  EXPECT_EQ(prach.root_sequence_index, 10U);
  EXPECT_EQ(prach.zero_correlation_zone, 0U);
  EXPECT_EQ(prach.cyclic_shift_length, 0U);
  EXPECT_EQ(prach.restricted_set, OCUDU_DAPP_PRACH_UNRESTRICTED_V1);
  EXPECT_EQ(prach.start_preamble_index, 0U);
  EXPECT_EQ(prach.nof_preamble_indices, 64U);
  EXPECT_EQ(prach.nof_shifts_per_root, 1U);
  EXPECT_EQ(prach.nof_roots, 64U);
  EXPECT_EQ(prach.flags, 0U);
  for (unsigned root = 0; root != 64; ++root) {
    EXPECT_EQ(prach.root_u[root], prach_get_sequence_number(10 + root, false));
  }
  EXPECT_DOUBLE_EQ(prach.cyclic_prefix_s, info.cp_length.to_seconds());
  const double cp_samples = std::floor(info.cp_length.to_seconds() * 139.0 * 30000.0);
  EXPECT_DOUBLE_EQ(prach.max_time_advance_s, (std::min(139.0, cp_samples) + 1.0) / (139.0 * 30000.0));
  EXPECT_EQ(test.target->rx_tensor.layout_id, OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1);
  EXPECT_EQ(test.target->rx_tensor.domain, OCUDU_DAPP_MEM_HOST_V1);
  expect_tensors_of(*test.target, *test.buffer, test.config);
}

TEST(prach_dapp_detector, shifts_and_roots_follow_the_cyclic_shift_of_the_zero_correlation_zone)
{
  for (unsigned zcz : {1U, 12U}) {
    adapter_fixture test(long_configuration(zcz));
    test.detect();
    ASSERT_EQ(test.target->invocations, 1U);
    const auto&    prach = test.target->metadata;
    const unsigned n_cs =
        prach_cyclic_shifts_get(prach_subcarrier_spacing::kHz1_25, restricted_set_config::UNRESTRICTED, zcz);
    const unsigned shifts = std::min(64U, 839U / n_cs);
    EXPECT_EQ(prach.format, OCUDU_DAPP_PRACH_FORMAT_0_V1);
    EXPECT_EQ(prach.subcarrier_spacing_hz, 1250U);
    EXPECT_EQ(prach.sequence_length, 839U);
    EXPECT_EQ(prach.nof_symbols, 1U);
    EXPECT_EQ(prach.cyclic_shift_length, n_cs);
    EXPECT_EQ(prach.nof_shifts_per_root, shifts);
    EXPECT_EQ(prach.nof_roots, divide_ceil(64U, shifts));
    for (unsigned root = 0; root != prach.nof_roots; ++root) {
      EXPECT_EQ(prach.root_u[root], prach_get_sequence_number(400 + root, true));
    }
    const auto   info       = preamble_info(test.config);
    const double cp_samples = std::floor(info.cp_length.to_seconds() * 839.0 * 1250.0);
    EXPECT_DOUBLE_EQ(prach.max_time_advance_s,
                     (std::min(static_cast<double>(n_cs), cp_samples) + 1.0) / (839.0 * 1250.0));
    expect_tensors_of(*test.target, *test.buffer, test.config);
  }
}

TEST(prach_dapp_detector, maps_the_detected_rows_to_the_detection_result)
{
  auto config                 = short_configuration();
  config.start_preamble_index = 4;
  config.nof_preamble_indices = 20;
  adapter_fixture test(config);
  test.target->detect_row(3, 1.0e-6F, 2.5F, -3.0F);
  test.target->detect_row(7, 0.0F, 1.0F, not_provided);
  const auto result = test.detect();
  EXPECT_EQ(test.fallback->calls, 0U);
  EXPECT_EQ(test.target->metadata.start_preamble_index, 4U);
  EXPECT_EQ(test.target->metadata.nof_preamble_indices, 20U);

  ASSERT_EQ(result.preambles.size(), 2U);
  EXPECT_EQ(result.preambles[0].preamble_index, 7U);
  EXPECT_NEAR(result.preambles[0].time_advance.to_seconds(), 1.0e-6, 1.0e-9);
  EXPECT_FLOAT_EQ(result.preambles[0].detection_metric, 2.5F);
  EXPECT_FLOAT_EQ(result.preambles[0].preamble_power_dB, -3.0F);
  EXPECT_EQ(result.preambles[1].preamble_index, 11U);
  EXPECT_EQ(result.preambles[1].time_advance.to_seconds(), 0.0);
  EXPECT_FLOAT_EQ(result.preambles[1].detection_metric, 1.0F);
  // Without the module's power the host estimates it.
  EXPECT_TRUE(std::isfinite(result.preambles[1].preamble_power_dB));

  // The rest of the result as OCUDU's generic detector reports it: 256-point correlation, 0.8 of the delay window.
  EXPECT_FLOAT_EQ(result.rssi_dB, expected_rssi_dB(*test.buffer, test.config));
  const auto     info     = preamble_info(test.config);
  const double   rate     = 256.0 * 30000.0;
  const unsigned cp_prach = static_cast<unsigned>(std::floor(info.cp_length.to_seconds() * 139.0 * 30000.0));
  EXPECT_EQ(result.time_resolution, phy_time_unit::from_seconds(1.0 / rate));
  EXPECT_EQ(result.time_advance_max,
            phy_time_unit::from_seconds(static_cast<double>(cp_prach * 256 / 139) * 0.8 / rate));
}

TEST(prach_dapp_detector, the_host_estimates_the_power_of_a_detected_preamble)
{
  // Preamble 0 at power -6 dB on every port and symbol, no delay.
  adapter_fixture test;
  const auto      sequence = preamble_sequence(test.config, 0);
  fill(*test.buffer, test.config, [&](unsigned, unsigned, unsigned k) { return 0.5F * sequence[k]; });
  test.target->detect_row(0, 0.0F, 3.0F, not_provided);
  const auto result = test.detect();
  ASSERT_EQ(result.preambles.size(), 1U);
  EXPECT_NEAR(result.preambles[0].preamble_power_dB, -6.02F, 0.1F);
}

TEST(prach_dapp_detector, an_empty_window_is_served_without_the_module)
{
  adapter_fixture test;
  fill(*test.buffer, test.config, [](unsigned, unsigned, unsigned) { return cf_t(); });
  const auto result = test.detect();
  EXPECT_EQ(test.target->invocations, 0U);
  EXPECT_EQ(test.target->fallbacks, 0U);
  EXPECT_EQ(test.fallback->calls, 0U);
  EXPECT_TRUE(result.preambles.empty());
  EXPECT_EQ(result.rssi_dB, -std::numeric_limits<float>::infinity());
}

TEST(prach_dapp_detector, a_weak_window_still_reaches_the_module)
{
  // A preamble 300 dB down: the module's statistic is scale invariant.
  adapter_fixture test;
  test.target->correlate = true;
  const auto sequence    = preamble_sequence(test.config, 5);
  fill(*test.buffer, test.config, [&](unsigned, unsigned, unsigned k) { return 1e-15F * sequence[k]; });
  const auto result = test.detect();
  EXPECT_EQ(test.target->invocations, 1U);
  EXPECT_EQ(test.fallback->calls, 0U);
  ASSERT_EQ(result.preambles.size(), 1U);
  EXPECT_EQ(result.preambles[0].preamble_index, 5U);
}

TEST(prach_dapp_detector, an_invalid_output_falls_back_to_the_host_detector)
{
  const auto corruptions = {
      +[](scripted_target& target) { target.rows[2][OCUDU_DAPP_PRACH_DETECTION_METRIC_V1] = not_provided; },
      +[](scripted_target& target) { target.rows[2][OCUDU_DAPP_PRACH_DETECTION_METRIC_V1] = INFINITY; },
      +[](scripted_target& target) { target.rows[2][OCUDU_DAPP_PRACH_DETECTION_METRIC_V1] = -0.5F; },
      +[](scripted_target& target) { target.rows[2][OCUDU_DAPP_PRACH_DETECTION_DETECTED_V1] = 0.5F; },
      +[](scripted_target& target) { target.detect_row(2, 0.0F, 0.9F, 0.0F); },
      +[](scripted_target& target) { target.detect_row(2, -1.0e-9F, 2.0F, 0.0F); },
      +[](scripted_target& target) { target.detect_row(2, 1.0e-3F, 2.0F, 0.0F); },
      +[](scripted_target& target) { target.detect_row(2, not_provided, 2.0F, 0.0F); },
      +[](scripted_target& target) { target.detect_row(2, 0.0F, 2.0F, INFINITY); },
      +[](scripted_target& target) { target.replace_output = true; },
  };
  for (const auto corrupt : corruptions) {
    adapter_fixture test;
    corrupt(*test.target);
    const auto result = test.detect();
    EXPECT_EQ(test.target->invocations, 1U);
    EXPECT_EQ(test.target->invalid_outputs, 1U);
    EXPECT_EQ(test.fallback->calls, 1U);
    EXPECT_FLOAT_EQ(result.rssi_dB, 42.0F);
  }
}

TEST(prach_dapp_detector, a_declined_invocation_or_an_inactive_hook_keeps_the_host_detector)
{
  adapter_fixture declined;
  declined.target->status = OCUDU_DAPP_UNSUPPORTED_V1;
  EXPECT_FLOAT_EQ(declined.detect().rssi_dB, 42.0F);
  EXPECT_EQ(declined.target->invocations, 1U);
  EXPECT_EQ(declined.fallback->calls, 1U);

  adapter_fixture inactive;
  inactive.target->is_active = false;
  EXPECT_FLOAT_EQ(inactive.detect().rssi_dB, 42.0F);
  EXPECT_EQ(inactive.target->invocations, 0U);
  EXPECT_EQ(inactive.target->fallbacks, 0U);

  adapter_fixture other_backend;
  other_backend.target->backend = OCUDU_DAPP_BACKEND_HIP_V1;
  EXPECT_FLOAT_EQ(other_backend.detect().rssi_dB, 42.0F);
  EXPECT_EQ(other_backend.target->invocations, 0U);
  EXPECT_EQ(other_backend.target->last_reason, dapp::class_a_fallback_reason::device);
}

TEST(prach_dapp_detector, an_occasion_the_adapter_cannot_describe_is_reported_and_kept_on_the_host)
{
  using reason                                                              = dapp::class_a_fallback_reason;
  const std::pair<void (*)(prach_detector::configuration&), reason> cases[] = {
      {+[](prach_detector::configuration& config) { config.restricted_set = restricted_set_config::TYPE_A; },
       reason::unsupported_allocation},
      {+[](prach_detector::configuration& config) { config.format = prach_format_type::A1_B1; },
       reason::unsupported_allocation},
      {+[](prach_detector::configuration& config) { config.ra_scs = prach_subcarrier_spacing::kHz1_25; },
       reason::unsupported_allocation},
      // The buffer holds short sequences.
      {+[](prach_detector::configuration& config) {
         config.format = prach_format_type::zero;
         config.ra_scs = prach_subcarrier_spacing::kHz1_25;
       },
       reason::unsupported_allocation},
      {+[](prach_detector::configuration& config) { config.nof_rx_ports = 3; }, reason::unsupported_rx_ports},
      {+[](prach_detector::configuration& config) { config.nof_rx_ports = 0; }, reason::unsupported_rx_ports},
      {+[](prach_detector::configuration& config) { config.root_sequence_index = 138; }, reason::unsupported_metadata},
      {+[](prach_detector::configuration& config) { config.start_preamble_index = 1; }, reason::unsupported_metadata},
      {+[](prach_detector::configuration& config) { config.nof_preamble_indices = 0; }, reason::unsupported_metadata},
  };
  for (const auto& [corrupt, expected] : cases) {
    adapter_fixture test;
    corrupt(test.config);
    EXPECT_FLOAT_EQ(test.detect().rssi_dB, 42.0F);
    EXPECT_EQ(test.target->invocations, 0U);
    EXPECT_EQ(test.target->fallbacks, 1U);
    EXPECT_EQ(test.target->last_reason, expected);
  }
}

TEST(prach_dapp_detector, a_detector_describes_each_new_configuration_of_its_occasions)
{
  adapter_fixture test;
  const auto      first       = test.config;
  auto            other       = first;
  other.root_sequence_index   = 20;
  other.start_preamble_index  = 8;
  other.nof_preamble_indices  = 16;
  auto unsupported            = first;
  unsupported.restricted_set  = restricted_set_config::TYPE_A;
  unsigned expected_calls     = 0;
  unsigned expected_fallbacks = 0;
  for (const auto& config : {first, other, first, unsupported, first, first}) {
    test.config = config;
    test.detect();
    if (config.restricted_set != restricted_set_config::UNRESTRICTED) {
      ++expected_fallbacks;
      EXPECT_EQ(test.target->fallbacks, expected_fallbacks);
      EXPECT_EQ(test.target->invocations, expected_calls);
      continue;
    }
    ASSERT_EQ(test.target->invocations, ++expected_calls);
    const auto& prach = test.target->metadata;
    EXPECT_EQ(prach.root_sequence_index, config.root_sequence_index);
    EXPECT_EQ(prach.start_preamble_index, config.start_preamble_index);
    EXPECT_EQ(prach.nof_preamble_indices, config.nof_preamble_indices);
    EXPECT_EQ(prach.root_u[0], prach_get_sequence_number(config.root_sequence_index, false));
    expect_tensors_of(*test.target, *test.buffer, config);
  }
  EXPECT_EQ(test.fallback->calls, expected_fallbacks);
}

TEST(prach_dapp_detector, each_detector_takes_a_lane_of_the_executor_concurrency)
{
  // Two lanes: the third detector shares lane 0 (one detection at a time runs per lane).
  adapter_fixture test;
  auto            second = test.factory->create();
  auto            third  = test.factory->create();
  second->detect(*test.buffer, test.config);
  EXPECT_EQ(test.target->last_lane, 1U);
  third->detect(*test.buffer, test.config);
  EXPECT_EQ(test.target->last_lane, 0U);
  EXPECT_EQ(test.target->invocations, 2U);

  // Three lanes on a two-lane target: the detector on lane 2 keeps the host detector.
  auto factory = create_prach_dapp_detector_factory(
      test.fallback, test.target, create_prach_generator_factory_sw(), {.nof_lanes = 3});
  ASSERT_NE(factory, nullptr);
  std::vector<std::unique_ptr<prach_detector>> detectors;
  for (unsigned index = 0; index != 3; ++index) {
    detectors.push_back(factory->create());
    ASSERT_NE(detectors.back(), nullptr);
  }
  detectors[2]->detect(*test.buffer, test.config);
  EXPECT_EQ(test.target->invocations, 2U);
  EXPECT_EQ(test.fallback->calls, 1U);
}

TEST(prach_dapp_detector, the_logging_detector_wraps_the_dapp_path)
{
  adapter_fixture test;
  auto            logged = test.factory->create(ocudulog::fetch_basic_logger("PHY"), true);
  ASSERT_NE(logged, nullptr);
  logged->detect(*test.buffer, test.config);
  EXPECT_EQ(test.target->invocations, 1U);
  EXPECT_EQ(test.fallback->calls, 0U);
}

TEST(prach_dapp_detector, the_hook_provider_decorates_the_prach_detector_factory)
{
  auto target   = std::make_shared<scripted_target>();
  auto fallback = std::make_shared<fallback_factory>();
  auto provider = create_upper_phy_dapp_hook_provider(nullptr, {}, {}, 0, {}, target);
  ASSERT_NE(provider, nullptr);
  auto factory = provider->decorate_prach_detector(fallback, 2);
  ASSERT_NE(factory, nullptr);
  EXPECT_NE(factory, fallback);
  auto detector = factory->create();
  ASSERT_NE(detector, nullptr);
  const auto config = short_configuration();
  auto       buffer = make_buffer(config);
  fill(*buffer, config, pattern);
  detector->detect(*buffer, config);
  EXPECT_EQ(target->invocations, 1U);

  // A provider needs at least one target.
  EXPECT_EQ(create_upper_phy_dapp_hook_provider(nullptr, {}, {}, 0, {}, {}), nullptr);
}

TEST(prach_dapp_detector, the_factory_rejects_an_unusable_configuration)
{
  auto target     = std::make_shared<scripted_target>();
  auto fallback   = std::make_shared<fallback_factory>();
  auto generators = create_prach_generator_factory_sw();
  EXPECT_EQ(create_prach_dapp_detector_factory(nullptr, target, generators, {1}), nullptr);
  EXPECT_EQ(create_prach_dapp_detector_factory(fallback, nullptr, generators, {1}), nullptr);
  EXPECT_EQ(create_prach_dapp_detector_factory(fallback, target, nullptr, {1}), nullptr);
  EXPECT_EQ(create_prach_dapp_detector_factory(fallback, target, generators, {0}), nullptr);
  EXPECT_EQ(create_prach_dapp_detector_factory(
                fallback, target, generators, {.nof_lanes = 1, .deadline = std::chrono::nanoseconds(0)}),
            nullptr);
  EXPECT_EQ(create_native_prach_dapp_detector_target(nullptr), nullptr);
}

#ifdef ENABLE_CUDA
/// PRACH buffer in CUDA managed memory that the device reads in place, laid out [port, symbol, subcarrier].
class managed_prach_buffer final : public prach_buffer
{
public:
  managed_prach_buffer(unsigned nof_ports_, unsigned nof_symbols_, unsigned length_) :
    nof_ports(nof_ports_), nof_symbols(nof_symbols_), length(length_)
  {
    if (cudaMallocManaged(&data, sizeof(cbf16_t) * nof_ports * nof_symbols * length) != cudaSuccess) {
      data = nullptr;
    }
  }
  ~managed_prach_buffer() override { static_cast<void>(cudaFree(data)); }

  unsigned      get_max_nof_ports() const override { return nof_ports; }
  unsigned      get_max_nof_td_occasions() const override { return 1; }
  unsigned      get_max_nof_fd_occasions() const override { return 1; }
  unsigned      get_max_nof_symbols() const override { return nof_symbols; }
  unsigned      get_sequence_length() const override { return length; }
  span<cbf16_t> get_symbol(unsigned port, unsigned, unsigned, unsigned symbol) override
  {
    return {data + get_symbol_offset(port, 0, 0, symbol), length};
  }
  span<const cbf16_t> get_symbol(unsigned port, unsigned, unsigned, unsigned symbol) const override
  {
    return {data + get_symbol_offset(port, 0, 0, symbol), length};
  }
  span<const cbf16_t> get_buffer() const override { return {data, nof_ports * nof_symbols * length}; }
  unsigned            get_symbol_offset(unsigned port, unsigned, unsigned, unsigned symbol) const override
  {
    return (port * nof_symbols + symbol) * length;
  }
  bool        supports_device_prach_buffer_reading() const override { return data != nullptr; }
  const void* get_device_prach_buffer_cbf16() const override { return data; }
  unsigned    get_device_prach_symbol_offset(unsigned port, unsigned, unsigned, unsigned symbol) const override
  {
    return get_symbol_offset(port, 0, 0, symbol);
  }
  bool prepare_device_prach_buffer_reading(void*) const override
  {
    ++device_reads;
    return true;
  }

  mutable unsigned device_reads{};

private:
  unsigned nof_ports;
  unsigned nof_symbols;
  unsigned length;
  cbf16_t* data{};
};

bool cuda_device_available()
{
  int count = 0;
  return cudaGetDeviceCount(&count) == cudaSuccess && count > 0;
}

TEST(prach_dapp_detector, a_cuda_package_reads_a_host_buffer_through_pinned_staging)
{
  if (!cuda_device_available()) {
    GTEST_SKIP() << "no CUDA device";
  }
  adapter_fixture test;
  test.target->backend = OCUDU_DAPP_BACKEND_CUDA_V1;
  test.target->detect_row(1, 2.0e-7F, 1.5F, -1.0F);
  const auto result = test.detect();
  ASSERT_EQ(test.target->invocations, 1U);
  EXPECT_EQ(test.target->fallbacks, 0U);
  EXPECT_EQ(test.target->rx_tensor.domain, OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1);
  expect_tensors_of(*test.target, *test.buffer, test.config);
  ASSERT_EQ(result.preambles.size(), 1U);
  EXPECT_EQ(result.preambles[0].preamble_index, 1U);
  EXPECT_FLOAT_EQ(result.rssi_dB, expected_rssi_dB(*test.buffer, test.config));
}

TEST(prach_dapp_detector, a_cuda_package_reads_a_device_buffer_in_place)
{
  if (!cuda_device_available()) {
    GTEST_SKIP() << "no CUDA device";
  }
  const auto config = short_configuration();
  auto       buffer = std::make_unique<managed_prach_buffer>(2, 12, 139);
  ASSERT_TRUE(buffer->supports_device_prach_buffer_reading());
  fill(*buffer, config, pattern);
  auto target     = std::make_shared<scripted_target>();
  auto fallback   = std::make_shared<fallback_factory>();
  target->backend = OCUDU_DAPP_BACKEND_CUDA_V1;
  target->detect_row(9, 0.0F, 4.0F, not_provided);
  // A completion wall no invocation can meet: the miss is reported and the result still used.
  auto factory =
      create_prach_dapp_detector_factory(fallback,
                                         target,
                                         create_prach_generator_factory_sw(),
                                         {.nof_lanes = 1, .completion_deadline = std::chrono::nanoseconds(1)});
  ASSERT_NE(factory, nullptr);
  auto detector = factory->create();
  for (unsigned occasion = 0; occasion != 2; ++occasion) {
    const auto result = detector->detect(*buffer, config);
    ASSERT_EQ(target->invocations, occasion + 1);
    EXPECT_EQ(buffer->device_reads, occasion + 1);
    EXPECT_EQ(target->fallbacks, 0U);
    expect_tensors_of(*target, *buffer, config);
    ASSERT_EQ(result.preambles.size(), 1U);
    EXPECT_EQ(result.preambles[0].preamble_index, 9U);
    EXPECT_TRUE(std::isfinite(result.preambles[0].preamble_power_dB));
    // The device accumulates the energy in another order.
    EXPECT_NEAR(result.rssi_dB, expected_rssi_dB(*buffer, config), 1e-4F);
  }
  EXPECT_EQ(target->completion_misses, 2U);
  EXPECT_EQ(fallback->calls, 0U);
}
#endif

} // namespace
