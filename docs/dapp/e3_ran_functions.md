<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E3 RAN functions: the interface, the function table, and how to add one

The E3 agent (`e3ap_sctp_server`) runs the E3AP procedures and knows nothing about the content of a RAN function. Every
function is an object behind one interface, `e3_ran_function`. This is the E3 half of the RAN function cores: one
implementation per service model, an adapter per transport. The E2 half, the common interface of the cores and what runs
on it are described in [../e2/ran_function_core.md](../e2/ran_function_core.md).

The split follows the layering that **Northeastern's libe3 and the OAI dApp framework** use for E3 (E3AP is
service-model agnostic, E3SMs define the content) and that **O-RAN WG3** uses for E2AP and the E2SMs. Where O-RAN
already defines the information elements of a service model, the E3 service model reuses them.

## Function table

| Id  | Advertised name         | Version  | ASN.1 module                                                                                                                    | Telemetry                                                                                 | Controls                                                                                            | Served when                                                                                                                                    |
| --- | ----------------------- | -------- | ------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------- |
| 1   | `spectrum_sm`           | 1        | `SPECTRUM-SM` (`interop/libe3/e3sm-spectrum-v1.asn1`, Northeastern University)                                                  | 1..5: sensing and cell configuration indications                                          | 1: PRB block; 2: sensing policy                                                                     | `spectrum_sm` is enabled, with function 12 and its uplink grid source ([e3sm_isac.md](e3sm_isac.md#the-spectrum-service-model-ran-function-1)) |
| 10  | `E3SM-OCUDU-PHY-DATA`   | 1.0.0    | `OCUDU-TELEMETRY-SM` (`e3sm-ocudu-telemetry-v1.asn1`)                                                                           | 1..5, 8: PUSCH, SRS, DM-RS, gNB JSON, PUSCH grid (6 and 7 are retired)                    | —                                                                                                   | always                                                                                                                                         |
| 11  | `E3SM-DAPP-MGMT`        | 1.0.0    | `E3SM-OCUDU-DAPP-MGMT-V1` (`e3sm-ocudu-dapp-mgmt-v1.asn1`)                                                                      | —                                                                                         | 1: `ManagementRequest`                                                                              | the agent has a management service                                                                                                             |
| 12  | `E3SM-ISAC`             | 1.0.0    | `E3SM-ISAC` (`e3sm-isac-v1.asn1`)                                                                                               | 1..8: sensing products and the task state; a product is advertised when its source exists | 1: sensing schedule; 2: quiet window (with `isac_tasks`)                                            | `isac` is enabled (default) and the agent has the portable data store ([e3sm_isac.md](e3sm_isac.md))                                           |
| 13  | `E3SM-LLC`              | 01.00.05 | `E2SM-LLC-IEs` of O-RAN WG3 (`schemas/e2/e2sm-llc/o-ran-wg3-e2sm-llc.asn`) in the containers of `E3SM-LLC` (`e3sm-llc-v1.asn1`) | 1: Lower Layers Information Copy (CSI); 2: Lower Layers Measurements                      | 1: Logical Channels Handling Control; 2: DL Scheduling Control (with `llc_control`, off by default) | `llc` is enabled; needs the slot control plane, and the seam drain worker for telemetry 1                                                      |
| 14  | `E3SM-KPM`              | 07.00    | `E2SM-KPM-IEs` of O-RAN WG3 (not shipped) in the containers of `E3SM-KPM` (`e3sm-kpm-v1.asn1`)                                  | 1..5: the REPORT styles of E2SM-KPM that the node serves                                  | —                                                                                                   | `kpm` is enabled (default) and the application has the KPM core of the DU                                                                      |
| 15  | `E3SM-RC`               | 1.0.0    | `E3SM-RC` (`e3sm-rc-v1.asn1`); the REPORT services carry the octets of O-RAN E2SM-RC in the containers of `E3SM-LLC`            | 1, 2, 4, 5: the REPORT styles of E2SM-RC (with `rc_reports`; 1 also needs `message_copy`) | 1: slice-level PRB quota (accepted with `rc_control`)                                               | `rc_control` or `rc_reports` is enabled, and the agent has a slot control plane                                                                |
| 17  | `E3SM-OCUDU-RAN-EVENTS` | 1.0.0    | `E3SM-OCUDU-RAN-EVENTS` (`e3sm-ocudu-ran-events-v1.asn1`)                                                                       | 1..12 and from 14 on: seams (20 `msg.copy` only with `message_copy`); 13: `slot.snapshot` | —                                                                                                   | `ran_events` is enabled; the seam streams need the seam drain worker, stream 13 the slot control plane                                         |

The identifiers of the table are the defaults. They are data of the registry, not constants of the functions:
`e3ap_sctp_server_config::ran_function_ids` (telemetry, management, rc, ran_events, isac, spectrum) gives each built-in
function its identifier, and `create()` refuses identifiers that are zero or repeat. What identifies a function to a
dApp is the advertised name and version, as the shared grammar says ("two RANs may number their functions differently; a
dApp that matches on these is not misled"): the Python client finds a function with `client.ran_function(name)` and
falls back to the default numbers only for a function that states no name, which is what a peer of the root grammar is
sent. The application does not expose the identifiers in its YAML; `e3ap_test_server --ran-function-ids T,M,R,E` does,
for tests. The text below calls the functions by their default numbers.

Identifier 16 (DAPP-CONFIG) is reserved; it is not implemented and not advertised. Functions 13 and 14 advertise the
object identifier of the O-RAN module whose information elements they carry, 1.3.6.1.4.1.53148.1.1.2.5 and
1.3.6.1.4.1.53148.1.2.2.2. No other function advertises one: none of the OCUDU service models has a registered one, and
function 15 is not E2SM-RC itself (see below).

Functions 13 and 14 are not created by the agent: the application creates them, each with the core that the E2 agent
also serves, and hands them over through `e3ap_sctp_server_config::ran_functions`. Function 13 lives in
`lib/ran_functions/llc`; function 14 is the E3 adapter of the cores
([../e2/ran_function_core.md](../e2/ran_function_core.md)) over the KPM core.

The setup response lists what is served, in this order. A peer that states no capabilities (the root grammar of an
unpatched libe3) receives the identifiers without name and version, as before.

## E3AP capabilities that functions rely on

| Capability                                  | Granted                                                                                                          | What it carries                                                                                                                              |
| ------------------------------------------- | ---------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------- |
| `fragmentation`, `subscriptionModification` | always                                                                                                           | as before, see [e3_wire.md](e3_wire.md)                                                                                                      |
| `byReference` with `dataChannel`            | together, when the agent serves a data channel (`data_channel_enabled`, the default) and the dApp asked for both | shared regions whose descriptors the dApp collects on the data channel, see [e3_data_channel.md](e3_data_channel.md)                         |
| `radioTime`                                 | when the agent has a slot control plane (`e3ap_sctp_server_config::slot_control`)                                | `radioTime` on indications, `timeAlignment` on subscriptions, `targetTime` / `validitySlots` on controls, `appliedTime` on control responses |

With `radioTime`:

- **Indications** carry the radio time that their function states: frame, slot, slots per frame (from the numerology),
  the cell, and, once the scheduler of the cell runs, the hyper frame and `utc`. `utc` is the wall-clock time at which
  the scheduler starts to decide that slot: exact for a slot snapshot and for the `appliedTime` of a control,
  extrapolated from the slot clock of the cell for the slot of a PHY or FAPI record ([slot_timing.md](slot_timing.md)).
  The scheduler decides a slot ahead of its transmission by the processing delay of the cell, so this is not the time of
  the slot on the air. Function 10 states the slot of its PHY records, function 17 the slot of its first record.
- **`timeAlignment`** reaches the function. Function 17 honours it for `slot.snapshot`. Function 10, function 17 for its
  event streams, functions 12 and 1, and the functions without telemetry refuse it with cause `invalidRequest` and a
  text that says why. Without the capability the agent refuses it before the function is asked.
- **`targetTime` and `validitySlots`** reach the functions whose controls are slot targeted (functions 15, 12 with its
  tasks, and 1). The agent refuses them with `invalidRequest` for the others, and without the capability.
- **`appliedTime`** on `E3-ControlResponse` is the slot at which the control took effect, or, with cause
  `targetTimeMissed`, the slot the RAN was in when it found the target too close or passed.

A peer that was not granted `radioTime` is sent none of these fields.

## The interface

`include/ocudu/dapp/e3/e3_ran_function.h`:

```cpp
class e3_ran_function {
public:
  // What the setup response advertises: identifier, name, version, optional OID, telemetry and control
  // identifiers, encoded function data.
  virtual const e3ap_ran_function_definition& definition() const noexcept = 0;
  // Whether controls take a target slot; the largest control body.
  virtual e3_ran_function_traits traits() const noexcept;
  // Admits a subscription request, or the request that a modification produces.
  virtual e3_subscription_admission admit(const e3_subscription_context&, const e3ap_subscription_request&);
  // Executes a control: the outcome now, or nullopt and the outcome later from poll().
  virtual std::optional<e3_control_outcome> execute(const e3_control_request&);
  // Periodic work, at every tick of the agent; completes the controls that are due.
  virtual void poll(e3_control_completer&) noexcept;
  // True while a control waits for poll(): the agent then ticks at its short interval.
  virtual bool has_deferred_controls() const noexcept;
  // The association of a dApp closed: release what its controls put in force.
  virtual void on_peer_closed(const e3_peer&) noexcept;
};

class e3_subscription {          // owned by the agent; destroying it releases what the function reserved
public:
  virtual std::optional<std::chrono::microseconds> granted_interval() const noexcept;
  virtual bool drain(e3_indication_sink&) noexcept;            // pending indications, oldest first
  virtual void succeed(const e3_subscription& predecessor) noexcept;   // in-place modification
  virtual std::vector<std::shared_ptr<e3_shared_region>> regions() const;   // rows that its indications name
};

class e3_region_pool {           // lent by the agent in e3_subscription_context::regions for delivery by reference
public:
  virtual std::shared_ptr<e3_shared_region> create_region(uint64_t row_payload_bytes, std::string& detail) noexcept = 0;
};
```

**State of a dApp beyond its subscriptions.** The agent destroys the subscriptions of a dApp whose association closes. A
function whose controls leave something in force that belongs to the dApp (function 13: the logical channels that the
dApp delegated) learns of the close from `on_peer_closed()`, which the agent calls for every function once per
association that completed its setup, on the thread of the agent. The default does nothing. A dApp that comes back does
so on a new association and starts from nothing.

**Delivery by reference** is one small hook, the same for every function. When the dApp asked for it and may receive it,
`e3_subscription_context::regions` is the pool of the agent and `e3_subscription_context::minimum_by_reference_bytes`
the threshold. A function that has bulk data takes a region from the pool (once, and keeps it for all its subscriptions
by reference: the pool returns a shared pointer), names it in `regions()`, writes the bulk part of an object into a row
(`e3_shared_region::write()`, or `begin()`/`append()`/`commit()` for chunks) and states the row in
`e3_indication::by_reference`. The agent does the rest: the budget and the quota per dApp, the descriptor on the data
channel before the response, the revocation, the retirement of a region without a user. A function that ignores the hook
delivers in band. Before taking a row a function asks `next_row_free()`, which is false while the row is within its
retention, and falls back (functions 12 and 17 send in band, function 10 leaves the object in the store queue).

**The encoding of the peer.** `e3_peer::encoding` (in the context of a subscription and in a control request) says
whether the session is APER or Protobuf. The agent encodes the E3AP envelope either way; the octets of a service model
are the function's own. A function whose peers read those octets in the encoding of their session, as the dApps of the
OpenAirInterface framework do, refuses the sessions it cannot serve: function 1 refuses Protobuf.

What the agent does, for every function alike:

| Procedure                                 | Agent                                                                                                                                                                                                                                                                                                                                                            | Function                                                                                                                  |
| ----------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------- |
| Setup                                     | lists `definition()` of every function                                                                                                                                                                                                                                                                                                                           | —                                                                                                                         |
| Subscription                              | checks the dApp, the identifiers against `definition()`, the capabilities, the repeat rule, the limits; for delivery by reference checks that the dApp has connected its data channel, lends the function its region pool, accounts the regions that the subscription names (budget, quota per dApp) and sends their descriptors to the dApp before the response | `admit()`: service-model parameters, reservation of its sources; `regions()`: the regions whose rows its indications name |
| Modification                              | builds the new request, `admit()`s it, drains the old subscription, calls `succeed()`, hands the sequence numbers on, drops the old one                                                                                                                                                                                                                          | `succeed()`: skip what the predecessor delivered, take over what it captured and still holds, go on from its loss counts  |
| Indications                               | `drain()`s each subscription at its tick; numbers the indications of each telemetry of the subscription from one (`sequence`), through modifications; fragments, by-reference descriptor, `radioTime`                                                                                                                                                            | hands encoded payloads to the sink; states in its payload what it lost before, cumulatively through modifications         |
| Control                                   | reassembles fragments, checks the identifier, the capabilities and the size; sends the one `E3-ControlResponse`                                                                                                                                                                                                                                                  | `execute()`, and `poll()` for a later outcome under the token of the request                                              |
| Delete, release, expiry, lost association | destroys the subscription                                                                                                                                                                                                                                                                                                                                        | the destructor releases what was reserved                                                                                 |

Threads. The agent calls every method from its worker thread. A function is never called on a radio thread and never
waits for one: it takes its data from sources that the radio threads feed without waiting (the portable data store, the
seam rings, the slot control plane) and encodes on the worker of the agent. A control that depends on the radio (a
target slot) returns `nullopt` from `execute()` and is completed from `poll()`.

The registry is a vector of functions that the agent owns, fixed at creation. There is no plug-in loading.
`e3ap_sctp_server_config::ran_functions` adds functions to the built-in ones; the unit tests use it to script a
function. E3AP `serviceUpdate` (functions that change after setup) is not implemented and not granted.

## How to add a RAN function

1. Write the service model as an ASN.1 module in `schemas/e3/` (where O-RAN already defines the IEs, reuse them). Use
   type names with a prefix of their own: all modules are compiled into one asn1c library. Add the module and its PDUs
   to `E3_SCHEMAS` and the `-pdu=` list in `lib/dapp/CMakeLists.txt`, to the install list in the top-level
   `CMakeLists.txt`, and copy it to `python/ocudu_e3/schema/`.
2. Write the codec next to the function (`lib/dapp/e3/ran_functions/<name>_codec.cpp`) with the helpers of
   `asn1_codec_internal.h`, and its types in a public header when clients or tests need them.
3. Implement `e3_ran_function` in `lib/dapp/e3/ran_functions/`. Keep every reservation in the subscription object, so
   that its destructor is the one place that releases it.
4. Create the function in `e3ap_sctp_server::create()` from a configuration field, and only when what it needs is
   present. A function that cannot serve an identifier does not advertise it ("advertised = implemented").
5. Add the Python side in `python/ocudu_e3/` (schema name in `schema.py`, a module that builds and reads the payloads),
   and pin the wire with vectors shared by a C++ and a Python test.
6. Add the row to the table above and to `schemas/conformance/features.yaml`.

## Function 17: E3SM-OCUDU-RAN-EVENTS

The seams of [seams.md](seams.md) as event streams, and the slot snapshot of [slot_timing.md](slot_timing.md) as a
slot-aligned stream. The seam catalogue follows the hook catalogue of **Microsoft Janus / jbpf**; the record fields use
the names of the **SCF 5G FAPI** PHY API and the 3GPP identity IEs.

| Telemetry   | Stream                                             | Trigger                                                                                                                                                                                                                                                                                             | RNTI filter applies                                                                     |
| ----------- | -------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------- |
| 1           | `ue.identity`                                      | event                                                                                                                                                                                                                                                                                               | yes                                                                                     |
| 2, 3, 4     | `fapi.dl_tti`, `fapi.ul_tti`, `fapi.ul_dci`        | slot, one record per PDU                                                                                                                                                                                                                                                                            | yes                                                                                     |
| 5           | `fapi.tx_data`                                     | slot, one record per TB                                                                                                                                                                                                                                                                             | no                                                                                      |
| 6, 7, 8, 10 | `fapi.crc`, `fapi.uci`, `fapi.srs`, `fapi.rx_data` | event                                                                                                                                                                                                                                                                                               | yes                                                                                     |
| 9           | `fapi.rach`                                        | event, one record per preamble                                                                                                                                                                                                                                                                      | no                                                                                      |
| 11          | `slice.allocation`                                 | slot, one record per slice                                                                                                                                                                                                                                                                          | no                                                                                      |
| 12          | `seam.stats`                                       | periodic (1 s)                                                                                                                                                                                                                                                                                      | no                                                                                      |
| 13          | `slot.snapshot`                                    | slot aligned                                                                                                                                                                                                                                                                                        | selects grants and UEs                                                                  |
| 14          | `sched.input`                                      | event, one record per indication of the MAC to the scheduler                                                                                                                                                                                                                                        | yes, for the records that state an RNTI (UL BSR, PHR, Timing Advance Report)            |
| 15          | `sched.harq`                                       | event, one record per transmission, feedback and timeout of a HARQ process                                                                                                                                                                                                                          | yes                                                                                     |
| 16          | `ue.lifecycle`                                     | event                                                                                                                                                                                                                                                                                               | yes, for creation and reconfiguration (the other records state no RNTI)                 |
| 17          | `rrc.procedure`                                    | event, one record at the start and one at the end of an RRC procedure                                                                                                                                                                                                                               | yes                                                                                     |
| 18          | `ngap.procedure`                                   | event, one record at the start and one at the end of an NGAP procedure of a UE                                                                                                                                                                                                                      | no                                                                                      |
| 19          | `e1ap.bearer`                                      | event, one record at the start and one at the end of an E1AP bearer context procedure                                                                                                                                                                                                               | no                                                                                      |
| 20          | `msg.copy`                                         | event, one record per RRC, F1AP, NGAP, E1AP or XnAP message that the CU-CP sends or receives. Offered only with `message_copy`                                                                                                                                                                      | yes, for the RRC copies; the copies of the application protocols state no RNTI and pass |
| 21, 22      | `pdcp.dl`, `pdcp.ul`                               | periodic: one summary per PDCP entity and window of 10 ms of activity                                                                                                                                                                                                                               | no                                                                                      |
| 23, 24      | `rlc.dl`, `rlc.ul`                                 | periodic: one summary per RLC entity (per side for `rlc.dl`) and window of 10 ms of activity                                                                                                                                                                                                        | no                                                                                      |
| 25, 26      | `pdcp.event`, `rlc.event`                          | event, one record per SDU, PDU or discard burst; opt-in, for short captures                                                                                                                                                                                                                         | no                                                                                      |
| 27          | `bearer.identity`                                  | event, one record per setup, F1-U tunnel change and removal of a DRB in the CU-UP and in the DU                                                                                                                                                                                                     | no                                                                                      |
| 28          | `slot.clock`                                       | slot, one record per slot per cell: slot count, hyper frame, wall-clock and TAI time of the start of the decision, synchronisation of the host clock, source of the slot boundaries                                                                                                                 | no                                                                                      |
| 29          | `slot.control_applied`                             | event, one record per outcome of a slot-targeted control (slice quota of E2SM-RC, E2SM-CCC and E3SM-RC; sensing tasks of E3SM-ISAC; LLC delegations and grant sets): applied, applied partially, target slot missed, reverted, superseded or discarded, with the slot of the outcome and the target | no                                                                                      |

**`slot.clock` (28) and `slot.control_applied` (29).** The slot clock and the outcomes of the slot mailbox as streams
([slot_timing.md](slot_timing.md#slot-clock)). A `slot.clock` record lets a peer place any slot of the cell in time:
slot `S` starts at `utc + (S - slotCount) * slot duration`. `tai` is present only when the kernel states that the host
clock is synchronised and knows the TAI-UTC offset; GPS time is `tai - (315964800 + 19) s`. A `slot.control_applied`
record carries the identifier that the submitter gave the control, so a controller joins it with its own request:
`slotCount - targetSlotCount` is how late the control was, and the header states the monotonic time of the decision of
the slot. The two streams are one record per slot per cell (2000 per second at 30 kHz) and one per outcome; the
scheduler emits them only while a subscription names them. The Python decoders are
`ocudu_e3.ran_events.slot_clock_gps_ns`, `slot_start_utc_ns` and `control_lateness_slots`.

**`msg.copy` (20).** A record is the message as encoded (the RRC PDU before PDCP, or the PDU of the application
protocol), up to 8128 octets, with its interface, direction (as seen from the CU-CP), type of PDU or RRC logical
channel, procedure code or position of the RRC message in the CHOICE of its class (`RRC-MessageID` of O-RAN E2SM), the
length of the whole message, a truncation flag, and the UE identifiers that the message or the layer state: CU-CP UE
index, C-RNTI, gNB-CU and gNB-DU UE F1AP IDs, AMF and RAN UE NGAP IDs, gNB-CU-CP and gNB-CU-UP UE E1AP IDs, SRB. They
join `ue.identity` and the procedure streams on the CU-CP UE index. The copies carry the identities of UEs and their NAS
messages: the function offers the stream only when the operator sets `message_copy`, and a subscription that names it is
refused with `unsupportedIdentifier` otherwise ([security_model.md](security_model.md#message-copies)). A subscription
queues at most 256 copies per stream (2 MiB) between two indications.

The streams from 14 on were appended to version 1 of the service model: their records are extension additions of
`RanEvents-Body`, so the octets of streams 1 to 13 are unchanged and a decoder of the earlier module skips them.

The seams `slot.clock` and `slot.control_applied` are not exported.

Every record has a header: cell, radio time (as `E3-RadioTime`), monotonic time of the RAN host, position of the record
in its seam, and the number of records of the stream that this subscription lost before it.

**Sequence and `dropped` across a modification.** `E3-IndicationMessage.sequence` counts the indications of one stream
of one subscription from one; the agent assigns it for every function, so a gap is an indication that was made and not
delivered. `dropped` counts what the function lost before it made an indication: a full queue, the rate cap, the ring of
the seam, a slot without a snapshot. Neither restarts when the subscription is modified: `succeed()` adds the losses of
the subscription it replaces (and keeps the base of the ring losses), and the agent hands the sequence numbers on. Both
restart with a new subscription, which shows as `sequence` 1. Function 10 follows the same rule with `droppedObjects`;
the full statement is in [e3_wire.md](e3_wire.md#sequence-and-loss-counts).

**No record is lost in a modification.** A stream with a batching interval (`periodicity`) holds the records that arrive
between two indications, and the last drain of the subscription that a modification replaces does not send a batch whose
interval has not passed. `succeed()` therefore moves into the new subscription every record, and every slot snapshot,
that the old one captured before the new one was admitted and did not deliver (the open batch, and what the association
had no room for). They leave with the first indication of the new subscription, in the order of the seam and ahead of
its own records; they were selected by the filters of the old parameters. The bound of the queue (`queueRecords`) holds
for the two together: what exceeds it leaves oldest first and is counted in `dropped`. Before this, a change of the
interval from 50 ms to 1 ms lost the open batch (up to 50 ms of records) without a count;
`dapp_e3_ran_events.records_that_wait_for_their_batch_survive_a_modification_of_the_batching_interval` keeps that from
returning.

**`dropped` without a missing indication is a consumer that is too slow, not a fault.** The agent sends to a dApp only
while the association has room. A dApp that reads more slowly than the subscribed rate fills its socket, then the queue
of the association, and the function then drops the oldest records of its bounded queues (32 slot snapshots, 2048
records per seam stream) and counts them in `dropped`; every indication that was made still arrives, so `sequence` shows
no gap. Measured on the synthetic cell at 2000 slots per second with the snapshot of every slot and three seam streams:
a client that drains or decodes every record lost nothing in 90000 slots, and one that sleeps 2 ms per indication
received 8348 of 60000 snapshots with `dropped` 12894 and no sequence gap. The single-threaded Python client decodes
about 6200 records per second on one core.

**Event streams (1..12 and from 14 on).** A seam is armed while at least one subscription names its stream, and at no
other time. The seam drain worker (its own thread) copies each record into a bounded queue per subscription and stream;
the worker of the agent encodes the queued records into indications of up to 64 records.

| Parameter                 | Where                        | Meaning                                                                                                                                           |
| ------------------------- | ---------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------- |
| `periodicity`             | E3AP subscription request    | minimum interval between two indications of a stream (batching interval). Zero or absent: every tick of the agent                                 |
| `cell`                    | `RanEvents-SubscriptionData` | keep the records of one cell. A cell that the function does not serve is refused                                                                  |
| `rntiFilter`              | idem                         | keep the records of up to 32 UEs. Records that carry no RNTI pass                                                                                 |
| `sampleEveryN`            | idem                         | keep one record out of N, per stream                                                                                                              |
| `dropPolicy`              | idem                         | `dropOldest` (default), `dropNewest`, or `coalesceLatest` (only the latest record between two indications) when the queue of 2048 records is full |
| `maximumRecordsPerSecond` | idem                         | rate cap of the subscription, a token bucket of one second. Records above it are dropped and counted                                              |

The filters of a subscription run on the drain worker. The registry keeps its one host-side filter per seam open, so an
armed seam copies every record whatever the filters of its subscriptions are.

**`slot.snapshot` (13).** The subscription carries `timeAlignment {everyNSlots, phase, cell}` and names stream 13 alone.
One record is delivered for every slot whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot` equals `phase`
modulo `everyNSlots`. The record holds the slice limits and usage, the grants of the slot and, with `snapshotUes`, the
per-UE scheduler state. The scheduler writes snapshots only while a subscription exists, one per slot, into the ring of
the cell, which keeps the last 15 ([slot_timing.md](slot_timing.md)). A sampler thread of the function follows the
snapshots by their publication number: at each wake it looks at the slot clock of every snapshot published since its
last look and copies those that a subscription wants. It sleeps through the slots that nobody wants and looks every 100
µs around a wanted one, so a snapshot leaves within a slot of its decision. It neither spins nor is woken by the
scheduler. Because it takes snapshots by number and not "the last one", it loses none when it wakes late or when the
scheduler, held up for some milliseconds, decides the slots that it owes a few tens of microseconds apart; both happen
on a loaded host. A slot that the scheduler skipped, or that left the ring before the sampler came (it was more than 15
slots late), is counted in `dropped`. A subscription starts at the slot in which it is admitted: the snapshots that the
plane still holds from an earlier subscription are not delivered, and the slots that passed without a subscription are
not counted in `dropped`. The response states the period in microseconds once the numerology of the cell is known. A
snapshot with many UEs exceeds 32 KiB and then needs the `fragmentation` capability.

**By reference.** With `deliveryMode byReference` a slot snapshot whose encoding reaches `minimumByReferenceBytes` is
written whole into a row of a region that the snapshot subscriptions of the function share (64 rows of 128 KiB; the
largest snapshot encodes into 54 KiB). A row keeps its snapshot for 64 snapshots of the stream, 32 ms for every slot of
a 30 kHz cell; a dApp that copies it later has lost it and counts that itself
([e3_data_channel.md](e3_data_channel.md#who-counts-a-lost-object)). Its indication carries the same record **without
its UE list**, which is what makes a snapshot large, and a tensor descriptor with `elementType uint8` and `layoutId 1`:
"the row holds the APER encoding of the complete `RanEvents-IndicationData`". A dApp reads the slot, the slices and the
grants from the message at once and the UEs from the row; the Python client returns the complete record. A snapshot
below the threshold, one that fits no row and one that finds no row free (the row retention) go in band as before, so
none is lost to the choice. The seam streams stay in band: a subscription by reference that names only those is admitted
and names no region.

**Cells.** The function serves the cells that it advertises in `RanEvents-RanFunctionData.cells` (the cells of the DU).
A request that names another cell, in `timeAlignment.cell` or in the `cell` of `RanEvents-SubscriptionData`, would be
admitted and deliver nothing, so it is refused at admission with cause `invalidRequest` and a text that names the cell
and lists the cells served. So is a slot snapshot request whose two cell fields disagree. Function 15 does the same for
the cell of its control header, when the control arrives.

## Function 15: E3SM-RC

Selected **O-RAN E2SM-RC** controls over E3. One control: the slice-level PRB quota, E2SM-RC CONTROL style 2 (Radio
Resource Allocation Control), action 6, which is also the `O-RRMPolicyRatio` attribute of **E2SM-CCC**. It is the E3
counterpart of the Janus `mac_sched_slice_mgmt` SET.

**Why a mirror and not the E2SM-RC octets.** The E2 stack of OCUDU has no ASN.1 source for E2SM-RC: its types are
hand-written packers of the generic RAN parameter tree, and the decoder of this action sits in the E2 agent next to the
DU configurator. Reusing them would link the E2 agent into the dApp libraries and leave a dApp without a module to
compile. `e3sm-rc-v1.asn1` therefore states the same information elements as typed fields, one for each RAN parameter of
the action (RRM Policy Ratio List, Group, Member, PLMN Identity, S-NSSAI, Min / Max / Dedicated PRB Policy Ratio), with
the E2SM-RC style and action numbers in the control header.

**Semantics.**

- The function is the E3 adapter of the **slice policy core** of the DU
  ([../e2/ran_function_core.md](../e2/ran_function_core.md#the-slice-policy-core)), which E2SM-RC CONTROL style 2 action
  6, the `O-RRMPolicyRatio` structure of E2SM-CCC and the operator command of the DU use as well. The same quota has the
  same effect at the same slot on every interface (`scheduler_slice_policy_test`).
- The ratios are percentages of the downlink RBs of the cell, with `dedicated <= min <= max`. The core converts them
  into RB limits as the DU does for its configured RRM policy ratios.
- The control becomes one `slice_allocation` actuation of the **slot mailbox** of the cell, so controls from E2 and from
  E3 are ordered by slot in one place and the later one wins ([slot_timing.md](slot_timing.md)).
- `targetTime`: absent or `next` (the next slot that the scheduler decides), `relativeSlots` (that many slots after the
  slot in which the control reaches the RAN), or `absolute` (frame, slot, optional hyper frame, on the slot grid of the
  cell).
- `validitySlots` makes the control a timed override: it changes the scheduler only, and the scheduler returns to the
  stored configuration of the DU after that many slots. Without it the control is a configuration change: the stored
  configuration of the DU is rewritten when the scheduler applied it, and a cell that restarts keeps it.
- The response comes when the scheduler acted. Positive: `appliedTime` is the slot of the application and
  `E3RC-ControlOutcome` says whether every member was applied. A target closer than the minimum lead of the cell
  (advertised in the function data, `rc_minimum_lead_slots`), or one that the scheduler finds passed, is refused with
  `targetTimeMissed` and the slot seen; a late control is never applied and the stored configuration is not touched.
- The default member (PLMN 001.01, SST 0, no SD) names the default slice of the data bearers, on a cell without
  configured slices too. The slice of the signalling bearers is never changed.

**Authority.** The control is accepted only when the configuration enables it (`e3ap_sctp.rc_control`) and the role of
the dApp grants the control ([security_model.md](security_model.md#roles-and-authority)). A function served for its
reports alone (`rc_reports` without `rc_control`) still lists the control, which it refuses with
`authorizationRejected`: the grammar of the function data needs at least one action.

**REPORT services.** With `rc_reports` the function serves the REPORT services of **O-RAN E2SM-RC** that the E2 agent of
the CU-CP serves to xApps, from one core
([../e2/ran_function_core.md](../e2/ran_function_core.md#the-e2sm-rc-report-core)):

| Telemetry | REPORT style                       | Event trigger                               | Indication message | RAN parameters (Section 8.2)                           |
| --------- | ---------------------------------- | ------------------------------------------- | ------------------ | ------------------------------------------------------ |
| 1         | Message Copy (with `message_copy`) | format 1, message event                     | format 1           | 2 NI Message, 3 RRC Message, 4 UE ID                   |
| 2         | Call Process Outcome               | format 2, call process breakpoint           | format 2           | 1 Current UE ID, 3 Current RRC State, 6 Cell Global ID |
| 4         | UE Information                     | format 4, UE information change (RRC state) | format 2           | 202 RRC State Changed To                               |
| 5         | On Demand Report                   | format 5                                    | format 5           | 1 UE Context Information                               |

The telemetry identifier is the RIC Style Type. `E3RC-RanFunctionData.reportDefinition` is the E2SM-RC RAN function
definition of these services, as the E2 Setup Request of the CU-CP carries it. A subscription carries the E2SM-RC event
trigger and action definition octets in `subscriptionData`, and an indication the indication header and message octets
in its payload, in the two containers of `E3SM-LLC`: the octets an xApp receives over E2 for the same subscription
(`rc_report_function_core_test.a_copied_message_reaches_e2_and_e3_with_the_same_octets`). The E2SM-RC module of O-RAN is
needed to read them; the tree carries the C++ generated from it, not the module.

## Function 14: E3SM-KPM

The REPORT services of **O-RAN WG3 E2SM-KPM** for dApps, under the reuse of the O-RAN information elements in its strict
form, as function 13: the function defines no information element. A dApp exchanges with the RAN the octets that an xApp
exchanges with the node over E2.

| E2AP field of E2SM-KPM                                       | Where it travels in E3AP                                                                                |
| ------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------- |
| RAN Function Definition (`E2SM-KPM-RANfunction-Description`) | `E3-RanFunctionDefinition.ranFunctionData`                                                              |
| RIC Event Trigger Definition and RIC Action Definition       | `E3-SubscriptionRequest.subscriptionData`, as `E3KPM-SubscriptionData {eventTrigger, actionDefinition}` |
| RIC Indication Header and RIC Indication Message             | `E3-IndicationMessage.protocolData`, as `E3KPM-IndicationData {indicationHeader, indicationMessage}`    |
| RIC Style Type of the REPORT service                         | the telemetry identifier, 1 to 5                                                                        |

- **One core, two adapters.** The KPM core (`include/ocudu/e2/e2sm/kpm_function_core.h`) validates, collects and encodes
  once. Subscriptions with the same action definition and the same report period form one stream, whichever interface
  they come from: one collection per report period, and the dApp receives the octets of the RIC Indication
  (`kpm_function_core_test`). What is served and refused is what E2SM-KPM serves over E2
  ([../e2/kpm_measurement_audit.md](../e2/kpm_measurement_audit.md), [../conformance.md](../conformance.md)).
- **Slot-granularity measurements.** A DU whose core has the slot snapshots of its scheduler and the seam drain worker
  also serves the PRB usage totals and distributions and the initial and total transport block counts (the KPM1 to KPM8
  set of **Microsoft Janus**, under their **3GPP TS 28.552** names), measured slot by slot over the report period, from
  the summary level of the slot snapshot. The scheduler writes that level only while a subscription of either interface
  holds one of them; no seam is armed for them
  ([../e2/ran_function_core.md](../e2/ran_function_core.md#slot-granularity-measurements-of-the-du)).
- **Timing.** The report period of event trigger format 1 is the period of the reports, and the response states it in
  microseconds. `periodicity` is refused unless it equals it. `timeAlignment` is refused: the collection of the node is
  not on the slot grid. `radioTime` of an indication is the slot that the scheduler of the first cell was deciding when
  the report was made, with the wall-clock time of the report.
- **The ASN.1 module of E2SM-KPM is not shipped.** The O-RAN ALLIANCE publishes the modules of E2SM-LLC and of the E2SM
  common elements under a licence that allows shipping them; no such source was found for `E2SM-KPM-IEs`. A dApp reads
  the octets with its own copy of the module. The Python client does so when `OCUDU_E2SM_KPM_ASN1` names one
  (`ocudu_e3.kpm`), and hands over the octets otherwise.
- **`gnb.metrics_json` of function 10 is a debug stream, not a measurement interface.** It carries the complete metrics
  report of the gNB as JSON (per-UE MCS, BLER and SINR, MAC, CU-CP, RU and resource usage), most of which E2SM-KPM has
  no measurement for; dashboards and four SDK examples read it. Measurements belong to function 14. See
  [../e2/ran_function_core.md](../e2/ran_function_core.md).

```python
from ocudu_e3 import E3Client, E3AP_SUPPORTED_CAPABILITIES, kpm

with E3Client("127.0.0.1", capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
    client.setup()
    print(client.ran_function(kpm.SERVICE_MODEL_KPM).data)        # styles and measurement names (needs the module)
    kpm.subscribe_node_measurements(client, ["RRU.PrbTotDl", "RRU.PrbAvailDl"], period_ms=1000)
    for indication in client.indications():                       # KpmIndication
        print(indication.radio_time, indication.latest(), indication.header.hex(), indication.message.hex())
```

`e3ap_test_server --synthetic-ran 1 --kpm 1` serves function 14 without a gNB, over the KPM core of a DU that is fed
**synthetic** scheduler metrics (a cell of 51 RBs without UEs).

## Function 13: E3SM-LLC

The REPORT and CONTROL services of **O-RAN WG3 E2SM-LLC** (O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05) for dApps, as
**Cohere** asked for the USM dApp. It reuses the O-RAN information elements in the strict form: the function defines no
information element. A dApp exchanges with the RAN the octets that an xApp exchanges with the DU over E2, encoded in
APER from the O-RAN module.

| E2AP field of E2SM-LLC                                     | Where it travels in E3AP                                                                                                                                       |
| ---------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| RAN Function Definition (`E2SM-LLC-RANFunctionDefinition`) | `E3-RanFunctionDefinition.ranFunctionData`                                                                                                                     |
| RIC Event Trigger Definition and RIC Action Definition     | `E3-SubscriptionRequest.subscriptionData`, as `E3LLC-SubscriptionData {eventTrigger, actionDefinition}`                                                        |
| RIC Indication Header and RIC Indication Message           | `E3-IndicationMessage.protocolData`, as `E3LLC-IndicationData {indicationHeader, indicationMessage}`                                                           |
| RIC Style Type of the REPORT service                       | the telemetry identifier: 1 Lower Layers Information Copy, 2 Lower Layers Measurements                                                                         |
| RIC Control Header and RIC Control Message                 | `E3-DAppControlAction.actionData`, as `E3LLC-ControlData {controlHeader, controlMessage}`; the control identifier is the RIC Style Type of the CONTROL service |
| RIC Control Outcome                                        | `E3-ControlResponse.outcome` (`E2SM-LLC-ControlOutcome`), also with a negative response when the RAN could read the control                                    |

The three containers of `schemas/e3/e3sm-llc-v1.asn1` exist because E2AP has two fields where E3AP has one.

**One core, two adapters.** `lib/ran_functions/llc/llc_service` implements the services once. `e3sm_llc_function` (this
function) and `lib/e2/e2sm/e2sm_llc` (RAN function 5 of the E2 agent) hand it the octets of a subscription and forward
the octets of its reports. Subscriptions that ask for the same report on the same slot grid share one collection and one
encoding, whichever interface they come from: the indication message that an xApp receives and the one that a dApp
receives for a slot are the same octets (`scheduler_llc_e2_e3_test`).

**Timing.**

- The reporting period of event trigger format 2 (milliseconds) is the period of the reports. It becomes a grid of slot
  indices, so that subscribers with the same period receive the same slots.
- `timeAlignment` replaces it by a slot grid (`everyNSlots`, `phase`, `cell`): the way to ask for a period in slots,
  which E2SM-LLC cannot state. It needs the `radioTime` capability.
- `periodicity` is not a parameter of this function. A value that differs from the resulting period is refused with
  `invalidRequest` rather than ignored. The response states the period in microseconds.
- `radioTime` of an indication is the slot of the report: the slot of the measurements (the one that the slot time stamp
  of the message states), or the slot in which the copied CSI was received. Its `utc` is the slot start time of that
  stamp: the start of the slot on the air, as O-RAN.WG3.TS.E2SM-LLC, Section 8.3.18 defines it, not the time at which
  the scheduler decided the slot ([../e2/e2sm_llc.md](../e2/e2sm_llc.md#slot-time-stamp-utc-and-tai)).

**What is served and what is refused** is the same as over E2 and is listed with its data sources, its limits and its
cost in [../e2/e2sm_llc.md](../e2/e2sm_llc.md): periodic DL RLC buffer status, DL HARQ statistics and slot time stamp;
copies of CSI. Refused with `invalidRequest` and a text: SRS copies, the DL PDCP buffer status, event conditions
connected by "and", by-reference delivery, more than one telemetry identifier in a subscription, a telemetry identifier
that is not the style of the action definition.

**Controls** (`dapp.e3ap_sctp.llc_control`, off by default; without it the definition lists no CONTROL style, no control
identifier is announced and a control is refused with `authorizationRejected`). The rules, the injector of grants and
its safety decisions are in [../e2/e2sm_llc.md](../e2/e2sm_llc.md#the-control-services); what is E3 specific:

- **Control 1, Logical Channels Handling Control.** `targetTime`, when present, replaces the starting slots of the
  message, and `validitySlots` returns the channels after that many slots. Without `targetTime` the starting slots of
  the message count. The response carries `appliedTime`, the slot from which the channels are the dApp's, and the
  outcome with the received timestamp. A target closer than `llc_minimum_lead_slots` is refused with `targetTimeMissed`
  and the slot seen.
- **Control 2, DL Scheduling Control.** The message names its slots; `targetTime` and `validitySlots` are refused. The
  response leaves when the scheduler has passed the last slot (`has_deferred_controls()` keeps the agent at its short
  tick meanwhile), with `appliedTime` the first slot that executed a grant, and the outcome of clause 8.3.27. A control
  of which no grant was executed is answered negatively, with the outcome, the cause `targetTimeMissed` when every slot
  was late, and a text that names the reason of the first grant.
- **The channels belong to the association.** Another dApp, or the Near-RT RIC over E2, is refused a channel that this
  dApp holds (`authorizationRejected`). When the association closes, `on_peer_closed()` releases them at the next slot.

| Reason a control is not executed                                     | E3 cause                               |
| -------------------------------------------------------------------- | -------------------------------------- |
| Header or message does not decode, or names what the grammar forbids | `invalidRequest`                       |
| Not authorised, or a channel of another controller                   | `authorizationRejected`                |
| Explicit precoders, multi-user groups that share resources           | `unsupportedIdentifier`                |
| Unknown UE or cell                                                   | `notFound`                             |
| Target or every slot too late                                        | `targetTimeMissed`, with the slot seen |
| Too many controls waiting                                            | `resourceExhausted`                    |
| The scheduler has not run yet, or did not answer                     | `unspecified`                          |

A subscription holds up to 256 indications between two turns of the agent; when the dApp does not keep up the oldest
goes and the agent counts it as dropped.

## Using functions 13, 15 and 17 from Python

```python
from ocudu_e3 import E3Client, E3AP_SUPPORTED_CAPABILITIES, TimeAlignment, llc

with E3Client("127.0.0.1", capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
    client.setup()
    print(client.ran_function(llc.SERVICE_MODEL_LLC).data["report_styles"])   # from E2SM-LLC-RANFunctionDefinition
    llc.subscribe_measurements(client, period_ms=10)                          # or time_alignment=TimeAlignment(20)
    llc.subscribe_csi_copy(client)
    for indication in client.indications():                                   # LlcIndication
        for buffer in indication.rlc_buffers:
            print(indication.radio_time, buffer.ue.rnti, buffer.lcid, buffer.buffer_bytes, buffer.time_to_live_ms)
        for harq in indication.harq_statistics:
            print(harq.ue.rnti, harq.ack, harq.nack, harq.dtx)
        for report in indication.csi_reports:
            print(report.ue.rnti, report.channel, report.report_config_id, report.part1, report.part2)
```

`e3ap_test_server --synthetic-ran 1 --llc 1` serves function 13 without a gNB, with two **synthetic** UEs whose buffers,
HARQ counts and CSI bits are patterns, not measurements (`tests/unittests/dapp/fixtures/synthetic_slot_cell.h`).

```python
from ocudu_e3 import (E3Client, E3AP_SUPPORTED_CAPABILITIES, TimeAlignment, PolicyMember, PolicyRatioGroup,
                      E3ProtocolError, ran_events)

with E3Client("127.0.0.1", capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:   # asks for radioTime
    setup = client.setup()
    events = client.ran_function("E3SM-OCUDU-RAN-EVENTS")       # by name: the number is the RAN's choice
    assert setup.granted("radioTime")
    # Event streams, batched every 20 ms, for one UE.
    client.subscribe(["slice.allocation", "fapi.crc"], ran_function=events, periodicity_us=20000,
                     subscription_data=ran_events.subscription_data(client.codec, rnti_filter=[0x4601]))
    # The slot snapshot every 20 slots.
    client.subscribe(["slot.snapshot"], ran_function=events, time_alignment=TimeAlignment(every_n_slots=20, phase=0))
    indication = client.next_indication()
    for record in indication.records:                 # RanEvent: stream, cell, radio_time, sequence, dropped, fields
        print(record.stream, record.radio_time, record.fields)
    # Slice quota 200 slots after the slot of the last record, for 100 slots (E3SM-RC, when the RAN enables it).
    target = indication.records[-1].radio_time.advanced(200)
    quota = PolicyRatioGroup([PolicyMember("00101", sst=1, sd=1)], min_ratio=20, max_ratio=60)
    try:
        result = client.slice_prb_quota([quota], cell=0, target_time=target, validity_slots=100)
        assert result.applied_time.same_slot(target)
    except E3ProtocolError as error:                  # cause "targetTimeMissed": error.applied_time is the slot seen
        print(error.cause, error.applied_time)
```

`e3ap_test_server --synthetic-ran 1` (`tests/unittests/dapp/fixtures/e3ap_test_server.cpp`) serves both functions
without a gNB over a synthetic cell: 30 kHz, 51 RBs, slices {00101, SST 1, SD 1} and {00101, SST 1, SD 2}, one slot
every 500 µs, `slice.allocation` and `fapi.crc` records. It schedules nothing.

## Tests

| Test                                                                                                                       | What it shows                                                                                                                                                                                                                                                                                                           |
| -------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `dapp_e3_ran_function`                                                                                                     | the interface rules with a scripted function: the numbering of indications through a modification and across a loss, advertisement, `radioTime` grant, `timeAlignment`, radio time on indications, timed controls, deferred completion, `appliedTime`, `targetTimeMissed`                                               |
| `dapp_e3_ran_events_codec`, `dapp_e3_ran_events`                                                                           | every record on the wire; arming, typed records, filters, sampling, rate cap, drop policy, slot alignment, slots decided in a row without a lost snapshot, drops and their count, sequence and loss count through a modification, the open batch of a modified stream, refusals, `seam.stats`                           |
| `dapp_e3_rc_function`                                                                                                      | targets (next, relative, absolute across a hyper frame), validity, the three ways to miss a slot, one mailbox for E3 and other submitters, refusals, partial application; the REPORT services of a core as telemetry, also without the control                                                                          |
| `rc_report_function_core_test`                                                                                             | the REPORT services of E2SM-RC on one core behind the CU-CP E2 agent and the E3 adapter: the same definition, the same octets over E2 and E3 for a copied message, the call process outcome, the RRC state changes, the on-demand report, refusals                                                                      |
| `scheduler_slice_policy_test`                                                                                              | the slice policy core on the scheduler test bench: the same quota over E2SM-RC, E2SM-CCC and function 15 at the same slot with the same read-back, the stored configuration after a control, a missed target, an override and its expiry, a control that ends an override, the default slices, the PUSCH RBs of a slice |
| `dapp_e3_scheduler_slot_control`                                                                                           | the scheduler test bench behind the agent: a dApp sees its quota in the snapshot of exactly the target slot, the grants of that slot obey it, a missed target, a validity revert                                                                                                                                        |
| `dapp_service_e3_wiring`, `dapp_config.e3ap_*`                                                                             | what the application creates with and without `e3ap_sctp`, the YAML keys                                                                                                                                                                                                                                                |
| `dapp_e3ap_python.ran_functions`                                                                                           | the Python client: vectors shared with C++, and the slot-aligned loop against the loopback agent, once under the default function numbers and once with every function renumbered (`RenumberedRanFunctionTests`)                                                                                                        |
| `kpm_function_core_test`                                                                                                   | function 14 and E2SM-KPM on one core, with a scripted RIC and a scripted measurement provider: the same definition, one collection and the same octets over E2 and E3, streams, refusals, radio time                                                                                                                    |
| `dapp_e3ap_python.kpm`                                                                                                     | the Python client of function 14: the containers, and the reports of the loopback agent; the E2SM-KPM octets when `OCUDU_E2SM_KPM_ASN1` names the O-RAN module                                                                                                                                                          |
| `scheduler_llc_e2_e3_test`                                                                                                 | function 13 and E2SM-LLC on the scheduler test bench: advertisement, refusals, the same octets over E2 and E3 for every slot of a report grid, a slot-aligned E3 subscription sharing the stream of an E2 one, CSI copies                                                                                               |
| `dapp_e3ap_python.llc`                                                                                                     | the Python client of function 13: the reference vectors of the E2SM-LLC codec, and the reports of the loopback agent                                                                                                                                                                                                    |
| `dapp_dummy_ru_e2e.e3_llc`                                                                                                 | function 13 against a real DU with the dummy RU and a test-mode UE: periodic reports without a gap, HARQ counts, CSI copies                                                                                                                                                                                             |
| `scheduler_llc_e2_e3_test` (`scheduler_llc_control_test.*`, `scheduler_llc_grant_test.*`)                                  | the controls of function 13 and of E2SM-LLC on the scheduler test bench: advertisement only with the authority, the same octets and outcome over both interfaces, targets, validities, late controls, ownership, the release at a disconnect, refusals by name                                                          |
| `dapp_dummy_ru_e2e.e3_llc_control`                                                                                         | the controls of function 13 from Python against a real DU with the dummy RU: delegation, 200 controls of grants built from the buffer status, late grants, release, and the latency                                                                                                                                     |
| `scheduler_llc_e2_e3_test` (`scheduler_llc_control_test.the_channels_of_a_dapp_that_disconnects_return_to_the_du_at_once`) | `on_peer_closed()`: the agent calls it when a dApp closes its association, and function 13 returns its channels to the DU at the next slot                                                                                                                                                                              |
| `dapp_dummy_ru_e2e.e3_slot_control`                                                                                        | the same loop against the scheduler of a real DU with the dummy RU, and the control latency                                                                                                                                                                                                                             |
