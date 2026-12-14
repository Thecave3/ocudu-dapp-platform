<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Open-MPI -->

# Downlink Beamforming dApp

This page documents the two beamforming seams in the OCUDU dApp platform:

1. **Class-A Unified DL Beamformer (`0x0001000b`)** — `include/ocudu/dapp/use_cases/v1/beamformer.h`, for ML-based or algorithmic downlink precoding weight computation and codebook beam selection.
2. **Class-B Scheduler Beam Override (`OCUDU_DAPP_SCHEDULER_ALLOW_BEAM_V1`)** — `include/ocudu/dapp/use_cases/v1/scheduler.h`, allowing a Class-B scheduler dApp to apply per-UE `beam_id` selections (`OCUDU_DAPP_SCHEDULER_INTENT_BEAM_V1`) to single-layer newTx PDSCH grants.

## Class-A DL Beamformer (`0x0001000b`)

### Contract

- **Interface ID:** `OCUDU_DAPP_INTERFACE_BEAMFORMER_V1` (`0x0001000b`, decimal `65547`)
- **Profile (`ocudu_dapp_beamformer_profile_v1`):** declares `max_nof_antennas` (1..64), `max_nof_layers` (1..4), `max_nof_prgs` (1..275), and `mode_mask` (`MODE_WEIGHTS_V1 = 1`, `MODE_BEAM_ID_V1 = 2`, or `3` for both).
- **Inputs (`ocudu_dapp_beamformer_input_v1`):**
  - `channel_matrix` (optional, `FLAG_CHANNEL_VALID_V1`): `CF32 [nof_antennas, nof_tx_ports, nof_prgs]` (e.g., from SRS channel estimation; `nof_prgs = 1` for wideband).
  - `codebook` (optional, `FLAG_CODEBOOK_VALID_V1`): `CF32 [nof_codebook_beams, nof_antennas]` candidate beam weights from the cell's `beam_weights_codebook`.
  - `metadata` (`OCUDU_DAPP_METADATA_BEAMFORMER_V1`): dimensions, `requested_modes`, `flags`, `rnti`, antenna array topology (`nof_panels`, `nof_pols`, `nof_ant_dim1`, `nof_ant_dim2`), and optional scalar CSI (`sinr_db`, `rsrp_db`, `noise_variance`, `cqi`).
- **Outputs (`ocudu_dapp_beamformer_output_v1`):**
  - `weights` (when `MODE_WEIGHTS_V1` is requested): `CF32 [nof_prgs, nof_antennas, nof_layers]`, checked for finiteness and unit norm per PRG/layer when `FLAG_NORMALIZE_WEIGHTS_V1` is set.
  - `beam_ids` (when `MODE_BEAM_ID_V1` is requested): `U16 [nof_prgs, nof_layers]`, checked against `< nof_codebook_beams`.
  - `valid_modes` and advisory `confidence_q16` in `[0, 65536]`.

### Host Adapter and Fallback

`dl_dapp_beamformer` (`include/ocudu/phy/upper/dapp/dl_dapp_beamformer.h`) adapts an activated `OCUDU_DAPP_INTERFACE_BEAMFORMER_V1` hook point and converts selected beams via `to_precoding_and_beamforming_info()` (`make_single_beam_precoding`). Any inactive hook, out-of-profile request, or invalid module output falls back automatically to conventional conjugate MRT weights and/or max-correlation codebook beam selection.

## Class-B Scheduler `beam_id` Override

Enable per-UE DL beam overrides in the DU `dapp:` YAML block:

```yaml
dapp:
  scheduler_allow_beam: true
  scheduler_max_beam_id: 63   # optional upper bound; 0 = unbounded
```

When enabled, the host sets `OCUDU_DAPP_SCHEDULER_ALLOW_BEAM_V1` in `allowed_output_flags`. A Class-B scheduler dApp may set `OCUDU_DAPP_SCHEDULER_INTENT_BEAM_V1` and `beam_id` on DL candidates; validated beam IDs are applied as `make_single_beam_precoding(beam_id)` on single-layer newTx PDSCH grants.

## Reference Implementation

`ocudu-dapp-sdk` ships `ref_beamformer_cpu` (`org.ocudu.reference.beamformer.cpu`, `reference/beamformer/module.cpp`), a CPU reference implementation performing multi-layer Gram-Schmidt-orthogonalized MRT weight computation and max-gain codebook beam selection, designed to be replaced with a learned/ML beamforming model.
