<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# dApp release known limitations

- Historical binary compatibility can be tested only after the first public ABI/toolkit fixture is frozen.
- GH200 and RTX 4090 claims require native reports produced on those platforms; lack of local hardware is not a passing
  result.
- Final GB10 Class A and Class B qualification reports must meet explicit deadline and authority policies before the
  release tag.
- OTA qualification requires a stable RF and UE baseline. Radio-link failures without correlated dApp incidents do not
  establish a dApp regression.
- Reference dApps are extensible, validated starting implementations; their included algorithms are not claims of
  universally optimal PHY, scheduler, spectrum, or sensing performance.
- In-process native modules remain fully trusted code. Preflight and runtime containment reduce failure impact but are
  not a security sandbox.
- Class C process mode is bounded fault containment, not hostile multi-tenant isolation. Python examples are
  research/authoring conveniences outside the production real-time path.
- E3 over SCTP authenticates its peers only with DTLS (`e3ap_sctp.security.dtls`), which needs OpenSSL built with SCTP
  support (distribution packages are not) and `net.sctp.auth_enable=1` on both hosts. Without DTLS a dApp is identified
  by its address, which is not authentication, and the endpoint warns at start. Over DTLS a message is at most 9100
  bytes: the agent fragments at 8192 bytes, and a peer without the fragmentation capability gets no payload above 8192
  bytes. The Python client `ocudu_e3` has no DTLS (Python's `ssl` has neither DTLS nor SCTP-AUTH). The roles of dApps
  ([security_model.md](security_model.md#roles-and-authority)) apply on E3AP; the local management carrier keeps
  `SO_PEERCRED` and the authority of the operator.
- Since roles exist, an E3AP peer without a role configuration has the role `default`: RAN function 11 (dApp management)
  and the message copies (`msg.copy`, E2SM-RC REPORT style 1 over E3) are no longer served to it even when
  `message_copy` is on. A role names them; `security.bypass` restores the previous behaviour for tests.
- E2 over DTLS: on a host under heavy CPU load the first PDU after a slow handshake (about 1 s instead of 0.4 s) was
  once seen to fail with `SSL_ERROR_WANT_READ` from `SSL_write`, which closes the association; the agent then connects
  again. It did not happen in 300 runs of `sctp_dtls_peer_auth_test` on a host without that load.
- E2 over DTLS (`e2.dtls`) is bounded to PDUs of 9100 bytes: an E2 Setup Request larger than that fails the setup. The
  per-RIC roles (`e2.security`) grant controls per CONTROL style and subscriptions per RAN function; a style that only
  the service model decodes (cores behind the adapter) needs `all_controls`, and E2 Message Copy stays governed by
  `e2.e2sm_rc_message_copy`. E2AP has no cause for authority: refusals carry `misc: om-intervention`. The text of O-RAN
  WG11 was not available to this work; the security profile is DTLS per RFC 6083 or IPsec on the link, and IPsec is
  deployed outside the process.
- The audit log is written by a thread that polls every 50 ms into the logger `AUDIT`, and keeps the last 256 records in
  memory; it is not yet exposed in the management inventory. A burst of more than 4096 records between two polls drops
  records, which are counted.
- E3AP is the grammar shared with libe3 (libe3 0.6.0's E3AP 1.0.0 root and additions, plus additions proposed to libe3
  and not yet accepted upstream), in APER or Protobuf. Features beyond libe3's own grammar are negotiated as
  capabilities at setup. A peer that states none, such as an unmodified libe3 0.6.0 dApp, gets whole payloads of at most
  32 KiB (PUSCH symbol and grid objects are dropped for such peers and counted in `indications_not_representable`), no
  by-reference delivery, no subscription modification, and RAN functions without name and version. libe3 reaches the
  agent over its own POSIX link on SCTP or over its ZMQ link layer when the agent's ZMQ carrier is configured (test
  agent and CI; the gNB endpoint is SCTP). libe3's TCP and IPC POSIX links and its JSON encoding are not served; JSON
  will not be. `tests/interop/libe3` runs the real library end to end in both encodings.
- Declared in the E3AP grammar and not implemented: the `radioTime` capability (slot-aligned subscriptions, slot-stamped
  indications, slot-targeted controls over E3; `timeAlignment` and `targetTime` are refused with `invalidRequest`),
  `E3-ServiceUpdate`, and `ranFunctionOid` values. The agent does not grant these capabilities.
- An asn1c-generated APER decoder skips only the first extension addition it does not know in a SEQUENCE. OCUDU's asn1c
  build carries a fix (`cmake/modules/asn1c-patches`); a peer generated without it cannot read a RAN function entry that
  carries both name and version, which is why the agent sends them only to peers that stated capabilities.
- Known, unfixed E3 agent notes: a fragmented control refused at fragment 0 gets one refusal per fragment; a
  subscription's identity for the repeat rule is a 64-bit hash of its parameters; parked-identifier corner cases remain
  on the ZMQ carrier.
- By-reference delivery publishes only `sharedFd` regions (sealed memory files whose descriptors a dApp collects on the
  E3 data channel, [e3_data_channel.md](e3_data_channel.md)); the `acceleratorIpc` descriptor is carried by the codec
  and clients but not yet produced by the agent (GPU-resident consumers use the Class-C process CUDA export route,
  unchanged), and `managedCoherent` regions are not produced. Named POSIX regions in `/dev/shm` are gone: a by-reference
  client of an earlier build (one that opens `/dev/shm/ocudu-e3-…`) must be upgraded with the gNB.
- By-reference delivery works on the host of the gNB only, and needs the data channel socket to be reachable: by default
  it is an abstract address of the gNB's network namespace; dApps in other containers need `e3ap_sctp.data_channel_path`
  on a directory that both containers mount at the same path. A dApp that cannot reach it subscribes in band.
- Without `isolate_regions` every dApp that holds a shared region can read every row of it: the subscriptions by
  reference of a RAN function share one region, so the RNTI filter and the rate of a subscription select what a dApp is
  sent, not what its mapping can read; and a dApp that ignores a revocation keeps reading a region that other dApps
  still use. With `isolate_regions` (`on`, or `auto` when roles are configured) each dApp writes into regions of its own
  and no other dApp holds their descriptors; the cost is one write of each object per dApp and one region per dApp
  against the region budget (four by-reference subscribers of 367 kB objects, loopback: agent CPU 132 instead of 70 µs
  per object, 1528 instead of 1689 objects/s, 64 MiB of regions instead of 16 MiB; one subscriber costs nothing;
  [security_model.md](security_model.md#cost)). Within its own regions a dApp still reads the rows that its RNTI filter
  does not select.
- The row lease (`leaseExpiryNs`, 1 ms by default) is a minimum retention, not a reader-held lease: a row keeps its
  object until the writer has gone round the region (rows × interval between two objects: 32 ms for a slot snapshot per
  slot at 30 kHz), and a reader slower than that finds another object in the row and has lost its own. The RAN does not
  count that loss and cannot; the reader does (`e3_region_read_counters`, `E3Client.by_reference_reads`), see
  [e3_data_channel.md](e3_data_channel.md#who-counts-a-lost-object). With N by-reference readers of one region a reader
  whose association is full, or that has not drained for 20 ms, loses objects; one such reader can delay the others by
  up to 20 ms once.
- A region needs `memfd_create` with `F_SEAL_FUTURE_WRITE` (Linux 5.3 or later); on an older kernel by-reference
  subscriptions are refused with `resourceExhausted`. Huge pages and NUMA binding of regions are not implemented: 2 MiB
  pages measured slower on warm rows.
- The agent-level benchmark covers by-reference objects up to 1.47 MB; 4 MiB objects were measured at the level of the
  region only (`shared_region_backing_benchmark`).
- E2 "bulk by reference" serves only a RIC on the host of the DU, and it is not part of O-RAN E2AP or any E2SM
  ([e2_bulk_by_reference.md](../e2/e2_bulk_by_reference.md)).
- Telemetry attribution is single-cell: every publisher stream reports the publisher's `default_cell_id` (0 today)
  because upper-PHY diagnostics carry no cell identity. The `srs.channel` stream carries the per-subcarrier
  least-squares response (one record per receive/transmit port pair, `nofSubcarriers` = comb sequence length, TA phase
  ramp removed); the Class-C SRS-ISAC snapshot remains the source for the raw multi-symbol estimate.
- The `gnb.metrics_json` telemetry relays the gNB JSON metrics report as generated; it is available only when
  `metrics.enable_json` is on and follows that report period.
- The `E3DP` FlatBuffers carrier was removed; its reference client is served by E3AP.
- Real-time cost of subscribed telemetry: `pusch.grid` captures and the per-subcarrier `srs.channel` recompute read the
  resource grid on PHY threads; on accelerated (CUDA-visible) grids each read stages the grid to the host
  (`prepare_host_access`). Both are gated by `should_collect` (one atomic acquire load when no subscriber exists; three
  atomic loads plus the timestamp check when a subscriber is active) and rate-limited: the default/requested floors
  apply per RNTI, while a configured hard floor bounds the stream as a whole across all RNTIs — `pusch.grid` carries a
  20 ms default hard floor. The equalized-symbol capture bound is 262144 samples (≈2 MiB copied per published grant);
  use `telemetry_pusch_symbols_hard_floor_ms` on production cells if full-rate recorders are not wanted.
- Class-C observation is a stream, not guaranteed single-shot delivery: a record published while an isolated worker is
  still initializing (CUDA context setup takes seconds) expires at its lease and is dropped by design. Publishers must
  keep publishing fresh observations — as the live PHY does naturally — rather than expect a single publication to
  survive worker start-up.
- Host inline Class-C copies the full resource grid on the UL-PHY thread: the three-fragment publication's tensor
  fragment is the whole grid (a 273-PRB / 14-symbol / 4-port cbf16 grid is ~734 KB, roughly 50–100 µs of memcpy per UL
  slot per cell) before any dApp work. The CUDA route avoids this entirely with a device-to-device snapshot into the
  export pool. **Host Class-C is not a 5-cell configuration**; use the CUDA route, or budget host Class-C for low cell
  counts only.
- All telemetry rate hard floors now default non-zero (`pusch.symbols` 10 ms, `pusch.crc` 1 ms, `srs.channel` 5 ms,
  `pusch.dmrs_channel` 5 ms, `pusch.grid` 20 ms). A subscriber requesting a faster interval — including interval 0 — is
  clamped to the advertised `hardFloorIntervalUs` at admission. Operators who want full-rate capture must set the
  corresponding `telemetry_*_hard_floor_ms` key to 0 explicitly.
- Third-party module deadlines are advisory for a slow-but-successful module: the deadline is measured and recorded
  (`dapp_time_ns`, `deadline_miss`) but the invocation is not preempted, and the circuit breaker opens only on
  `EXCEPTION`/`DEVICE_ERROR`/`INTERNAL_ERROR` status or repeated failures — not on deadline misses alone. The bound on a
  slow module is the surrounding admission gate and feature-time pre-check, plus operator action on the published
  deadline-miss metrics. This is a deliberate v1 decision: preempting native code mid-invocation cannot be done safely,
  and process placement (Class C) is the containment answer for untrusted timing.
- On the resident Class-A inline path the conventional CSI measurement kernels are skipped: `pusch.symbols` telemetry
  and the E3 diagnostics carry post-EQ SINR only, with EPRE / RSRP / CFO / TA absent for those grants. Planned fix: the
  Class-A CE/EQ output contract gains reserved-slot fields so the dApp reports its own DMRS-derived measurements.
- With the CUDA SRS estimator, one SRS occasion in four of the loopback cell stated a delay of about 0 ns with the power
  of the sounding, while the host estimate of the same grid shows the delay (`fapi.srs`, `srs.channel`, the E3SM-ISAC
  sounding header). Not reproduced without the CUDA PHY; see [e3sm_isac.md](e3sm_isac.md#products).
