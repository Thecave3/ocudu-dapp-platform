// SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Clear
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
#ifndef OCUDU_DAPP_USE_CASES_V1_CHANNEL_EMULATOR_H
#define OCUDU_DAPP_USE_CASES_V1_CHANNEL_EMULATOR_H
#include "common.h"
#ifdef __cplusplus
extern "C" {
#endif

/// Class-A channel emulator at the radio-unit seam.
///
/// The host hands the module every uplink slot grid the RU receives, every downlink slot grid it is about to
/// transmit and every demodulated PRACH window, in place, before the PHY (uplink, PRACH) or the radio (downlink)
/// uses them. The module applies a simulated propagation channel, typically a fading realization and an additive
/// noise floor, to the resource elements, so that real UEs and the unmodified modem experience it. The tensor holds
/// every antenna port of the grid or occasion (the gNB's receive ports for the uplink and PRACH, its transmit ports
/// for the downlink), so a module may apply a channel per port (1xN) or couple the ports (a MIMO channel between
/// them). The channel's parameters are the module's configuration keys. A module error, or no bound module, leaves
/// the samples untouched.
#define OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1 0x00010008u

#define OCUDU_DAPP_METADATA_CHANNEL_EMULATOR_V1 0x00010501u
#define OCUDU_DAPP_CHANNEL_EMULATOR_PROFILE_V1 0x00010502u

/// Resource elements processed in place, CBF16 [port, symbol, subcarrier]: one 32-bit word per element, the bfloat16
/// real part in the low half and the imaginary part in the high half. The subcarrier stride is 4 bytes; the port and
/// symbol strides are those of the host's grid or PRACH buffer.
#define OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1 0x00010501u
/// Copy of the processed elements, same layout and shape as the grid, possibly other strides.
#define OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_MIRROR_CBF16_V1 0x00010502u

/// Direction of the processed elements (ocudu_dapp_channel_emulator_metadata_v1::direction), and bit (1 << direction)
/// of the profile's direction_mask.
/// Uplink resource grid, as received from the radio.
#define OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1 0u
/// Downlink resource grid, about to be transmitted.
#define OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1 1u
/// One demodulated PRACH occasion, every receive port (uplink propagation).
#define OCUDU_DAPP_CHANNEL_EMULATOR_PRACH_V1 2u
#define OCUDU_DAPP_CHANNEL_EMULATOR_DIRECTION_COUNT_V1 3u

#define OCUDU_DAPP_CHANNEL_EMULATOR_MAX_PORTS_V1 8u
#define OCUDU_DAPP_CHANNEL_EMULATOR_MAX_SUBCARRIERS_V1 3300u

/// Capability bit: the module takes device-resident (CUDA) tensors and enqueues its work on
/// invocation.execution_stream; the host orders the stream against the grid's producers and consumers.
#define OCUDU_DAPP_CHANNEL_EMULATOR_CAP_RESIDENT_ACCELERATOR_V1 (UINT64_C(1) << 0u)

/// Description of the processed elements, carried in the input's typed metadata
/// (OCUDU_DAPP_METADATA_CHANNEL_EMULATOR_V1).
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// OCUDU_DAPP_CHANNEL_EMULATOR_*.
  uint32_t direction;
  /// Antenna ports of the grid tensor.
  uint32_t nof_ports;
  /// Symbols of the grid tensor.
  uint32_t nof_symbols;
  /// Subcarriers of the grid tensor (for PRACH, the sequence length).
  uint32_t nof_subcarriers;
  /// Slot-relative OFDM symbol of the tensor's symbol 0 (PRACH: the start symbol).
  uint32_t first_symbol;
  /// 14 (normal cyclic prefix) or 12.
  uint32_t nof_symbols_per_slot;
  uint32_t reserved1;
  /// Zero in v1.
  uint32_t flags;
  /// Monotonic absolute slot index of the processed slot, the same time base for every direction: the channel's
  /// time axis (Doppler) and a counter for reproducible noise.
  uint64_t slot_count;
  /// Subcarrier spacing of the cell's resource grid.
  double subcarrier_spacing_hz;
  double slot_duration_s;
  /// RF centre of the carrier; 0 when the host does not know it.
  double carrier_frequency_hz;
  /// Position of tensor subcarrier k on the cell grid's subcarrier axis, grid_subcarrier_first + k *
  /// grid_subcarrier_step: 0 and 1 for a resource grid, the occasion's position and its subcarrier spacing over the
  /// grid's for PRACH.
  double grid_subcarrier_first;
  double grid_subcarrier_step;
  /// Subcarriers of the cell's resource grid.
  uint32_t nof_grid_subcarriers;
  uint32_t reserved0;
  uint64_t reserved[4];
} ocudu_dapp_channel_emulator_metadata_v1;

/// Envelope a module accepts; the host leaves the samples untouched outside it.
typedef struct {
  uint32_t struct_size;
  uint16_t abi_major;
  uint16_t abi_minor;
  /// OCUDU_DAPP_CHANNEL_EMULATOR_PROFILE_V1.
  uint32_t profile_id;
  uint32_t max_nof_ports;
  uint32_t max_nof_subcarriers;
  /// Bit (1 << OCUDU_DAPP_CHANNEL_EMULATOR_*) for every direction the module serves.
  uint32_t direction_mask;
  /// Zero in v1.
  uint32_t flags;
  uint32_t reserved0;
  uint64_t reserved[4];
} ocudu_dapp_channel_emulator_profile_v1;

typedef struct {
  ocudu_dapp_invocation_v1 invocation;
  /// Caller-owned readable and writable CBF16 [port, symbol, subcarrier],
  /// OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1: the module replaces every element with the element after the
  /// channel.
  ocudu_dapp_tensor_view_v1    grid;
  ocudu_dapp_typed_metadata_v1 channel;
} ocudu_dapp_channel_emulator_input_v1;

typedef struct {
  /// Optional caller-owned writable CBF16 tensor of the grid's shape,
  /// OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_MIRROR_CBF16_V1, in the grid's memory: when present the module writes every
  /// processed element to it as well (the host publishes the slot to its host-side consumers from it without a copy).
  /// All zero (struct_size 0) when absent.
  ocudu_dapp_tensor_view_v1 mirror;
  uint64_t                  reserved[4];
} ocudu_dapp_channel_emulator_output_v1;

typedef ocudu_dapp_status_v1 (*ocudu_dapp_channel_emulator_invoke_v1)(void*,
                                                                      const ocudu_dapp_channel_emulator_input_v1*,
                                                                      ocudu_dapp_channel_emulator_output_v1*);

typedef struct {
  ocudu_dapp_worker_api_v1              worker;
  ocudu_dapp_channel_emulator_invoke_v1 invoke;
  uint64_t                              reserved[8];
} ocudu_dapp_channel_emulator_interface_v1;

#ifdef __cplusplus
}
#endif
#endif
