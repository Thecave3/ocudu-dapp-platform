// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "pucch_dapp_test_helpers.h"
#include "ocudu/phy/upper/channel_coding/short/short_block_encoder.h"
#include "ocudu/phy/upper/dapp/pucch_dapp_detector.h"
#include "ocudu/phy/upper/dapp/upper_phy_dapp_data_router.h"
#include "ocudu/phy/upper/dapp/upper_phy_dapp_hook_provider.h"
#include "ocudu/phy/upper/pucch_formats3_4_helpers.h"
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <vector>
#ifdef ENABLE_CUDA
#include <cuda_runtime.h>
#endif

using namespace ocudu;
using namespace ocudu::pucch_dapp_test;

namespace {

constexpr float    not_provided = std::numeric_limits<float>::quiet_NaN();
constexpr unsigned nof_fields   = OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1;

/// Records every invocation and answers with scripted rows and soft bits.
class scripted_target final : public pucch_dapp_detector_target
{
public:
  bool     active() const noexcept override { return is_active; }
  uint32_t lane_count() const noexcept override { return 2; }
  uint32_t worker_id(uint32_t lane) const noexcept override { return 30 + lane; }
  uint32_t backend_id() const noexcept override { return backend; }
  bool     serves(uint32_t format, uint32_t nof_rx_ports, uint32_t nof_prb) const noexcept override
  {
    return (format_mask & (1U << format)) != 0 && nof_rx_ports <= 4 && nof_prb <= 16;
  }

  dapp::native_invocation_result invoke(uint32_t                                  lane,
                                        const ocudu_dapp_pucch_detector_input_v1& input,
                                        ocudu_dapp_pucch_detector_output_v1&      output) noexcept override
  {
    ++invocations;
    last_lane       = lane;
    metadata        = *static_cast<const ocudu_dapp_pucch_detector_metadata_v1*>(input.pucch.metadata.data);
    rx_tensor       = input.rx_symbols;
    decision_tensor = output.decisions;
    soft_bit_tensor = output.soft_bits;
    rx_symbols      = read<cf_t>(input.rx_symbols, input.invocation.execution_stream);
    reference       = read<cf_t>(input.reference, input.invocation.execution_stream);
    if (status != OCUDU_DAPP_OK_V1) {
      return {status, true};
    }
    const unsigned     nof_rows = metadata.format <= OCUDU_DAPP_PUCCH_FORMAT_1_V1 ? metadata.nof_entries : 1U;
    std::vector<float> values(static_cast<size_t>(nof_rows) * nof_fields);
    for (unsigned row = 0; row != nof_rows; ++row) {
      std::copy(rows[row].begin(), rows[row].end(), values.begin() + static_cast<size_t>(row) * nof_fields);
    }
    write(output.decisions, values, input.invocation.execution_stream);
    if (output.soft_bits.struct_size != 0) {
      std::vector<float> bits(soft_bits.begin(), soft_bits.begin() + metadata.nof_codeword_bits);
      write(output.soft_bits, bits, input.invocation.execution_stream);
    }
    if (replace_output) {
      ++output.decisions.allocation_id;
    }
    return {OCUDU_DAPP_OK_V1, false};
  }

  void report_completion_deadline(uint32_t, const ocudu_dapp_invocation_v1&, uint64_t, uint64_t) noexcept override {}
  void report_invalid_output(uint32_t, const ocudu_dapp_invocation_v1&) noexcept override { ++invalid_outputs; }
  void report_fallback(uint32_t, dapp::class_a_fallback_reason reason) noexcept override
  {
    ++fallbacks;
    last_reason = reason;
  }

  /// Every row not detected, with a finite metric and no channel state.
  void reset_rows()
  {
    for (auto& row : rows) {
      row.fill(0.0F);
      row[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1] = 0.25F;
      for (unsigned column = OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1; column != nof_fields; ++column) {
        row[column] = not_provided;
      }
    }
  }

  scripted_target() { reset_rows(); }

  bool                                                                       is_active   = true;
  uint32_t                                                                   backend     = OCUDU_DAPP_BACKEND_HOST_V1;
  uint32_t                                                                   format_mask = 31;
  ocudu_dapp_status_v1                                                       status      = OCUDU_DAPP_OK_V1;
  bool                                                                       replace_output = false;
  std::array<std::array<float, nof_fields>, OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1> rows{};
  std::vector<float>                                                         soft_bits = std::vector<float>(4608, 0.0F);
  unsigned                                                                   invocations{};
  unsigned                                                                   invalid_outputs{};
  unsigned                                                                   fallbacks{};
  uint32_t                                                                   last_lane{};
  dapp::class_a_fallback_reason                                              last_reason{};
  ocudu_dapp_pucch_detector_metadata_v1                                      metadata{};
  ocudu_dapp_tensor_view_v1                                                  rx_tensor{};
  ocudu_dapp_tensor_view_v1                                                  decision_tensor{};
  ocudu_dapp_tensor_view_v1                                                  soft_bit_tensor{};
  std::vector<cf_t>                                                          rx_symbols;
  std::vector<cf_t>                                                          reference;

private:
  template <typename T>
  static std::vector<T> read(const ocudu_dapp_tensor_view_v1& tensor, uint64_t stream)
  {
    std::vector<T> values(tensor.byte_length / sizeof(T));
    const void*    source = reinterpret_cast<const void*>(static_cast<uintptr_t>(tensor.native_handle));
#ifdef ENABLE_CUDA
    if (tensor.domain == OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1) {
      // The adapter enqueued the tensor on the invocation stream.
      EXPECT_EQ(cudaStreamSynchronize(reinterpret_cast<cudaStream_t>(static_cast<uintptr_t>(stream))), cudaSuccess);
      EXPECT_EQ(cudaMemcpy(values.data(), source, tensor.byte_length, cudaMemcpyDeviceToHost), cudaSuccess);
      return values;
    }
#endif
    static_cast<void>(stream);
    std::copy_n(static_cast<const T*>(source), values.size(), values.begin());
    return values;
  }

  static void write(const ocudu_dapp_tensor_view_v1& tensor, const std::vector<float>& values, uint64_t stream)
  {
    void* destination = reinterpret_cast<void*>(static_cast<uintptr_t>(tensor.native_handle));
#ifdef ENABLE_CUDA
    if (tensor.domain == OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1) {
      // As a CUDA module does: the write is ordered on the invocation stream, ahead of the adapter's readback.
      auto cuda_stream = reinterpret_cast<cudaStream_t>(static_cast<uintptr_t>(stream));
      EXPECT_EQ(cudaMemcpyAsync(destination, values.data(), tensor.byte_length, cudaMemcpyHostToDevice, cuda_stream),
                cudaSuccess);
      EXPECT_EQ(cudaStreamSynchronize(cuda_stream), cudaSuccess);
      return;
    }
#endif
    static_cast<void>(stream);
    std::copy_n(values.begin(), tensor.byte_length / sizeof(float), static_cast<float*>(destination));
  }
};

/// Host processor stand-in with a recognisable result.
class fallback_processor final : public pucch_processor
{
public:
  explicit fallback_processor(unsigned& calls_) : calls(calls_) {}

  pucch_processor_result process(const resource_grid_reader&, const format0_configuration&) override
  {
    return marked();
  }
  pucch_format1_map<pucch_processor_result> process(const resource_grid_reader&,
                                                    const format1_batch_configuration& config) override
  {
    pucch_format1_map<pucch_processor_result> results;
    for (const auto& entry : config.entries) {
      results.insert(entry.initial_cyclic_shift, entry.time_domain_occ, marked());
    }
    return results;
  }
  pucch_processor_result process(const resource_grid_reader&, const format2_configuration&) override
  {
    return marked();
  }
  pucch_processor_result process(const resource_grid_reader&, const format3_configuration&) override
  {
    return marked();
  }
  pucch_processor_result process(const resource_grid_reader&, const format4_configuration&) override
  {
    return marked();
  }

private:
  pucch_processor_result marked()
  {
    ++calls;
    pucch_processor_result result;
    result.detection_metric = 42.0F;
    return result;
  }

  unsigned& calls;
};

class fallback_factory final : public pucch_processor_factory
{
public:
  using pucch_processor_factory::create;
  std::unique_ptr<pucch_processor>     create() override { return std::make_unique<fallback_processor>(calls); }
  std::unique_ptr<pucch_pdu_validator> create_validator() override { return nullptr; }

  unsigned calls{};
};

struct adapter_fixture {
  explicit adapter_fixture(uint32_t backend = OCUDU_DAPP_BACKEND_HOST_V1, bool map_results = true)
  {
    target->backend = backend;
    factory         = create_pucch_dapp_processor_factory(
        fallback, target, make_uci_decoder_factory(), {.nof_lanes = 2, .map_results = map_results});
    EXPECT_NE(factory, nullptr);
    processor = factory->create();
    EXPECT_NE(processor, nullptr);
    std::mt19937 rng(5);
    fill_noise(*grid, 4, 1.0F, rng);
  }

  /// The grid value at \p port, \p symbol and \p subcarrier, as the adapter reads it.
  cf_t grid_value(unsigned port, unsigned symbol, unsigned subcarrier) const
  {
    std::array<cf_t, 1> value;
    grid->get_reader().get(value, port, symbol, subcarrier);
    return value[0];
  }

  /// The rx tensor value of \p port, PUCCH symbol \p symbol and subcarrier \p subcarrier.
  cf_t rx_value(unsigned port, unsigned symbol, unsigned subcarrier) const
  {
    const auto&    md          = target->metadata;
    const unsigned subcarriers = md.nof_prb * NOF_SUBCARRIERS_PER_RB;
    return target->rx_symbols[(static_cast<size_t>(port) * md.nof_symbols + symbol) * subcarriers + subcarrier];
  }

  std::shared_ptr<fallback_factory>        fallback = std::make_shared<fallback_factory>();
  std::shared_ptr<scripted_target>         target   = std::make_shared<scripted_target>();
  std::shared_ptr<pucch_processor_factory> factory;
  std::unique_ptr<pucch_processor>         processor;
  std::unique_ptr<resource_grid>           grid = make_grid(4);
};

/// Soft bits of a codeword that carries \p payload, scrambled as per TS 38.211 Section 6.3.2.5.1: +8 for a
/// transmitted 0, -8 for a 1.
std::vector<float>
encode_scrambled(span<const uint8_t> payload, unsigned nof_bits, unsigned c_init, modulation_scheme mod)
{
  std::vector<uint8_t> codeword(nof_bits);
  create_short_block_encoder()->encode(codeword, payload, mod);
  auto                 prg = create_pseudo_random_generator_sw_factory()->create();
  std::vector<uint8_t> scrambled(nof_bits);
  prg->init(c_init);
  prg->apply_xor(scrambled, codeword);
  std::vector<float> soft(nof_bits);
  std::transform(scrambled.begin(), scrambled.end(), soft.begin(), [](uint8_t bit) { return bit == 0 ? 8.0F : -8.0F; });
  return soft;
}

} // namespace

TEST(dapp_pucch_detector, an_inactive_target_keeps_the_host_processor)
{
  adapter_fixture fixture;
  fixture.target->is_active = false;
  const auto result         = fixture.processor->process(fixture.grid->get_reader(), format0(1, 1, false, false));
  EXPECT_EQ(fixture.target->invocations, 0U);
  EXPECT_EQ(fixture.fallback->calls, 1U);
  EXPECT_EQ(result.detection_metric, 42.0F);
}

TEST(dapp_pucch_detector, receptions_outside_the_profile_keep_the_host_processor)
{
  adapter_fixture fixture;
  fixture.target->format_mask = 1U << OCUDU_DAPP_PUCCH_FORMAT_1_V1;
  // Format 0 is outside the profile; so are five ports.
  fixture.processor->process(fixture.grid->get_reader(), format0(1, 1, false, false));
  EXPECT_EQ(fixture.target->last_reason, dapp::class_a_fallback_reason::unsupported_allocation);
  auto wide_grid = make_grid(5);
  fixture.processor->process(wide_grid->get_reader(),
                             pucch_processor::format1_batch_configuration(format1(5, 1, false)));
  EXPECT_EQ(fixture.target->last_reason, dapp::class_a_fallback_reason::unsupported_allocation);
  // Format 0 with an extended cyclic prefix is not described.
  fixture.target->format_mask = 31;
  auto extended               = format0(1, 1, false, false);
  extended.cp                 = cyclic_prefix::EXTENDED;
  extended.start_symbol_index = 10;
  fixture.processor->process(fixture.grid->get_reader(), extended);
  EXPECT_EQ(fixture.target->last_reason, dapp::class_a_fallback_reason::unsupported_metadata);
  EXPECT_EQ(fixture.target->invocations, 0U);
  EXPECT_EQ(fixture.target->fallbacks, 3U);
  EXPECT_EQ(fixture.fallback->calls, 3U);
}

TEST(dapp_pucch_detector, a_failed_or_invalid_invocation_falls_back)
{
  adapter_fixture fixture;
  const auto      config = format0(1, 1, false, false);
  fixture.target->status = OCUDU_DAPP_DEADLINE_V1;
  EXPECT_EQ(fixture.processor->process(fixture.grid->get_reader(), config).detection_metric, 42.0F);
  fixture.target->status = OCUDU_DAPP_OK_V1;

  // A detected row below the threshold, a NaN metric, a detection flag other than 0 or 1, an infinite SINR.
  for (const auto corrupt :
       {+[](std::array<float, nof_fields>& row) {
          row[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1] = 1.0F;
          row[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]   = 0.5F;
        },
        +[](std::array<float, nof_fields>& row) { row[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1] = not_provided; },
        +[](std::array<float, nof_fields>& row) { row[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1] = 0.5F; },
        +[](std::array<float, nof_fields>& row) {
          row[OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1] = std::numeric_limits<float>::infinity();
        }}) {
    fixture.target->reset_rows();
    corrupt(fixture.target->rows[0]);
    EXPECT_EQ(fixture.processor->process(fixture.grid->get_reader(), config).detection_metric, 42.0F);
  }
  EXPECT_EQ(fixture.target->invalid_outputs, 4U);

  // A module that swaps the output storage, and a NaN soft bit.
  fixture.target->reset_rows();
  fixture.target->replace_output = true;
  EXPECT_EQ(fixture.processor->process(fixture.grid->get_reader(), config).detection_metric, 42.0F);
  fixture.target->replace_output = false;
  fixture.target->soft_bits[3]   = not_provided;
  EXPECT_EQ(fixture.processor->process(fixture.grid->get_reader(), format2(1, 1, 4, 0, false)).detection_metric, 42.0F);
  EXPECT_EQ(fixture.target->invalid_outputs, 6U);
  EXPECT_EQ(fixture.target->invocations, 7U);
  EXPECT_EQ(fixture.fallback->calls, 7U);
}

TEST(dapp_pucch_detector, format0_rows_map_to_the_uci_message_and_csi)
{
  adapter_fixture fixture;
  const auto      config                       = format0(2, 2, true, true);
  auto&           row                          = fixture.target->rows[0];
  row[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1]   = 1.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1] = 1.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_1_V1] = 0.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_SR_V1]         = 1.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]     = 3.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1]    = 12.5F;
  row[OCUDU_DAPP_PUCCH_DECISION_EPRE_DB_V1]    = -3.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_RSRP_DB_V1]    = -4.0F;
  const auto result                            = fixture.processor->process(fixture.grid->get_reader(), config);
  ASSERT_EQ(fixture.target->invocations, 1U);
  EXPECT_EQ(fixture.fallback->calls, 0U);
  EXPECT_EQ(result.message.get_status(), uci_status::valid);
  ASSERT_EQ(result.message.get_harq_ack_bits().size(), 2U);
  EXPECT_EQ(result.message.get_harq_ack_bits()[0], 1);
  EXPECT_EQ(result.message.get_harq_ack_bits()[1], 0);
  ASSERT_EQ(result.message.get_sr_bits().size(), 1U);
  EXPECT_EQ(result.message.get_sr_bits()[0], 1);
  EXPECT_FALSE(result.detection_metric.has_value());
  ASSERT_TRUE(result.csi.get_sinr_dB());
  EXPECT_FLOAT_EQ(*result.csi.get_sinr_dB(), 12.5F);
  EXPECT_FLOAT_EQ(*result.csi.get_epre_dB(), -3.0F);
  EXPECT_FLOAT_EQ(*result.csi.get_rsrp_dB(), -4.0F);
  EXPECT_FALSE(result.csi.get_time_alignment());

  // The metadata and the tensors describe the reception: two symbols, two hops, no DM-RS.
  const auto& md = fixture.target->metadata;
  EXPECT_EQ(md.format, OCUDU_DAPP_PUCCH_FORMAT_0_V1);
  EXPECT_EQ(md.subcarrier_spacing_hz, 30000U);
  EXPECT_EQ(md.nof_rx_ports, 2U);
  EXPECT_EQ(md.start_symbol_index, 12U);
  EXPECT_EQ(md.nof_symbols, 2U);
  EXPECT_EQ(md.nof_prb, 1U);
  EXPECT_EQ(md.starting_prb, 2U);
  EXPECT_EQ(md.second_hop_prb, 40U);
  EXPECT_EQ(md.flags, OCUDU_DAPP_PUCCH_FLAG_INTRA_SLOT_HOPPING_V1);
  EXPECT_EQ(md.symbol_flags[0], 0U);
  EXPECT_EQ(md.symbol_flags[1], OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1);
  EXPECT_EQ(md.nof_entries, 1U);
  EXPECT_EQ(md.entries[0].nof_harq_ack, 2U);
  EXPECT_EQ(md.entries[0].sr_opportunity, 1U);
  EXPECT_EQ(md.entries[0].initial_cyclic_shift, 3U);
  EXPECT_EQ(md.nof_codeword_bits, 0U);
  EXPECT_EQ(md.slot_index, 7U);
  EXPECT_EQ(fixture.target->soft_bit_tensor.struct_size, 0U);
  EXPECT_EQ(fixture.target->decision_tensor.layout_id, OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1);
  EXPECT_EQ(fixture.rx_value(1, 0, 5), fixture.grid_value(1, 12, 2 * 12 + 5));
  EXPECT_EQ(fixture.rx_value(0, 1, 11), fixture.grid_value(0, 13, 40 * 12 + 11));
  // The reference is a unit-modulus low-PAPR sequence on every symbol.
  ASSERT_EQ(fixture.target->reference.size(), 24U);
  for (const cf_t value : fixture.target->reference) {
    EXPECT_NEAR(std::abs(value), 1.0F, 1e-5F);
  }

  // A DTX row is an invalid message.
  row[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1] = 0.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]   = 0.5F;
  EXPECT_EQ(fixture.processor->process(fixture.grid->get_reader(), config).message.get_status(), uci_status::invalid);
}

TEST(dapp_pucch_detector, format1_rows_map_to_each_multiplexed_ue)
{
  adapter_fixture fixture;
  // Three UEs: two HARQ-ACK bits on (0, 0), SR only on (4, 1) and on (8, 2).
  pucch_processor::format1_batch_configuration batch(format1(2, 2, true, 0, 0));
  batch.entries.insert(4, 1, {.context = std::nullopt, .nof_harq_ack = 0});
  batch.entries.insert(8, 2, {.context = std::nullopt, .nof_harq_ack = 0});
  auto& rows = fixture.target->rows;
  // Rows follow the order of the entries: OCC major, then initial cyclic shift.
  rows[0][OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1]         = 1.0F;
  rows[0][OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1]       = 0.0F;
  rows[0][OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_1_V1]       = 1.0F;
  rows[0][OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]           = 2.0F;
  rows[0][OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1]          = 7.0F;
  rows[0][OCUDU_DAPP_PUCCH_DECISION_TIME_ALIGNMENT_S_V1] = 1e-7F;
  rows[1][OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1]         = 1.0F;
  rows[1][OCUDU_DAPP_PUCCH_DECISION_SR_V1]               = 1.0F;
  rows[1][OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]           = 1.5F;
  // Detected, but the SR bit says negative: an invalid message, as OCUDU's detector reports it.
  rows[2][OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1] = 1.0F;
  rows[2][OCUDU_DAPP_PUCCH_DECISION_SR_V1]       = 0.0F;
  rows[2][OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]   = 1.2F;
  const auto results                             = fixture.processor->process(fixture.grid->get_reader(), batch);
  ASSERT_EQ(fixture.target->invocations, 1U);
  ASSERT_EQ(results.size(), 3U);
  const auto& first = results.get(0, 0);
  EXPECT_EQ(first.message.get_status(), uci_status::valid);
  ASSERT_EQ(first.message.get_harq_ack_bits().size(), 2U);
  EXPECT_EQ(first.message.get_harq_ack_bits()[0], 0);
  EXPECT_EQ(first.message.get_harq_ack_bits()[1], 1);
  EXPECT_EQ(first.message.get_sr_bits().size(), 0U);
  EXPECT_FLOAT_EQ(*first.detection_metric, 2.0F);
  EXPECT_FLOAT_EQ(*first.csi.get_sinr_dB(), 7.0F);
  ASSERT_TRUE(first.csi.get_time_alignment());
  // The time alignment is held in units of the NR basic time unit.
  EXPECT_NEAR(first.csi.get_time_alignment()->to_seconds(), 1e-7, 1e-9);
  EXPECT_EQ(results.get(4, 1).message.get_status(), uci_status::valid);
  EXPECT_FLOAT_EQ(*results.get(4, 1).detection_metric, 1.5F);
  EXPECT_EQ(results.get(8, 2).message.get_status(), uci_status::invalid);

  const auto& md = fixture.target->metadata;
  EXPECT_EQ(md.format, OCUDU_DAPP_PUCCH_FORMAT_1_V1);
  EXPECT_EQ(md.nof_symbols, 14U);
  EXPECT_EQ(md.nof_entries, 3U);
  EXPECT_EQ(md.entries[1].initial_cyclic_shift, 4U);
  EXPECT_EQ(md.entries[1].time_domain_occ, 1U);
  EXPECT_EQ(md.entries[1].sr_opportunity, 1U);
  EXPECT_EQ(md.entries[0].sr_opportunity, 0U);
  EXPECT_EQ(md.entries[0].nof_harq_ack, 2U);
  for (unsigned symbol = 0; symbol != 14; ++symbol) {
    const uint8_t expected = (symbol % 2 == 0 ? OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1 : 0) |
                             (symbol >= 7 ? OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1 : 0);
    EXPECT_EQ(md.symbol_flags[symbol], expected) << "symbol " << symbol;
  }
  EXPECT_EQ(fixture.target->decision_tensor.dimensions[0], 3U);
  EXPECT_EQ(fixture.rx_value(1, 7, 0), fixture.grid_value(1, 7, 50 * 12));
  EXPECT_EQ(fixture.rx_value(0, 6, 3), fixture.grid_value(0, 6, 12 + 3));
}

TEST(dapp_pucch_detector, coded_soft_bits_are_descrambled_and_decoded)
{
  adapter_fixture              fixture;
  const std::array<uint8_t, 5> payload        = {1, 0, 1, 1, 0};
  auto&                        state          = fixture.target->rows[0];
  state[OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1] = 20.0F;
  state[OCUDU_DAPP_PUCCH_DECISION_EPRE_DB_V1] = 1.0F;

  // Format 2: two HARQ-ACK and three CSI Part 1 bits, two PRBs, two symbols with hopping.
  {
    const auto     config   = format2(2, 2, 2, 3, true);
    const unsigned nof_bits = 16 * 2 * 2;
    fixture.target->soft_bits =
        encode_scrambled(payload, nof_bits, config.rnti * pow2(15) + config.n_id, modulation_scheme::QPSK);
    const auto  result = fixture.processor->process(fixture.grid->get_reader(), config);
    const auto& md     = fixture.target->metadata;
    EXPECT_EQ(md.format, OCUDU_DAPP_PUCCH_FORMAT_2_V1);
    EXPECT_EQ(md.nof_codeword_bits, nof_bits);
    EXPECT_EQ(md.entries[0].rnti, config.rnti);
    EXPECT_EQ(md.symbol_flags[0], OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1);
    EXPECT_EQ(md.symbol_flags[1], OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1 | OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1);
    EXPECT_EQ(fixture.target->decision_tensor.layout_id, OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1);
    EXPECT_EQ(fixture.target->soft_bit_tensor.dimensions[0], nof_bits);
    // DM-RS on subcarriers 1, 4, 7 and 10 of every PRB, QPSK of unit modulus; zero elsewhere.
    for (unsigned k = 0; k != 24; ++k) {
      EXPECT_NEAR(std::abs(fixture.target->reference[k]), k % 3 == 1 ? 1.0F : 0.0F, 1e-5F) << k;
    }
    EXPECT_EQ(fixture.rx_value(1, 1, 13), fixture.grid_value(1, 13, 30 * 12 + 13));
    EXPECT_EQ(result.message.get_status(), uci_status::valid);
    ASSERT_EQ(result.message.get_full_payload().size(), payload.size());
    EXPECT_TRUE(std::equal(payload.begin(), payload.end(), result.message.get_full_payload().begin()));
    EXPECT_FLOAT_EQ(*result.csi.get_sinr_dB(), 20.0F);
    EXPECT_FLOAT_EQ(*result.csi.get_epre_dB(), 1.0F);
  }
  // Format 3: one PRB, five symbols (DM-RS on 0 and 3), pi/2-BPSK.
  {
    const auto     config     = format3(1, 1, 5, 2, 3, false, false, true);
    const unsigned nof_bits   = 12 * 1 * 3 * 1;
    fixture.target->soft_bits = encode_scrambled(
        payload, nof_bits, config.rnti * pow2(15) + config.n_id_scrambling, modulation_scheme::PI_2_BPSK);
    const auto  result = fixture.processor->process(fixture.grid->get_reader(), config);
    const auto& md     = fixture.target->metadata;
    EXPECT_EQ(md.format, OCUDU_DAPP_PUCCH_FORMAT_3_V1);
    EXPECT_EQ(md.flags, OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1);
    EXPECT_EQ(md.nof_codeword_bits, nof_bits);
    EXPECT_EQ(md.symbol_flags[0], OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1);
    EXPECT_EQ(md.symbol_flags[1], 0U);
    EXPECT_EQ(md.symbol_flags[3], OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1);
    // The reference is the DM-RS sequence on DM-RS symbols, zero on data symbols.
    EXPECT_NEAR(std::abs(fixture.target->reference[0]), 1.0F, 1e-5F);
    EXPECT_EQ(fixture.target->reference[12], cf_t());
    EXPECT_EQ(result.message.get_status(), uci_status::valid);
    EXPECT_TRUE(std::equal(payload.begin(), payload.end(), result.message.get_full_payload().begin()));
  }
  // Format 4: four symbols with hopping, OCC length 2, QPSK.
  {
    const auto     config   = format4(1, 4, 2, 3, true, 2, 1, false);
    const unsigned nof_bits = 12 * 2 * 2 / 2;
    fixture.target->soft_bits =
        encode_scrambled(payload, nof_bits, config.rnti * pow2(15) + config.n_id_scrambling, modulation_scheme::QPSK);
    const auto  result = fixture.processor->process(fixture.grid->get_reader(), config);
    const auto& md     = fixture.target->metadata;
    EXPECT_EQ(md.format, OCUDU_DAPP_PUCCH_FORMAT_4_V1);
    EXPECT_EQ(md.occ_length, 2U);
    EXPECT_EQ(md.occ_index, 1U);
    EXPECT_EQ(md.nof_codeword_bits, nof_bits);
    EXPECT_EQ(result.message.get_status(), uci_status::valid);
    EXPECT_TRUE(std::equal(payload.begin(), payload.end(), result.message.get_full_payload().begin()));
  }
  // Inverted soft bits decode to a different payload, or fail.
  {
    const auto config = format2(2, 2, 2, 3, true);
    auto       soft   = encode_scrambled(payload, 64, config.rnti * pow2(15) + config.n_id, modulation_scheme::QPSK);
    std::transform(soft.begin(), soft.end(), soft.begin(), [](float value) { return -value; });
    fixture.target->soft_bits = soft;
    const auto result         = fixture.processor->process(fixture.grid->get_reader(), config);
    EXPECT_FALSE(result.message.get_status() == uci_status::valid &&
                 std::equal(payload.begin(), payload.end(), result.message.get_full_payload().begin()));
  }
  EXPECT_EQ(fixture.fallback->calls, 0U);
}

TEST(dapp_pucch_detector, the_reference_matches_the_format3_4_dmrs_mask)
{
  adapter_fixture fixture;
  for (unsigned nof_symbols = 4; nof_symbols != 15; ++nof_symbols) {
    for (const bool hopping : {false, true}) {
      for (const bool additional : {false, true}) {
        const auto config = format3(1, 2, nof_symbols, 2, 3, hopping, additional, false);
        fixture.processor->process(fixture.grid->get_reader(), config);
        const auto& md   = fixture.target->metadata;
        const auto  mask = get_pucch_formats3_4_dmrs_symbol_mask(nof_symbols, hopping, additional);
        for (unsigned symbol = 0; symbol != nof_symbols; ++symbol) {
          EXPECT_EQ((md.symbol_flags[symbol] & OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1) != 0, mask.test(symbol));
          EXPECT_EQ((md.symbol_flags[symbol] & OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1) != 0,
                    hopping && symbol >= nof_symbols / 2);
          EXPECT_EQ(std::abs(fixture.target->reference[symbol * 24]) > 0.5F, mask.test(symbol));
        }
        EXPECT_EQ(md.nof_codeword_bits, 12 * 2 * (nof_symbols - mask.count()) * 2);
      }
    }
  }
}

TEST(dapp_pucch_detector, processors_beyond_the_target_lanes_keep_the_host_processor)
{
  auto fallback = std::make_shared<fallback_factory>();
  auto target   = std::make_shared<scripted_target>();
  auto factory  = create_pucch_dapp_processor_factory(fallback, target, make_uci_decoder_factory(), {.nof_lanes = 3});
  ASSERT_NE(factory, nullptr);
  auto grid = make_grid(1);
  for (unsigned index = 0; index != 3; ++index) {
    auto processor = factory->create();
    ASSERT_NE(processor, nullptr);
    processor->process(grid->get_reader(), format0(1, 1, false, false));
  }
  // Lanes 0 and 1 are the target's; the third processor has no lane.
  EXPECT_EQ(target->invocations, 2U);
  EXPECT_EQ(fallback->calls, 1U);
  EXPECT_EQ(create_pucch_dapp_processor_factory(fallback, target, nullptr, {.nof_lanes = 1}), nullptr);
  EXPECT_EQ(create_pucch_dapp_processor_factory(fallback, target, make_uci_decoder_factory(), {.nof_lanes = 0}),
            nullptr);
  EXPECT_EQ(create_native_pucch_dapp_detector_target(nullptr), nullptr);
}

TEST(dapp_pucch_detector, the_hook_provider_decorates_the_pucch_processor)
{
  auto target   = std::make_shared<scripted_target>();
  auto provider = create_upper_phy_dapp_hook_provider(nullptr, {}, {}, 0, {}, {}, target);
  ASSERT_NE(provider, nullptr);
  auto fallback = std::make_shared<fallback_factory>();
  auto factory  = provider->decorate_pucch_processor(fallback, make_uci_decoder_factory(), 2);
  ASSERT_NE(factory, nullptr);
  EXPECT_NE(factory, fallback);
  auto grid      = make_grid(1);
  auto processor = factory->create();
  processor->process(grid->get_reader(), format0(1, 1, false, false));
  EXPECT_EQ(target->invocations, 1U);
  // Without any target there is no provider.
  EXPECT_EQ(create_upper_phy_dapp_hook_provider(nullptr, {}, {}, 0, {}, {}, {}), nullptr);
}

#ifdef ENABLE_CUDA
namespace {

bool cuda_device_present()
{
  int count = 0;
  return cudaGetDeviceCount(&count) == cudaSuccess && count != 0;
}

void expect_device_round_trip(bool map_results)
{
  adapter_fixture fixture(OCUDU_DAPP_BACKEND_CUDA_V1, map_results);
  auto&           row                          = fixture.target->rows[0];
  row[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1]   = 1.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1] = 1.0F;
  row[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1]     = 4.0F;
  const auto results                           = fixture.processor->process(
      fixture.grid->get_reader(), pucch_processor::format1_batch_configuration(format1(4, 1, false, 2, 1)));
  ASSERT_EQ(fixture.target->invocations, 1U);
  EXPECT_EQ(fixture.target->rx_tensor.domain, OCUDU_DAPP_MEM_ACCELERATOR_DEVICE_V1);
  EXPECT_EQ(fixture.target->rx_tensor.backend_id, OCUDU_DAPP_BACKEND_CUDA_V1);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results.get(2, 1).message.get_status(), uci_status::valid);
  EXPECT_FLOAT_EQ(*results.get(2, 1).detection_metric, 4.0F);
  EXPECT_EQ(fixture.rx_value(3, 2, 7), fixture.grid_value(3, 2, 12 + 7));

  const std::array<uint8_t, 4> payload = {0, 1, 1, 0};
  const auto                   config  = format2(4, 3, 2, 2, false);
  fixture.target->soft_bits =
      encode_scrambled(payload, 16 * 3 * 2, config.rnti * pow2(15) + config.n_id, modulation_scheme::QPSK);
  const auto result = fixture.processor->process(fixture.grid->get_reader(), config);
  EXPECT_EQ(result.message.get_status(), uci_status::valid);
  EXPECT_TRUE(std::equal(payload.begin(), payload.end(), result.message.get_full_payload().begin()));
  EXPECT_EQ(fixture.fallback->calls, 0U);
}

} // namespace

TEST(dapp_pucch_detector, a_cuda_package_reads_mapped_tensors_on_the_lane_stream)
{
  if (!cuda_device_present()) {
    GTEST_SKIP() << "no CUDA device";
  }
  expect_device_round_trip(true);
}

TEST(dapp_pucch_detector, a_cuda_package_reads_copied_device_tensors)
{
  if (!cuda_device_present()) {
    GTEST_SKIP() << "no CUDA device";
  }
  expect_device_round_trip(false);
}
#endif
