<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E2SM-CCC: the cell configuration REPORT and CONTROL services of the DU

E2SM-CCC is the **O-RAN WG3** service model "Cell Configuration and Control" (O-RAN.WG3.TS.E2SM-CCC-R005-v08.00, JSON
encoded, RAN function 4 `ORAN-E2SM-CCC` of the DU E2 agent). OCUDU serves at the DU:

- **REPORT style 1, Node-Level Configuration** (action definition format 1, indication header format 1, indication
  message format 1) of `O-GNBDUFunction`, upon event trigger style 1 (format 1, node-level change) and style 2 (format
  3, periodic).
- **REPORT style 2, Cell-Level Configuration** (clause 7.4.3, action definition format 2, indication header format 1,
  indication message format 2), upon two event trigger styles:
  - **style 1, upon change** (clause 7.3.2, event trigger definition format 2): the ratios of `O-RRMPolicyRatio`,
    reported when the limits that the scheduler has in force change, whichever interface changed them; the state of
    `O-NRCellDU` (`operationalState`, `administrativeState`, `cellState`), reported when the DU manager changes a cell,
    whichever path asked for it (the gNB-CU, the operator, CONTROL);
  - **style 2, periodic** (clause 7.3.3, event trigger definition format 3): every attribute that the DU fills of
    `O-NRCellDU`, `O-BWP` and `O-RRMPolicyRatio`, at every period of 10 ms to one hour.
- **CONTROL style 2, Cell Configuration and Control** (clause 7.6) of `O-RRMPolicyRatio`, through the slice policy core
  that E2SM-RC, the E3 function E3SM-RC and the operator command share, and of `O-NRCellDU.administrativeState`: the DU
  locks, shuts down and unlocks its cells
  ([CONTROL of the administrative state](#control-of-the-administrative-state-of-a-cell)).

CONTROL style 1 (no node-level attribute is written at run time), INSERT, POLICY and QUERY are not served. The rows of
`schemas/conformance/features.yaml` (spec `e2sm_ccc`) state each item, its test and what is missing;
`docs/conformance.md` renders them.

The periodic service and the cell-level structures come from the upstream merge request ocudu!2153 (Angelo Feraudo,
Pietro Brach del Prever, Northeastern University); the admission of a decodable action definition from ocudu!2103
(Rafael Lawisch). This tree joins them to its own REPORT upon change and CONTROL as below.

## Event trigger styles

A style of the RAN function definition names one format. Event trigger style 1 is the change of a configuration, stated
in format 1 for the node-level structures and in format 2 for the cell-level ones, and style 2 is the periodic trigger
of format 3, as ocudu!2153 reads clauses 7.3.2 and 7.3.3. The REPORT upon change of this tree used to announce format 2
under style 2; it announces it under style 1 since the two services were joined, so the definition does not give style 2
two formats.

| Attribute                                                                                                                                                                                  | Event trigger styles announced | REPORT style upon           | CONTROL style 2            |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ | ------------------------------ | --------------------------- | -------------------------- |
| `O-GNBDUFunction` (node level): `gNBDUId`, `gNBDUName`, `gNBId`, `gNBIdLength`                                                                                                             | 1 (format 1), 2 (format 3)     | style 1 upon styles 1 and 2 | no                         |
| `O-RRMPolicyRatio`: `rRMPolicyMaxRatio`, `rRMPolicyMinRatio`, `rRMPolicyDedicatedRatio`                                                                                                    | 1 (format 2), 2 (format 3)     | style 2 upon styles 1 and 2 | yes                        |
| `O-RRMPolicyRatio`: `resourceType`, `rRMPolicyMemberList`                                                                                                                                  | 2 (format 3)                   | style 2                     | yes                        |
| `O-NRCellDU`: `operationalState`, `administrativeState`, `cellState`                                                                                                                       | 1 (format 2), 2 (format 3)     | style 2 upon styles 1 and 2 | `administrativeState` only |
| `O-NRCellDU`: `cellLocalId`, `pLMNInfoList`, `nRPCI`, `nRTAC`, `arfcnDL`, `arfcnUL`, `bSChannelBwDL`, `ssbFrequency`, `ssbPeriodicity`, `ssbSubCarrierSpacing`, `bSChannelBwUL`, `bWPList` | 2 (format 3)                   | style 2                     | no                         |
| `O-BWP`: `bwpContext`, `isInitialBwp`, `subCarrierSpacing`, `startRB`, `numberOfRBs`                                                                                                       | 2 (format 3)                   | style 2                     | no                         |

Event trigger style 1 is announced for the attributes that change while the DU runs. The configuration of a cell (PCI,
carrier, BWPs, slices) changes only with a restart of the DU: announcing style 1 for those attributes would grow the
definition by about 5 kB per cell for changes that do not happen, and an event trigger that names them is refused. An
action of a subscription upon change may still ask for any attribute that the DU fills: with the report type `all` every
attribute that it names is reported with the change, with `change` those that changed. A trigger that names the state of
`O-NRCellDU` reports with it the `O-BWP` instances that the action asks for when a cell is added (`addition`) or removed
(`deletion`).

Style 1 of `O-RRMPolicyRatio` is announced only when the slice policy core reports its changes; style 1 of the other
structures, style 2 and the CONTROL of `administrativeState` only when the DU has the configuration provider (the O-DU
high creates it when `e2.e2sm_ccc_enabled` is set). With `e2.e2sm_ccc_cell_structures: false` only the
`O-RRMPolicyRatio` rows apply ([configuration](#configuration)). The advertised-versus-implemented test compares the
definition with the matrix in both directions, styles, formats and the CONTROL of each attribute
(`e2sm_ccc.control.<structure>.<attribute>`) included.

**Admission.** The packer reads the event trigger definition; format 3 goes to the periodic service and formats 1 and 2
to the service upon change. A periodic action must ask for REPORT style 2 with action definition format 2, for cells of
the DU, structures and attributes that it fills (names compared regardless of case, since the tables and the JSON schema
of the specification spell some differently), with the report type `all`; REPORT style 1 asks for `O-GNBDUFunction` with
action definition format 1. A `listOfAttributes` of an event trigger, of an action definition or of a query structure
that is empty, or absent, names every attribute of its structure: the OpenAPI schema of the specification sets no
`minItems` on it, and the bounds 1..64 of the ASN.1 form do not apply to the JSON encoding. The generator of
`lib/asn1/e2sm_ccc/e2sm_ccc.cpp` is not in the tree: the 0..64 bounds of these four lists are a manual override that the
header of the file records and that `asn1_e2sm_ccc_test.an_empty_list_of_attributes_is_read_and_written_as_absent` pins.
A period under 10 ms or above one hour is refused: the specification allows up to 2^32-1 ms, and the E2 agent reports at
most once an hour, so a longer period would be served at another period than the one asked for. An event trigger of
format 1 (node level) goes with REPORT style 1 and one of format 2 (cell level) with REPORT style 2; a trigger and an
action of different levels are refused.

## One source for O-RRMPolicyRatio

The ratios that a RIC reads must be writable back unchanged, and must be those that the scheduler has in force. Two
sources exist:

- the parameters that the DU manager notifies (ocudu!2153): the stored configuration of the cells, rewritten when a
  control without validity is applied;
- the slice policy core of this tree: the limits in force, which also changes with a control that has a validity (an
  override that the scheduler ends by itself) and states the ratios that the request carried.

The periodic service and the service upon change both take `O-RRMPolicyRatio` from the slice policy core
(`e2sm_ccc_du_cfg_provider_impl::get_core_rrm_policy_ratios()`). The provider keeps the limits in force per cell and
member: the configured ones at creation, then each change that the core reports to its listener. Before each periodic
report it polls the core (non-blocking), so the expiry of an override is seen without another subscriber. The ratios are
those of the request that set the limits (33 % of 51 PRBs reads back as 33 %, not as 32 %, which gives the same 16 RBs),
or for configured limits the smallest ratio whose RBs are theirs, which gives the same RBs back for every limit that a
ratio gives. The provider states a cell that the core does not control with the same conversion. Limitation: the DU
converts a ratio as `(1.0 * ratio / 100) * nof_prbs` truncated, so some limits are given by no ratio and read as the
nearest: with more than 100 PRBs, 4 RBs of 273 PRBs read as 2 %, which gives 5 RBs; and with 100 PRBs the floating-point
conversion gives 28 RBs for 29 % and 57 RBs for 58 %, so 29 and 58 RBs read as 29 % and 58 % and write back as 28 and 57
RBs (`e2sm_ccc_change_report_test.a_configured_limit_reads_as_a_ratio_that_writes_back_the_same_rbs`). The resource type
is `PRB_DL`, which CONTROL style 2 takes back. The DU parameters remain the source of `O-NRCellDU` and `O-BWP`, and of
`O-RRMPolicyRatio` of a cell that the core does not control.

`scheduler_slice_policy_test.e2sm_ccc_periodic_report_states_the_limits_in_force_and_writes_back_unchanged` sets an
override over E3, reads it in the periodic report while the stored configuration differs, sees its expiry, sets 33 % and
67 % over E2SM-CCC (not whole numbers of RBs), reads them back as written and writes the reported structure back without
changing the limits of the scheduler.

## Changes of the cell-level and node-level structures

The DU manager notifies the parameters of its cells after every change of a cell: its start and stop (by the gNB-CU, the
operator or CONTROL), its shutdown, a reconfiguration. The configuration provider rebuilds `O-GNBDUFunction`,
`O-NRCellDU` and `O-BWP` from them in the E2 execution context and, only when a subscription upon change exists,
compares them with the previous ones: an instance that appears is an `addition`, one that disappears a `deletion`, one
whose attributes differ a `modification` with its old values. The service of each action upon change receives the
changes in the E2 execution context and sends one RIC Indication per notification that its trigger names (indication
header format 1, reason `uponChange`, the UTC of the notification). Without a subscription a notification costs the copy
of the parameters and nothing else.

`administrativeState` is the state that CONTROL gave the cell; without one it follows the operating state of the cell
(`UNLOCKED` when active, `SHUTTINGDOWN` while it drains, `LOCKED` when stopped), as before.

**RIC Service Update.** When the cells that the provider holds change after the E2 Setup (a cell added or removed, or
the first notification after a setup that named no cell), the function asks the E2 agent for a RIC Service Update. The
packer counts each change of the packed definition as a new revision of the RAN function, which the update carries. A
change of state of a cell does not change the definition. The update is asked for before the REPORTs of the same change
are sent, so that a RIC knows a new cell from the definition before it receives its report
(`e2sm_ccc_change_report_test.a_new_cell_asks_for_the_ric_service_update_before_its_report_is_sent`). The E2 agent
schedules the update on its procedures: it leaves at once when no other procedure runs, and after the running one
otherwise, in which case the REPORT may still go first. The REPORT does not wait for the RIC to acknowledge the update.

**Shutdown.** A notification waits for the E2 executor in a task that holds a shared link to the provider. The
destructor of the provider clears the link under its mutex: a task that runs later finds no provider and does nothing,
and the destructor waits only for a task that is running, never for the queue of the E2 executor, which may not run
again at shutdown
(`e2sm_ccc_change_report_test.the_provider_is_destroyed_without_waiting_for_a_notification_that_never_runs`).

## CONTROL of the administrative state of a cell

`O-NRCellDU.administrativeState` is written with CONTROL style 2 (control message format 2, control outcome format 2).
The DU manager applies it in order with its other procedures of the cells (`du_cell_admin_state_procedure`):

| Requested      | Cell running                                                                              | Cell shutting down     | Cell stopped                                   |
| -------------- | ----------------------------------------------------------------------------------------- | ---------------------- | ---------------------------------------------- |
| `LOCKED`       | bar, release the UEs (F1AP UE Context Release Request, forced removal after 500 ms), stop | same                   | nothing                                        |
| `SHUTTINGDOWN` | bar, admit no new UE; locked once its last UE is gone                                     | nothing                | refused, `IncompatibleState`                   |
| `UNLOCKED`     | nothing                                                                                   | unbar, admit UEs again | start (configured `cellBarred` restored first) |

A cell that shuts down is checked every 100 ms ([Implementation-defined]); the gNB-CU releases its UEs as it decides,
and the DU locks the cell once none is left. The MAC stops and starts a cell at a slot boundary. Each change of service
state is stated to the gNB-CU in a gNB-DU Configuration Update (Cells Status List, TS 38.473, clause 9.3.1.68: out of
service when locked, in service with "switching off ongoing" while shutting down, in service when unlocked). The REPORT
upon change states the new state of the cell.

The outcome lists each structure as accepted, with its current values and the UTC at which the DU manager answered, or
failed with a cause: `NotAvailable` for a cell that the DU does not have, `IncompatibleState` for shutting down a locked
cell, `NotSupported` for an attribute other than `administrativeState` with a value other than its current one (a RIC
that writes back a reported structure with a new state is accepted), `SemanticError` for an `O-NRCellDU` that writes
nothing. A structure that CONTROL does not write (`O-BWP`, and every structure other than `O-RRMPolicyRatio` and
`O-NRCellDU`) is failed with `NotSupported`; the definition announces CONTROL for the six attributes that are written
and for no other. A request is acknowledged when every structure is accepted, otherwise it fails with
`control-failed-to-execute` (`action-not-supported` when no structure was written) and the outcome states which
structures were applied.

The controls of E2SM-CCC run in one ordered lane of the agent, beside its other procedures: a lock that waits for the
release of the UEs does not hold up the subscriptions and the other functions.

**Transmit power.** E2SM-CCC v08.00 has no writable attribute of the transmit power of a cell: `O-NRCellDU` names none,
and `O-RUInfo` states the gains of the O-RU as capabilities. The gain of an SDR radio unit is set through the RU
controller of the application, outside the O-DU high. No CONTROL of the power is announced, and a structure that would
carry it is refused with `NotSupported`.

**O-BWP.** The initial BWPs are broadcast in SIB1 and configured in every UE: the DU changes no BWP of a running cell,
so `O-BWP` is not written.

**Timing.** `du_cell_admin_state_test.bench_lock_and_unlock_of_a_cell` locks and unlocks a cell 20 times with the test
doubles of the MAC and the F1AP and prints `CELL_ADMIN_BENCH`: a lock without UEs takes 70 ms of timers (the bar
settling window of two SSB periods and the grant flush of 50 ms of the cell stop procedure) and about 6 us of CPU time
of the DU manager (median, release build); an unlock takes no timer and about 2 us. With UEs, a lock waits up to 500 ms
for the gNB-CU to release them.

## Real time

The DU manager notifies the cell parameters from its own executor after a change of a cell; the provider copies them to
the E2 executor, where the changes are found and the JSON of the reports is encoded. A lock or an unlock runs in the DU
manager and stops or starts the cell through the MAC, at a slot boundary; nothing of CONTROL or of the REPORT upon
change runs on the slot path of the scheduler or of the PHY, with or without a subscription. The slice policy core calls
the listener of the provider from the thread that polls it (the E2 executor or another control path), never from the
scheduler; the provider takes a mutex of its own for the limits. Nothing runs on the slot path of the scheduler.

## Robustness of the decoders

Every JSON message that a RIC sends (control header, control message, event trigger definitions of format 2 and 3,
action definition) is read by the table-driven OpenAPI codec (`lib/asn1/asn1_openapi_codec.cpp`), which finds a member
before reading it and checks its type. `e2sm_ccc_decoder_robustness_test` removes each member of sound messages in turn
and replaces each value by a value of every other JSON type, then runs the result through the packer and the services as
the E2 agent does: a missing required member is refused (subscription failure or `control-message-invalid`) and no
variant makes a service access an alternative of a CHOICE that the value does not hold.

## Configuration

| Key (`e2:`)                | Default | Meaning                                                                                                                                                                                                                                                                                                                                                            |
| -------------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `e2sm_ccc_enabled`         | false   | Serve E2SM-CCC (RAN function 4) on the DU                                                                                                                                                                                                                                                                                                                          |
| `e2sm_ccc_cell_structures` | true    | Announce and report `O-GNBDUFunction`, and `O-NRCellDU` and `O-BWP` of every cell, besides `O-RRMPolicyRatio` (ocudu!2153), with the CONTROL of `O-NRCellDU.administrativeState`. False: every cell of the definition lists `O-RRMPolicyRatio` alone, with both event trigger styles and CONTROL style 2; actions and controls on the other structures are refused |

With `e2sm_ccc_cell_structures: false` the O-DU high creates the configuration provider in a mode that holds
`O-RRMPolicyRatio` of the slice policy core alone: the DU manager does not notify it, and no `O-NRCellDU` or `O-BWP` is
built. The periodic trigger of `O-RRMPolicyRatio` and its REPORT upon change are kept. Without a slice policy core that
reports its changes no provider is created, and the definition falls back to CONTROL only. The CLI form is
`--e2sm_ccc_cell_structures` of the `e2` subcommand.

With several RICs the switch combines with the RAN functions offered to each
([multi_ric.md](multi_ric.md#ran-functions-offered-to-each-ric)): `e2.rics[].functions` leaves E2SM-CCC out for a RIC,
and `e2.rics[].e2sm_ccc_cell_structures` sets the switch for one RIC. The provider of the node holds the cell-level
structures when a RIC offered E2SM-CCC takes them; a RIC that does not sees `O-RRMPolicyRatio` alone through a view of
the provider, with the definition, the admission and the reports of a node without the structures. A change of the cells
sends a RIC Service Update to every RIC offered E2SM-CCC.

## Schema validation

`e2sm_ccc_schema_validation_test` validates every message that the DU sends (the RAN Function Definition in each mode,
the indication headers and messages of REPORT styles 1 and 2 upon change and periodically, a control outcome with
accepted and failed structures) against the OpenAPI schema of O-RAN WG3, `schemas/e2/e2sm-ccc/o-ran-wg3-e2sm-ccc.json`
(tag `r005-v08.00`, the schema that the E2 compliance suite of the SDK uses). The check is stricter than the schema on
one point: an object holds no property that its schema does not name. The `oneOf` of the RAN Configuration Structures
names no discriminator, so it is taken as satisfied by any alternative.

## The size of the E2 Setup Request

The per-cell definition lists every structure and attribute of every cell with its styles, so it grows with the cells,
by about 16.4 kB per cell. `advertised_vs_implemented_test.du_e2_setup_request_size_for_one_to_four_cells` prints the
size of the E2 Setup Request of a DU with E2SM-KPM, E2SM-RC, E2SM-CCC, E2SM-LLC and E2SM-DAPP (no dApp), cells of 273
PRBs, aligned PER, with an empty F1 node component configuration (lines `E2_SETUP_SIZE`, measured on 2026-11-20):

| Cells | `e2sm_ccc_cell_structures: true` (default) | `false`  | Before ocudu!2153 (no periodic trigger) | Without E2SM-CCC |
| ----- | ------------------------------------------ | -------- | --------------------------------------- | ---------------- |
| 1     | 22 647 B                                   | 8 091 B  | 6 759 B                                 | 3 140 B          |
| 2     | 39 013 B                                   | 12 763 B | 10 099 B                                | 3 140 B          |
| 3     | 55 379 B                                   | 17 437 B | 13 439 B                                | 3 140 B          |
| 4     | **71 745 B, over 65 535**                  | 22 111 B | 16 781 B                                | 3 140 B          |

A DU in operation adds the F1 Setup Request and Response of its node component configuration, about 2 kB. In the second
interoperability round a DU of one 106-PRB cell sent 10 051 B with E2SM-KPM, E2SM-RC, E2SM-CCC (cell structures off),
E2SM-LLC and E2SM-DAPP, and 9 435 B with E2SM-KPM, E2SM-RC and E2SM-CCC only.

With the cell structures, the node-level `O-GNBDUFunction` (REPORT style 1) adds about 2.8 kB once, and the upon change
triggers of the state of `O-NRCellDU` and the CONTROL of `administrativeState` about 0.7 kB per cell (18 690, 34 380, 50
068 and 65 756 bytes before them).

The SCTP gateways take a PDU of up to 65535 bytes, 9100 with DTLS
([the SCTP limit](e2ap_procedures.md#maximum-pdu-length-of-the-sctp-associations)). The agent checks the E2 Setup
Request and the RIC Service Update against the limit of its connection before it sends them: a longer request is not
sent, an error names its length, the limit and the remedy, and the E2 Setup fails visibly. A request longer than 8192
bytes is sent with a warning: the E2 termination of the O-RAN SC Near-RT RIC up to release 6.0.8 reads a message into 8
KiB, which a DU in operation exceeds in every configuration that includes E2SM-CCC, even of one cell with the cell
structures off (10 051 B and 9 435 B above). Against such a RIC, disable E2SM-CCC (`e2.e2sm_ccc_enabled: false`). The
master branch of that E2 termination reads 128 KiB but does not decode the per-cell definition (24.6 kB for one cell in
operation, observed in interoperability testing): against it, keep `e2.e2sm_ccc_cell_structures: false`.
`advertised_vs_implemented_test.du_e2_setup_request_over_the_sctp_limit_is_not_sent` checks the refusal with six cells
over SCTP and with one and three cells over DTLS.
