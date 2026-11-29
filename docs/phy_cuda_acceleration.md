# CUDA PHY Acceleration

This document covers building, configuring and benchmarking the CUDA acceleration backend for the OCUDU PHY and Open
Fronthaul IQ compression paths. For the layering, interface contracts and runtime policy behind it, see the PHY
Acceleration page in the Doxygen documentation (`docs/doxygen/phy_acceleration.dox`).

Acceleration is opt-in at build time (`-DENABLE_CUDA=ON`) and every accelerated path keeps its CPU implementation as a
fallback.

## Motivation And Purpose

CUDA acceleration for OCUDU was written to become part of the OCUDU project, not to live as a long-term fork. The
immediate motivation is to provide a high-performance OCUDU implementation on CUDA-enabled platforms across a broad
range of GPU devices, from datacenter systems to mobile, edge, and embedded systems, including both integrated GPUs and
discrete GPUs. The longer-term goal is to make accelerated L1 processing available in the same open, community-developed
codebase as the rest of the CU/DU stack, so it can be reviewed, extended, tested, and maintained alongside the existing
L1/L2/L3 implementation.

The near-term implementation focuses on NVIDIA CUDA because that is the first accelerated backend brought up in tree.
The broader architectural intent is a coherent CPU/GPU acceleration framework that can support multiple vendors,
multiple processor architectures, and a diverse feature set over time. That includes conventional PHY acceleration,
future accelerated RAN use cases embedded in the same framework, and runtime selection between CPU and accelerated
implementations without fragmenting OCUDU into separate projects. The same framework should provide a platform for
accelerating diverse OCUDU use cases as GPU capabilities, deployment targets, and community requirements evolve.

Where possible, this work follows OCUDU's existing backend factory model and per-architecture implementation pattern:
common interfaces and selectors at the OCUDU layer, with optimized CPU, CUDA, and future backend implementations behind
those interfaces. Keeping the accelerated paths aligned with those abstractions is important for upstream review,
community contribution, multi-platform testing, and long-term maintainability.

Measurement metadata for the DGX Spark bring-up sample numbers:

- Measurement commit: `9fd4047b43`
- Sample gNB version: `OCUDU 5G gNB version 26.04.0 (9fd4047b43)`
- Build: `Release`, `ENABLE_CUDA=ON`, `CMAKE_CUDA_ARCHITECTURES=121`, `MCPU=neoverse-v2`
- Platform used for the sample numbers below: NVIDIA GB10, driver `580.95.05`, CUDA toolkit `13.0.88`, aarch64
  Cortex-X925/A725 CPU complex

## What Is Accelerated

CUDA-backed acceleration is available across the PHY and Open Fronthaul paths while preserving CPU fallback paths and
explicit configuration controls.

- Upper-PHY PUSCH: resident GPU demodulation, equalization, soft-bit handling, descrambling/rate-dematching support, and
  LDPC decode integration. The resident path avoids avoidable host round trips on supported configurations.
- Upper-PHY PDSCH: CUDA PDSCH block processing and GPU grid-output paths, including direct CUDA-visible resource-grid
  writing where supported.
- SRS: CUDA SRS channel estimation benchmarks and runtime selection.
- PRACH: CUDA PRACH detector support and lower-PHY PRACH OFDM demodulation support. The sample OTA profile currently
  keeps upper-PHY PRACH detection on the CPU while retaining lower-PHY PRACH demodulation acceleration.
- Split-8 lower PHY: CUDA lower-PHY TX baseband processing and PUxCH RX OFDM demodulation.
- Open Fronthaul IQ compression: CUDA BFP and no-compression TX compression and RX decompression paths, including direct
  device-grid and batched symbol modes. They produce the same bytes and IQ samples as the CPU implementations, including
  the configured O-RAN FS_Offset (`fs_offset_dl`, `fs_offset_ul`).
- CUDA-visible resource grids and buffers: managed/device-visible grid policies reduce host/device copies in the PUSCH,
  PDSCH, PRACH, lower-PHY, and OFH paths.

### Topology-Aware Placement And Kernel Highlights

Runtime defaults adapt automatically to the detected GPU memory topology so the same binary runs out of the box across
all three platform classes:

- **Unified integrated GPUs** (e.g. DGX Spark / GB10, Jetson Thor): managed UL and DL resource grids with direct
  device-grid mapping and zero-copy host staging, without redundant `cudaMemPrefetchAsync` calls.
- **Coherent NVLink-C2C superchips** (e.g. GH200 / GB200): `direct_managed` coherent grids for both UL and DL, enabling
  direct device-grid PDSCH mapping and lower-PHY TX modulation over coherent memory.
- **Discrete PCIe GPUs** (e.g. RTX 4090 / H100 / L40S): pinned host resource grids by default, zero-copy pinned PDSCH
  symbol views for host-grid mapping, active-symbol/port-only SRS staging, and pipelined HARQ soft-bit D2H export
  overlapped with tail clearing.

Key kernel and numerical improvements on the accelerated paths include:

- **PUSCH**: 39 KiB shared-memory active-parity split BG1 LDPC decoder, vectorized HARQ export, coalesced 2-phase tiled
  MIMO equalization, and scale-invariant 2x2/3x3 Hermitian MIMO inversion with a `1e-10` noise floor for realistic RF
  and Open Fronthaul signal amplitudes.
- **PDSCH**: full 68-column BG1 codeword buffer sizing for Rel-17 1024-QAM compatibility alongside fused transport-block
  encoding and direct DM-RS generation.
- **SRS & OFH**: 16-entry CUDA graph cache in the SRS estimator, per-process VkFFT binary caching for transform-precoded
  PUSCH, inline UL grid mirroring, and fused PRACH decompression.

## DGX Spark Quick Numbers

These are smoke measurements from this DGX Spark/GB10 system after running the performance tuning script. They show the
rough order of magnitude of the acceleration, not a final benchmark claim. Broader benchmarking across multiple
platforms, radios, bandwidths, MCS tables, layer counts, and live traffic profiles is still in progress.

To reproduce the table: the PUSCH and PDSCH rows come from `scripts/cuda_accel/run_type1_dmrs_ul_dl_gpu_cpu_sweeps.sh`
and the OFH BFP rows come from `tests/benchmarks/ofh/run_ofh_compression_matrix.sh`. The exact commands and expected
output are in [PUSCH And PDSCH Benchmark Examples](#pusch-and-pdsch-benchmark-examples) and
[Open Fronthaul Compression Benchmark](#open-fronthaul-compression-benchmark) below.

| Path                     | Workload                                                                |                 CPU |                 GPU |        Result |
| ------------------------ | ----------------------------------------------------------------------- | ------------------: | ------------------: | ------------: |
| PUSCH sensitivity        | 100 MHz, 273 PRB, 4 layers, 8 RX ports, MCS 20, 64QAM, 100 frames/point | 13.1 dB at 10% BLER | 13.0 dB at 10% BLER | -0.1 dB delta |
| PUSCH latency            | 100 MHz, 273 PRB, 4 layers, 8 RX ports, MCS 20, 64QAM                   |     13122.3 us mean |       618.9 us mean | 21.20x faster |
| PDSCH latency            | 100 MHz, 273 PRB, 4 layers, 4 ports, MCS 20, 64QAM                      |        625.0 us p50 |        186.0 us p50 |  3.36x faster |
| OFH BFP RX decompression | 100 MHz, 1 port, 9-bit, 14 symbols                                      |        389.2 us p50 |         14.6 us p50 | 26.66x faster |
| OFH BFP TX compression   | 100 MHz, 1 port, 9-bit, 14 symbols                                      |        539.2 us p50 |         14.1 us p50 | 38.24x faster |
| OFH BFP RX decompression | 100 MHz, 4 ports, 9-bit, 14 symbols                                     |       1335.5 us p50 |         18.4 us p50 | 72.58x faster |
| OFH BFP TX compression   | 100 MHz, 4 ports, 9-bit, 14 symbols                                     |       1502.1 us p50 |         30.9 us p50 | 48.61x faster |

Small workloads may not amortize GPU launch and synchronization costs. For example, the same quick sweep measured 20 MHz
1-layer PUSCH latency at 225.8 us CPU versus 262.3 us GPU, and 20 MHz 1-layer PDSCH latency at 29.4 us CPU versus 79.9
us GPU.

## Build for the right NVIDIA architecture

You must specify the correct CUDA architecture (`CMAKE_CUDA_ARCHITECTURES`) because NVIDIA's compiler needs it to
generate hardware-specific binary code (SASS) and forward-compatible virtual code (PTX) for your exact GPU model.
Failing to set it correctly can cause runtime crashes, severe performance degradation, or build-time errors (such as
`CUDA Error: no kernel image is available for execution on the device` when executing on a newer GPU).

You can learn the maximum supported architecture of your specific NVIDIA GPU by running the following command:

```bash
nvidia-smi --query-gpu=gpu_name,compute_cap --format=csv
```

It reports the runtime state and identity of GPU card(s) in a system. The `compute_cap` column shows the compute
capability that converts into an architecture code. For example:

```text
name, compute_cap
NVIDIA RTX 5000 Ada Generation Laptop GPU, 8.9
```

corresponds to architecture 89 that can be specified in a build config:

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DENABLE_CUDA=ON \
  -DCMAKE_CUDA_ARCHITECTURES=89

cmake --build build -j 8
```

Useful architecture values:

- DGX Spark / GB10: `121`
- GH200 / H100 / H200: `90`
- GB200 / B200: `100`
- GB300 / B300: `103`
- RTX 40xx / Ada: `89`
- RTX 5000 / Ada: `89`
- RTX 50xx / Blackwell client GPUs: `120`

Check the resulting build cache:

```bash
grep -nE '^CMAKE_CUDA_ARCHITECTURES|^ENABLE_CUDA|^MCPU|^CMAKE_BUILD_TYPE' \
  build/CMakeCache.txt
```

Expected DGX Spark values:

```text
CMAKE_BUILD_TYPE:STRING=Release
CMAKE_CUDA_ARCHITECTURES:UNINITIALIZED=121
ENABLE_CUDA:BOOL=ON
MCPU:STRING=neoverse-v2
```

## Build For DGX Spark

DGX Spark / GB10 uses an ARM CPU complex with Cortex-X925 and Cortex-A725 cores. GCC 13.3 on Ubuntu 24.04 does not know
these exact core names, so the build uses `-DMCPU=neoverse-v2` as a practical ARMv9/SVE2/BF16/I8MM-compatible
workaround. It is correct and much better than silently falling back to generic ARMv8 code, but it is not perfectly
tuned for the GB10 cores. CUDA acceleration is opt-in at configure time; pass `-DENABLE_CUDA=ON` and an explicit
`CMAKE_CUDA_ARCHITECTURES` value for the target GPU.

Configure and build:

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DENABLE_CUDA=ON \
  -DCMAKE_CUDA_ARCHITECTURES=121 \
  -DMCPU=neoverse-v2

cmake --build build -j 8
```

The CPU reference paths in the benchmark examples below are compiled from the same Release build as the CUDA paths. In
the `cmake` configuration above (the build used to produce the sample numbers in this README), the CPU objects were
compiled with `-mcpu=neoverse-v2 -O3 -DNDEBUG -fno-trapping-math -fno-math-errno` and the CUDA objects were built for
`sm_121`. On the GCC 13.3 toolchain used for the DGX Spark measurements, `-mcpu=native` does not emit a useful GB10 CPU
target and `-mcpu=cortex-x925` / `-mcpu=cortex-a725` are not supported, so `-mcpu=neoverse-v2` is the best confirmed GCC
target flag for these sample numbers.

## Run A CUDA gNB Profile

Start from an in-tree gNB configuration under `configs/`, adapt it for the deployment's core network, radio, band,
bandwidth, antenna count, and timing.

All CUDA acceleration mode selectors default to `auto`, which automatically enables GPU acceleration whenever the build
and runtime support it. You do not need to add any of the options from the next section to turn acceleration on; they
are only needed to force or disable a specific path. The sample `configs/gnb_rf_b200_tdd_n78_20mhz.yml` config leaves
them out entirely and still runs accelerated.

Run the performance tuning script once per boot before launching the gNB (see
[Performance Tuning](#performance-tuning)):

```bash
./scripts/ocudu_performance
```

Example run from the repository checkout:

```bash
./build/apps/gnb/gnb \
  -c configs/gnb_rf_b200_tdd_n78_20mhz.yml
```

Configuration is validated at startup; an invalid config fails fast with an explanatory error before the radio is
brought up.

## YAML Configuration Options

All operator-facing acceleration mode selectors accept the same values and default to `auto`, so any selector left out
of the config behaves as `auto`:

- `auto`: apply the component's runtime policy when acceleration is available. This is the default for every selector
  below, but a policy can still prefer the host path (notably PDSCH on a discrete CUDA device).
- `enabled`: require the accelerated path and fail configuration if it cannot be used.
- `disabled`: force the CPU path, or an explicitly configured non-CUDA hardware path where applicable.

Upper-PHY options under `expert_phy`:

| Option                         | Values                        | Effect                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| ------------------------------ | ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `pusch_acceleration_mode`      | `auto`, `enabled`, `disabled` | Selects the CUDA resident PUSCH demodulator/decoder path when available. The GPU channel estimator follows `pusch_channel_estimator_td_strategy` (default `interpolate`), as the CPU estimator does.                                                                                                                                                                                                                                              |
| `ul_cuda_visible_grid_mode`    | `auto`, `managed`, `pinned`   | Selects UL resource-grid memory. `auto` uses managed memory where the CPU and GPU share it (integrated GPUs such as DGX Spark and Jetson Thor, and fully coherent links such as GH200/GB200 NVLink-C2C) and pinned host memory on discrete PCIe GPUs; `managed` requires a CUDA managed grid suitable for direct OFH-to-PUSCH GPU processing.                                                                                                     |
| `srs_acceleration_mode`        | `auto`, `enabled`, `disabled` | Selects the CUDA SRS estimator when available.                                                                                                                                                                                                                                                                                                                                                                                                    |
| `pdsch_acceleration_mode`      | `auto`, `enabled`, `disabled` | Selects the CUDA PDSCH block processor when the PDSCH processor type is `auto` or `flexible`. On a discrete CUDA device, `auto` prefers host unless the downlink grid is placed in managed memory (`dl_cuda_visible_grid_mode: managed`, or `auto` on a fully coherent platform) or `OCUDU_PDSCH_AUTO_ENABLE_DISCRETE=1`; use `enabled` to require CUDA. With a managed downlink grid the GPU PDSCH maps its symbols into the grid on the device. |
| `prach_acceleration_mode`      | `auto`, `enabled`, `disabled` | Selects the CUDA upper-PHY PRACH detector when available.                                                                                                                                                                                                                                                                                                                                                                                         |
| `pdsch_acceleration_nof_lanes` | `0` or positive integer       | `0` uses the default lane policy; non-zero values bound concurrent accelerated PDSCH lanes.                                                                                                                                                                                                                                                                                                                                                       |
| `ldpc_decoder_algorithm`       | `auto`, `boxplus`, `min_sum`  | Selects the CUDA LDPC decoder algorithm. `auto` chooses the lower-latency algorithm for the current codeblock batch.                                                                                                                                                                                                                                                                                                                              |

Split-8 SDR lower-PHY options under `ru_sdr.expert_cfg`:

| Option                                         | Values                        | Effect                                                                                                                                                                                                                                                                                                                        |
| ---------------------------------------------- | ----------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `low_phy_tx_acceleration_mode`                 | `auto`, `enabled`, `disabled` | Selects CUDA lower-PHY TX baseband processing. The modulator reads the downlink grid directly on the device only on fully coherent parts (GH200 class); elsewhere, including GB10 and discrete GPUs, it stages the host grid every slot and logs `Lower-PHY TX GPU path selected: host resource-grid staging fallback.` once. |
| `low_phy_rx_acceleration_mode`                 | `auto`, `enabled`, `disabled` | Selects CUDA PUxCH RX OFDM demodulation.                                                                                                                                                                                                                                                                                      |
| `low_phy_prach_demodulation_acceleration_mode` | `auto`, `enabled`, `disabled` | Selects CUDA PRACH OFDM demodulation in the lower PHY.                                                                                                                                                                                                                                                                        |

Split-7.2 Open Fronthaul option under `ru_ofh`:

| Option                          | Values                        | Effect                                                                         |
| ------------------------------- | ----------------------------- | ------------------------------------------------------------------------------ |
| `compression_acceleration_mode` | `auto`, `enabled`, `disabled` | Selects CUDA OFH IQ compression/decompression for supported compression types. |

The example below sets explicit values only to illustrate the syntax. Omitting any key leaves it at `auto`, which
follows the component policy described above. Use `enabled` when deployment validation must fail rather than fall back.

```yaml
ru_sdr:
  expert_cfg:
    low_phy_tx_acceleration_mode: auto
    low_phy_rx_acceleration_mode: auto
    low_phy_prach_demodulation_acceleration_mode: auto

expert_phy:
  pusch_acceleration_mode: enabled
  ul_cuda_visible_grid_mode: managed
  srs_acceleration_mode: enabled
  pdsch_acceleration_mode: enabled
  prach_acceleration_mode: disabled
  pdsch_acceleration_nof_lanes: 0
  ldpc_decoder_algorithm: auto

ru_ofh:
  compression_acceleration_mode: auto
```

Low-level `OCUDU_*` environment variables are profiling hooks unless a launch script documents them explicitly. Prefer
the YAML options above for normal operation.

Useful environment hooks:

| Variable                                | Values                                           | Effect                                                                                                                                                                                                                                                                                                                                                                                           |
| --------------------------------------- | ------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `OCUDU_CUDA_VISIBLE_GRID`               | `managed`, `pinned`, `auto`, or unset            | Global CUDA-visible resource-grid override. Prefer the YAML option for UL application configuration.                                                                                                                                                                                                                                                                                             |
| `OCUDU_DL_CUDA_VISIBLE_GRID`            | `managed`, `pinned`, `auto`, or unset            | Direction-specific DL resource-grid override.                                                                                                                                                                                                                                                                                                                                                    |
| `OCUDU_UL_CUDA_VISIBLE_GRID`            | `managed`, `pinned`, `auto`, or unset            | Direction-specific UL resource-grid override used when the YAML mode is `auto`.                                                                                                                                                                                                                                                                                                                  |
| `OCUDU_CUDA_VISIBLE_GRID_PREFETCH`      | `1`, `0`, `true`, `false`, `on`, `off`           | Prefetches a managed resource grid to the device before each GPU mapping and back to the host before each host access. Defaults to on only where the GPU migrates managed pages (discrete GPUs with a forced managed grid); off on GB10, Jetson Thor and GH200, where the GPU reaches the pages in place and each call only costs driver time on the producer thread.                            |
| `OCUDU_PDSCH_DIRECT_DEVICE_GRID`        | `1`, `0`, `true`, `false`, `on`, `off`           | Enables or disables the direct CUDA-visible PDSCH grid writer. The GB10 OTA path defaults to enabled where available.                                                                                                                                                                                                                                                                            |
| `OCUDU_PDSCH_DIRECT_GRID_ENCODE`        | `1`, `0`, `true`, `false`, `on`, `off`           | Enables fused PDSCH encode-direct-to-grid. Keep enabled for isolated PDSCH latency benchmarks; disable for sustained multi-sector full-gNB runs when DL and UL GPU work contend.                                                                                                                                                                                                                 |
| `OCUDU_DU_LOW_PDSCH_EXECUTOR_MAX_BATCH` | positive integer or unset                        | Caps the DU-low PDSCH executor fork-limiter batch size. Use `1` for sustained multisector GPU runs to avoid long PDSCH bursts monopolizing worker threads. Defaults to the upstream batch size.                                                                                                                                                                                                  |
| `OCUDU_DU_LOW_PDSCH_EXECUTOR`           | `rt`, `non-rt-high`, `non-rt-medium`             | Routes sustained full-gNB PDSCH data-processing tasks to a different main-pool executor queue. Defaults to `rt`; `non-rt-medium` is useful for GB10 5-sector stress testing where PDSCH and PUSCH need fairer sharing.                                                                                                                                                                           |
| `OCUDU_DU_LOW_EXTRA_DL_RG`              | non-negative integer or unset                    | Adds extra downlink resource grids per cell without changing PHY processing delay. Use this for sustained multi-sector dummy-RU stress when DL grid release jitter causes pool misses.                                                                                                                                                                                                           |
| `OCUDU_PDSCH_CUDA_STREAM_PRIORITY`      | `normal`, `high`, `low`                          | Overrides PDSCH CUDA stream priority for A/B testing. Defaults to normal.                                                                                                                                                                                                                                                                                                                        |
| `OCUDU_PUSCH_CUDA_STREAM_PRIORITY`      | `normal`, `high`, `low`                          | Overrides PUSCH CUDA stream priority for A/B testing. Defaults to normal.                                                                                                                                                                                                                                                                                                                        |
| `OCUDU_CUDA_DEVICE_SCHEDULE`            | `yield`, `blocking`, `spin`                      | How a blocking CUDA wait behaves in the process: yield between polls (default), sleep on the driver until the work completes, or spin. With `OCUDU_CUDA_SYNC_BLOCKING=1`, `blocking` frees the waiting core entirely; measured per-slot PUSCH latency is unchanged on the GB10.                                                                                                                  |
| `OCUDU_CUDA_SYNC_SLEEP_US`              | 0-1000, microseconds                             | Sleep between the polls of a GPU wait once it has polled continuously for 20 us. Defaults to 10; `0` polls continuously; other values select the default. The per-symbol polling loops of the lower-PHY transmit and receive paths and of the Open Fronthaul decompression do not use it and poll continuously. No effect with `OCUDU_CUDA_SYNC_BLOCKING=1` or `OCUDU_CUDA_SYNC_SPIN_US`.        |
| `OCUDU_OFH_COMPRESSION_IMPL`            | `cuda`, `gpu`, `cpu_auto`, `cpu`, `host`, `neon` | Implementation-selection override for both OFH TX compression and RX decompression.                                                                                                                                                                                                                                                                                                              |
| `OCUDU_OFH_TX_COMPRESSION_IMPL`         | same as above                                    | Implementation-selection override for OFH TX compression only.                                                                                                                                                                                                                                                                                                                                   |
| `OCUDU_OFH_RX_COMPRESSION_IMPL`         | same as above                                    | Implementation-selection override for OFH RX decompression only.                                                                                                                                                                                                                                                                                                                                 |
| `OCUDU_PUSCH_ACCELERATION_TIMING`       | `1`, `0`, `true`, `false`, `on`, `off`           | Enables the resident PUSCH per-stage timing breakdown printed by the integration benchmarks. Total latency is still measured without it.                                                                                                                                                                                                                                                         |
| `OCUDU_PUSCH_ENABLE_ACCELERATED_UCI`    | `1`, `0`, `true`, `false`, `on`, `off`           | Opts into resident PUSCH HARQ/CSI Part 1 demux/decode. Leave unset for OTA unless that path is under test.                                                                                                                                                                                                                                                                                       |
| `OCUDU_LDPC_DIRECT_RM`                  | `1`, `0`                                         | Enables the fused rate-dematch + LDPC decode path for BG1/Z=384 transport blocks (default enabled).                                                                                                                                                                                                                                                                                              |
| `OCUDU_LDPC_DIRECT_RM_MIN_CBS`          | positive integer                                 | Minimum codeblock count for the fused path. Defaults to `1`: the two-codeblock half2 kernel measured faster than the separate dematch path at every codeblock count on GB10.                                                                                                                                                                                                                     |
| `OCUDU_LDPC_DIRECT_SPLIT`               | `1`, `0`                                         | Selects the two-codeblocks-per-block half2 fused kernel (`ldpc_decoder_split_bg1.cuh`, default) or the previous one-codeblock-per-block fused kernel for A/B comparison.                                                                                                                                                                                                                         |
| `OCUDU_MIMO_LSE_FUSED`                  | `1`, `0`                                         | Selects the fused MIMO LSE + OCC + FD-smoothing + interpolation kernel (default) or the separate LSE and smoothing kernels for A/B comparison.                                                                                                                                                                                                                                                   |
| `OCUDU_MIMO_EQ_TILED`                   | `1`, `0`                                         | Selects the tiled MIMO equaliser and demapper (one block per PRB, estimates staged in shared memory, default) or the per-RE kernels for A/B comparison.                                                                                                                                                                                                                                          |
| `OCUDU_PDSCH_FUSED_TB_ENCODE`           | `1`, `0`                                         | Selects the fused transport-block encode kernel for the lifting size 384 (segmentation, distributed TB CRC, CB CRC and word-level LDPC encoding in one launch per transport block, default) or the separate TB CRC, segmentation and encoder launches for A/B comparison. Other lifting sizes always use the separate launches.                                                                  |
| `OCUDU_PDSCH_DMRS_GPU`                  | `1`, `0`                                         | Generates and maps the PDSCH DM-RS on the device when the PDSCH is accelerated into a managed downlink grid (default): one kernel per PDSCH writes the CDM-weighted, precoded DM-RS into the device grid after the data, replacing the host generation, precoding and grid writes. `0` keeps the host DM-RS processor. Sidecar device grids and per-PRG precoding always use the host processor. |
| `OCUDU_LOWPHY_RX_FUSED_DEMOD`           | `1`, `0`                                         | Selects the fused split-8 RX demodulation kernel (cyclic-prefix removal, DFT and grid extraction in one launch, default) or the load, VkFFT and extract kernels for A/B comparison. The fused kernel covers the DFT sizes 2^k and 3 x 2^k from 128 to 8192 that fit the device's shared memory (up to 6144 on the GB10); other sizes always use VkFFT.                                           |
| `OCUDU_LOWPHY_TX_FUSED_MOD`             | `1`, `0`                                         | Selects the fused split-8 TX modulation kernel (grid mapping with beam combining, IDFT, cyclic prefix, scaling, clipping and sc16 quantisation in one launch per slot, default) or the prepare, VkFFT and post-process kernels for A/B comparison. Same DFT-size coverage as the RX kernel.                                                                                                      |
| `OCUDU_LOWPHY_TX_DIRECT_OUTPUT`         | `1`, `0`                                         | The TX modulation kernel writes the samples straight into the registered host output buffer instead of device memory copied afterwards. Default on for integrated devices (GB10, GH200, Thor), off for discrete GPUs.                                                                                                                                                                            |
| `OCUDU_LOWPHY_PRACH_FUSED_DEMOD`        | `1`, `0`                                         | Selects the fused PRACH demodulation kernel (symbol load, DFT and extraction of every frequency-domain occasion in one launch, default) for the short preamble formats, whose DFT sizes fit shared memory; the long formats always use VkFFT.                                                                                                                                                    |
| `OCUDU_LOWPHY_PRACH_ZERO_COPY_STAGING`  | `1`, `0`                                         | The PRACH kernels read the pinned staging slot of the occasion through its device mapping instead of a host-to-device copy. Default on for integrated devices.                                                                                                                                                                                                                                   |
| `OCUDU_OFH_REGIONS_PRB_PARALLEL`        | `1`, unset                                       | Selects the previous one-thread-per-PRB kernel for the receiver's batched Open Fronthaul decompression instead of the one-thread-per-RE kernel, for A/B comparison.                                                                                                                                                                                                                              |
| `OCUDU_PRACH_ACCELERATION_ASYNC_WARMUP` | `1`, `0`                                         | `1` (default) hands PRACH occasions of a shape whose GPU plan is not yet compiled to the CPU detector while a helper thread compiles it; `0` compiles on the calling thread. The PRACH benchmark sets `0` so its GPU rows measure the detector rather than the CPU fallback.                                                                                                                     |
| `OCUDU_LDPC_SPLIT_TRACE`                | `1` or unset                                     | `pusch_resident_decode_gpu_benchmark` only: prints the per-phase device timestamps (pre-fill, soft-bit load, first iteration, CRC, output) of the last fused decode launch.                                                                                                                                                                                                                      |

Current production support boundaries:

- PUSCH and PDSCH startup validators on this dev rebase currently accept normal CP-OFDM Type-1 DM-RS. Some standalone
  CUDA benchmarks can exercise Type-2 DM-RS kernels, but treat that as benchmark coverage until the product validators
  and OTA path enable it.
- Resident PUSCH SCH acceleration is intended for 1, 2, 3, or 4 layers and 1, 2, 4, or 8 RX ports, with no UCI by
  default. Resident UCI is limited to HARQ/CSI Part 1 and remains opt-in; CSI Part 2 keeps the host path.
- Transform-precoded PUSCH is limited to one layer in the resident path. It is useful for Msg3-style smoke coverage, but
  non-transform Type-1 DM-RS remains the primary latency and sensitivity target for the bring-up platform.
- HARQ retransmissions always decode on the host LDPC path (`decode_batch` with `new_data=false`), soft-combining with
  the rate-matching buffer of the HARQ process. Because a resident first transmission keeps its dematched LLRs on the
  device, the decoder exports them into that buffer when the resident transport block fails its CRC
  (`export_resident_softbits`, fp16 device LLRs on the demodulator's x4 host scale, punctured 2Z prefix skipped). If the
  backend cannot export (direct rate-match→LDPC kernel, used for ≥32 codeblocks by default — tunable via
  `OCUDU_LDPC_DIRECT_RM_MIN_CBS`, or disabled with `OCUDU_LDPC_DIRECT_RM=0`), the buffer is zeroed so the retransmission
  decodes on its own instead of against stale soft bits of an unrelated transport block. Before this, OTA
  retransmissions on the reference cell failed at 94% while the same bursts decoded standalone;
  `pusch_codeblock_decoder_cuda_batch_test` pins the export against the host rate dematcher.
- PDSCH direct device-grid mapping supports one-layer allocations and multi-layer identity-style allocations where the
  number of layers equals the number of ports. Other precoding layouts use the host resource-grid writer.
- `pusch_e2e_sensitivity_sweep` currently uses a host resource grid, so it validates BLER parity but not the direct
  CUDA-visible RX-grid path. Use `pusch_e2e_pipeline_test --rx-device-grid direct-managed --require-gpu-resident` for
  producer-event ordering, direct-grid enforcement and latency coverage.

## Support of multi-GPU hosts

A single, externally configurable option `nvcuda_device_id` threads from operator config down into every
CUDA-accelerated component (default `0`). The option is registered in `ocudu_o_du_low_unit_helpers`, so any executable
that links the DU-low config unit gets it.

It can be set in YAML via `du_low` -> `expert_phy` -> `nvcuda_device_id`:

```yaml
du_low:
  expert_phy:
    nvcuda_device_id: 2 # using GPU device ID=2
```

Then run `gnb -c your_config.yml`. The CLI flag `expert_phy --nvcuda_device_id <N>` populates the same field and
overrides the YAML value when both are given.

The following applications support `nvcuda_device_id`:

- `apps/du_low/odu_low`
- `apps/du/odu`
- `apps/gnb/gnb`

Example: running gNB on a multi-GPU host with GPU device ID 2:

```bash
sudo apps/gnb/gnb -c /path/to/configfile.yaml expert_phy --nvcuda_device_id 2
```

## Performance Tuning

Run the repository tuning script before latency or sensitivity capture:

```bash
./scripts/ocudu_performance
```

For a non-interactive run with the default yes responses:

```bash
printf '\n\n\n' | ./scripts/ocudu_performance
```

Output from the DGX Spark run:

```text
Scaling governor set to performance
Disabled DRM KMS polling
net.core.wmem_max = 33554432
net.core.rmem_max = 33554432
net.core.wmem_default = 33554432
net.core.rmem_default = 33554432
Tweaked network buffer sizes
```

### Multi-sector capacity on DGX Spark

Dummy-RU full gNB, 100 MHz TDD (7 DL, 1 special, 2 UL slots per 5 ms), 4T4R, one full-buffer test UE per cell at rank 4
and MCS 27 on the downlink and one layer on the uplink, every accelerated stage on the GPU. Every cell delivers what the
scheduler offers, 1.40 Gbps down and 110 Mbps up, with no transport-block errors, up to the sector counts below. "Late
DL" counts downlink slots the dummy RU reported late, per million slots.

| Sectors | Main pool                       | Late DL (ppm)             | PDSCH mean | PUSCH mean | GPU busy | gNB CPU   |
| ------- | ------------------------------- | ------------------------- | ---------- | ---------- | -------- | --------- |
| 4       | 10 threads, cores 5-9 and 15-19 | 20                        | 87 us      | 450 us     |          | 3 cores   |
| 6       | 10 threads, cores 5-9 and 15-19 | 40                        | 120 us     | 1.0 ms     | 63 %     | 3 cores   |
| 7       | 10 threads, cores 5-9 and 15-19 | 8 500, 2 % of blocks lost | 131 us     | 1.4 ms     |          |           |
| 7       | 18 threads, cores 2-19          | 95                        | 175 us     | 1.1 ms     | 70 %     | 7 cores   |
| 8       | 18 threads, cores 2-19          | 160                       | 199 us     | 1.4 ms     | 78 %     | 7.5 cores |
| 9       | 18 threads, cores 2-19          | 380-540                   |            |            | 72 %     |           |

Above six sectors the main pool must span the whole machine: with ten threads the tasks of seven cells queue behind each
other at the slot boundary, where every cell's PDSCH and PUSCH arrive together, and the downlink runs late. With
round-robin pinning the Cortex-A725 cores (10-19) run at 80 % while the Cortex-X925 cores run at 30-45 %, so the slow
cores set the limit. Nine sectors run every cell at rate (about 1 530 downlink blocks per second per cell, against 1 545
at eight) with no transport-block errors in three 70 s runs, once the GPU waits stop polling back to back
(`OCUDU_CUDA_SYNC_SLEEP_US`); with continuous polling the same runs lost 0.04-0.35 % of the downlink blocks. The MAC
test mode can still fail to bring a test UE out of its setup, which leaves that cell idle for an attach cycle; that is a
limit of the test harness, not of the PHY.

```yaml
expert_execution:
  affinities:
    main_pool_cpus: 2-19
    main_pool_pinning: round-robin
  threads:
    upper_phy:
      max_pusch_and_srs_concurrency: 18
      max_pdsch_concurrency: 18
    main_pool:
      nof_threads: 18
```

## PUSCH And PDSCH Benchmark Examples

Build the benchmark targets:

```bash
cmake --build build --target \
  pusch_e2e_sensitivity_sweep \
  pusch_e2e_pipeline_test \
  pdsch_gpu_latency_benchmark \
  -j 8
```

The combined CPU/GPU Type-1 DMRS sweep script runs PUSCH sensitivity, PUSCH latency, and PDSCH latency:

```bash
bash scripts/cuda_accel/run_type1_dmrs_ul_dl_gpu_cpu_sweeps.sh \
  --build-dir build \
  --out-dir build/cuda-benchmark-dgx-spark-100mhz-4l \
  --quick \
  --prbs 273 \
  --topologies 4x8 \
  --mcs 20 \
  --pusch-snr-step 1.0 \
  --pusch-frames 100 \
  --pusch-latency-iterations 10 \
  --pdsch-latency-iterations 10 \
  --rx-device-grid managed \
  --resource-grid-memory managed \
  --device-grid-memory managed
```

Example output measured on this DGX Spark using MCS 20 with the `qam64` table for the PUSCH and PDSCH measurements:

```text
PUSCH sensitivity summary
BW      PRB   ULTopo      L  ULPorts    CPU10dB    GPU10dB     Delta
100MHz  273   4L8P        4        8       13.1       13.0      -0.1

PUSCH latency summary
BW      PRB   ULTopo      L  ULPorts    CPU(us)    GPU(us)  Speedup        CPU        GPU Mismatches
100MHz  273   4L8P        4        8    13122.3      618.9    21.20x      10/10      10/10          0

PDSCH latency summary
BW      PRB   DLTopo      L  DLPorts Backend    Avg(us)    P50(us)    P90(us)    P99(us)       Grid
100MHz  273   4L4P        4        4 cpu        626.477    625.043    633.731    633.731       host
100MHz  273   4L4P        4        4 gpu        259.555    186.017    438.082    438.082     direct
```

The resident GPU codeblock decoder (descramble, rate dematch, LDPC, CRC) has its own microbenchmark that encodes a real
transport block on the host and drives the device path in a loop with the per-stage CUDA event timing enabled:

```bash
cmake --build build --target pusch_resident_decode_gpu_benchmark -j 8
build/tests/benchmarks/phy/upper/channel_coding/ldpc/pusch_resident_decode_gpu_benchmark \
  --prb 273 --mcs 20 --mcs-table qam64 --layers 4 --snr 25 --iterations 100
```

`--snr` sets the soft-bit SNR (use 2 to 4 dB to force several LDPC iterations), `--rotate-rnti` regenerates the
scrambling sequence on every decode, and `OCUDU_LDPC_DIRECT_SPLIT=0` selects the previous fused kernel for A/B
comparison.

Direct PUSCH-only examples:

```bash
build/tests/integrationtests/phy/upper/channel_processors/pusch_e2e_sensitivity_sweep \
  --nof_prb 273 --mcs_index 20 --mcs_table 1 \
  --snr_start -5.0 --snr_stop 25.0 --snr_step 1.0 \
  --nof_frames 100 --gpu-type gpu --layers 4 --ports 8 \
  --dmrs-type type1 --dmrs-symbols 2,11 --equalizer mmse

build/tests/integrationtests/phy/upper/channel_processors/pusch_e2e_pipeline_test \
  --prb 273 --sinr 25 --mcs 20 --mcs-table qam64 \
  --iterations 10 --warmup 5 --layers 4 --ports 8 \
  --dmrs-type type1 --dmrs-symbols 2,11 \
  --rx-device-grid managed --quiet
```

`pusch_e2e_pipeline_test --rotate-rnti` alternates the RNTI on every slot, as live multi-UE traffic does, so each slot
regenerates the data scrambling sequence. The sequence is generated asynchronously on the precompute stream into a
four-deep ring and the demodulation kernels wait for it on the device, so a per-slot RNTI change costs about 15 us of
host launch overhead instead of a host synchronisation on the generation kernel.

For broader sweeps, drop `--quick` and select the PRB/topology list:

```bash
bash scripts/cuda_accel/run_type1_dmrs_ul_dl_gpu_cpu_sweeps.sh \
  --build-dir build \
  --out-dir build/type1-dmrs-full \
  --full \
  --prbs 51,106,273 \
  --topologies 1x1,2x4,4x8 \
  --rx-device-grid managed \
  --resource-grid-memory managed \
  --device-grid-memory managed
```

## Open Fronthaul Compression Benchmark

Build and run the OFH benchmark matrix:

```bash
cmake --build build --target ofh_compression_benchmark -j 8

bash tests/benchmarks/ofh/run_ofh_compression_matrix.sh \
  --build-dir build \
  --output-dir build/ofh-compression-dgx-spark \
  --repetitions 200 \
  --symbols 14 \
  --types "bfp" \
  --bandwidths "100" \
  --ports "1 4"
```

The script sweeps BFP bit widths `8, 9, 10, 12, 14, 16`, reports CPU and GPU p50 latency, and writes raw CSV plus
speedup CSV files. The excerpt below highlights 9-bit BFP because it is a common Open Fronthaul configuration.

Example output excerpt measured on this DGX Spark:

```text
CPU/GPU p50 speedups (>1 means GPU faster):
type  bw     port  path               bits      CPU us     GPU us   speedup
bfp   100M   1     rx_decompression   9          389.2       14.6     26.66
bfp   100M   1     tx_compression     9          539.2       14.1     38.24
bfp   100M   4     rx_decompression   9         1335.5       18.4     72.58
bfp   100M   4     tx_compression     9         1502.1       30.9     48.61
```

For a full OFH matrix across compression types, bandwidths, ports, and bit widths:

```bash
bash tests/benchmarks/ofh/run_ofh_compression_matrix.sh \
  --build-dir build \
  --output-dir build/ofh-compression-full \
  --repetitions 1000 \
  --symbols 14 \
  --types "bfp none" \
  --bandwidths "5 10 20 100" \
  --ports "1 2 4"
```

## Validation Run

The test counts below are properties of the configured build rather than of any one machine. Run times are platform
dependent and are not quoted here.

Pass `--no-tests=error` on every one of these commands. `ctest -R` exits 0 when its pattern matches nothing, so a suite
that was built selectively, or a target that failed to build, produces a run that reports success while executing
nothing at all.

Build every target the validation uses first: a target that was not built drops out of a `ctest -R` run.

```bash
cmake --build build -j 8 --target \
  ofdm_demodulator_cuda_test ofdm_prach_demodulator_cuda_test pdxch_baseband_modulator_cuda_test \
  ldpc_encoder_gpu_cpu_test ldpc_decoder_gpu_cpu_test prach_detector_cuda_test prach_detector_geometry_test \
  vkfft_kernel_cache_test pusch_gpu_cpu_comparison_test pdsch_gpu_e2e_test pusch_e2e_pipeline_test \
  pusch_resident_dematch_scramble_test srs_estimator_cuda_test srs_estimator_gpu_latency_benchmark \
  srs_estimator_gpu_sensitivity_sweep srs_estimator_gpu_thread_safety_test ofh_iq_compression_cuda_test \
  pusch_resident_dapp_adapter_test
```

CUDA PHY subset:

```bash
ctest --test-dir build --output-on-failure --no-tests=error -j1 -R \
'^(ofdm_demodulator_cuda_test|ofdm_prach_demodulator_cuda_test|pdxch_baseband_modulator_cuda_test|ldpc_encoder_gpu_cpu_test|ldpc_decoder_gpu_cpu_test|prach_detector_cuda_test|pusch_gpu_cpu_comparison_test|pusch_gpu_cpu_cfo_interpolation_test|pusch_gpu_cpu_sync_sinr_test|pdsch_gpu_e2e_test|pusch_e2e_pipeline_test|pusch_resident_dematch_scramble_test|srs_estimator_cuda_test\.|srs_estimator_gpu_latency_baseline_4x4_n4|srs_estimator_gpu_sensitivity_baseline_4x4_n4)'
```

This registers 16 tests, all of which must pass.

Note the two entries that are easy to omit. `srs_estimator_cuda_test\.` matches the gtest-discovered cases of that
binary, which are named `srs_estimator_cuda_test.<case>`; the bare target name matches none of them under an anchored
pattern. It is the only test that covers SRS estimation on a resource grid without a device snapshot, which is the
ordinary uplink grid on a discrete device. `pusch_gpu_cpu_cfo_interpolation_test` and `pusch_gpu_cpu_sync_sinr_test` are
the only coverage of a CPU/GPU channel estimator configuration mismatch and of the synchronous demodulation path.

OFH CUDA compression reference tests:

```bash
ctest --test-dir build --output-on-failure --no-tests=error -j1 -R '^ofh_iq_compression_cuda/'
```

This registers 16 tests, all of which must pass. The pattern matches the gtest-discovered cases of
`ofh_iq_compression_cuda_test`, so that target has to have been built; the placeholder CMake registers in its place is
named `ofh_iq_compression_cuda_test_NOT_BUILT` and does not match this pattern.

Together, the two subsets cover the field-derived regressions: CPU/GPU PUSCH parity with 400 Hz CFO and time
interpolation, synchronous-path post-equalization SINR, PDSCH grid equivalence for every redundancy version under
limited-buffer rate matching, codebook-precoded PDSCH on host and managed grids, and the OFH compression cases.

Total CUDA-focused tests available in this build:

```bash
ctest --test-dir build -N -R \
'pusch.*(gpu|resident|pipeline|sensitivity)|pdsch.*gpu|srs.*gpu|prach.*cuda|ofdm.*cuda|pdxch.*cuda|ldpc.*gpu'
```

This lists 39 CUDA-focused PHY tests in the configured build.
