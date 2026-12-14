<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# OCUDU dApp Runtime documentation

Public dApp ABI and schemas **v1**. Canonical host repository:
<https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-platform>. This directory is the **Git-native** (Markdown)
entry point for the optional dApp Runtime and embedded E3 management plane. Doxygen pages under
[`../doxygen/`](../doxygen/) build HTML in the same style as other OCUDU architecture notes.

## Start here

Receiver authors: see the [optional full-receiver symbol-output contract](receiver_symbol_output.md) for constellation
capture without requiring every receiver to produce symbols. For asynchronous output validation and original-worker
retention, see the [opt-in receiver completion extension](receiver_completion.md); production PHY/resource integration
is still required before advertising that capability. The [CUDA control-context boundary](receiver_control_context.md)
describes exact PHY-stream binding, cold lifecycle ownership and its remaining device qualification requirements.

**Read the papers first?** The [architecture and tutorial paper](https://arxiv.org/abs/2609.07843) (arXiv:2609.07843),
the [measured interface study](https://arxiv.org/abs/2609.07805) (arXiv:2609.07805), and the
[GPU-resident CUDA acceleration paper](https://arxiv.org/abs/2608.04338) for the CUDA L1 (arXiv:2608.04338).

**New to the platform? Follow the step-by-step tutorials** — a guided path from an empty vendor repo to an LLM agent
tuning a live cell. No radio needed: the sibling `ocudu-docker/` repo builds everything into a container and ships a
loopback E3 agent the tutorial commands can target.

```bash
# clone the set side by side; the platform repo must be cloned as ocudu/
mkdir ocudu-workspace && cd ocudu-workspace
git clone --recurse-submodules https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-platform.git ocudu   # third_party/asn1c and third_party/libe3 are submodules
git clone https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-sdk.git
git clone https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-quickstart.git ocudu-docker
```

| #   | Tutorial                                                                                                                                         | For                     | Covers                                                                                                           |
| --- | ------------------------------------------------------------------------------------------------------------------------------------------------ | ----------------------- | ---------------------------------------------------------------------------------------------------------------- |
| 0   | [The zero-hardware testbed](tutorial_docker_testbed.md)                                                                                          | everyone                | build the platform in docker; loopback E3 agent; run the tutorial commands radio-free (see its works-here table) |
| 1   | [Stand up a new vendor dApp repo](https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-sdk/-/blob/main/docs/tutorial_new_vendor_repo.md)   | vendors                 | scaffold → build → certify (no keys needed)                                                                      |
| 2   | [Install & load dApps from the gNB YAML](tutorial_install_and_yaml.md)                                                                           | operators / SIs         | lab quickstart (no keys), catalog, `initial_instances`, admission                                                |
| 3   | [Operate dApps with `dappctl`](tutorial_dappctl_operations.md)                                                                                   | operators               | lifecycle, version swap / A/B, deactivate/unload, circuit breakers                                               |
| 4   | [Monitor & tune over the MCP server](https://gitlab.com/ocudu/work_groups/wg2_ai_ran/ocudu-dapp-sdk/-/blob/main/docs/tutorial_mcp_monitoring.md) | operators / researchers | ask the gNB questions and run KPI-driven LLM tuning loops                                                        |
| 5   | [Signing, SBOMs & key management](tutorial_signing_and_trust.md)                                                                                 | vendors + operators     | production trust: what gets signed, the SBOM, trust policy, rotation/revocation, custody                         |
| 6   | [Exposing dApp KPIs & querying over E3](tutorial_dapp_kpis.md)                                                                                   | vendors + operators     | declare metrics in a dApp; read them via dappctl, `ocudu_e3`, a dashboard, or the MCP agent                      |
| 7   | [Your first dApp: standalone Class-C over E3](tutorial_class_c_standalone.md)                                                                    | developers              | Python (or C++) out-of-process dApp: subscribe, decode numpy snapshots, act back — no CUDA, no signing           |
| 8   | [Telemetry deep-dive & data capture](tutorial_telemetry_capture.md)                                                                              | researchers             | all 8 streams, floors & rate model, HDF5 capture, offline PUSCH replay                                           |
| 9   | [Neural-model operations](tutorial_model_operations.md)                                                                                          | vendors + operators     | stage → validate → warm → activate → rollback, generation discipline, live A/B                                   |
| 10  | [Class-B scheduler control](tutorial_class_b_scheduler.md)                                                                                       | vendors + operators     | the ~100 µs contract, allow-flags, evaluation-first ladder, sensing→avoidance                                    |
| 11  | [Troubleshooting runbook](tutorial_troubleshooting.md)                                                                                           | everyone                | symptom → cause → fix, from real failure modes                                                                   |
| 12  | [Capstone: the whole loop](tutorial_capstone.md)                                                                                                 | everyone                | one story through all of it: capture → train → package → shadow → activate → monitor → rollback                  |

New words along the way: the **[glossary](glossary.md)**. Want to extend the platform itself — a new contract, stream,
or operation? Read **[proposing_extensions.md](proposing_extensions.md)**: the registries, the evolution rules, and the
working-code-first path to consensus.

**Or start with [quickstart.md](quickstart.md)** — it walks the whole loop (build → package → catalog → YAML → enable
over E3 → run and verify) and is the authoritative copy of the Class-A CSI / DMRS / wall-budget notes that the other
guides reference. The remaining guides are references for one aspect each:

| Guide                                                                | Audience                                                                                                                                                                                                                                             |
| -------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| [quickstart.md](quickstart.md)                                       | **Start here.** End-to-end: package → catalog → enable/disable → monitor → run and verify                                                                                                                                                            |
| [capabilities.md](capabilities.md)                                   | The complete capability reference: Classes A/B/C, all telemetry streams, every management operation, carriers and clients                                                                                                                            |
| [operations_cookbook.md](operations_cookbook.md)                     | Verified operator recipes: record/replay, A/B via lifecycle, scheduler tuning, RAN control, sensing, channel emulation                                                                                                                               |
| [extension_model.md](extension_model.md)                             | Algorithm authors: packaging, placement, and the host boundary                                                                                                                                                                                       |
| [yaml_configuration.md](yaml_configuration.md)                       | Complete `dapp:` configuration reference                                                                                                                                                                                                             |
| [e3_management.md](e3_management.md)                                 | E3 management operations and client usage                                                                                                                                                                                                            |
| [runtime_catalog.md](runtime_catalog.md)                             | Signed native-package admission without restarting; trust and lifecycle boundaries                                                                                                                                                                   |
| [pusch_routing.md](pusch_routing.md)                                 | Several CE/EQ/RX dApps active at once, each UE's PUSCH routed to one of them or to the stock receiver over E3                                                                                                                                        |
| [srs_channel_estimator.md](srs_channel_estimator.md)                 | The Class-A SRS channel estimator: contract, backends, profile, metrics, datasets from `srs.channel`                                                                                                                                                 |
| [prach_detector.md](prach_detector.md)                               | The Class-A PRACH detector: contract, backends, profile, enabling it in a gNB, metrics                                                                                                                                                               |
| [pucch_detector.md](pucch_detector.md)                               | The Class-A PUCCH detector: contract for formats 0 to 4, backends, profile, enabling it in a gNB, metrics                                                                                                                                            |
| [beamformer.md](beamformer.md)                                       | The Class-A DL beamformer (`0x0001000b`) and Class-B scheduler `beam_id` override: contract, fallback, and reference dApp                                                                                                                            |
| [channel_emulator.md](channel_emulator.md)                           | The Class-A channel emulator at the radio-unit seam: contract, both splits, backends, profile, enabling it                                                                                                                                           |
| [receiver_metric_qualification.md](receiver_metric_qualification.md) | Comparable CUDA receiver metrics, scheduler adaptation counters, and controlled OTA qualification                                                                                                                                                    |
| [e3_wire.md](e3_wire.md)                                             | Carriers (local socket, E3AP over SCTP), the shared E3AP grammar and its capabilities, procedures, telemetry streams, interop notes                                                                                                                  |
| [e3_alignment.md](e3_alignment.md)                                   | Why E3AP is one grammar shared with libe3: decisions, credits per party, the RAN function identifier registry, the append-only rule, how to propose an addition                                                                                      |
| [e3_system_design.md](e3_system_design.md)                           | Runtime architecture, timing classes, composition                                                                                                                                                                                                    |
| [security_model.md](security_model.md)                               | Trust, containment, admission, and class-specific failure behavior                                                                                                                                                                                   |
| [api_compatibility.md](api_compatibility.md)                         | ABI/schema stability and platform qualification                                                                                                                                                                                                      |
| [release_checklist.md](release_checklist.md)                         | Required public-release evidence and gates                                                                                                                                                                                                           |
| [known_limitations.md](known_limitations.md)                         | Explicit limitations and pending platform evidence                                                                                                                                                                                                   |
| [seams.md](seams.md)                                                 | Typed RAN seams: compiled-in observation points, their cost, the catalogue and its mapping to the Janus hooks                                                                                                                                        |
| [slot_timing.md](slot_timing.md)                                     | Slot clock, slot snapshots, slot mailbox with target slots, slot actor                                                                                                                                                                               |
| [e3_data_channel.md](e3_data_channel.md)                             | Bulk data by reference: the data channel protocol (token, file descriptors), sealed read-only regions shared by all subscribers, quotas, leases, the container layout, GPU consumers, measurements, what a libe3 dApp implements, the E2 design note |
| [e3_ran_functions.md](e3_ran_functions.md)                           | E3 RAN functions: the interface, the function table (10, 11, 15, 17), slot timing over E3, how to add a function                                                                                                                                     |

## Doxygen pages (HTML via `cmake --target doxygen`)

The Markdown set in this directory is the normative, Git-rendered prose; the Doxygen pages are condensed HTML companions
of the same material that link into the API reference (`\ref ocudu::dapp::...`). When they disagree, the Markdown and
the code win; each `.dox` page names its Markdown companion at the top.

| Page                        | File                            |
| --------------------------- | ------------------------------- |
| `dapp_quickstart`           | `dapp_quickstart.dox`           |
| `dapp_operations`           | `dapp_operations.dox`           |
| `dapp_observability`        | `dapp_observability.dox`        |
| `dapp_release_provisioning` | `dapp_release_provisioning.dox` |
| `e3_management`             | `e3_management.dox`             |
| `e3_wire`                   | `e3_wire.dox`                   |
| `e3_system_design`          | `e3_system_design.dox`          |

```bash
cmake --build <ocudu-build> --target doxygen
# open <build>/docs/doxygen/html/index.html
# or: docker compose -f docs/docker-compose.yml up
```

## Normative schemas

| Schema                                                  | Role                                                                                                                                                                                                               |
| ------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `schemas/e3/e3sm-ocudu-dapp-mgmt-v1.asn1`               | Management service model (APER)                                                                                                                                                                                    |
| `schemas/e3/e3ap-shared-1.0.0.asn1`                     | E3AP for the SCTP carrier: the grammar shared with libe3 (libe3 0.6.0's E3AP 1.0.0 root and additions, plus the additions proposed to libe3), APER; Protobuf form in `schemas/e3/protobuf/e3ap-shared-1.0.0.proto` |
| `schemas/e3/protobuf/e3ap-shared-1.0.0.proto`           | The same messages in Protobuf                                                                                                                                                                                      |
| `schemas/e3/e3sm-ocudu-telemetry-v1.asn1`               | Telemetry service model: PUSCH/SRS/DM-RS records, PUSCH grid, gNB JSON                                                                                                                                             |
| `schemas/e3/e3sm-isac-v1.asn1`                          | Sensing service model E3SM-ISAC: products and tasks ([e3sm_isac.md](e3sm_isac.md)). NVIDIA L1-KPM / cuSense, identifier by identifier, on the shared model: [nvidia_l1kpm_alignment.md](nvidia_l1kpm_alignment.md) |
| `schemas/e3/e3sm-ocudu-dapp-mgmt-carrier-v1.asn1`       | Management RAN-function capability advertisement                                                                                                                                                                   |
| `schemas/e3/e3sm-ocudu-ran-events-v1.asn1`              | RAN events service model (function 17): seam records and slot snapshot                                                                                                                                             |
| `schemas/e3/e3sm-rc-v1.asn1`                            | E3SM-RC (function 15): slice-level PRB quota of E2SM-RC as a slot-targeted control                                                                                                                                 |
| `schemas/dapp/package-manifest-v1.schema.json`          | Package manifest                                                                                                                                                                                                   |
| `schemas/dapp/package-signature-v1.schema.json`         | Detached signature sidecar                                                                                                                                                                                         |
| `schemas/dapp/package-trust-policy-v1.schema.json`      | Offline trust policy                                                                                                                                                                                               |
| `schemas/dapp/package-spdx-sbom-profile-v1.schema.json` | SBOM profile                                                                                                                                                                                                       |
| `schemas/dapp/class-c-publication-v1.fbs`               | Class-C process metadata                                                                                                                                                                                           |
| `schemas/dapp/*-report-v1.schema.json`                  | Qualification / evidence reports                                                                                                                                                                                   |

## Python client

`python/ocudu_e3` is a standard-library plus `asn1tools` client for the E3AP carrier (setup, telemetry subscriptions
with fragment reassembly, management control) and a decoder for the packed telemetry records of the pull path. The
`E3Client` class also exposes the management operations directly — `inventory()`, `health()`, `metrics()`,
`incidents()`, `cell_info()` (served cells and RAN-control capabilities) — and `ocudu_e3.management` builds `ranControl`
requests (UE release/handover, RF gain). Run `python3 -m ocudu_e3 --help`; see
[`../../python/README.md`](../../python/README.md).

## Out-of-tree SDK

Authors build packages against the installed `OCUDUDAppSDK` package using the standalone **ocudu-dapp-sdk** repository:

- the six working reference dApps are intended to be extended with stronger algorithms;
- keep the reference lifecycle, validation, memory/stream, metrics, and host-authority shell;
- replace the CE/EQ/RX, scheduler, spectrum, or SRS/ISAC algorithm core;
- Markdown: `docs/ocudu_dapp_quickstart.md`, class authoring guides
- Doxygen: `docs/doxygen/` (`cmake --target doxygen` in the SDK build)

## Tools

| Tool                                  | Role                                                                                                                                                                                                                                                              |
| ------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ocudu-dappctl`                       | C++ local E3 client                                                                                                                                                                                                                                               |
| `apps/tools/dappctl/ocudu_dappctl.py` | Python/JSON E3 client; local socket (`--socket`, default `/run/ocudu/dapp-management.sock`, env `OCUDU_DAPP_E3_SOCKET`) or E3AP SCTP (`--sctp host:port`, env `OCUDU_DAPP_E3_SCTP`); `codec-self-test` verifies the APER codec against independent golden vectors |
| `ocudu-dapp-package`                  | Offline keygen / sign / trust / inspect                                                                                                                                                                                                                           |
| `ocudu-dapp-preflight`                | Disposable native preflight helper                                                                                                                                                                                                                                |

Build flags: `-DENABLE_DAPP=ON` and typically `-DENABLE_E3=ON`. Without a `dapp:` YAML block the modem path remains
unchanged even when the feature is compiled in. See [quickstart.md](quickstart.md) § Run and verify for a minimal
enable-and-check recipe (`ctest -R dapp`, `python3 -m ocudu_e3 catalog`,
`ocudu_dappctl.py --sctp 127.0.0.1:36423 inventory`).

## libe3 interoperability

OCUDU's E3AP grammar is the one shared with [libe3](https://github.com/wineslab/libe3) (Northeastern University): libe3
0.6.0's E3AP 1.0.0 module with further additions appended behind its extension markers, in APER or Protobuf, on one
port. There is no profile: a dApp states capabilities at setup, and a peer that states none, such as an unmodified libe3
0.6.0 dApp, is sent only what libe3's own grammar has (see [libe3 peers](e3_wire.md#libe3-peers) and
[e3_alignment.md](e3_alignment.md)). `tests/interop/libe3` builds libe3 0.6.0 from the `third_party/libe3` submodule
twice, as it is upstream and with the proposed shared-grammar series, and drives a real libe3 dApp through complete
sessions against the agent over libe3's own SCTP and ZMQ links; libe3's own encoder output is pinned as byte-exact
vectors in the default build. Configure with `-DOCUDU_DAPP_LIBE3_INTEROP=ON`, run `ctest -R dapp_e3ap_libe3`, and build
the `libe3_interop_report` target for the gate's Markdown/PDF report (`build/dapp-interop-report/`);
[tests/interop/libe3/README.md](../../tests/interop/libe3/README.md) describes the two variants, the proposed series and
the report.

## Class-A equalizer CSI and DMRS notes (host)

See [quickstart.md](quickstart.md) § Class-A equalizer health under UL traffic — the authoritative copy of the post-EQ
SINR, `dmrs.reserved[0]` and soft wall-budget notes (demodulator 2000 µs, channel estimator 800 µs).

Architecture decision log: `dapp-architecture-design/design_refinements.md` (§2026-07-16).

## Offline PUSCH replay

`ocudu-pusch-replay` (`apps/tools/pusch_replay`) decodes a PUSCH burst recorded over E3 (`pusch.symbols` with its
`PuschGrantParameters`) using the gNB's own demapper, descrambler, UL-SCH demultiplexer and LDPC decoder and compares
the transport-block CRC with the verdict the gNB reported. Bursts are exported from a recorder HDF5 with the SDK's
`export_pusch_burst.py`. See `e3_wire.md`, section "Decoding recorded PUSCH bursts offline".
