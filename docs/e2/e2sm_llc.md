<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E2SM-LLC and E3SM-LLC: the Lower Layers Control REPORT services

E2SM-LLC is the **O-RAN WG3** service model "Lower Layers Control" (O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05; ASN.1
module `E2SM-LLC-IEs`, object identifier 1.3.6.1.4.1.53148.1.1.2.5, tag `r005-v01.01` of
<https://gitlab.o-ran.org/wg3/e2sm-llc>). OCUDU serves its REPORT services at the DU on two interfaces:

- over **E2**, as RAN function 5 `ORAN-E2SM-LLC` of the DU E2 agent, to xApps;
- over **E3**, as RAN function 13 `E3SM-LLC` of the E3 agent, to dApps. This is the requirement of **Cohere
  Technologies** for the USM dApp: "equivalent LLC functionality ported to E3" (plan COH-01, COH-05 to COH-08,
  decision G-21).

Both are adapters of one implementation, so an xApp and a dApp read the same octets. The CONTROL services
(logical channel delegation, per-slot grants, precoders) are not served and not advertised on either interface. Their
first step exists below the interfaces: the codec of CONTROL style 1 and the scheduler mechanism that holds a
delegated logical channel back (see [Logical channel delegation](#logical-channel-delegation-the-first-step-of-control-style-1)).

This is work package WP-LLC-1 and the first steps of WP-COH-1 of the E3/E2 convergence plan
(`docs/e3-e2-convergence-plan.md` section 10, items LLC-00, -01, -04, -05, -06, -08, -09).

## What is implemented, by clause of the specification

| Clause | Item | Status | Test |
|---|---|---|---|
| 8.4, ASN.1 | Codec of the REPORT elements (LLC-00) | implemented | `e2sm_llc_asn1_test`: 32 reference vectors that asn1c and asn1tools both produce |
| 8.2.1.6 to 8.2.1.8, 8.3.25, 8.3.27, ASN.1 | Codec of the control header, of the logical channel handling control and of its outcome (LLC-10, LLC-16) | **coded, not served**: no RAN function decodes a control with it yet | `e2sm_llc_asn1_test`: 6 more reference vectors that asn1c and asn1tools both produce |
| 7.6.2, 8.3.25 | Scheduler side of the logical channel handling: slot actuation `lc_delegation` (LLC-10) | **mechanism only**, reachable through the slot mailbox, not through E2 or E3 | `scheduler_slot_control_test` (`scheduler_lc_delegation_test.*`), `sched_ue_context_test` |
| 7.1, 7.2, 8.2.2 | RAN function definition, name `ORAN-E2SM-LLC`, the object identifier (LLC-01) | implemented; lists the styles whose sources the node has, and no CONTROL style | `e2sm_llc_test.e2_setup_announces_the_function_with_the_report_styles` (octet for octet the asn1c encoding), `advertised_vs_implemented_test` |
| 7.3.3, 8.2.1.1.2 | Event trigger style 2, periodic, format 2 (LLC-05) | implemented | `llc_service_test.periodic_buffer_status_reports_follow_the_slot_grid` |
| 7.3.2, 8.2.1.1.1 | Event trigger style 1, lower layers information event, format 1 (LLC-02) | **partial**: arrival of CSI of any UE, of a UE or of a group; conditions connected by "or"; the condition identifier in the indication header | `llc_service_test.csi_reports_are_copied_as_received` |
| 8.3.12, 8.3.13 | Associated UE information: individual UEs, groups of UEs | **partial**: UEs by `gNB-DU-UEID`; groups by NR CGI of a served cell and by UE list; items connected by "or" | `llc_service_test.associated_ue_information_selects_the_ues` |
| 7.4.3, 8.2.1.2.2, 8.2.1.4.2 | REPORT style 2, action definition format 2, indication message format 2, at most 63 measurements per message (LLC-05) | implemented | `e2sm_llc_test.periodic_subscription_yields_indications_with_the_measurements`, `e2sm_llc_asn1_test.measurement_bounds` |
| 8.3.21 | DL RLC buffer status with head-of-line time to live (LLC-06) | **partial**: see "Time to live" below | `llc_service_test.head_of_line_arrival_comes_from_the_rlc_seam`, `scheduler_lower_layers_snapshot_test` |
| 8.3.22 | DL PDCP buffer status (LLC-07) | **not implemented**: a DU has no PDCP entity. Refused with a cause, never advertised as a measurement | `llc_service_test.requests_that_cannot_be_served_are_refused` |
| 8.3.23 | DL HARQ statistics: ACK, NACK, DTX since the last report (LLC-08) | implemented for one codeword; the MU-MIMO counts are 0 | `llc_service_test.harq_statistics_count_since_the_last_report`, `scheduler_lower_layers_snapshot_test.harq_counters_are_the_reports_that_the_scheduler_was_handed` |
| 8.3.17, 8.3.18 | Slot information and slot time stamp, UTC as NTP 64-bit (LLC-09) | **partial**: see "Slot time stamp" below | `llc_time_stamp.ntp_format_and_utc`, `llc_service_test.a_host_clock_that_keeps_tai_is_corrected_to_utc` |
| 7.4.2, 8.2.1.2.1, 8.2.1.4.1, 8.3.20 | REPORT style 1 for CSI: raw part 1 and part 2 bits, `CSI-ReportConfigId`, channel (LLC-04) | implemented | `mac_test` (`raw_csi_seam_carries_the_bits_and_the_report_configuration`), `e2sm_llc_test.csi_copy_subscription_yields_an_indication_per_arrival` |
| 8.3.19 | REPORT style 1 for SRS: raw IQ in O-RAN CUS format (LLC-03) | **not implemented** (WP-LLC-2). The information elements are coded; nothing produces them. Refused with a cause | `e2sm_llc_test.unsupported_requests_are_refused_with_a_cause` |
| 7.6, 8.2.1.6 to 8.2.1.8, 8.3.25 to 8.3.27 | CONTROL styles 1 and 2 and their outcomes as services (LLC-10 to LLC-16) | **not implemented**, not advertised. A RIC Control Request is answered with a failure. The DL scheduling control (8.3.26) is not coded | `e2sm_llc_test.control_requests_are_refused` |
| 7.5, 7.7, 7.8 | INSERT, POLICY, QUERY | void in the specification; INSERT and POLICY actions are refused | `e2sm_llc_test.unsupported_requests_are_refused_with_a_cause` |
| (plan COH-01) | The same octets over E2 and E3 (COH-01) | implemented | `scheduler_llc_e2_e3_test.e2_and_e3_receive_the_same_octets_for_the_same_slot` |

The same table, item by item and machine-checked, is in `schemas/conformance/features.yaml` under `e2sm_llc`
(29 entries: 14 implemented, 10 partial, 5 not implemented) and in [`../conformance.md`](../conformance.md).

### What a request is refused for

A node advertises a style or it does not; the function definition of E2SM-LLC cannot say "style 1, CSI only". The
styles that are served in part are advertised, and what they do not cover is refused when it is asked for:

| Request | E2 | E3 |
|---|---|---|
| Event trigger that does not decode; SRS in an event trigger; conditions connected by "and"; a UE identified otherwise than by `gNB-DU-UEID`; a group of UEs of a cell that the DU does not serve | RIC Subscription Failure, cause `eventTrigger-not-supported` | `invalidRequest` with a text |
| Action that does not decode; copy of SRS; DL PDCP buffer status; a style under the trigger of the other; INSERT or POLICY | RIC Subscription Failure, cause `action-not-supported` | `invalidRequest` with a text |
| By-reference delivery; several telemetry identifiers; a `periodicity` other than the period of the reports | not applicable | `invalidRequest` with a text |

Two events connected by "and" (CSI of one UE and CSI of another) are events of different instants: there is no
instant at which their conjunction would be reported, so the trigger is refused rather than read loosely. The
grammar leaves the connection of an item without `logicalOR` open; it is read as "or", the only reading under
which a list of UEs selects anything.

## Architecture: one service core, two adapters

```
        xApp (near-RT RIC)                              dApp (at the DU)
              │ E2AP                                          │ E3AP
   ┌──────────┴───────────┐                       ┌───────────┴────────────┐
   │ lib/e2/e2sm/e2sm_llc │                       │ e3sm_llc_function      │  adapters: octets in, octets out
   │ RAN function 5       │                       │ RAN function 13        │
   └──────────┬───────────┘                       └───────────┬────────────┘
              └──────────────────┬────────────────────────────┘
                     lib/ran_functions/llc/llc_service          one decode of the request, one collection
                                 │                              and one encoding per report
        ┌────────────────────────┼─────────────────────────────┐
  slot control plane        seam uci.csi_raw            seam rlc.dl_buffer_state        F1AP UE ids
  (lower layers snapshot,   (MAC, where the CSI         (RLC to MAC adapter of          (gNB-CU UE
   slot clock: scheduler)    report config is known)     the DU manager)                 F1AP ID)
```

- `llc_service` (`include/ocudu/ran_functions/llc/llc_service.h`) takes the octets of an event trigger
  definition and of an action definition and gives back the octets of indication headers and messages. It knows
  neither E2AP nor E3AP. Subscriptions that ask for the same report on the same slot grid of a cell form one
  *stream*: one collection per report, one encoding, the same octets to every subscriber.
- The E2 adapter is an `e2sm_interface`: it hands the octets to the core and sends each report as a RIC
  Indication from the E2 executor. The reports are not timed by the period timer of the E2 subscription
  procedure, which KPM uses: the core owns the period, so that E2 and E3 subscribers of one period get one
  collection. For the E2 agent the service is event driven, as E2SM-DAPP is.
- The E3 adapter is an `e3_ran_function` that the application hands to the agent
  (`e3ap_sctp_server_config::ran_functions`). See [`../dapp/e3_ran_functions.md`](../dapp/e3_ran_functions.md).

**How KPM, RC and CCC would move onto the same model** (WP-UNI-1; not done here). The core owns three things that
are transport neutral: the meaning of a request, the collection of the data, and the encoding. For E2SM-KPM that
is the measurement catalogue and the providers (`e2sm_kpm_du_meas_provider_impl`), with the period on the slot
grid instead of on the E2 timer; `e2sm_kpm_report_service_impl` shrinks to the adapter. For RC and CCC the core
is the validation of a control and its submission to the slot mailbox with the outcome, which
`e2sm_rc_control_action_du_executor` and RAN function 15 of the E3 agent each do today in their own way; the
adapters then differ only in where the target slot and the outcome travel. The two `e2sm_interface` methods
added here (an action is admitted and started with the event trigger of its subscription) and the
event-driven report sender are what an adapter needs from the E2 agent.

### One definition of the information elements, and the choice of codec

The information elements are defined once: the O-RAN module in `schemas/e2/e2sm-llc`. There is also one encoder
in the RAN, the hand-written codec of `lib/asn1/e2sm_llc` on the ASN.1 runtime of the tree, used by the core.
Both adapters forward its octets, so the E2 and E3 encodings cannot differ.

The alternative for the E3 side, an asn1c codec generated from the module like the other E3 service models, was
not taken:

- it would be a second encoder of the same elements in one process, whose agreement with the first would have
  to be tested instead of following from the design;
- the generated code for the module with its imports is 499 files, where the hand-written REPORT codec is two;
- the tree's runtime costs the E3 agent little. The LLC codec is a library of its own (`e2sm_llc_asn1`, 66 KiB of
  code) that needs the E2SM common information elements (`e2sm_common_asn1`, split out of `e2ap_asn1` for this)
  and the runtime (`asn1_utils`), which every gNB binary already has. It does not pull in E2AP (`e2ap_asn1`,
  3.6 MiB) or the E2 agent. The core is 74 KiB and the E3 adapter 17 KiB. The dApp client libraries
  (`ocudu_dapp_e3ap_codec` and the SDK) are untouched: a dApp reads the octets with its own codec from the same
  module, as the Python client does with asn1tools.

That the octets are right is tested against two independent encoders. `tests/unittests/e2/e2sm_llc_vectors/generate.py`
encodes 32 values with asn1c (the converter that asn1c generates from the two O-RAN modules and the E3SM-LLC
module, fed the values as XER) and with asn1tools, requires that the two agree, and writes
`e2sm_llc_golden.inc`. The C++ codec packs the same octets from hand-built values and survives the decoding and
re-encoding of every vector, every truncation of them, and extension additions that it does not know. The Python
client decodes the same vectors. Findings on the way:

- **asn1tools 0.169 misreads `SIZE(1|2,...)`** (the list of HARQ codewords) **and `SIZE(1|2|4,...)`** (SRS
  symbols): it takes the first value as the whole root and encodes a list of two as an extension. asn1c applies
  the range 1..2 of X.691, as the RAN does. The Python client and the generator read the two unions as ranges,
  in memory; the files are not changed.
- **The ASN.1 and the tables of the specification disagree on two bounds.** The time to live is
  `INTEGER (0..1032, ...)` in the module and 0..1023 in clause 8.3.21; the encoding follows the module (11 bits
  of root) and the values stay within 0..1023. `csiReportConfigID` is an unconstrained `INTEGER` in the module and
  0..47 in clause 8.3.20; the values are those of TS 38.331.

### Licence of the O-RAN modules

`o-ran-wg3-e2sm-llc.asn` and `o-ran-wg3-e2sm.asn` are published by the O-RAN ALLIANCE under the **Standards
Collaboration Copyright License 1.0** (<https://www.o-ran.org/sccl>). It allows copying, modifying and
distributing them in source and binary form for any purpose other than developing standards, provided the
licence and its copyright notice stay with them and binary distributions reproduce them in their documentation.
It grants copyright rights only; patent commitments are those of the O-RAN ALLIANCE's own terms. The modules
are therefore checked in unchanged, with their `LICENSE` next to them (`schemas/e2/e2sm-llc`, `schemas/e2/e2sm`,
and the copies of the Python package in `python/ocudu_e3/schema/o-ran`), and listed in `REUSE.toml`,
`LICENSES/LicenseRef-O-RAN-SCCL-1.0.txt`, `COPYRIGHTS.txt` and the SBOM. The LLC file was compared with tag
`r005-v01.01` of the public repository and is identical. This is a reading of the licence text by an engineer,
not legal advice.

## Logical channel delegation: the first step of CONTROL style 1

CONTROL style 1 of **O-RAN WG3** E2SM-LLC (clauses 7.6.2 and 8.3.25) lets the Near-RT RIC take DL logical channels of
a UE from a starting slot, so that the node stops scheduling them, and hand them back from another slot. What a
RIC then does with a channel it holds is CONTROL style 2, the per-slot DL grants of clause 8.3.26.

Two parts of style 1 are in the tree. **Neither is reachable from E2 or E3**: RAN function 5 and RAN function 13
advertise no CONTROL style and refuse every control, as before.

1. **The codec** (`asn1::e2sm_llc::e2sm_llc_ctrl_hdr_s`, `e2sm_llc_ctrl_msg_s`, `e2sm_llc_ctrl_outcome_s`): the
   control header, the control message with `logicalChannelHandlingControl`, and the control outcome with
   `logicalChannelHandling` (a `ReceivedTimestamp`). `dlSchedulingControl` is recognised when decoding, so that a
   node can refuse it by name, and is not coded. Six reference vectors, on which asn1c and asn1tools agree.
2. **The scheduler mechanism**: slot actuation `slot_actuation_kind::lc_delegation`
   ([slot_timing.md](../dapp/slot_timing.md)). Per UE (at most 16 UEs of a cell hold delegated channels at a time)
   it names DL LCIDs to add to the delegated set and LCIDs to release. It is applied at the start of the decision of
   its target slot; a late target is refused with the slot seen; with a validity the delegated sets of the cell
   return to what they were; the outcome carries the slot of application.

**What delegation does today, plainly.** A delegated logical channel gets **no new DL bytes** from the scheduler of
the DU. Without CONTROL style 2 **nobody else schedules it either**: its data waits in the RLC until the channel is
released or the validity expires, and then the DU serves it again with the buffer state last reported. So today the
mechanism is a bounded hold-off of a bearer, and a prerequisite of style 2. A submitter that delegates without a
validity and never releases **starves the bearer**: RLC queues fill, PDCP discard timers run, and for RLC AM the
retransmissions and status PDUs of the bearer stop as well. This is why the future service must be off by default
and why a validity should accompany every delegation until grants exist.

- **SRBs are never delegated.** LCID 0 to 3 in either set make the actuation invalid at submission
  (`slot_submit_status::invalid`); only a configured data radio bearer (LCID 4 to 32) of the UE is ever held. A
  channel that is not a configured DRB of the UE, an unknown UE, or a 17th UE gives `applied_partially`.
- **HARQ retransmissions go on.** Bytes granted before the target slot are retransmitted as usual; the delegation
  stops new data only.
- **MAC CEs and the other channels of the UE are untouched.**
- **Reconfiguration and removal end a delegation**: a bearer that is removed leaves the delegated set, and a UE that
  is removed leaves the table.
- **REPORT keeps telling the truth.** The DL RLC buffer status of a delegated channel is the buffer that waits in
  the RLC, not the zero that the scheduler sees.

**The gate, and its cost.** The scheduler is gated in one place and the scheduling decisions are not touched. The
logical channel system keeps the buffer state of a delegated channel at zero, so every existing path (pending bytes
per slice, the bitsets of UEs with data, the priority order, the MAC SDU allocation) leaves the channel alone without
a new test. The state that the RLC reports meanwhile is held in a fixed table (16 UEs, 33 counters each, no
allocation, no lock: only the scheduler thread reads and writes it) and handed back at the release. The one test
added to a radio path is in `logical_channel_system::handle_dl_buffer_status_indication`: a branch on the number of
UEs with delegated channels, zero unless something is delegated, once per DL buffer state update. With a delegation
in force the update scans at most 16 entries.

Measured with nothing delegated, `scheduler_multi_ue_benchmark -R 5000` (TDD, 32 UEs), base `b00741a04e` against
this change, six alternated runs each, pinned to one core of the GH200 `ds6g` while other work ran on the machine,
nanoseconds per slot as median [range] of the six runs:

| Statistic | Base | With the gate |
|---|---|---|
| p50 | 16448 [16256..16640] | 16384 [16320..16448] |
| p99 | 30368 [29697..30753] | 30144 [29952..30368] |

Equal within the spread between runs. This is a short series, not the long alternated series of the REPORT work
below. **Not measured**: the cost of a buffer state update while a delegation is in force, and the cost of the
slot that applies or reverts an actuation.

**A finding in the grammar.** `LogicalChannelUEID-Item` makes both lists mandatory with one item at least: a control
cannot add a channel without releasing one, nor release without adding. Each item has its own starting slot, so
"hold channel 5 from slot A and hand it back from slot B" is one control (reference vector
`control_lc_hold_and_release`); a control that only adds has to name a release of a channel that is not delegated,
which the mechanism accepts and ignores. To be raised with O-RAN WG3 with the two bounds noted above.

**What is missing for the service** (plan LLC-10, LLC-16, LLC-18; not started): the executor that turns a decoded
control into actuations (UE by gNB-CU UE F1AP ID, `SlotInfo` without hyper frame to a `slot_target`, one actuation
per starting slot) and collects the outcomes; RIC Control Acknowledge and Failure in the E2 adapter; the control of
RAN function 13 with `targetTime`/`appliedTime`, which needs a control container in the E3SM-LLC module; the
configuration switch; the CONTROL style in the two function definitions; the Python builder.

## Data sources

| Report content | Source | Hook on the radio side |
|---|---|---|
| UEs, logical channels, pending bytes, packet delay budget, HARQ counts, slot | lower layers snapshot of the slot control plane ([`../dapp/slot_timing.md`](../dapp/slot_timing.md)): written by the scheduler at the end of the slots of the report grid | one relaxed load and one branch per slot while nobody is subscribed; one pass over the UEs on a due slot |
| HARQ ACK, NACK, DTX | three counters of `ue_cell`, incremented in `ue_cell::handle_dl_ack_info` | three increments, always |
| Head-of-line arrival | seam `rlc.dl_buffer_state` ([`../dapp/seams.md`](../dapp/seams.md)), armed while a subscription asks for the buffer status | the unarmed seam: one relaxed load and one branch |
| CSI bits, report configuration, channel | seam `uci.csi_raw`, in `uci_cell_decoder::decode_uci`, armed while a subscription asks for CSI copies | the unarmed seam |
| UE identifier | `f1ap_ue_id_translator::get_gnb_cu_ue_f1ap_id`, looked up once per UE and kept | none |
| Slot time stamp | slot clock of the slot control plane | none beyond the clock that the scheduler publishes anyway |

The core runs on a thread of its own. It sleeps while there is no subscription, wakes shortly after the
scheduler starts a slot of the grid, copies the snapshot (about 70 KiB at most), builds and encodes the report and
hands it to the adapters. Nothing of this runs on a radio thread.

### Report grid

A reporting period of *P* ms is the grid of the slots whose index
`(hyperFrame * 1024 + frame) * slotsPerFrame + slot` is a multiple of `P * 2^µ`. Two subscribers with the same
period therefore get the same slots, whenever they subscribed. Over E3, `timeAlignment` states the grid in slots
with a phase. The scheduler is asked for its snapshot at the greatest common divisor of the grids of all
streams of the cell. The hyper frame cycle (2^20 frames, 2 h 54 min) is not a multiple of every period: for a
period that does not divide it, one interval at the wrap is shorter.

A subscription without a cell covers every cell of the DU, one stream per cell. A report that would exceed
`maximum_indication_bytes` (8000 octets, below the largest E2AP PDU that the SCTP gateway of the tree sends) goes
out as several indications of the same slot.

### UE identifier

`UEID-GNB-DU` with the gNB-CU UE F1AP ID. OCUDU also fills the extension `cell-RNTI` (C-RNTI and NR CGI), so that
a dApp can join the reports with the RNTI-keyed E3 streams. A UE whose gNB-CU UE F1AP ID the CU has not assigned
yet is left out of the reports and counted (`service_stats::nof_ues_without_id`).

### Buffer occupancy

The scheduler's pending bytes of the logical channel for new transmissions at the slot of the report, with its
estimate of the MAC subheaders. It is not the RLC entity's own count: an RLC entity with more than one PDU of
data does not report every change of its buffer, while the scheduler subtracts what it grants. Logical channels 1
to 32 are reported, the signalling radio bearers included; logical channel 0 is outside the grammar.

### Time to live: what the stack can and cannot give

`dlRlcHolTimeToLive` = packet delay budget of the 5QI of the logical channel, less the age of its head-of-line
packet, in units of 0.5 ms, clamped to 0..1023.

- **Budget.** From the QoS configuration of the logical channel in the scheduler. A logical channel without a
  5QI (a signalling radio bearer) has no budget that could be violated and is reported with 1023.
- **Age, first source: the scheduler**, where it was told the arrival (`hol_toa`). In the DU it never is: the
  adapter between the RLC and the MAC (`rlc_tx_mac_buffer_state_updater`) does not forward the arrival, a TODO of
  the code base. Forwarding it would switch on the delay weight of the QoS scheduling policy, which is enabled
  by default and has never seen a head-of-line delay in the DU. That is a change of scheduling behaviour, and it
  was **not** made here.
- **Age, second source: the RLC entity**, through seam `rlc.dl_buffer_state`, which copies the buffer state
  beside the path to the scheduler and includes the states that an AM or UM entity holds back from the MAC.
- **Limit that remains.** An RLC entity evaluates its buffer when an SDU arrives or is discarded and when a
  status report changes it, not when the MAC pulls a PDU. For a backlog that drains without new arrivals the
  last known arrival is that of a packet that has left: the age is too high and the time to live too low
  (pessimistic) until the buffer is down to one PDU. An exact value would need the scheduler or the core to
  query the RLC entity at the slot of the report, which is not implemented.
- **No arrival known** (no report of the RLC entity since the subscription started): the whole budget is
  reported, which is then an upper bound, and the core counts it (`service_stats::nof_unknown_hol`).

### HARQ statistics

Counts of the HARQ-ACK reports that reached a DL HARQ process, since the previous report of the stream. A report
is DTX when the UCI was not detected or timed out. One codeword, since the scheduler transmits one per PDSCH.
The MU-MIMO counts are 0 because there is no DL MU-MIMO (LLC-12). The first report of a stream has no HARQ
statistics: it is the start of the counts. A UE without feedback in the period is not listed, and a report
without any entry carries no HARQ measurement.

### Slot time stamp, UTC and TAI

Frame and slot are those of the slot that the scheduler decided (for a CSI copy: the slot in which the UCI was
received). `slotStartTime` is the 64-bit time stamp of RFC 5905: seconds since 1900 of the NTP era (they wrap in
2036, as the format does) and a 32-bit fraction.

- **What time it is.** The wall-clock time at which the scheduler started to decide the slot, from the slot
  clock; for a CSI copy, that time extrapolated to the slot of the UCI. The scheduler decides a slot ahead of
  its transmission by the processing delay of the cell, so this precedes the start of the slot on the air by a
  constant of a few slots. **The stack does not carry the GPS or TAI time of the RU into the slot clock**, so
  the start of the slot on the air in UTC is not available.
- **UTC or TAI.** The time is read from the real-time clock of the host (`CLOCK_REALTIME`), which keeps UTC on a
  host disciplined by NTP, or by PTP with the UTC offset applied (`phc2sys` default). On a host whose real-time
  clock keeps TAI, `service_config::host_clock_utc_offset` (37 s today) is subtracted. The application does not
  expose this parameter yet; it is zero.
- The slot time stamp *measurement* states the slot at the time the indication is made, as clause 8.2.1.4.2 asks.

### CSI copy

One record per CSI report that the PHY decoded and whose configuration the MAC knows: the bits of part 1 and
part 2 first bit first, the channel, and the `CSI-ReportConfigId`. The FAPI UCI indication does not say which
report configuration a payload belongs to. The MAC does: it keeps, per slot and RNTI, the configuration that the
scheduler expects, to decode the report, and `csi_report_configuration` now carries the identifier of the
`CSI-ReportConfig` it was made from. OCUDU configures one CSI report per UE and handles reports of at most 101
bits per part. The reports of a slot that reach the core together travel in one indication per condition of the
trigger; a slot whose records the seam drain worker hands over in two turns yields two.

## Cost

Measured on a GH200 (72 Neoverse-V2 cores, shared, load average 17 to 19 during the series), Release build, 11
alternated runs per variant pinned to cores 42 to 45, median [interquartile range] in nanoseconds per slot, the
method of the performance report of the convergence branch. "Base" is the integration branch before this work
(`77bd9747ad`). "Off": no slot control plane shared, nothing armed. "Idle": the plane and the seam drain worker
exist, nobody is subscribed (an endpoint with `llc` on and no dApp). "LLC": the core with a subscription to the
buffer status, the HARQ statistics and the slot time stamp on a grid of 20 slots (10 ms) or of every slot, and
to the CSI copies (`OCUDU_BENCH_OBSERVE=llc`).

| Benchmark | Statistic | Base | Off | Idle | LLC, 20 slots | LLC, every slot |
|---|---|---|---|---|---|---|
| Scheduler, TDD, 32 UEs (`scheduler_multi_ue_benchmark -R 5000`) | p50 | 16000 [15968..16080] | 16000 [15968..16112] | 16064 [16016..16144] | 15968 [15936..16080] | 16672 [16592..16720] |
| | p99 | 27136 [26912..27264] | 27105 [27072..27168] | 27200 [27072..27280] | 27041 [26848..27120] | 27744 [27728..27872] |
| Scheduler, no UE, SSB + SIB (`scheduler_no_ues_benchmark -R 20000`) | p50 | 512 [512..512] | 512 [512..512] | 512 [512..512] | 512 [512..512] | 512 [512..544] |
| | p99 | 768 [736..768] | 768 [752..768] | 768 [768..768] | 768 [768..800] | 768 [768..800] |
| Scheduler, no UE, SSB + SIB + RACH | p50 | 1760 [1760..1760] | 1760 [1760..1760] | 1760 [1728..1760] | 1760 [1760..1760] | 1760 [1760..1776] |
| DU high, DL, 1 UE, RLC UM (`du_high_benchmark -R 3000`) | p50 | 71745 [71632..71888] | 71777 [71616..72128] | 71713 [71536..71904] | 72096 [71872..72384] | 72160 [71888..72705] |
| | p99 | 81696 [81280..83792] | 82336 [80512..84144] | 81664 [80353..82352] | 85344 [83536..86720] | 89793 [85681..91136] |

- **Off and idle: equal to the base** in every benchmark, within one 32 ns clock tick or within the spread of
  the runs. The three HARQ counter increments and the test for a due snapshot are not visible.
- **Subscribed, scheduler.** A lower layers snapshot of 32 UEs costs **0.67 µs** on the slot that writes it
  (+4.2 % of that slot). On the 10 ms grid it is written in one slot out of 20 and the median and the 99th
  percentile of the slot time do not move.
- **Subscribed, DU high.** The median is 0.35 to 0.42 µs higher with ranges that overlap those of the base. The
  99th percentile is 3.6 µs (grid of 20 slots) and 8.1 µs (every slot) higher on the four pinned cores. In a
  second series on eight cores (7 runs, load average 10) the difference is not there: p99 91.6 µs and 91.8 µs with
  LLC against 98.0 µs for the base, p50 71.1 to 71.2 µs against 71.6 µs. The benchmark runs its slots back to
  back, about seven times faster than real time, so the worker of the core, which expects a snapshot every
  10 ms of slot time, polls at its short interval throughout and competes with the DU threads for the four
  cores, together with the seam drain worker. I take the p99 difference for that contention and not for work
  on the radio threads; **it was not isolated further**, and a run with real-time slots on an exclusive host
  would settle it.
- **End to end on a real DU** (`odu` with the dummy RU, one test-mode UE, 100 reports of 10 ms, shared host, no
  real-time priority; `e3_llc_e2e_test.py`): from the start of the scheduler's decision of the slot of a report
  to its receipt by a Python dApp over SCTP, p50 0.77 ms, p99 1.29 ms; no report missing. The E3 agent drains its
  subscriptions every millisecond, which bounds this.

Sizes: `e2sm_llc_asn1` 66 KiB of code, `ocudu_llc_service` 74 KiB, the E3 adapter 17 KiB. The ring of lower
layers snapshots (4 × about 70 KiB per cell) is allocated when the first subscription arrives.

## Configuration

```yaml
e2:
  enable_du_e2: true
  e2sm_llc_enabled: true        # RAN function 5 of the DU E2 agent; default false

dapp:
  e3ap_sctp:
    port: 36423
    llc: true                   # RAN function 13 of the E3 agent; default true
```

Either switch makes the application create the slot control plane of the DU scheduler, the seam drain worker
and the core, and hand the core to the agents that are enabled. A DU without a source (no slot control plane)
does not announce the function, whatever the switch says. While nobody is subscribed the scheduler writes no
lower layers snapshot and no seam is armed.

## Using it

Over E3 from Python (`python/ocudu_e3/llc.py`; the SDK example `examples/e3_llc_reports` prints per-UE series):

```python
from ocudu_e3 import E3Client, E3AP_SUPPORTED_CAPABILITIES, llc

with E3Client("127.0.0.1", 36423, capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
    client.setup()
    llc.subscribe_measurements(client, period_ms=10)
    llc.subscribe_csi_copy(client)
    for indication in client.indications():
        print(indication.radio_time, indication.rlc_buffers, indication.harq_statistics, indication.csi_reports)
```

Over E2, an xApp subscribes to RAN function 5 with an `E2SM-LLC-EventTrigger` and an `E2SM-LLC-ActionDefinition`
and decodes the RIC Indication header and message with any codec of the O-RAN module. The octets are the ones
the Python client reads (`llc.decode_e2sm_indication(header, message)`).

## Tests

| Test (ctest name or label) | What it shows |
|---|---|
| `e2sm_llc_asn1_test` | the codec against asn1c and asn1tools, bounds, truncations, unknown extensions, the E3 containers, the control header, the logical channel handling control and its outcome |
| `scheduler_slot_control_test` (`scheduler_lc_delegation_test.*`), `sched_ue_context_test` (`*deleg*`) | delegation on the scheduler test bench: no DL bytes from exactly the target slot, service again after the release or the validity, a late target refused with the slot seen, SRBs refused, partial application, removal of the UE or of the bearer |
| `scheduler_slot_control_test` (`*lower_layers*`) | the lower layers snapshot on the scheduler test bench: the grid, the logical channels, the head-of-line age, the HARQ counters equal to the feedback handed to the scheduler |
| `mac_test`, `rlc_buffer_state_seam_test` | the records of the two seams |
| `llc_service_test` | the core over a scripted slot control plane: definition, refusals, grid, time to live, HARQ deltas, UE selection, shared streams, splitting, CSI copies, UTC |
| `e2sm_llc_test` | the E2 adapter with the scripted RIC harness |
| `scheduler_llc_e2_e3_test` | E2 and E3 on one scheduler: the same octets |
| `advertised_vs_implemented_test`, `conformance.*` | advertised = implemented, the feature matrix |
| `dapp_e3ap_python.llc` | the Python client, offline and against the loopback agent (synthetic UEs) |
| `dapp_dummy_ru_e2e.e3_llc` | a real DU with the dummy RU and a test-mode UE |

```
ctest -R 'llc|lower_layers|conformance'
ctest -R 'dapp|conformance'                    # 656 of 656 on this branch (CUDA off, libe3 interop off)
ctest -L 'sched|mac|instrumentation|e2ap'      # 3205 of 3205
```

`e3ap_test_server --synthetic-ran 1 --llc 1` serves function 13 without a gNB. Its two UEs are synthetic: their
buffers, ages, HARQ counts and CSI bits are patterns (`tests/unittests/dapp/fixtures/synthetic_slot_cell.h`).

Not run: an xApp on a real near-RT RIC (OSC RIC, FlexRIC) against the E2 function (LLC-19); a DU with a core
network and a data radio bearer under traffic, which is what would exercise a time to live below the maximum
outside the test benches (the test-mode UE has signalling bearers only).

## Not implemented

- CONTROL styles 1 and 2 as services, with their outcomes, on E2 and on E3 (LLC-10 to LLC-17). Of style 1 the codec
  and the scheduler mechanism exist (see "Logical channel delegation"); nothing serves them. Of style 2 (per-slot
  grants, SMGs, precoders, CSI-RS precoding bands) nothing exists.
- SRS copy (LLC-03) and the general condition evaluator of event trigger style 1 (LLC-02): WP-LLC-2. The trigger
  and report plumbing takes a second information type: a seam record source, a queue in the core, a branch of the
  indication message.
- DL PDCP buffer status (LLC-07): needs the CU-UP, in process or over an interface that LLC does not define.
- MU-MIMO counts (LLC-12).
- The enhancements proposed with Cohere beyond the specification (COH-ENH (a) to (g)), except periods in slots,
  which E3 `timeAlignment` gives.
- An exact head-of-line age under a draining backlog, and the start of a slot on the air in UTC (see above).

## Credits

The service model, its information elements and its ASN.1 module are the work of **O-RAN WG3** (O-RAN ALLIANCE
e.V.); the change history of the specification shows **Cohere Technologies** as its driver. The requirement to
serve it over E3 to dApps, and the choice of what to serve first (buffers, HARQ, CSI, time-stamped slots), are
Cohere's (deck "O-RAN dApps / Cohere USM & E2SM-LLC", 2026-11-16). The E3 application protocol and its
RAN-function model follow **Northeastern University**'s libe3 and the OAI dApp framework; the seam mechanism
follows **Microsoft**'s Janus. The codec, the core, the adapters and the tests are DeepSig / OCUDU work.
