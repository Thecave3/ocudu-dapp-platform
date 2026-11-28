// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI

#include "ocudu/dapp/e3/e3sm_isac.h"
#include <cmath>

extern "C" {
#include "ISAC-Array.h"
#include "ISAC-ArrayPort.h"
#include "ISAC-Axis.h"
#include "ISAC-Calibration.h"
#include "ISAC-CellContext.h"
#include "ISAC-ChannelProduct.h"
#include "ISAC-Detection.h"
#include "ISAC-DetectionList.h"
#include "ISAC-ExpectedUse.h"
#include "ISAC-GridProduct.h"
#include "ISAC-IndicationData.h"
#include "ISAC-MapProduct.h"
#include "ISAC-Position.h"
#include "ISAC-PrbRange.h"
#include "ISAC-Product.h"
#include "ISAC-ProductConfig.h"
#include "ISAC-ProductDescriptor.h"
#include "ISAC-ProductHeader.h"
#include "ISAC-QuietWindow.h"
#include "ISAC-QuietWindowState.h"
#include "ISAC-RanFunctionData.h"
#include "ISAC-Resource.h"
#include "ISAC-SensingSchedule.h"
#include "ISAC-Sounding.h"
#include "ISAC-SoundingRequest.h"
#include "ISAC-SubscriptionData.h"
#include "ISAC-Task.h"
#include "ISAC-TaskBudget.h"
#include "ISAC-TaskDescriptor.h"
#include "ISAC-TaskOutcome.h"
#include "ISAC-TaskRequest.h"
#include "ISAC-TaskState.h"
#include "ISAC-Tensor.h"
}

#include "../asn1_codec_internal.h"

using namespace ocudu;
using namespace ocudu::dapp::e3;
using namespace ocudu::dapp::e3::asn1_detail;

namespace {

/// Largest encoded indication: the largest tensor and its record.
constexpr std::size_t maximum_indication_bytes = e3ap_maximum_payload_bytes + 16384;
constexpr std::size_t maximum_small_bytes      = e3ap_maximum_fragment_bytes;

template <typename AsnType, typename Fill>
codec_result<std::vector<uint8_t>>
encode_with(asn_TYPE_descriptor_t& descriptor, std::size_t maximum_bytes, Fill&& fill) noexcept
{
  try {
    asn_owner<AsnType> value(descriptor, make_asn<AsnType>());
    fill(*value.get());
    return {encode_asn(descriptor, *value.get(), maximum_bytes), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "APER encoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown APER encoding failure"};
  }
}

template <typename Result, typename AsnType, typename Read>
codec_result<Result> decode_with(asn_TYPE_descriptor_t& descriptor,
                                 span<const uint8_t>    bytes,
                                 std::size_t            maximum_bytes,
                                 const char*            what,
                                 Read&&                 read) noexcept
{
  try {
    auto owner = decode_asn<AsnType>(descriptor, bytes, maximum_bytes, what);
    return {read(*owner.get()), {}};
  } catch (const std::bad_alloc&) {
    return {std::nullopt, "APER decoding allocation failed"};
  } catch (const std::exception& exception) {
    return {std::nullopt, exception.what()};
  } catch (...) {
    return {std::nullopt, "unknown APER decoding failure"};
  }
}

double finite(double value)
{
  if (!std::isfinite(value)) {
    throw std::runtime_error("non-finite real value");
  }
  return value;
}

void set_real(double*& destination, const std::optional<double>& value)
{
  if (value) {
    destination  = make_asn<double>();
    *destination = finite(*value);
  }
}

std::optional<double> get_real(const double* source)
{
  return source != nullptr ? std::optional<double>(finite(*source)) : std::nullopt;
}

template <typename T>
void set_long(long*& destination, const std::optional<T>& value)
{
  if (value) {
    destination  = make_asn<long>();
    *destination = static_cast<long>(*value);
  }
}

template <typename T>
std::optional<T> get_long(const long* source, uint64_t minimum, uint64_t maximum, const char* what)
{
  return source != nullptr ? std::optional<T>(static_cast<T>(read_ranged(*source, minimum, maximum, what)))
                           : std::nullopt;
}

template <typename Enum>
Enum get_enum(long value, Enum last, const char* what)
{
  return static_cast<Enum>(read_ranged(value, 0, static_cast<uint64_t>(last), what));
}

template <typename T>
const T& present(const T* value, const char* what)
{
  if (value == nullptr) {
    throw std::runtime_error(std::string(what) + " is missing");
  }
  return *value;
}

// --- Tensor ---

void fill(ISAC_Tensor_t& out, const isac_tensor& in)
{
  out.elementType = static_cast<long>(in.element_type);
  if (in.axes.empty() || in.axes.size() > 4) {
    throw std::runtime_error("a tensor has one to four axes");
  }
  for (const auto& axis : in.axes) {
    auto& item = append_asn<ISAC_Axis_t>(out.axes);
    item.kind  = static_cast<long>(axis.kind);
    item.size  = axis.size;
    set_real(item.start, axis.start);
    set_real(item.step, axis.step);
  }
  out.unit = static_cast<long>(in.unit);
  set_real(out.scale, in.scale);
  set_octets(out.data, in.data);
}

isac_tensor read(const ISAC_Tensor_t& in)
{
  isac_tensor out;
  out.element_type = get_enum(in.elementType, e3ap_element_type::complex_fp32, "element type");
  if (in.axes.list.count < 1 || in.axes.list.count > 4) {
    throw std::runtime_error("a tensor has one to four axes");
  }
  for (int i = 0; i != in.axes.list.count; ++i) {
    const auto& item = present(in.axes.list.array[i], "axis");
    isac_axis   axis;
    axis.kind  = get_enum(item.kind, isac_axis_kind::angle, "axis kind");
    axis.size  = static_cast<uint32_t>(read_ranged(item.size, 1, 1048576, "axis size"));
    axis.start = get_real(item.start);
    axis.step  = get_real(item.step);
    out.axes.push_back(axis);
  }
  out.unit  = get_enum(in.unit, isac_unit::channel_power, "unit");
  out.scale = get_real(in.scale);
  out.data  = read_bytes(in.data, e3ap_maximum_payload_bytes);
  return out;
}

// --- Header and its parts ---

void fill(ISAC_ProductHeader_t& out, const isac_product_header& in)
{
  out.cell = in.cell;
  set_u64(out.sourceSequence, in.source_sequence);
  set_u64(out.dropped, in.dropped);
  set_u64(out.monotonicNs, in.monotonic_ns);
  if (in.carrier_frequency_hz) {
    out.carrierFrequencyHz = make_asn<OCTET_STRING_t>();
    set_u64(*out.carrierFrequencyHz, *in.carrier_frequency_hz);
  }
  out.bandwidthHz               = in.bandwidth_hz;
  out.subcarrierSpacingHz       = in.subcarrier_spacing_hz;
  out.resource                  = make_asn<ISAC_Resource_t>();
  out.resource->firstSymbol     = in.resource.first_symbol;
  out.resource->nofSymbols      = in.resource.nof_symbols;
  out.resource->firstSubcarrier = in.resource.first_subcarrier;
  out.resource->subcarrierStep  = in.resource.subcarrier_step;
  out.resource->nofSubcarriers  = in.resource.nof_subcarriers;
  out.calibration               = make_asn<ISAC_Calibration_t>();
  out.calibration->state        = static_cast<long>(in.calibration.state);
  set_real(out.calibration->fullScaleDbm, in.calibration.full_scale_dbm);
  out.arrayGeneration = in.array_generation;
}

isac_product_header read(const ISAC_ProductHeader_t& in)
{
  isac_product_header out;
  out.cell            = static_cast<uint16_t>(read_ranged(in.cell, 0, 65535, "cell"));
  out.source_sequence = read_u64(in.sourceSequence);
  out.dropped         = read_u64(in.dropped);
  out.monotonic_ns    = read_u64(in.monotonicNs);
  if (in.carrierFrequencyHz != nullptr) {
    out.carrier_frequency_hz = read_u64(*in.carrierFrequencyHz);
  }
  out.bandwidth_hz          = static_cast<uint32_t>(read_ranged(in.bandwidthHz, 1, 4294967295U, "bandwidth"));
  out.subcarrier_spacing_hz = static_cast<uint32_t>(read_ranged(in.subcarrierSpacingHz, 1, 4294967295U, "spacing"));
  const auto& resource      = present(in.resource, "resource");
  out.resource.first_symbol = static_cast<uint16_t>(read_ranged(resource.firstSymbol, 0, 255, "first symbol"));
  out.resource.nof_symbols  = static_cast<uint16_t>(read_ranged(resource.nofSymbols, 1, 256, "symbols"));
  out.resource.first_subcarrier =
      static_cast<uint16_t>(read_ranged(resource.firstSubcarrier, 0, 65535, "first subcarrier"));
  out.resource.subcarrier_step   = static_cast<uint16_t>(read_ranged(resource.subcarrierStep, 1, 4096, "step"));
  out.resource.nof_subcarriers   = static_cast<uint16_t>(read_ranged(resource.nofSubcarriers, 1, 65535, "subcarriers"));
  const auto& calibration        = present(in.calibration, "calibration");
  out.calibration.state          = get_enum(calibration.state, isac_calibration_state::absolute, "calibration");
  out.calibration.full_scale_dbm = get_real(calibration.fullScaleDbm);
  out.array_generation = static_cast<uint32_t>(read_ranged(in.arrayGeneration, 0, 4294967295U, "array generation"));
  return out;
}

void fill(ISAC_Sounding_t& out, const isac_sounding& in)
{
  out.signal = static_cast<long>(in.signal);
  set_long(out.ue, in.ue);
  set_long(out.resourceIdentifier, in.resource_identifier);
  out.nofTransmitPorts = in.nof_transmit_ports;
  set_real(out.noiseVariance, in.noise_variance);
  set_real(out.referencePowerDb, in.reference_power_db);
  set_real(out.receivedPowerDb, in.received_power_db);
  set_real(out.measuredDelayNs, in.measured_delay_ns);
  set_real(out.removedDelayNs, in.removed_delay_ns);
  set_real(out.frequencyOffsetHz, in.frequency_offset_hz);
}

isac_sounding read(const ISAC_Sounding_t& in)
{
  isac_sounding out;
  out.signal              = get_enum(in.signal, isac_sounding_signal::demodulation_reference, "sounding signal");
  out.ue                  = get_long<uint16_t>(in.ue, 0, 65535, "UE");
  out.resource_identifier = get_long<uint16_t>(in.resourceIdentifier, 0, 65535, "resource");
  out.nof_transmit_ports  = static_cast<uint8_t>(read_ranged(in.nofTransmitPorts, 1, 64, "transmit ports"));
  out.noise_variance      = get_real(in.noiseVariance);
  out.reference_power_db  = get_real(in.referencePowerDb);
  out.received_power_db   = get_real(in.receivedPowerDb);
  out.measured_delay_ns   = get_real(in.measuredDelayNs);
  out.removed_delay_ns    = get_real(in.removedDelayNs);
  out.frequency_offset_hz = get_real(in.frequencyOffsetHz);
  return out;
}

// --- Tasks ---

void fill(ISAC_SensingSchedule_t& out, const isac_sensing_schedule& in)
{
  out.periodSlots   = in.period_slots;
  out.offsetSlots   = in.offset_slots;
  out.durationSlots = in.duration_slots;
  out.quietness     = static_cast<long>(in.quietness);
}

isac_sensing_schedule read(const ISAC_SensingSchedule_t& in)
{
  isac_sensing_schedule out;
  out.period_slots   = static_cast<uint16_t>(read_ranged(in.periodSlots, 0, 10240, "period"));
  out.offset_slots   = static_cast<uint16_t>(read_ranged(in.offsetSlots, 0, 10239, "offset"));
  out.duration_slots = static_cast<uint16_t>(read_ranged(in.durationSlots, 1, 10240, "duration"));
  out.quietness      = get_enum(in.quietness, isac_quietness::radio_silence, "quietness");
  return out;
}

template <typename List>
void fill_ranges(List& out, const std::vector<isac_prb_range>& in)
{
  if (in.size() > 16) {
    throw std::runtime_error("more than 16 resource block ranges");
  }
  for (const auto& range : in) {
    auto& item    = append_asn<ISAC_PrbRange_t>(out);
    item.firstPrb = range.first_prb;
    item.nofPrbs  = range.nof_prbs;
  }
}

template <typename List>
std::vector<isac_prb_range> read_ranges(const List& in)
{
  std::vector<isac_prb_range> out;
  if (in.list.count > 16) {
    throw std::runtime_error("more than 16 resource block ranges");
  }
  for (int i = 0; i != in.list.count; ++i) {
    const auto& item = present(in.list.array[i], "resource block range");
    out.push_back({static_cast<uint16_t>(read_ranged(item.firstPrb, 0, 274, "first resource block")),
                   static_cast<uint16_t>(read_ranged(item.nofPrbs, 1, 275, "resource blocks"))});
  }
  return out;
}

// --- Products ---

void fill(ISAC_GridProduct_t& out, const isac_grid_product& in)
{
  fill(*(out.header = make_asn<ISAC_ProductHeader_t>()), in.header);
  out.nofReceivePorts = in.nof_receive_ports;
  if (in.expected_use) {
    auto& use             = *(out.expectedUse = make_asn<ISAC_ExpectedUse_t>());
    use.nofSymbols        = in.expected_use->nof_symbols;
    use.nofResourceBlocks = in.expected_use->nof_resource_blocks;
    set_octets(use.use, in.expected_use->use);
    use.complete = in.expected_use->complete ? 1 : 0;
  }
  fill(*(out.tensor = make_asn<ISAC_Tensor_t>()), in.tensor);
}

isac_grid_product read(const ISAC_GridProduct_t& in)
{
  isac_grid_product out;
  out.header            = read(present(in.header, "header"));
  out.nof_receive_ports = static_cast<uint16_t>(read_ranged(in.nofReceivePorts, 1, 256, "receive ports"));
  if (in.expectedUse != nullptr) {
    isac_expected_use use;
    use.nof_symbols         = static_cast<uint8_t>(read_ranged(in.expectedUse->nofSymbols, 1, 14, "symbols"));
    use.nof_resource_blocks = static_cast<uint16_t>(read_ranged(in.expectedUse->nofResourceBlocks, 1, 275, "blocks"));
    use.use                 = read_bytes(in.expectedUse->use, 4096);
    use.complete            = in.expectedUse->complete != 0;
    if (use.use.size() != static_cast<std::size_t>(use.nof_symbols) * use.nof_resource_blocks) {
      throw std::runtime_error("the expected use does not match its dimensions");
    }
    out.expected_use = std::move(use);
  }
  out.tensor = read(present(in.tensor, "tensor"));
  return out;
}

void fill(ISAC_ChannelProduct_t& out, const isac_channel_product& in)
{
  fill(*(out.header = make_asn<ISAC_ProductHeader_t>()), in.header);
  fill(*(out.sounding = make_asn<ISAC_Sounding_t>()), in.sounding);
  fill(*(out.tensor = make_asn<ISAC_Tensor_t>()), in.tensor);
}

isac_channel_product read(const ISAC_ChannelProduct_t& in)
{
  isac_channel_product out;
  out.header   = read(present(in.header, "header"));
  out.sounding = read(present(in.sounding, "sounding"));
  out.tensor   = read(present(in.tensor, "tensor"));
  return out;
}

void fill(ISAC_MapProduct_t& out, const isac_map_product& in)
{
  fill(*(out.header = make_asn<ISAC_ProductHeader_t>()), in.header);
  fill(*(out.sounding = make_asn<ISAC_Sounding_t>()), in.sounding);
  out.nofObservations = in.nof_observations;
  set_real(out.observationInterval, in.observation_interval);
  fill(*(out.tensor = make_asn<ISAC_Tensor_t>()), in.tensor);
}

isac_map_product read(const ISAC_MapProduct_t& in)
{
  isac_map_product out;
  out.header               = read(present(in.header, "header"));
  out.sounding             = read(present(in.sounding, "sounding"));
  out.nof_observations     = static_cast<uint16_t>(read_ranged(in.nofObservations, 1, 65535, "observations"));
  out.observation_interval = get_real(in.observationInterval);
  out.tensor               = read(present(in.tensor, "tensor"));
  return out;
}

void fill(ISAC_DetectionList_t& out, const isac_detection_list& in)
{
  fill(*(out.header = make_asn<ISAC_ProductHeader_t>()), in.header);
  out.source = static_cast<long>(in.source);
  set_real(out.thresholdDb, in.threshold_db);
  if (in.detections.size() > 64) {
    throw std::runtime_error("more than 64 detections");
  }
  for (const auto& detection : in.detections) {
    auto& item = append_asn<ISAC_Detection_t>(out.detections);
    item.kind  = static_cast<long>(detection.kind);
    set_real(item.delayNs, detection.delay_ns);
    set_real(item.rangeM, detection.range_m);
    set_real(item.dopplerHz, detection.doppler_hz);
    set_real(item.velocityMps, detection.velocity_mps);
    set_real(item.azimuthDeg, detection.azimuth_deg);
    set_real(item.frequencyOffsetHz, detection.frequency_offset_hz);
    set_real(item.occupiedBandwidthHz, detection.occupied_bandwidth_hz);
    item.powerDb = finite(detection.power_db);
    set_real(item.snrDb, detection.snr_db);
    item.confidence = detection.confidence;
    set_long(item.ue, detection.ue);
  }
}

isac_detection_list read(const ISAC_DetectionList_t& in)
{
  isac_detection_list out;
  out.header       = read(present(in.header, "header"));
  out.source       = get_enum(in.source, isac_detection_source::application, "detection source");
  out.threshold_db = get_real(in.thresholdDb);
  if (in.detections.list.count > 64) {
    throw std::runtime_error("more than 64 detections");
  }
  for (int i = 0; i != in.detections.list.count; ++i) {
    const auto&    item = present(in.detections.list.array[i], "detection");
    isac_detection detection;
    detection.kind                  = get_enum(item.kind, isac_detection_kind::emitter, "detection kind");
    detection.delay_ns              = get_real(item.delayNs);
    detection.range_m               = get_real(item.rangeM);
    detection.doppler_hz            = get_real(item.dopplerHz);
    detection.velocity_mps          = get_real(item.velocityMps);
    detection.azimuth_deg           = get_real(item.azimuthDeg);
    detection.frequency_offset_hz   = get_real(item.frequencyOffsetHz);
    detection.occupied_bandwidth_hz = get_real(item.occupiedBandwidthHz);
    detection.power_db              = finite(item.powerDb);
    detection.snr_db                = get_real(item.snrDb);
    detection.confidence            = static_cast<uint8_t>(read_ranged(item.confidence, 0, 100, "confidence"));
    detection.ue                    = get_long<uint16_t>(item.ue, 0, 65535, "UE");
    out.detections.push_back(detection);
  }
  return out;
}

void fill(ISAC_TaskState_t& out, const isac_task_state& in)
{
  out.cell = in.cell;
  set_u64(out.dropped, in.dropped);
  set_u64(out.monotonicNs, in.monotonic_ns);
  set_u64(out.generation, in.generation);
  if (in.sensing_schedule) {
    fill(*(out.sensingSchedule = make_asn<ISAC_SensingSchedule_t>()), *in.sensing_schedule);
  }
  if (in.schedule_origin) {
    out.scheduleOrigin  = make_asn<long>();
    *out.scheduleOrigin = static_cast<long>(*in.schedule_origin);
  }
  if (in.quiet_windows.size() > 64) {
    throw std::runtime_error("more than 64 quiet windows");
  }
  for (const auto& window : in.quiet_windows) {
    auto& item  = append_asn<ISAC_QuietWindowState_t>(out.quietWindows);
    item.origin = static_cast<long>(window.origin);
    set_long(item.dAppIdentifier, window.dapp_identifier);
    if (window.prb_ranges.empty()) {
      throw std::runtime_error("a quiet window without resource blocks");
    }
    fill_ranges(item.prbRanges, window.prb_ranges);
    item.quietness = static_cast<long>(window.quietness);
    set_long(item.startFrame, window.start_frame);
    set_long(item.startSlot, window.start_slot);
    set_long(item.durationSlots, window.duration_slots);
    set_long(item.remainingSlots, window.remaining_slots);
    set_long(item.repeatPeriodSlots, window.repeat_period_slots);
    set_long(item.repeatCount, window.repeat_count);
  }
  out.mutedPermille = in.muted_permille;
}

isac_task_state read(const ISAC_TaskState_t& in)
{
  isac_task_state out;
  out.cell         = static_cast<uint16_t>(read_ranged(in.cell, 0, 65535, "cell"));
  out.dropped      = read_u64(in.dropped);
  out.monotonic_ns = read_u64(in.monotonicNs);
  out.generation   = read_u64(in.generation);
  if (in.sensingSchedule != nullptr) {
    out.sensing_schedule = read(*in.sensingSchedule);
  }
  if (in.scheduleOrigin != nullptr) {
    out.schedule_origin = get_enum(*in.scheduleOrigin, isac_task_origin::host_application, "origin");
  }
  if (in.quietWindows.list.count > 64) {
    throw std::runtime_error("more than 64 quiet windows");
  }
  for (int i = 0; i != in.quietWindows.list.count; ++i) {
    const auto&             item = present(in.quietWindows.list.array[i], "quiet window");
    isac_quiet_window_state window;
    window.origin              = get_enum(item.origin, isac_task_origin::host_application, "origin");
    window.dapp_identifier     = get_long<uint16_t>(item.dAppIdentifier, 0, 65535, "dApp");
    window.prb_ranges          = read_ranges(item.prbRanges);
    window.quietness           = get_enum(item.quietness, isac_quietness::radio_silence, "quietness");
    window.start_frame         = get_long<uint16_t>(item.startFrame, 0, 1023, "frame");
    window.start_slot          = get_long<uint16_t>(item.startSlot, 0, 639, "slot");
    window.duration_slots      = get_long<uint32_t>(item.durationSlots, 1, 1048575, "duration");
    window.remaining_slots     = get_long<uint32_t>(item.remainingSlots, 0, 1048575, "remaining slots");
    window.repeat_period_slots = get_long<uint16_t>(item.repeatPeriodSlots, 1, 65535, "repeat period");
    window.repeat_count        = get_long<uint16_t>(item.repeatCount, 1, 65535, "repeat count");
    out.quiet_windows.push_back(std::move(window));
  }
  out.muted_permille = static_cast<uint16_t>(read_ranged(in.mutedPermille, 0, 1000, "muted share"));
  return out;
}

void fill(ISAC_Array_t& out, const isac_array& in)
{
  out.generation = in.generation;
  out.layout     = static_cast<long>(in.layout);
  set_real(out.elementSpacingWavelengths, in.element_spacing_wavelengths);
  if (in.ports.empty() || in.ports.size() > 256) {
    throw std::runtime_error("an array has 1 to 256 ports");
  }
  for (const auto& port : in.ports) {
    auto& item = append_asn<ISAC_ArrayPort_t>(out.ports);
    item.port  = port.port;
    if (port.position) {
      item.position    = make_asn<ISAC_Position_t>();
      item.position->x = finite(port.position->x);
      item.position->y = finite(port.position->y);
      item.position->z = finite(port.position->z);
    }
    item.polarisation = static_cast<long>(port.polarisation);
    item.calibration  = static_cast<long>(port.calibration);
  }
}

isac_array read(const ISAC_Array_t& in)
{
  isac_array out;
  out.generation = static_cast<uint32_t>(read_ranged(in.generation, 0, 4294967295U, "array generation"));
  out.layout     = get_enum(in.layout, isac_array_layout::arbitrary, "array layout");
  out.element_spacing_wavelengths = get_real(in.elementSpacingWavelengths);
  if (in.ports.list.count < 1 || in.ports.list.count > 256) {
    throw std::runtime_error("an array has 1 to 256 ports");
  }
  for (int i = 0; i != in.ports.list.count; ++i) {
    const auto&     item = present(in.ports.list.array[i], "array port");
    isac_array_port port;
    port.port = static_cast<uint8_t>(read_ranged(item.port, 0, 255, "port"));
    if (item.position != nullptr) {
      port.position = isac_position{finite(item.position->x), finite(item.position->y), finite(item.position->z)};
    }
    port.polarisation = get_enum(item.polarisation, isac_polarisation::orthogonal_second, "polarisation");
    port.calibration  = get_enum(item.calibration, isac_calibration_state::absolute, "port calibration");
    out.ports.push_back(port);
  }
  return out;
}

} // namespace

codec_result<std::vector<uint8_t>> isac_codec::encode(const isac_indication& indication) noexcept
{
  return encode_with<ISAC_IndicationData_t>(
      asn_DEF_ISAC_IndicationData, maximum_indication_bytes, [&](ISAC_IndicationData_t& value) {
        auto& product = *(value.product = make_asn<ISAC_Product_t>());
        switch (indication.kind) {
          case isac_product_kind::iq_grid:
            product.present = ISAC_Product_PR_iqGrid;
            fill(*(product.choice.iqGrid = make_asn<ISAC_GridProduct_t>()),
                 std::get<isac_grid_product>(indication.product));
            break;
          case isac_product_kind::power_spectrum:
            product.present = ISAC_Product_PR_powerSpectrum;
            fill(*(product.choice.powerSpectrum = make_asn<ISAC_GridProduct_t>()),
                 std::get<isac_grid_product>(indication.product));
            break;
          case isac_product_kind::channel_frequency_response:
            product.present = ISAC_Product_PR_channelFrequencyResponse;
            fill(*(product.choice.channelFrequencyResponse = make_asn<ISAC_ChannelProduct_t>()),
                 std::get<isac_channel_product>(indication.product));
            break;
          case isac_product_kind::channel_impulse_response:
            product.present = ISAC_Product_PR_channelImpulseResponse;
            fill(*(product.choice.channelImpulseResponse = make_asn<ISAC_ChannelProduct_t>()),
                 std::get<isac_channel_product>(indication.product));
            break;
          case isac_product_kind::delay_doppler_map:
            product.present = ISAC_Product_PR_delayDopplerMap;
            fill(*(product.choice.delayDopplerMap = make_asn<ISAC_MapProduct_t>()),
                 std::get<isac_map_product>(indication.product));
            break;
          case isac_product_kind::angle_spectrum:
            product.present = ISAC_Product_PR_angleSpectrum;
            fill(*(product.choice.angleSpectrum = make_asn<ISAC_MapProduct_t>()),
                 std::get<isac_map_product>(indication.product));
            break;
          case isac_product_kind::detections:
            product.present = ISAC_Product_PR_detections;
            fill(*(product.choice.detections = make_asn<ISAC_DetectionList_t>()),
                 std::get<isac_detection_list>(indication.product));
            break;
          case isac_product_kind::sensing_tasks:
            product.present = ISAC_Product_PR_sensingTasks;
            fill(*(product.choice.sensingTasks = make_asn<ISAC_TaskState_t>()),
                 std::get<isac_task_state>(indication.product));
            break;
        }
      });
}

codec_result<isac_indication> isac_codec::decode_indication(span<const uint8_t> bytes) noexcept
{
  return decode_with<isac_indication, ISAC_IndicationData_t>(
      asn_DEF_ISAC_IndicationData,
      bytes,
      maximum_indication_bytes,
      "ISAC-IndicationData",
      [](const ISAC_IndicationData_t& value) {
        const auto&     product = present(value.product, "product");
        isac_indication out;
        switch (product.present) {
          case ISAC_Product_PR_iqGrid:
            out.kind    = isac_product_kind::iq_grid;
            out.product = read(present(product.choice.iqGrid, "product"));
            break;
          case ISAC_Product_PR_powerSpectrum:
            out.kind    = isac_product_kind::power_spectrum;
            out.product = read(present(product.choice.powerSpectrum, "product"));
            break;
          case ISAC_Product_PR_channelFrequencyResponse:
            out.kind    = isac_product_kind::channel_frequency_response;
            out.product = read(present(product.choice.channelFrequencyResponse, "product"));
            break;
          case ISAC_Product_PR_channelImpulseResponse:
            out.kind    = isac_product_kind::channel_impulse_response;
            out.product = read(present(product.choice.channelImpulseResponse, "product"));
            break;
          case ISAC_Product_PR_delayDopplerMap:
            out.kind    = isac_product_kind::delay_doppler_map;
            out.product = read(present(product.choice.delayDopplerMap, "product"));
            break;
          case ISAC_Product_PR_angleSpectrum:
            out.kind    = isac_product_kind::angle_spectrum;
            out.product = read(present(product.choice.angleSpectrum, "product"));
            break;
          case ISAC_Product_PR_detections:
            out.kind    = isac_product_kind::detections;
            out.product = read(present(product.choice.detections, "product"));
            break;
          case ISAC_Product_PR_sensingTasks:
            out.kind    = isac_product_kind::sensing_tasks;
            out.product = read(present(product.choice.sensingTasks, "product"));
            break;
          default:
            throw std::runtime_error("unknown product");
        }
        return out;
      });
}

codec_result<std::vector<uint8_t>> isac_codec::encode(const isac_subscription_data& data) noexcept
{
  return encode_with<ISAC_SubscriptionData_t>(
      asn_DEF_ISAC_SubscriptionData, maximum_small_bytes, [&](ISAC_SubscriptionData_t& value) {
        if (data.configs.size() > 32) {
          throw std::runtime_error("more than 32 product configurations");
        }
        for (const auto& config : data.configs) {
          auto& item       = append_asn<ISAC_ProductConfig_t>(value.configs);
          item.telemetryId = config.telemetry_id;
          set_long(item.cell, config.cell);
          if (config.sample_every_n != 1) {
            set_long(item.sampleEveryN, std::optional<uint16_t>(config.sample_every_n));
          }
          if (config.drop_policy != isac_drop_policy::coalesce_latest) {
            set_long(item.dropPolicy, std::optional<long>(static_cast<long>(config.drop_policy)));
          }
          set_long(item.minimumIntervalUs, config.minimum_interval_us);
          if (!config.ue_filter.empty()) {
            if (config.ue_filter.size() > 32) {
              throw std::runtime_error("more than 32 UEs in a filter");
            }
            item.ueFilter = make_asn<ISAC_ProductConfig::ISAC_ProductConfig__ueFilter>();
            for (const uint16_t ue : config.ue_filter) {
              append_asn<long>(*item.ueFilter) = ue;
            }
          }
          if (config.frequency_resolution) {
            set_long(item.frequencyResolution, std::optional<long>(static_cast<long>(*config.frequency_resolution)));
          }
          set_long(item.nofDelayBins, config.nof_delay_bins);
          set_long(item.nofDopplerBins, config.nof_doppler_bins);
          set_long(item.nofAngleBins, config.nof_angle_bins);
          set_real(item.thresholdDb, config.threshold_db);
          if (config.detection_source) {
            set_long(item.detectionSource, std::optional<long>(static_cast<long>(*config.detection_source)));
          }
        }
      });
}

codec_result<isac_subscription_data> isac_codec::decode_subscription(span<const uint8_t> bytes) noexcept
{
  return decode_with<isac_subscription_data, ISAC_SubscriptionData_t>(
      asn_DEF_ISAC_SubscriptionData,
      bytes,
      maximum_small_bytes,
      "ISAC-SubscriptionData",
      [](const ISAC_SubscriptionData_t& value) {
        isac_subscription_data out;
        if (value.configs.list.count > 32) {
          throw std::runtime_error("more than 32 product configurations");
        }
        for (int i = 0; i != value.configs.list.count; ++i) {
          const auto&         item = present(value.configs.list.array[i], "product configuration");
          isac_product_config config;
          config.telemetry_id   = static_cast<uint16_t>(read_ranged(item.telemetryId, 1, 65535, "telemetry"));
          config.cell           = get_long<uint16_t>(item.cell, 0, 65535, "cell");
          config.sample_every_n = get_long<uint16_t>(item.sampleEveryN, 1, 65535, "sampling").value_or(1);
          if (item.dropPolicy != nullptr) {
            config.drop_policy = get_enum(*item.dropPolicy, isac_drop_policy::coalesce_latest, "drop policy");
          }
          config.minimum_interval_us = get_long<uint32_t>(item.minimumIntervalUs, 0, 60000000, "interval");
          if (item.ueFilter != nullptr) {
            if (item.ueFilter->list.count < 1 || item.ueFilter->list.count > 32) {
              throw std::runtime_error("a UE filter has 1 to 32 entries");
            }
            for (int j = 0; j != item.ueFilter->list.count; ++j) {
              config.ue_filter.push_back(
                  static_cast<uint16_t>(read_ranged(present(item.ueFilter->list.array[j], "UE"), 0, 65535, "UE")));
            }
          }
          if (item.frequencyResolution != nullptr) {
            config.frequency_resolution =
                get_enum(*item.frequencyResolution, isac_frequency_resolution::resource_block, "resolution");
          }
          config.nof_delay_bins   = get_long<uint16_t>(item.nofDelayBins, 1, 4096, "delay bins");
          config.nof_doppler_bins = get_long<uint16_t>(item.nofDopplerBins, 2, 256, "Doppler bins");
          config.nof_angle_bins   = get_long<uint16_t>(item.nofAngleBins, 2, 1024, "angle bins");
          config.threshold_db     = get_real(item.thresholdDb);
          if (item.detectionSource != nullptr) {
            config.detection_source =
                get_enum(*item.detectionSource, isac_detection_source::application, "detection source");
          }
          out.configs.push_back(std::move(config));
        }
        return out;
      });
}

codec_result<std::vector<uint8_t>> isac_codec::encode(const isac_task_request& request) noexcept
{
  return encode_with<ISAC_TaskRequest_t>(asn_DEF_ISAC_TaskRequest, maximum_small_bytes, [&](ISAC_TaskRequest_t& value) {
    set_long(value.cell, request.cell);
    auto& task = *(value.task = make_asn<ISAC_Task_t>());
    if (const auto* schedule = std::get_if<isac_sensing_schedule>(&request.task)) {
      task.present = ISAC_Task_PR_sensingSchedule;
      fill(*(task.choice.sensingSchedule = make_asn<ISAC_SensingSchedule_t>()), *schedule);
    } else if (const auto* window = std::get_if<isac_quiet_window>(&request.task)) {
      task.present = ISAC_Task_PR_quietWindow;
      auto& item   = *(task.choice.quietWindow = make_asn<ISAC_QuietWindow_t>());
      fill_ranges(item.prbRanges, window->prb_ranges);
      item.quietness = static_cast<long>(window->quietness);
    } else {
      const auto& sounding = std::get<isac_sounding_request>(request.task);
      task.present         = ISAC_Task_PR_soundingRequest;
      auto& item           = *(task.choice.soundingRequest = make_asn<ISAC_SoundingRequest_t>());
      item.signal          = static_cast<long>(sounding.signal);
      item.ue              = sounding.ue;
      item.nofOccasions    = sounding.nof_occasions;
      item.periodSlots     = sounding.period_slots;
    }
  });
}

codec_result<isac_task_request> isac_codec::decode_task(span<const uint8_t> bytes) noexcept
{
  return decode_with<isac_task_request, ISAC_TaskRequest_t>(
      asn_DEF_ISAC_TaskRequest, bytes, maximum_small_bytes, "ISAC-TaskRequest", [](const ISAC_TaskRequest_t& value) {
        isac_task_request out;
        out.cell         = get_long<uint16_t>(value.cell, 0, 65535, "cell");
        const auto& task = present(value.task, "task");
        switch (task.present) {
          case ISAC_Task_PR_sensingSchedule:
            out.task = read(present(task.choice.sensingSchedule, "task"));
            break;
          case ISAC_Task_PR_quietWindow: {
            const auto&       item = present(task.choice.quietWindow, "task");
            isac_quiet_window window;
            window.prb_ranges = read_ranges(item.prbRanges);
            window.quietness  = get_enum(item.quietness, isac_quietness::radio_silence, "quietness");
            out.task          = std::move(window);
            break;
          }
          case ISAC_Task_PR_soundingRequest: {
            const auto&           item = present(task.choice.soundingRequest, "task");
            isac_sounding_request sounding;
            sounding.signal = get_enum(item.signal, isac_sounding_signal::demodulation_reference, "sounding signal");
            sounding.ue     = static_cast<uint16_t>(read_ranged(item.ue, 0, 65535, "UE"));
            sounding.nof_occasions = static_cast<uint16_t>(read_ranged(item.nofOccasions, 1, 1024, "occasions"));
            sounding.period_slots  = static_cast<uint16_t>(read_ranged(item.periodSlots, 1, 10240, "period"));
            out.task               = sounding;
            break;
          }
          default:
            throw std::runtime_error("unknown task");
        }
        return out;
      });
}

codec_result<std::vector<uint8_t>> isac_codec::encode(const isac_task_outcome& outcome) noexcept
{
  return encode_with<ISAC_TaskOutcome_t>(asn_DEF_ISAC_TaskOutcome, maximum_small_bytes, [&](ISAC_TaskOutcome_t& value) {
    value.result = static_cast<long>(outcome.result);
    set_long(value.mutedPrbs, outcome.muted_prbs);
    set_long(value.mutedPermille, outcome.muted_permille);
    set_long(value.budgetPermille, outcome.budget_permille);
  });
}

codec_result<isac_task_outcome> isac_codec::decode_outcome(span<const uint8_t> bytes) noexcept
{
  return decode_with<isac_task_outcome, ISAC_TaskOutcome_t>(
      asn_DEF_ISAC_TaskOutcome, bytes, maximum_small_bytes, "ISAC-TaskOutcome", [](const ISAC_TaskOutcome_t& value) {
        isac_task_outcome out;
        out.result          = get_enum(value.result, isac_task_result::not_applied, "task result");
        out.muted_prbs      = get_long<uint16_t>(value.mutedPrbs, 0, 275, "muted resource blocks");
        out.muted_permille  = get_long<uint16_t>(value.mutedPermille, 0, 1000, "muted share");
        out.budget_permille = get_long<uint16_t>(value.budgetPermille, 0, 1000, "budget");
        return out;
      });
}

codec_result<std::vector<uint8_t>> isac_codec::encode(const isac_function_data& data) noexcept
{
  return encode_with<ISAC_RanFunctionData_t>(
      asn_DEF_ISAC_RanFunctionData, maximum_small_bytes, [&](ISAC_RanFunctionData_t& value) {
        for (const auto& product : data.products) {
          auto& item       = append_asn<ISAC_ProductDescriptor_t>(value.products);
          item.telemetryId = product.telemetry_id;
          item.kind        = static_cast<long>(product.kind);
          set_octets(item.name, product.name);
          if (product.element_type) {
            set_long(item.elementType, std::optional<long>(static_cast<long>(*product.element_type)));
          }
          set_long(item.minimumIntervalUs, product.minimum_interval_us);
          set_long(item.hardFloorIntervalUs, product.hard_floor_interval_us);
          item.maximumTensorBytes = product.maximum_tensor_bytes;
          item.byReference        = product.by_reference ? 1 : 0;
          item.slotAligned        = product.slot_aligned ? 1 : 0;
          set_long(item.maximumDelayBins, product.maximum_delay_bins);
          set_long(item.maximumDopplerBins, product.maximum_doppler_bins);
          set_long(item.maximumAngleBins, product.maximum_angle_bins);
        }
        for (const auto& task : data.tasks) {
          auto& item     = append_asn<ISAC_TaskDescriptor_t>(value.tasks);
          item.controlId = task.control_id;
          item.kind      = static_cast<long>(task.kind);
          set_octets(item.name, task.name);
          item.slotTargeted = task.slot_targeted ? 1 : 0;
          for (const auto level : task.quietness) {
            append_asn<long>(item.quietness) = static_cast<long>(level);
          }
        }
        for (const auto& cell : data.cells) {
          auto& item = append_asn<ISAC_CellContext_t>(value.cells);
          item.cell  = cell.cell;
          set_long(item.physicalCellId, cell.physical_cell_id);
          if (cell.carrier_frequency_hz) {
            item.carrierFrequencyHz = make_asn<OCTET_STRING_t>();
            set_u64(*item.carrierFrequencyHz, *cell.carrier_frequency_hz);
          }
          set_long(item.bandwidthHz, cell.bandwidth_hz);
          set_long(item.subcarrierSpacingHz, cell.subcarrier_spacing_hz);
          set_long(item.nofResourceBlocks, cell.nof_resource_blocks);
          fill(*(item.array = make_asn<ISAC_Array_t>()), cell.array);
          set_long(item.minimumLeadSlots, cell.minimum_lead_slots);
          if (cell.budget) {
            auto& budget                   = *(item.budget = make_asn<ISAC_TaskBudget_t>());
            budget.windowSlots             = cell.budget->window_slots;
            budget.maximumMutedPermille    = cell.budget->maximum_muted_permille;
            budget.maximumQuietPrbsPerSlot = cell.budget->maximum_quiet_prbs_per_slot;
          }
        }
        value.maximumSubscriptions = data.maximum_subscriptions;
      });
}

codec_result<isac_function_data> isac_codec::decode_function(span<const uint8_t> bytes) noexcept
{
  return decode_with<isac_function_data, ISAC_RanFunctionData_t>(
      asn_DEF_ISAC_RanFunctionData,
      bytes,
      maximum_small_bytes,
      "ISAC-RanFunctionData",
      [](const ISAC_RanFunctionData_t& value) {
        isac_function_data out;
        for (int i = 0; i != value.products.list.count; ++i) {
          const auto&             item = present(value.products.list.array[i], "product descriptor");
          isac_product_descriptor product;
          product.telemetry_id = static_cast<uint16_t>(read_ranged(item.telemetryId, 1, 65535, "telemetry"));
          product.kind         = get_enum(item.kind, isac_product_kind::sensing_tasks, "product kind");
          product.name         = read_string(item.name, 64);
          if (item.elementType != nullptr) {
            product.element_type = get_enum(*item.elementType, e3ap_element_type::complex_fp32, "element type");
          }
          product.minimum_interval_us    = get_long<uint32_t>(item.minimumIntervalUs, 0, 60000000, "interval");
          product.hard_floor_interval_us = get_long<uint32_t>(item.hardFloorIntervalUs, 0, 60000000, "floor");
          product.maximum_tensor_bytes =
              static_cast<uint32_t>(read_ranged(item.maximumTensorBytes, 0, e3ap_maximum_payload_bytes, "tensor"));
          product.by_reference         = item.byReference != 0;
          product.slot_aligned         = item.slotAligned != 0;
          product.maximum_delay_bins   = get_long<uint16_t>(item.maximumDelayBins, 1, 4096, "delay bins");
          product.maximum_doppler_bins = get_long<uint16_t>(item.maximumDopplerBins, 2, 256, "Doppler bins");
          product.maximum_angle_bins   = get_long<uint16_t>(item.maximumAngleBins, 2, 1024, "angle bins");
          out.products.push_back(std::move(product));
        }
        for (int i = 0; i != value.tasks.list.count; ++i) {
          const auto&          item = present(value.tasks.list.array[i], "task descriptor");
          isac_task_descriptor task;
          task.control_id    = static_cast<uint16_t>(read_ranged(item.controlId, 1, 65535, "control"));
          task.kind          = get_enum(item.kind, isac_task_kind::sounding_request, "task kind");
          task.name          = read_string(item.name, 64);
          task.slot_targeted = item.slotTargeted != 0;
          for (int j = 0; j != item.quietness.list.count; ++j) {
            task.quietness.push_back(
                get_enum(present(item.quietness.list.array[j], "quietness"), isac_quietness::radio_silence, "level"));
          }
          out.tasks.push_back(std::move(task));
        }
        for (int i = 0; i != value.cells.list.count; ++i) {
          const auto&       item = present(value.cells.list.array[i], "cell");
          isac_cell_context cell;
          cell.cell             = static_cast<uint16_t>(read_ranged(item.cell, 0, 65535, "cell"));
          cell.physical_cell_id = get_long<uint16_t>(item.physicalCellId, 0, 1007, "PCI");
          if (item.carrierFrequencyHz != nullptr) {
            cell.carrier_frequency_hz = read_u64(*item.carrierFrequencyHz);
          }
          cell.bandwidth_hz          = get_long<uint32_t>(item.bandwidthHz, 1, 4294967295U, "bandwidth");
          cell.subcarrier_spacing_hz = get_long<uint32_t>(item.subcarrierSpacingHz, 1, 4294967295U, "spacing");
          cell.nof_resource_blocks   = get_long<uint16_t>(item.nofResourceBlocks, 1, 275, "resource blocks");
          cell.array                 = read(present(item.array, "array"));
          cell.minimum_lead_slots    = get_long<uint16_t>(item.minimumLeadSlots, 1, 20480, "lead");
          if (item.budget != nullptr) {
            isac_task_budget budget;
            budget.window_slots = static_cast<uint16_t>(read_ranged(item.budget->windowSlots, 1, 10240, "window"));
            budget.maximum_muted_permille =
                static_cast<uint16_t>(read_ranged(item.budget->maximumMutedPermille, 0, 1000, "muted share"));
            budget.maximum_quiet_prbs_per_slot =
                static_cast<uint16_t>(read_ranged(item.budget->maximumQuietPrbsPerSlot, 0, 275, "quiet blocks"));
            cell.budget = budget;
          }
          out.cells.push_back(std::move(cell));
        }
        out.maximum_subscriptions = static_cast<uint16_t>(read_ranged(value.maximumSubscriptions, 0, 1024, "limit"));
        return out;
      });
}
