// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#pragma once

#include "ocudu/dapp/e3/e3sm_isac.h"

/// \file
/// \brief E3SM-ISAC messages that the C++ and the Python codec tests share. python/tests/test_isac.py builds the same
/// values and compares the octets.

namespace ocudu::dapp::e3::isac_vectors {

inline isac_function_data function_data()
{
  isac_function_data data;
  data.products.push_back({isac_product_iq_grid,
                           isac_product_kind::iq_grid,
                           "iqGrid",
                           e3ap_element_type::complex_fp32,
                           100000,
                           std::nullopt,
                           4194304,
                           true,
                           false,
                           std::nullopt,
                           std::nullopt,
                           std::nullopt});
  data.products.push_back({isac_product_power_spectrum,
                           isac_product_kind::power_spectrum,
                           "powerSpectrum",
                           e3ap_element_type::fp32,
                           100000,
                           1000,
                           262144,
                           true,
                           false,
                           std::nullopt,
                           std::nullopt,
                           std::nullopt});
  data.products.push_back({isac_product_delay_doppler_map,
                           isac_product_kind::delay_doppler_map,
                           "delayDopplerMap",
                           e3ap_element_type::fp32,
                           std::nullopt,
                           std::nullopt,
                           65536,
                           false,
                           false,
                           256,
                           64,
                           std::nullopt});
  data.tasks.push_back({isac_task_sensing_schedule,
                        isac_task_kind::sensing_schedule,
                        "sensingSchedule",
                        true,
                        {isac_quietness::no_new_uplink_data}});
  data.tasks.push_back({isac_task_quiet_window,
                        isac_task_kind::quiet_window,
                        "quietWindow",
                        true,
                        {isac_quietness::no_new_uplink_data}});
  isac_cell_context cell;
  cell.cell                              = 0;
  cell.physical_cell_id                  = 1;
  cell.carrier_frequency_hz              = 3'619'200'000ULL;
  cell.bandwidth_hz                      = 20'000'000;
  cell.subcarrier_spacing_hz             = 30000;
  cell.nof_resource_blocks               = 51;
  cell.array.generation                  = 1;
  cell.array.layout                      = isac_array_layout::uniform_linear;
  cell.array.element_spacing_wavelengths = 0.5;
  cell.array.ports.push_back({0, std::nullopt, isac_polarisation::unknown, isac_calibration_state::unknown});
  cell.array.ports.push_back(
      {1, isac_position{0.0414, 0.0, 0.0}, isac_polarisation::vertical, isac_calibration_state::unknown});
  cell.minimum_lead_slots = 2;
  cell.budget             = isac_task_budget{100, 100, 16};
  data.cells.push_back(cell);
  data.maximum_subscriptions = 8;
  return data;
}

inline isac_subscription_data subscription_data()
{
  isac_subscription_data data;
  isac_product_config    spectrum;
  spectrum.telemetry_id         = isac_product_power_spectrum;
  spectrum.cell                 = 0;
  spectrum.frequency_resolution = isac_frequency_resolution::resource_block;
  spectrum.minimum_interval_us  = 20000;
  data.configs.push_back(spectrum);
  isac_product_config detections;
  detections.telemetry_id     = isac_product_detections;
  detections.sample_every_n   = 2;
  detections.drop_policy      = isac_drop_policy::drop_oldest;
  detections.ue_filter        = {0x4601, 0x4602};
  detections.nof_delay_bins   = 64;
  detections.nof_doppler_bins = 16;
  detections.nof_angle_bins   = 181;
  detections.threshold_db     = 9.5;
  detections.detection_source = isac_detection_source::channel_impulse_response;
  data.configs.push_back(detections);
  return data;
}

inline isac_task_request quiet_window_task()
{
  isac_task_request request;
  request.cell = 0;
  request.task = isac_quiet_window{{{10, 4}, {40, 6}}, isac_quietness::no_new_uplink_data};
  return request;
}

inline isac_task_request sensing_schedule_task()
{
  isac_task_request request;
  request.task = isac_sensing_schedule{160, 7, 1, isac_quietness::no_new_uplink_data};
  return request;
}

inline isac_task_outcome task_outcome()
{
  return {isac_task_result::budget_exceeded, 10, 130, 100};
}

inline isac_product_header header()
{
  isac_product_header header;
  header.cell                  = 0;
  header.source_sequence       = 0x0102030405060708ULL;
  header.dropped               = 3;
  header.monotonic_ns          = 123456789012345ULL;
  header.carrier_frequency_hz  = 3'619'200'000ULL;
  header.bandwidth_hz          = 20'000'000;
  header.subcarrier_spacing_hz = 30000;
  header.resource              = {0, 2, 0, 1, 4};
  header.calibration           = {isac_calibration_state::uncalibrated, std::nullopt};
  header.array_generation      = 1;
  return header;
}

inline isac_sounding sounding()
{
  isac_sounding value;
  value.ue                  = 0x4601;
  value.resource_identifier = 0;
  value.nof_transmit_ports  = 1;
  value.noise_variance      = 0.001;
  value.reference_power_db  = -20.5;
  value.measured_delay_ns   = 65.0;
  return value;
}

/// One record of each product, in the order of the telemetry identifiers.
inline std::vector<isac_indication> products()
{
  std::vector<isac_indication> out;
  const auto                   bytes = [](std::size_t count) {
    std::vector<uint8_t> data(count);
    for (std::size_t i = 0; i != count; ++i) {
      data[i] = static_cast<uint8_t>(i * 7U + 1U);
    }
    return data;
  };
  {
    isac_grid_product grid;
    grid.header            = header();
    grid.nof_receive_ports = 1;
    grid.expected_use =
        isac_expected_use{2, 1, {isac_expected_use_planned_empty, isac_expected_use_reserved_quiet}, true};
    grid.tensor.element_type = e3ap_element_type::complex_fp32;
    grid.tensor.axes         = {{isac_axis_kind::receive_port, 1, std::nullopt, std::nullopt},
                                {isac_axis_kind::symbol, 2, std::nullopt, std::nullopt},
                                {isac_axis_kind::subcarrier, 4, -45000.0, 30000.0}};
    grid.tensor.unit         = isac_unit::amplitude;
    grid.tensor.scale        = 0.5;
    grid.tensor.data         = bytes(64);
    out.push_back({isac_product_kind::iq_grid, grid});
    grid.tensor.element_type = e3ap_element_type::fp32;
    grid.tensor.axes         = {{isac_axis_kind::symbol, 2, std::nullopt, std::nullopt},
                                {isac_axis_kind::resource_block, 1, 0.0, 360000.0}};
    grid.tensor.unit         = isac_unit::power;
    grid.tensor.scale.reset();
    grid.tensor.data = bytes(8);
    out.push_back({isac_product_kind::power_spectrum, grid});
  }
  {
    isac_channel_product channel;
    channel.header              = header();
    channel.header.resource     = {13, 1, 0, 4, 4};
    channel.sounding            = sounding();
    channel.tensor.element_type = e3ap_element_type::complex_fp32;
    channel.tensor.axes         = {{isac_axis_kind::receive_port, 1, std::nullopt, std::nullopt},
                                   {isac_axis_kind::transmit_port, 1, std::nullopt, std::nullopt},
                                   {isac_axis_kind::subcarrier, 4, -45000.0, 120000.0}};
    channel.tensor.unit         = isac_unit::channel_gain;
    channel.tensor.data         = bytes(32);
    out.push_back({isac_product_kind::channel_frequency_response, channel});
    channel.tensor.axes[2] = {isac_axis_kind::delay, 4, 0.0, 2.0833333333333333e-06};
    out.push_back({isac_product_kind::channel_impulse_response, channel});
  }
  {
    isac_map_product map;
    map.header               = header();
    map.sounding             = sounding();
    map.nof_observations     = 2;
    map.observation_interval = 0.01;
    map.tensor.element_type  = e3ap_element_type::fp32;
    map.tensor.axes          = {{isac_axis_kind::doppler, 2, -50.0, 50.0},
                                {isac_axis_kind::delay, 4, 0.0, 2.0833333333333333e-06}};
    map.tensor.unit          = isac_unit::channel_power;
    map.tensor.data          = bytes(32);
    out.push_back({isac_product_kind::delay_doppler_map, map});
    map.nof_observations = 1;
    map.observation_interval.reset();
    map.tensor.axes = {{isac_axis_kind::angle, 4, -90.0, 45.0}};
    map.tensor.data = bytes(16);
    out.push_back({isac_product_kind::angle_spectrum, map});
  }
  {
    isac_detection_list list;
    list.header       = header();
    list.source       = isac_detection_source::channel_impulse_response;
    list.threshold_db = 10.0;
    isac_detection target;
    target.kind         = isac_detection_kind::target;
    target.delay_ns     = 260.5;
    target.range_m      = 78.1;
    target.doppler_hz   = -120.0;
    target.velocity_mps = -9.94;
    target.azimuth_deg  = 20.0;
    target.power_db     = -3.0;
    target.snr_db       = 21.5;
    target.confidence   = 99;
    target.ue           = 0x4601;
    list.detections.push_back(target);
    isac_detection emitter;
    emitter.kind                  = isac_detection_kind::emitter;
    emitter.frequency_offset_hz   = 1.8e6;
    emitter.occupied_bandwidth_hz = 720000.0;
    emitter.power_db              = -41.25;
    emitter.confidence            = 80;
    list.detections.push_back(emitter);
    out.push_back({isac_product_kind::detections, list});
  }
  {
    isac_task_state state;
    state.cell             = 0;
    state.monotonic_ns     = 5;
    state.generation       = 9;
    state.sensing_schedule = isac_sensing_schedule{160, 7, 1, isac_quietness::no_new_uplink_data};
    state.schedule_origin  = isac_task_origin::configuration;
    isac_quiet_window_state window;
    window.origin          = isac_task_origin::e3_task;
    window.dapp_identifier = 3;
    window.prb_ranges      = {{10, 4}};
    window.start_frame     = 100;
    window.start_slot      = 4;
    window.duration_slots  = 40;
    window.remaining_slots = 12;
    state.quiet_windows.push_back(window);
    state.muted_permille = 31;
    out.push_back({isac_product_kind::sensing_tasks, state});
  }
  return out;
}

/// APER octets of the values above.
inline const char* function_data_hex =
    "06c0000000c06971477269645c0186a0804000009c00000111a0706f776572537065637472756d3c0186a04003e8800400009300000441e064"
    "656c6179446f70706c65724d61703c0100000000ff3e10000003c073656e73696e675363686564756c658800000122c0717569657457696e64"
    "6f778805fc0000000100000000d7b89c00c001312cff40752f00324001200380ff010100000040010980c71532617c1bda5100000800010000"
    "63006400100008";
inline const char* subscription_data_hex     = "04940000010000404e204d7c000600012146014602003f0e00b30380ff1320";
inline const char* quiet_window_task_hex     = "4000002100000a0003000028000500";
inline const char* sensing_schedule_task_hex = "0000a00007000000";
inline const char* task_outcome_hex          = "72000a00820064";
inline const char* iq_grid_hex =
    "028000000102030405060708000000000000000300007048860ddf7900000000d7b89c00c001312cff40752f00000100000000000308010008"
    "000000010107ab80000004000166000304c00315f90480040753100380ff014001080f161d242b323940474e555c636a71787f868d949ba2a9"
    "b0b7bec5ccd3dae1e8eff6fd040b121920272e353c434a51585f666d747b828990979ea5acb3ba";
inline const char* detections_hex =
    "328000000102030405060708000000000000000300007048860ddf7900000000d7b89c00c001312cff40752f00000100000000000308012003"
    "80010504f9800480ff02090980d309c3333333333303c0030f09c0cf13e147ae147ae10380020503c000030480ff002bc64601031005800600"
    "6ddd04800715f904c0fe00a5a0";

} // namespace ocudu::dapp::e3::isac_vectors
