<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# PUCCH detector dApps

A Class-A PUCCH detector dApp replaces the detection and demodulation stage of the gNB's PUCCH receiver (TS 38.211
6.3.2, TS 38.213 9.2), for every PUCCH format. For each PUCCH reception it receives the resource elements of the PUCCH
resource on every receive port together with the reference sequences of the format, and returns:

- **Formats 0 and 1** (sequence based): one decision row per UE on the resource: transmitted or DTX, the HARQ-ACK and SR
  bits, a detection metric and channel-state estimates. A format 1 resource carries several UEs multiplexed by initial
  cyclic shift and time-domain OCC; they are all decided in one invocation.
- **Formats 2, 3 and 4** (coded payload): the soft bits of the received codeword in transmission order, before
  descrambling, and the channel-state estimates. The gNB descrambles them and decodes the UCI (Reed-Muller or polar,
  CRC, CSI Part 1 / Part 2 split) with its own UCI decoder, exactly as after its own demodulator.

The gNB builds the PUCCH processor result from the module's output as OCUDU's processor builds it from its detector or
demodulator, so the MAC sees the same UCI indication, and falls back to its own processor for any reception the dApp
does not serve.

Typical uses:

- **A more sensitive HARQ-ACK and SR detector**, deployed and rolled back without restarting the gNB.
- **Receiver studies on a live cell**: the dApp sees exactly the resource elements the gNB's receiver sees, so decisions
  and latency compare one to one.

The interface is `OCUDU_DAPP_INTERFACE_PUCCH_DETECTOR_V1` (`0x0001000A`), declared in
`include/ocudu/dapp/use_cases/v1/pucch_detector.h`. The SDK ships a reference implementation for both backends that
reproduces OCUDU's receiver (`ref_pucch_ocudu_cpu`, `ref_pucch_ocudu_cuda`).

## Invocation

The gNB's PUCCH processors run on the PUCCH executor; the processor pool creates one processor per concurrent PUCCH
worker, and each processor owns one hook lane (`nof_pucch_lanes`, the executor concurrency). A reception reaches the
dApp when the hook is active, the module's profile admits its format, ports and PRBs, and the adapter can express it in
the interface: 1 to 8 receive ports, at most 16 PRBs, a resource inside the grid, and for format 0 the normal cyclic
prefix (OCUDU's format 0 detector generates its sequences for it). The runtime then checks the reception against the
profile and the tensors against the metadata before the module is called. A reception outside the profile falls back
without the adapter extracting anything.

| Input            | Content                                                                                                                                                                                                                                                                                          |
| ---------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `rx_symbols`     | CF32 `[rx_port, symbol, subcarrier]` (`OCUDU_DAPP_LAYOUT_PUCCH_RX_PORT_SYMBOL_SUBCARRIER_CF32_V1`): symbol 0 is the PUCCH's first symbol, subcarrier 0 the lowest subcarrier of the symbol's PRBs (the first hop's before the hop symbol, the second hop's after it), `12 · nof_prb` subcarriers |
| `reference`      | CF32 `[symbol, subcarrier]` (`OCUDU_DAPP_LAYOUT_PUCCH_REFERENCE_SYMBOL_SUBCARRIER_CF32_V1`), generated with OCUDU's own sequence generators, see below                                                                                                                                           |
| `pucch` metadata | `ocudu_dapp_pucch_detector_metadata_v1` (schema `0x00010501`), see below                                                                                                                                                                                                                         |

The receive ports are the grid ports OCUDU's receiver of the format reads: the configured ports for format 0, the first
ports of the grid for formats 1 to 4.

| Format | Reference                                                                                                                                                                                                                                                             |
| ------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0, 1   | On every symbol, the low-PAPR sequence r_{u,v}(n) of TS 38.211 5.2.2 without group or sequence hopping, at the cyclic shift α_l of n_cs(n_s, l) only (m_0 = m_cs = 0, TS 38.211 6.3.2.2.2). The module applies the shift of each hypothesis, exp(j2π(m_0 + m_cs)n/12) |
| 2      | The DM-RS of TS 38.211 6.4.1.3.2 at subcarriers 1, 4, 7 and 10 of every PRB (the hop's PRB offset in the pseudo-random sequence included), zero at data subcarriers                                                                                                   |
| 3, 4   | The DM-RS low-PAPR sequence of TS 38.211 6.4.1.3.3 on DM-RS symbols (format 4 with the m_0 of its OCC index), zero on data symbols                                                                                                                                    |

| Metadata field                                                 | Value                                                                                                                                                                                                                                                                                                                                                        |
| -------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `format`, `subcarrier_spacing_hz`                              | `OCUDU_DAPP_PUCCH_FORMAT_*`; 15 · 2^µ kHz                                                                                                                                                                                                                                                                                                                    |
| `nof_rx_ports`, `start_symbol_index`, `nof_symbols`, `nof_prb` | the resource                                                                                                                                                                                                                                                                                                                                                 |
| `starting_prb`, `second_hop_prb`                               | the hops' lowest PRB within the BWP (informational); `UINT32_MAX` without hopping                                                                                                                                                                                                                                                                            |
| `flags`                                                        | intra-slot hopping, π/2-BPSK and additional DM-RS (formats 3 and 4), extended cyclic prefix                                                                                                                                                                                                                                                                  |
| `symbol_flags[l]`                                              | `OCUDU_DAPP_PUCCH_SYMBOL_DMRS_V1`: format 1 on even symbol offsets, format 2 on every symbol, formats 3 and 4 as per TS 38.211 Table 6.4.1.3.3.2-1; `OCUDU_DAPP_PUCCH_SYMBOL_SECOND_HOP_V1` from the hop symbol (the second symbol for formats 0 and 2, ⌊N/2⌋ otherwise)                                                                                     |
| `nof_entries`, `entries[]`                                     | one entry for formats 0, 2, 3 and 4; one per multiplexed UE for format 1, in the order of the processor's format 1 map (OCC major, then initial cyclic shift). Each entry: RNTI (formats 2 to 4), HARQ-ACK bits, SR opportunity (format 0 as configured; format 1 for an SR-only resource, without HARQ-ACK bits), initial cyclic shift m_0, time-domain OCC |
| `nof_codeword_bits`                                            | E, as OCUDU's demodulator counts it: format 2 `16 · nof_prb · nof_symbols`; format 3 `12 · nof_prb · N_data · Q_m`; format 4 `12 · N_data · Q_m / N_SF`; 0 for formats 0 and 1                                                                                                                                                                               |
| `occ_length`, `occ_index`                                      | format 4 N_SF and OCC index; 0 otherwise                                                                                                                                                                                                                                                                                                                     |
| `slot_index`, `sfn`                                            | the UE's transmission slot (the processing slot minus the slot offset)                                                                                                                                                                                                                                                                                       |

| Output      | Content                                                                                                                                                                                                                                   |
| ----------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `decisions` | Formats 0 and 1: F32 `[nof_entries, 12]` (`OCUDU_DAPP_LAYOUT_PUCCH_DECISIONS_F32_V1`). Formats 2 to 4: F32 `[12]` (`OCUDU_DAPP_LAYOUT_PUCCH_CHANNEL_STATE_F32_V1`), the channel-state columns                                             |
| `soft_bits` | Formats 2 to 4: F32 `[nof_codeword_bits]` (`OCUDU_DAPP_LAYOUT_PUCCH_SOFT_BITS_F32_V1`), LLRs log(P(b = 0) / P(b = 1)) of the scrambled codeword bits in transmission order, zero for an erasure. Formats 0 and 1: empty (`struct_size` 0) |

The columns of a decision row are DETECTED (0 or 1), HARQ_ACK_0, HARQ_ACK_1, SR (1 = positive), METRIC (normalized to
the module's threshold), SINR_DB, EPRE_DB, RSRP_DB, TIME_ALIGNMENT_S (NaN when not provided) and three spare columns.

Every format 0 and 1 row carries a DETECTED flag of 0 or 1, finite bit columns and a finite, non-negative metric of at
least 1 when detected; the channel-state columns are finite or NaN, and no soft bit is NaN. Anything else is an invalid
output: the gNB uses its own processor for that reception and the instance's circuit breaker sees the failure. The
runtime checks the values of a host module's results after the call; the adapter checks them for every backend once the
results are on the host.

### Result mapping

| Format  | Processor result                                                                                                                                                                                                                                                                                                                                                                    |
| ------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0       | A UCI message with the configured SR and HARQ-ACK bits from the row, valid when detected; post-equalization SINR, EPRE, RSRP and time alignment from the row; no detection metric, as OCUDU's format 0 detector reports none                                                                                                                                                        |
| 1       | Per UE (initial cyclic shift, OCC): HARQ-ACK bits, valid when detected (an SR-only resource when detected with a positive SR, as OCUDU's detector requires the SR-only bit to be 0); the METRIC as detection metric; channel-estimator SINR, EPRE, RSRP and time alignment                                                                                                          |
| 2, 3, 4 | The soft bits quantized as OCUDU's soft demappers do (clipped at ±24), descrambled with OCUDU's pseudo-random generator (c_init = n_RNTI · 2^15 + n_ID, TS 38.211 6.3.2.5.1 and 6.3.2.6.1) and decoded by OCUDU's UCI decoder with the CSI Part 1 / Part 2 split of TS 38.212 6.3.1.4 (`pucch_decode_uci_payload`, shared with OCUDU's processor); the channel-state columns as CSI |

## Backends

The hook follows the Class-A rule of the gNB's L1 path: a host-L1 gNB runs CPU packages and hands them host tensors; an
accelerated gNB runs CUDA packages (`OCUDU_DAPP_PUCCH_CAP_RESIDENT_ACCELERATOR_V1`) and hands them tensors in
device-accessible memory, invoking the module with `invocation.execution_stream` set to the lane's stream. PUCCH tensors
are small (at most 8 ports × 14 symbols × 192 subcarriers), so on both paths the host extracts the resource elements
from the grid and generates the references.

On the CUDA path every tensor is, by default, mapped pinned host memory (`cudaHostAlloc(cudaHostAllocMapped)`, the
tensor carrying its device pointer): the host writes the inputs and reads the results in place, and the stream
synchronization alone orders them, on discrete, integrated and coherent GPUs alike. A device that cannot map host
memory, a failed mapped allocation, or `pucch_dapp_detector_config::map_results = false` selects device tensors,
uploaded before and read back after the module's work on the lane stream. Each lane prepares its stream and tensors when
the processor is created, so no allocation reaches the slot. The adapter polls the stream (`cudaStreamQuery`) for up to
`pucch_dapp_detector_config::completion_poll` (200 µs by default) and synchronizes past it.

The invocation deadline (1 ms by default) bounds the module call; the soft completion wall (also 1 ms) bounds a CUDA
module's queued work including the readback. A late completion is still used and counted in
`class_a.completion.deadline_misses`. Any module error, deadline, invalid output or device failure falls back to OCUDU's
processor for that reception, and the instance's circuit breaker opens after repeated failures, as for every Class-A
interface.

## Latency

`tests/benchmarks/phy/upper/dapp/pucch_dapp_detector_benchmark` drives the adapter as the gNB does: the package is
verified, loaded and bound by the native runtime, and `process()` runs on a resource grid holding one transmission of
the format over noise. It also times OCUDU's PUCCH processor on the same grids.

```sh
pucch_dapp_detector_benchmark -a 8 -m ref_pucch_ocudu_cuda.so -m ref_pucch_ocudu_cpu.so   # -f all -p 2 -s 10
```

GH200, `process()` median / p99 in µs, 2 ports, 10 dB, mapped tensors, one pinned core, 20 000 receptions per
configuration. The host was shared with other work during the measurement (a running gNB on the same GPU), which shows
in the CUDA tail:

| Configuration                                 | OCUDU processor | `ref_pucch_ocudu_cpu` | `ref_pucch_ocudu_cuda` |
| --------------------------------------------- | --------------: | --------------------: | ---------------------: |
| Format 0, 2 HARQ-ACK + SR, hopping            |       3.9 / 4.0 |             1.5 / 1.6 |             14.5 / 294 |
| Format 1, 14 symbols, hopping, 1 UE           |       5.8 / 5.9 |           11.1 / 12.5 |             35.4 / 415 |
| Format 1, 14 symbols, hopping, 3 UEs          |       6.5 / 6.6 |           12.5 / 14.0 |             40.6 / 426 |
| Format 2, 1 PRB, 4 bits, hopping              |       3.9 / 4.1 |             3.2 / 3.2 |             28.1 / 392 |
| Format 2, 4 PRB, 11 bits, hopping             |     20.2 / 21.9 |           22.7 / 24.4 |             49.0 / 435 |
| Format 3, 1 PRB, 14 symbols, 11 bits, hopping |     23.0 / 24.7 |           26.9 / 28.7 |             59.4 / 447 |
| Format 3, 3 PRB, 14 symbols, 11 bits, hopping |     29.3 / 30.9 |           47.7 / 49.6 |             72.1 / 466 |
| Format 4, 14 symbols, OCC 2, 11 bits, hopping |     23.1 / 24.8 |           26.4 / 28.1 |             59.4 / 449 |

The dApp columns include the adapter: the extraction of the resource elements, the reference generation, the runtime's
checks and, for formats 2 to 4, the quantization, descrambling and UCI decoding that OCUDU's processor also runs.

## Profile and packaging

A module declares its envelope in `ocudu_dapp_pucch_profile_v1` (`OCUDU_DAPP_PUCCH_PROFILE_V1`, `0x00010502`), which is
mandatory for this interface: maximum receive ports (1–8), the formats it serves (bit `1 << OCUDU_DAPP_PUCCH_FORMAT_*`)
and the largest number of PRBs (1–16, for formats 2 and 3). A reception outside it falls back with
`class_a.fallback.unsupported.rx_ports` or `.allocation` (format, PRBs).

The package manifest carries the same envelope as `pucch_profile` in place of the PUSCH `pusch_profile`; every format, 4
ports, 16 PRBs:

```json
{
  "interface_id": 65546,
  "major": 1,
  "minor": 0,
  "class": "A",
  "placements": ["in_process"],
  "threading": "per_worker",
  "capabilities": 1,
  "pucch_profile": { "max_rx_ports": 4, "format_mask": 31, "max_prb": 16 }
}
```

The E3 inventory reports it as `pucchProfile` on the interface record, and `dappctl` prints
`pucch-profile max-rx-ports=… format-mask=0x… max-prb=…`.

## Enable the PUCCH dApp in a gNB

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
    - ref_pucch_ocudu_cuda.manifest.json
    - ref_pucch_ocudu_cpu.manifest.json
  initial_instances:
    # CUDA-accelerated gNB; on a host-L1 gNB use ref_pucch_ocudu_cpu.manifest.json with backend: cpu.
    - package_manifest: ref_pucch_ocudu_cuda.manifest.json
      backend: cuda
      target: active
```

With `log: {phy_level: info}` every reception is logged by the PUCCH logging decorator, which wraps the dApp processor,
so the logged time covers the whole dApp path and the host fallback when it runs.

## Metrics

The PUCCH detector reports through the same host metrics as every Class-A interface: `dapp.invoke.count` and
`dapp.invoke.latency_ns` per instance (the module call), `dapp.fallback.count` and the `class_a.fallback.*` reasons
(`unsupported.rx_ports`, `unsupported.allocation`, `unsupported.metadata`, `invalid_input`, `invalid_output`,
`deadline`, `device`, `exception`, module `bypass`/`unsupported`), `class_a.completion.deadline_misses` and the breaker
state (`dapp.breaker.open`); `dappctl metrics get` and `health` read them over E3.

## Verification

- `tests/unittests/phy/upper/dapp/dapp_pucch_detector_test.cpp`: the adapter against a scripted target: tensor contents
  and metadata of every format (hops, DM-RS symbols, entries, codeword lengths), the result mapping of formats 0 and 1,
  the quantization, descrambling and decoding of formats 2 to 4 on block-coded payloads, every fallback (inactive hook,
  profile, failed and invalid invocations), lanes, the hook provider, and the mapped and copied CUDA paths.
- `tests/unittests/dapp/native_instance_test.cpp`, `abi_validation_test.cpp`, `package_manifest_test.cpp`,
  `instance_manager_test.cpp`, `e3_aper_codec_test.cpp`: the runtime checks of profile, metadata, tensors and output
  values against a fixture module (`fixtures/class_a_pucch.cpp`), and the manifest and inventory round trips.
- `pucch_dapp_reference_parity_test`, with `OCUDU_DAPP_PUCCH_REFERENCE_MODULE` /
  `OCUDU_DAPP_PUCCH_REFERENCE_CUDA_MODULE` naming the SDK reference packages (default
  `/ws/.build/sdk/ref_pucch_ocudu_cpu.so` and `_cuda.so`; a missing package is skipped), loads each one through the
  native runtime and serves every format through the adapter, on noise-only grids and on transmissions over a flat
  Rayleigh channel from -12 to 20 dB, next to OCUDU's processor on the same grids: the decisions must match except at
  threshold ties, the decoded UCI of formats 2 to 4 must match, and the channel-state metrics must agree within 0.1 dB.
  A check without a module confirms that OCUDU's processor receives the test transmissions at high SNR.
