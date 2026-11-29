<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# Channel emulator dApps

A Class-A channel emulator applies a simulated propagation channel to the signals of a live cell at the radio-unit seam:
the uplink slot grids the RU receives, the downlink slot grids it hands to the radio and the demodulated PRACH windows.
Real UEs, cabled or over the air, and the unmodified modem then experience fading, Doppler and a noise floor that an
operator changes at run time:

- **Receiver and scheduler studies on a controlled channel**: the same UE, cell and code under a repeatable channel,
  switched over E3 without restarting the gNB.
- **Bring-up and regression**: an AWGN floor or a fading channel on a cabled loopback, where the cable alone gives a
  near-perfect channel.

The interface is `OCUDU_DAPP_INTERFACE_CHANNEL_EMULATOR_V1` (`0x00010008`), declared in
`include/ocudu/dapp/use_cases/v1/channel_emulator.h`. The SDK ships a reference implementation for both backends
(`ref_channel_rayleigh_awgn_cpu`, `ref_channel_rayleigh_awgn_cuda`: flat Rayleigh fading by sum of sinusoids, per port
or as a MIMO matrix across the ports, and an AWGN floor).

## Invocation

The hook (`include/ocudu/ru/channel_emulator_hook.h`) has three lanes, one per direction, each entered by one call at a
time:

| Lane | Direction                                 | Elements                                    | When                                                                                             |
| ---- | ----------------------------------------- | ------------------------------------------- | ------------------------------------------------------------------------------------------------ |
| 0    | `OCUDU_DAPP_CHANNEL_EMULATOR_UPLINK_V1`   | the uplink slot grid, every receive port    | as the RU receives the slot, before the upper PHY uses it                                        |
| 1    | `OCUDU_DAPP_CHANNEL_EMULATOR_DOWNLINK_V1` | the downlink slot grid, every transmit port | before the lower PHY modulates (split 8) or the O-FH transmitter compresses (split 7.2) the slot |
| 2    | `OCUDU_DAPP_CHANNEL_EMULATOR_PRACH_V1`    | one PRACH occasion, every receive port      | as the RU delivers the PRACH window, before the detector                                         |

| Input              | Content                                                                                                                                                                                                                                                                                                              |
| ------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `grid`             | Readable and writable CBF16 `[port, symbol, subcarrier]` (`OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_GRID_CBF16_V1`): one 32-bit word per element, bfloat16 real part in the low half; 4-byte subcarrier stride, the port and symbol strides of the host's grid or PRACH buffer. The module replaces every element in place |
| `channel` metadata | `ocudu_dapp_channel_emulator_metadata_v1` (schema `0x00010501`), see below                                                                                                                                                                                                                                           |

| Output   | Content                                                                                                                                                                                                                       |
| -------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `mirror` | Optional writable CBF16 tensor of the grid's shape (`OCUDU_DAPP_LAYOUT_CHANNEL_EMULATOR_MIRROR_CBF16_V1`), in the grid's memory: the module writes every processed element there as well. Empty (`struct_size` 0) when absent |

| Metadata field                                  | Value                                                                                                                                                            |
| ----------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `direction`                                     | `OCUDU_DAPP_CHANNEL_EMULATOR_*`                                                                                                                                  |
| `nof_ports`, `nof_symbols`, `nof_subcarriers`   | the grid tensor's shape; every antenna port of the grid or occasion                                                                                              |
| `first_symbol`, `nof_symbols_per_slot`          | slot-relative symbol of the tensor's symbol 0 (PRACH: the start symbol); 14 or 12                                                                                |
| `slot_count`                                    | monotonic absolute slot index, the same time base in every direction: the channel's time axis and a counter for reproducible noise                               |
| `subcarrier_spacing_hz`, `slot_duration_s`      | of the cell's resource grid                                                                                                                                      |
| `carrier_frequency_hz`                          | RF centre of the uplink carrier from the dApp service's cell configuration; 0 when unknown                                                                       |
| `grid_subcarrier_first`, `grid_subcarrier_step` | tensor subcarrier k lies at grid subcarrier `first + k · step`: 0 and 1 for a grid, the occasion's position and its subcarrier spacing over the grid's for PRACH |
| `nof_grid_subcarriers`                          | subcarriers of the cell's resource grid                                                                                                                          |

Because the tensor holds every port, a module may apply a channel per port (a single-antenna UE to N gNB ports, 1×N) or
couple the ports (a MIMO channel between them, read every port of an element and write the matrix product).

A module error, an occasion outside the profile, or no bound module leaves the samples untouched: the emulator fails
open.

## Both splits and backends

The split-8 SDR RU and the split-7.2 O-FH RU call the same hook: the uplink symbol notifications, the PRACH windows and
the downlink slot requests of both reach it.

- **CUDA backend** (a CUDA-accelerated gNB, `OCUDU_DAPP_CHANNEL_EMULATOR_CAP_RESIDENT_ACCELERATOR_V1`): the hook owns
  one CUDA stream per lane and hands the module the grid's device view on it, ordered after the grid's producers, with
  the grid's consumers ordered after it. The module only enqueues work.
  - Uplink, split 8: the CUDA lower PHY delivers the whole slot at its first notification. The module processes an owned
    device snapshot of the slot, never the live grid, and writes the processed slot to the mapped host twin through the
    mirror, from which the host-side consumers read.
  - Uplink, split 7.2: the O-RU delivers symbols one by one, so the O-FH RU holds a slot's notifications until its last
    symbol (a slot whose last symbol never arrives is released unprocessed at the next slot). The module then processes
    the live grid as one more device-grid producer after the O-FH decompression, its host copy is mirrored, and the held
    notifications are delivered in order.
  - Downlink: split 8 processes the device grid in place before the lower PHY; split 7.2 processes it as one more
    device-grid producer before the O-FH compression, with the host copy mirrored. An empty split-7.2 grid is left
    alone.
  - PRACH: the device view of the CUDA-visible PRACH buffer, one invocation per occasion with every port when the buffer
    is strided, otherwise per port.
- **Host backend** (a host-L1 gNB): the hook hands the host view of the grid and invokes the module synchronously: the
  uplink symbols received since the previous notification (both splits), the downlink slot, and the PRACH buffer.

The O-FH RU hands over downlink grids from several threads; the hook serializes the invocations of each lane, so a
module sees one call per lane at a time.

## Profile and packaging

A module declares its envelope in `ocudu_dapp_channel_emulator_profile_v1` (`OCUDU_DAPP_CHANNEL_EMULATOR_PROFILE_V1`,
`0x00010502`), which is mandatory for this interface: maximum ports (1–8), maximum subcarriers (1–3300) and the
directions it serves (bit `1 << OCUDU_DAPP_CHANNEL_EMULATOR_*`). The package manifest carries it as
`channel_emulator_profile` in place of `pusch_profile`:

```json
{
  "interface_id": 65544,
  "major": 1,
  "minor": 0,
  "class": "A",
  "placements": ["in_process"],
  "threading": "per_worker",
  "capabilities": 1,
  "channel_emulator_profile": { "max_ports": 8, "max_subcarriers": 3300, "direction_mask": 7 }
}
```

The E3 inventory reports it as `channelEmulatorProfile` on the interface record, and `dappctl` prints
`channel-emulator-profile max-ports=… max-subcarriers=… direction-mask=0x…`.

## Enable a channel emulator in a gNB

Admit the package to the catalog and load and activate it over E3 once the gNB is up (or declare an initial instance).
On a CUDA-accelerated gNB only a CUDA package binds; on a host-L1 gNB a CPU package. Its configuration keys set the
channel, for the SDK reference for example:

```bash
# load the package, then lifecycle prepare / arm / enter-shadow / activate --instance <ID>
# (tutorial_dappctl_operations.md), then:
dctl config set --instance <ID> --config-generation <N> \
     --set "fading=bool:true" --set "ue_speed_kmh=f64:30" --set "noise_floor_db=f64:-30"
```

Deactivating the instance returns the cell to the unprocessed signals.

## Metrics

The channel emulator's invocations, failures and fallbacks are the standard Class-A worker metrics of its instance
(`dappctl metrics get --instance <ID>`).
