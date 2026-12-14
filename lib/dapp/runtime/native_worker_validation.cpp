// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "native_worker_validation.h"
#include "ocudu/dapp/abi/v1/metric_catalog.h"
#include "ocudu/dapp/runtime/abi_validation.h"
#include "ocudu/ran/gnb_constants.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <optional>

namespace ocudu::dapp::native_worker_detail {

static_assert(OCUDU_DAPP_HOST_INPUT_CELL_BITMAP_BITS_V1 >= ocudu::MAX_CELLS_PER_DU);
static_assert(std::atomic<uint32_t>::is_always_lock_free);

bool valid_invocation(const ocudu_dapp_invocation_v1& invocation, uint32_t worker_id) noexcept
{
  constexpr uint32_t minimum = offsetof(ocudu_dapp_invocation_v1, reserved);
  return invocation.struct_size >= minimum && invocation.abi_major == OCUDU_DAPP_ABI_MAJOR_V1 &&
         invocation.worker_id == worker_id;
}

bool valid_input_tensor(const ocudu_dapp_tensor_view_v1& tensor) noexcept
{
  return validate_tensor_view(tensor) == validation_error::none && (tensor.access & OCUDU_DAPP_ACCESS_READ_V1) != 0;
}

uint32_t modulation_bit(ocudu_dapp_modulation_v1 modulation) noexcept
{
  switch (modulation) {
    case OCUDU_DAPP_MODULATION_QPSK_V1:
      return OCUDU_DAPP_PUSCH_MODULATION_QPSK_V1;
    case OCUDU_DAPP_MODULATION_QAM16_V1:
      return OCUDU_DAPP_PUSCH_MODULATION_QAM16_V1;
    case OCUDU_DAPP_MODULATION_QAM64_V1:
      return OCUDU_DAPP_PUSCH_MODULATION_QAM64_V1;
    case OCUDU_DAPP_MODULATION_QAM256_V1:
      return OCUDU_DAPP_PUSCH_MODULATION_QAM256_V1;
    default:
      return 0;
  }
}

bool read_pusch_metadata(const ocudu_dapp_typed_metadata_v1&  wrapper,
                         const ocudu_dapp_pusch_metadata_v1*& metadata) noexcept
{
  constexpr uint32_t wrapper_minimum  = offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(wrapper.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_pusch_metadata_v1, reserved);
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_PUSCH_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  metadata = static_cast<const ocudu_dapp_pusch_metadata_v1*>(wrapper.metadata.data);
  return metadata->struct_size >= metadata_minimum && metadata->abi_major == OCUDU_DAPP_ABI_MAJOR_V1;
}

bool read_dmrs_metadata(const ocudu_dapp_typed_metadata_v1& wrapper,
                        const ocudu_dapp_dmrs_metadata_v1*& metadata) noexcept
{
  constexpr uint32_t wrapper_minimum  = offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(wrapper.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_dmrs_metadata_v1, reserved);
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_DMRS_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  metadata = static_cast<const ocudu_dapp_dmrs_metadata_v1*>(wrapper.metadata.data);
  return metadata->struct_size >= metadata_minimum && metadata->abi_major == OCUDU_DAPP_ABI_MAJOR_V1;
}

std::optional<class_a_fallback_reason>
classify_unsupported_pusch(uint32_t                            interface_id,
                           const ocudu_dapp_pusch_profile_v1&  profile,
                           const ocudu_dapp_typed_metadata_v1& pusch_wrapper,
                           const ocudu_dapp_typed_metadata_v1& dmrs_wrapper) noexcept
{
  constexpr uint32_t known_pusch_flags = OCUDU_DAPP_PUSCH_TRANSFORM_PRECODING_V1 |
                                         OCUDU_DAPP_PUSCH_DATA_RE_SELECTION_COMPLETE_V1 |
                                         OCUDU_DAPP_PUSCH_DC_OVERLAP_V1;
  constexpr uint32_t required_dmrs_flags =
      OCUDU_DAPP_DMRS_REFERENCE_SYMBOLS_LAYER_COMPLETE_V1 | OCUDU_DAPP_DMRS_COORDINATES_SHARED_ACROSS_LAYERS_V1;
  const ocudu_dapp_pusch_metadata_v1* pusch = nullptr;
  const ocudu_dapp_dmrs_metadata_v1*  dmrs  = nullptr;
  if (!read_pusch_metadata(pusch_wrapper, pusch) || !read_dmrs_metadata(dmrs_wrapper, dmrs) ||
      (pusch->flags & ~known_pusch_flags) != 0 || (dmrs->flags & ~required_dmrs_flags) != 0 ||
      (dmrs->flags & required_dmrs_flags) != required_dmrs_flags ||
      ((interface_id == OCUDU_DAPP_INTERFACE_EQUALIZER_V1 || interface_id == OCUDU_DAPP_INTERFACE_RECEIVER_V1) &&
       ((pusch->flags & OCUDU_DAPP_PUSCH_DATA_RE_SELECTION_COMPLETE_V1) == 0 || pusch->nof_data_re == 0))) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  if (pusch->nof_rx_ports == 0 || pusch->nof_rx_ports > profile.max_nof_rx_ports) {
    return class_a_fallback_reason::unsupported_rx_ports;
  }
  if (pusch->nof_layers == 0 || pusch->nof_layers > profile.max_nof_layers) {
    return class_a_fallback_reason::unsupported_layers;
  }
  if (pusch->nof_symbols == 0 || pusch->start_symbol >= 14 || pusch->nof_symbols > 14 - pusch->start_symbol ||
      pusch->nof_subcarriers == 0 ||
      static_cast<uint64_t>(pusch->start_subcarrier) + pusch->nof_subcarriers >
          static_cast<uint64_t>(profile.max_nof_prb) * 12U) {
    return class_a_fallback_reason::unsupported_allocation;
  }
  if ((pusch->flags & OCUDU_DAPP_PUSCH_TRANSFORM_PRECODING_V1) != 0 &&
      (profile.flags & OCUDU_DAPP_PUSCH_PROFILE_TRANSFORM_PRECODING_V1) == 0) {
    return class_a_fallback_reason::unsupported_transform_precoding;
  }
  if ((pusch->flags & OCUDU_DAPP_PUSCH_DC_OVERLAP_V1) != 0 &&
      (profile.flags & OCUDU_DAPP_PUSCH_PROFILE_DC_OVERLAP_V1) == 0) {
    return class_a_fallback_reason::unsupported_dc_overlap;
  }
  const uint32_t modulation = modulation_bit(pusch->modulation);
  if ((interface_id != OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1 && modulation == 0) ||
      (modulation != 0 && (profile.modulation_mask & modulation) == 0)) {
    return class_a_fallback_reason::unsupported_modulation;
  }
  const uint32_t dmrs_bit = dmrs->dmrs_type == 1   ? OCUDU_DAPP_PUSCH_DMRS_TYPE1_V1
                            : dmrs->dmrs_type == 2 ? OCUDU_DAPP_PUSCH_DMRS_TYPE2_V1
                                                   : 0;
  if (dmrs_bit == 0 || (profile.dmrs_type_mask & dmrs_bit) == 0) {
    return class_a_fallback_reason::unsupported_dmrs;
  }
  return std::nullopt;
}

namespace {

bool read_srs_metadata(const ocudu_dapp_typed_metadata_v1&                  wrapper,
                       const ocudu_dapp_srs_channel_estimator_metadata_v1*& metadata) noexcept
{
  constexpr uint32_t wrapper_minimum  = offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(wrapper.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_srs_channel_estimator_metadata_v1, reserved);
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_SRS_CHANNEL_ESTIMATOR_V1 ||
      wrapper.metadata_schema_version != 1 || wrapper.metadata.data == nullptr ||
      wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  metadata = static_cast<const ocudu_dapp_srs_channel_estimator_metadata_v1*>(wrapper.metadata.data);
  return metadata->struct_size >= metadata_minimum && metadata->abi_major == OCUDU_DAPP_ABI_MAJOR_V1;
}

/// The occasion is one the SRS configuration of TS 38.211 Section 6.4.1.4 can produce.
bool consistent_srs_metadata(const ocudu_dapp_srs_channel_estimator_metadata_v1& srs) noexcept
{
  const bool interleaved = (srs.flags & OCUDU_DAPP_SRS_FLAG_INTERLEAVED_PILOTS_V1) != 0;
  const bool valid_comb  = (srs.comb_size == 2 && srs.n_cs_max == 8) || (srs.comb_size == 4 && srs.n_cs_max == 12);
  if ((srs.flags & ~OCUDU_DAPP_SRS_FLAG_INTERLEAVED_PILOTS_V1) != 0 || srs.nof_rx_ports == 0 ||
      srs.nof_rx_ports > OCUDU_DAPP_SRS_MAX_RX_PORTS_V1 ||
      (srs.nof_tx_ports != 1 && srs.nof_tx_ports != 2 && srs.nof_tx_ports != 4) || srs.nof_symbols == 0 ||
      srs.start_symbol >= OCUDU_DAPP_SRS_MAX_SYMBOLS_V1 ||
      srs.nof_symbols > OCUDU_DAPP_SRS_MAX_SYMBOLS_V1 - srs.start_symbol || srs.sequence_length == 0 ||
      srs.sequence_length > OCUDU_DAPP_SRS_MAX_SEQUENCE_LENGTH_V1 || !valid_comb ||
      srs.nof_pilot_sets != (interleaved ? 2U : 1U) || (interleaved && srs.nof_tx_ports != 4) ||
      srs.sequence_group >= 30 || srs.sequence_number > 1 || srs.numerology > 4 ||
      srs.subcarrier_spacing_hz != (15000U << srs.numerology) || srs.grid_nof_subcarriers == 0 ||
      !std::isfinite(srs.max_time_alignment_s) || !(srs.max_time_alignment_s > 0.0)) {
    return false;
  }
  for (uint32_t set = 0; set != srs.nof_pilot_sets; ++set) {
    const uint64_t last = srs.first_subcarrier[set] + static_cast<uint64_t>(srs.comb_size) * (srs.sequence_length - 1);
    if (last >= srs.grid_nof_subcarriers) {
      return false;
    }
  }
  for (uint32_t port = 0; port != srs.nof_tx_ports; ++port) {
    if (srs.pilot_set[port] >= srs.nof_pilot_sets || srs.cyclic_shift[port] >= srs.n_cs_max) {
      return false;
    }
  }
  return true;
}

bool use_case_tensor(const ocudu_dapp_tensor_view_v1& tensor,
                     uint32_t                         element_type,
                     uint32_t                         layout_id,
                     std::initializer_list<uint64_t>  dimensions,
                     bool                             output) noexcept
{
  if (!(output ? valid_output_tensor(tensor) : valid_input_tensor(tensor)) || tensor.element_type != element_type ||
      tensor.layout_id != layout_id || tensor.layout_version != 1 || tensor.rank != dimensions.size()) {
    return false;
  }
  uint32_t index = 0;
  for (uint64_t dimension : dimensions) {
    if (tensor.dimensions[index++] != dimension) {
      return false;
    }
  }
  return true;
}

bool same_memory(const ocudu_dapp_tensor_view_v1& left, const ocudu_dapp_tensor_view_v1& right) noexcept
{
  return left.domain == right.domain && left.backend_id == right.backend_id &&
         left.device_ordinal == right.device_ordinal;
}

} // namespace

std::optional<class_a_fallback_reason>
classify_srs_channel_estimator_input(const ocudu_dapp_srs_profile_v1&                  profile,
                                     const ocudu_dapp_srs_channel_estimator_input_v1&  input,
                                     const ocudu_dapp_srs_channel_estimator_output_v1& output) noexcept
{
  const ocudu_dapp_srs_channel_estimator_metadata_v1* srs = nullptr;
  if (!read_srs_metadata(input.srs, srs) || !consistent_srs_metadata(*srs)) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  if (!use_case_tensor(input.rx_symbols,
                       OCUDU_DAPP_ELEMENT_CF32_V1,
                       OCUDU_DAPP_LAYOUT_SRS_RX_SET_PORT_SYMBOL_PILOT_CF32_V1,
                       {srs->nof_pilot_sets, srs->nof_rx_ports, srs->nof_symbols, srs->sequence_length},
                       false) ||
      !use_case_tensor(input.reference_symbols,
                       OCUDU_DAPP_ELEMENT_CF32_V1,
                       OCUDU_DAPP_LAYOUT_SRS_REFERENCE_TX_PILOT_CF32_V1,
                       {srs->nof_tx_ports, srs->sequence_length},
                       false) ||
      !use_case_tensor(output.channel_matrix,
                       OCUDU_DAPP_ELEMENT_CF32_V1,
                       OCUDU_DAPP_LAYOUT_SRS_CHANNEL_MATRIX_RX_TX_CF32_V1,
                       {srs->nof_rx_ports, srs->nof_tx_ports},
                       true) ||
      !use_case_tensor(output.measurements,
                       OCUDU_DAPP_ELEMENT_F32_V1,
                       OCUDU_DAPP_LAYOUT_SRS_MEASUREMENTS_F32_V1,
                       {OCUDU_DAPP_SRS_MEASUREMENT_COUNT_V1},
                       true) ||
      !same_memory(input.rx_symbols, input.reference_symbols) ||
      !same_memory(input.rx_symbols, output.channel_matrix) || !same_memory(input.rx_symbols, output.measurements)) {
    return class_a_fallback_reason::invalid_input;
  }
  if (srs->nof_rx_ports > profile.max_nof_rx_ports) {
    return class_a_fallback_reason::unsupported_rx_ports;
  }
  if (srs->nof_tx_ports > profile.max_nof_tx_ports) {
    return class_a_fallback_reason::unsupported_layers;
  }
  if (srs->sequence_length > profile.max_sequence_length ||
      (profile.comb_mask & (srs->comb_size == 2 ? OCUDU_DAPP_SRS_COMB_2_V1 : OCUDU_DAPP_SRS_COMB_4_V1)) == 0) {
    return class_a_fallback_reason::unsupported_allocation;
  }
  return std::nullopt;
}

namespace {

bool read_prach_metadata(const ocudu_dapp_typed_metadata_v1&           wrapper,
                         const ocudu_dapp_prach_detector_metadata_v1*& metadata) noexcept
{
  constexpr uint32_t wrapper_minimum  = offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(wrapper.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_prach_detector_metadata_v1, reserved);
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_PRACH_DETECTOR_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  metadata = static_cast<const ocudu_dapp_prach_detector_metadata_v1*>(wrapper.metadata.data);
  return metadata->struct_size >= metadata_minimum && metadata->abi_major == OCUDU_DAPP_ABI_MAJOR_V1;
}

/// The occasion is one the PRACH configuration of TS 38.211 Section 6.3.3 can produce.
bool consistent_prach_metadata(const ocudu_dapp_prach_detector_metadata_v1& prach) noexcept
{
  // Sequence repetitions of each format, as per TS 38.211 Tables 6.3.3.1-1 and 6.3.3.1-2.
  static constexpr uint32_t symbols[OCUDU_DAPP_PRACH_FORMAT_COUNT_V1] = {1, 2, 4, 4, 2, 4, 6, 2, 12, 1, 4};
  if (prach.format >= OCUDU_DAPP_PRACH_FORMAT_COUNT_V1 || prach.flags != 0) {
    return false;
  }
  const bool     long_preamble = prach.format <= OCUDU_DAPP_PRACH_FORMAT_3_V1;
  const uint32_t length =
      long_preamble ? OCUDU_DAPP_PRACH_LONG_SEQUENCE_LENGTH_V1 : OCUDU_DAPP_PRACH_SHORT_SEQUENCE_LENGTH_V1;
  const bool valid_scs =
      long_preamble ? prach.subcarrier_spacing_hz == (prach.format == OCUDU_DAPP_PRACH_FORMAT_3_V1 ? 5000U : 1250U)
                    : (prach.subcarrier_spacing_hz == 15000U || prach.subcarrier_spacing_hz == 30000U ||
                       prach.subcarrier_spacing_hz == 60000U || prach.subcarrier_spacing_hz == 120000U);
  const uint32_t shifts = prach.cyclic_shift_length == 0 ? 1U
                                                         : std::min(OCUDU_DAPP_PRACH_MAX_PREAMBLES_V1,
                                                                    length / std::max(prach.cyclic_shift_length, 1U));
  // Restricted sets apply to the long sequence only (TS 38.211 Section 6.3.3.1).
  if (prach.sequence_length != length || !valid_scs || prach.nof_symbols != symbols[prach.format] ||
      prach.nof_rx_ports == 0 || prach.nof_rx_ports > OCUDU_DAPP_PRACH_MAX_RX_PORTS_V1 ||
      prach.restricted_set > OCUDU_DAPP_PRACH_RESTRICTED_TYPE_B_V1 ||
      (!long_preamble && prach.restricted_set != OCUDU_DAPP_PRACH_UNRESTRICTED_V1) ||
      prach.root_sequence_index >= length - 1 || prach.zero_correlation_zone > 15 ||
      prach.cyclic_shift_length >= length || shifts == 0 || prach.nof_shifts_per_root != shifts ||
      prach.nof_roots != (OCUDU_DAPP_PRACH_MAX_PREAMBLES_V1 + shifts - 1) / shifts ||
      prach.nof_roots > OCUDU_DAPP_PRACH_MAX_ROOTS_V1 ||
      prach.start_preamble_index >= OCUDU_DAPP_PRACH_MAX_PREAMBLES_V1 || prach.nof_preamble_indices == 0 ||
      prach.nof_preamble_indices > OCUDU_DAPP_PRACH_MAX_PREAMBLES_V1 - prach.start_preamble_index ||
      !std::isfinite(prach.cyclic_prefix_s) || !(prach.cyclic_prefix_s > 0.0) ||
      !std::isfinite(prach.max_time_advance_s) || !(prach.max_time_advance_s > 0.0)) {
    return false;
  }
  return std::all_of(
      prach.root_u, prach.root_u + prach.nof_roots, [length](uint32_t u) { return u != 0 && u < length; });
}

} // namespace

std::optional<class_a_fallback_reason>
classify_prach_detector_input(const ocudu_dapp_prach_profile_v1&         profile,
                              const ocudu_dapp_prach_detector_input_v1&  input,
                              const ocudu_dapp_prach_detector_output_v1& output) noexcept
{
  const ocudu_dapp_prach_detector_metadata_v1* prach = nullptr;
  if (!read_prach_metadata(input.prach, prach) || !consistent_prach_metadata(*prach)) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  // The CBF16 rx tensor is the PRACH buffer in place: accelerator memory, 4-byte subcarrier stride, for a module that
  // declares it.
  const bool cbf16_rx = input.rx_symbols.element_type == OCUDU_DAPP_ELEMENT_CBF16_V1;
  if (cbf16_rx && ((profile.flags & OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1) == 0 ||
                   input.rx_symbols.domain == OCUDU_DAPP_MEM_HOST_V1 || input.rx_symbols.rank != 3 ||
                   input.rx_symbols.byte_strides[2] != sizeof(uint32_t))) {
    return class_a_fallback_reason::invalid_input;
  }
  if (!use_case_tensor(input.rx_symbols,
                       cbf16_rx ? OCUDU_DAPP_ELEMENT_CBF16_V1 : OCUDU_DAPP_ELEMENT_CF32_V1,
                       cbf16_rx ? OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1
                                : OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                       {prach->nof_rx_ports, prach->nof_symbols, prach->sequence_length},
                       false) ||
      !use_case_tensor(input.root_sequences,
                       OCUDU_DAPP_ELEMENT_CF32_V1,
                       OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1,
                       {prach->nof_roots, prach->sequence_length},
                       false) ||
      !use_case_tensor(output.detections,
                       OCUDU_DAPP_ELEMENT_F32_V1,
                       OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1,
                       {prach->nof_preamble_indices, OCUDU_DAPP_PRACH_DETECTION_FIELD_COUNT_V1},
                       true) ||
      !same_memory(input.rx_symbols, input.root_sequences) || !same_memory(input.rx_symbols, output.detections)) {
    return class_a_fallback_reason::invalid_input;
  }
  // The window energy output comes with the CBF16 rx tensor only.
  if (cbf16_rx ? !use_case_tensor(output.window_energy,
                                  OCUDU_DAPP_ELEMENT_F32_V1,
                                  OCUDU_DAPP_LAYOUT_PRACH_WINDOW_ENERGY_F32_V1,
                                  {1},
                                  true) ||
                     !same_memory(input.rx_symbols, output.window_energy)
               : output.window_energy.struct_size != 0) {
    return class_a_fallback_reason::invalid_input;
  }
  if (prach->nof_rx_ports > profile.max_nof_rx_ports) {
    return class_a_fallback_reason::unsupported_rx_ports;
  }
  if ((profile.format_mask & (1U << prach->format)) == 0 ||
      (profile.restricted_set_mask & (1U << prach->restricted_set)) == 0) {
    return class_a_fallback_reason::unsupported_allocation;
  }
  return std::nullopt;
}

std::optional<class_a_fallback_reason>
classify_channel_emulator_input(const ocudu_dapp_channel_emulator_profile_v1& profile,
                                const ocudu_dapp_channel_emulator_input_v1&   input,
                                const ocudu_dapp_channel_emulator_output_v1&  output) noexcept
{
  constexpr uint32_t wrapper_minimum =
      offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(input.channel.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_channel_emulator_metadata_v1, reserved);
  const auto&        wrapper          = input.channel;
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_CHANNEL_EMULATOR_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  const auto& channel = *static_cast<const ocudu_dapp_channel_emulator_metadata_v1*>(wrapper.metadata.data);
  if (channel.struct_size < metadata_minimum || channel.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 || channel.flags != 0 ||
      channel.direction >= OCUDU_DAPP_CHANNEL_EMULATOR_DIRECTION_COUNT_V1 || channel.nof_ports == 0 ||
      channel.nof_symbols == 0 || channel.nof_subcarriers == 0 ||
      (channel.nof_symbols_per_slot != 12 && channel.nof_symbols_per_slot != 14) ||
      (channel.direction != OCUDU_DAPP_CHANNEL_EMULATOR_PRACH_V1 &&
       channel.first_symbol + channel.nof_symbols > channel.nof_symbols_per_slot) ||
      !std::isfinite(channel.subcarrier_spacing_hz) || !(channel.subcarrier_spacing_hz > 0.0) ||
      !std::isfinite(channel.slot_duration_s) || !(channel.slot_duration_s > 0.0) ||
      !std::isfinite(channel.carrier_frequency_hz) || channel.carrier_frequency_hz < 0.0 ||
      !std::isfinite(channel.grid_subcarrier_first) || !std::isfinite(channel.grid_subcarrier_step) ||
      !(channel.grid_subcarrier_step > 0.0) || channel.nof_grid_subcarriers == 0) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  // The grid is processed in place: readable and writable, a 4-byte subcarrier stride, the metadata's shape. A
  // mirror, when present, has the grid's shape and memory.
  const auto& grid = input.grid;
  if (!use_case_tensor(grid,
                       OCUDU_DAPP_ELEMENT_CBF16_V1,
                       OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1,
                       {channel.nof_ports, channel.nof_symbols, channel.nof_subcarriers},
                       true) ||
      (grid.access & OCUDU_DAPP_ACCESS_READ_V1) == 0 || grid.byte_strides[2] != sizeof(uint32_t)) {
    return class_a_fallback_reason::invalid_input;
  }
  if (output.mirror.struct_size != 0 &&
      (!use_case_tensor(output.mirror,
                        OCUDU_DAPP_ELEMENT_CBF16_V1,
                        OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_MIRROR_CBF16_V1,
                        {channel.nof_ports, channel.nof_symbols, channel.nof_subcarriers},
                        true) ||
       output.mirror.byte_strides[2] != sizeof(uint32_t) || !same_memory(grid, output.mirror))) {
    return class_a_fallback_reason::invalid_input;
  }
  if (channel.nof_ports > profile.max_nof_ports) {
    return class_a_fallback_reason::unsupported_rx_ports;
  }
  if ((profile.direction_mask & (1U << channel.direction)) == 0 ||
      channel.nof_subcarriers > profile.max_nof_subcarriers) {
    return class_a_fallback_reason::unsupported_allocation;
  }
  return std::nullopt;
}

namespace {

bool read_pucch_metadata(const ocudu_dapp_typed_metadata_v1&           wrapper,
                         const ocudu_dapp_pucch_detector_metadata_v1*& metadata) noexcept
{
  constexpr uint32_t wrapper_minimum  = offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(wrapper.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_pucch_detector_metadata_v1, reserved);
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_PUCCH_DETECTOR_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  metadata = static_cast<const ocudu_dapp_pucch_detector_metadata_v1*>(wrapper.metadata.data);
  return metadata->struct_size >= metadata_minimum && metadata->abi_major == OCUDU_DAPP_ABI_MAJOR_V1;
}

bool sequence_format(uint32_t format) noexcept
{
  return format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 || format == OCUDU_DAPP_PUCCH_FORMAT_1_V1;
}

/// Codeword length E of a format 2, 3 or 4 reception, as per TS 38.212 Table 6.3.1.4-1, with \p nof_data_symbols
/// symbols without DM-RS; zero when the reception has no valid length.
uint32_t pucch_codeword_length(const ocudu_dapp_pucch_detector_metadata_v1& pucch, uint32_t nof_data_symbols) noexcept
{
  const uint32_t bits_per_symbol = (pucch.flags & OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1) != 0 ? 1U : 2U;
  switch (pucch.format) {
    case OCUDU_DAPP_PUCCH_FORMAT_2_V1:
      // Eight data subcarriers per PRB, QPSK.
      return 16U * pucch.nof_prb * pucch.nof_symbols;
    case OCUDU_DAPP_PUCCH_FORMAT_3_V1:
      return OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1 * pucch.nof_prb * nof_data_symbols * bits_per_symbol;
    case OCUDU_DAPP_PUCCH_FORMAT_4_V1: {
      const uint32_t spread = OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1 * nof_data_symbols * bits_per_symbol;
      return pucch.occ_length != 0 && spread % pucch.occ_length == 0 ? spread / pucch.occ_length : 0;
    }
    default:
      return 0;
  }
}

/// The reception is one the PUCCH configuration of TS 38.211 Section 6.3.2 and TS 38.213 Section 9.2 can produce.
bool consistent_pucch_metadata(const ocudu_dapp_pucch_detector_metadata_v1& pucch) noexcept
{
  constexpr uint32_t known_flags = OCUDU_DAPP_PUCCH_FLAG_INTRA_SLOT_HOPPING_V1 | OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1 |
                                   OCUDU_DAPP_PUCCH_FLAG_ADDITIONAL_DMRS_V1 | OCUDU_DAPP_PUCCH_FLAG_EXTENDED_CP_V1;
  constexpr uint32_t known_symbol_flags = OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1 | OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1;
  if (pucch.format >= OCUDU_DAPP_PUCCH_FORMAT_COUNT_V1 || (pucch.flags & ~known_flags) != 0 ||
      (pucch.subcarrier_spacing_hz != 15000U && pucch.subcarrier_spacing_hz != 30000U &&
       pucch.subcarrier_spacing_hz != 60000U && pucch.subcarrier_spacing_hz != 120000U) ||
      pucch.nof_rx_ports == 0 || pucch.nof_rx_ports > OCUDU_DAPP_PUCCH_MAX_RX_PORTS_V1) {
    return false;
  }
  const bool sequence = sequence_format(pucch.format);
  const bool short_format =
      pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_2_V1;
  const bool multi_prb = pucch.format == OCUDU_DAPP_PUCCH_FORMAT_2_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_3_V1;
  const bool data_formats =
      pucch.format == OCUDU_DAPP_PUCCH_FORMAT_3_V1 || pucch.format == OCUDU_DAPP_PUCCH_FORMAT_4_V1;
  const bool     hopping      = (pucch.flags & OCUDU_DAPP_PUCCH_FLAG_INTRA_SLOT_HOPPING_V1) != 0;
  const uint32_t slot_symbols = (pucch.flags & OCUDU_DAPP_PUCCH_FLAG_EXTENDED_CP_V1) != 0 ? 12U : 14U;
  const uint32_t min_symbols  = short_format ? 1U : 4U;
  const uint32_t max_symbols  = short_format ? 2U : 14U;
  if (pucch.nof_symbols < min_symbols || pucch.nof_symbols > max_symbols || pucch.start_symbol_index >= slot_symbols ||
      pucch.nof_symbols > slot_symbols - pucch.start_symbol_index || pucch.nof_prb == 0 ||
      pucch.nof_prb > (multi_prb ? OCUDU_DAPP_PUCCH_MAX_PRBS_V1 : 1U) ||
      (!data_formats &&
       (pucch.flags & (OCUDU_DAPP_PUCCH_FLAG_PI2_BPSK_V1 | OCUDU_DAPP_PUCCH_FLAG_ADDITIONAL_DMRS_V1))) ||
      (short_format && hopping && pucch.nof_symbols != 2) || hopping != (pucch.second_hop_prb != UINT32_MAX)) {
    return false;
  }
  // Format 4 alone spreads by an OCC.
  if (pucch.format == OCUDU_DAPP_PUCCH_FORMAT_4_V1
          ? (pucch.occ_length != 2 && pucch.occ_length != 4) || pucch.occ_index >= pucch.occ_length
          : pucch.occ_length != 0 || pucch.occ_index != 0) {
    return false;
  }

  // Per-symbol flags: the second hop starts at the middle symbol (the second for the short formats), and DM-RS as per
  // TS 38.211 Sections 6.4.1.3.1 (format 1, even offsets), 6.4.1.3.2 (format 2, every symbol) and 6.4.1.3.3 (formats
  // 3 and 4, as flagged).
  const uint32_t hop_symbol       = short_format ? 1U : pucch.nof_symbols / 2U;
  uint32_t       nof_dmrs_symbols = 0;
  for (uint32_t symbol = 0; symbol != OCUDU_DAPP_PUCCH_MAX_SYMBOLS_V1; ++symbol) {
    const uint8_t flags = pucch.symbol_flags[symbol];
    if (symbol >= pucch.nof_symbols) {
      if (flags != 0) {
        return false;
      }
      continue;
    }
    const bool dmrs       = (flags & OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1) != 0;
    const bool second_hop = (flags & OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1) != 0;
    nof_dmrs_symbols += dmrs ? 1U : 0U;
    if ((flags & ~known_symbol_flags) != 0 || second_hop != (hopping && symbol >= hop_symbol)) {
      return false;
    }
    if ((pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1 && dmrs) ||
        (pucch.format == OCUDU_DAPP_PUCCH_FORMAT_1_V1 && dmrs != (symbol % 2 == 0)) ||
        (pucch.format == OCUDU_DAPP_PUCCH_FORMAT_2_V1 && !dmrs)) {
      return false;
    }
  }
  if (data_formats && (nof_dmrs_symbols == 0 || nof_dmrs_symbols >= pucch.nof_symbols)) {
    return false;
  }

  // Entries: one UE, except the UEs multiplexed on a format 1 resource by initial cyclic shift and time-domain OCC.
  if (pucch.nof_entries == 0 ||
      pucch.nof_entries > (pucch.format == OCUDU_DAPP_PUCCH_FORMAT_1_V1 ? OCUDU_DAPP_PUCCH_MAX_ENTRIES_V1 : 1U)) {
    return false;
  }
  if (sequence) {
    // Format 1 OCCs as per TS 38.211 Table 6.3.2.4.1-1: one per data symbol of the (first) hop.
    const uint32_t nof_occ = pucch.nof_symbols / (hopping ? 4U : 2U);
    uint32_t       used[OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1]{};
    for (uint32_t index = 0; index != pucch.nof_entries; ++index) {
      const auto& entry = pucch.entries[index];
      if (entry.nof_harq_ack > 2 || entry.sr_opportunity > 1 ||
          entry.initial_cyclic_shift >= OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1) {
        return false;
      }
      if (pucch.format == OCUDU_DAPP_PUCCH_FORMAT_0_V1) {
        if (entry.time_domain_occ != 0 || (entry.nof_harq_ack == 0 && entry.sr_opportunity == 0)) {
          return false;
        }
        continue;
      }
      const uint32_t occ_bit = 1U << entry.time_domain_occ;
      if (entry.time_domain_occ >= nof_occ || (used[entry.initial_cyclic_shift] & occ_bit) != 0) {
        return false;
      }
      used[entry.initial_cyclic_shift] |= occ_bit;
    }
    return pucch.nof_codeword_bits == 0;
  }
  const uint32_t length = pucch_codeword_length(pucch, pucch.nof_symbols - nof_dmrs_symbols);
  return length != 0 && pucch.nof_codeword_bits == length && length <= OCUDU_DAPP_PUCCH_MAX_CODEWORD_BITS_V1;
}

} // namespace

std::optional<class_a_fallback_reason>
classify_pucch_detector_input(const ocudu_dapp_pucch_profile_v1&         profile,
                              const ocudu_dapp_pucch_detector_input_v1&  input,
                              const ocudu_dapp_pucch_detector_output_v1& output) noexcept
{
  const ocudu_dapp_pucch_detector_metadata_v1* pucch = nullptr;
  if (!read_pucch_metadata(input.pucch, pucch) || !consistent_pucch_metadata(*pucch)) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  const bool     sequence    = sequence_format(pucch->format);
  const uint64_t subcarriers = static_cast<uint64_t>(pucch->nof_prb) * OCUDU_DAPP_PUCCH_SUBCARRIERS_PER_PRB_V1;
  const bool     decisions   = sequence ? use_case_tensor(output.decisions,
                                                    OCUDU_DAPP_ELEMENT_F32_V1,
                                                    OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1,
                                                          {pucch->nof_entries, OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1},
                                                    true)
                                        : use_case_tensor(output.decisions,
                                                    OCUDU_DAPP_ELEMENT_F32_V1,
                                                    OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1,
                                                          {OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1},
                                                    true);
  // Soft bits come with the coded formats only.
  const bool soft_bits = sequence ? output.soft_bits.struct_size == 0
                                  : use_case_tensor(output.soft_bits,
                                                    OCUDU_DAPP_ELEMENT_F32_V1,
                                                    OCUDU_DAPP_LAYOUT_PUCCH_SOFT_BITS_F32_V1,
                                                    {pucch->nof_codeword_bits},
                                                    true) &&
                                        same_memory(input.rx_symbols, output.soft_bits);
  if (!use_case_tensor(input.rx_symbols,
                       OCUDU_DAPP_ELEMENT_CF32_V1,
                       OCUDU_DAPP_LAYOUT_PUCCH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1,
                       {pucch->nof_rx_ports, pucch->nof_symbols, subcarriers},
                       false) ||
      !use_case_tensor(input.reference,
                       OCUDU_DAPP_ELEMENT_CF32_V1,
                       OCUDU_DAPP_LAYOUT_PUCCH_REFERENCE_SYMBOL_SUBCARRIER_CF32_V1,
                       {pucch->nof_symbols, subcarriers},
                       false) ||
      !decisions || !soft_bits || !same_memory(input.rx_symbols, input.reference) ||
      !same_memory(input.rx_symbols, output.decisions)) {
    return class_a_fallback_reason::invalid_input;
  }
  if (pucch->nof_rx_ports > profile.max_nof_rx_ports) {
    return class_a_fallback_reason::unsupported_rx_ports;
  }
  if ((profile.format_mask & (1U << pucch->format)) == 0 || pucch->nof_prb > profile.max_nof_prb) {
    return class_a_fallback_reason::unsupported_allocation;
  }
  return std::nullopt;
}

bool valid_pucch_detector_output(const ocudu_dapp_pucch_detector_input_v1&  input,
                                 const ocudu_dapp_pucch_detector_output_v1& output) noexcept
{
  const auto& pucch = *static_cast<const ocudu_dapp_pucch_detector_metadata_v1*>(input.pucch.metadata.data);
  const auto* rows  = reinterpret_cast<const float*>(
      static_cast<uintptr_t>(output.decisions.native_handle + output.decisions.byte_offset));
  const bool     sequence = sequence_format(pucch.format);
  const uint32_t nof_rows = sequence ? pucch.nof_entries : 1U;
  for (uint32_t row = 0; row != nof_rows; ++row) {
    const float* fields = rows + static_cast<size_t>(row) * OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1;
    for (uint32_t column = OCUDU_DAPP_PUCCH_DECISION_SINR_DB_V1; column != OCUDU_DAPP_PUCCH_DECISION_FIELD_COUNT_V1;
         ++column) {
      if (std::isinf(fields[column])) {
        return false;
      }
    }
    if (!sequence) {
      continue;
    }
    const float detected = fields[OCUDU_DAPP_PUCCH_DECISION_DETECTED_V1];
    const float metric   = fields[OCUDU_DAPP_PUCCH_DECISION_METRIC_V1];
    if ((detected != 0.0F && detected != 1.0F) || !std::isfinite(metric) || metric < 0.0F ||
        (detected == 1.0F && metric < 1.0F) || !std::isfinite(fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_0_V1]) ||
        !std::isfinite(fields[OCUDU_DAPP_PUCCH_DECISION_HARQ_ACK_1_V1]) ||
        !std::isfinite(fields[OCUDU_DAPP_PUCCH_DECISION_SR_V1])) {
      return false;
    }
  }
  if (sequence) {
    return true;
  }
  const auto* soft_bits = reinterpret_cast<const float*>(
      static_cast<uintptr_t>(output.soft_bits.native_handle + output.soft_bits.byte_offset));
  return std::none_of(soft_bits, soft_bits + pucch.nof_codeword_bits, [](float value) { return std::isnan(value); });
}

namespace {

bool read_beamformer_metadata(const ocudu_dapp_typed_metadata_v1&       wrapper,
                              const ocudu_dapp_beamformer_metadata_v1*& metadata) noexcept
{
  constexpr uint32_t wrapper_minimum  = offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(wrapper.metadata);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_beamformer_metadata_v1, reserved);
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_BEAMFORMER_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  metadata = static_cast<const ocudu_dapp_beamformer_metadata_v1*>(wrapper.metadata.data);
  return metadata->struct_size >= metadata_minimum && metadata->abi_major == OCUDU_DAPP_ABI_MAJOR_V1;
}

bool consistent_beamformer_metadata(const ocudu_dapp_beamformer_metadata_v1& bf) noexcept
{
  if (bf.nof_antennas == 0 || bf.nof_antennas > OCUDU_DAPP_BEAMFORMER_MAX_ANTENNAS_V1 || bf.nof_layers == 0 ||
      bf.nof_layers > OCUDU_DAPP_BEAMFORMER_MAX_LAYERS_V1 || bf.nof_layers > bf.nof_antennas || bf.nof_prgs == 0 ||
      bf.nof_prgs > OCUDU_DAPP_BEAMFORMER_MAX_PRGS_V1 ||
      bf.nof_codebook_beams > OCUDU_DAPP_BEAMFORMER_MAX_CODEBOOK_BEAMS_V1 || bf.requested_modes == 0 ||
      (bf.requested_modes & ~OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1) != 0 ||
      (bf.flags & ~OCUDU_DAPP_BEAMFORMER_FLAG_KNOWN_MASK_V1) != 0) {
    return false;
  }
  const bool has_channel  = (bf.flags & OCUDU_DAPP_BEAMFORMER_FLAG_CHANNEL_VALID_V1) != 0;
  const bool has_codebook = (bf.flags & OCUDU_DAPP_BEAMFORMER_FLAG_CODEBOOK_VALID_V1) != 0;
  const bool want_beam_id = (bf.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1) != 0;
  if (has_channel && (bf.nof_tx_ports == 0 || bf.nof_tx_ports > OCUDU_DAPP_BEAMFORMER_MAX_TX_PORTS_V1)) {
    return false;
  }
  if ((has_codebook || want_beam_id) && bf.nof_codebook_beams == 0) {
    return false;
  }
  return true;
}

} // namespace

std::optional<class_a_fallback_reason>
classify_beamformer_input(const ocudu_dapp_beamformer_profile_v1& profile,
                          const ocudu_dapp_beamformer_input_v1&   input,
                          const ocudu_dapp_beamformer_output_v1&  output) noexcept
{
  constexpr uint32_t output_minimum = offsetof(ocudu_dapp_beamformer_output_v1, reserved);
  if (output.struct_size < output_minimum || output.abi_major != OCUDU_DAPP_ABI_MAJOR_V1) {
    return class_a_fallback_reason::invalid_input;
  }
  const ocudu_dapp_beamformer_metadata_v1* bf = nullptr;
  if (!read_beamformer_metadata(input.metadata, bf) || !consistent_beamformer_metadata(*bf)) {
    return class_a_fallback_reason::unsupported_metadata;
  }
  const bool has_channel  = (bf->flags & OCUDU_DAPP_BEAMFORMER_FLAG_CHANNEL_VALID_V1) != 0;
  const bool has_codebook = (bf->flags & OCUDU_DAPP_BEAMFORMER_FLAG_CODEBOOK_VALID_V1) != 0;
  const bool want_weights = (bf->requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1) != 0;
  const bool want_beam_id = (bf->requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1) != 0;

  const bool channel_ok = !has_channel
                              ? input.channel_matrix.struct_size == 0
                              : use_case_tensor(input.channel_matrix,
                                                OCUDU_DAPP_ELEMENT_CF32_V1,
                                                OCUDU_DAPP_LAYOUT_BEAMFORMER_CHANNEL_ANT_TX_PRG_CF32_V1,
                                                {bf->nof_antennas, bf->nof_tx_ports, bf->nof_prgs},
                                                false);
  const bool codebook_ok = !has_codebook
                               ? input.codebook.struct_size == 0
                               : use_case_tensor(input.codebook,
                                                 OCUDU_DAPP_ELEMENT_CF32_V1,
                                                 OCUDU_DAPP_LAYOUT_BEAMFORMER_CODEBOOK_BEAM_ANT_CF32_V1,
                                                 {bf->nof_codebook_beams, bf->nof_antennas},
                                                 false);
  const bool weights_ok = !want_weights
                              ? output.weights.struct_size == 0
                              : use_case_tensor(output.weights,
                                                OCUDU_DAPP_ELEMENT_CF32_V1,
                                                OCUDU_DAPP_LAYOUT_BEAMFORMER_WEIGHTS_PRG_ANT_LAYER_CF32_V1,
                                                {bf->nof_prgs, bf->nof_antennas, bf->nof_layers},
                                                true);
  const bool beam_ids_ok = !want_beam_id
                               ? output.beam_ids.struct_size == 0
                               : use_case_tensor(output.beam_ids,
                                                 OCUDU_DAPP_ELEMENT_U16_V1,
                                                 OCUDU_DAPP_LAYOUT_BEAMFORMER_BEAM_IDS_PRG_LAYER_U16_V1,
                                                 {bf->nof_prgs, bf->nof_layers},
                                                 true);
  if (!channel_ok || !codebook_ok || !weights_ok || !beam_ids_ok) {
    return class_a_fallback_reason::invalid_input;
  }
  if (bf->nof_antennas > profile.max_nof_antennas) {
    return class_a_fallback_reason::unsupported_rx_ports;
  }
  if (bf->nof_layers > profile.max_nof_layers) {
    return class_a_fallback_reason::unsupported_layers;
  }
  if (bf->nof_prgs > profile.max_nof_prgs || (bf->requested_modes & ~profile.mode_mask) != 0) {
    return class_a_fallback_reason::unsupported_allocation;
  }
  return std::nullopt;
}

bool valid_beamformer_output(const ocudu_dapp_beamformer_input_v1&  input,
                             const ocudu_dapp_beamformer_output_v1& output) noexcept
{
  const auto& bf = *static_cast<const ocudu_dapp_beamformer_metadata_v1*>(input.metadata.metadata.data);
  if ((output.valid_modes & ~OCUDU_DAPP_BEAMFORMER_MODE_ALL_MASK_V1) != 0 ||
      (output.valid_modes & bf.requested_modes) != bf.requested_modes || output.confidence_q16 > 65536U) {
    return false;
  }
  if ((bf.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_WEIGHTS_V1) != 0) {
    const auto* values = reinterpret_cast<const float*>(
        static_cast<uintptr_t>(output.weights.native_handle + output.weights.byte_offset));
    const size_t nof_complex =
        static_cast<size_t>(bf.nof_prgs) * static_cast<size_t>(bf.nof_antennas) * static_cast<size_t>(bf.nof_layers);
    for (size_t i = 0; i != nof_complex * 2U; ++i) {
      if (!std::isfinite(values[i])) {
        return false;
      }
    }
    if ((bf.flags & OCUDU_DAPP_BEAMFORMER_FLAG_NORMALIZE_WEIGHTS_V1) != 0) {
      for (uint32_t prg = 0; prg != bf.nof_prgs; ++prg) {
        for (uint32_t layer = 0; layer != bf.nof_layers; ++layer) {
          double norm_sq = 0.0;
          for (uint32_t ant = 0; ant != bf.nof_antennas; ++ant) {
            const size_t idx =
                ((static_cast<size_t>(prg) * bf.nof_antennas + ant) * bf.nof_layers + layer) * 2U;
            const double re = values[idx];
            const double im = values[idx + 1U];
            norm_sq += re * re + im * im;
          }
          if (norm_sq < 0.9 || norm_sq > 1.1) {
            return false;
          }
        }
      }
    }
  }
  if ((bf.requested_modes & OCUDU_DAPP_BEAMFORMER_MODE_BEAM_ID_V1) != 0) {
    const auto* ids = reinterpret_cast<const uint16_t*>(
        static_cast<uintptr_t>(output.beam_ids.native_handle + output.beam_ids.byte_offset));
    const size_t count = static_cast<size_t>(bf.nof_prgs) * static_cast<size_t>(bf.nof_layers);
    for (size_t i = 0; i != count; ++i) {
      if (ids[i] >= bf.nof_codebook_beams) {
        return false;
      }
    }
  }
  return true;
}

class_a_fallback_reason status_reason(ocudu_dapp_status_v1 status) noexcept
{
  switch (status) {
    case OCUDU_DAPP_BYPASS_V1:
      return class_a_fallback_reason::module_bypass;
    case OCUDU_DAPP_UNSUPPORTED_V1:
      return class_a_fallback_reason::module_unsupported;
    case OCUDU_DAPP_INVALID_INPUT_V1:
      return class_a_fallback_reason::invalid_input;
    case OCUDU_DAPP_INVALID_OUTPUT_V1:
      return class_a_fallback_reason::invalid_output;
    case OCUDU_DAPP_DEADLINE_V1:
      return class_a_fallback_reason::deadline;
    case OCUDU_DAPP_EXCEPTION_V1:
      return class_a_fallback_reason::exception;
    case OCUDU_DAPP_DEVICE_ERROR_V1:
      return class_a_fallback_reason::device;
    case OCUDU_DAPP_RESOURCE_V1:
      return class_a_fallback_reason::resource;
    default:
      return class_a_fallback_reason::returned_error;
  }
}

bool valid_radio_time(const ocudu_dapp_radio_time_v1& time) noexcept
{
  return time.numerology <= 4 && time.sfn < 1024 && time.slot < (10U << time.numerology) && time.reserved == 0;
}

bool valid_ul_resource_plan(const ocudu_dapp_ul_resource_plan_v1& plan) noexcept
{
  constexpr uint32_t plan_minimum    = offsetof(ocudu_dapp_ul_resource_plan_v1, reserved);
  constexpr uint32_t context_minimum = offsetof(ocudu_dapp_context_header_v1, reserved);
  if (plan.struct_size < plan_minimum || plan.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      plan.context.struct_size < context_minimum || plan.context.schema_id != OCUDU_DAPP_CONTEXT_UL_RESOURCE_PLAN_V1 ||
      plan.context.schema_version != 1 ||
      (plan.context.producer_instance_id[0] == 0 && plan.context.producer_instance_id[1] == 0) ||
      plan.context.source_sequence != plan.plan_generation || plan.context.confidence_q16 > (1U << 16U) ||
      !valid_radio_time(plan.context.created) || !valid_radio_time(plan.context.valid_from) ||
      !valid_radio_time(plan.context.valid_until) || !valid_radio_time(plan.planned_time) ||
      plan.plan_generation == 0 || plan.planned_time.sfn != plan.context.valid_from.sfn ||
      plan.planned_time.slot != plan.context.valid_from.slot ||
      plan.planned_time.numerology != plan.context.valid_from.numerology ||
      plan.nof_spans > OCUDU_DAPP_UL_RESOURCE_PLAN_MAX_SPANS_V1 || (plan.nof_spans != 0 && plan.spans == nullptr) ||
      plan.cell_nof_prbs == 0 || plan.cell_nof_prbs > OCUDU_DAPP_SPECTRUM_MAX_PRBS_V1 || plan.reserved0 != 0 ||
      (plan.flags & ~OCUDU_DAPP_UL_RESOURCE_PLAN_COMPLETE_V1) != 0 || plan.optional_dense_mask.struct_size != 0 ||
      !std::all_of(std::begin(plan.reserved), std::end(plan.reserved), [](uint64_t value) { return value == 0; })) {
    return false;
  }
  for (uint32_t index = 0; index != plan.nof_spans; ++index) {
    const auto& span = plan.spans[index];
    if (span.struct_size < offsetof(ocudu_dapp_ul_resource_span_v1, reserved) || span.symbol_count == 0 ||
        span.symbol_start + span.symbol_count > 14 || span.nof_prbs == 0 ||
        static_cast<uint32_t>(span.first_prb) + span.nof_prbs > plan.cell_nof_prbs ||
        span.use_category > OCUDU_DAPP_UL_USE_RESERVED_QUIET_V1 || span.reserved0 != 0 || span.reserved1 != 0 ||
        !std::all_of(std::begin(span.reserved), std::end(span.reserved), [](uint64_t value) { return value == 0; })) {
      return false;
    }
  }
  return true;
}

bool valid_output_tensor(const ocudu_dapp_tensor_view_v1& tensor) noexcept
{
  return validate_tensor_view(tensor) == validation_error::none && (tensor.access & OCUDU_DAPP_ACCESS_WRITE_V1) != 0;
}

bool spectrum_plan_generation(const ocudu_dapp_spectrum_input_v1& input, uint64_t& generation) noexcept
{
  constexpr uint32_t wrapper_minimum =
      offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(ocudu_dapp_blob_view_v1);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_spectrum_slot_metadata_v1, reserved);
  const auto&        wrapper          = input.slot_metadata;
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_SPECTRUM_SLOT_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  const auto& metadata = *static_cast<const ocudu_dapp_spectrum_slot_metadata_v1*>(wrapper.metadata.data);
  if (metadata.struct_size < metadata_minimum || metadata.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      metadata.rx_ports == 0 || metadata.symbols == 0 || metadata.symbols > 14 || metadata.subcarriers == 0 ||
      (metadata.flags & ~OCUDU_DAPP_SPECTRUM_FLAG_EXPECTED_UL_USE_COMPLETE_V1) != 0 ||
      input.uplink_resource_grid.rank != 3 || input.uplink_resource_grid.dimensions[0] != metadata.rx_ports ||
      input.uplink_resource_grid.dimensions[1] != metadata.symbols ||
      input.uplink_resource_grid.dimensions[2] != metadata.subcarriers || input.source_sequence == 0 ||
      input.source_sequence != input.invocation.input_generation) {
    return false;
  }
  const bool  present = (metadata.flags & OCUDU_DAPP_SPECTRUM_FLAG_EXPECTED_UL_USE_COMPLETE_V1) != 0;
  const auto& plan    = input.scheduled_re_mask;
  if (!present) {
    generation = 0;
    return metadata.source_plan_generation == 0 && plan.struct_size == 0 && plan.native_handle == 0 &&
           plan.byte_length == 0;
  }
  const uint64_t nof_prbs  = metadata.subcarriers / 12;
  const bool     host_plan = plan.domain == OCUDU_DAPP_MEM_HOST_V1 || plan.domain == OCUDU_DAPP_MEM_HOST_PINNED_V1 ||
                         plan.domain == OCUDU_DAPP_MEM_MANAGED_COHERENT_V1;
  if (metadata.source_plan_generation == 0 || metadata.subcarriers % 12 != 0 || nof_prbs == 0 ||
      nof_prbs > OCUDU_DAPP_SPECTRUM_MAX_PRBS_V1 || !valid_input_tensor(plan) || !host_plan ||
      plan.backend_id != OCUDU_DAPP_BACKEND_HOST_V1 || (plan.access & OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1) == 0 ||
      plan.native_handle == 0 || plan.element_type != OCUDU_DAPP_ELEMENT_U8_V1 || plan.rank != 2 ||
      plan.dimensions[0] != metadata.symbols || plan.dimensions[1] != nof_prbs || plan.byte_strides[0] != nof_prbs ||
      plan.byte_strides[1] != sizeof(uint8_t) ||
      plan.byte_length != static_cast<uint64_t>(metadata.symbols) * nof_prbs ||
      plan.layout_id != OCUDU_DAPP_LAYOUT_EXPECTED_UL_USE_SYMBOL_PRB_U8_V1 || plan.layout_version != 1 ||
      plan.allocation_generation != metadata.source_plan_generation ||
      plan.byte_offset > std::numeric_limits<uintptr_t>::max() - plan.native_handle) {
    return false;
  }
  const auto* values = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(plan.native_handle + plan.byte_offset));
  if (!std::all_of(values, values + plan.byte_length, [](uint8_t value) {
        return value <= OCUDU_DAPP_UL_USE_RESERVED_QUIET_V1;
      })) {
    return false;
  }
  generation = metadata.source_plan_generation;
  return true;
}

/// A measurement of the SRS metadata: finite, or NaN for a quantity that the host did not measure
/// (ocudu_dapp_srs_isac_metadata_v1). Infinities are refused.
static bool finite_or_not_measured(float value) noexcept
{
  return std::isfinite(value) || std::isnan(value);
}

bool srs_source_metadata(const ocudu_dapp_srs_isac_input_v1& input, uint32_t& resource_id, uint32_t& config_id) noexcept
{
  constexpr uint32_t wrapper_minimum =
      offsetof(ocudu_dapp_typed_metadata_v1, metadata) + sizeof(ocudu_dapp_blob_view_v1);
  constexpr uint32_t metadata_minimum = offsetof(ocudu_dapp_srs_isac_metadata_v1, reserved);
  const auto&        wrapper          = input.srs_metadata;
  if (wrapper.struct_size < wrapper_minimum || wrapper.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      wrapper.metadata_schema_id != OCUDU_DAPP_METADATA_SRS_ISAC_V1 || wrapper.metadata_schema_version != 1 ||
      wrapper.metadata.data == nullptr || wrapper.metadata.size < metadata_minimum) {
    return false;
  }
  const auto& metadata = *static_cast<const ocudu_dapp_srs_isac_metadata_v1*>(wrapper.metadata.data);
  if (metadata.struct_size < metadata_minimum || metadata.abi_major != OCUDU_DAPP_ABI_MAJOR_V1 ||
      metadata.rx_ports == 0 || metadata.tx_ports == 0 || metadata.frequency_points == 0 ||
      (metadata.comb_size != 2 && metadata.comb_size != 4 && metadata.comb_size != 8) ||
      metadata.comb_offset >= metadata.comb_size || metadata.subcarrier_spacing_hz == 0 ||
      !finite_or_not_measured(metadata.noise_variance) || metadata.noise_variance < 0.0F ||
      !finite_or_not_measured(metadata.rsrp_db) || !finite_or_not_measured(metadata.epre_db) ||
      input.channel_estimates.rank != 3 || input.channel_estimates.dimensions[0] != metadata.rx_ports ||
      input.channel_estimates.dimensions[1] != metadata.tx_ports ||
      input.channel_estimates.dimensions[2] != metadata.frequency_points || input.source_sequence == 0 ||
      input.source_sequence != input.invocation.input_generation || metadata.reserved0 != 0 ||
      !std::all_of(
          std::begin(metadata.reserved), std::end(metadata.reserved), [](uint64_t value) { return value == 0; })) {
    return false;
  }
  resource_id = metadata.srs_resource_id;
  config_id   = metadata.srs_config_id;
  return true;
}

bool valid_scheduler_interference(const ocudu_dapp_scheduler_input_v1& input) noexcept
{
  constexpr uint32_t context_minimum = offsetof(ocudu_dapp_context_header_v1, reserved);
  const auto&        context         = input.interference_context;
  const auto&        mask            = input.optional_interference_mask;
  return context.struct_size >= context_minimum &&
         context.schema_id == OCUDU_DAPP_SCHEDULER_CONTEXT_INTERFERENCE_MAP_V1 && context.schema_version == 1 &&
         context.cell_id == input.invocation.cell_id && context.confidence_q16 <= (1U << 16U) &&
         valid_input_tensor(mask) && mask.domain == OCUDU_DAPP_MEM_HOST_V1 &&
         mask.backend_id == OCUDU_DAPP_BACKEND_HOST_V1 && mask.element_type == OCUDU_DAPP_ELEMENT_U8_V1 &&
         mask.rank == 1 && mask.dimensions[0] == input.cell_nof_prbs &&
         mask.layout_id == OCUDU_DAPP_SCHEDULER_LAYOUT_PRB_INTERFERENCE_U8_V1 &&
         (mask.access & OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1) != 0 && mask.native_handle != 0;
}

bool valid_scheduler_free_vrb(const ocudu_dapp_scheduler_input_v1& input) noexcept
{
  constexpr uint32_t context_minimum = offsetof(ocudu_dapp_context_header_v1, reserved);
  const auto&        context         = input.free_vrb_context;
  const auto&        mask            = input.free_vrb_mask;
  return context.struct_size >= context_minimum && context.schema_id == OCUDU_DAPP_SCHEDULER_CONTEXT_FREE_VRB_MASK_V1 &&
         context.schema_version == 1 && context.cell_id == input.invocation.cell_id && valid_input_tensor(mask) &&
         mask.domain == OCUDU_DAPP_MEM_HOST_V1 && mask.backend_id == OCUDU_DAPP_BACKEND_HOST_V1 &&
         mask.element_type == OCUDU_DAPP_ELEMENT_U8_V1 && mask.rank == 1 && mask.dimensions[0] == input.cell_nof_prbs &&
         mask.layout_id == OCUDU_DAPP_SCHEDULER_LAYOUT_PRB_FREE_U8_V1 &&
         (mask.access & OCUDU_DAPP_ACCESS_HOST_VISIBLE_V1) != 0 && mask.native_handle != 0;
}

uint64_t steady_now_ns() noexcept
{
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

const ocudu_dapp_worker_api_v1* get_worker_api(const ocudu_dapp_interface_descriptor_v1& descriptor) noexcept
{
  switch (descriptor.interface_id) {
    case OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1:
      return &static_cast<const ocudu_dapp_channel_estimator_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_SRS_CHANNEL_ESTIMATOR_V1:
      return &static_cast<const ocudu_dapp_srs_channel_estimator_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1:
      return &static_cast<const ocudu_dapp_prach_detector_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1:
      return &static_cast<const ocudu_dapp_channel_emulator_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1:
      return &static_cast<const ocudu_dapp_pucch_detector_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_BEAMFORMER_V1:
      return &static_cast<const ocudu_dapp_beamformer_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_EQUALIZER_V1:
      return &static_cast<const ocudu_dapp_equalizer_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_RECEIVER_V1:
      return &static_cast<const ocudu_dapp_receiver_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_SCHEDULER_V1:
      return &static_cast<const ocudu_dapp_scheduler_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_SPECTRUM_V1:
      return &static_cast<const ocudu_dapp_spectrum_interface_v1*>(descriptor.interface_vtable)->worker;
    case OCUDU_DAPP_INTERFACE_SRS_ISAC_V1:
      return &static_cast<const ocudu_dapp_srs_isac_interface_v1*>(descriptor.interface_vtable)->worker;
    default:
      return nullptr;
  }
}

bool valid_interface_callback(const ocudu_dapp_interface_descriptor_v1& descriptor) noexcept
{
  switch (descriptor.interface_id) {
    case OCUDU_DAPP_INTERFACE_CHANNEL_ESTIMATOR_V1:
      return static_cast<const ocudu_dapp_channel_estimator_interface_v1*>(descriptor.interface_vtable)->invoke !=
             nullptr;
    case OCUDU_DAPP_INTERFACE_SRS_CHANNEL_ESTIMATOR_V1:
      return static_cast<const ocudu_dapp_srs_channel_estimator_interface_v1*>(descriptor.interface_vtable)->invoke !=
             nullptr;
    case OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1:
      return static_cast<const ocudu_dapp_prach_detector_interface_v1*>(descriptor.interface_vtable)->invoke != nullptr;
    case OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1:
      return static_cast<const ocudu_dapp_channel_emulator_interface_v1*>(descriptor.interface_vtable)->invoke !=
             nullptr;
    case OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1:
      return static_cast<const ocudu_dapp_pucch_detector_interface_v1*>(descriptor.interface_vtable)->invoke != nullptr;
    case OCUDU_DAPP_INTERFACE_BEAMFORMER_V1:
      return static_cast<const ocudu_dapp_beamformer_interface_v1*>(descriptor.interface_vtable)->invoke != nullptr;
    case OCUDU_DAPP_INTERFACE_EQUALIZER_V1:
      return static_cast<const ocudu_dapp_equalizer_interface_v1*>(descriptor.interface_vtable)->invoke != nullptr;
    case OCUDU_DAPP_INTERFACE_RECEIVER_V1:
      return static_cast<const ocudu_dapp_receiver_interface_v1*>(descriptor.interface_vtable)->invoke != nullptr;
    case OCUDU_DAPP_INTERFACE_SCHEDULER_V1:
      return static_cast<const ocudu_dapp_scheduler_interface_v1*>(descriptor.interface_vtable)->invoke != nullptr;
    case OCUDU_DAPP_INTERFACE_SPECTRUM_V1:
      return static_cast<const ocudu_dapp_spectrum_interface_v1*>(descriptor.interface_vtable)->publish != nullptr;
    case OCUDU_DAPP_INTERFACE_SRS_ISAC_V1:
      return static_cast<const ocudu_dapp_srs_isac_interface_v1*>(descriptor.interface_vtable)->publish != nullptr;
    default:
      return false;
  }
}

} // namespace ocudu::dapp::native_worker_detail
