// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

/// \file
/// \brief Parity of a PUCCH detector dApp that reproduces OCUDU's receiver, served through the gNB adapter, with
/// OCUDU's PUCCH processor.
///
///     export OCUDU_DAPP_PUCCH_REFERENCE_MODULE=<sdk build>/ref_pucch_ocudu_cpu.so
///     export OCUDU_DAPP_PUCCH_REFERENCE_CUDA_MODULE=<sdk build>/ref_pucch_ocudu_cuda.so
///     pucch_dapp_reference_parity_test
///
/// The module paths default to /ws/.build/sdk/ref_pucch_ocudu_cpu.so and /ws/.build/sdk/ref_pucch_ocudu_cuda.so; a
/// test whose module is absent is skipped. The module is verified, loaded and activated by the native runtime, bound to
/// a hook point, and served through the Class-A PUCCH adapter. Every format is received on noise-only grids and on
/// transmissions over a flat Rayleigh channel from low to high SNR, by the adapter and by OCUDU's processor on the same
/// grid. The decisions must be identical except at threshold ties, the decoded UCI of formats 2, 3 and 4 identical, and
/// the channel-state metrics close.

#include "pucch_dapp_test_helpers.h"
#include "ocudu/dapp/runtime/artifact_verifier.h"
#include "ocudu/dapp/runtime/module_loader.h"
#include "ocudu/dapp/runtime/native_hook_point.h"
#include "ocudu/dapp/runtime/native_instance.h"
#include "ocudu/phy/upper/dapp/pucch_dapp_detector.h"
#include "fmt/format.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime.h>
#endif

using namespace ocudu;
using namespace ocudu::pucch_dapp_test;
using namespace std::chrono_literals;

namespace {

constexpr unsigned nof_fields = OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1;

/// [Implementation-defined] Distance of a normalized detection metric from the threshold (1) within which the two
/// receivers may decide differently.
constexpr float tie_margin = 0.02F;
/// [Implementation-defined] Largest fraction of receptions decided differently at a threshold tie.
constexpr double max_tie_fraction = 0.02;
/// [Implementation-defined] Largest difference of the dB metrics (SINR, EPRE, RSRP).
constexpr float metric_tolerance_dB = 0.1F;

/// Returns the module path of the environment variable \p variable, or \p fallback, when the file exists.
std::optional<std::string> module_path(const char* variable, const char* fallback)
{
  const char* path  = std::getenv(variable);
  std::string value = path != nullptr ? path : fallback;
  if (!std::filesystem::exists(value)) {
    return std::nullopt;
  }
  return value;
}

/// A private catalog holding a read-only copy of the module, as the runtime requires.
class staged_module
{
public:
  explicit staged_module(const std::filesystem::path& source)
  {
    char pattern[] = "/tmp/pucch-dapp-parity-XXXXXX";
    if (::mkdtemp(pattern) == nullptr) {
      return;
    }
    directory = pattern;
    path      = directory / source.filename();
    std::filesystem::copy_file(source, path);
    ::chmod(path.c_str(), 0555);
  }

  ~staged_module()
  {
    std::error_code error;
    std::filesystem::permissions(path, std::filesystem::perms::owner_all, error);
    std::filesystem::remove_all(directory, error);
  }

  std::filesystem::path directory;
  std::filesystem::path path;
};

/// Forwards to the native target and keeps the last invocation's metadata and decision tensor.
class recording_target final : public pucch_dapp_detector_target
{
public:
  explicit recording_target(std::shared_ptr<pucch_dapp_detector_target> base_) : base(std::move(base_)) {}

  bool     active() const noexcept override { return base->active(); }
  uint32_t lane_count() const noexcept override { return base->lane_count(); }
  uint32_t worker_id(uint32_t lane) const noexcept override { return base->worker_id(lane); }
  uint32_t backend_id() const noexcept override { return base->backend_id(); }
  bool     serves(uint32_t format, uint32_t nof_rx_ports, uint32_t nof_prb) const noexcept override
  {
    return base->serves(format, nof_rx_ports, nof_prb);
  }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_pucch_detector_input_v1& input,
                                        ocudu_dapp_pucch_detector_output_v1&      output) noexcept override
  {
    metadata  = *static_cast<const ocudu_dapp_pucch_detector_metadata_v1*>(input.pucch.metadata.data);
    decisions = output.decisions;
    ++invocations;
    return base->invoke(lane, input, output);
  }

  void report_invalid_output(uint32_t lane, const ocudu_dapp_invocation_v1& invocation) noexcept override
  {
    base->report_invalid_output(lane, invocation);
  }
  void report_fallback(uint32_t lane, dapp::class_a_fallback_reason reason) noexcept override
  {
    ++fallbacks;
    base->report_fallback(lane, reason);
  }
  void report_completion_deadline(uint32_t                        lane,
                                  const ocudu_dapp_invocation_v1& invocation,
                                  uint64_t                        observed_latency_ns,
                                  uint64_t                        deadline_ns) noexcept override
  {
    base->report_completion_deadline(lane, invocation, observed_latency_ns, deadline_ns);
  }

  /// The module's rows of the last invocation; the adapter has already waited for the module's work.
  std::vector<float> rows() const
  {
    std::vector<float> values(decisions.byte_length / sizeof(float));
    const void*        source = reinterpret_cast<const void*>(static_cast<uintptr_t>(decisions.native_handle));
#ifdef ENABLE_CUDA
    if (decisions.domain == OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1) {
      EXPECT_EQ(cudaMemcpy(values.data(), source, decisions.byte_length, cudaMemcpyDeviceToHost), cudaSuccess);
      return values;
    }
#endif
    std::memcpy(values.data(), source, decisions.byte_length);
    return values;
  }

  unsigned                              invocations{};
  unsigned                              fallbacks{};
  ocudu_dapp_pucch_detector_metadata_v1 metadata{};
  ocudu_dapp_tensor_view_v1             decisions{};

private:
  std::shared_ptr<pucch_dapp_detector_target> base;
};

/// Counts of a parity run.
struct parity_counts {
  unsigned receptions{};
  unsigned ties{};
  unsigned ocudu_detections{};
  unsigned high_snr{};
  unsigned high_snr_detected{};
};

void expect_close_metric(std::optional<float> expected, std::optional<float> actual, float tolerance, const char* name)
{
  ASSERT_EQ(expected.has_value(), actual.has_value()) << name;
  if (!expected) {
    return;
  }
  if (!std::isfinite(*expected) || !std::isfinite(*actual)) {
    EXPECT_EQ(*expected, *actual) << name;
    return;
  }
  EXPECT_NEAR(*expected, *actual, tolerance) << name;
}

void expect_close_csi(const channel_state_information& expected, const channel_state_information& actual)
{
  expect_close_metric(expected.get_sinr_dB(), actual.get_sinr_dB(), metric_tolerance_dB, "SINR");
  expect_close_metric(expected.get_epre_dB(), actual.get_epre_dB(), metric_tolerance_dB, "EPRE");
  expect_close_metric(expected.get_rsrp_dB(), actual.get_rsrp_dB(), metric_tolerance_dB, "RSRP");
  const auto expected_ta = expected.get_time_alignment();
  const auto actual_ta   = actual.get_time_alignment();
  ASSERT_EQ(expected_ta.has_value(), actual_ta.has_value()) << "time alignment";
  if (expected_ta) {
    EXPECT_NEAR(expected_ta->to_seconds(), actual_ta->to_seconds(), 1e-8) << "time alignment";
  }
}

/// Compares a format 0 or 1 result of the adapter with OCUDU's; \p module_metric is the module's normalized metric.
void expect_same_decision(const pucch_processor_result& expected,
                          const pucch_processor_result& actual,
                          float                         module_metric,
                          parity_counts&                counts)
{
  ++counts.receptions;
  const bool expected_valid = expected.message.get_status() == uci_status::valid;
  const bool actual_valid   = actual.message.get_status() == uci_status::valid;
  counts.ocudu_detections += expected_valid ? 1 : 0;
  if (expected_valid != actual_valid) {
    const bool tie = std::abs(module_metric - 1.0F) < tie_margin ||
                     (expected.detection_metric && std::abs(*expected.detection_metric - 1.0F) < tie_margin);
    EXPECT_TRUE(tie) << "decisions differ away from the threshold: module metric " << module_metric;
    ++counts.ties;
    return;
  }
  if (expected_valid) {
    const auto expected_payload = expected.message.get_full_payload();
    const auto actual_payload   = actual.message.get_full_payload();
    ASSERT_EQ(expected_payload.size(), actual_payload.size());
    EXPECT_TRUE(std::equal(expected_payload.begin(), expected_payload.end(), actual_payload.begin()));
  }
  ASSERT_EQ(expected.detection_metric.has_value(), actual.detection_metric.has_value());
  if (expected.detection_metric) {
    EXPECT_NEAR(
        *expected.detection_metric, *actual.detection_metric, 1e-3F * std::max(1.0F, *expected.detection_metric));
  }
  expect_close_csi(expected.csi, actual.csi);
}

/// Compares a format 2, 3 or 4 result of the adapter with OCUDU's.
void expect_same_uci(const pucch_processor_result& expected,
                     const pucch_processor_result& actual,
                     parity_counts&                counts)
{
  ++counts.receptions;
  const bool expected_valid = expected.message.get_status() == uci_status::valid;
  counts.ocudu_detections += expected_valid ? 1 : 0;
  if (expected.message.get_status() != actual.message.get_status()) {
    // A soft bit on a quantization boundary can flip a marginal decoding.
    ++counts.ties;
    return;
  }
  if (expected_valid) {
    const auto expected_payload = expected.message.get_full_payload();
    const auto actual_payload   = actual.message.get_full_payload();
    ASSERT_EQ(expected_payload.size(), actual_payload.size());
    EXPECT_TRUE(std::equal(expected_payload.begin(), expected_payload.end(), actual_payload.begin()));
  }
  expect_close_csi(expected.csi, actual.csi);
}

/// Per-sample SNRs of the transmissions, in dB; NaN for a noise-only grid.
const std::array<float, 7> snrs_dB = {std::numeric_limits<float>::quiet_NaN(), -12.0F, -6.0F, -3.0F, 0.0F, 6.0F, 20.0F};
constexpr unsigned         nof_trials = 6;

void expect_parity(const std::string& module, uint32_t backend, bool map_results = true)
{
  staged_module staged(module);
  ASSERT_FALSE(staged.directory.empty());
  dapp::artifact_verifier verifier(staged.directory.string());
  auto                    inspected = verifier.inspect(staged.path.string());
  ASSERT_TRUE(inspected);
  auto approved = verifier.verify(staged.path.string(), inspected.digest);
  ASSERT_TRUE(approved);
  ocudu_dapp_host_info_v1 host{};
  host.struct_size = sizeof(host);
  host.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  host.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  auto library     = dapp::load_native_module(std::move(*approved.artifact), host);
  ASSERT_TRUE(library.library) << library.detail;
  ocudu_dapp_host_api_v1 api{};
  api.struct_size = sizeof(api);
  api.abi_major   = OCUDU_DAPP_ABI_MAJOR_V1;
  api.abi_minor   = OCUDU_DAPP_ABI_MINOR_V1;
  auto created    = dapp::native_instance::create(library.library, api, nullptr, backend);
  ASSERT_TRUE(created) << created.operation.detail;
  auto& instance = *created.instance;
  ASSERT_TRUE(instance.prepare(nullptr, nullptr));
  ASSERT_TRUE(instance.arm(nullptr));
  ASSERT_TRUE(instance.enter_shadow());
  ASSERT_TRUE(instance.activate());

  auto point = dapp::native_hook_point::create(OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1, 0, 1);
  ASSERT_TRUE(point) << point.detail;
  std::shared_ptr<dapp::native_hook_point> hook(std::move(point.point));
  ASSERT_EQ(hook->activate(instance), OCUDU_DAPP_OK_V1);

  constexpr unsigned max_ports     = 4;
  auto               target        = std::make_shared<recording_target>(create_native_pucch_dapp_detector_target(hook));
  auto               ocudu_factory = make_ocudu_pucch_processor_factory(max_ports);
  auto               factory       = create_pucch_dapp_processor_factory(make_ocudu_pucch_processor_factory(max_ports),
                                                     target,
                                                     make_uci_decoder_factory(),
                                                                         {.nof_lanes = 1, .map_results = map_results});
  ASSERT_NE(factory, nullptr);
  auto adapter = factory->create();
  auto ocudu   = ocudu_factory->create();
  ASSERT_NE(adapter, nullptr);
  ASSERT_NE(ocudu, nullptr);

  std::mt19937         rng(2026);
  sequence_transmitter sequences;
  coded_transmitter    coded;
  parity_counts        counts;
  unsigned             nof_calls = 0;
  const auto           grid_for  = [&](unsigned nof_ports, float snr_dB, auto&& transmit) {
    auto grid = make_grid(nof_ports);
    fill_noise(*grid, nof_ports, 1.0F, rng);
    if (!std::isnan(snr_dB)) {
      transmit(*grid, std::sqrt(convert_dB_to_power(snr_dB)));
    }
    return grid;
  };

  // Format 0: one HARQ-ACK bit; two bits with SR and hopping on two ports; SR only on four ports.
  for (const auto& config : {format0(1, 1, false, false), format0(2, 2, true, true), format0(4, 0, true, false)}) {
    for (const float snr : snrs_dB) {
      for (unsigned trial = 0; trial != nof_trials; ++trial) {
        SCOPED_TRACE(fmt::format("format 0, {} ports, {} HARQ-ACK, SNR {} dB, trial {}",
                                 config.ports.size(),
                                 config.nof_harq_ack,
                                 snr,
                                 trial));
        // The cyclic shift of HARQ-ACK 1 (one bit) or (1, 1) (two bits), with positive SR when it has one.
        const unsigned m_cs     = config.nof_harq_ack == 0 ? 0
                                                           : (config.nof_harq_ack == 1 ? (config.sr_opportunity ? 9 : 6)
                                                                                       : (config.sr_opportunity ? 7 : 6));
        auto           grid     = grid_for(config.ports.size(), snr, [&](resource_grid& g, float amplitude) {
          sequences.add_format0(g, config, m_cs, amplitude, rng);
        });
        const auto     expected = ocudu->process(grid->get_reader(), config);
        const auto     actual   = adapter->process(grid->get_reader(), config);
        ++nof_calls;
        ASSERT_EQ(target->invocations, nof_calls);
        expect_same_decision(expected, actual, target->rows()[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1], counts);
        if (snr >= 20.0F) {
          ++counts.high_snr;
          counts.high_snr_detected += expected.message.get_status() == uci_status::valid ? 1 : 0;
        }
      }
    }
  }

  // Format 1: three UEs on a resource, one of which transmits; with and without hopping, short and long resources. A
  // resource whose UEs use every DM-RS OCC leaves OCUDU's noise estimate without degrees of freedom (the metrics are
  // then rounding noise), so every resource has a DM-RS OCC to spare.
  struct format1_case {
    unsigned nof_ports;
    unsigned nof_symbols;
    bool     hopping;
  };
  for (const auto& entry :
       {format1_case{1, 14, false}, format1_case{2, 14, true}, format1_case{4, 6, false}, format1_case{2, 9, true}}) {
    auto base = format1(entry.nof_ports, 2, entry.hopping, 0, 0, entry.nof_symbols);
    pucch_processor::format1_batch_configuration batch(base);
    batch.entries.insert(6, 0, {.context = std::nullopt, .nof_harq_ack = 1});
    batch.entries.insert(3, 1, {.context = std::nullopt, .nof_harq_ack = 0});
    // Transmissions of the first UE (HARQ-ACK (1, 0)).
    const std::array<uint8_t, 2> bits = {1, 0};
    for (const float snr : snrs_dB) {
      for (unsigned trial = 0; trial != nof_trials; ++trial) {
        SCOPED_TRACE(fmt::format(
            "format 1, {} ports, {} symbols, SNR {} dB, trial {}", entry.nof_ports, entry.nof_symbols, snr, trial));
        auto       grid     = grid_for(entry.nof_ports, snr, [&](resource_grid& g, float amplitude) {
          sequences.add_format1(g, base, bits, amplitude, rng);
        });
        const auto expected = ocudu->process(grid->get_reader(), batch);
        const auto actual   = adapter->process(grid->get_reader(), batch);
        ++nof_calls;
        ASSERT_EQ(target->invocations, nof_calls);
        ASSERT_EQ(actual.size(), expected.size());
        const auto rows = target->rows();
        unsigned   row  = 0;
        for (const auto& result : expected) {
          ASSERT_TRUE(actual.contains(result.initial_cyclic_shift, result.time_domain_occ));
          expect_same_decision(result.value,
                               actual.get(result.initial_cyclic_shift, result.time_domain_occ),
                               rows[row * nof_fields + OCUDU_DAPP_PUCCH_DECISION_METRIC_V1],
                               counts);
          ++row;
        }
        if (snr >= 20.0F) {
          ++counts.high_snr;
          counts.high_snr_detected += expected.get(0, 0).message.get_status() == uci_status::valid ? 1 : 0;
        }
      }
    }
  }

  // Formats 2, 3 and 4 with block-coded payloads.
  const std::array<uint8_t, 7> payload      = {1, 0, 0, 1, 1, 1, 0};
  const auto                   coded_trials = [&](const auto& config, const char* name) {
    for (const float snr : snrs_dB) {
      for (unsigned trial = 0; trial != nof_trials; ++trial) {
        SCOPED_TRACE(fmt::format("{}, {} ports, SNR {} dB, trial {}", name, config.ports.size(), snr, trial));
        auto       grid = grid_for(config.ports.size(), snr, [&](resource_grid& g, float amplitude) {
          coded.add(g,
                    config,
                    span<const uint8_t>(payload).first(config.nof_harq_ack + config.nof_csi_part1),
                    amplitude,
                    rng);
        });
        const auto expected = ocudu->process(grid->get_reader(), config);
        const auto actual   = adapter->process(grid->get_reader(), config);
        ++nof_calls;
        ASSERT_EQ(target->invocations, nof_calls);
        expect_same_uci(expected, actual, counts);
        if (snr >= 20.0F) {
          ++counts.high_snr;
          const bool decoded = expected.message.get_status() == uci_status::valid &&
                               std::equal(payload.begin(),
                                          payload.begin() + config.nof_harq_ack + config.nof_csi_part1,
                                          expected.message.get_full_payload().begin());
          counts.high_snr_detected += decoded ? 1 : 0;
        }
      }
    }
  };
  coded_trials(format2(1, 1, 2, 2, false), "format 2");
  coded_trials(format2(2, 4, 2, 5, true), "format 2");
  coded_trials(format3(1, 1, 4, 2, 3, false, false, false), "format 3");
  coded_trials(format3(2, 3, 14, 2, 5, true, true, false), "format 3");
  coded_trials(format3(2, 2, 10, 1, 6, false, false, true), "format 3");
  coded_trials(format4(1, 14, 2, 5, false, 2, 1, false), "format 4");
  coded_trials(format4(2, 7, 2, 2, true, 4, 3, true), "format 4");

  fmt::print("PUCCH parity: {} receptions, {} OCUDU detections, {} threshold ties, {}/{} high-SNR receptions "
             "detected by OCUDU\n",
             counts.receptions,
             counts.ocudu_detections,
             counts.ties,
             counts.high_snr_detected,
             counts.high_snr);
  EXPECT_LE(counts.ties, static_cast<unsigned>(max_tie_fraction * counts.receptions));
  // The transmissions are well formed: OCUDU receives (nearly) all of them at high SNR.
  EXPECT_GE(counts.high_snr_detected, counts.high_snr * 9 / 10);
  // The dApp served every reception: nothing fell back to OCUDU's processor.
  EXPECT_EQ(target->fallbacks, 0U);
  const auto health = instance.health();
  EXPECT_EQ(health.class_a_fallbacks.reasons, dapp::class_a_fallback_snapshot{}.reasons);

  ASSERT_EQ(hook->deactivate(std::chrono::steady_clock::now() + 1s), OCUDU_DAPP_OK_V1);
  EXPECT_TRUE(instance.drain(std::chrono::steady_clock::now() + 1s));
  EXPECT_TRUE(instance.unload());
}

} // namespace

TEST(pucch_dapp_reference_parity, the_host_reference_dapp_reproduces_the_ocudu_processor)
{
  const auto module = module_path("OCUDU_DAPP_PUCCH_REFERENCE_MODULE", "/ws/.build/sdk/ref_pucch_ocudu_cpu.so");
  if (!module) {
    GTEST_SKIP() << "PUCCH reference module not found (set OCUDU_DAPP_PUCCH_REFERENCE_MODULE)";
  }
  expect_parity(*module, OCUDU_DAPP_BACKEND_HOST_V1);
}

TEST(pucch_dapp_reference_parity, the_cuda_reference_dapp_reproduces_the_ocudu_processor)
{
#ifdef ENABLE_CUDA
  const auto module = module_path("OCUDU_DAPP_PUCCH_REFERENCE_CUDA_MODULE", "/ws/.build/sdk/ref_pucch_ocudu_cuda.so");
  if (!module) {
    GTEST_SKIP() << "PUCCH reference CUDA module not found (set OCUDU_DAPP_PUCCH_REFERENCE_CUDA_MODULE)";
  }
  int count = 0;
  if (cudaGetDeviceCount(&count) != cudaSuccess || count == 0) {
    GTEST_SKIP() << "no CUDA device";
  }
  // Mapped pinned tensors, and device tensors copied around the module's work.
  expect_parity(*module, OCUDU_DAPP_BACKEND_CUDA_V1, true);
  expect_parity(*module, OCUDU_DAPP_BACKEND_CUDA_V1, false);
#else
  GTEST_SKIP() << "built without CUDA";
#endif
}

TEST(pucch_dapp_reference_parity, the_test_transmissions_are_received_by_the_ocudu_processor)
{
  // The transmitters of the parity runs, checked without a module: at high SNR OCUDU's processor detects the format 0
  // and 1 transmissions with their bits and decodes the format 2, 3 and 4 payloads; on noise it detects nothing.
  auto                 processor = make_ocudu_pucch_processor_factory(4)->create();
  std::mt19937         rng(7);
  sequence_transmitter sequences;
  coded_transmitter    coded;
  const float          amplitude = std::sqrt(convert_dB_to_power(20.0F));

  const auto config0 = format0(2, 2, true, true);
  auto       grid    = make_grid(2);
  fill_noise(*grid, 2, 1.0F, rng);
  sequences.add_format0(*grid, config0, 7, amplitude, rng);
  const auto result0 = processor->process(grid->get_reader(), config0);
  ASSERT_EQ(result0.message.get_status(), uci_status::valid);
  EXPECT_EQ(result0.message.get_harq_ack_bits()[0], 1);
  EXPECT_EQ(result0.message.get_harq_ack_bits()[1], 1);
  EXPECT_EQ(result0.message.get_sr_bits()[0], 1);

  for (const unsigned nof_symbols : {14U, 9U, 4U}) {
    for (const bool hopping : {false, true}) {
      // The OCC index is within the OCCs of the shortest hop, as per TS 38.211 Table 6.3.2.4.1-1.
      const unsigned               occ     = nof_symbols / (hopping ? 4 : 2) > 1 ? 1 : 0;
      const auto                   config1 = format1(2, 2, hopping, 6, occ, nof_symbols);
      const std::array<uint8_t, 2> bits    = {0, 1};
      fill_noise(*grid, 2, 1.0F, rng);
      sequences.add_format1(*grid, config1, bits, amplitude, rng);
      pucch_processor::format1_batch_configuration batch(config1);
      batch.entries.insert(0, 0, {.context = std::nullopt, .nof_harq_ack = 1});
      const auto  results = processor->process(grid->get_reader(), batch);
      const auto& sent    = results.get(6, occ).message;
      EXPECT_EQ(sent.get_status(), uci_status::valid) << nof_symbols << " symbols, hopping " << hopping;
      EXPECT_EQ(sent.get_harq_ack_bits()[0], 0);
      EXPECT_EQ(sent.get_harq_ack_bits()[1], 1);
      // With a single DM-RS symbol per hop OCUDU's noise estimate leaves too few degrees of freedom to reject the
      // silent UE, so its decision is not checked there.
      if (nof_symbols > 4 || !hopping) {
        EXPECT_EQ(results.get(0, 0).message.get_status(), uci_status::invalid);
      }
    }
  }

  const std::array<uint8_t, 7> payload        = {1, 0, 0, 1, 1, 1, 0};
  const auto                   expect_decoded = [&](const auto& config) {
    const auto bits = span<const uint8_t>(payload).first(config.nof_harq_ack + config.nof_csi_part1);
    fill_noise(*grid, 2, 1.0F, rng);
    coded.add(*grid, config, bits, amplitude, rng);
    const auto result = processor->process(grid->get_reader(), config);
    ASSERT_EQ(result.message.get_status(), uci_status::valid);
    EXPECT_TRUE(std::equal(bits.begin(), bits.end(), result.message.get_full_payload().begin()));
  };
  expect_decoded(format2(2, 4, 2, 5, true));
  expect_decoded(format3(2, 3, 14, 2, 5, true, true, false));
  expect_decoded(format3(2, 2, 10, 1, 6, false, false, true));
  expect_decoded(format4(1, 14, 2, 5, false, 2, 1, false));
  expect_decoded(format4(2, 7, 2, 2, true, 4, 3, true));

  fill_noise(*grid, 2, 1.0F, rng);
  EXPECT_EQ(processor->process(grid->get_reader(), config0).message.get_status(), uci_status::invalid);
}
