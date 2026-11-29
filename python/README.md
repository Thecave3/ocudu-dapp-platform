<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# `ocudu_e3` — Python client for the OCUDU E3 interface

A small, dependency-light client for the embedded OCUDU E3 agent:

- **E3AP over SCTP** on the shared grammar (`schemas/e3/e3ap-shared-1.0.0.asn1`: libe3 0.6.0's E3AP 1.0.0 root plus the
  additions libe3 and OCUDU both declare, ASN.1 APER): setup with capability negotiation, telemetry subscriptions with
  the granted interval and in-place modification, transparent fragment reassembly and by-reference delivery, controls
  with a single `E3-ControlResponse`, release in both directions, and reconnect under a stable `dAppInstance`.
- **Telemetry decoding** (`OCUDU-TELEMETRY-SM`): typed records for PUSCH symbols, PUSCH CRC, SRS and DM-RS channel
  estimates, the PUSCH grid and gNB JSON metrics, plus a decoder for the packed metadata used by the pull-based
  `dataPoll` path.
- **Sensing** (`E3SM-ISAC`): the sensing products as records with numpy tensors, and the sensing tasks (quiet windows,
  sensing-slot schedule) as slot-targeted controls.
- **Management helpers**: request builders and a normalizer that turns APER responses into JSON-friendly Python objects
  (the same shape `ocudu_dappctl.py` prints).

Requirements: Python ≥ 3.10, `asn1tools`, a Linux kernel with SCTP (`modprobe sctp`). `numpy` is optional and used for
zero-copy complex views.

**Security.** The client has no DTLS: Python's `ssl` module offers neither DTLS nor SCTP-AUTH, which DTLS over SCTP
(RFC 6083) needs. Against an endpoint with `e3ap_sctp.security.dtls` it cannot connect. Use it on loopback, or on an
endpoint behind IPsec, where the gNB identifies it by its address: bind that address to a role
(`e3ap_sctp.security.bindings`), and to the operator role for the management helpers, which use RAN function 11
([../docs/dapp/security_model.md](../docs/dapp/security_model.md#roles-and-authority)).

```bash
export OCUDU_E3_SCHEMA_DIR=/path/to/ocudu/schemas/e3   # or an installed share/ocudu/dapp/schema
export PYTHONPATH=/path/to/ocudu/python:$PYTHONPATH

python3 -m ocudu_e3 --port 36423 catalog
python3 -m ocudu_e3 --port 36423 subscribe pusch.symbols pusch.crc --rnti 0x4601 --duration 10
python3 -m ocudu_e3 --port 36423 inventory
python3 -m ocudu_e3 --port 36423 sensing-tasks        # quiet windows and sensing schedule per cell
```

```python
from ocudu_e3 import E3Client, SubscriptionConfig, PuschSymbolsRecord

with E3Client("127.0.0.1", 36423, dapp_name="my-observer") as client:
    setup = client.setup()                       # RAN functions, streams, bounds, granted capabilities
    sub = client.subscribe(["pusch.symbols", "gnb.metrics_json"],
                           periodicity_us=20_000,            # microseconds
                           configs=[SubscriptionConfig("pusch.symbols", rnti_filter=[0x4601])])
    print(sub.granted_periodicity_us)            # the interval the RAN applies after its floors
    for indication in client.indications(timeout=1.0):
        if isinstance(indication.record, PuschSymbolsRecord):
            iq = indication.record.samples()     # numpy complex64 view when numpy is installed
        else:
            report = indication.record.json()    # dict of the gNB metrics report
    health = client.health()                     # management request over the same association
```

## Changes in 0.5.0

0.5.0 joins two lines of work that were each numbered 0.4.0: the sensing service model and the bulk-data plane. E3SM-LLC
(`ocudu_e3.llc`, below) came with the latter.

Sensing (E3SM-ISAC):

- **E3SM-ISAC** (`ocudu_e3.isac`, `client.quiet_window`, `client.sensing_schedule`): the sensing products and tasks, see
  below.
- **`classc.spectrum` and `classc.srs_isac` are gone** from function 10, and with them `ocudu_e3.classc`,
  `ClassCPortableRecord`, `SpectrumSnapshot`, `SrsIsacSnapshot` and the vendored FlatBuffers bindings. `pusch.grid`
  keeps its identifier 8; `TelemetryStream.class_c_portable` is removed. Subscribe to `iqGrid` or `powerSpectrum` and to
  `channelFrequencyResponse` of E3SM-ISAC instead.
- **By reference**: `iqGrid`, the channel products and the maps of E3SM-ISAC travel through the shared region of
  function 12 when the subscription asks for `by_reference=True`; the record is the same.

Bulk-data plane. The client follows the agent of the bulk-data plane (`docs/dapp/e3_data_channel.md`). The by-reference
API is unchanged for a caller: `subscribe(..., by_reference=True)`, records with their bulk field filled, `torn_reads`.

- **A by-reference object that is read too late is lost to the client, and only the client can count it.** The RAN sent
  the indication and keeps the row for a while (rows of the region times the interval between two objects); a client
  that copies the row after that finds a later object in it, drops the indication and counts it.
  `client.by_reference_reads` (a `ReadCounters`: `copied`, `overwritten`, `torn`, `unmapped`, `lost`,
  `oldest_copied_ns`) counts the session, `client.by_reference_reads_of[subscription_id]` one subscription,
  `SharedRegionReader.counters` one region; `client.torn_reads` stays the number of lost objects of all kinds. The RAN's
  `dropped` does not move for them, and each is a gap in `indication_sequence`. The client copies a row when the
  indication arrives from the socket, not when the application takes it, so what matters is how long the application
  stays away from `next_indication()`. `oldest_copied_ns` approaching the lifetime of a row is the warning.

- **Shared regions arrive as file descriptors.** The default capabilities gain `dataChannel`. At setup the client
  connects the RAN's data channel (a local socket) with the one-time token of the setup response (`data_channel.py`,
  `DataChannelClient`); the RAN passes it the descriptor of every region its subscriptions use, read-only. Nothing is
  opened in `/dev/shm`, and `SharedRegionReader(region, fd)` takes a descriptor instead of a directory.
- **`client.data_channel_error`** says why delivery by reference is unavailable when the socket could not be reached
  (the dApp is on another host, or in a container that does not mount the socket's directory);
  `subscribe(by_reference=True)` then raises `E3ProtocolError` with that text. In band works anywhere.
- **A lost data channel is resumed** with the token of its last acknowledgement; the regions arrive again. Mappings
  outlive the connection, so delivery does not stop meanwhile.
- **`E3Subscription.region_reader` is shared**: the subscriptions by reference of a RAN function use one region, and the
  mapping belongs to the data channel, which closes it at the RAN's revocation. A subscription by reference whose
  function has no bulk data has no `shared_region`.
- **`TensorDescriptor.lease_expiry_ns`** is set: the realtime-clock time until which the RAN keeps the row.
- **RAN events by reference**: `slot.snapshot` with `by_reference=True` returns the complete record (with its UE list)
  read from the region; `indication.by_reference` holds the descriptor.

## Changes in 0.3.0

The package keeps no separate changelog; this section is it. 0.3.0 follows the agent of `wg2_e3_convergence` and changes
the API in these places (each is described further down):

- **RAN functions are found by name.** `client.ran_function("E3SM-RC")` and `setup_result.ran_function(...)`; the
  numbers 10, 11, 15 and 17 are the agent's defaults and its configuration may change them. The `RAN_FUNCTION_*`
  constants remain as those defaults.
- **xApp control handlers return their answer.** `on_xapp_control` returns `None`, `bytes` or an `XAppControlAnswer`
  (`accept(outcome)` / `refuse(cause, detail, outcome)`). A handler that raises no longer stops the receive loop; the
  control is answered negatively.
- **Indication `sequence` is the agent's**, per (subscription, telemetry), from 1, and continues through a modification.
  For function 10 it used to be the producer's publication number.
- **An indication is decoded when the dApp takes it** (`next_indication()`), not while a procedure waits for its answer.
- **New service models:** `E3SM-RC` (slot-targeted slice quota, `radioTime` capability) and `E3SM-OCUDU-RAN-EVENTS`
  (seam streams and `slot.snapshot`). Both refuse a cell they do not serve.
- **A fragmented control that is refused is answered once.**

## One wire, capabilities instead of profiles

There is one E3AP grammar and no profile to choose. A dApp states the optional features it implements in its setup
request and the RAN answers with those it grants; a feature is used on the connection only when it is in both sets.

| `E3Client(capabilities=...)`                                                           | What the client sends                                                                    | What it gets                                                                                                                                                                                                                                                         |
| -------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| default: `{"fragmentation", "byReference", "dataChannel", "subscriptionModification"}` | the set, and its `dAppInstance`                                                          | `setup.capabilities` = the granted subset; payloads above 32 KiB in fragments; shared-memory delivery on request; `modify_subscription()`; RAN function name / version / OID; `ranInstance`; per-indication subscription id and sequence                             |
| a subset, or `()`                                                                      | that set (an empty set is still sent: it says "I know the shared grammar")               | only what was granted; the rest behaves as below                                                                                                                                                                                                                     |
| `None`                                                                                 | libe3 0.6.0's setup request, bit for bit (no set, no `dAppInstance` unless one is given) | the root grammar and the additions libe3 itself declares: no fragments (an object above 32 KiB is not delivered), no by-reference, no modification, functions without name / version / OID; refusal causes, the granted interval and `E3-ControlResponse` still work |

`radioTime` is implemented and asked for on request: `E3Client(capabilities=E3AP_SUPPORTED_CAPABILITIES)`. A RAN with a
slot clock grants it. Indications then carry `radio_time`, `subscribe(..., time_alignment=TimeAlignment(N, phase))` puts
a slot-aligned stream on the slot grid, and `control(..., target_time=, validity_slots=)` names the slot at which the
RAN applies a control; the response carries `applied_time`, and a late control raises `E3ProtocolError` with cause
`targetTimeMissed` and the slot the RAN saw.

`dataChannel` and `serviceUpdate` are declared in the grammar but not implemented by this client, so it refuses to ask
for them (`ValueError`).

## RAN functions are found by name

A RAN states, for each of its RAN functions, the name and version of the service model it serves (`ranFunctionName`,
`ranFunctionVersion`). The number is that RAN's choice: OCUDU serves its service models under 10, 11, 15 and 17 by
default, another RAN or another OCUDU configuration may not.

```python
events = client.ran_function("E3SM-OCUDU-RAN-EVENTS")       # RanFunction; E3ProtocolError(unsupportedRanFunction) if absent
print(events.ran_function_id, events.version, events.data)  # the number on this RAN, and the decoded function data
client.setup_result.ran_function("E3SM-RC")                 # the same lookup, None if absent
client.subscribe(["fapi.crc"], ran_function="E3SM-OCUDU-RAN-EVENTS")    # or ran_function=events, or a number
client.control("E3SM-DAPP-MGMT", 1, payload, request_ack=True)
```

`subscribe()` without `ran_function` means `E3SM-OCUDU-PHY-DATA`; `management()` and its wrappers find `E3SM-DAPP-MGMT`
and `slice_prb_quota()` finds `E3SM-RC`. Stream names are those of the function's service model and an indication is
decoded with the service model of its subscription. A subscription made by name is made by name again after a reconnect,
so a RAN that restarted under other numbers is followed. Only a function that states no name (a RAN of the root grammar,
or this client with `capabilities=None`) is taken for the service model of its number, by the OCUDU defaults
(`RAN_FUNCTION_TELEMETRY` 10, `RAN_FUNCTION_MANAGEMENT` 11, `RAN_FUNCTION_RC` 15, `RAN_FUNCTION_RAN_EVENTS` 17); the
resolved service model of a function is `RanFunction.service_model`.

## E3SM-LLC

`ocudu_e3.llc` reads the REPORT services of O-RAN E2SM-LLC that a RAN serves as `E3SM-LLC` (13 by default):

```python
from ocudu_e3 import E3Client, E3AP_SUPPORTED_CAPABILITIES, llc

with E3Client("127.0.0.1", 36423, capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
    client.setup()
    llc.subscribe_measurements(client, period_ms=10)      # DL RLC buffers, DL HARQ statistics, slot time stamp
    llc.subscribe_csi_copy(client)                        # the CSI reports as the UE sent them
    indication = client.next_indication()                 # LlcIndication
    print(indication.radio_time, indication.rlc_buffers, indication.harq_statistics, indication.csi_reports)
```

The subscription and the indications are E2SM-LLC octets, encoded by `asn1tools` from the O-RAN module itself. The
package ships unchanged copies of `o-ran-wg3-e2sm-llc.asn` and `o-ran-wg3-e2sm.asn` in `ocudu_e3/schema/o-ran` with
their licence (Standards Collaboration Copyright License 1.0, Copyright O-RAN ALLIANCE e.V.); `OCUDU_E3_LLC_SCHEMA_DIR`
points at other copies. The module has a codec of its own, compiled on first use. `indication.header` and
`indication.message` are the raw E2SM-LLC octets, the same that an xApp receives over E2;
`llc.decode_e2sm_indication(header, message)` reads them wherever they come from.

## E3SM-RC and E3SM-OCUDU-RAN-EVENTS

```python
from ocudu_e3 import (E3Client, E3AP_SUPPORTED_CAPABILITIES, TimeAlignment, PolicyMember, PolicyRatioGroup,
                      ran_events)

with E3Client("127.0.0.1", 36423, capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
    client.setup()
    # E3SM-OCUDU-RAN-EVENTS (17 by default): RAN seams as typed records, and the slot snapshot on the slot grid.
    events = client.ran_function("E3SM-OCUDU-RAN-EVENTS")
    client.subscribe(["slice.allocation", "fapi.crc"], ran_function=events, periodicity_us=20_000,
                     subscription_data=ran_events.subscription_data(client.codec, rnti_filter=[0x4601]))
    client.subscribe(["slot.snapshot"], ran_function=events, time_alignment=TimeAlignment(every_n_slots=20))
    indication = client.next_indication()             # RanEventsIndication
    for record in indication.records:                 # RanEvent: stream, cell, radio_time, sequence, dropped, fields
        print(record.stream, record.radio_time, record.fields)
    # E3SM-RC (15 by default, when the RAN enables it): slice PRB quota at a target slot, for 100 slots.
    target = indication.records[-1].radio_time.advanced(200)
    result = client.slice_prb_quota([PolicyRatioGroup([PolicyMember("00101", sst=1, sd=1)], min_ratio=20, max_ratio=60)],
                                    target_time=target, validity_slots=100)
    assert result.applied_time.same_slot(target)
```

The functions, their streams and parameters are described in `docs/dapp/e3_ran_functions.md`.
`e3ap_test_server --synthetic-ran 1` serves both without a gNB, over a synthetic cell; `--ran-function-ids T,M,R,E`
makes it serve telemetry, management, E3SM-RC and the RAN events under other numbers.

## Procedures on the shared grammar

- **Periodicity is in microseconds.** `subscribe(..., periodicity_us=20_000)` asks for 20 ms between indications (`0`:
  every event; `None`: each stream's default; range 0..60 000 000). The subscription says what the RAN applies in
  `granted_periodicity_us`: the largest interval over its streams after the RAN's floors.
  `SubscriptionConfig.minimum_interval_ms` is a different field: service-model content of `OCUDU-TELEMETRY-SM`, still in
  milliseconds, per stream, and it overrides `periodicity_us` for that stream. The old `periodicity_ms` argument is gone
  and passing it raises `TypeError`.
- **Subscriptions** carry `ran_function_id`, `telemetry_ids`, `control_ids` and `granted_periodicity_us` from the
  response. A request equal to one the dApp already holds returns the same `E3Subscription`.
  `subscribe(controls=[1], ran_function="E3SM-DAPP-MGMT")` is a valid control-only subscription.
  `modify_subscription(sub, periodicity_us=..., configs=...)` changes one in place (same identifier, nothing lost);
  `unsubscribe()` is confirmed by an `E3-SubscriptionResponse`.
- **Controls get one answer, and only when they ask or fail.** `control(function, control_id, data, request_ack=True)`
  waits for the single `E3-ControlResponse` and returns a `ControlResult` (`outcome` reassembled); there is no early
  acknowledgement. Without `request_ack` the call returns as soon as the control is sent; a refusal arriving later
  reaches `on_control_response` and `control_refusals` (or pass `refusal_grace_s` to wait for one). `management()` and
  its wrappers (`inventory()`, `health()`, ...) always ask. A management operation that fails is a failed control: it
  raises `E3ProtocolError` with the RAN's cause and the service's text instead of returning a `ManagementResponse` with
  a failure code.
- **Reports and release are not answered.** `report()` returns the sequence identifier at once; a report the RAN cannot
  take is refused with a negative `E3-MessageAck` delivered to `on_ack` (its only remaining use). `release()` sends
  `E3-ReleaseMessage` and closes.
- **The RAN may release the dApp** (idle without subscriptions, or shutdown): the client raises `E3ReleasedError` (an
  `E3TransportError`) and sets `released_by_ran`, or reconnects (below).
- **xApp controls** reach `on_xapp_control(action)` with `ran_function_id`, `data`, `sequence_id` and `request_ack`;
  when the RAN asked, the client answers with an `E3-ControlResponse` built from what the handler returns:

  | The handler                                                                      | `E3-ControlResponse`                                                                                               |
  | -------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------ |
  | returns `None`                                                                   | positive                                                                                                           |
  | returns `bytes`                                                                  | positive, the bytes as `controlOutcome` (in fragments above one message)                                           |
  | returns `XAppControlAnswer.accept(outcome=None)`                                 | positive, with the outcome                                                                                         |
  | returns `XAppControlAnswer.refuse(cause="unspecified", detail="", outcome=None)` | negative, with that `cause` (one of `E3AP_CAUSES`), `detail` (cut to 512 octets) and, when given, `controlOutcome` |
  | raises `E3ProtocolError(message, cause, detail, outcome)`                        | negative, with its cause and outcome and its text as `detail`                                                      |
  | raises anything else, or returns another type                                    | negative, `unspecified`, the text of the exception as `detail`                                                     |
  | is not installed                                                                 | negative, `unsupportedRanFunction`                                                                                 |

  An exception of the handler never leaves `next_indication()` or the procedure that happened to receive the action: the
  control was refused, not the session broken. The exception and its action are kept in `xapp_control_errors` (the
  last 64) and handed to `on_xapp_control_error(action, error)` when that is set; nothing is logged. An outcome too
  large for the connection is answered negatively with `payloadTooLarge` and reported the same way. An action without
  `requestAck` is not answered whatever the handler does.

## Reconnect (`dAppInstance`)

```python
client = E3Client(host, port, dapp_name="recorder", reconnect=True)   # or ReconnectPolicy(...)
client.on_reconnect = lambda event: print(event.dapp_id, event.changed_subscriptions)
client.setup()
client.subscribe(["pusch.crc"], periodicity_us=20_000)
for indication in client.indications(timeout=1.0):    # keeps running across a gNB restart
    ...
```

- **Off by default, on for long-running subscribers.** A one-shot tool (`catalog`, `inventory`, a script that runs one
  procedure) should fail at once and say why, so `E3Client(...)` does not reconnect unless asked. Anything that sits in
  `indications()` should pass `reconnect=True`; `python3 -m ocudu_e3 subscribe` does (`--no-reconnect` turns it off).
- **Backoff**: the first attempt 1 s after the loss, then 2, 4, 8, 16, 30, 30, ... s
  (`ReconnectPolicy(initial_delay_s, maximum_delay_s, multiplier, maximum_attempts)`).
- **Identity**: every client object has one 16-octet `dapp_instance`, generated at construction unless given, and
  presents it at every setup. Pass your own (for example from a file) when the identity must survive a restart of the
  dApp process.
- **What is restored**: setup, then every remembered subscription with its current parameters (modifications included; a
  finite `subscription_time_s` is asked for with what is left of it). The data channel is collected again with the token
  of the new setup, and the by-reference regions are mapped again from the descriptors it delivers.
- **What changed**: `on_reconnect` gets a `ReconnectEvent` (`previous_dapp_id`, `dapp_id`, `subscriptions` old id -> new
  id, `changed_subscriptions`, `failed`, `expired`, `ran_restarted`, `identifiers_changed`), and the `E3Subscription`
  objects and `client.subscriptions` are updated in place. The RAN gives a dApp that returns within its restore grace
  (10 s by default) the same dApp identifier and, for equal requests, the same subscription identifiers; after a RAN
  restart, a longer outage or a release they are new.
- **Where it runs**: inside `next_indication()` / `indications()` (which keep honouring their timeout while the RAN is
  away) and at the start of any other procedure (bounded by `timeout`). A procedure in flight when the association
  failed is not repeated; it raises `E3TransportError`, because the client cannot know whether the RAN acted on it.
  `client.reconnect()` makes one attempt immediately, for callers with their own retry loop.
- The first connection is the caller's: the constructor raises when it fails.

## Layout

| Module                        | Role                                                                                                                                                                            |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ocudu_e3/schema.py`          | Schema discovery (`OCUDU_E3_SCHEMA_DIR`, source tree, install prefixes), the asn1tools APER codec, capability names                                                             |
| `ocudu_e3/sctp.py`            | One-to-one SCTP association with `MSG_EOR` framing (standard library only)                                                                                                      |
| `ocudu_e3/e3ap.py`            | `E3Client`: capabilities, procedures, fragment reassembly, indication iteration, control and management, reconnect                                                              |
| `ocudu_e3/libe3.py`           | libe3's own (vendored) grammar, for interoperability tests                                                                                                                      |
| `ocudu_e3/telemetry.py`       | Record dataclasses, `decode_indication`, `decode_store_publication`                                                                                                             |
| `ocudu_e3/radio_time.py`      | `RadioTime`, `TimeAlignment`, time targets (E3AP `radioTime` capability)                                                                                                        |
| `ocudu_e3/ran_events.py`      | E3SM-OCUDU-RAN-EVENTS: subscription parameters, `RanEvent` records, `RanEventsIndication`                                                                                       |
| `ocudu_e3/rc.py`              | E3SM-RC: `PolicyMember`, `PolicyRatioGroup`, the control message and its outcome                                                                                                |
| `ocudu_e3/management.py`      | `ManagementRequest` builders and response normalization                                                                                                                         |
| `ocudu_e3/cli.py`             | `python3 -m ocudu_e3`                                                                                                                                                           |
| `tests/test_e3ap_client.py`   | Offline codec, negotiation and reconnect tests, plus live runs against `e3ap_test_server`, restarted under the client too (`ctest -R dapp_e3ap_python`)                         |
| `tests/test_libe3_interop.py` | The shared grammar against libe3's: identical roots, libe3's additions first, the pinned ledger of ours, libe3's own vectors byte for byte (`ctest -R dapp_e3ap_libe3.interop`) |

## Behavior worth knowing

- One `E3Client` owns one association at a time; drive it from one thread. Control procedures issued while iterating
  indications are matched by PDU id, so both can share the association.
- `next_indication()` returns complete objects only; fragments are reassembled per `(subscriptionId, sequence)` and
  length-checked against `payloadBytes`. A payload that fits one message carries no fragment fields at all.
- Text fields are bounded UTF-8 `OCTET STRING`s on the wire; the client decodes them to `str` and encodes `str` inputs
  for you.
- A closed association raises `E3TransportError`; a refused procedure raises `E3ProtocolError` with the agent's cause
  and detail.
- Any E3AP version of major 1 is accepted in the setup response; features are chosen by capabilities, never by the
  version text.
- The default drop policy is `coalesceLatest`: a slow consumer sees the freshest object and `dropped_objects` counts
  what it missed.
- asn1tools encodes the shared grammar exactly as asn1c does, including the named `BIT STRING`, the `OBJECT IDENTIFIER`
  and the `CHOICE` with a `NULL` alternative (pinned byte for byte against the C++ codec and libe3's own vectors); the
  package contains no encoding workaround.

The wire contract is documented in `docs/dapp/e3_wire.md`; operations in `docs/dapp/e3_management.md`.

## E3SM-ISAC: sensing products and sensing tasks

`ocudu_e3.isac` reads the products of the sensing service model (`schemas/e3/e3sm-isac-v1.asn1`, RAN function 12 on
OCUDU by default, found by the name `"E3SM-ISAC"`) and builds its tasks. It replaces the Class-C snapshots
`classc.spectrum` and `classc.srs_isac` of function 10 and the FlatBuffers decoder `ocudu_e3.classc`, which are gone:
the metadata of a product is ASN.1 and its samples are one tensor.

```python
from ocudu_e3 import E3Client, E3AP_SUPPORTED_CAPABILITIES, isac

with E3Client("127.0.0.1", capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:   # radioTime: the slot
    client.setup()
    cell = client.ran_function("E3SM-ISAC").data["cells"][0]       # carrier, array, lead, budget
    client.subscribe(["powerSpectrum", "detections", "sensingTasks"], ran_function="E3SM-ISAC",
                     subscription_data=isac.subscription_data(client.codec, [
                         isac.ProductConfig("powerSpectrum", frequency_resolution="resourceBlock")]))
    for indication in client.indications():
        product = indication.record
        if indication.stream == "powerSpectrum":
            power = product.tensor.array()                         # [symbol][resource block], linear
            offsets = product.tensor.axis("resourceBlock").coordinates()   # Hz from the carrier centre
            planned = product.expected_use_array()                 # what the scheduler planned
        elif indication.stream == "detections" and product.emitters:
            emitter = product.emitters[0]                          # frequency_offset_hz, snr_db, ...
            target = indication.radio_time.advanced(100)
            result = client.quiet_window([(20, 4)], target_time=target, validity_slots=400)
            assert result.applied_time.same_slot(target)           # the first quiet slot on the air
```

| Product (`indication.stream`) | `indication.record`                                | Tensor axes                                                                           |
| ----------------------------- | -------------------------------------------------- | ------------------------------------------------------------------------------------- |
| `iqGrid`                      | `GridProduct`                                      | receivePort, symbol, subcarrier (complex amplitude, the element type of the receiver) |
| `powerSpectrum`               | `GridProduct`                                      | symbol, then subcarrier or resourceBlock (`ProductConfig.frequency_resolution`)       |
| `channelFrequencyResponse`    | `ChannelProduct`                                   | receivePort, transmitPort, subcarrier                                                 |
| `channelImpulseResponse`      | `ChannelProduct`                                   | receivePort, transmitPort, delay                                                      |
| `delayDopplerMap`             | `MapProduct`                                       | doppler, delay                                                                        |
| `angleSpectrum`               | `MapProduct`                                       | angle (only from a RAN that knows the geometry of its array)                          |
| `detections`                  | `DetectionList` (`emitters`, `targets`)            | none                                                                                  |
| `sensingTasks`                | `TaskState` (schedule, quiet windows, muted share) | none                                                                                  |

`Tensor.array()` returns a numpy array of the shape of the axes, `Axis.coordinates()` the frequency, delay, Doppler or
angle of each element. A tensor delivered by reference (`by_reference=True` in `subscribe`) is read from the shared
region of function 12, whose descriptor arrived on the data channel, before the indication is returned; a record that
the RAN sent in band instead (its row was still leased) looks the same. `sensingTasks` lists, per cell, the sensing-slot
schedule and every quiet window in force with its origin: `e3Task` for a window that a dApp set, `hostApplication` for a
quiet reservation that the host granted to an application that runs inside it.
`python3 -m ocudu_e3 sensing-tasks [--json]` prints the first record of each cell and exits. `client.quiet_window(...)`
and `client.sensing_schedule(...)` wait until the scheduler took the task up and return an `isac.TaskResult`; a refusal
raises `E3ProtocolError`, whose `task` attribute says which rule refused it (`budgetExceeded`, `unsupported`, ...).
numpy is needed for `array()` only (`pip install ocudu-e3[isac]`). The service model is described in
`docs/dapp/e3sm_isac.md`.
