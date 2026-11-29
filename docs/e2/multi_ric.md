<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# Several Near-RT RICs

An E2 node (DU, CU-CP, CU-UP) connects to as many Near-RT RICs as `e2.rics` lists. E2AP allows it: the E2 Setup names
the node and the RIC, and every other procedure belongs to the TNL association it arrives on. Each RIC has its own
agent:

| Per RIC                              | What it is                                                                                                                                                                 |
| ------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| TNL association                      | its own SCTP client and E2 transmit queue (`lib/e2/gateways/e2_tx_queue`), reconnection and backpressure                                                                   |
| E2 Setup                             | the RAN functions offered to it (`functions`, by default every enabled one) and the node component configurations, each RIC accepting its own subset                       |
| Subscriptions                        | a subscription manager of its own: RIC request identifiers of two RICs never meet; Reset, E2 Removal and the loss of the association of one RIC end only its subscriptions |
| Role                                 | the identity of the RIC (its `ric_name` with DTLS, its first address otherwise) resolved against `e2.security` on its own                                                  |
| Audit and counters                   | audit records name the RIC (`ric<i> <identity> role=<role>`); the counters of its controls and subscriptions carry its index (below)                                       |
| Associations of E2 Connection Update | its own (below)                                                                                                                                                            |
| Bulk plane session                   | its own token, connection and regions ([e2_bulk_by_reference.md](e2_bulk_by_reference.md))                                                                                 |
| Logger                               | `E2-DU` for the first RIC, `E2-DU#1`, `E2-DU#2`, ... for the others, at the level of `E2-DU`                                                                               |

What the agents share: the RAN function cores (KPM, the LLC core, the REPORT core of E2SM-RC, the slice policy core of
E2SM-RC and E2SM-CCC, the cores that the E3 agent also serves), the node component configurations and the E3 side of
E2SM-DAPP. A core makes a report once and hands it to the sink of every subscription, whichever RIC or dApp holds it:
the reports fan out from the core, not from the agents. Nothing of this runs on a radio thread, and nothing per slot
depends on the number of RICs.

## Configuration

```yaml
e2:
  enable_du_e2: true
  e2sm_kpm_enabled: true
  e2sm_llc_enabled: true
  e2sm_llc_control_enabled: true
  rics:
    - { addrs: [192.0.2.10], port: 36421 } # RIC 0
    - { addrs: [192.0.2.11], port: 36421, ric_name: ric-b } # RIC 1
  security:
    roles:
      - { name: scheduler, functions: [{ ran_function_name: ORAN-E2SM-LLC, all_telemetry: true, all_controls: true }] }
      - {
          name: observer,
          functions:
            [
              { ran_function_name: ORAN-E2SM-KPM, all_telemetry: true },
              { ran_function_name: ORAN-E2SM-LLC, all_telemetry: true },
            ],
        }
    bindings:
      - { role: scheduler, interface: e2, address: 192.0.2.10 }
      - { role: observer, interface: e2, address: 192.0.2.11 }
```

| Key (`e2.rics[]`)               | Default                            | Meaning                                                                                              |
| ------------------------------- | ---------------------------------- | ---------------------------------------------------------------------------------------------------- |
| `addrs`                         | (required)                         | Addresses of the RIC; several are SCTP multi-homing of that RIC                                      |
| `port`                          | 36421                              | Port of the RIC                                                                                      |
| `bind_addrs`                    | `e2.bind_addrs`                    | Local addresses of the association                                                                   |
| `ric_name`                      | empty                              | With `e2.dtls`: the name that the certificate of this RIC must carry, and its identity for the roles |
| `functions`                     | `e2.functions`                     | RAN functions offered to this RIC (below)                                                            |
| `e2sm_ccc_cell_structures`      | `e2.e2sm_ccc_cell_structures`      | Whether E2SM-CCC offers O-NRCellDU, O-BWP and O-GNBDUFunction to this RIC, or O-RRMPolicyRatio alone |
| `e2sm_kpm_advertise_bin_ranges` | `e2.e2sm_kpm_advertise_bin_ranges` | Whether the E2SM-KPM definition states the bins of its distributions to this RIC                     |

Without `rics`, the node connects to the one RIC of `e2.addrs` and `e2.port`, as before. With `rics`, those two and
`e2.dtls.ric_name` are not used; the certificate, key and CA of `e2.dtls`, the roles and bindings of `e2.security`, the
E2 service models and the transmit bounds (`tx_*`) apply to every RIC. The index of a RIC is its position in the list.

## RAN functions offered to each RIC

A service model is served when its `e2.e2sm_*_enabled` key enables it; `functions` then chooses, for each RIC, which of
the served RAN functions the node offers to it. `e2.functions` is the list of the one RIC of `e2.addrs`, and of every
RIC of `e2.rics` that has no list of its own; without any list a RIC is offered every served function. A token names a
function by its key (`kpm`, `rc`, `ccc`, `llc`, `dapp`), by its E2SM short name (`ORAN-E2SM-KPM`, case ignored) or by
its RAN function ID (`2`, or the ID of a RAN function core). A token that names none of these is a configuration error;
a token of a function that the node does not serve offers nothing.

```yaml
e2:
  enable_du_e2: true
  e2sm_kpm_enabled: true
  e2sm_rc_enabled: true
  e2sm_ccc_enabled: true
  e2sm_llc_enabled: true
  e2sm_dapp_enabled: true
  rics:
    - { addrs: [192.0.2.10], port: 36421 } # every function
    - { addrs: [192.0.2.11], port: 36421, functions: [kpm, rc], e2sm_kpm_advertise_bin_ranges: false } # FlexRIC
    - { addrs: [192.0.2.12], port: 36421, functions: [kpm, rc, ccc], e2sm_ccc_cell_structures: false } # O-RAN SC RIC 6.0.8
```

| Key (`e2:`)                     | Default                      | Meaning                                                                                                                                                                                            |
| ------------------------------- | ---------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `functions`                     | empty: every served function | RAN functions offered to the RIC of `addrs`, and to every RIC of `rics` without its own list. CLI: `--functions kpm --functions rc`                                                                |
| `e2sm_kpm_advertise_bin_ranges` | true                         | Whether the E2SM-KPM RAN Function Definition states `binRangeDef` of the distributions; false for FlexRIC, whose KPM decoder asserts on it. `rics[].e2sm_kpm_advertise_bin_ranges` sets it per RIC |
| `e2sm_ccc_cell_structures`      | true                         | [e2sm_ccc.md](e2sm_ccc.md#configuration); `rics[].e2sm_ccc_cell_structures` sets it per RIC                                                                                                        |

To a RIC, a function that it is not offered does not exist:

| Procedure                     | What the RIC sees                                                                                                                                                                                       |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| E2 Setup                      | The function is not in RAN Functions Added                                                                                                                                                              |
| RIC Service Update            | A change of the definition of the function (E2SM-CCC cells, E2SM-DAPP dApps) is sent only to the RICs offered it: the agent of another RIC has no module of the function and no receiver of its changes |
| RIC Service Query             | The answer adds and modifies the offered functions only; a function that the RIC lists and is not offered to it is deleted                                                                              |
| RIC Subscription, RIC Control | Refused: RIC SUBSCRIPTION FAILURE and RIC CONTROL FAILURE with cause ricRequest `ran-function-id-invalid`                                                                                               |
| Roles (`e2.security`)         | Resolved against the functions offered to the RIC                                                                                                                                                       |

The cores of the functions are still those of the node: a function offered to one RIC and not to another reports once,
to the subscribers of the first. Nothing of this is on a radio thread: the agent of each RIC is made with its functions
when the node starts.

Why per RIC. Near-RT RICs differ in what they read: FlexRIC asserts at E2 Setup on a function it has no plugin for
(E2SM-LLC, ID 5, and E2SM-DAPP, ID 255) and on `binRangeDef` in the E2SM-KPM definition, and the E2 termination of the
O-RAN SC RIC 6.0.8 reads at most 8 KiB per message, which the E2SM-CCC definition of one cell with its cell-level
structures exceeds ([e2ap_procedures.md](e2ap_procedures.md)). A node that serves a full RIC and such a RIC at once
offers each what it reads.

**E2SM-CCC cell-level structures per RIC.** The configuration provider of the node holds O-NRCellDU, O-BWP and
O-GNBDUFunction when any RIC offered E2SM-CCC takes them. A RIC with `e2sm_ccc_cell_structures: false` then sees the
provider through a view of O-RRMPolicyRatio alone: its definition, its admission and its reports are those of a node
without the structures. Each RIC offered E2SM-CCC has its own receiver of the changes of the cells of the provider, so a
change of the cells sends a RIC Service Update to each of them.

**E2SM-KPM bins per RIC.** With `e2sm_kpm_advertise_bin_ranges: false` the agent of the RIC announces the definition of
the KPM core with every `binRangeDef` left out; the rest is the same, and so is the revision. The RIC still subscribes
to a distribution (`RRU.PrbTotDlDist`, `DRB.PdcpSduDelayDlDist`) by its `distBinX` labels, which the node admits in its
own bins ([kpm_measurement_audit.md](kpm_measurement_audit.md)).

## Arbitration of the controls of several RICs

Two RICs, or a RIC and a dApp, may control the same resource. The node does not arbitrate in the agents: every control
reaches the core of its function, which is the one place that orders the controls of every origin, through the slot
mailbox of the scheduler. The agents tell the cores apart by origin: E2 controls carry the index of their RIC
(`control_origin::peer`, and the LLC controller `1 + index`); E3 controls carry their dApp. The policy differs by kind
of resource, and the outcomes and the audit name the other party in both.

| Resource                                                                                                         | Policy                                                                                                                                                                                                                                                                          | What the loser sees                                                                                                                                                                                                                                                                                                                 |
| ---------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| E2SM-LLC: delegated DL logical channels of a UE, and the per-slot grants on them                                 | **Exclusive ownership.** The controller that delegates a channel holds it until it releases it, its validity ends, the watchdog takes it back, the bearer goes, or its association goes. Another controller neither adds nor releases it, and its grants on it are not executed | RIC CONTROL FAILURE, cause ricRequest `control-failed-to-execute`; the outcome and the audit text name the holder ("held by another controller, Near-RT RIC 0 of E2"). A grant on a held channel is listed as not executed (cause "other") with the same text                                                                       |
| Slice-level PRB quota (E2SM-RC CONTROL style 2 action 6, E2SM-CCC `O-RRMPolicyRatio`, E3SM-RC, operator command) | **Last writer wins, in slot order.** The slot mailbox applies the requests of every origin in the order of their target slots; the last one applied to an RRM policy member holds it                                                                                            | Nothing is refused. The outcome of the request that replaces limits of another origin lists them (`slice_policy_outcome::overrides`); the RIC Control procedure writes "overrides the limits of SST 1 SD 1 that E2 RIC 0 set at 512.4" to the audit. Every subscriber of E2SM-CCC REPORT style 2, of every RIC, receives the change |
| E2SM-RC CONTROL style 3 (handover, CU-CP)                                                                        | No arbitration: one-shot commands, executed in the order of arrival per RIC                                                                                                                                                                                                     |                                                                                                                                                                                                                                                                                                                                     |
| E2SM-DAPP xApp controls                                                                                          | Relayed to the dApp, which decides                                                                                                                                                                                                                                              |                                                                                                                                                                                                                                                                                                                                     |

Why two policies. A delegated channel is scheduled per slot by its holder: grants of two controllers on one bearer would
race in the scheduler and neither would get the bytes it planned, so the first holder must keep it. The same rule holds
between E2 and E3 (a delegated channel has one controller, [e2sm_llc.md](e2sm_llc.md#authority)) and extends to each
RIC. The slice quota is a configuration value (TS 28.541 `rRMPolicyRatio`) that the operator, the RICs and the dApps all
set; exclusive ownership would let a RIC that crashed freeze a slice, and nothing per slot conflicts: the mailbox orders
the writes and the change reports tell every party what holds.

To make a RIC the only controller of a function, give the others a role without its controls (`e2.security`). That is
the per-RIC authority of the [E2 security model](e2ap_procedures.md#security-of-the-e2-interface): the role of a RIC is
resolved from its identity when its association comes up, and refusals are `misc: om-intervention`.

What the node releases for a RIC: on the loss of its association, on E2 Removal by the RIC and on shutdown, the agent
releases the LLC controller of the RIC at the next slot (`e2sm_interface::on_ric_disconnected()`), instead of waiting
for the watchdog: another RIC or the DU scheduler takes the channels at once.

## Cost of several RICs

`e2_multi_ric_benchmark` (one pinned core, median of one report of the core, through to the packed E2AP PDU of every
RIC):

| Report | 1 RIC   | 2 RICs  | 4 RICs  | Each further RIC |
| ------ | ------- | ------- | ------- | ---------------- |
| 100 B  | 0.86 µs | 1.63 µs | 3.20 µs | 0.78 µs          |
| 8000 B | 1.44 µs | 2.94 µs | 5.98 µs | 1.51 µs          |

Each RIC adds the work of its own subscriber (copy of the report into the byte buffer of its adapter, the RIC
Indication, its encoding); the core collects and encodes the report once. All of it runs on the threads of the cores and
on the E2 executor; no radio thread and no per-slot work grows with the number of RICs.

## Counters and audit

The rows of the RAN function counters (management `inventory`) state the peer of an E2 row as
`ric index × 65536 + RIC Requestor ID` (`ran_functions::e2_counter_peer()`): a node of one RIC shows the RIC Requestor
ID as before. The per-peer counters of the audit log are keyed by the identity of each RIC.

## E2 Connection Update with several associations

A RIC may ask the node to set up further TNL associations to it (E2AP 8.3.6), each for the RIC services, the support
functions or both. The first association, over which the node ran E2 Setup, stays the E2 interface.

| Item                                                                            | What the node does                                                                                                                                                                                                                                                                                                 |
| ------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| To add, an IPv4 or IPv6 endpoint (and port, else that of the first association) | Sets up the association from the local addresses of the first, with the same socket options and security; listed in the E2 connection setup list, or as failed (transport `transport-resource-unavailable`) when it cannot connect, the address is not IP, or the node already has an association to that endpoint |
| To modify                                                                       | Changes the usage of the association to the endpoint; an endpoint that names no added association is the first one. A usage that would leave the RIC services or the support functions without an association is listed as failed                                                                                  |
| To remove                                                                       | Removes the added associations. A request that names the first association, or one the node does not have, is answered with E2 CONNECTION UPDATE FAILURE and changes nothing: the RIC removes the E2 interface with E2 Removal                                                                                     |

Each PDU that the node sends goes over the association whose usage covers its procedure: the association of that usage
alone first, then one of both usages. RIC services are RIC Subscription, Subscription Delete, Subscription Modification
and its Required, Subscription Delete Required, Indication, Control, Query and Subscription Audit; every other procedure
is a support function. A PDU that the RIC sends on any association is served. When an added association is lost, or
removed, the first association takes back the usages that no other covers, and on a loss the node tells the RIC with the
TNL association removal list of an E2 Node Configuration Update (the E2 node endpoint is the first local address that
the node binds; a node that binds none cannot state it and logs a warning). The loss or removal of the first association
takes the others down.

## RIC Subscription Audit

With several RICs, a RIC that reconnects or restarts cannot assume that the node and it agree on its subscriptions. The
node answers RIC SUBSCRIPTION AUDIT REQUEST with the subscriptions that it holds for the RIC that asks:

| List of RIC SUBSCRIPTION AUDIT RESPONSE | Content                                                                                                            |
| --------------------------------------- | ------------------------------------------------------------------------------------------------------------------ |
| Confirmed                               | Subscriptions that the RIC listed and the node holds, with their admitted actions                                  |
| Unknown                                 | Subscriptions that the RIC listed and the node does not hold                                                       |
| Missing                                 | Subscriptions that the node holds and the RIC did not list; left out when the RIC asks for its listed records only |

A subscription waiting for its deletion (Delete Required sent) counts as gone. The audit changes nothing; the RIC
deletes what it does not want. The confirmed list of the response holds at least one item: when the node holds none of
the subscriptions that the RIC listed, it answers RIC SUBSCRIPTION AUDIT FAILURE, cause ricRequest `request-id-unknown`.

## Tests

`e2_multi_ric_test` (two scripted RICs on one scripted core): setup and subscriptions per RIC with the reports of the
core at both; Reset of one RIC; roles per RIC and the audit identity; the RIC index in the controls and the counters;
additions and removals of node components at every RIC; the Subscription Audit; E2 Connection Update (association for
the RIC services, usage coverage, failure to set up, loss and its TNL association removal); the functions offered to
each RIC in its E2 Setup, the refusal of a subscription or control of a function not offered, the RIC Service Update and
the RIC Service Query answer of an offered function only, and the E2SM-KPM bins of each RIC. `e2_ric_offer_test` tests
the tokens and the configuration of the agent of a RIC; `e2sm_ccc_cfg_provider_test`
(`e2sm_ccc_rrm_policy_ratio_view_test`) the view of O-RRMPolicyRatio and the receivers of the changes of the cells of
every RIC; `e2sm_kpm_labels_test` (`without_advertised_bins_a_distribution_is_still_served_by_its_bin_labels`) the KPM
definition without bins; `yaml_roundtrip_du_test` (`functions_and_kpm_bins_are_offered_per_ric`) the configuration keys.
`llc_control_test` (`a_channel_that_one_ric_holds_is_refused_to_another_ric_by_name`) and `scheduler_slice_policy_test`
(`the_last_request_applied_holds_the_slice_and_its_outcome_names_what_it_overrode`,
`an_e2sm_rc_control_that_overrides_another_ric_names_it_for_the_audit`) test the arbitration. The SDK compliance suite
runs a DU of two RICs (`compliance/test_multi_ric_bulk.py`).

## Gaps of E2AP and E2SM for several RICs (to raise with O-RAN WG3)

1. **No arbitration semantics.** E2AP allows several RICs and says nothing of two controls on one resource; a node picks
   a policy. E2AP has no cause for "held by another RIC" (`ricRequest` has no such value): the node uses
   `control-failed-to-execute` and puts the holder in the control outcome text, which E2SM-LLC can only carry as a
   per-grant cause "other". Proposed: a cause `resource-held-by-another-ric` and an optional IE that names the holder.
2. **No notice of an override.** A RIC whose slice limits another RIC replaced learns it only from E2SM-CCC REPORT, if
   it subscribed. Proposed: an optional "superseded" indication per control, or a node-initiated notice.
3. **No authorization cause.** E2AP has no cause for a request that the role of the RIC does not allow:
   `misc: om-intervention` stands in.
4. **Subscription Audit with nothing confirmed.** The confirmed list of RIC SUBSCRIPTION AUDIT RESPONSE is mandatory
   with at least one item, so a node that holds none of the listed subscriptions cannot return the unknown and missing
   lists; it answers with a failure and the RIC loses the missing list. Proposed: make the confirmed list optional.
5. **TNL association removal needs the node endpoint**, which a node that binds no address does not know; proposed
   optional.
