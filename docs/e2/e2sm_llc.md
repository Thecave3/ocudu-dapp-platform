<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E2SM-LLC and E3SM-LLC: the Lower Layers Control REPORT and CONTROL services

E2SM-LLC is the **O-RAN WG3** service model "Lower Layers Control" (O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05; ASN.1 module
`E2SM-LLC-IEs`, object identifier 1.3.6.1.4.1.53148.1.1.2.5, tag `r005-v01.01` of
<https://gitlab.o-ran.org/wg3/e2sm-llc>). OCUDU serves its REPORT services and, under an authority switch, its CONTROL
services at the DU on two interfaces:

- over **E2**, as RAN function 5 `ORAN-E2SM-LLC` of the DU E2 agent, to xApps;
- over **E3**, as RAN function 13 `E3SM-LLC` of the E3 agent, to dApps. This is the requirement of **Cohere
  Technologies** for the USM dApp: "equivalent LLC functionality ported to E3".

Both are adapters of one implementation, so an xApp and a dApp read the same octets and send the same octets.

- **REPORT**: DL RLC buffer status, DL HARQ statistics, slot time stamps and CSI copies. Served whenever the function is
  enabled.
- **CONTROL style 1**, Logical Channels Handling Control: an external scheduler takes DL logical channels of a UE from
  the scheduler of the DU and hands them back.
- **CONTROL style 2**, Scheduling Parameters Control, in part: single-user DL grants per slot for the channels that the
  controller holds, with the outcome of every grant. Multi-user groups, explicit precoders, CSI-RS precoding and
  semi-persistent scheduling are refused by name.

The CONTROL services are **off by default** and each interface has its own switch (`e2.e2sm_llc_control_enabled`,
`dapp.e3ap_sctp.llc_control`). An interface without the authority lists no CONTROL style and refuses every control. See
[The CONTROL services](#the-control-services).

The table below lists what is served clause by clause; what needs MU-MIMO (spatial multiplexing groups, explicit
precoders, CSI-RS precoding bands) and semi-persistent scheduling are refused by name.

## What is implemented, by clause of the specification

| Clause                                      | Item                                                                                                                                                                               | Status                                                                                                                                                                                                                                 | Test                                                                                                                                                                                                                                                                                                                      |
| ------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 8.4, ASN.1                                  | Codec of the REPORT elements                                                                                                                                                       | implemented                                                                                                                                                                                                                            | `e2sm_llc_asn1_test`: 37 reference vectors that asn1c and asn1tools both produce, among them SRS copies of 23 kB                                                                                                                                                                                                          |
| 8.2.1.6 to 8.2.1.8, 8.3.24 to 8.3.27, ASN.1 | Codec of the control header, of the logical channel handling control, of the DL scheduling control and of the two outcomes                                                         | implemented, with every alternative of the grammar, also those that the node refuses                                                                                                                                                   | `e2sm_llc_asn1_test`: reference vectors that asn1c and asn1tools both produce, bounds, truncations, inverted bits, unknown extensions                                                                                                                                                                                     |
| 7.6.2, 8.2.1.6.1, 8.2.1.7.1, 8.3.25         | CONTROL style 1, Logical Channels Handling Control                                                                                                                                 | implemented for data radio bearers and UEs by `gNB-DU-UEID`; served over E2 and E3 under the authority switch                                                                                                                          | `llc_control_test`, `scheduler_llc_control_test.*`, `scheduler_lc_delegation_test.*`                                                                                                                                                                                                                                      |
| 7.6.3, 8.3.26                               | CONTROL style 2, DL Scheduling Control: single-user grants by DCI format 1_0 and 1_1                                                                                               | **partial**: one transport block, the initial BWP, resource allocation type 1, the precoding of the DU; up to 63 slots ahead, 16 grants per slot and cell                                                                              | `scheduler_dl_grant_test.*`, `scheduler_llc_grant_test.*`, `dapp_dummy_ru_e2e.e3_llc_control`                                                                                                                                                                                                                             |
| 8.3.26                                      | PDSCH spatial multiplexing groups that share resources                                                                                                                             | **not implemented**: the control is refused by name                                                                                                                                                                                    | `scheduler_llc_grant_test.what_the_node_does_not_serve_of_a_scheduling_control_is_refused_by_name`                                                                                                                                                                                                                        |
| 8.3.26                                      | Explicit precoders                                                                                                                                                                 | **not implemented**: the control is refused by name                                                                                                                                                                                    | same                                                                                                                                                                                                                                                                                                                      |
| 8.3.26                                      | CSI-RS precoding bands                                                                                                                                                             | **not implemented**: each band is listed in the outcome as not executed                                                                                                                                                                | same                                                                                                                                                                                                                                                                                                                      |
| 8.3.26                                      | Semi-persistent scheduling: the `semiPersistence` alternative and the CS-RNTI in a DCI                                                                                             | **not implemented**: the grant is not executed, cause 0, and named                                                                                                                                                                     | same                                                                                                                                                                                                                                                                                                                      |
| 8.2.1.8, 8.3.27                             | Control outcomes: received timestamp; for grants the processing time margin, per grant the execution level with bytes and cause per logical channel, the additional DL allocations | implemented                                                                                                                                                                                                                            | `scheduler_llc_grant_test.e3_control_of_several_slots_is_executed_at_its_slots_and_answered_with_the_outcome`, `.late_grants_are_refused_with_target_time_missed_and_a_negative_margin`                                                                                                                                   |
| E2AP 8.2.4                                  | RIC Control Acknowledge and Failure with the outcome, controls beside each other                                                                                                   | implemented                                                                                                                                                                                                                            | `scheduler_llc_control_test.e2_controls_run_beside_each_other_and_beside_the_other_procedures`, `.e2_controls_that_are_not_executed_fail_with_a_cause`                                                                                                                                                                    |
| E3SM-LLC                                    | The controls over E3: `actionData`, `targetTime`, `validitySlots`, `appliedTime`, `targetTimeMissed`                                                                               | implemented                                                                                                                                                                                                                            | `scheduler_llc_control_test.e3_control_with_target_and_validity_holds_the_channel_for_exactly_those_slots`, `.e3_control_that_comes_too_late_is_refused_with_target_time_missed`                                                                                                                                          |
| 7.1, 7.2, 8.2.2                             | RAN function definition, name `ORAN-E2SM-LLC`, the object identifier                                                                                                               | implemented; lists the REPORT styles whose sources the node has, and the CONTROL styles only on an interface that has the authority                                                                                                    | `e2sm_llc_test.e2_setup_announces_the_function_with_the_report_styles` (octet for octet the asn1c encoding), `advertised_vs_implemented_test.du_advertises_the_control_styles_of_e2sm_llc_only_with_the_authority`                                                                                                        |
| 7.3.3, 8.2.1.1.2                            | Event trigger style 2, periodic, format 2                                                                                                                                          | implemented                                                                                                                                                                                                                            | `llc_service_test.periodic_buffer_status_reports_follow_the_slot_grid`                                                                                                                                                                                                                                                    |
| 7.3.2, 8.2.1.1.1                            | Event trigger style 1, lower layers information event, format 1                                                                                                                    | **partial**: arrival of CSI or of SRS of any UE, of a UE or of a group; conditions connected by "or"; the condition identifier in the indication header                                                                                | `llc_service_test.csi_reports_are_copied_as_received`, `llc_service_test.srs_receptions_are_copied_per_antenna_and_symbol`                                                                                                                                                                                                |
| 8.3.12, 8.3.13                              | Associated UE information: individual UEs, groups of UEs                                                                                                                           | **partial**: UEs by `gNB-DU-UEID`; groups by NR CGI of a served cell and by UE list; items connected as their Logical OR states, left to right, an item without it read as "or"                                                        | `llc_service_test.associated_ue_information_selects_the_ues`                                                                                                                                                                                                                                                              |
| 7.4.3, 8.2.1.2.2, 8.2.1.4.2                 | REPORT style 2, action definition format 2, indication message format 2, at most 63 measurements per message                                                                       | implemented                                                                                                                                                                                                                            | `e2sm_llc_test.periodic_subscription_yields_indications_with_the_measurements`, `e2sm_llc_asn1_test.measurement_bounds`                                                                                                                                                                                                   |
| 8.3.21                                      | DL RLC buffer status with head-of-line time to live                                                                                                                                | **partial**: the occupancy, see "Buffer occupancy" and "Time to live" below                                                                                                                                                            | `llc_service_test.head_of_line_arrival_comes_from_the_rlc_seam`, `rlc_buffer_state_seam.the_head_of_line_after_each_pull_of_the_mac_reaches_the_seam`, `scheduler_lower_layers_snapshot_test`                                                                                                                             |
| 8.3.22                                      | DL PDCP buffer status                                                                                                                                                              | **partial**: served by a DU that runs in the process of its CU-UP (the gNB), see "DL PDCP buffer status" below; refused with a cause otherwise. Time to live against the PDB of the DRB                                                | `llc_service_test.pdcp_buffer_status_comes_from_the_pdcp_seams_of_a_co_located_cu_up`, `llc_service_test.requests_that_cannot_be_served_are_refused`                                                                                                                                                                      |
| 8.3.23                                      | DL HARQ statistics: ACK, NACK, DTX since the last report                                                                                                                           | implemented for one codeword; the MU-MIMO counts are 0                                                                                                                                                                                 | `llc_service_test.harq_statistics_count_since_the_last_report`, `scheduler_lower_layers_snapshot_test.harq_counters_are_the_reports_that_the_scheduler_was_handed`                                                                                                                                                        |
| 8.3.17, 8.3.18                              | Slot information and slot time stamp, UTC as NTP 64-bit, the start of the slot on the air                                                                                          | implemented; see "Slot time stamp" below                                                                                                                                                                                               | `llc_time_stamp.ntp_format_and_utc`, `llc_service_test.a_host_clock_that_keeps_tai_is_corrected_to_utc`, `llc_service_test.slot_start_time_is_the_start_of_the_slot_on_the_air_whatever_its_decision_time`, `llc_service_test.slot_start_time_of_a_cell_on_the_gps_grid_follows_from_the_slot_number`, `llc_slot_start.*` |
| 7.4.2, 8.2.1.2.1, 8.2.1.4.1, 8.3.20         | REPORT style 1 for CSI: raw part 1 and part 2 bits, `CSI-ReportConfigId`, channel                                                                                                  | implemented                                                                                                                                                                                                                            | `mac_test` (`raw_csi_seam_carries_the_bits_and_the_report_configuration`), `e2sm_llc_test.csi_copy_subscription_yields_an_indication_per_arrival`                                                                                                                                                                         |
| 7.4.2, 8.3.19                               | REPORT style 1 for SRS: raw IQ per receive antenna and SRS symbol in the U-plane format of O-RAN CUS                                                                               | **partial**: see [SRS copy](#srs-copy). Without compression or with block floating point (BFP 9, static, by default); no forwarding of the fronthaul octets; no frequency hopping. Over E2 a copy larger than one E2AP PDU is not sent | `llc_service_test.srs_receptions_are_copied_per_antenna_and_symbol`, `llc_srs_copy_test.*`, `srs_raw_copy_test.*`, `e2sm_llc_test.srs_copy_subscription_sends_what_fits_one_e2ap_pdu`, `ran_function_core_test.srs_copies_travel_by_reference_over_e3`                                                                    |
| 7.5, 7.7, 7.8                               | INSERT, POLICY, QUERY                                                                                                                                                              | void in the specification; INSERT and POLICY actions are refused                                                                                                                                                                       | `e2sm_llc_test.unsupported_requests_are_refused_with_a_cause`                                                                                                                                                                                                                                                             |
| E2 and E3                                   | The same octets over E2 and E3                                                                                                                                                     | implemented, for reports and for controls                                                                                                                                                                                              | `scheduler_llc_e2_e3_test.e2_and_e3_receive_the_same_octets_for_the_same_slot`, `scheduler_llc_control_test.the_same_control_over_e2_and_e3_gives_the_same_actuation_and_outcome`, `scheduler_llc_grant_test.the_same_scheduling_control_over_e2_and_e3_gives_the_same_grants_and_outcome`                                |

The same table, item by item and machine-checked, is in `schemas/conformance/features.yaml` under `e2sm_llc` (36
entries: 24 implemented, 7 partial, 5 not implemented) and in [`../conformance.md`](../conformance.md).

### DL PDCP buffer status

A DU that runs in the process of its CU-UP (the gNB application) reports the DL PDCP buffer status from the PDCP seams
of the CU-UP ([../dapp/seams.md](../dapp/seams.md)):

- Per UE of the DU and per DRB: `dlPdcpBufferOccupancy` is the number of bytes of the SDUs of the PDCP TX window, the
  SDUs that the lower layers have not yet reported transmitted (RLC UM) or delivered (RLC AM). `dlPdcpHolTimeToLive` is
  what is left of the packet delay budget (PDB) of the DRB for the oldest SDU of the window at the slot of the report,
  in units of 0.5 ms, at most 1023, as clause 8.3.22 defines it; an empty window has the whole budget. The discard timer
  of the entity plays no part.
- The PDB of a DRB is that of the 5QI of its logical channel in the DU, which the scheduler holds and the lower layers
  snapshot carries: the PDB of TS 23.501, Table 5.7.4-1, as the DU configures the logical channel of a standardised 5QI,
  the same budget as the RLC time to live (8.3.21). The DU does not take a dynamic 5QI descriptor from F1AP, so a DRB
  whose 5QI is not in the table has no PDB in the node: it has no budget to violate and is reported with 1023, as a
  signalling radio bearer is for the RLC.
- The window state is the one of the last record of seam `pdcp.dl` of the entity, emitted at most 10 ms after a change.
  The time to live is computed from the arrival time of the oldest SDU, so it is exact as long as that SDU is still the
  oldest.
- The PDCP entities name a DRB by the CU-UP UE index; the core joins it to the UE of the DU through the F1-U UL tunnel
  of the DRB, which seam `bearer.identity` reports on both sides. The core arms that seam for its whole life, so the
  DRBs set up after the core started are known; a DRB that the core cannot join is counted in
  `service_stats::nof_unattributed_pdcp` and left out.
- Seam `pdcp.dl` is armed while a subscription asks for the measurement.

### What a request is refused for

A node advertises a style or it does not; the function definition of E2SM-LLC cannot say "style 1, CSI only". The styles
that are served in part are advertised, and what they do not cover is refused when it is asked for:

| Request                                                                                                                                                                                                                   | E2                                                           | E3                           |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------ | ---------------------------- |
| Event trigger that does not decode; SRS and CSI in one event trigger; conditions connected by "and"; a UE identified otherwise than by `gNB-DU-UEID`; a group of UEs of a cell that the DU does not serve                 | RIC Subscription Failure, cause `eventTrigger-not-supported` | `invalidRequest` with a text |
| Action that does not decode; a copy of another type of information than the event trigger names; DL PDCP buffer status on a DU that does not run with its CU-UP; a style under the trigger of the other; INSERT or POLICY | RIC Subscription Failure, cause `action-not-supported`       | `invalidRequest` with a text |
| By-reference delivery; several telemetry identifiers; a `periodicity` other than the period of the reports                                                                                                                | not applicable                                               | `invalidRequest` with a text |

Two events connected by "and" (CSI of one UE and CSI of another) are events of different instants: there is no instant
at which their conjunction would be reported, so the trigger is refused rather than read loosely. The grammar leaves the
connection of an item without `logicalOR` open; it is read as "or", the only reading under which a list of UEs selects
anything.

## Architecture: one service core, two adapters

```text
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

- `llc_service` (`include/ocudu/ran_functions/llc/llc_service.h`) takes the octets of an event trigger definition and of
  an action definition and gives back the octets of indication headers and messages. It knows neither E2AP nor E3AP.
  Subscriptions that ask for the same report on the same slot grid of a cell form one _stream_: one collection per
  report, one encoding, the same octets to every subscriber.
- The E2 adapter is an `e2sm_interface`: it hands the octets to the core and sends each report as a RIC Indication from
  the E2 executor. The reports are not timed by the period timer of the E2 subscription procedure, which KPM uses: the
  core owns the period, so that E2 and E3 subscribers of one period get one collection. For the E2 agent the service is
  event driven, as E2SM-DAPP is.
- The E3 adapter is an `e3_ran_function` that the application hands to the agent
  (`e3ap_sctp_server_config::ran_functions`). See [`../dapp/e3_ran_functions.md`](../dapp/e3_ran_functions.md).
- For a control the core takes the octets of a control header and a control message with the identity of the controller,
  and calls back with the octets of the control outcome (`llc_service::execute_control`,
  `include/ocudu/ran_functions/llc/llc_control.h`). Its _control executor_ (`llc_control_executor`) validates the
  control, turns it into actuations of the slot mailbox, collects their outcomes and encodes the answer. The adapters
  only map the result: the E2 adapter to a RIC Control Acknowledge or Failure, the E3 adapter to an E3 control response.
  Neither knows a logical channel or a grant.

**How KPM, RC and CCC moved onto the same model** is described in [ran_function_core.md](ran_function_core.md): the
common interface of the cores, the KPM core and the slice policy core. The paragraph below is the design note that
preceded it. The core owns three things that are transport neutral: the meaning of a request, the collection of the
data, and the encoding. For E2SM-KPM that is the measurement catalogue and the providers
(`e2sm_kpm_du_meas_provider_impl`), with the period on the slot grid instead of on the E2 timer;
`e2sm_kpm_report_service_impl` shrinks to the adapter. For RC and CCC the core is the validation of a control and its
submission to the slot mailbox with the outcome, which `e2sm_rc_control_action_du_executor` and RAN function 15 of the
E3 agent each do today in their own way; the adapters then differ only in where the target slot and the outcome travel.
The two `e2sm_interface` methods added here (an action is admitted and started with the event trigger of its
subscription) and the event-driven report sender are what an adapter needs from the E2 agent.

### One definition of the information elements, and the choice of codec

The information elements are defined once: the O-RAN module in `schemas/e2/e2sm-llc`. There is also one encoder in the
RAN, the hand-written codec of `lib/asn1/e2sm_llc` on the ASN.1 runtime of the tree, used by the core. Both adapters
forward its octets, so the E2 and E3 encodings cannot differ.

The alternative for the E3 side, an asn1c codec generated from the module like the other E3 service models, was not
taken:

- it would be a second encoder of the same elements in one process, whose agreement with the first would have to be
  tested instead of following from the design;
- the generated code for the module with its imports is 499 files, where the hand-written REPORT codec is two;
- the tree's runtime costs the E3 agent little. The LLC codec is a library of its own (`e2sm_llc_asn1`, 66 KiB of code)
  that needs the E2SM common information elements (`e2sm_common_asn1`, split out of `e2ap_asn1` for this) and the
  runtime (`asn1_utils`), which every gNB binary already has. It does not pull in E2AP (`e2ap_asn1`, 3.6 MiB) or the E2
  agent. The core is 74 KiB and the E3 adapter 17 KiB. The dApp client libraries (`ocudu_dapp_e3ap_codec` and the SDK)
  are untouched: a dApp reads the octets with its own codec from the same module, as the Python client does with
  asn1tools.

That the octets are right is tested against two independent encoders. `tests/unittests/e2/e2sm_llc_vectors/generate.py`
encodes 32 values with asn1c (the converter that asn1c generates from the two O-RAN modules and the E3SM-LLC module, fed
the values as XER) and with asn1tools, requires that the two agree, and writes `e2sm_llc_golden.inc`. The C++ codec
packs the same octets from hand-built values and survives the decoding and re-encoding of every vector, every truncation
of them, and extension additions that it does not know. The Python client decodes the same vectors. Findings on the way:

- **asn1tools 0.169 misreads `SIZE(1|2,...)`** (the list of HARQ codewords) **and `SIZE(1|2|4,...)`** (SRS symbols): it
  takes the first value as the whole root and encodes a list of two as an extension. asn1c applies the range 1..2 of
  X.691, as the RAN does. The Python client and the generator read the two unions as ranges, in memory; the files are
  not changed.
- **The ASN.1 and the tables of the specification disagree on two bounds.** The time to live is `INTEGER (0..1032, ...)`
  in the module and 0..1023 in clause 8.3.21; the encoding follows the module (11 bits of root) and the values stay
  within 0..1023. `csiReportConfigID` is an unconstrained `INTEGER` in the module and 0..47 in clause 8.3.20; the values
  are those of TS 38.331.

### Licence of the O-RAN modules

`o-ran-wg3-e2sm-llc.asn` and `o-ran-wg3-e2sm.asn` are published by the O-RAN ALLIANCE under the **Standards
Collaboration Copyright License 1.0** (<https://www.o-ran.org/sccl>). It allows copying, modifying and distributing them
in source and binary form for any purpose other than developing standards, provided the licence and its copyright notice
stay with them and binary distributions reproduce them in their documentation. It grants copyright rights only; patent
commitments are those of the O-RAN ALLIANCE's own terms. The modules are therefore checked in unchanged, with their
`LICENSE` next to them (`schemas/e2/e2sm-llc`, `schemas/e2/e2sm`, and the copies of the Python package in
`python/ocudu_e3/schema/o-ran`), and listed in `REUSE.toml`, `LICENSES/LicenseRef-O-RAN-SCCL-1.0.txt`, `COPYRIGHTS.txt`
and the SBOM. The LLC file was compared with tag `r005-v01.01` of the public repository and is identical. This is a
reading of the licence text by an engineer, not legal advice.

## The CONTROL services

The CONTROL services of **O-RAN WG3** E2SM-LLC let a scheduler outside the DU decide the DL transmissions of chosen
logical channels slot by slot. Style 1 (clauses 7.6.2 and 8.3.25) moves logical channels between the scheduler of the DU
and the external one. Style 2 (clauses 7.6.3 and 8.3.26) carries the DL grants of up to 63 slots, and its outcome
(8.3.27) says what the DU did with each grant. The use case in the specification and the requirement on OCUDU are those
of **Cohere Technologies**: a multi-user scheduler (USM) that runs as an xApp, or as a dApp next to the DU.

```text
 xApp: RIC Control Request (header, message)            dApp: E3 control 1 or 2, actionData = E3LLC-ControlData
        │ E2 adapter, RAN function 5                            │ E3 adapter, RAN function 13
        └───────────────────────┬───────────────────────────────┘
              llc_service::execute_control(controller, octets, target, validity)
                                │   control executor (its own thread, never a radio thread)
                                │   decode, validate, resolve UEs, check who holds each channel
                ┌───────────────┴────────────────┐
     lc_delegation actuations           dl_grant_set actuations         slot mailbox of the cell
     (one per starting slot)            (one per slot of the control)   (lock-free, bounded)
                └───────────────┬────────────────┘
                     scheduler thread, start of the decision of the target slot:
                     delegations applied, grants placed BEFORE the allocations of the DU
                                │   outcomes and records (bounded rings, polled by the executor)
              control outcome octets ─► RIC Control Acknowledge / Failure, E3 control response
```

### Authority

Three switches, all off by default, and a rule of ownership.

| Switch                        | Effect                                                                                                                                               |
| ----------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------- |
| `e2.e2sm_llc_control_enabled` | RAN function 5 lists CONTROL styles 1 and 2 in its definition and executes the controls of the Near-RT RIC                                           |
| `dapp.e3ap_sctp.llc_control`  | RAN function 13 lists them, announces the control identifiers 1 and 2 and executes the controls of dApps                                             |
| (either of the two)           | The application gives the core the authority (`llc::control_config::enabled`). The switch of an adapter alone, over a core without it, gives nothing |

- **Advertised = executed.** An interface without its switch lists no CONTROL style, and a control that arrives all the
  same is answered with a failure (E2 cause `action-not-supported`; E3 `authorizationRejected`).
- **A channel has one controller.** The Near-RT RIC is one controller; every E3 association is another. A channel that
  one of them delegated is refused to the others (E3 `authorizationRejected`, E2 `control-failed-to-execute`) until it
  is released or the DU took it back. A grant for a channel that the sender does not hold is not executed.
- **A controller that goes away loses its channels at once.** When the E3 association of a dApp closes the E3 agent
  tells the function (`e3_ran_function::on_peer_closed`), and the core releases what the dApp held at the next slot. The
  E2 side has no such notification in this version: the channels of a RIC that is gone return by the watchdog below.

### Style 1: what a delegation does

A control names, per UE, logical channels to add to those that the controller schedules and channels to release, each
with a starting slot. The executor makes one `lc_delegation` actuation per starting slot and cell
([slot_timing.md](../dapp/slot_timing.md)) and answers when the scheduler has passed the last of them.

- From the start of the decision of the starting slot the scheduler of the DU gives a delegated channel **no new DL
  bytes**. The gate is in one place: the logical channel system keeps the buffer state of the channel at zero and holds
  what the RLC reports meanwhile, so no scheduling path is changed. The REPORT service keeps reporting the buffer that
  waits in the RLC.
- **Only data radio bearers.** LCID 1 to 3 are never delegated. An SRB in the list of channels to add refuses the
  control; in the list of channels to release it is ignored (see the findings: the list cannot be empty).
- **All or nothing.** A delegation that names a UE or a bearer that the cell does not have, or a 17th UE of the cell
  with delegated channels, is refused in full. A control of several starting slots of which a later one is refused is
  rolled back: the executor releases what the earlier ones delegated, and keeps what the controller held before the
  control.
- **Over E2** the starting slots are those of the message (`SlotInfo`: SFN and slot, the next occurrence). **Over E3**
  `targetTime` replaces them when it is present (the next slot by default in the Python client), and `validitySlots`
  returns the channels after that many slots; the response states `appliedTime`. A starting slot or a target closer than
  the minimum lead (`e2sm_llc_minimum_lead_slots`, `llc_minimum_lead_slots`; 2 slots by default) is refused: E3
  `targetTimeMissed` with the slot that the scheduler was in.
- **The DU takes a channel back on its own** when the validity of the delegation ends; when the controller executes no
  grant for the UE during the watchdog time (`e2sm_llc_delegation_timeout_slots`, `llc_delegation_timeout_slots`; 200
  slots by default, 0 disables it); when the bearer is removed or the UE is reconfigured or removed; when the dApp
  disconnects. Each channel carries its own deadline: the validity of one UE does not touch another. The scheduler
  reports each such end to the executor, which frees the channel for other controllers. **The grammar has no message
  that tells the controller** (see the findings): its next grant is answered "not delegated".

The watchdog is what keeps a delegation from starving a bearer. Without it, a controller that delegates and then grants
nothing would leave the data in the RLC for good: queues fill, PDCP discard timers run, and for RLC AM the status PDUs
of the bearer stop.

**A change of mechanism, stated as the brief asked.** The slot mailbox reverts a timed actuation _per kind_: when the
validity of the last actuation of a kind ends, the state that preceded it returns. For slice limits that is right. For
delegations it is not: the timed delegation of one UE would undo the persistent delegation of another, and a release
that arrived meanwhile would be undone by the revert. It could not be made correct within the per-kind rule, so the
mechanism was extended: an `lc_delegation` bypasses the per-kind revert, each delegated channel carries its own end
slot, each UE its watchdog, an actuation applies in full or not at all, and the scheduler writes an end record when it
ends a delegation itself (`slot_cell_control::poll_lc_control_records`).

### Style 2: grants

A DL Scheduling Control lists slots, and per slot grants. A grant names a UE, the bytes of each of its logical channels
in the transport block, and the fields of DCI format 1_0 or 1_1. The executor makes one `dl_grant_set` actuation per
slot and cell. The scheduler keeps the sets of the next 63 slots in a table of the cell and, at the start of the
decision of a slot, places its grants **before** every allocation of its own except the broadcast and random access
channels of the slot.

What is read of a grant:

| Field (8.3.26)                                                                                                                                         | Use                                                                                                           |
| ------------------------------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------- |
| `grantID`, `ueID`                                                                                                                                      | The outcome names the grant; the UE by `gNB-DU-UEID` with its gNB-CU UE F1AP ID                               |
| `logicalChannel-List`, `noofBytes-TB1`                                                                                                                 | Bytes of the RLC entity of each channel. Only channels that the controller holds; at most 4 per grant         |
| `freqDomainResources`                                                                                                                                  | Resource allocation type 1 (a RIV over the BWP), with the leading bit of a UE configured with `dynamicSwitch` |
| `timeDomainResources`                                                                                                                                  | Row of the PDSCH time domain resource allocation list of the UE                                               |
| `vrbToPrbMapping`                                                                                                                                      | Must be non-interleaved (0)                                                                                   |
| `mcs`, `redundancyVersion`                                                                                                                             | As stated; see HARQ below for the redundancy version                                                          |
| `antennaPorts` (1_1)                                                                                                                                   | Row of the antenna ports table of TS 38.212: number of layers and DM-RS ports                                 |
| `useCsiRnti`, `semiPersistence`, a second transport block, carrier indicator, BWP indicator other than the initial BWP, TCI, SRS request, PRB bundling | Not served: the grant is not executed, cause 0, and the reason is named                                       |

What the grammar does not carry, the DU chooses: the HARQ process, the new data indicator, the PDSCH-to-HARQ feedback
timing, the PUCCH resource, the downlink assignment index, the TPC command, the PDCCH candidate and its aggregation
level.

### The grant injector: every safety decision

A scheduler outside the DU works from reports that are a few slots old. The injector
(`ue_cell_grid_allocator::allocate_dl_grant` for a `ue_external_dl_grant_request`) therefore checks every grant against
the state of its slot, and the rule throughout is: **the grant is placed as stated, or skipped with a cause; it is never
repaired.** A grant that the DU would move, shrink or re-code would make the outcome useless to a scheduler that models
the air interface.

| Situation                                                                                                                                                                                                                                                                                                                       | Decision                                                                                                                                                              | Status of the scheduler → cause (8.3.27)                     |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------ |
| The UE is unknown or inactive in the cell, in fallback, or cannot receive a PDSCH in the slot (an UL slot, a measurement gap)                                                                                                                                                                                                   | skipped                                                                                                                                                               | `ue_unavailable` → 4, UE not available                       |
| No channel of the grant is delegated to anybody, or the sender does not hold it                                                                                                                                                                                                                                                 | skipped                                                                                                                                                               | `not_delegated` → 0                                          |
| DCI format that the UE does not monitor, RIV or RBG bitmap outside the BWP or outside the RB limits for UE PDSCH, time domain row that the UE does not have or that does not fit the DL symbols of the slot, antenna ports row that the configuration of the UE does not offer, MCS without a modulation in the table of the UE | skipped                                                                                                                                                               | `invalid_allocation` → 0                                     |
| The RBs collide with SSB, SIB, RAR, paging, CSI-RS, or a grant placed earlier in the slot                                                                                                                                                                                                                                       | skipped; the RBs are not moved                                                                                                                                        | `resources_occupied` → 2, overwritten by other transmissions |
| The UE has an SRB or a MAC control element pending                                                                                                                                                                                                                                                                              | skipped; the DU sends its signalling first, on RBs of its choice                                                                                                      | `signalling_first` → 2                                       |
| No HARQ process is free                                                                                                                                                                                                                                                                                                         | skipped                                                                                                                                                               | `no_harq_process` → 5, resources used for retransmissions    |
| Redundancy version other than 0, and no transport block of this controller waits with the same size, layers and DCI format                                                                                                                                                                                                      | skipped; the DU never picks another block                                                                                                                             | `no_retransmission` → 0                                      |
| MCS and RBs give no transport block within the code rate limit of the DU in this slot (DM-RS, CSI-RS and DC taken into account)                                                                                                                                                                                                 | skipped; **the MCS is never lowered**                                                                                                                                 | `code_rate` → 0                                              |
| No PDCCH candidate or no PDSCH is left in the slot for the UE                                                                                                                                                                                                                                                                   | skipped                                                                                                                                                               | `no_pdcch` → 3, maximum number of DCIs                       |
| No PUCCH resource for the HARQ-ACK at any k1 of the UE                                                                                                                                                                                                                                                                          | skipped                                                                                                                                                               | `no_pucch` → 0                                               |
| No delegated channel of the grant has bytes waiting                                                                                                                                                                                                                                                                             | skipped; no padding transport block is sent                                                                                                                           | `no_data` → 6, insufficient RLC queue depth                  |
| A channel has fewer bytes than asked, or the transport block holds fewer                                                                                                                                                                                                                                                        | executed with what there is; the outcome states the bytes per channel                                                                                                 | executed, `notFullyExecuted`, 6 or 0                         |
| The transport block has room after the bytes of the grant                                                                                                                                                                                                                                                                       | filled with other DL data of the same UE that the DU schedules (other bearers), reported as an additional allocation; never with more bytes of the delegated channels | executed                                                     |
| More than 16 grants in the slot of a cell, or a set that does not fit with those already held                                                                                                                                                                                                                                   | the whole set is refused; a set joins in full or not at all                                                                                                           | `too_many_grants` → 3                                        |
| The set reaches the scheduler after the decision of its slot, or the cell group of a carrier aggregation UE decided the slot from another cell first                                                                                                                                                                            | not executed                                                                                                                                                          | `too_late` → 1, information arrived too late                 |
| The slot is further than 63 slots ahead                                                                                                                                                                                                                                                                                         | the control is refused                                                                                                                                                | (control fails)                                              |

Further decisions:

- **No allocation, no lock and no system call on the scheduler thread.** A grant set is a plain record of fixed size (16
  grants of 4 channels), copied into the table of the cell (64 slots, allocated when the first set arrives). The outcome
  of a slot is one record in a ring of 128 that the executor polls; a ring that nobody reads is not written. With no set
  for the slot the scheduler does one load and one branch.
- **An executed grant restarts the watchdog** of its UE. A refused one does not.
- **A grant triggers no aperiodic SRS and no CSI request**: the DCI fields that the grammar does not carry stay at
  "none".
- **Slice limits.** The RBs of a grant are not charged against the maximum RBs of the slice of the bearer: a grant is
  not refused because its slice is at its limit. The scheduler of the DU then decides with the RBs that the grants left.
  An operator that gives the authority gives it over the RBs of the cell.
- **The DU keeps scheduling everything else**: the other bearers of the UE, its signalling, its UL, the other UEs. Its
  allocations in the slots of a control are listed in the outcome (`additionalDlAllocation-List`, at most 24 per slot),
  with the UE and the logical channel where there is one, or the RBs and symbols otherwise.

### HARQ: who retransmits

A transport block that carries the bytes of a grant belongs to the controller for a time, then to the DU.

- **Redundancy version 0** is a new transport block: the DU takes a free HARQ process and toggles the new data
  indicator.
- **Another redundancy version** asks for a retransmission. The grant has no HARQ process: the DU retransmits the
  **oldest** transport block that this controller granted to the UE and that waits for a retransmission, and only if the
  grant keeps its size, layers and DCI format. The RBs and the MCS may differ where the size is the same.
- **Fallback.** A block that waits and gets no such grant is retransmitted by the DU itself, with its own choice of RBs,
  from `retx_grace_slots` (16 slots) after its negative HARQ-ACK. Before that the retransmission candidates of the DU
  skip it. When the UE has no delegated channel any more (release, validity, watchdog, disconnect) the DU retransmits it
  at once. No granted block is ever dropped because its controller went away.
- **What the controller knows.** The REPORT service gives HARQ counts per UE (8.3.23), not per transport block: a
  controller sees that a block was negatively acknowledged, not which. With the "oldest first" rule it does not need to
  know.

### The outcome and its time stamps

- **Style 1**: the `ReceivedTimestamp`, UTC in NTP 64-bit format, of the arrival of the control at the executor.
- **Style 2** (8.3.27): the received timestamp; the **processing time margin**; per slot and grant `fullyExecuted`, or
  `notFullyExecuted` with the bytes scheduled and a cause per logical channel; the additional DL allocations; the CSI-RS
  precoding bands as not executed.
- **Processing time margin** `[Implementation-defined]`: the latest arrival that the first slot of the control allowed,
  less the arrival. The latest arrival is the start of the decision of that slot less (minimum lead - 1) slots. It is
  exact once the scheduler has decided the slot, in units of 2^-15 s, and negative for a control that came too late for
  its first slot.
- **When the answer leaves.** After the scheduler has passed the last slot of the control, so that the outcome is
  complete. A control is acknowledged when one grant at least was executed. Otherwise it fails, with the outcome: over
  E2 a RIC Control Failure (`control-failed-to-execute`), over E3 an error whose cause is `targetTimeMissed` when every
  slot was late, with the slot seen, and whose text names the reason of the first grant.
- **Over E2 the controls do not queue behind each other.** The E2 agent ran its procedures one after the other; a
  control that waits several slots for its outcome would have delayed the next one past its slot. The agent now runs the
  controls of a function that asks for it (`e2sm_interface::has_concurrent_controls()`) on 32 lanes beside the main
  queue. KPM, RC and CCC do not ask and behave as before.

Causes of a control that is not executed:

| Reason                                                                                 | E2 RIC Control Failure cause | E3 cause                               |
| -------------------------------------------------------------------------------------- | ---------------------------- | -------------------------------------- |
| Header or message does not decode, or names what the grammar forbids                   | `control-message-invalid`    | `invalidRequest`                       |
| The interface has no authority                                                         | `action-not-supported`       | `authorizationRejected`                |
| Style or content that the node does not serve (explicit precoders, overlapping groups) | `action-not-supported`       | `unsupportedIdentifier`                |
| Unknown UE or cell                                                                     | `control-failed-to-execute`  | `notFound`                             |
| A channel of another controller                                                        | `control-failed-to-execute`  | `authorizationRejected`                |
| Target or every slot too late                                                          | `control-failed-to-execute`  | `targetTimeMissed`, with the slot seen |
| Too many controls waiting, no mailbox client left                                      | `function-resource-limit`    | `resourceExhausted`                    |
| The scheduler has not run yet                                                          | `system-not-ready`           | `unspecified`                          |
| The scheduler did not answer                                                           | `control-timer-expired`      | `unspecified`                          |

E2AP has no cause for an unknown UE, a foreign channel or a slot that passed; the text of the core goes to the log of
the node. Over E3 the text travels in the response.

### Measured latency

`dapp_dummy_ru_e2e.e3_llc_control` (`tests/integrationtests/dapp/e3_llc_control_e2e_test.py`): `odu` with the dummy RU
in real time, 20 MHz TDD at 30 kHz, one test-mode UE with its DL traffic on a data radio bearer
(`test_mode.test_ue.pdsch_drb`), a Python dApp over SCTP on the same host. The dApp subscribes to the buffer status of
every slot, delegates the bearer, and sends 200 controls, each with one grant in each of six slots that begin six slots
after the newest report that it holds. Three runs on the GH200 `ds6g`, shared, no real-time priority, minimum lead 2
slots; the ranges are those of the three runs.

| Quantity                                                                             | Value                                                         |
| ------------------------------------------------------------------------------------ | ------------------------------------------------------------- |
| Delegation: control sent → start of the decision of the applied slot                 | 0.19 to 0.39 ms                                               |
| Grants: control sent → start of the decision of the first slot that executed a grant | p50 1.95 to 2.07 ms, p99 2.18 to 2.24 ms                      |
| Grants: control sent → the dApp holds the outcome of all six slots                   | p50 4.84 to 4.96 ms, p99 5.11 to 5.23 ms                      |
| Processing time margin stated by the DU                                              | min 0.49 to 0.82 ms, p50 0.95 to 1.13 ms, p99 1.19 to 1.31 ms |
| Controls in time for their first slot                                                | 200 of 200 in each run                                        |
| A control for a slot two slots in the past                                           | refused, `targetTimeMissed`, cause 1, margin -2.6 to -2.8 ms  |

Of 1200 grants per run 656 to 666 were executed in full. The rest were refused because the example policy grants every
slot blindly: 355 to 367 in the UL slots of the TDD pattern (cause 4), 117 to 123 in the special slot, whose DL symbols
time domain resource 0 does not fit (cause 0), and 60 or 61 in the slot of the SSB and SIB1, which took the RBs (cause
2). The DU scheduled no byte of the delegated bearer itself.

What these numbers are: the UE is that of the DU test mode, whose data and HARQ feedback are injected at the MAC; there
is no radio and no core. The dApp is a Python process; with a lead of four slots it missed first slots regularly, with
six it did not. A native dApp would need less. **Not measured**: an xApp over E2 against a Near-RT RIC, where the E2
transport and the RIC add their own delay to every step above.

### Cost on the scheduler thread

Method of the performance reports of the convergence branch: alternated runs pinned to cores 42 to 45, 11 rounds of
40000 slots per variant (20000 for the DU high), median [quartiles] over the rounds in nanoseconds per slot, GH200
`ds6g`, shared (load average 2 to 5), no loopback container running. "Base" is `727b7c3b2b`, the branch point of the
CONTROL work.

**Nothing delegated** (the hard requirement: the hook costs one predictable branch):

| Benchmark                                                  | Statistic | Base                 | With the CONTROL services |
| ---------------------------------------------------------- | --------- | -------------------- | ------------------------- |
| Scheduler, TDD, 32 UEs (`scheduler_multi_ue_benchmark`)    | p50       | 15968 [15888..16048] | 16032 [16016..16112]      |
|                                                            | p99       | 26688 [26608..26944] | 26752 [26720..26960]      |
| Scheduler, no UE, SSB + SIB (`scheduler_no_ues_benchmark`) | p50       | 512 [512..512]       | 512 [512..544]            |
|                                                            | p99       | 672 [672..672]       | 672 [672..672]            |
| Scheduler, no UE, SSB + SIB + RACH                         | p50       | 1760 [1760..1792]    | 1760 [1760..1760]         |
|                                                            | p99       | 2816 [2816..2816]    | 2784 [2768..2784]         |
| DU high, DL, 1 UE, RLC UM (`du_high_benchmark`)            | p50       | 70784 [70609..70896] | 70433 [70305..70496]      |
|                                                            | p99       | 79617 [79024..79840] | 79489 [78416..80385]      |

Equal within the noise: the largest difference is 64 ns on the median of the 32-UE benchmark, two bins of the 32 ns
histogram, with quartiles that overlap; the DU high is lower with the change. A first series of 5000 slots per run gave
the same picture (16128 [16096..16272] against 16224 [16160..16288]).

**With delegated UEs driven by one grant per DL slot** (`scheduler_multi_ue_benchmark -g N`: the second bearer of N of
the 32 UEs is delegated, and each gets a grant of 12 RBs at MCS 20 in every full DL slot; the grants are submitted
outside the measured region):

| Variant                          | Mean per slot        | p50   | p99   | Grants executed per slot |
| -------------------------------- | -------------------- | ----- | ----- | ------------------------ |
| Full buffers, no grant           | 15058 [15032..15134] | 16000 | 26784 | 0                        |
| Full buffers, 1 delegated UE     | 16775 [16715..16876] | 17984 | 27616 | 0.62                     |
| Full buffers, 8 delegated UEs    | 19939 [19823..20008] | 23360 | 32992 | 4.80                     |
| Full buffers, 16 delegated UEs   | 19860 [19757..19970] | 21696 | 32608 | 8.55                     |
| No other data (`-b 0`), no grant | 3603 [3591..3607]    | 3328  | 5280  | 0                        |
| No other data, 1 delegated UE    | 4626 [4625..4648]    | 4512  | 7072  | 0.68                     |
| No other data, 4                 | 6901 [6869..6923]    | 7104  | 11040 | 2.74                     |
| No other data, 8                 | 9884 [9870..9895]    | 11488 | 15873 | 5.26                     |
| No other data, 16                | 15247 [15239..15345] | 19040 | 24576 | 8.76                     |

- **Cost of the injector per grant**: from the rows without other data, 1.3 to 1.5 µs per executed grant ((15247 - 3603)
  / 8.76 and (4626 - 3603) / 0.68). That is the allocation of a PDCCH, a PUCCH resource and a PDSCH with its transport
  block for one UE, which the scheduler of the DU pays for a UE that it schedules itself; the checks of the injector are
  a small part of it.
- **One delegated UE under load** adds 1.7 µs to the mean slot (11 %) and 0.8 µs to the 99th percentile: the grant is
  work that the DU would otherwise have done for another UE on the same RBs only in part, since the 32 UEs already fill
  the slot.
- **Not measured**: the cost on the DU high with grants (the DU-high benchmark has no controller), and the executor
  thread, which is not a radio thread: it polls the rings every 100 µs while a control waits and every 10 ms otherwise.

### Findings in the grammar, for O-RAN WG3

Recorded while implementing R005 v01.00.05 (ASN.1 tag `r005-v01.01`). Each states what OCUDU does meanwhile.

1. **`LogicalChannelUEID-Item` makes both lists mandatory with one item at least** (8.3.25). A control cannot add a
   channel without releasing one. OCUDU: a signalling bearer in the release list is ignored (the Python client names
   SRB1), and a channel in both lists from the same slot is released.
2. **No indication that the node took a channel back** (bearer removed, handover, watchdog). The controller learns it
   from the cause of its next grant. A style 1 INSERT or a REPORT of the delegated set would close this.
3. **Every slot of a DL Scheduling Control must carry a spatial multiplexing group and a precoder** (8.3.26:
   `pdschSMG-List` and `dlPrecoder-List` of size 1 and more). A single-user controller that leaves the precoding to the
   node cannot say so. OCUDU: a precoder of one coefficient (0, 0) without compression reads as "the precoding of the
   DU"; groups that do not share resources are accepted and mean nothing.
4. **A grant has no HARQ process identifier, no new data indicator, no PDSCH-to-HARQ feedback timing and no PUCCH
   resource indicator**, although it carries the redundancy version. The node must choose them, and "which block does
   this retransmission grant mean" is left open. OCUDU: redundancy version 0 is a new block, another one the oldest
   waiting block of the controller with the same size.
5. **The HARQ statistics are counts per UE**: a controller cannot tell which transport block was lost. With finding 4 a
   controller cannot run HARQ itself; it can only ask for "a retransmission".
6. **`prbBundlingSizeIndicator` is mandatory in the ASN.1 of DCI format 1_1 and optional in the table** of 8.3.26.
7. **`useCsiRnti` exists for DCI format 1_1, without the activation and release semantics** that a configured scheduling
   RNTI needs, next to a separate `semiPersistence` alternative. OCUDU refuses both.
8. **The causes of 8.3.27 have no value for "this logical channel got its bytes"** inside `notFullyExecuted`, where
   every channel of the grant must be listed with a cause. OCUDU uses 0 for a channel that got all it asked for in a
   grant that another channel did not. They also have no value for an invalid field, a missing PUCCH resource, a code
   rate above the limit or a channel that is not delegated: all are 0, "other".
9. **No minimum lead is carried by the service model**: a controller cannot learn from the RAN function definition how
   early a control must arrive. OCUDU states the processing time margin in every outcome and documents the lead; over E3
   the refusal of a late control carries the slot seen.
10. **Two bounds differ between the ASN.1 and the tables** (time to live 0..1032 against 0..1023; `csiReportConfigID`
    unconstrained against 0..47), and asn1tools 0.169 misreads `SIZE(1|2,...)`; see the codec section above.
11. **The SRS element names no UE** (8.3.19), where the CSI element names one per report (8.3.20), although REPORT style
    1 reports "information received from UEs along with UE associated information" (6.3). Only the condition identifier
    of the header attributes a copy. OCUDU sends one indication per reception, under the first condition whose
    associated UE information the UE satisfies; a controller that wants to tell several UEs apart gives each its own
    condition. A `UEID` per SRS element (or per indication) would close this.
12. **`srsCompressionHeader` is mandatory in the ASN.1 and conditional (`ifStaticSRS`) in the table** of 8.3.19, and the
    condition reads from the fronthaul configuration, not from the copy. OCUDU always sends it, with the `udCompHdr` of
    the copy, and a format that is not static also carries `udCompHdr` in each section, so that a receiver can read the
    section by itself.
13. **The SRS element names neither its antennas nor its symbols**: the antenna list is "in the order of CUS 12.5.4" and
    the symbol list "starts at l0". A copy cannot be split over several indications (one per antenna or per symbol)
    without losing which is which, and a wideband copy of 4 antennas and 4 symbols does not fit one E2AP PDU over SCTP
    (65535 octets) at 16 bits or with BFP 9 (about 245 kB and 122 kB for 273 PRBs). OCUDU does not split: over E2 such a
    copy is not sent and is counted; over E3 it goes by reference. An antenna index (the eAxC) and a symbol index per
    item would allow splitting.
14. **Nothing says which PRBs and which REs of the section are the UE's**: the section header carries
    `startPrbu`/`numPrbu`, but the comb, comb offset, cyclic shift and transmit ports of the SRS resource are not in the
    indication. A controller must know the `SRS-Config` of the UE (from E2SM-RC or the RRC copy). And `numPrbu` counts
    at most 255 PRBs: a wider SRS (C_SRS 60 to 63, 264 and 272 PRBs) is the whole carrier (`numPrbu` 0).
15. **The "raw" SRS of an O-DU is the grid after decompression**, not the octets of the fronthaul: with a format of 16
    bits without compression the copy is not bit exact (the grid of the DU holds BF16, 8 significant bits); with BFP 9
    it is (9-bit mantissas fit BF16). The specification does not say which is meant.

### What a Cohere-style dApp can do today, and what it still needs

With this version a scheduler outside the DU, as an xApp or as a dApp, can:

- read per slot the DL RLC buffer of every bearer with its head-of-line time to live, the HARQ counts and the raw CSI
  reports of every UE, with the slot and UTC of each;
- take chosen bearers of chosen UEs from a named slot, for a validity or until it releases them;
- decide for every DL slot which of those UEs transmit, on which RBs and symbols, with which MCS, how many layers and
  DM-RS ports, and how many bytes of which bearer, 2 ms after sending the control from a Python process on the DU host;
- ask for retransmissions, or leave them to the DU;
- learn for every grant whether it was executed, how many bytes each bearer got and why not, and what else the DU
  transmitted in the slot;
- stop at any time, by a release, by silence or by disconnecting, and the DU serves the bearers again.

That is a complete single-user DL scheduler for the delegated bearers, co-existing with the scheduler of the DU. It is
**not** yet the multi-user scheduler of the USM use case. Missing, and refused by name until they exist:

- **MU-MIMO groups**: two UEs on the same RBs and symbols. The scheduler of the DU, its PDSCH allocator and the DM-RS
  port assignment place one UE on a resource.
- **Explicit precoders**: the delay-Doppler or wideband precoding matrices of the controller. The PHY takes precoding
  from the PMI of the UE through the precoding matrix repository; a per-grant matrix needs an interface to the lower PHY
  (or the O-RAN fronthaul beamforming extensions) that this version does not have.
- **CSI-RS precoding bands**.
- **SRS copies**, from which such a scheduler estimates the channel: served (see [SRS copy](#srs-copy)), in band over E2
  up to one E2AP PDU and by reference over E3.
- **UL grants**: E2SM-LLC R005 defines none.
- **In-process placement** of the controller and per-UE scheduling weights: every control crosses SCTP.

## Data sources

| Report content                                                               | Source                                                                                                                                                                                                                     | Hook on the radio side                                                                                   |
| ---------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------- |
| UEs, logical channels, pending bytes, packet delay budget, HARQ counts, slot | lower layers snapshot of the slot control plane ([`../dapp/slot_timing.md`](../dapp/slot_timing.md)): written by the scheduler at the end of the slots of the report grid                                                  | one relaxed load and one branch per slot while nobody is subscribed; one pass over the UEs on a due slot |
| HARQ ACK, NACK, DTX                                                          | three counters of `ue_cell`, incremented in `ue_cell::handle_dl_ack_info`                                                                                                                                                  | three increments, always                                                                                 |
| Head-of-line arrival                                                         | seam `rlc.dl_buffer_state` ([`../dapp/seams.md`](../dapp/seams.md)), armed while a subscription asks for the buffer status: the buffer states that the RLC entities report, and the one that the MAC reads after its pulls | the unarmed seam: one relaxed load and one branch, also per pulled logical channel of a DRB              |
| CSI bits, report configuration, channel                                      | seam `uci.csi_raw`, in `uci_cell_decoder::decode_uci`, armed while a subscription asks for CSI copies                                                                                                                      | the unarmed seam                                                                                         |
| UE identifier                                                                | `f1ap_ue_id_translator::get_gnb_cu_ue_f1ap_id`, looked up once per UE and kept                                                                                                                                             | none                                                                                                     |
| Slot time stamp                                                              | slot clock of the slot control plane: number, slot count, decision time and source of the slot boundaries; the start of the slot on the air is computed by the core                                                        | none beyond the clock that the scheduler publishes anyway                                                |

The core runs on a thread of its own. It sleeps while there is no subscription, wakes shortly after the scheduler starts
a slot of the grid, copies the snapshot (about 70 KiB at most), builds and encodes the report and hands it to the
adapters. Nothing of this runs on a radio thread.

### Report grid

A reporting period of _P_ ms is the grid of the slots whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot`
is a multiple of `P * 2^µ`. Two subscribers with the same period therefore get the same slots, whenever they subscribed.
Over E3, `timeAlignment` states the grid in slots with a phase. The scheduler is asked for its snapshot at the greatest
common divisor of the grids of all streams of the cell. The hyper frame cycle (2^20 frames, 2 h 54 min) is not a
multiple of every period: for a period that does not divide it, one interval at the wrap is shorter.

A subscription without a cell covers every cell of the DU, one stream per cell. A report that would exceed
`maximum_indication_bytes` (8000 octets, below the largest E2AP PDU that the SCTP gateway of the tree sends) goes out as
several indications of the same slot.

### UE identifier

`UEID-GNB-DU` with the gNB-CU UE F1AP ID. OCUDU also fills the extension `cell-RNTI` (C-RNTI and NR CGI), so that a dApp
can join the reports with the RNTI-keyed E3 streams. A UE whose gNB-CU UE F1AP ID the CU has not assigned yet is left
out of the reports and counted (`service_stats::nof_ues_without_id`).

### Buffer occupancy

The scheduler's pending bytes of the logical channel for new transmissions at the slot of the report, with its estimate
of the MAC subheaders. It is not the RLC entity's own count: an RLC entity with more than one PDU of data does not
report every change of its buffer, while the scheduler subtracts what it grants. Logical channels 1 to 32 are reported,
the signalling radio bearers included; logical channel 0 is outside the grammar.

### Time to live: what the stack can and cannot give

`dlRlcHolTimeToLive` = packet delay budget of the 5QI of the logical channel, less the age of its head-of-line packet,
in units of 0.5 ms, clamped to 0..1023.

- **Budget.** From the QoS configuration of the logical channel in the scheduler: the PDB of its standardised 5QI (TS
  23.501, Table 5.7.4-1). A logical channel without a 5QI (a signalling radio bearer) has no budget that could be
  violated and is reported with 1023. So is a DRB whose 5QI is not in the table: the DU does not take a dynamic 5QI
  descriptor from F1AP, so the node has no budget for it.
- **Age, first source: the scheduler**, where it was told the arrival (`hol_toa`). In the DU it never is: the adapter
  between the RLC and the MAC (`rlc_tx_mac_buffer_state_updater`) does not forward the arrival, a TODO of the code base.
  Forwarding it would switch on the delay weight of the QoS scheduling policy, which is enabled by default and has never
  seen a head-of-line delay in the DU. That is a change of scheduling behaviour, and it was **not** made here.
- **Age, second source: the RLC entity**, through seam `rlc.dl_buffer_state`, which copies the buffer state beside the
  path to the scheduler and includes the states that an AM or UM entity holds back from the MAC.
- **The head of the line after a pull.** An RLC entity evaluates its buffer when an SDU arrives or is discarded and when
  a status report changes it, not when the MAC pulls a PDU. After it assembled the PDUs of a slot, the MAC reads the
  buffer state of each logical channel that it pulled from (`mac_cell_processor`), to correct the scheduler. The adapter
  of a DRB (`mac_sdu_tx_adapter`) puts that state on the seam as well, while the seam is armed, when its head-of-line
  packet is not the one of its previous record. A backlog that drains without new arrivals therefore states the arrival
  of the packet that is at the head of the line once the previous one left, as clause 8.3.21 counts the age, to within
  the slot of the last pull and the period of the seam drain worker. The record costs nothing new on the radio thread
  while nobody is subscribed (one relaxed load and one branch per pulled logical channel and slot) and, while armed, one
  comparison and one record per change of the head.
- **No arrival known** (no report of the RLC entity since the subscription started): the whole budget is reported, which
  is then an upper bound, and the core counts it (`service_stats::nof_unknown_hol`).

### HARQ statistics

Counts of the HARQ-ACK reports that reached a DL HARQ process, since the previous report of the stream. A report is DTX
when the UCI was not detected or timed out. One codeword, since the scheduler transmits one per PDSCH. The MU-MIMO
counts are 0 because there is no DL MU-MIMO. The first report of a stream has no HARQ statistics: it is the start of the
counts. A UE without feedback in the period is not listed, and a report without any entry carries no HARQ measurement.

### Slot time stamp, UTC and TAI

Frame and slot are those of the slot that the scheduler decided (for a CSI copy: the slot in which the UCI was
received). `slotStartTime` is the 64-bit time stamp of RFC 5905: seconds since 1900 of the NTP era (they wrap in 2036,
as the format does) and a 32-bit fraction.

- **What time it is.** The start of the slot on the air, as clause 8.3.18 defines `slotStartTime`, computed from the
  number of the slot and the slot clock of the cell, not from the time at which the scheduler decided it
  (`lib/ran_functions/llc/llc_slot_start.h`). The core computes it when it builds the report, on its own thread; the
  scheduler publishes nothing more than its clock. For a CSI or SRS copy it is the start of the slot of the reception.
  How the slot is placed depends on the source of the slot boundaries that the slot clock states:
  - `host_clock_gps_epoch` (Open Fronthaul): the fronthaul counts the slots of the wall clock of the host from the GPS
    epoch plus GPS alpha and beta (`cell_config::gps_epoch_offset`), so the start follows from the hyper frame, frame
    and slot alone, to the nanosecond: the occurrence of that slot closest to the decision.
  - `radio` (SDR, ZMQ, dummy RU): the radio sets the boundaries and states no time. The scheduler starts to decide slot
    _S_ when the radio reaches slot _S_ − _d_, _d_ being the processing delay of the PHY
    (`cell_config::processing_delay_slots`, `max_processing_delay_slots` of the application), and never before. The core
    takes the earliest decision of the last one to two seconds as the boundary of the grid of slot counts
    (`slot_boundary_estimator`), and places slot _S_ _d_ slots after the boundary of its decision. Decisions that start
    late do not move the stamp; the stamp is late by the smallest latency between the boundary of the radio and the
    start of a decision, and follows a drift between the radio and the host clock within two seconds.
  - Frame and slot are those of the slot that the scheduler decided, so frame, slot and UTC name the same slot.
- **UTC or TAI.** The time is read from the real-time clock of the host (`CLOCK_REALTIME`), which keeps UTC on a host
  disciplined by NTP, or by PTP with the UTC offset applied (`phc2sys` default). On a host whose real-time clock keeps
  TAI, `service_config::host_clock_utc_offset` (37 s today) is subtracted. The application does not expose this
  parameter yet; it is zero.
- The slot time stamp _measurement_ states the slot at the time the indication is made, as clause 8.2.1.4.2 asks.

### CSI copy

One record per CSI report that the PHY decoded and whose configuration the MAC knows: the bits of part 1 and part 2
first bit first, the channel, and the `CSI-ReportConfigId`. The FAPI UCI indication does not say which report
configuration a payload belongs to. The MAC does: it keeps, per slot and RNTI, the configuration that the scheduler
expects, to decode the report, and `csi_report_configuration` now carries the identifier of the `CSI-ReportConfig` it
was made from. OCUDU configures one CSI report per UE and handles reports of at most 101 bits per part. The reports of a
slot that reach the core together travel in one indication per condition of the trigger; a slot whose records the seam
drain worker hands over in two turns yields two.

### SRS copy

What the PHY copies and what the core sends, step by step:

```text
 SRS task of the uplink processor (PHY)        seam drain worker          worker of the LLC core      E2 / E3
 ──────────────────────────────────────        ─────────────────          ──────────────────────      ───────
 estimate, report to the MAC
 OCUDU_SEAM(srs_raw, ...)  unarmed: 1 load + 1 branch
   take a slot of the bulk area of srs.raw
   copy ports x symbols x PRBs (cbf16) ─┐
   publish the slot, emit the record ───┴─► tap: queue the record ─► open the slot, pack the
 PDU finished, grid released                    (16 at most)          U-plane sections, close;
                                                                      encode the message once ──► E2: RIC Indication
                                                                                                   E3: in band, or a
                                                                                                   row of a region
```

- **Where the copy is taken.** In the SRS task of the uplink processor, after the estimate went to the scheduler and
  before the PDU is finished, so the grid is still that of the slot and the report is not delayed. The copy holds every
  configured receive port and SRS symbol over the PRBs of the SRS (TS 38.211, 6.4.1.4.3), every subcarrier of those
  PRBs, as the grid holds them (BF16). More than 255 PRBs (C_SRS 60 to 63) are copied as the whole carrier, which a
  section header names with `numPrbu` 0.
- **Which grid.** The copy reads through the host read path of the grid, one contiguous read per port and symbol. On a
  CUDA-visible grid that is the pinned mirror of the fronthaul decompression when it is coherent, else the live grid
  (the rules are in `lib/phy/upper/resource_grid_cuda_visible_impl.h`, `prepare_host_read()`), never a device snapshot:
  a pooled grid that is reused without a clear is copied at its current slot
  (`srs_raw_copy_test.a_reused_cuda_visible_grid_is_copied_at_its_current_slot`, with a stale snapshot staged before
  each slot). The estimate of a CUDA SRS estimator is complete when the copy starts, so the producers of the slot have
  finished and the mirror read does not wait. On a managed grid that the host must not migrate (GB10, Jetson) and whose
  mirror is not coherent, a host read would come from a snapshot that may hold an earlier slot: the copy is then not
  made (`resource_grid_reader::host_read_is_current()`).
- **Bounds.** The bulk area of the seam has 32 slots of the largest copy (8 ports, 4 symbols, 275 PRBs: 422 kB),
  allocated and touched when the first subscription arrives, 13.5 MB in all. A copy that finds no slot is not made
  (counted by the area); a slot that no consumer opens within 50 ms goes back to the PHY. The core queues at most
  `srs_queue_records` (16) receptions; the oldest gives its slot back.
- **Packing.** On the worker of the core, without its mutex: one U-plane section per port and symbol from octet 13 of
  CUS Table 8.3.2-1 (sectionId 0, rb 0, symInc 0, startPrbu, numPrbu, `udCompHdr` and a reserved octet when the format
  is not static, then the PRBs). The PRBs are the grid compressed again as the fronthaul of the DU compresses (full
  scale 1, BFP of CUS Annex A.1.2): octet for octet what its compressor writes
  (`llc_srs_copy_test.prbs_are_those_of_the_fronthaul_compressor`). The format is `service_config::srs_copy` (default
  BFP 9, static, the default of the OCUDU fronthaul); the application does not set it from the RU configuration yet. The
  message is encoded once for every stream, and each stream adds its header.
- **UE.** The PHY knows the C-RNTI of a reception; the core follows seam `ue.identity` (armed for its life, at
  signalling rate) for the DU UE index of each C-RNTI of a cell, and resolves the gNB-CU UE F1AP ID as for CSI. The
  element names no UE: the condition identifier of the header attributes the copy (finding 11).
- **E2.** An indication larger than 65023 octets (65535 less the RIC Indication) is not handed to the E2 adapter and is
  counted (`nof_oversized_reports`); the element cannot be split (finding 13).
- **E3.** A subscription for SRS copies may ask for delivery by reference (`byReference` with `dataChannel`): the
  function takes a region of rows of the largest message from the agent, and a message of at least
  `minimumByReferenceBytes` goes into a row; the indication carries `E3LLC-IndicationData` with the header and an empty
  message, and `byReference` names the row. Below that size, and for a dApp without the data channel, the copy is in
  band (fragmented by the agent). Other LLC subscriptions refuse delivery by reference.

Sizes of the indication message per reception, 273 PRBs:

| Copy                  | 16 bits, no compression     | BFP 9, static               |
| --------------------- | --------------------------- | --------------------------- |
| 1 antenna, 1 symbol   | 13.1 kB                     | 7.7 kB                      |
| 4 antennas, 1 symbol  | 52.5 kB                     | 30.6 kB                     |
| 4 antennas, 2 symbols | 104.9 kB (too large for E2) | 61.2 kB                     |
| 4 antennas, 4 symbols | 209.8 kB (too large for E2) | 122.4 kB (too large for E2) |

## Cost

Measured on a GH200 (72 Neoverse-V2 cores, shared, load average 17 to 19 during the series), Release build, 11
alternated runs per variant pinned to cores 42 to 45, median [interquartile range] in nanoseconds per slot, the method
of the performance report of the convergence branch. "Base" is the integration branch before this work (`77bd9747ad`).
"Off": no slot control plane shared, nothing armed. "Idle": the plane and the seam drain worker exist, nobody is
subscribed (an endpoint with `llc` on and no dApp). "LLC": the core with a subscription to the buffer status, the HARQ
statistics and the slot time stamp on a grid of 20 slots (10 ms) or of every slot, and to the CSI copies
(`OCUDU_BENCH_OBSERVE=llc`).

| Benchmark                                                           | Statistic | Base                 | Off                  | Idle                 | LLC, 20 slots        | LLC, every slot      |
| ------------------------------------------------------------------- | --------- | -------------------- | -------------------- | -------------------- | -------------------- | -------------------- |
| Scheduler, TDD, 32 UEs (`scheduler_multi_ue_benchmark -R 5000`)     | p50       | 16000 [15968..16080] | 16000 [15968..16112] | 16064 [16016..16144] | 15968 [15936..16080] | 16672 [16592..16720] |
|                                                                     | p99       | 27136 [26912..27264] | 27105 [27072..27168] | 27200 [27072..27280] | 27041 [26848..27120] | 27744 [27728..27872] |
| Scheduler, no UE, SSB + SIB (`scheduler_no_ues_benchmark -R 20000`) | p50       | 512 [512..512]       | 512 [512..512]       | 512 [512..512]       | 512 [512..512]       | 512 [512..544]       |
|                                                                     | p99       | 768 [736..768]       | 768 [752..768]       | 768 [768..768]       | 768 [768..800]       | 768 [768..800]       |
| Scheduler, no UE, SSB + SIB + RACH                                  | p50       | 1760 [1760..1760]    | 1760 [1760..1760]    | 1760 [1728..1760]    | 1760 [1760..1760]    | 1760 [1760..1776]    |
| DU high, DL, 1 UE, RLC UM (`du_high_benchmark -R 3000`)             | p50       | 71745 [71632..71888] | 71777 [71616..72128] | 71713 [71536..71904] | 72096 [71872..72384] | 72160 [71888..72705] |
|                                                                     | p99       | 81696 [81280..83792] | 82336 [80512..84144] | 81664 [80353..82352] | 85344 [83536..86720] | 89793 [85681..91136] |

- **Off and idle: equal to the base** in every benchmark, within one 32 ns clock tick or within the spread of the runs.
  The three HARQ counter increments and the test for a due snapshot are not visible.
- **Subscribed, scheduler.** A lower layers snapshot of 32 UEs costs **0.67 µs** on the slot that writes it (+4.2 % of
  that slot). On the 10 ms grid it is written in one slot out of 20 and the median and the 99th percentile of the slot
  time do not move.
- **Subscribed, DU high.** The median is 0.35 to 0.42 µs higher with ranges that overlap those of the base. The 99th
  percentile is 3.6 µs (grid of 20 slots) and 8.1 µs (every slot) higher on the four pinned cores. In a second series on
  eight cores (7 runs, load average 10) the difference is not there: p99 91.6 µs and 91.8 µs with LLC against 98.0 µs
  for the base, p50 71.1 to 71.2 µs against 71.6 µs. The benchmark runs its slots back to back, about seven times faster
  than real time, so the worker of the core, which expects a snapshot every 10 ms of slot time, polls at its short
  interval throughout and competes with the DU threads for the four cores, together with the seam drain worker. I take
  the p99 difference for that contention and not for work on the radio threads; **it was not isolated further**, and a
  run with real-time slots on an exclusive host would settle it.
- **End to end on a real DU** (`odu` with the dummy RU, one test-mode UE, 100 reports of 10 ms, shared host, no
  real-time priority; `e3_llc_e2e_test.py`): from the start of the scheduler's decision of the slot of a report to its
  receipt by a Python dApp over SCTP, p50 0.77 ms, p99 1.29 ms; no report missing. The E3 agent drains its subscriptions
  every millisecond, which bounds this.

### Cost of the SRS copy

`srs_estimator_benchmark` (`-c off|unarmed|armed|copy`) times the SRS task of the uplink processor: the estimate, then
nothing (the tree before the seam), the hook of the unarmed seam, or the hook of the armed seam with its copy; `copy`
times the copy alone. A consumer gives the slots back between repetitions, outside the measurement. GH200, Release
build, the benchmark pinned to one core of a shared host (load average 90 to 140, other builds running), 7 rounds
interleaved with the binary of the base, median of the 50th percentiles [lowest..highest round], in microseconds. C_SRS
63 (272 PRBs), 4 transmit ports, comb 4.

| SRS task                                      | 4 Rx, 1 symbol (52.8 kB copied) | 4 Rx, 4 symbols (211 kB copied) |
| --------------------------------------------- | ------------------------------- | ------------------------------- |
| Base binary                                   | not run                         | 542.2 [433.2..564.6]            |
| Off                                           | 136.3 [135.8..137.2]            | 527.9 [458.8..577.3]            |
| Unarmed hook                                  | 136.5 [136.0..137.3]            | 537.3 [456.0..572.9]            |
| Armed: hook and copy                          | 137.6 [137.3..138.7]            | 541.4 [463.2..567.4]            |
| Copy alone, host grid                         | 1.1 [1.1..1.2]                  | 3.8 [3.7..4.0]                  |
| Copy alone, CUDA-visible grid (pinned mirror) | 1.3 [1.3..1.3]                  | 5.4 [5.2..5.8]                  |

- **Unarmed: not measurable** (the hook is one relaxed load and a branch, 0.3 ns in `seam_hook_benchmark`). The 4-symbol
  column is within the noise of the shared host for every variant.
- **Armed: the copy**, 1.1 µs per reception of 4 antennas and 1 wideband symbol on a host grid and 1.3 µs from the
  pinned mirror of a CUDA-visible grid, 3.8 and 5.4 µs for 4 symbols; it runs on the SRS executor after the report, not
  on the slot thread. The estimate of the CUDA SRS estimator does not change: the copy reads the host path, never the
  device. The CUDA estimator itself was not benchmarked (the GPU of the host was shared).
- **Worker of the core** (`llc_srs_copy_test`, same host): building the element and encoding the message takes 120 µs
  for 4 antennas, 1 symbol and 273 PRBs with BFP 9, 135 µs at 16 bits, and 290 µs for 4 antennas, 4 symbols and 160 PRBs
  with BFP 9: about 8000 receptions of the first size per second on one worker.

Sizes: `e2sm_llc_asn1` 66 KiB of code, `ocudu_llc_service` 74 KiB, the E3 adapter 17 KiB. The ring of lower layers
snapshots (4 × about 70 KiB per cell) is allocated when the first subscription arrives.

## Configuration

```yaml
e2:
  enable_du_e2: true
  e2sm_llc_enabled: true # RAN function 5 of the DU E2 agent; default false

dapp:
  e3ap_sctp:
    port: 36423
    llc: true # RAN function 13 of the E3 agent; default true
```

Either switch makes the application create the slot control plane of the DU scheduler, the seam drain worker and the
core, and hand the core to the agents that are enabled. A DU without a source (no slot control plane) does not announce
the function, whatever the switch says. While nobody is subscribed the scheduler writes no lower layers snapshot and no
seam is armed.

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

Over E2, an xApp subscribes to RAN function 5 with an `E2SM-LLC-EventTrigger` and an `E2SM-LLC-ActionDefinition` and
decodes the RIC Indication header and message with any codec of the O-RAN module. The octets are the ones the Python
client reads (`llc.decode_e2sm_indication(header, message)`).

## Tests

| Test (ctest name or label)                                                                            | What it shows                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| ----------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `e2sm_llc_asn1_test`                                                                                  | the codec against asn1c and asn1tools, bounds, truncations, inverted bits, unknown extensions, the E3 containers, the control header, both control messages and both outcomes                                                                                                                                                                                                                                                                                                           |
| `scheduler_slot_control_test` (`scheduler_lc_delegation_test.*`), `sched_ue_context_test` (`*deleg*`) | delegation on the scheduler test bench: no DL bytes from exactly the target slot, service again after the release, the validity of each channel or the watchdog, a late target refused with the slot seen, SRBs refused, all or nothing, removal of the UE or of the bearer, no record without a reader                                                                                                                                                                                 |
| `scheduler_slot_control_test` (`scheduler_dl_grant_test.*`, 16 cases)                                 | the grant injector: a grant at exactly its slot with its RBs, MCS and bytes; invalid grants skipped with their cause; occupied RBs; signalling first; the room of a transport block; HARQ retransmission by grant and by the DU after the grace time; release in the middle of a HARQ process; the watchdog kept quiet by grants; late and far sets; the throughput of a bearer under grants equal to that of the scheduler of the DU with the same RBs and MCS; no work without grants |
| `llc_control_test` (16 cases)                                                                         | the control executor over a scripted slot control plane: authority, actuations per starting slot, splitting, target and validity of the envelope, late controls, ownership, rollback, timeout, a controller that goes away, two cells                                                                                                                                                                                                                                                   |
| `scheduler_llc_e2_e3_test` (`scheduler_llc_control_test.*`, `scheduler_llc_grant_test.*`)             | both CONTROL styles over E2 (scripted RIC) and E3 (a dApp on SCTP) on one scheduler: advertisement only with the authority, the same control over both interfaces giving the same actuations and outcome octets, failures with causes, concurrent E2 controls, targets and validities, late controls, ownership between xApp and dApp, disconnect, watchdog, a REPORT-in grants-out loop over E2 for 300 slots, refusals by name, release                                               |
| `scheduler_slot_control_test` (`*lower_layers*`)                                                      | the lower layers snapshot on the scheduler test bench: the grid, the logical channels, the head-of-line age, the HARQ counters equal to the feedback handed to the scheduler                                                                                                                                                                                                                                                                                                            |
| `mac_test`, `rlc_buffer_state_seam_test`                                                              | the records of the two seams                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| `llc_service_test`                                                                                    | the core over a scripted slot control plane: definition, refusals, grid, time to live, HARQ deltas, UE selection, shared streams, splitting, CSI copies, SRS copies (UE filter, unknown C-RNTI, a C-RNTI that changes, a sink that cannot send the copy), UTC                                                                                                                                                                                                                           |
| `llc_srs_copy_test`                                                                                   | the U-plane sections of the SRS copy: `udCompHdr`, the PRBs equal to the compressor of the fronthaul, decompression within the error of the format, the chain from a grid through the PHY copy, the core and the encoding back to the grid, the reference vectors                                                                                                                                                                                                                       |
| `srs_raw_copy_test`                                                                                   | the PHY copy: the PRBs of the SRS for every C_SRS, B_SRS and comb, a host grid copied exactly, the carrier for more than 255 PRBs, a full bulk area, a filtered record, a reused CUDA-visible grid copied at its current slot whether the fronthaul (GPU) or the host wrote it                                                                                                                                                                                                          |
| `seam_bulk_area_test`                                                                                 | the bulk area: generations, bounds, the lease, producers and a consumer on several threads                                                                                                                                                                                                                                                                                                                                                                                              |
| `e2sm_llc_test`                                                                                       | the E2 adapter with the scripted RIC harness, including an SRS copy that fits one E2AP PDU and one that does not                                                                                                                                                                                                                                                                                                                                                                        |
| `ran_function_core_test`                                                                              | the E3 adapter: an SRS copy by reference (header in band, message in the row), a small one in band                                                                                                                                                                                                                                                                                                                                                                                      |
| `scheduler_llc_e2_e3_test`                                                                            | E2 and E3 on one scheduler: the same octets                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `advertised_vs_implemented_test`, `conformance.*`                                                     | advertised = implemented, the feature matrix                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| `dapp_e3ap_python.llc`                                                                                | the Python client, offline and against the loopback agent (synthetic UEs), with SRS copies in band and by reference                                                                                                                                                                                                                                                                                                                                                                     |
| `dapp_dummy_ru_e2e.e3_llc`                                                                            | a real DU with the dummy RU and a test-mode UE                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| `dapp_dummy_ru_e2e.e3_llc_control`                                                                    | the CONTROL services from Python against a real DU with the dummy RU and a test-mode UE on a data radio bearer: delegation, 200 controls of grants from the buffer status, late grants, release; the latency above                                                                                                                                                                                                                                                                      |
| `dapp_e3ap_python.llc` (`python/tests/test_llc.py`)                                                   | the Python builders of both controls against the reference vectors, and the decoder of the outcomes                                                                                                                                                                                                                                                                                                                                                                                     |

```text
ctest -R 'llc|lower_layers|conformance'
ctest -R 'dapp|conformance'
ctest -L 'sched|mac|instrumentation|e2ap|du_high|du_manager|apps'
```

`e3ap_test_server --synthetic-ran 1 --llc 1` serves function 13 without a gNB. Its two UEs are synthetic: their buffers,
ages, HARQ counts and CSI bits are patterns (`tests/unittests/dapp/fixtures/synthetic_slot_cell.h`).

Not run: an xApp on a real near-RT RIC (OSC RIC, FlexRIC) against the E2 function, for reports or controls; a DU with a
core network and a data radio bearer under real traffic. The test-mode UE carries its DL traffic on a data radio bearer
with `pdsch_drb`, which exercises the controls; its data and HARQ feedback are injected at the MAC.

## Not implemented

- Of CONTROL style 2: multi-user spatial multiplexing groups, explicit precoders, CSI-RS precoding bands,
  semi-persistent scheduling, a second transport block, resource allocation type 0 for DCI format 1_0, BWPs other than
  the initial one. Refused by name; see
  [What a Cohere-style dApp can do](#what-a-cohere-style-dapp-can-do-today-and-what-it-still-needs).
- UL grants: E2SM-LLC R005 defines none.
- A notification of the E2 agent when the Near-RT RIC goes away: its channels return by the watchdog.
- Of the SRS copy: forwarding the octets of the fronthaul before decompression when its compression is static (bit exact
  at 16 bits), the FS offset of the fronthaul, frequency hopping of the SRS, setting `service_config::srs_copy` from the
  RU configuration, and a copy on the device for the CUDA path (the copy reads the pinned mirror). The general condition
  evaluator of event trigger style 1.
- DL PDCP buffer status of a DU whose CU-UP runs in another process: E2SM-LLC defines no interface to the CU-UP, and E1
  carries no buffer state.
- MU-MIMO counts.
- The enhancements proposed with Cohere beyond the specification, except periods in slots, which E3 `timeAlignment`
  gives.

## Credits

The service model, its information elements and its ASN.1 module are the work of **O-RAN WG3** (O-RAN ALLIANCE e.V.);
the change history of the specification shows **Cohere Technologies** as its driver. The requirement to serve it over E3
to dApps, the choice of what to serve first (buffers, HARQ, CSI, time-stamped slots) and the external per-slot scheduler
that the CONTROL services serve are Cohere's (deck "O-RAN dApps / Cohere USM & E2SM-LLC", 2026-11-16). The E3
application protocol and its RAN-function model follow **Northeastern University**'s libe3 and the OAI dApp framework;
the seam mechanism follows **Microsoft**'s Janus, and the slot-targeted controls with their applied slot follow its
slot-matched SET. The codec, the core, the adapters, the injector and the tests are DeepSig / OCUDU work.
