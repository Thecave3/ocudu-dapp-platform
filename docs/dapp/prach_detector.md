<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# PRACH detector dApps

A Class-A PRACH detector dApp replaces the gNB's PRACH preamble detector (TS 38.211 6.3.3): for every PRACH occasion it
receives the demodulated PRACH sequence of each receive port and PRACH symbol together with the root sequences of the
cell's preambles, and it decides, for every monitored preamble, whether it was sent, with its timing advance, detection
metric and power. The gNB builds the PRACH detection result from the detected rows exactly as from its own detector —
the MAC sees the same random-access indication — and falls back to its own detector (the host detector, or the CUDA
resident detector of an accelerated gNB) for any occasion the dApp does not serve.

Typical uses:

- **A more sensitive or more robust detector**, deployed and rolled back without restarting the gNB.
- **Detector studies on a live cell**: the dApp sees exactly the samples the gNB's detector sees, so its detections and
  latency compare one to one.

The interface is `OCUDU_DAPP_INTERFACE_PRACH_DETECTOR_V1` (`0x00010009`), declared in
`include/ocudu/dapp/use_cases/v1/prach_detector.h`. The SDK ships reference implementations for both backends
(`ref_prach_zc_oscfar_cpu`, `ref_prach_zc_oscfar_cuda`: Zadoff-Chu correlation with an ordered-statistic CFAR).

## Invocation

The gNB's PRACH detectors run on the PRACH executor; the detector pool creates one detector per concurrent PRACH worker,
and each detector owns one hook lane (`nof_prach_lanes`, the executor concurrency). An occasion reaches the dApp when
the hook is active and the adapter can express it in the interface: formats 0–3, A1–A3, B1, B4, C0 and C2, an
unrestricted set, 1 to 8 receive ports and a monitored preamble range within the 64 preambles. The runtime then checks
the occasion against the module's profile and the tensors against the metadata before the module is called.

The host-L1 adapter skips the module on an exactly empty window (all samples zero, the usual occasion without a UE
transmitting) and reports an empty result, as OCUDU's detector does; any other window is handed to the module, however
weak.

| Input            | Content                                                                                                                                                                                                                                                                                                                                                                                       |
| ---------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `rx_symbols`     | CF32 `[rx_port, symbol, subcarrier]` (`OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1`): the L_RA subcarriers of time-domain and frequency-domain occasion 0 of the PRACH buffer, lowest first, converted from the buffer's CBF16 samples; or, for a module whose profile sets `OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1`, the same samples as the PRACH buffer holds them (see below) |
| `root_sequences` | CF32 `[root, subcarrier]` (`OCUDU_DAPP_LAYOUT_PRACH_ROOT_SEQUENCES_CF32_V1`): y_{u,0}(k) of every root, from OCUDU's PRACH generator for preamble `q · nof_shifts_per_root`, normalized to unit magnitude                                                                                                                                                                                     |
| `prach` metadata | `ocudu_dapp_prach_detector_metadata_v1` (schema `0x00010401`), see below                                                                                                                                                                                                                                                                                                                      |

| Metadata field                                                   | Value                                                                                         |
| ---------------------------------------------------------------- | --------------------------------------------------------------------------------------------- |
| `format`, `subcarrier_spacing_hz`                                | `OCUDU_DAPP_PRACH_FORMAT_*`; Δf_RA of the format (1250 or 5000 Hz for long preambles)         |
| `nof_rx_ports`, `nof_symbols`, `sequence_length`                 | ports; sequence repetitions of the format; L_RA = 839 or 139                                  |
| `root_sequence_index`, `zero_correlation_zone`, `restricted_set` | the cell's PRACH configuration                                                                |
| `cyclic_shift_length`                                            | N_CS of TS 38.211 Tables 6.3.3.1-5 to -7 (0: one preamble per root)                           |
| `nof_shifts_per_root`, `nof_roots`                               | min(64, ⌊L_RA / N_CS⌋) or 1 for N_CS = 0; ⌈64 / shifts⌉                                       |
| `start_preamble_index`, `nof_preamble_indices`                   | the monitored range; row i of the output is preamble `start + i`                              |
| `root_u[q]`                                                      | physical root u of logical root `root_sequence_index + q` (TS 38.211 Tables 6.3.3.1-3 and -4) |
| `cyclic_prefix_s`                                                | cyclic prefix of the preamble                                                                 |
| `max_time_advance_s`                                             | (min(N_CS or L_RA, ⌊T_CP · L_RA · Δf_RA⌋) + 1) / (L_RA · Δf_RA)                               |

| Output          | Content                                                                                                                                                                                                                          |
| --------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `detections`    | F32 `[nof_preamble_indices, 8]` (`OCUDU_DAPP_LAYOUT_PRACH_DETECTIONS_F32_V1`): DETECTED (0 or 1), TIME_ADVANCE_S, METRIC (normalized to the module's threshold), POWER_DB and SNR_DB (NaN when not provided), three spare fields |
| `window_energy` | With the CBF16 rx tensor only: F32 `[1]` (`OCUDU_DAPP_LAYOUT_PRACH_WINDOW_ENERGY_F32_V1`), the window energy; otherwise empty (`struct_size` 0)                                                                                  |

Every row carries a finite, non-negative metric and a DETECTED flag of 0 or 1; a detected row has a metric of at least 1
and a timing advance in [0, `max_time_advance_s`]; a power is finite or NaN. Anything else is an invalid output: the gNB
uses its own detector for that occasion and the instance's circuit breaker sees the failure.

### In-place CBF16 rx tensor

A CUDA package that sets `OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1` in its profile also accepts the rx tensor as the PRACH
buffer itself: `OCUDU_DAPP_ELEMENT_CBF16_V1`, layout `OCUDU_DAPP_LAYOUT_PRACH_RX_PORT_SYMBOL_SUBCARRIER_CBF16_V1`, shape
`[rx_port, symbol, subcarrier]`, one 32-bit word per sample (bfloat16 real part in the low half, imaginary part in the
high half), a 4-byte subcarrier stride and the buffer's port and symbol strides. The host passes it only in accelerator
memory, when the occasion's buffer is CUDA-readable with a strided layout (a first offset and constant port and symbol
strides), together with the `window_energy` output tensor, F32 `[1]` in the same memory. The module writes the window
energy to it, the sum of |y|² over every port, symbol and subcarrier; the host reports the RSSI from it and treats a
negative or non-finite value as an invalid output. The runtime rejects, as an invalid input, the CBF16 tensor for a
module that does not declare the flag, in host memory, with any other subcarrier stride or without the energy tensor,
and an energy tensor that comes with the CF32 rx tensor.

The gNB maps each detected row to a preamble indication (index, timing advance, the metric as detection metric, the
power, or the host's estimate of it when the module returns NaN: the root correlation at the reported cyclic shift and
timing advance, averaged over ports and symbols, in the scale of OCUDU's detector). The RSSI, the time resolution and
the maximum timing advance are reported as OCUDU's generic detector reports them (1024- or 256-point correlation).

## Backends

The hook follows the Class-A rule of the gNB's L1 path: a host-L1 gNB runs CPU packages and hands them host tensors
converted from the PRACH buffer; an accelerated gNB runs CUDA packages (`OCUDU_DAPP_PRACH_CAP_RESIDENT_ACCELERATOR_V1`)
and hands them device tensors. When the PRACH buffer is CUDA-visible (the accelerated gNB's PRACH buffers), a module
with `OCUDU_DAPP_PRACH_PROFILE_CBF16_RX_V1` reads the buffer in place and the adapter launches nothing of its own
(`prach_dapp_detector_config::rx_in_place`, on by default); for any other CUDA module the adapter gathers and converts
the PRACH symbols on the GPU in one kernel that also writes the energy of every (port, symbol) sequence, without reading
the buffer on the host. A buffer the device cannot read is converted on the host and copied to the device through pinned
memory. The root sequences are uploaded once per root set and kept on the device. The module is invoked with
`invocation.execution_stream` set to the lane's stream, and the adapter drains the stream before the result is used. On
the CUDA path the module runs on every occasion, as OCUDU's CUDA resident detector does.

The detections tensor and the energy partials are, by default, mapped pinned host memory
(`cudaHostAlloc(cudaHostAllocMapped)`, the tensor carrying its device pointer): the kernels write the result straight to
host memory, and the stream synchronization alone makes it visible, with no copy. CUDA defines this on every memory
model the gNB runs on, with the same code: discrete GPUs (writes over PCIe), integrated GPUs (Jetson Thor, DGX Spark)
and coherent ones (GH200). A device that cannot map host memory (`cudaDevAttrCanMapHostMemory`), a failed mapped
allocation, or `prach_dapp_detector_config::map_results = false` selects device-memory results copied to pinned host
buffers after the module's work, in one copy (the energy partials and the detections share an allocation). Each occasion
then costs, on the device path, the module's own launches, the gather launch unless the module reads the buffer in
place, and the wait for the lane stream. The adapter polls the stream (`cudaStreamQuery`) for up to
`prach_dapp_detector_config::completion_poll` (200 µs by default) and synchronizes past it, so the completion is not
delayed by the wake-up of a yielding or blocking synchronization; either way the completion is the stream's, on every
memory model.

The occasion description (metadata, root rows, result fields) and the tensor descriptors depend only on the
configuration and the buffer geometry: each lane keeps them across occasions and rebuilds them when either changes, and
per occasion stamps only the invocation identity, generations and deadline. Once a configuration is described, an
occasion does not allocate on the host.

On a gNB with a CUDA device every detector lane prepares its stream, tensors and mapped buffers when the detector is
created, and runs the gather kernel once, so neither allocation nor lazy kernel loading reaches the slot; a CUDA package
is expected to do the same with its own kernels and graphs at worker creation.

On the host path, an all-zero window is recognized from the raw CBF16 words before any conversion and returns an empty
result, and the RSSI of a non-empty window comes from the energy the conversion accumulates.

The invocation deadline (2 ms by default) bounds the module call; the soft completion wall (also 2 ms) bounds a CUDA
module's queued work including the readback. A late completion is still used and counted in
`class_a.completion.deadline_misses`.

## Latency

`tests/benchmarks/phy/upper/dapp/prach_dapp_detector_benchmark` drives the adapter as the gNB does: the package is
verified, loaded and bound by the native runtime, and `detect()` runs on a CUDA-visible PRACH buffer (CUDA packages) or
a host PRACH buffer (CPU packages) holding one occasion. It also times OCUDU's generic and CUDA resident detectors on
the same samples, and the module alone (the adapter's invocation through the hook, plus the stream synchronization).
Configuring with `-DOCUDU_DAPP_PRACH_PROFILE=ON` adds the per-phase breakdown
(`include/ocudu/dapp/runtime/prach_probe.h`; the probes compile to nothing by default).

```sh
prach_dapp_detector_benchmark -a 8 -m ref_prach_zc_oscfar_cuda.so -m ref_prach_zc_oscfar_cpu.so   # -f B4 -z 0 -p 1, noise only
```

GH200, format B4, ZCZ 0 (64 roots), 1 port, noise-only occasions, mapped results, one pinned core, 20 000 detections
(`detect()` median / p99, µs). The CUDA package reads the PRACH buffer in place; `-G` forces the adapter's conversion
instead:

| Detector                   |    `detect()` | Module alone | Adapter and runtime | `detect()` with `-G` |
| -------------------------- | ------------: | -----------: | ------------------: | -------------------: |
| OCUDU generic (host)       | 113.3 / 115.3 |              |                     |                      |
| OCUDU CUDA resident        |   17.7 / 18.9 |              |                     |                      |
| `ref_prach_zc_oscfar_cuda` |   22.0 / 22.9 |         21.0 |                 1.0 |                 22.7 |
| `ref_prach_zc_oscfar_cpu`  |   82.8 / 84.9 |         81.7 |                 1.1 |                      |

With the buffer read in place the adapter and runtime spend about 1 µs of host time per occasion (PRACH buffer ordering,
description, descriptors, dispatch, validation and the result read); the conversion adds its launch (about 1.7 µs) and
its kernel on the stream ahead of the module. A module that reads the buffer in place pays for reading it from wherever
it lives instead: on GH200 the CUDA-visible PRACH buffer is managed memory that stays host-resident, so a module should
read each sample once (the SDK reference stages the window into device scratch) rather than once per block. On the host
path the conversion of the window (0.6 µs) dominates. A detected preamble whose power the module leaves as NaN adds the
host power estimate, about 5 µs on a host buffer and 8 µs on a CUDA-visible one.

The benchmark measures an idle system. In a running gNB the same `detect()` also includes waiting for the PRACH
demodulation the buffer depends on and the GPU's other uplink work, which OCUDU's detector pays alike.

## Profile and packaging

A module declares its envelope in `ocudu_dapp_prach_profile_v1` (`OCUDU_DAPP_PRACH_PROFILE_V1`, `0x00010402`), which is
mandatory for this interface: maximum receive ports (1–8), the formats it serves (bit `1 << OCUDU_DAPP_PRACH_FORMAT_*`,
within the eleven formats) and the restricted-set types (bit `1 << OCUDU_DAPP_PRACH_UNRESTRICTED_V1` and the restricted
types). An occasion outside it falls back with `class_a.fallback.unsupported.rx_ports` or `.allocation` (format,
restricted set) without calling the module.

The package manifest carries the same envelope as `prach_profile` in place of the PUSCH `pusch_profile`; formats 0 and
B4, unrestricted:

```json
{
  "interface_id": 65545,
  "major": 1,
  "minor": 0,
  "class": "A",
  "placements": ["in_process"],
  "threading": "per_worker",
  "capabilities": 1,
  "prach_profile": { "max_rx_ports": 8, "format_mask": 257, "restricted_set_mask": 1 }
}
```

The E3 inventory reports it as `prachProfile` on the interface record, and `dappctl` prints
`prach-profile max-rx-ports=… format-mask=0x… restricted-set-mask=0x…`.

## Enable the PRACH dApp in a gNB

Admit the package to the catalog in the DU YAML and, to have it serve from startup, declare an initial instance (or load
and activate it over E3 once the gNB is up). On a CUDA-accelerated gNB (`pusch_acceleration_mode: enabled`, so the host
advertises the CUDA backend) only the CUDA package serves; on a host-L1 gNB the CPU package.

```yaml
dapp:
  catalog_root: /opt/dapps
  native_preflight_helper: /opt/ocudu-dapp-host/bin/ocudu-dapp-preflight
  native_preflight_timeout_ms: 20000
  package_signature_mode: allow_unsigned
  minimum_trust_policy_epoch: 0
  package_manifests:
    - ref_prach_zc_oscfar_cuda.manifest.json
    - ref_prach_zc_oscfar_cpu.manifest.json
  initial_instances:
    # CUDA-accelerated gNB; on a host-L1 gNB use ref_prach_zc_oscfar_cpu.manifest.json with backend: cpu.
    - package_manifest: ref_prach_zc_oscfar_cuda.manifest.json
      backend: cuda
      target: active
```

With `log: {phy_level: info, broadcast_enabled: true}` every occasion is logged as
`PRACH: <configuration> <result> <time>`; the logging decorator wraps the dApp detector, so the time covers the whole
dApp path (tensor preparation, invocation, readback) and the host fallback when it runs, and compares directly with
OCUDU's detector.

## Metrics

The PRACH detector reports through the same host metrics as every Class-A interface: `dapp.invoke.count` and
`dapp.invoke.latency_ns` per instance (the module call), `dapp.fallback.count` and the `class_a.fallback.*` reasons
(`unsupported.rx_ports`, `unsupported.allocation`, `unsupported.metadata`, `invalid_input`, `invalid_output`,
`deadline`, `device`, `exception`, module `bypass`/`unsupported`), `class_a.completion.deadline_misses` and the breaker
state (`dapp.breaker.open`); `dappctl metrics get` and `health` read them over E3.

## Verification

- `tests/unittests/phy/upper/dapp/dapp_prach_detector_test.cpp`: the adapter (tensor layout and values from a filled
  PRACH buffer, root normalization and metadata, output mapping and power estimate, empty and weak windows, every
  fallback reason, lanes, the logging decorator, the CUDA staging and in-place device paths).
- `tests/unittests/dapp/native_instance_test.cpp`, `abi_validation_test.cpp`, `package_manifest_test.cpp`,
  `instance_manager_test.cpp`: the runtime checks of profile, metadata and tensors against a fixture module
  (`fixtures/class_a_prach.cpp`), and the manifest and inventory round trips.
- `prach_dapp_reference_parity_test`, with `OCUDU_DAPP_PRACH_VECTORS` naming the golden vector file
  (`benchmarks/prach_detection/optimization/dapp_vectors.py`) and `OCUDU_DAPP_PRACH_REFERENCE_MODULE` /
  `OCUDU_DAPP_PRACH_REFERENCE_CUDA_MODULE` the SDK reference packages, loads each one through the native runtime, writes
  every golden occasion into a PRACH buffer (CBF16 rounding included; the CUDA module reads the accelerated gNB's
  CUDA-visible buffer), and checks that the adapter's metadata and roots match the golden ones, that its result equals
  the module invoked directly on the same samples, and that preambles sent at high SNR are detected with their timing
  advance.
