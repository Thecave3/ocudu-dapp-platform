// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include <cstdint>
#include <limits>

namespace ocudu::dapp::ipc {

inline constexpr const char* class_c_schema_id = "org.ocudu.dapp.class-c.publication";

enum class metadata_error : uint8_t {
  none,
  malformed_buffer,
  unsupported_schema,
  invalid_context,
  metadata_mismatch,
  tensor_required,
  tensor_forbidden,
  invalid_tensor,
  invalid_metadata
};

metadata_error validate_class_c_metadata(ocudu::span<const uint8_t> buffer) noexcept;

/// Fields that the spectrum and the SRS publications share.
struct class_c_observation {
  uint16_t sfn{};
  uint16_t slot{};
  uint8_t  numerology{};
  uint32_t cell_id{};
  uint64_t observation_time_ns{};
  uint64_t reference_frequency_hz{};
  /// Value of ElementType of the tensor.
  uint8_t element_type{};
};

/// Content of a spectrum publication. The spans point into the decoded buffer.
struct class_c_spectrum_view {
  class_c_observation observation;
  uint64_t            bandwidth_hz{};
  uint16_t            rx_ports{};
  uint8_t             symbols{};
  uint32_t            subcarriers{};
  float               scale{1.0F};
  /// Expected uplink use per symbol and resource block. Empty without a plan.
  ocudu::span<const uint8_t> expected_use;
  bool                       expected_use_complete{};
  uint64_t                   plan_generation{};
};

/// \brief Value of \c class_c_srs_view::timing_advance_ns, and of the delay of the SRS-ISAC metadata of a publication,
/// when the host measured no delay. The noise variance, RSRP and EPRE of such an occasion are NaN.
inline constexpr int32_t class_c_srs_ta_not_measured = std::numeric_limits<int32_t>::min();

/// Content of an SRS channel publication.
struct class_c_srs_view {
  class_c_observation observation;
  uint16_t            srs_resource_id{};
  uint16_t            rx_ports{};
  uint16_t            tx_ports{};
  uint8_t             comb_size{};
  uint8_t             comb_offset{};
  uint32_t            first_subcarrier{};
  uint32_t            subcarrier_spacing_hz{};
  uint32_t            frequency_points{};
  float               noise_variance{};
  float               rsrp_db{};
  float               epre_db{};
  /// Delay that the host measured, or \c class_c_srs_ta_not_measured.
  int32_t timing_advance_ns{};
  int32_t cfo_hz{};
  /// C-RNTI of the sounding UE. Zero: not attributed.
  uint16_t rnti{};
};

/// Reads a valid spectrum publication. Returns false for any other buffer.
bool read_class_c_spectrum(ocudu::span<const uint8_t> buffer, class_c_spectrum_view& view) noexcept;

/// Reads a valid SRS channel publication. Returns false for any other buffer.
bool        read_class_c_srs(ocudu::span<const uint8_t> buffer, class_c_srs_view& view) noexcept;
const char* to_string(metadata_error error) noexcept;

} // namespace ocudu::dapp::ipc
