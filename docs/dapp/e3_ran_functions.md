<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E3 RAN functions: the interface, the function table, and how to add one

The E3 agent (`e3ap_sctp_server`) runs the E3AP procedures and knows nothing about the content of a RAN function.
Every function is an object behind one interface, `e3_ran_function`. This is the E3 half of the "RAN Function
Core" of the E3/E2 convergence plan (`docs/e3-e2-convergence-plan.md`, §9.2, decision UNI-ARCH, work package
WP-UNI-1): one implementation per service model, an adapter per transport. The E2 half is not written yet; the E2
service models still run in `lib/e2`.

The split follows the layering that **Northeastern's libe3 and the OAI dApp framework** use for E3 (E3AP is
service-model agnostic, E3SMs define the content) and that **O-RAN WG3** uses for E2AP and the E2SMs. The design
rules are R1 to R6 of the plan (§9.8, decision GRAM-RULES).

## Function table

| Id | Advertised name | Version | ASN.1 module | Telemetry | Controls | Served when |
|---|---|---|---|---|---|---|
| 1 | `spectrum_sm` | 1 | `SPECTRUM-SM` (`interop/libe3/e3sm-spectrum-v1.asn1`, Northeastern University) | 1..5: sensing and cell configuration indications | 1: PRB block; 2: sensing policy | `spectrum_sm` is enabled, with function 12 and its uplink grid source ([e3sm_isac.md](e3sm_isac.md#the-spectrum-service-model-ran-function-1)) |
| 10 | `E3SM-OCUDU-PHY-DATA` | 1.0.0 | `OCUDU-TELEMETRY-SM` (`e3sm-ocudu-telemetry-v1.asn1`) | 1..5, 8: PUSCH, SRS, DM-RS, gNB JSON, PUSCH grid (6 and 7 are retired) | — | always |
| 11 | `E3SM-DAPP-MGMT` | 1.0.0 | `E3SM-OCUDU-DAPP-MGMT-V1` (`e3sm-ocudu-dapp-mgmt-v1.asn1`) | — | 1: `ManagementRequest` | the agent has a management service |
| 12 | `E3SM-ISAC` | 1.0.0 | `E3SM-ISAC` (`e3sm-isac-v1.asn1`) | 1..8: sensing products and the task state; a product is advertised when its source exists | 1: sensing schedule; 2: quiet window (with `isac_tasks`) | `isac` is enabled (default) and the agent has the portable data store ([e3sm_isac.md](e3sm_isac.md)) |
| 13 | `E3SM-LLC` | 01.00.05 | `E2SM-LLC-IEs` of O-RAN WG3 (`schemas/e2/e2sm-llc/o-ran-wg3-e2sm-llc.asn`) in the containers of `E3SM-LLC` (`e3sm-llc-v1.asn1`) | 1: Lower Layers Information Copy (CSI); 2: Lower Layers Measurements | — | `llc` is enabled; needs the slot control plane, and the seam drain worker for telemetry 1 |
| 15 | `E3SM-RC` | 1.0.0 | `E3SM-RC` (`e3sm-rc-v1.asn1`) | — | 1: slice-level PRB quota | `rc_control` is enabled, and the agent has a slot control plane |
| 17 | `E3SM-OCUDU-RAN-EVENTS` | 1.0.0 | `E3SM-OCUDU-RAN-EVENTS` (`e3sm-ocudu-ran-events-v1.asn1`) | 1..12 and from 14 on: seams; 13: `slot.snapshot` | — | `ran_events` is enabled; the seam streams need the seam drain worker, stream 13 the slot control plane |

The identifiers of the table are the defaults. They are data of the registry, not constants of the functions:
`e3ap_sctp_server_config::ran_function_ids` (telemetry, management, rc, ran_events, isac, spectrum) gives each built-in function its
identifier, and `create()` refuses identifiers that are zero or repeat. What identifies a function to a dApp is the
advertised name and version, as the shared grammar says ("two RANs may number their functions differently; a dApp
that matches on these is not misled"): the Python client finds a function with `client.ran_function(name)` and falls
back to the default numbers only for a function that states no name, which is what a peer of the root grammar is
sent. The application does not expose the identifiers in its YAML; `e3ap_test_server --ran-function-ids T,M,R,E`
does, for tests. The text below calls the functions by their default numbers.

Identifiers 14 (KPM) and 16 (DAPP-CONFIG) of the placement table of the plan are not implemented and
not advertised. Function 13 advertises the object identifier of the O-RAN module whose information elements it
carries, 1.3.6.1.4.1.53148.1.1.2.5. No other function advertises one: none of the OCUDU service models has a
registered one, and function 15 is not E2SM-RC itself (see below).

Function 13 is not created by the agent: the application creates it, with the core that the E2 agent also
serves, and hands it over through `e3ap_sctp_server_config::ran_functions`. It lives in `lib/ran_functions/llc`.

The setup response lists what is served, in this order. A peer that states no capabilities (the root grammar of an
unpatched libe3) receives the identifiers without name and version, as before.

## E3AP capabilities that functions rely on

| Capability | Granted | What it carries |
|---|---|---|
| `fragmentation`, `subscriptionModification` | always | as before, see [e3_wire.md](e3_wire.md) |
| `byReference` with `dataChannel` | together, when the agent serves a data channel (`data_channel_enabled`, the default) and the dApp asked for both | shared regions whose descriptors the dApp collects on the data channel, see [e3_data_channel.md](e3_data_channel.md) |
| `radioTime` | when the agent has a slot control plane (`e3ap_sctp_server_config::slot_control`) | `radioTime` on indications, `timeAlignment` on subscriptions, `targetTime` / `validitySlots` on controls, `appliedTime` on control responses |

With `radioTime`:

- **Indications** carry the radio time that their function states: frame, slot, slots per frame (from the
  numerology), the cell, and, once the scheduler of the cell runs, the hyper frame and `utc`. `utc` is the wall-clock
  time at which the scheduler starts to decide that slot: exact for a slot snapshot and for the `appliedTime` of a
  control, extrapolated from the slot clock of the cell for the slot of a PHY or FAPI record
  ([slot_timing.md](slot_timing.md)). The scheduler decides a slot ahead of its transmission by the processing
  delay of the cell, so this is not the time of the slot on the air. Function 10 states the slot of its PHY records,
  function 17 the slot of its first record.
- **`timeAlignment`** reaches the function. Function 17 honours it for `slot.snapshot`. Function 10, function 17
  for its event streams, functions 12 and 1, and the functions without telemetry refuse it with cause `invalidRequest` and a text that
  says why. Without the capability the agent refuses it before the function is asked.
- **`targetTime` and `validitySlots`** reach the functions whose controls are slot targeted (functions 15, 12 with
  its tasks, and 1). The
  agent refuses them with `invalidRequest` for the others, and without the capability.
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

**Delivery by reference** is one small hook, the same for every function. When the dApp asked for it and may
receive it, `e3_subscription_context::regions` is the pool of the agent and
`e3_subscription_context::minimum_by_reference_bytes` the threshold. A function that has bulk data takes a region
from the pool (once, and keeps it for all its subscriptions by reference: the pool returns a shared pointer),
names it in `regions()`, writes the bulk part of an object into a row (`e3_shared_region::write()`, or
`begin()`/`append()`/`commit()` for chunks) and states the row in `e3_indication::by_reference`. The agent does
the rest: the budget and the quota per dApp, the descriptor on the data channel before the response, the
revocation, the retirement of a region without a user. A function that ignores the hook delivers in band.
Before taking a row a function asks `next_row_free()`, which is false while the row is within its retention, and
falls back (functions 12 and 17 send in band, function 10 leaves the object in the store queue).

**The encoding of the peer.** `e3_peer::encoding` (in the context of a subscription and in a control request) says
whether the session is APER or Protobuf. The agent encodes the E3AP envelope either way; the octets of a service
model are the function's own. A function whose peers read those octets in the encoding of their session, as the
dApps of the OpenAirInterface framework do, refuses the sessions it cannot serve: function 1 refuses Protobuf.

What the agent does, for every function alike:

| Procedure | Agent | Function |
|---|---|---|
| Setup | lists `definition()` of every function | — |
| Subscription | checks the dApp, the identifiers against `definition()`, the capabilities, the repeat rule, the limits; for delivery by reference checks that the dApp has connected its data channel, lends the function its region pool, accounts the regions that the subscription names (budget, quota per dApp) and sends their descriptors to the dApp before the response | `admit()`: service-model parameters, reservation of its sources; `regions()`: the regions whose rows its indications name |
| Modification | builds the new request, `admit()`s it, drains the old subscription, calls `succeed()`, hands the sequence numbers on, drops the old one | `succeed()`: skip what the predecessor delivered, go on from its loss counts |
| Indications | `drain()`s each subscription at its tick; numbers the indications of each telemetry of the subscription from one (`sequence`), through modifications; fragments, by-reference descriptor, `radioTime` | hands encoded payloads to the sink; states in its payload what it lost before, cumulatively through modifications |
| Control | reassembles fragments, checks the identifier, the capabilities and the size; sends the one `E3-ControlResponse` | `execute()`, and `poll()` for a later outcome under the token of the request |
| Delete, release, expiry, lost association | destroys the subscription | the destructor releases what was reserved |

Threads. The agent calls every method from its worker thread. A function is never called on a radio thread and
never waits for one: it takes its data from sources that the radio threads feed without waiting (the portable data
store, the seam rings, the slot control plane) and encodes on the worker of the agent. A control that depends on
the radio (a target slot) returns `nullopt` from `execute()` and is completed from `poll()`.

The registry is a vector of functions that the agent owns, fixed at creation. There is no plug-in loading.
`e3ap_sctp_server_config::ran_functions` adds functions to the built-in ones; the unit tests use it to script a
function. E3AP `serviceUpdate` (functions that change after setup) is not implemented and not granted.

## How to add a RAN function

1. Write the service model as an ASN.1 module in `schemas/e3/` (R2 of the plan: where O-RAN already defines the
   IEs, reuse them). Use type names with a prefix of their own: all modules are compiled into one asn1c library.
   Add the module and its PDUs to `E3_SCHEMAS` and the `-pdu=` list in `lib/dapp/CMakeLists.txt`, to the install
   list in the top-level `CMakeLists.txt`, and copy it to `python/ocudu_e3/schema/`.
2. Write the codec next to the function (`lib/dapp/e3/ran_functions/<name>_codec.cpp`) with the helpers of
   `asn1_codec_internal.h`, and its types in a public header when clients or tests need them.
3. Implement `e3_ran_function` in `lib/dapp/e3/ran_functions/`. Keep every reservation in the subscription object,
   so that its destructor is the one place that releases it.
4. Create the function in `e3ap_sctp_server::create()` from a configuration field, and only when what it needs is
   present. A function that cannot serve an identifier does not advertise it (rule C-03, "advertised =
   implemented").
5. Add the Python side in `python/ocudu_e3/` (schema name in `schema.py`, a module that builds and reads the
   payloads), and pin the wire with vectors shared by a C++ and a Python test.
6. Add the row to the table above and to `schemas/conformance/features.yaml`.

## Function 17: E3SM-OCUDU-RAN-EVENTS

The seams of [seams.md](seams.md) as event streams, and the slot snapshot of [slot_timing.md](slot_timing.md) as a
slot-aligned stream. The seam catalogue follows the hook catalogue of **Microsoft Janus / jbpf**; the record
fields use the names of the **SCF 5G FAPI** PHY API and the 3GPP identity IEs.

| Telemetry | Stream | Trigger | RNTI filter applies |
|---|---|---|---|
| 1 | `ue.identity` | event | yes |
| 2, 3, 4 | `fapi.dl_tti`, `fapi.ul_tti`, `fapi.ul_dci` | slot, one record per PDU | yes |
| 5 | `fapi.tx_data` | slot, one record per TB | no |
| 6, 7, 8, 10 | `fapi.crc`, `fapi.uci`, `fapi.srs`, `fapi.rx_data` | event | yes |
| 9 | `fapi.rach` | event, one record per preamble | no |
| 11 | `slice.allocation` | slot, one record per slice | no |
| 12 | `seam.stats` | periodic (1 s) | no |
| 13 | `slot.snapshot` | slot aligned | selects grants and UEs |
| 14 | `sched.input` | event, one record per indication of the MAC to the scheduler | yes, for the records that state an RNTI (UL BSR, PHR, Timing Advance Report) |
| 15 | `sched.harq` | event, one record per transmission, feedback and timeout of a HARQ process | yes |
| 16 | `ue.lifecycle` | event | yes, for creation and reconfiguration (the other records state no RNTI) |
| 17 | `rrc.procedure` | event, one record at the start and one at the end of an RRC procedure | yes |
| 18 | `ngap.procedure` | event, one record at the start and one at the end of an NGAP procedure of a UE | no |
| 19 | `e1ap.bearer` | event, one record at the start and one at the end of an E1AP bearer context procedure | no |

The streams from 14 on were appended to version 1 of the service model: their records are extension additions of
`RanEvents-Body`, so the octets of streams 1 to 13 are unchanged and a decoder of the earlier module skips them.

The seams `slot.clock` and `slot.control_applied` are not exported.

Every record has a header: cell, radio time (as `E3-RadioTime`), monotonic time of the RAN host, position of the
record in its seam, and the number of records of the stream that this subscription lost before it.

**Sequence and `dropped` across a modification.** `E3-IndicationMessage.sequence` counts the indications of one
stream of one subscription from one; the agent assigns it for every function, so a gap is an indication that was
made and not delivered. `dropped` counts what the function lost before it made an indication: a full queue, the
rate cap, the ring of the seam, a slot without a snapshot. Neither restarts when the subscription is modified:
`succeed()` adds the losses of the subscription it replaces (and keeps the base of the ring losses), and the agent
hands the sequence numbers on. Both restart with a new subscription, which shows as `sequence` 1. Function 10
follows the same rule with `droppedObjects`; the full statement is in
[e3_wire.md](e3_wire.md#sequence-and-loss-counts).

**Event streams (1..12 and from 14 on).** A seam is armed while at least one subscription names its stream, and at no other time.
The seam drain worker (its own thread) copies each record into a bounded queue per subscription and stream; the
worker of the agent encodes the queued records into indications of up to 64 records.

| Parameter | Where | Meaning |
|---|---|---|
| `periodicity` | E3AP subscription request | minimum interval between two indications of a stream (batching interval). Zero or absent: every tick of the agent |
| `cell` | `RanEvents-SubscriptionData` | keep the records of one cell. A cell that the function does not serve is refused |
| `rntiFilter` | idem | keep the records of up to 32 UEs. Records that carry no RNTI pass |
| `sampleEveryN` | idem | keep one record out of N, per stream |
| `dropPolicy` | idem | `dropOldest` (default), `dropNewest`, or `coalesceLatest` (only the latest record between two indications) when the queue of 2048 records is full |
| `maximumRecordsPerSecond` | idem | rate cap of the subscription, a token bucket of one second. Records above it are dropped and counted |

The filters of a subscription run on the drain worker. The registry keeps its one host-side filter per seam open,
so an armed seam copies every record whatever the filters of its subscriptions are.

**`slot.snapshot` (13).** The subscription carries `timeAlignment {everyNSlots, phase, cell}` and names stream 13
alone. One record is delivered for every slot whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot`
equals `phase` modulo `everyNSlots`. The record holds the slice limits and usage, the grants of the slot and, with
`snapshotUes`, the per-UE scheduler state. The scheduler writes snapshots only while a subscription exists, one
per slot, into the ring of the cell, which keeps the last 15 ([slot_timing.md](slot_timing.md)). A sampler thread
of the function follows the snapshots by their publication number: at each wake it looks at the slot clock of
every snapshot published since its last look and copies those that a subscription wants. It sleeps through the
slots that nobody wants and looks every 100 µs around a wanted one, so a snapshot leaves within a slot of its
decision. It neither spins nor is woken by the scheduler. Because it takes snapshots by number and not "the last
one", it loses none when it wakes late or when the scheduler, held up for some milliseconds, decides the slots
that it owes a few tens of microseconds apart; both happen on a loaded host. A slot that the scheduler skipped,
or that left the ring before the sampler came (it was more than 15 slots late), is counted in `dropped`. A
subscription starts at the slot in which it is admitted: the snapshots that the plane still holds from an
earlier subscription are not delivered, and the slots that passed without a subscription are not counted in
`dropped`. The response states the
period in microseconds once the numerology of the cell is known. A snapshot with many UEs exceeds 32 KiB and then
needs the `fragmentation` capability.

**By reference.** With `deliveryMode byReference` a slot snapshot whose encoding reaches
`minimumByReferenceBytes` is written whole into a row of a region that the snapshot subscriptions of the function
share (rows of 512 KiB). Its indication carries the same record **without its UE list**, which is what makes a
snapshot large, and a tensor descriptor with `elementType uint8` and `layoutId 1`: "the row holds the APER
encoding of the complete `RanEvents-IndicationData`". A dApp reads the slot, the slices and the grants from the
message at once and the UEs from the row; the Python client returns the complete record. A snapshot below the
threshold, one that fits no row and one that finds no row free (the row retention) go in band as before, so none
is lost to the choice. The seam streams stay in band: a subscription by reference that names only those is
admitted and names no region.

**Cells.** The function serves the cells that it advertises in `RanEvents-RanFunctionData.cells` (the cells of the
DU). A request that names another cell, in `timeAlignment.cell` or in the `cell` of `RanEvents-SubscriptionData`,
would be admitted and deliver nothing, so it is refused at admission with cause `invalidRequest` and a text that
names the cell and lists the cells served. So is a slot snapshot request whose two cell fields disagree. Function 15
does the same for the cell of its control header, when the control arrives.

## Function 15: E3SM-RC

Selected **O-RAN E2SM-RC** controls over E3 (placement table G-14 of the plan). One control: the slice-level PRB
quota, E2SM-RC CONTROL style 2 (Radio Resource Allocation Control), action 6, which is also the `O-RRMPolicyRatio`
attribute of **E2SM-CCC**. It is the E3 counterpart of the Janus `mac_sched_slice_mgmt` SET.

**Why a mirror and not the E2SM-RC octets.** The E2 stack of OCUDU has no ASN.1 source for E2SM-RC: its types are
hand-written packers of the generic RAN parameter tree, and the decoder of this action sits in the E2 agent next
to the DU configurator. Reusing them would link the E2 agent into the dApp libraries and leave a dApp without a
module to compile. `e3sm-rc-v1.asn1` therefore states the same information elements as typed fields, one for each
RAN parameter of the action (RRM Policy Ratio List, Group, Member, PLMN Identity, S-NSSAI, Min / Max / Dedicated
PRB Policy Ratio), with the E2SM-RC style and action numbers in the control header.

**Semantics.**

- The ratios are percentages of the downlink RBs of the cell, with `dedicated <= min <= max`. The function
  converts them into RB limits as the DU does for `O-RRMPolicyRatio`.
- The control becomes one `slice_allocation` actuation of the **slot mailbox** of the cell. The DU submits the
  slice reconfigurations of E2SM-RC, E2SM-CCC and the remote commands to the same mailbox, so controls from E2 and
  from E3 are ordered by slot in one place and the later one wins ([slot_timing.md](slot_timing.md)).
- `targetTime`: absent or `next` (the next slot that the scheduler decides), `relativeSlots` (that many slots after
  the slot in which the control reaches the RAN), or `absolute` (frame, slot, optional hyper frame, on the slot
  grid of the cell). `validitySlots`: the scheduler restores the previous limits after that many slots.
- The response comes when the scheduler acted. Positive: `appliedTime` is the slot of the application and
  `E3RC-ControlOutcome` says whether every member was applied. A target closer than the minimum lead of the cell
  (advertised in the function data, `rc_minimum_lead_slots`), or one that the scheduler finds passed, is refused
  with `targetTimeMissed` and the slot seen; a late control is never applied.
- The control changes the state of the scheduler, as a timed override does. It does not rewrite the stored DU
  configuration. The DU manager forwards an `O-RRMPolicyRatio` from E2 only when it differs from the stored
  configuration, so an E2 control that repeats the stored values does not undo an E3 quota.

**Authority.** The function is off unless the configuration enables it (`e3ap_sctp.rc_control`). That switch is
the whole authority today: every dApp that can reach the endpoint may send the control. The role-based authority
of the plan (IMP-09) is not implemented.

## Function 13: E3SM-LLC

The REPORT services of **O-RAN WG3 E2SM-LLC** (O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05) for dApps, as **Cohere**
asked for the USM dApp (plan COH-01, decision G-21). It follows rule R2 of the plan in its strict form: the
function defines no information element. A dApp exchanges with the RAN the octets that an xApp exchanges with the
DU over E2, encoded in APER from the O-RAN module.

| E2AP field of E2SM-LLC | Where it travels in E3AP |
|---|---|
| RAN Function Definition (`E2SM-LLC-RANFunctionDefinition`) | `E3-RanFunctionDefinition.ranFunctionData` |
| RIC Event Trigger Definition and RIC Action Definition | `E3-SubscriptionRequest.subscriptionData`, as `E3LLC-SubscriptionData {eventTrigger, actionDefinition}` |
| RIC Indication Header and RIC Indication Message | `E3-IndicationMessage.protocolData`, as `E3LLC-IndicationData {indicationHeader, indicationMessage}` |
| RIC Style Type of the REPORT service | the telemetry identifier: 1 Lower Layers Information Copy, 2 Lower Layers Measurements |

The two containers of `schemas/e3/e3sm-llc-v1.asn1` exist because E2AP has two fields where E3AP has one.

**One core, two adapters.** `lib/ran_functions/llc/llc_service` implements the services once. `e3sm_llc_function`
(this function) and `lib/e2/e2sm/e2sm_llc` (RAN function 5 of the E2 agent) hand it the octets of a subscription
and forward the octets of its reports. Subscriptions that ask for the same report on the same slot grid share
one collection and one encoding, whichever interface they come from: the indication message that an xApp receives
and the one that a dApp receives for a slot are the same octets (`scheduler_llc_e2_e3_test`).

**Timing.**

- The reporting period of event trigger format 2 (milliseconds) is the period of the reports. It becomes a grid of
  slot indices, so that subscribers with the same period receive the same slots.
- `timeAlignment` replaces it by a slot grid (`everyNSlots`, `phase`, `cell`): the way to ask for a period in
  slots, which E2SM-LLC cannot state. It needs the `radioTime` capability.
- `periodicity` is not a parameter of this function. A value that differs from the resulting period is refused
  with `invalidRequest` rather than ignored. The response states the period in microseconds.
- `radioTime` of an indication is the slot of the report: the slot of the measurements (the one that the slot time
  stamp of the message states), or the slot in which the copied CSI was received.

**What is served and what is refused** is the same as over E2 and is listed with its data sources, its limits and
its cost in [../e2/e2sm_llc.md](../e2/e2sm_llc.md): periodic DL RLC buffer status, DL HARQ statistics and slot
time stamp; copies of CSI. Refused with `invalidRequest` and a text: SRS copies, the DL PDCP buffer status, event
conditions connected by "and", by-reference delivery, more than one telemetry identifier in a subscription, a
telemetry identifier that is not the style of the action definition. The function has no control.

A subscription holds up to 256 indications between two turns of the agent; when the dApp does not keep up the
oldest goes and the agent counts it as dropped.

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

`e3ap_test_server --synthetic-ran 1 --llc 1` serves function 13 without a gNB, with two **synthetic** UEs whose
buffers, HARQ counts and CSI bits are patterns, not measurements
(`tests/unittests/dapp/fixtures/synthetic_slot_cell.h`).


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
without a gNB over a synthetic cell: 30 kHz, 51 RBs, slices {00101, SST 1, SD 1} and {00101, SST 1, SD 2}, one
slot every 500 µs, `slice.allocation` and `fapi.crc` records. It schedules nothing.

## Tests

| Test | What it shows |
|---|---|
| `dapp_e3_ran_function` | the interface rules with a scripted function: the numbering of indications through a modification and across a loss, advertisement, `radioTime` grant, `timeAlignment`, radio time on indications, timed controls, deferred completion, `appliedTime`, `targetTimeMissed` |
| `dapp_e3_ran_events_codec`, `dapp_e3_ran_events` | every record on the wire; arming, typed records, filters, sampling, rate cap, drop policy, slot alignment, slots decided in a row without a lost snapshot, drops and their count, sequence and loss count through a modification, refusals, `seam.stats` |
| `dapp_e3_rc_function` | targets (next, relative, absolute across a hyper frame), validity, the three ways to miss a slot, one mailbox for E3 and other submitters, refusals, partial application |
| `dapp_e3_scheduler_slot_control` | the scheduler test bench behind the agent: a dApp sees its quota in the snapshot of exactly the target slot, the grants of that slot obey it, a missed target, a validity revert |
| `dapp_service_e3_wiring`, `dapp_config.e3ap_*` | what the application creates with and without `e3ap_sctp`, the YAML keys |
| `dapp_e3ap_python.ran_functions` | the Python client: vectors shared with C++, and the slot-aligned loop against the loopback agent, once under the default function numbers and once with every function renumbered (`RenumberedRanFunctionTests`) |
| `scheduler_llc_e2_e3_test` | function 13 and E2SM-LLC on the scheduler test bench: advertisement, refusals, the same octets over E2 and E3 for every slot of a report grid, a slot-aligned E3 subscription sharing the stream of an E2 one, CSI copies |
| `dapp_e3ap_python.llc` | the Python client of function 13: the reference vectors of the E2SM-LLC codec, and the reports of the loopback agent |
| `dapp_dummy_ru_e2e.e3_llc` | function 13 against a real DU with the dummy RU and a test-mode UE: periodic reports without a gap, HARQ counts, CSI copies |
| `dapp_dummy_ru_e2e.e3_slot_control` | the same loop against the scheduler of a real DU with the dummy RU, and the control latency |
