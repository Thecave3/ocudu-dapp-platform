<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E3 wire guide

Guided path: the [step-by-step tutorial series](README.md#start-here) walks every workflow this reference covers.

Working version **v1**.  
**Normative sources:** `schemas/e3/*.asn1` (ASN.1, encoded with **Aligned PER**).  
**Doxygen page:** `e3_wire`

This document describes every carrier the embedded OCUDU E3 agent exposes, the messages that travel on them, and the
rules an independent client must honor. Prefer the shipped clients (`ocudu-dappctl`,
`apps/tools/dappctl/ocudu_dappctl.py`, `python/ocudu_e3`) unless you have a strong reason to re-implement a codec.

## Carriers at a glance

| Carrier                                | Transport                                                                         | Encoding                                                                                                                                                   | Direction                         | Purpose                                                                                                                   |
| -------------------------------------- | --------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------- | ------------------------------------------------------------------------------------------------------------------------- |
| **Local management** (`dapp.local_e3`) | `AF_UNIX` `SOCK_SEQPACKET`, one datagram per PDU                                  | APER `E3SM-OCUDU-DAPP-MGMT-V1`                                                                                                                             | request/response                  | Same-host, credentialed dApp lifecycle, configuration, metrics, incidents, pull-based portable data                       |
| **E3AP** (`dapp.e3ap_sctp`)            | SCTP one-to-one association, one PDU per SCTP message (or libe3's ZMQ link layer) | the shared E3AP grammar (libe3 0.6.0's E3AP 1.0.0 root + the additions libe3 and OCUDU both declare) in APER or Protobuf; service-model bodies opaque APER | procedures + **push** indications | Out-of-process dApps and observers: setup, telemetry subscriptions, fragmented indications, management as control actions |

Both carriers dispatch into the same `management_service` and the same bounded `portable_data_store`; a subscription
made on one carrier is visible to the other through `dataSubscriptions list`.

The E3AP grammar is **one file shared with libe3** (Northeastern University): `schemas/e3/e3ap-shared-1.0.0.asn1` is
libe3 0.6.0's `messages/asn1/V1/e3ap-1.0.0.asn1` with further additions appended behind each extension marker, after
libe3's own. The same file is proposed to libe3 as its `e3ap-1.0.0.asn1` (`tests/interop/libe3/patches/0001`), so there
is no OCUDU-specific module, no profile and no vendor-named field. Everything before a marker is the root every E3AP
peer encodes; a message without additions is libe3's message, bit for bit. A dApp states the optional features it
implements in the setup request's `capabilities`, the agent grants the ones it implements too, and an addition that
needs a capability is sent only when it was granted
([One wire, capabilities](#one-wire-capabilities-instead-of-profiles)). The additions carry payloads up to 16 MiB in 32
KiB fragments (the embedded server advertises its own `maximumPayloadBytes`, 4 MiB by default, tied to the portable
store's `maximum_object_bytes`), by-reference delivery through shared memory, service-model subscription parameters,
stable instance identities, the name, version and object identifier of a RAN function, subscription modification, and
RAT-neutral radio time (declared; not served yet). The same message set is defined in Protobuf
(`schemas/e3/protobuf/e3ap-shared-1.0.0.proto`: libe3's schema plus the same additions, numbered from 100). Why the
grammar is shared, who contributed what, and how to propose an addition: [e3_alignment.md](e3_alignment.md).

## Local management carrier

| Property    | Value                                                                                                                        |
| ----------- | ---------------------------------------------------------------------------------------------------------------------------- |
| Medium      | `AF_UNIX` `SOCK_SEQPACKET`                                                                                                   |
| Path        | `dapp.local_e3.socket_path` (mode 0600, owned by the DU euid)                                                                |
| Framing     | **None.** One APER `ManagementRequest` per datagram; one `ManagementResponse` per reply datagram. There is no length prefix. |
| Auth        | `SO_PEERCRED` UID equality (`allowed_uid`, default: DU euid); clients verify the server UID symmetrically                    |
| Max message | 2 MiB (`aper_codec::maximum_message_size`); oversize datagrams are rejected                                                  |
| Concurrency | One request per connection, served serially                                                                                  |
| Timeouts    | `request_timeout_ms` (server) / `--timeout-ms` (clients)                                                                     |

There is **no** TLS profile. Do not expose the socket off-host.

### Module `E3SM-OCUDU-DAPP-MGMT-V1`

```text
ManagementRequest ::= SEQUENCE { header RequestHeader, operation ManagementOperation, ... }
ManagementResponse ::= SEQUENCE { transactionId, code, jobId?, result?, payload?, errorText?, ... }
```

`ManagementOperation` alternatives: `inventory`, `lifecycle`, `configQuery`, `configSet`, `model`, `metrics`,
`incidents`, `health`, `jobs`, `dataSubscriptions`, `dataPoll`, `ranControl`, `cellInfo`. `RanControlAction` enumerates
`releaseUeToIdle`, `handoverUe`, `setTxGain` and `setRxGain`: release/handover identify a UE by serving PCI and RNTI
(handover adds the target PCI) and are deferred onto the CU-CP control executor; the gain actions address a radio-unit
port and carry the gain in dB. `cellInfo` returns the served-cell table and the RAN-control capabilities.
`ManagementPayload` alternatives: `inventory`, `config`, `metrics`, `incidents`, `health`, `jobs`, `dataSubscriptions`,
`dataPublications`, `cellInfo`. The quiet reservations of the host are not a management operation: the `sensingTasks`
product of E3SM-ISAC lists them. Inventory is an `InventoryResult`: the LCM snapshot plus up to 64 current downstream E3
associations and their bounded telemetry subscription descriptions.

Primitive conventions for OCUDU service-model modules (the E3AP grammar types its names, versions and text the same way,
as `OCTET STRING`):

| Type                      | Encoding notes                                                                     |
| ------------------------- | ---------------------------------------------------------------------------------- |
| `Identifier`              | `OCTET STRING (SIZE (16))`, UUID-like                                              |
| `Hash256`                 | 32 raw bytes                                                                       |
| Bounded text              | `OCTET STRING`, UTF-8; malformed UTF-8 **must** be rejected.                       |
| `Unsigned64` / `Signed64` | 8-byte network-order integers carried as `OCTET STRING (SIZE (8))`                 |
| `REAL`                    | Present only for measurements; non-finite values are omitted (fields are OPTIONAL) |
| `TypedValue`              | CHOICE of bool, signed, unsigned, real, string, bytes                              |

Extension additions since the first v1 cut (all after `...` markers, so v1 decoders keep working):
`DataSubscriptionRecord.rfCenterFrequencyHz` / `cellFrequencyOffsetHz` (RF placement of the measurement window, reported
when the DU knows its uplink carrier).

Concurrency and idempotency: `transactionId` correlates request and response; `expectedInstanceGeneration` /
`expectedInventoryGeneration` implement compare-and-swap (`conflict` / `transactionMismatch` on mismatch); `dryRun`
never mutates durable state; `accepted` + `jobId` means the final outcome is on the job record.

Bounds (schema constants): `maxName` 128, `maxVersion` 64, `maxText` 512, `maxItems` 1024, `maxValueBytes` 1 MiB,
`maxDataChunks` 8, `maxDataChunkBytes` 65536. Reject oversize fields; never truncate silently.

### Portable data (pull path)

`DataSubscriptionControl` creates, renews (identical create), lists, or removes a leased subscription on one store
interface; `DataPollQuery` returns up to eight `DataPublicationChunk`s and renews the lease. Chunk 0 of each object
carries the metadata; later chunks carry `metadataSize = 0`. Clients reassemble by `(routeEpoch, publicationSequence)`
with contiguous `chunkIndex`. Interfaces:

| Interface id                          | Producer                      | Metadata                                          | Tensor                                          |
| ------------------------------------- | ----------------------------- | ------------------------------------------------- | ----------------------------------------------- |
| `0x00010001` Spectrum                 | Class-C spectrum route        | FlatBuffers `class-c-publication-v1` (`OCC3`)     | uplink resource grid                            |
| `0x00010002` SRS-ISAC                 | Class-C SRS route             | `OCC3`                                            | channel estimates                               |
| `0x00020001` … `0x00020006` telemetry | upper-PHY telemetry publisher | packed `telemetry_metadata_header` record (below) | binary32 I/Q pairs, one CRC byte, or UTF-8 JSON |

## E3AP carrier (shared grammar)

### Transport discipline

| Property            | Value                                                                                                                                                                                                                                                                                                                                                                                                                    |
| ------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Socket              | `socket(AF_INET/AF_INET6, SOCK_STREAM, IPPROTO_SCTP)`, one-to-one association                                                                                                                                                                                                                                                                                                                                            |
| Default port        | **36423** (`dapp.e3ap_sctp.port`)                                                                                                                                                                                                                                                                                                                                                                                        |
| Framing             | **SCTP message boundaries.** Send each `E3-PDU` with one `send`/`sendmsg`; receive with `recvmsg` accumulating partial deliveries until `MSG_EOR`. No length prefix.                                                                                                                                                                                                                                                     |
| Streams             | Stream 0 carries procedures; stream 1 carries indications. Clients may send everything on stream 0.                                                                                                                                                                                                                                                                                                                      |
| PPID                | `0x00E3A001` (the value libe3 0.6.0's POSIX link over SCTP uses too; not IANA-assigned). The agent accepts 0 as well.                                                                                                                                                                                                                                                                                                    |
| Largest PDU         | 32 KiB fragment + envelope (64 KiB bound, `e3ap_asn1_codec::maximum_pdu_bytes`)                                                                                                                                                                                                                                                                                                                                          |
| Idle close          | A set-up association without a live subscription that stays quiet for `idle_timeout_ms` (default 30 s) is sent `E3-ReleaseMessage` and closed. An association with at least one live subscription is never closed for idleness; stalled output and transport failure still close it. Setup must complete within `setup_timeout_ms` (default 5 s); an association that never completed setup is closed without a message. |
| Admission           | Optional `allowed_peers` list of literal addresses; `maximum_associations` (default 8)                                                                                                                                                                                                                                                                                                                                   |
| Event notifications | Not subscribed; receivers skip `MSG_NOTIFICATION` deliveries defensively                                                                                                                                                                                                                                                                                                                                                 |
| Socket options      | **Both peers** preset `SO_SNDBUF`/`SO_RCVBUF` (2 MiB or more) _before_ the association exists (listener before `listen()`, client before `connect()`) and set `SCTP_DELAYED_SACK` with `sack_delay = 0`, `sack_freq = 1`. See "Socket options" below.                                                                                                                                                                    |

Linux SCTP cannot deliver a single message larger than the socket send buffer, so payloads are fragmented at the E3AP
layer (below) and socket buffers are only a performance knob.

### Socket options

Linux SCTP defaults are tuned for signalling, not for multi-megabyte indications: the send buffer defaults to 16 KiB
(`net.sctp.sctp_wmem`), the receive window is fixed from `SO_RCVBUF` when the association is established, and SACKs are
delayed by 200 ms. With those defaults at most one chunk is in flight and every chunk waits for the SACK timer: a ~1.7
MB object in 64 KiB fragments took 5-16 s over loopback (measured before the move to 32 KiB fragments, Linux 6.11, DGX
Spark):

| Server buffers preset | Client buffers preset | Delayed SACK off | ~1.7 MB object      |
| --------------------- | --------------------- | ---------------- | ------------------- |
| no                    | no                    | no               | 9-16 s              |
| no                    | no                    | both             | 8-16 s              |
| yes                   | yes                   | no               | ~1.3 ms             |
| yes                   | yes                   | both             | ~1.0 ms             |
| yes                   | no                    | both             | 1.4 ms-6 s (varies) |
| no                    | yes                   | both             | ~9 s                |

The agent therefore requests `socket_buffer_bytes` (default 2 MiB) on the listener **before** `listen()` so accepted
associations inherit it, and disables delayed SACK on the listener and on every accepted socket. A client must do the
same on its socket **before** `connect()`; `python/ocudu_e3/sctp.py` and the C++ test client do. Enlarging buffers after
the association exists does not help. The kernel clamps requests to `net.core.wmem_max` / `net.core.rmem_max`; the agent
reads the effective send buffer back and never sends a fragment larger than it.

### Envelope

```text
E3-PDU ::= SEQUENCE {                    -- libe3's envelope
  id        E3-MessageID,                -- request id; responses echo it as requestId
  timestamp E3-Timestamp OPTIONAL,       -- realtime ns
  msg       CHOICE {
    setupRequest          [0]  E3-SetupRequest,
    setupResponse         [1]  E3-SetupResponse,
    subscriptionRequest   [2]  E3-SubscriptionRequest,
    subscriptionDelete    [3]  E3-SubscriptionDelete,
    subscriptionResponse  [4]  E3-SubscriptionResponse,
    indicationMessage     [5]  E3-IndicationMessage,
    dAppControlAction     [6]  E3-DAppControlAction,
    dAppReport            [7]  E3-DAppReport,
    xAppControlAction     [8]  E3-XAppControlAction,
    releaseMessage        [9]  E3-ReleaseMessage,
    messageAck            [10] E3-MessageAck,        -- deprecated in libe3 0.5
    controlResponse       [11] E3-ControlResponse,   -- root alternative, as in libe3
    ...,
    subscriptionModification [12] E3-SubscriptionModification,  -- shared grammar
    serviceUpdate            [13] E3-ServiceUpdate               -- shared grammar, not sent yet
  },
  ...
}
```

The agent stamps every outbound PDU with `CLOCK_REALTIME` at send time **for peers whose setup request carried a
timestamp**, and decodes a peer's timestamp when present (`e3ap_pdu::timestamp_ns`). The Python client stamps by default
(`E3Client.stamp_timestamps`).

### One wire, capabilities instead of profiles

There is one grammar and one codec per encoding (`e3ap_asn1_codec`, `e3ap_protobuf_codec`). What a peer is sent beyond
libe3's own messages follows the `capabilities` of its setup request (`E3-Capabilities`, a bit string):

| Capability (bit)               | Meaning                                                                                                     | Agent                                                                                                    |
| ------------------------------ | ----------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------- |
| `fragmentation` (0)            | payloads above 32768 octets in ordered fragments                                                            | granted                                                                                                  |
| `byReference` (1)              | bulk data in shared memory, located by an `E3-TensorDescriptor`                                             | granted together with `dataChannel`, or not at all                                                       |
| `radioTime` (2)                | slot-aligned subscriptions, slot-stamped indications, slot-targeted controls                                | declared, **not granted**                                                                                |
| `dataChannel` (3)              | memory regions handed over as file descriptors on a local socket ([e3_data_channel.md](e3_data_channel.md)) | granted together with `byReference` when the agent serves a data channel (`data_channel`, on by default) |
| `subscriptionModification` (4) | `E3-SubscriptionModification`                                                                               | granted                                                                                                  |
| `serviceUpdate` (5)            | `E3-ServiceUpdate`                                                                                          | declared, **not granted**                                                                                |

The agent grants the requested capabilities it implements and echoes the granted set in the setup response. A set that
is present but empty is meaningful: the dApp knows the shared grammar and wants none of the optional features.

A peer that sends **no** `capabilities` (a "root-grammar peer", for example an unmodified libe3 0.6.0 dApp) is sent only
what libe3's own grammar has:

|                       | Peer stated `capabilities`                                                                                   | Root-grammar peer                                                                                                                               |
| --------------------- | ------------------------------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| Setup response        | `capabilities` (granted), `ranInstance`; with `fragmentation`: `maximumPayloadBytes`, `maximumFragmentBytes` | none of them                                                                                                                                    |
| RAN function entries  | `ranFunctionName`, `ranFunctionVersion`                                                                      | identifier, lists and `ranFunctionData` only                                                                                                    |
| Indications           | `subscriptionId`, `telemetryIdentifier`, `sequence`; fragments or `byReference` when granted                 | `dAppIdentifier`, `ranFunctionIdentifier`, `protocolData` only; an object above 32 KiB is dropped and counted (`indications_not_representable`) |
| Refusals              | `cause` and `detail`                                                                                         | the same (libe3 0.4 and later declare them)                                                                                                     |
| Subscription response | `ranFunctionIdentifier`, granted `periodicity`; `sharedRegion` when by-reference was granted                 | `ranFunctionIdentifier`, granted `periodicity`                                                                                                  |
| Control answer        | `E3-ControlResponse`                                                                                         | the same                                                                                                                                        |

The reason for the split is a defect in asn1c's APER decoder, which libe3 is generated with: it skips only the first
extension addition it does not know in a SEQUENCE. A setup response whose RAN function entry carries both a name and a
version is not decodable by an unmodified libe3 0.6.0 when anything follows the entry. OCUDU's own asn1c build carries
the one-line fix (`cmake/modules/asn1c-patches/0001-aper-skip-every-unknown-extension-addition.patch`).

The encoding (APER or Protobuf) is detected per association from the setup request; see [Protobuf](#protobuf).

**dApp identifiers.** One pool, 1..65535, for every peer. Identifiers that were never used are handed out first,
ascending from 1. After that the agent reuses the identifier that was freed longest ago, and only once
`identifier_quarantine` (default 60 s) has passed since it was freed, so a late message of a dApp that is gone cannot
reach its successor; with none available the setup is refused with `resourceExhausted`. Queued xApp controls
additionally capture their association identity, and callers with a report or discovery context should use the
expected-association overload to reject a stale identifier before it is queued.

**Returning dApps.** When the association of a set-up dApp that stated a `dAppInstance` (16 octets) closes without a
release, its dApp identifier and its (request, subscription identifier) pairs are parked for `restore_grace` (default 10
s; 0 disables). A setup with the same `dAppInstance` within the grace gets the same dApp identifier
(`sessions_restored`). The agent does not recreate its subscriptions: the dApp subscribes again, and a request identical
to one it held gets the same subscription identifier. After the grace the identifier is freed and quarantined. If the
same `dAppInstance` sets up while its old association is still open, the new one gets a fresh identifier and the old
association is closed at the next timer tick.

### dApp reports and xApp control

`E3-DAppReport` is consumed without an answer: the agent hands each accepted report to the handler installed with
`e3ap_sctp_server::set_dapp_report_handler()` (the E2SM-DAPP bridge attaches here), keeps the last sixteen in
`recent_reports()`, and counts `reports_received`. A report the agent cannot take (before setup, or naming another
dApp's identifier) is refused with a negative `E3-MessageAck` that carries the cause. `E3-XAppControlAction` is sent by
the agent to a named dApp through `e3ap_sctp_server::submit_xapp_control()` on the procedure stream, with the E2SM-DAPP
sequence identifier and, optionally, `requestAck`. The call refuses a control at once when no set-up dApp holds the
identifier, when the queue (64) is full or when the payload is empty or above one fragment; otherwise it wakes the
agent, which sends the action without waiting for its timer. A dApp that sends an `E3-XAppControlAction` itself is
refused with `protocolError`. The Python client delivers relayed actions to `E3Client.on_xapp_control` and sends reports
with `E3Client.report()`. What the handler returns is the answer of the dApp: nothing or octets for a positive one (the
octets as `controlOutcome`), or an `XAppControlAnswer` for a positive or a negative one with `controlOutcome`, `cause`
and `detail`. A handler that raises has refused the action: the client answers negatively (`unspecified` and the text of
the exception, or the cause and outcome of an `E3ProtocolError`), keeps receiving, and hands the exception to
`on_xapp_control_error`.

The dApp answers an action that carried `requestAck` with an `E3-ControlResponse` whose `requestId` is the E3-PDU
identifier of the action. The agent keeps, per dApp, the identifiers of the actions that await an answer (at most 64,
oldest given up first), each with the sequence identifier it travelled with and a token the caller chose. Every such
action ends in exactly one event to the handler installed with `set_xapp_control_response_handler()`, on the agent's
thread:

| `status`            | When                                                                           | Counter                           |
| ------------------- | ------------------------------------------------------------------------------ | --------------------------------- |
| `answered`          | the `E3-ControlResponse` arrived; the event carries it                         | `xapp_control_responses_received` |
| `not_delivered`     | the dApp was gone when the agent came to send the action, or the agent stopped | `xapp_controls_dropped`           |
| `dapp_disconnected` | the association closed before the answer                                       | `xapp_controls_unanswered`        |
| `unanswered`        | the dApp owes more than 64 answers; this was the oldest                        | `xapp_controls_unanswered`        |

An action without `requestAck` produces an event only when it is not delivered. An `E3-ControlResponse` that names no
action in flight (a repeated answer, a wrong `requestId`, a further fragment of an answer) reaches no handler and is
counted in `xapp_control_responses_unmatched`. Of an answer in fragments the event carries the first.
`send_xapp_control_action()` remains for callers that only queue: it also takes a control for an identifier that no dApp
holds, which then ends as `not_delivered`.

`e3_connection_registry::set_change_handler()` tells one consumer, on the agent's thread, when a dApp completes setup,
leaves, or changes the set of RAN functions it is subscribed to. Updates that leave those as they are (counters, the
telemetry of a subscription) are silent and cost no allocation. The E2SM-DAPP bridge uses both: see
[E2SM-DAPP](../e2/e2sm_dapp.md).

### By-reference bulk data (shared memory)

Specified in full in [e3_data_channel.md](e3_data_channel.md): the data channel protocol, the regions, the quotas, the
leases, the container layout and the measurements. In short:

- A dApp that was granted `byReference` and `dataChannel` connects the local socket of `E3-SetupResponse.dataChannel`,
  presents the one-time token, and may then ask for `deliveryMode byReference` (optionally with
  `minimumByReferenceBytes`; default one fragment, 32 KiB). Asked before the channel is connected, the subscription is
  refused with `invalidRequest`.
- The agent writes the bulk part of each object into a row of a **sealed memory file** and sends the service-model
  record with its bulk field **empty** plus an `E3-TensorDescriptor`: memory domain `sharedFd`, location (region name,
  row index, byte offset), byte length, seqlock generation, the element type when known, and `leaseExpiryNs`, the time
  until which the row keeps its bytes. Smaller objects stay in band.
- The dApp receives the file descriptor of the region on the data channel (`SCM_RIGHTS`), read-only, before the
  subscription response that names the region in `sharedRegion`. There is no name in `/dev/shm`: named POSIX regions are
  gone.
- The subscriptions by reference of a RAN function share one region (`shared_region_rows` rows, default 8, of
  `maximum_payload_bytes` each). An object is taken from the store once and written once (one memcpy per chunk on the
  carrier worker, never on a PHY thread), whatever the number of subscribers.
- The region is withdrawn from a dApp (`REVOKE`) when its last subscription that uses it is deleted, expires, is
  modified to in band or is released, or its association closes; a region without a user is retired (every row
  generation odd) and freed.

Layout (`include/ocudu/dapp/e3/shared_region_layout.h`, little-endian, `layoutVersion` 1, unchanged):

```text
region = region header (64 B) | row[0] | row[1] | ...        row = row header (64 B) | tensor bytes
region header: magic "OCE3SHM1", version, header_bytes, row_header_bytes, nof_rows, row_bytes, write_index, generation
row header:    generation (odd while writing, even when complete), sequence, byte_length, telemetry_id, cell_id, realtime_ns, route_epoch
```

Readers map the region read-only, copy the bytes named by the descriptor, and re-read the row generation: a changed
value means the row was overwritten (torn read) and the copy must be discarded. `python/ocudu_e3/shared_region.py` and
`include/ocudu/dapp/e3/data_channel_client.h` implement the reader; `E3Client.subscribe(..., by_reference=True)`
collects the data channel at setup, fills each record's bulk field from the region and counts torn reads.

Readers validate the region name, the size of the file behind the descriptor, layout geometry, memory domain, row
index/extent, and committed even generations. The safe default is a checked copy. A borrowed `view()` is not a lease
beyond `leaseExpiryNs`. The Python mapping admission limit is 256 MiB by default. The server caps the memory of all
regions at 128 MiB (`shared_region_budget_mib`) and of one dApp at 64 MiB and 8 regions, and reserves backing storage
before page access.

Portable publication borrows per-slot pointers through try-only atomic gates: no shared_ptr acquisition or queue
reclamation occurs on the producer. Whole objects beyond `maximum_publication_copy_bytes` (8 MiB per call by default,
including fanout metadata) are dropped and counted; admission order rotates. This is a copy-work bound, not a
hardware-independent microsecond guarantee.

The descriptor also defines an `acceleratorIpc` location (device ordinal, allocation id, 64-byte memory handle, optional
64-byte ready-event handle, byte offset) mirroring the Class-C CUDA export slot, so GPU-resident dApps can receive
device tensors through the same IE. The codec and clients carry it; the agent publishes only `sharedFd` regions (the
CUDA export route is the Class-C process ABI, unchanged). The memory domain `posixShared` stays in the grammar and is no
longer produced; the location alternative of that name is used for the rows of `sharedFd` regions.

Identifier ranges: `E3-DAppID`, RAN function, telemetry, control and subscription identifiers are `INTEGER (1..65535)`;
`E3-MessageID` is `INTEGER (1..4294967295)`. `E3-ResponseCode` is `positive(0)` / `negative(1)`; negative responses
carry an optional `E3-Cause` and `detail`.

### Procedures

1. **Setup.**
   `E3-SetupRequest { e3apProtocolVersion, dAppName, dAppVersion (1..32 octets), vendor, capabilities?, dAppInstance? }`.
   Any `e3apProtocolVersion` equal to `"1"` or starting with `"1."` is accepted; anything else is refused with
   `unsupportedProtocolVersion`. Features are selected by capabilities, never by the version text. The agent answers
   `E3-SetupResponse` with the assigned `dAppIdentifier`, its `ranIdentifier`, `e3apProtocolVersion` `"1.0.0"`, the
   `ranFunctionList` and, for a peer that stated capabilities, the additions listed above. A second setup on a set-up
   association is refused with `setupAlreadyComplete`; every other procedure before setup fails with `setupRequired`,
   answered in the encoding the peer wrote. A refused setup does not bind the encoding: the peer may retry with a
   corrected request, in the other encoding too.
2. **Subscription.** `E3-SubscriptionRequest` carries `dAppIdentifier`, `ranFunctionIdentifier`,
   `telemetryIdentifierList`, `controlIdentifierList`, `subscriptionTime?` (`0..86400 s`), `periodicity?`
   (`0..60000000 µs`), `subscriptionData?`, `deliveryMode?`, `minimumByReferenceBytes?`, and `timeAlignment?`. The
   request names at least one telemetry or control (`invalidRequest` otherwise), every one of them advertised by the
   function (`unsupportedIdentifier`; an unknown function is `unsupportedRanFunction`). Function 10 has telemetry
   identifiers and no controls; function 11 has control identifier 1 and no telemetry, so a control-only subscription to
   function 11 is valid and has no streams. `subscriptionData` is accepted only for function 10: an APER
   `Telemetry-SubscriptionData` with per-telemetry filters and an overriding `minimumIntervalMs` (below).
   `deliveryMode byReference` needs the granted capability; `timeAlignment` is refused (`invalidRequest`) because
   `radioTime` is not granted yet. `periodicity` is the per-RNTI capture interval requested for every telemetry in the
   request (`0` = every event; absent = the stream's advertised default floor). The producer serves the fastest active
   per-RNTI request and thins each subscription back to its own interval, so recorders and dashboards coexist on one
   stream; the advertised `hardFloorIntervalUs` is enforced as an aggregate per-stream bound that the stream as a whole
   never publishes faster than. The positive `E3-SubscriptionResponse` carries the `subscriptionId`, both identifier
   lists as requested, `ranFunctionIdentifier`, and `periodicity`: **the interval the RAN applies**, in microseconds
   (see [Subscription timing and lifetime](#subscription-timing-and-lifetime)); plus `sharedRegion` when by-reference
   delivery was granted. A negative response carries `cause` and `detail`. _Repeat rule:_ a request whose function,
   telemetry list, control list, `subscriptionData`, `deliveryMode`, `minimumByReferenceBytes`, `periodicity` and
   `timeAlignment` equal a live subscription of the same dApp returns that subscription (positive, same identifier;
   `subscriptions_repeated`), even at the per-dApp subscription limit. `subscriptionTime` is not compared. A request
   that differs in any of them is a new subscription. For a function without subscription data this is libe3's rule.
3. **Subscription delete.** Always answered with an `E3-SubscriptionResponse` that names the subscription: positive
   (with `ranFunctionIdentifier`), or negative with a cause (`notFound`, `setupRequired`, `invalidRequest`).
   `E3-MessageAck` is not used for deletes.
4. **Subscription modification** (`E3-SubscriptionModification`; needs the granted capability, else negative
   `invalidRequest`). What is present replaces what the subscription had, what is absent stays; a modification without
   `subscriptionTime` keeps the deadline. It is answered with an `E3-SubscriptionResponse` like a new subscription's,
   with the same identifier. Objects published before the change are delivered under the old parameters first and none
   is lost. Parameters equal to another live subscription of the dApp are refused with `duplicate`; an unknown
   identifier with `notFound`. A refused modification changes nothing.
5. **Indication.** `E3-IndicationMessage` carries `dAppIdentifier`, `ranFunctionIdentifier`, `protocolData`,
   `subscriptionId?`, `telemetryIdentifier?`, `sequence?`, `fragmentIndex?`, `fragmentCount?`, `payloadBytes?`, and
   `byReference?`. `protocolData` is the payload of the function's service model (for function 10 an APER
   `Telemetry-IndicationData`), or one fragment of it. See [Sequence and loss counts](#sequence-and-loss-counts) for
   `sequence`.
6. **Control.** `E3-DAppControlAction` (`dAppIdentifier`, `ranFunctionIdentifier 11`, `controlIdentifier 1`,
   `sequenceId?`, `actionData`, `requestAck?`, and fragment fields) carries one APER `ManagementRequest`. There is no
   early acknowledgement. The control gets exactly one `E3-ControlResponse` when it carried `requestAck = true`
   (positive, with `controlOutcome` = the APER `ManagementResponse`, fragmented above 32 KiB when fragmentation was
   granted), and **always** when it is refused or fails (negative, with `cause` and `detail`), whether or not it asked.
   A management request that the service fails is answered negatively and still carries the `ManagementResponse` as
   `controlOutcome`, so the dApp sees the result code. A successful control without `requestAck` gets nothing. Refusals:
   before setup `setupRequired`; dApp identifier mismatch `invalidRequest`; no control endpoint for the function
   `unsupportedRanFunction`; unknown control identifier `unsupportedIdentifier`; `targetTime` or `validitySlots` present
   `invalidRequest`; fragments without the capability `protocolError`; too large `payloadTooLarge`; inconsistent
   fragments `protocolError`; undecodable body `invalidRequest`; an outcome that needs fragmentation the peer did not
   negotiate `payloadTooLarge`. One answer per control also holds for a control in fragments that is refused before its
   last fragment (at fragment 0 for an unknown control, a missing capability or a size above the bound; later for
   fragments that do not fit): the refusal is sent once, and the remaining fragments of that E3-PDU identifier are
   dropped without an answer (`control_fragments_discarded`). The agent remembers one refused control per association,
   until its last fragment, the first fragment of any control, a fragment of another control, or
   `control_assembly_timeout` (10 s, also the time a half-received control is kept). A fragment that arrives after that
   is a fragment without a first one and is refused as such.
7. **Release.** `E3-ReleaseMessage` from the dApp removes its state and closes the association; it is not answered and
   nothing is parked. The agent sends `E3-ReleaseMessage { dAppIdentifier }` itself before a close it decides while the
   link is up: the idle timeout of an association without subscriptions, and shutdown (`stop()` releases every set-up
   dApp and waits up to 500 ms for the associations to flush). `releases_sent` counts them.
8. **Errors.** A PDU that does not decode is answered with one negative `E3-MessageAck` (`protocolError`) and the
   association is closed, because the stream state can no longer be trusted. A message a dApp must not send
   (`E3-XAppControlAction`, a setup or subscription response, an indication) is refused with `protocolError`. These, and
   a refused report, are the only uses of `E3-MessageAck`, which libe3 deprecated in 0.5; an `E3-MessageAck` from a dApp
   is ignored.

### Sequence and loss counts

A dApp has two things to tell whether it saw everything, and both hold for the life of a subscription identifier,
**through every modification** of it:

| What       | Where                                                                                                                                                             | Counted by                                            | Meaning                                                                                                                                                                                                                                        |
| ---------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `sequence` | `E3-IndicationMessage`                                                                                                                                            | the agent, per subscription and `telemetryIdentifier` | 1, 2, 3, ... in the order sent. A gap is an indication that was made and did not reach the dApp: the agent could not send it (queue of the association full, payload above the bound or not representable for the peer; `indications_dropped`) |
| loss count | the service-model payload: `droppedObjects` of `Telemetry-IndicationData` (function 10), `dropped` of a record header of `RanEvents-IndicationData` (function 17) | the RAN function, per subscription and stream         | what the RAN lost **before** an indication was made: a full queue, a rate cap, a seam ring that overflowed, a slot whose snapshot was missed. Cumulative; it never goes back                                                                   |

Rules:

- A modification promises that no indication is lost, so it does not restart either number. The indications of the old
  parameters, which are delivered first, and those of the new parameters are one stream: the first indication after a
  modification is numbered one above the last before it, and the loss count goes on from where it was. The loss count
  may include an object that only one of the two internal subscriptions lost during the few hundred microseconds in
  which both exist, although the other delivered it: it never understates.
- Both restart when the subscription is a new one: a new identifier, or the same identifier after a delete or after the
  association was lost (a restored `dAppInstance` gets its identifiers back, not its streams). A restart is detectable:
  `sequence` is 1 again.
- `sequence` is not the publication number of the object. That number is in the payload (`sequence` and `routeEpoch` of
  `Telemetry-IndicationData`, the seam position `sequence` of a record header), counts what the producer made for every
  subscriber, and so has gaps wherever a filter, a sampling factor or a rate cap removed something for this one.
- A peer of the root grammar is sent no `sequence`; the loss count in the payload is all it has.
- The fragments of one indication carry the same `subscriptionId`, `telemetryIdentifier` and `sequence`. Two telemetries
  of one subscription are numbered separately, so the three together identify an indication.

### Fragmentation

For a peer that was granted `fragmentation`, any payload larger than `maximumFragmentBytes` (32 KiB, the root bound of
`protocolData`, advertised in the setup response) is split into ordered fragments. Receivers reassemble fragments that
share the PDU `id` (control; `requestAck` is read from fragment 0), the `requestId` (control response) or
`subscriptionId` + `telemetryIdentifier`

- `sequence` (indication) in `fragmentIndex` order and verify the reassembled length against `payloadBytes` before
  decoding. `fragmentIndex`, `fragmentCount` and `payloadBytes` are present only when `fragmentCount` is not 1: a whole
  payload carries no fragment field at all (decoders report its size as `payload_bytes`). Without the capability nothing
  is fragmented: an indication above 32 KiB is dropped and counted (`indications_not_representable`, also in
  `indications_dropped`), a control outcome above 32 KiB is refused with `payloadTooLarge`, and a fragmented control is
  refused with `protocolError`. `fragment_bytes` in the agent's configuration applies only to peers that take fragments.

### Subscription timing and lifetime

Units are explicit and must not be inferred from the value:

| Setting                                             | Unit and bound                                      | Meaning                                                                                                                                            |
| --------------------------------------------------- | --------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| `periodicity` (request, modification, response)     | microseconds, 0..60000000                           | Request: the interval asked for every telemetry of the request; `0` every event, absent the stream default. Response: the interval the RAN applies |
| `minimumIntervalMs` in `Telemetry-SubscriptionData` | milliseconds (service-model content of function 10) | Per stream; takes precedence over `periodicity` for that stream                                                                                    |
| `subscriptionTime`                                  | seconds, 0..86400                                   | Positive means finite lifetime; zero or absent means until delete, release or disconnect                                                           |

These units apply equally to APER and Protobuf. The granted `periodicity` is the largest, over the subscription's
streams, of: the stream's `minimumIntervalMs` when the subscription data has one, else the requested `periodicity`, else
the stream's default; each raised to the stream's `hardFloorIntervalUs`. It is absent for a subscription without
streams. Recovering a portable-store lease preserves the admitted interval, cell/sample filters and drop policy. The
Python client takes `periodicity_us` and reports `granted_periodicity_us`.

A finite protocol lifetime starts at admission on a monotonic clock and is independent of renewable internal store
leases. Traffic, polling and lease recovery do not extend it. Expiry on the carrier worker removes the subscription,
producer demand, registry entry and its use of shared regions, returning its admission budget. The worker checks expiry
before draining; already queued/in-flight indications can still arrive afterwards. `subscriptions_expired` counts these
removals and is included in `subscriptions_removed`.

Expiry sends no unsolicited delete response. A later delete returns a negative `E3-SubscriptionResponse` with
`notFound`. The Python client treats not-found for a locally held subscription as completed cleanup and takes the
revocation of its region from the data channel; `close()`/`release()` close the data channel and every mapping.

An SCTP association with at least one live subscription is never closed for idleness. Normal SCTP peer-loss detection,
stalled output timeout, setup timeout, and association/subscription limits remain in force. After the last subscription
is deleted or expires, the idle policy applies: the dApp is sent `E3-ReleaseMessage` and the association is closed. The
ZMQ carrier keeps its own configured idle policy (`zmq_carrier_config::idle_timeout`, off by default): PUB/SUB has no
per-peer liveness. Protocol subscription expiry applies on both transports.

### RAN functions

| Id  | Name                                                      | Telemetry ids      | Control ids             | `ranFunctionData`                                                                   |
| --- | --------------------------------------------------------- | ------------------ | ----------------------- | ----------------------------------------------------------------------------------- |
| 10  | `E3SM-OCUDU-PHY-DATA` (ASN.1 module `OCUDU-TELEMETRY-SM`) | 1..8 (table below) | —                       | APER `Telemetry-RanFunctionData` (stream catalog, object bound, subscription bound) |
| 11  | `E3SM-DAPP-MGMT` (ASN.1 module `E3SM-OCUDU-DAPP-MGMT-V1`) | —                  | 1 (`ManagementRequest`) | APER `Mgmt-RanFunctionData` (schema module name, byte bound)                        |

Name and version `1.0.0` travel in `ranFunctionName` / `ranFunctionVersion` for peers that stated capabilities.
`ranFunctionOid` is carried by the codecs and not filled yet (no object-identifier arc is assigned to OCUDU's service
models). The identifier registry shared with libe3, including the identifiers reserved for service models that are not
in this tree, is in [e3_alignment.md](e3_alignment.md#ran-function-identifier-registry).

The names are the advertised `ranFunctionName` values. The ASN.1 modules keep their names. Functions 15 (`E3SM-RC`) and
17 (`E3SM-OCUDU-RAN-EVENTS`) depend on the configuration; the complete table, the `radioTime` capability and the
interface behind every function are in [e3_ran_functions.md](e3_ran_functions.md).

## Telemetry service model (`E3SM-OCUDU-PHY-DATA`, ASN.1 module `OCUDU-TELEMETRY-SM`)

| Telemetry id | Name                 | Store interface            | Record                                                                                                                                                                                  | Default per-RNTI floor (subscribers may request faster, down to the configured hard floor) |
| ------------ | -------------------- | -------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------ |
| 1            | `pusch.symbols`      | `0x00020001`               | `PuschSymbolsRecord`: RNTI, slot, PRB/symbol/layer counts, modulation, SINR/EPRE/RSRP/EVM/TA/CFO/code rate, equalized symbols                                                           | 50 ms (`telemetry_pusch_symbols_min_interval_ms`)                                          |
| 2            | `pusch.crc`          | `0x00020002`               | `PuschCrcRecord`: RNTI, slot, CRC outcome, code blocks of the transport block (`nofCodeblocks`, when the decoder reports it)                                                            | none                                                                                       |
| 3            | `srs.channel`        | `0x00020003`               | `SrsChannelRecord`: RNTI, slot, port pair, RSRP/EPRE/noise/TA, SRS resource fields, coefficients, and the received pilots and reference sequence (`receivedPilots`, `referenceSymbols`) | 20 ms                                                                                      |
| 4            | `pusch.dmrs_channel` | `0x00020004`               | `PuschDmrsChannelRecord`: RNTI, slot, PRB span, DM-RS parameters, estimates                                                                                                             | 20 ms                                                                                      |
| 5            | `gnb.metrics_json`   | `0x00020005`               | `GnbMetricsJsonRecord`: one gNB JSON metrics report, byte for byte                                                                                                                      | none (report period)                                                                       |
| 6, 7         | (retired)            | `0x00010001`, `0x00010002` | The Class-C snapshots are no telemetry of this function: see E3SM-ISAC, [e3sm_isac.md](e3sm_isac.md)                                                                                    | —                                                                                          |
| 8            | `pusch.grid`         | `0x00020006`               | `PuschGridRecord`: RNTI, slot, PRB/port/symbol counts, `PuschGrantParameters`, raw pre-equalization REs (all Rx ports, DM-RS included)                                                  | 100 ms                                                                                     |

```text
Telemetry-IndicationData ::= SEQUENCE {
  telemetryId, cellId, sequence Unsigned64, routeEpoch Unsigned64,
  monotonicNs Unsigned64, droppedObjects Unsigned64,
  object Telemetry-Object,   -- CHOICE over the seven record types
  ...
}
Telemetry-SubscriptionConfig ::= SEQUENCE {
  telemetryId, cellId OPTIONAL, sampleEveryN DEFAULT 1,
  dropPolicy DEFAULT coalesceLatest, minimumIntervalMs OPTIONAL,
  rntiFilter SEQUENCE OF Rnti OPTIONAL, ...
}
```

Complex vectors (`Cf32Samples`) are little-endian IEEE-754 binary32 `(re, im)` pairs. `droppedObjects` is the number of
objects of the stream that the RAN lost for this subscription before this one was published: cumulative for the life of
the subscription, through its modifications and through a lapse of its store lease
([Sequence and loss counts](#sequence-and-loss-counts)). `sequence` is the producer's number of the object, not
`E3-IndicationMessage.sequence`. `routeEpoch` identifies the producer instance; it changes when the DU restarts.

The SRS record carries the **per-subcarrier** least-squares channel response for one receive/transmit port pair:
`nofSubcarriers` equals the SRS sequence length (allocated subcarriers divided by the comb size) and `coefficients`
holds that many complex samples in comb order. The response is averaged over the SRS symbols and the linear phase ramp
from the measured time alignment is removed, so the phase is flat for a line-of-sight channel; the wideband coefficient
the scheduler uses is the mean of these samples. The estimate is recomputed from the resource grid by the telemetry
decorator, so it is identical over the host and CUDA estimators. Every publisher stream (PUSCH, SRS and gNB-metrics
alike) reports the publisher's `default_cell_id` (0 today): the upper-PHY producers do not carry a cell identity
(single-cell attribution).

### Sensing data for out-of-process dApps

The uplink grid and the SRS channel estimate that the Class-C routes publish reach an out-of-process dApp as products of
E3SM-ISAC, RAN function 12: `iqGrid` and `powerSpectrum`, `channelFrequencyResponse` and the products derived from it,
with ASN.1 metadata and one tensor that travels in band or by reference ([e3sm_isac.md](e3sm_isac.md)). Function 10 no
longer carries them as `classc.spectrum` and `classc.srs_isac`, which wrapped the OCC3 FlatBuffers envelope of the
publication in an ASN.1 record. The SDK's `examples/e3_spectrum_sensing`, `examples/e3_isac_sensing` and
`examples/e3_isac_closed_loop` are built on the products.

### Decoding recorded PUSCH bursts offline

`PuschSymbolsRecord` carries, as extension additions, `grant` (`PuschGrantParameters`), `crcOk` (the gNB's
transport-block verdict) and `symbolsTruncated`. The grant block holds everything an offline receiver needs: HARQ id,
`nId` (scrambling), TBS, RV, NDI, LDPC base graph, LBRM TBS, MCS index and table (TS 38.214 table 5.1.3.1-1/2/3;
optional, present when the FAPI producer supplies them), transform-precoding flag and `nRsId`, cyclic prefix, start
symbol / symbol count, DM-RS symbol mask, type, CDM groups without data, scrambling id and `nScid`, BWP start/size, the
275-bit CRB mask, receive-port and layer counts, DC position, HARQ-ACK / CSI part 1 bit counts with `alphaScaling` and
the three beta offsets. `equalizedSymbols` are the equalized data REs of the whole grant in codeword order
(symbol-major, then RE, then layer; DM-RS symbols excluded, which is a complete codeword when all CDM groups are
reserved — otherwise `symbolsTruncated` is set).

`ocudu-pusch-replay` (`apps/tools/pusch_replay`) consumes one exported burst (`export_pusch_burst.py` in the SDK
examples writes JSON + cf32 from a recorder HDF5) and runs soft demapping → descrambling → UL-SCH de-multiplexing → rate
de-matching → LDPC → TB CRC with the gNB's own components, printing its verdict next to `crcOk`.

`pusch.grid` publishes the raw resource elements of the allocation before equalization (receive-port-major, then OFDM
symbol, then subcarrier; DM-RS included) together with the same grant block, for re-running channel estimation and
equalization offline. It is the largest stream (PRB × 12 × symbols × Rx ports × 8 bytes per grant); the
default/requested floors apply per RNTI like the other streams, and its configured hard floor (20 ms default) bounds the
stream as a whole across all RNTIs. `puschGrid` is a root alternative of `Telemetry-Object` so that PER decoders without
fragmented open-type support can read it.

### Packed store metadata (pull path and independent decoders)

Telemetry publications in the portable store carry this little-endian packed header followed by a kind-specific record
(`include/ocudu/dapp/e3/telemetry_types.h`, mirrored by `python/ocudu_e3/telemetry.py`):

```text
header  : magic 0x3345544F ("OTE3") u32 | version u16 (1 or 2) | kind u16 | monotonic_ns u64   (16 bytes)
kind 1  : pusch_symbols  v1 56 bytes; v2 152 bytes (v1 layout + symbol_flags + grant block)
kind 2  : pusch_crc 26 bytes
kind 3  : srs_channel    v1 66 bytes; v2 70 bytes (v1 layout + pilot_length u16 + pilot_symbols u8 + reserved u8)
kind 4  : pusch_dmrs_channel 70 bytes     kind 5 : gnb_metrics_json  header only (16 bytes);
                                                   the tensor is the JSON text
kind 6  : pusch_grid 120 bytes (28-byte capture header + 92-byte grant block)
```

The publisher now emits `pusch.symbols` as **header version 2** (`pusch_symbols_metadata_v2`, 152 bytes): the v1 record
followed by `symbol_flags` (u8: bit0 `crc_known`, bit1 `crc_ok`, bit2 `symbols_truncated`, bit3 `grant_valid`), 3
reserved bytes, and the 92-byte `pusch_grant_metadata_v1` grant block shared with `pusch.grid`. The grant block's own
`flags` byte is: bit0 `mcs_known`, bit1 `transform_precoding`, bit2 `n_scid`, bit3 `dc_present`, bit4
`csi_part2_expected`.

`srs.channel` is emitted as **header version 2** (`srs_channel_metadata_v2`, 70 bytes): the v1 record followed by
`pilot_length` and `pilot_symbols`. With a non-zero `pilot_length` the tensor is the least-squares estimate
(`nof_subcarriers` CF32), then the received pilots (`pilot_symbols` × `pilot_length` CF32, symbol major) and the
transmit port's reference sequence (`pilot_length` CF32) — the SRS channel-estimator dApp input of the port pair
([srs_channel_estimator.md](srs_channel_estimator.md)). The record's `mapping_initial_subcarrier` and
`cyclic_shift_index` are the transmit port's own. Version 2 applies only to these two kinds; every other kind keeps
version 1.

Every per-UE record places the RNTI (u16) directly after the header; the agent uses that to apply `rntiFilter` without a
codec.

## Interoperability notes

The CI [interop report](../../tests/interop/libe3/README.md) runs the real libe3 **0.6.0** (commit `2d337a4`, the
`third_party/libe3` submodule) against the agent twice: as it is upstream, and with the proposed shared-grammar series
applied. It links each OCUDU-related item of [wineslab/libe3#84](https://github.com/wineslab/libe3/issues/84) to exact
test evidence and remaining differences. Known differences are informational, not test failures. SCTP runs when
supported by the runner kernel; otherwise the report explicitly marks it skipped and still qualifies the ZMQ path.

| Topic                 | OCUDU                                                                                                              | libe3 0.6.0 (Northeastern)                                                                                                                     | NVIDIA cuSense                                   |
| --------------------- | ------------------------------------------------------------------------------------------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------ |
| Module                | the shared grammar: libe3 0.6.0's root and additions, plus the additions proposed to libe3                         | E3AP 1.0.0 (0.6.0); the shared file when the proposed series is applied                                                                        | JSON messages                                    |
| Encoding              | ASN.1 APER or Protobuf, detected per association. No JSON                                                          | ASN.1 APER, JSON, or Protobuf (configured)                                                                                                     | JSON                                             |
| Transport             | SCTP, one association, one PDU per message, PPID `0x00E3A001`, streams 0/1; libe3's ZMQ link layer for libe3 peers | ZMQ (IPC/TCP, three sockets); POSIX link with one endpoint per dApp over SCTP, TCP or IPC (0.6.0), on SCTP with the same PPID and stream split | ZMQ REQ/REP + PUB/SUB                            |
| Envelope              | `E3-PDU { id, timestamp OPTIONAL, msg CHOICE }` (libe3's)                                                          | the same                                                                                                                                       | `common_headers { type, message_id, timestamp }` |
| Text fields           | `OCTET STRING` names (1..64), versions (1..32), text (0..512)                                                      | the same                                                                                                                                       | strings                                          |
| Identifier ranges     | 1..65535 (ids), 1..2^32-1 (message and sequence id), lists up to 256, at most 64 functions                         | the same                                                                                                                                       | strings / 32-bit                                 |
| Periodicity           | microseconds, 0..60000000; the response states the applied interval                                                | the same                                                                                                                                       | microseconds                                     |
| Procedure correlation | `E3-SequenceID`: mandatory on report and xApp control, optional on control                                         | the same                                                                                                                                       | -                                                |
| Payload bound         | 32 KiB per PDU; 16 MiB with the `fragmentation` capability, or by reference through a shared region                | 32 KiB, no fragmentation; reassembly on the dApp side with the proposed series                                                                 | out-of-band shared memory                        |
| Control answer        | one `E3-ControlResponse` when asked, and on every refusal                                                          | the same (`E3-MessageAck` deprecated)                                                                                                          | `e3_control_response` JSON                       |
| Extensibility         | libe3's markers; additions appended, never inserted                                                                | `...` on every SEQUENCE and the PDU CHOICE (`E3-ResponseCode` deliberately closed)                                                             | JSON additive                                    |

OCUDU does not implement the JSON encoding, by decision: text parsing has no place on a low-latency path. A libe3 or
Aerial peer reaches the agent in APER or Protobuf.

### libe3 peers

An unmodified libe3 0.6.0 dApp states no capabilities and is served as a root-grammar peer
([above](#one-wire-capabilities-instead-of-profiles)) on the same port and by the same codecs as every other peer. It
gets identifiers from the one pool, functions 10 and 11 without name and version, whole indications of at most 32 KiB
(PUSCH CRC, SRS, DM-RS and JSON metrics fit; PUSCH symbols and grids do not, and are dropped and counted), refusals with
`cause` and `detail`, the granted interval and function identifier in the subscription response, one
`E3-ControlResponse` per control that asks, and `E3-ReleaseMessage` before the agent closes. Metric:
`root_grammar_setups_completed`.

libe3 0.6.0 with the proposed series states `fragmentation` and reassembles fragmented indications and control
responses, so it also receives objects above 32 KiB. The series does not add by-reference delivery, subscription
modification or `dAppInstance` to libe3's dApp.

What an unmodified libe3 0.6.0 does with PDUs that carry shared-grammar additions was measured (66 PDUs): it decodes
them and ignores the additions, except that (a) a RAN function entry with two or three of name, version and object
identifier fails to decode when anything follows the entry (the asn1c defect above), (b) the two new PDU alternatives
fail to decode cleanly, and (c) cause `targetTimeMissed` reads as `unspecified`. The agent sends none of the three to a
root-grammar peer.

`e3ap_asn1_codec` reproduces all twenty messages of libe3 0.6.0's own golden test octet for octet, except the four that
carry an addition in a type where the shared grammar declares more additions (`DAppControlActionRequestAck`,
`SetupResponseRefused`, `SubscriptionResponseRefused` and `SubscriptionResponseGranted` in
`tests/unittests/dapp/e3ap_libe3_vectors.inc`): APER writes one presence bit per declared addition, so those four differ
by the wider bitmap (the first is one octet longer) and are equal in content. It reads libe3's bytes for all twenty.

### Protobuf

libe3 built with `LIBE3_ENABLE_PROTOBUF` encodes E3AP with Protocol Buffers (`messages/proto/V1/e3ap-1.0.0.proto`,
vendored in `schemas/e3/interop/libe3` and checked against the submodule at configure time). The agent accepts those
peers on the same SCTP port (`e3ap_sctp_server_config::protobuf`, on by default) and over ZMQ
(`zmq_carrier_config::encoding = e3ap_encoding::protobuf`; libe3 fixes the encoding in its configuration, never on the
wire, so a ZMQ carrier serves one encoding). On SCTP the encoding is detected from the setup request: every enabled
format (APER, Protobuf) is tried and the one that reads a setup request, and re-encodes it to the same bytes if several
do, binds the association.

`schemas/e3/protobuf/e3ap-shared-1.0.0.proto` is the shared grammar (`schemas/e3/e3ap-shared-1.0.0.asn1`) in Protobuf,
and a strict wire superset of libe3 0.6.0's schema: every libe3 message, field name, number, type and enum value is
unchanged. The numbering rule is the one proposed to libe3 (Northeastern) for its own `e3ap-1.0.0.proto`, so the two
files differ only in their header and package name: each field the ASN.1 grammar marks "Shared grammar" takes a number
from 100 upwards in its message, in the order the ASN.1 grammar lists the additions of that message, and never changes
it.

| Message                | Additions (field number)                                                                                                                                                 |
| ---------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `SetupRequest`         | `capabilities` 100 (bits of `Capability`: bit n is feature n), `dapp_instance` 101                                                                                       |
| `RanFunctionDef`       | `ran_function_name` 100, `ran_function_version` 101, `ran_function_oid` 102 (dotted form)                                                                                |
| `SetupResponse`        | `capabilities` 100, `ran_instance` 101, `maximum_payload_bytes` 102, `maximum_fragment_bytes` 103, `data_channel` 104                                                    |
| `SubscriptionRequest`  | `subscription_data` 100, `delivery_mode` 101, `minimum_by_reference_bytes` 102, `time_alignment` 103                                                                     |
| `SubscriptionResponse` | `shared_region` 100                                                                                                                                                      |
| `IndicationMessage`    | `subscription_id` 100, `telemetry_identifier` 101, `sequence` 102, `fragment_index` 103, `fragment_count` 104, `payload_bytes` 105, `by_reference` 106, `radio_time` 107 |
| `DAppControlAction`    | `fragment_index` 100, `fragment_count` 101, `payload_bytes` 102, `target_time` 103, `validity_slots` 104                                                                 |
| `ControlResponse`      | `fragment_index` 100, `fragment_count` 101, `payload_bytes` 102, `applied_time` 103                                                                                      |
| `E3Pdu.msg`            | `subscription_modification` 100, `service_update` 101                                                                                                                    |

`Cause` gains `CAUSE_TARGET_TIME_MISSED = 15`. The types the additions use (`RadioTime`, `TimeTarget`, `TimeAlignment`,
`DataChannel`, `SharedRegion`, `TensorLocation`, `TensorDescriptor`, `SubscriptionModification`, `ServiceUpdate` and the
`Capability`, `DeliveryMode`, `MemoryDomain` and `ElementType` enums) are new, and numbered from 1. A libe3 0.6.0 parser
skips the additions as unknown fields, so a PDU of any message it has still reads as that message; the two new messages
would reach it as an empty oneof, and are sent only to a peer that negotiated their capability.

There is one wire, as in APER: the codec (`e3ap_protobuf_codec`) writes exactly the fields set in the value it is given
and reads every field, and the E3 agent sets an addition only for a peer that negotiated its capability. A PDU without
additions is byte-identical to libe3 0.6.0's `ProtobufE3Encoder` output.

The codec is hand-written, so the gNB links no libprotobuf: libprotobuf's deterministic output on encode (ascending
field numbers, proto3 defaults omitted, `optional` fields written when set, packed repeated scalars, one size pass and
one copy of each payload), any valid proto3 serialisation on decode (any field order, packed or unpacked, a repeated
singular message merged, the last member of a oneof, unknown fields skipped). It enforces the bounds of the shared
grammar, the same ones the APER codec does, and the two translate into each other byte for byte. What Protobuf cannot
say and APER can: a PDU timestamp of 0 (it reads back as absent), a RAN function list that is present and empty in a
setup response (it reads back as absent), and an identifier, message identifier or sequence identifier of 0 (all are
1..N in the grammar). Unlike libe3, which reads an unknown `ResponseCode` as `POSITIVE`, the codec refuses it; a `Cause`
it does not know reads as unspecified. The ZMQ carrier routes Protobuf PDUs with an allocation-free read of the
identifiers (`e3ap_protobuf_codec::peek`) instead of a decode.

An endpoint that has to tell the encoding of a peer's first message can ask
`e3ap_protobuf_codec::looks_like_setup_request`, which never fires on the APER encoding of a setup request. The reverse
is not true of an APER decode: APER has no framing of its own, and some Protobuf setup requests (one in eight of the
random ones in the unit test) are also a well-formed APER PDU (an `E3-SubscriptionDelete`, never a setup request), so
the Protobuf test goes first, or an APER reading is accepted only when it is a setup request.

Metric: `protobuf_setups_completed`.

### Python peers

`ocudu_e3` compiles the shared grammar with plain asn1tools and produces the bytes asn1c does: names, versions and text
are `OCTET STRING`, which every APER encoder writes the same way. `ocudu_e3.libe3` compiles libe3's own vendored grammar
for the interoperability tests. Text crosses `ocudu_e3`'s E3AP API as UTF-8 bytes.

### libe3 over ZMQ

libe3 dApps that use libe3's own ZMQ link layer (`E3LinkLayer::ZMQ`) are served when `e3ap_sctp_server_config::zmq` is
set: the agent binds libe3's three sockets (REP for setup, PUB for everything it sends, SUB for everything dApps send;
`ipc://` or `tcp://`, libe3's defaults 9990/9991/9999 or `/tmp/dapps/{setup,e3_socket,dapp_socket}`) and drives the same
E3AP procedure code through one virtual association per dApp session (`zmq_association_server`). It speaks the shared
grammar in the configured encoding (APER or Protobuf). Inbound PDUs are routed by the dApp identifier they carry (an
`E3-MessageAck`, which carries none, by the message identifier it answers). Compiled in only with libzmq and
instantiated only when configured; the encoder's buffers are handed to ZMQ without a copy and nothing is decoded twice
while a single dApp is attached. It exists for libe3 interoperability (`dapp_e3ap_libe3.e2e_zmq`); the gNB's E3 endpoint
stays SCTP.

### Automated interoperability tests

| Test                                                                                                                          | Needs                                                  | Checks                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| ----------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `dapp_e3ap_asn1_codec.*` (gtest, always built)                                                                                | nothing                                                | `writes_what_libe3_writes_for_every_message_of_its_golden_test`: the twenty vectors of **libe3 0.6.0's own encoder** (`tests/unittests/dapp/e3ap_libe3_vectors.inc`, `python/tests/fixtures/libe3_vectors.json`) decode, and re-encode byte for byte except the three with a wider presence bitmap; a message without additions carries no extension group; every addition round-trips; capabilities encode canonically and keep unknown bits; a whole payload states no fragment field; values outside the grammar are refused |
| `dapp_e3ap_protobuf_codec.*` (gtest, always built, its own executable `dapp_e3ap_protobuf_codec_test`)                        | nothing                                                | the twenty vectors produced by **libe3 0.6.0's own `ProtobufE3Encoder`** (`e3ap_libe3_protobuf_vectors.inc`) decode and re-encode byte for byte; every message round-trips without additions and with every addition; a message without additions has no field from 100; the grammar's bounds on encode and on decode; proto3 decoding leniency; malformed input refused; random PDUs translate between APER and Protobuf byte for byte; mutated inputs never crash                                                             |
| `dapp_e3ap_protobuf_conformance.*` (gtest, needs libprotobuf-dev and protoc)                                                  | libprotobuf                                            | the shared schema is a wire superset of libe3 0.6.0's; messages built through the classes protoc generates decode to the expected value of every field; random PDUs of every message serialise exactly as libprotobuf does; field order does not matter on decode                                                                                                                                                                                                                                                               |
| `dapp_e3ap_sctp_server.*` (gtest, 60 tests)                                                                                   | kernel SCTP                                            | the agent's procedures on the shared grammar: `root_grammar_peer_is_sent_only_what_its_grammar_has`, `grants_the_requested_capabilities_that_the_agent_supports`, `serves_both_encodings_and_both_kinds_of_peer_on_one_port`, `drops_objects_above_one_message_for_peers_without_fragmentation`, identifier pool, quarantine and restore, the repeat rule, modification, single control response, release before close                                                                                                          |
| `dapp_e3ap_libe3.interop` (`python/tests/test_libe3_interop.py`)                                                              | asn1tools                                              | every libe3 type has the identical root in the shared grammar, libe3's additions come first and the pinned ledger of further additions follows; `ocudu_e3`'s codec reproduces every libe3 vector                                                                                                                                                                                                                                                                                                                                |
| `dapp_e3ap_python.cross_language` (`python/tests/test_e3ap_client.py`)                                                        | asn1tools, kernel SCTP                                 | the Python client against the C++ agent, live                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `dapp_e3ap_libe3.e2e_sctp`, `.e2e_zmq` (`python/tests/test_libe3_e2e.py --variant upstream`, `-DOCUDU_DAPP_LIBE3_INTEROP=ON`) | the libe3 submodule, SCTP headers, libzmq, libprotobuf | **libe3 0.6.0 as it is upstream** (dApp role) against `e3ap_test_server` over libe3's own POSIX link on SCTP, ZMQ `ipc://` and ZMQ `tcp://`, each in APER and in Protobuf                                                                                                                                                                                                                                                                                                                                                       |
| `dapp_e3ap_libe3_shared.e2e_sctp`, `.e2e_zmq` (`--variant shared`)                                                            | the same                                               | **libe3 0.6.0 with the proposed series** (`tests/interop/libe3/patches`): the same sessions, plus capability negotiation and payloads above 32 KiB reassembled by libe3                                                                                                                                                                                                                                                                                                                                                         |

What these tests do not establish: a libe3 RAN against an OCUDU dApp (the series changes libe3's dApp side only),
by-reference delivery, subscription modification or `dAppInstance` with libe3, and any JSON peer.

The reference client tarball ships a **trimmed** `class-c-publication-v1.fbs` whose `ElementType` and
`GridMaskGranularity` enumerators are numbered differently from the normative OCUDU schema (`ComplexInt16 = 1` versus
`8`, `SymbolPrb = 1` versus `2`). OCUDU publishes the normative values; a client built from the trimmed schema misreads
the element type. Regenerate the client from `schemas/dapp/class-c-publication-v1.fbs` before OTA interop.

## Security posture

The SCTP carriers bind loopback by default; `allowed_peers` narrows the peers to literal addresses. With
`e3ap_sctp.security.dtls` the endpoint speaks DTLS over SCTP (RFC 6083) with mutual authentication: the client presents
a certificate of the configured authority before E3 setup, enables SCTP-AUTH on its socket before `connect()`
(`net.sctp.auth_enable=1`), and keeps each E3AP message within 9100 bytes; the agent then advertises
`maximumFragmentBytes` 8192. The role that a binding gives the identity of the dApp decides which RAN functions,
telemetry and controls the setup response lists and the agent admits; a refusal carries `authorizationRejected`.
Management control actions (RAN function 11) need the operator role. See
[security_model.md](security_model.md#roles-and-authority). Telemetry streams expose per-UE I/Q and channel estimates;
data minimization (subscribe to the derived streams you need, apply RNTI filters) is a client responsibility.

## Independent client checklist

1. Compile `e3ap-shared-1.0.0.asn1` and the three service-model modules with an APER stack (asn1c or asn1tools), or use
   `schemas/e3/protobuf/e3ap-shared-1.0.0.proto`. An asn1c-generated decoder needs the skip fix in
   `cmake/modules/asn1c-patches` to read every addition.
2. State the `capabilities` you implement in the setup request and use only those the response grants; carry 64-bit
   counters as 8-byte network-order octets.
3. Frame by SCTP message boundaries (`MSG_EOR`); never rely on a length prefix.
4. Complete setup before any other procedure; echo the assigned `dAppIdentifier`.
5. Set `requestAck` on a control you want answered; reassemble fragments by
   `(subscriptionId, telemetryIdentifier, sequence)` and PDU `id`; verify `payloadBytes`.
6. Treat a gap in `E3-IndicationMessage.sequence`, a growing `droppedObjects` / `dropped` and a `routeEpoch` change as
   visible discontinuities, not errors; a modification restarts none of them.
7. Golden vectors: `python/tests/fixtures/libe3_vectors.json` (libe3 0.6.0's own encoders, APER and Protobuf); a message
   without additions must reproduce them, except where the wider presence bitmap applies (see
   [libe3 peers](#libe3-peers)).

## Related

- [e3_alignment.md](e3_alignment.md) — the shared grammar: decisions, credits, identifier registry, how to propose an
  addition
- [e3_management.md](e3_management.md) — operations, clients, telemetry subscriptions
- [e3_system_design.md](e3_system_design.md) — agent placement and data path
- [yaml_configuration.md](yaml_configuration.md) — `local_e3`, `e3ap_sctp`, `telemetry_*`
- Headers: `include/ocudu/dapp/e3/*`; Python: `python/ocudu_e3/`
