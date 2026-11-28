// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/adt/span.h"
#include "ocudu/dapp/e3/e3ap_protocol.h"
#include "ocudu/dapp/e3/result.h"
#include <optional>
#include <string>
#include <variant>
#include <vector>

/// \file
/// \brief Types and codec of the service model E3SM-ISAC, version 1 (schemas/e3/e3sm-isac-v1.asn1).

namespace ocudu::dapp::e3 {

/// Telemetry identifiers of the products.
constexpr uint16_t isac_product_iq_grid                    = 1;
constexpr uint16_t isac_product_power_spectrum             = 2;
constexpr uint16_t isac_product_channel_frequency_response = 3;
constexpr uint16_t isac_product_channel_impulse_response   = 4;
constexpr uint16_t isac_product_delay_doppler_map          = 5;
constexpr uint16_t isac_product_angle_spectrum             = 6;
constexpr uint16_t isac_product_detections                 = 7;
constexpr uint16_t isac_product_sensing_tasks              = 8;

/// Control identifiers of the tasks.
constexpr uint16_t isac_task_sensing_schedule = 1;
constexpr uint16_t isac_task_quiet_window     = 2;
constexpr uint16_t isac_task_sounding_request = 3;

/// Values of ISAC-ProductKind.
enum class isac_product_kind : uint8_t {
  iq_grid,
  power_spectrum,
  channel_frequency_response,
  channel_impulse_response,
  delay_doppler_map,
  angle_spectrum,
  detections,
  sensing_tasks
};

/// Values of ISAC-TaskKind.
enum class isac_task_kind : uint8_t { sensing_schedule, quiet_window, sounding_request };

/// Values of ISAC-AxisKind.
enum class isac_axis_kind : uint8_t {
  receive_port,
  transmit_port,
  symbol,
  subcarrier,
  resource_block,
  delay,
  doppler,
  angle
};

/// Values of ISAC-Unit.
enum class isac_unit : uint8_t { unspecified, amplitude, power, channel_gain, channel_power };

/// Content of ISAC-Axis.
struct isac_axis {
  isac_axis_kind        kind{isac_axis_kind::receive_port};
  uint32_t              size{1};
  std::optional<double> start;
  std::optional<double> step;
};

/// Content of ISAC-Tensor.
struct isac_tensor {
  e3ap_element_type      element_type{e3ap_element_type::complex_fp32};
  std::vector<isac_axis> axes;
  isac_unit              unit{isac_unit::unspecified};
  std::optional<double>  scale;
  /// Little-endian elements. Empty when the tensor travels by reference.
  std::vector<uint8_t> data;
};

/// Values of ISAC-Polarisation.
enum class isac_polarisation : uint8_t {
  unknown,
  vertical,
  horizontal,
  slant_plus_45,
  slant_minus_45,
  right_circular,
  left_circular,
  orthogonal_first,
  orthogonal_second
};

/// Values of ISAC-PortCalibration and ISAC-CalibrationState.
enum class isac_calibration_state : uint8_t { unknown, uncalibrated, relative, absolute };

/// Content of ISAC-Position, in metres.
struct isac_position {
  double x{};
  double y{};
  double z{};
};

/// Content of ISAC-ArrayPort.
struct isac_array_port {
  uint8_t                      port{};
  std::optional<isac_position> position;
  isac_polarisation            polarisation{isac_polarisation::unknown};
  isac_calibration_state       calibration{isac_calibration_state::unknown};
};

/// Values of ISAC-ArrayLayout.
enum class isac_array_layout : uint8_t { unknown, uniform_linear, uniform_planar, arbitrary };

/// Content of ISAC-Array.
struct isac_array {
  uint32_t                     generation{};
  isac_array_layout            layout{isac_array_layout::unknown};
  std::optional<double>        element_spacing_wavelengths;
  std::vector<isac_array_port> ports;
};

/// Content of ISAC-Calibration.
struct isac_calibration {
  isac_calibration_state state{isac_calibration_state::unknown};
  std::optional<double>  full_scale_dbm;
};

/// Content of ISAC-Resource.
struct isac_resource {
  uint16_t first_symbol{};
  uint16_t nof_symbols{1};
  uint16_t first_subcarrier{};
  uint16_t subcarrier_step{1};
  uint16_t nof_subcarriers{1};
};

/// Values of ISAC-SoundingSignal.
enum class isac_sounding_signal : uint8_t { uplink_sounding, downlink_reference, demodulation_reference };

/// Content of ISAC-Sounding.
struct isac_sounding {
  isac_sounding_signal    signal{isac_sounding_signal::uplink_sounding};
  std::optional<uint16_t> ue;
  std::optional<uint16_t> resource_identifier;
  uint8_t                 nof_transmit_ports{1};
  std::optional<double>   noise_variance;
  std::optional<double>   reference_power_db;
  std::optional<double>   received_power_db;
  std::optional<double>   measured_delay_ns;
  std::optional<double>   removed_delay_ns;
  std::optional<double>   frequency_offset_hz;
};

/// Content of ISAC-ExpectedUse.
struct isac_expected_use {
  uint8_t  nof_symbols{};
  uint16_t nof_resource_blocks{};
  /// One value of ISAC-ExpectedUseValue per symbol and resource block, symbol major.
  std::vector<uint8_t> use;
  bool                 complete{};
};

/// Value of ISAC-ExpectedUseValue of a resource block that a sensing task keeps quiet.
constexpr uint8_t isac_expected_use_planned_empty  = 1;
constexpr uint8_t isac_expected_use_reserved_quiet = 7;

/// Content of ISAC-ProductHeader.
struct isac_product_header {
  uint16_t                cell{};
  uint64_t                source_sequence{};
  uint64_t                dropped{};
  uint64_t                monotonic_ns{};
  std::optional<uint64_t> carrier_frequency_hz;
  uint32_t                bandwidth_hz{1};
  uint32_t                subcarrier_spacing_hz{1};
  isac_resource           resource;
  isac_calibration        calibration;
  uint32_t                array_generation{};
};

/// Content of ISAC-GridProduct.
struct isac_grid_product {
  isac_product_header              header;
  uint16_t                         nof_receive_ports{1};
  std::optional<isac_expected_use> expected_use;
  isac_tensor                      tensor;
};

/// Content of ISAC-ChannelProduct.
struct isac_channel_product {
  isac_product_header header;
  isac_sounding       sounding;
  isac_tensor         tensor;
};

/// Content of ISAC-MapProduct.
struct isac_map_product {
  isac_product_header   header;
  isac_sounding         sounding;
  uint16_t              nof_observations{1};
  std::optional<double> observation_interval;
  isac_tensor           tensor;
};

/// Values of ISAC-DetectionKind.
enum class isac_detection_kind : uint8_t { target, emitter };

/// Content of ISAC-Detection.
struct isac_detection {
  isac_detection_kind     kind{isac_detection_kind::target};
  std::optional<double>   delay_ns;
  std::optional<double>   range_m;
  std::optional<double>   doppler_hz;
  std::optional<double>   velocity_mps;
  std::optional<double>   azimuth_deg;
  std::optional<double>   frequency_offset_hz;
  std::optional<double>   occupied_bandwidth_hz;
  double                  power_db{};
  std::optional<double>   snr_db;
  uint8_t                 confidence{};
  std::optional<uint16_t> ue;
};

/// Values of ISAC-DetectionSource.
enum class isac_detection_source : uint8_t { power_spectrum, channel_impulse_response, delay_doppler_map, application };

/// Content of ISAC-DetectionList.
struct isac_detection_list {
  isac_product_header         header;
  isac_detection_source       source{isac_detection_source::power_spectrum};
  std::optional<double>       threshold_db;
  std::vector<isac_detection> detections;
};

/// Values of ISAC-Quietness.
enum class isac_quietness : uint8_t { no_new_uplink_data, no_uplink_data, no_scheduled_uplink, radio_silence };

/// Content of ISAC-SensingSchedule.
struct isac_sensing_schedule {
  uint16_t       period_slots{};
  uint16_t       offset_slots{};
  uint16_t       duration_slots{1};
  isac_quietness quietness{isac_quietness::no_new_uplink_data};
};

/// Content of ISAC-PrbRange.
struct isac_prb_range {
  uint16_t first_prb{};
  uint16_t nof_prbs{1};
};

/// Content of ISAC-QuietWindow.
struct isac_quiet_window {
  std::vector<isac_prb_range> prb_ranges;
  isac_quietness              quietness{isac_quietness::no_new_uplink_data};
};

/// Content of ISAC-SoundingRequest.
struct isac_sounding_request {
  isac_sounding_signal signal{isac_sounding_signal::uplink_sounding};
  uint16_t             ue{};
  uint16_t             nof_occasions{1};
  uint16_t             period_slots{1};
};

/// Content of ISAC-TaskRequest.
struct isac_task_request {
  std::optional<uint16_t>                                                       cell;
  std::variant<isac_sensing_schedule, isac_quiet_window, isac_sounding_request> task;
};

/// Values of ISAC-TaskResult.
enum class isac_task_result : uint8_t { applied, not_authorised, budget_exceeded, unsupported, not_applied };

/// Content of ISAC-TaskOutcome.
struct isac_task_outcome {
  isac_task_result        result{isac_task_result::applied};
  std::optional<uint16_t> muted_prbs;
  std::optional<uint16_t> muted_permille;
  std::optional<uint16_t> budget_permille;
};

/// Values of ISAC-TaskOrigin.
enum class isac_task_origin : uint8_t { configuration, e3_task, host_application };

/// Content of ISAC-QuietWindowState.
struct isac_quiet_window_state {
  isac_task_origin            origin{isac_task_origin::e3_task};
  std::optional<uint16_t>     dapp_identifier;
  std::vector<isac_prb_range> prb_ranges;
  isac_quietness              quietness{isac_quietness::no_new_uplink_data};
  std::optional<uint16_t>     start_frame;
  std::optional<uint16_t>     start_slot;
  std::optional<uint32_t>     duration_slots;
  std::optional<uint32_t>     remaining_slots;
  std::optional<uint16_t>     repeat_period_slots;
  std::optional<uint16_t>     repeat_count;
};

/// Content of ISAC-TaskState.
struct isac_task_state {
  uint16_t                             cell{};
  uint64_t                             dropped{};
  uint64_t                             monotonic_ns{};
  uint64_t                             generation{};
  std::optional<isac_sensing_schedule> sensing_schedule;
  std::optional<isac_task_origin>      schedule_origin;
  std::vector<isac_quiet_window_state> quiet_windows;
  uint16_t                             muted_permille{};
};

/// Content of ISAC-IndicationData.
struct isac_indication {
  isac_product_kind kind{isac_product_kind::iq_grid};
  /// The alternative agrees with \c kind.
  std::variant<isac_grid_product, isac_channel_product, isac_map_product, isac_detection_list, isac_task_state> product;
};

/// Values of ISAC-DropPolicy.
enum class isac_drop_policy : uint8_t { drop_newest, drop_oldest, coalesce_latest };

/// Values of ISAC-FrequencyResolution.
enum class isac_frequency_resolution : uint8_t { subcarrier, resource_block };

/// Content of ISAC-ProductConfig.
struct isac_product_config {
  uint16_t                                 telemetry_id{};
  std::optional<uint16_t>                  cell;
  uint16_t                                 sample_every_n{1};
  isac_drop_policy                         drop_policy{isac_drop_policy::coalesce_latest};
  std::optional<uint32_t>                  minimum_interval_us;
  std::vector<uint16_t>                    ue_filter;
  std::optional<isac_frequency_resolution> frequency_resolution;
  std::optional<uint16_t>                  nof_delay_bins;
  std::optional<uint16_t>                  nof_doppler_bins;
  std::optional<uint16_t>                  nof_angle_bins;
  std::optional<double>                    threshold_db;
  std::optional<isac_detection_source>     detection_source;
};

/// Content of ISAC-SubscriptionData.
struct isac_subscription_data {
  std::vector<isac_product_config> configs;
};

/// Content of ISAC-ProductDescriptor.
struct isac_product_descriptor {
  uint16_t                         telemetry_id{};
  isac_product_kind                kind{isac_product_kind::iq_grid};
  std::string                      name;
  std::optional<e3ap_element_type> element_type;
  std::optional<uint32_t>          minimum_interval_us;
  std::optional<uint32_t>          hard_floor_interval_us;
  uint32_t                         maximum_tensor_bytes{};
  bool                             by_reference{};
  bool                             slot_aligned{};
  std::optional<uint16_t>          maximum_delay_bins;
  std::optional<uint16_t>          maximum_doppler_bins;
  std::optional<uint16_t>          maximum_angle_bins;
};

/// Content of ISAC-TaskDescriptor.
struct isac_task_descriptor {
  uint16_t                    control_id{};
  isac_task_kind              kind{isac_task_kind::sensing_schedule};
  std::string                 name;
  bool                        slot_targeted{};
  std::vector<isac_quietness> quietness;
};

/// Content of ISAC-TaskBudget.
struct isac_task_budget {
  uint16_t window_slots{1};
  uint16_t maximum_muted_permille{};
  uint16_t maximum_quiet_prbs_per_slot{};
};

/// Content of ISAC-CellContext.
struct isac_cell_context {
  uint16_t                        cell{};
  std::optional<uint16_t>         physical_cell_id;
  std::optional<uint64_t>         carrier_frequency_hz;
  std::optional<uint32_t>         bandwidth_hz;
  std::optional<uint32_t>         subcarrier_spacing_hz;
  std::optional<uint16_t>         nof_resource_blocks;
  isac_array                      array;
  std::optional<uint16_t>         minimum_lead_slots;
  std::optional<isac_task_budget> budget;
};

/// Content of ISAC-RanFunctionData.
struct isac_function_data {
  std::vector<isac_product_descriptor> products;
  std::vector<isac_task_descriptor>    tasks;
  std::vector<isac_cell_context>       cells;
  uint16_t                             maximum_subscriptions{};
};

/// APER codec of the E3SM-ISAC messages.
class isac_codec
{
public:
  static codec_result<std::vector<uint8_t>>   encode(const isac_indication& indication) noexcept;
  static codec_result<isac_indication>        decode_indication(span<const uint8_t> bytes) noexcept;
  static codec_result<std::vector<uint8_t>>   encode(const isac_subscription_data& data) noexcept;
  static codec_result<isac_subscription_data> decode_subscription(span<const uint8_t> bytes) noexcept;
  static codec_result<std::vector<uint8_t>>   encode(const isac_task_request& request) noexcept;
  static codec_result<isac_task_request>      decode_task(span<const uint8_t> bytes) noexcept;
  static codec_result<std::vector<uint8_t>>   encode(const isac_task_outcome& outcome) noexcept;
  static codec_result<isac_task_outcome>      decode_outcome(span<const uint8_t> bytes) noexcept;
  static codec_result<std::vector<uint8_t>>   encode(const isac_function_data& data) noexcept;
  static codec_result<isac_function_data>     decode_function(span<const uint8_t> bytes) noexcept;
};

} // namespace ocudu::dapp::e3
