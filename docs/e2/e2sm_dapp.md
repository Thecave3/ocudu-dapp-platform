<!-- SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Open-MPI -->

# E2SM-DAPP: xApps and dApps through the E2 agent

E2SM-DAPP is the E2 service model through which an xApp receives the reports of dApps and sends controls to them. The
path is xApp, Near-RT RIC, E2 agent of the RAN, E3 agent of the RAN, dApp, and back.

**Credit.** E2SM-DAPP, its grammar and its specification are the work of Northeastern University (WINES Lab). It is not
an O-RAN specification. Its reference implementations are flexric (the service model `dapp_sm` in the E2 agent and RIC
library), libe3 (the codec, the specification under `docs/e2sm-dapp/` and the reference test vectors) and
OpenAirInterface (the RAN bridge). OCUDU implements the same grammar and follows libe3's specification. Where OCUDU
departs from flexric and OAI, the table in [The 13 differences](#the-13-differences) says where and why.

| Item                  | Value                                                                                                           |
| --------------------- | --------------------------------------------------------------------------------------------------------------- |
| E2 RAN function ID    | `255`                                                                                                           |
| RAN function revision | `1` at E2 Setup, then one more per RIC Service Update                                                           |
| Short name            | `E2SM-DAPP`                                                                                                     |
| OID                   | `1.3.6.1.4.1.53148.1.1.255.3`                                                                                   |
| Grammar               | `schemas/e2/e2sm_dapp-1.0.0.asn`, module `E2SM-DAPP-IEs`, aligned PER. Unchanged copy of libe3's and flexric's  |
| Report styles         | 1 `DAPP-E3-DATA-REPORT` (one indication per dApp report), 2 `DAPP-E3-SUBSCRIPTION-MAP` (the dApp map on change) |
| Control style         | 1 `DAPP-CONTROL-STYLE-1`                                                                                        |
| Not used              | INSERT, POLICY, QUERY, call process ID, indication sequence number                                              |

## Architecture

```text
 xApp --- Near-RT RIC ---------- E2AP (SCTP) ----------+
                                                        |
        +-----------------------------------------------v----------------------------------+
        | E2 agent (lib/e2)                                                                |
        |   e2ap procedures: E2 Setup, RIC Subscription, RIC Indication, RIC Control,      |
        |                    RIC Service Update                                            |
        |   e2sm_dapp_impl            report styles 1 and 2, subscriber lists, revision    |
        |   e2sm_dapp_control_service control style 1, wait for the answer of the dApp     |
        |   e2sm_dapp_asn1_packer     definition, indication, control, outcome             |
        +-----------------------------------------------+----------------------------------+
                                                        |  e2sm_dapp_e3_bridge (include/ocudu/e2/e2sm/e2sm_dapp.h)
        +-----------------------------------------------v----------------------------------+
        | dapp_e2sm_bridge (apps/services/dapp), no thread of its own                      |
        |   reports:  e3ap_sctp_server::set_dapp_report_handler()                          |
        |   controls: e3ap_sctp_server::submit_xapp_control(requestAck, token)             |
        |   answers:  e3ap_sctp_server::set_xapp_control_response_handler()                |
        |   dApp map: e3_connection_registry::set_change_handler()                         |
        +-----------------------------------------------+----------------------------------+
                                                        |
                                   E3 agent (lib/dapp/e3) --- E3AP --- dApps
```

The E2 agent knows nothing of E3AP. It sees four things, all in `e2sm_dapp_e3_bridge`:

- `on_dapp_report()`: a dApp sent an `E3-DAppReport`;
- `on_dapp_set_changed()`: a dApp connected, left, or changed its E3 subscriptions;
- `get_dapp_subscriptions()`: the dApps with a subscribed E3 RAN function, which is the dApp E3 subscription map;
- `send_xapp_control()`: relay a control as an `E3-XAppControlAction`, and complete with what the dApp answered.

Files:

| Part                                                                                  | Where                                                                                                              |
| ------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------ |
| Information elements and codec                                                        | `include/ocudu/asn1/e2sm/e2sm_dapp.h`, `lib/asn1/e2sm/e2sm_dapp.cpp`                                               |
| Service model                                                                         | `lib/e2/e2sm/e2sm_dapp/`                                                                                           |
| E3 side as the E2 agent sees it, and the relay for agents created before the E3 agent | `include/ocudu/e2/e2sm/e2sm_dapp.h`, `e2sm_dapp_bridge_relay.h`                                                    |
| E3 side on the E3AP endpoint                                                          | `apps/services/dapp/dapp_e2sm_bridge.{h,cpp}`                                                                      |
| RIC Service Update procedure                                                          | `lib/e2/procedures/e2ap_ric_service_update_procedure.{h,cpp}`                                                      |
| Event-driven indications                                                              | `e2sm_indication_sender` and `e2sm_report_service::start_event_driven_reports()` in `include/ocudu/e2/e2sm/e2sm.h` |

### Report up

1. The E3 agent accepts an `E3-DAppReport` and calls the bridge on its own thread.
2. `e2sm_dapp_impl::on_dapp_report()` reads one atomic counter. With no style 1 subscriber it returns. That is the whole
   cost of the hook when no xApp listens.
3. Otherwise it encodes the indication header (format 1) and message (format 1) once, on that thread, and hands the two
   buffers to the E2 executor.
4. On the E2 executor, each style 1 subscriber gets one RIC Indication. The buffers are shared, not copied.

No timer is involved. The report period of the subscription does not apply (`event_driven` in the event trigger
definition), and the periodic indication procedure skips the action.

Header fields: `ran-function-id` and `dapp-id` of the report, the node identity, `timestamp` (realtime clock,
nanoseconds, when the indication is built) and `sequence-id` (the `E3-SequenceID` of the report, absent when the dApp
gave none). Message: `data` is the report payload unchanged and `data-size` its octet count. A report outside 1..32768
octets is dropped and counted.

The node identity is not defined by the grammar. OCUDU sends `node-type` 2 for a gNB and 7 for a gNB-DU, `node-plmn-id`
as the three octets of the 3GPP PLMN-Identity, `node-nb-id` as the gNB identifier and `node-cu-du-id` as the gNB-DU
identifier when it fits 32 bits.

### dApp set changes

The registry of E3 associations calls the bridge when a dApp completes setup, leaves, or changes the set of E3 RAN
functions it is subscribed to. The call runs on the thread of the E3 agent, inside the E3 procedure that made the
change. Nothing polls: in `e2sm_dapp_e3_bridge_test` the RIC Service Update leaves about 50 µs after the dApp sent its
E3 subscription request (median; the bridge compared the map every 100 ms before).

When the map differs from the last one announced:

1. the revision of the RAN function advances;
2. the E2 agent sends a **RIC Service Update** with function 255 under "modified", the new definition and the new
   revision, and waits up to 5 s for the acknowledge. Updates that have not started are merged. A failure or a timeout
   is logged and not repeated; the next change sends the definition in force;
3. each style 2 subscriber gets a RIC Indication with header format 2 and message format 2, which holds the current map.
   The map can be empty.

A change before the RIC accepted the function sends nothing. The E2 Setup of the next connection carries the definition
and revision in force.

A dApp without a subscribed E3 RAN function is not on the map, and its arrival or departure announces nothing.

### Control down

1. The RIC Control Request is decoded. A header or message that does not decode, `data-size` unlike the octet count, a
   dApp or E3 RAN function identifier outside `1..65535`, and a `sequence-id` outside `0..4294967295` end in a RIC
   Control Failure with cause `control-message-invalid`. Nothing is relayed.
2. The control goes to the bridge as `(dapp-id, ran-function-id, sequence-id, data, ack requested, wait)`.
3. The bridge hands it to the E3 agent, which wakes and sends the `E3-XAppControlAction` at once. A control for a dApp
   that no E3 association holds, or for a full queue, is refused in that call.
4. **The xApp asked for the acknowledge** (RIC Control Ack Request "ack", or absent): the action carries `requestAck`,
   and the answer to the RIC waits for the `E3-ControlResponse` of the dApp, at most `control_timeout` (150 ms). **The
   xApp asked for none** ("no ack"): the action carries no `requestAck`, the dApp is not asked for an answer, and the
   control is done once the E3 agent has taken it.
5. The outcome maps to E2AP:

| Outcome of the E3 side | When                                                                       | E2AP answer             | Cause                                  |
| ---------------------- | -------------------------------------------------------------------------- | ----------------------- | -------------------------------------- |
| `applied`              | the dApp answered positively                                               | RIC Control Acknowledge |                                        |
| `relayed`              | "no ack" control, taken by the E3 agent                                    | none                    |                                        |
| `rejected`             | the dApp answered negatively, or E3AP cannot carry the payload             | RIC Control Failure     | ricRequest `control-failed-to-execute` |
| `dapp_not_connected`   | no such dApp, or it left before the control was sent or before it answered | RIC Control Failure     | ricRequest `system-not-ready`          |
| `overloaded`           | the queue of the E3 agent or the table of the bridge is full               | RIC Control Failure     | ricRequest `function-resource-limit`   |
| `timeout`              | no answer within `control_timeout`                                         | RIC Control Failure     | ricRequest `control-timer-expired`     |

Both answers carry the control outcome (format 1): `timestamp` when the outcome is built, the `sequence-id` of the
control, and `e3-control-outcome`: the `controlOutcome` octets of the dApp's `E3-ControlResponse`, unchanged, for a
positive and for a negative answer. The `cause` and `detail` of a negative answer have no field in the grammar; they are
written to the log of the node (`E2SM-DAPP`, info).

A failure is sent whatever the request asked, as E2AP defines. For a "no ack" control that is a failure known when the
control is handed over (no such dApp, full queue); what happens to it afterwards is counted only.

#### Which answer belongs to which control

An `E3-ControlResponse` names its control by `requestId`, the E3-PDU identifier under which the E3 agent sent the
action. The E3 agent keeps, per dApp, the identifiers of the actions that asked for an answer (at most 64; then the
oldest is given up) with a token that the bridge chose, and returns the token with the answer. The `sequence-id` plays
no part in it, so two xApps may use the same one, and a control may have none.

Every control that asked ends in exactly one event of the E3 agent, on its thread:

| Event               | Meaning                                                  | Outcome                 |
| ------------------- | -------------------------------------------------------- | ----------------------- |
| `answered`          | the `E3-ControlResponse` arrived                         | `applied` or `rejected` |
| `not_delivered`     | the dApp was gone when the agent came to send the action | `dapp_not_connected`    |
| `dapp_disconnected` | the association closed before the answer                 | `dapp_not_connected`    |
| `unanswered`        | the dApp owes more than 64 answers; this is the oldest   | `timeout`               |

An answer that names no action in flight (a second answer, a wrong `requestId`, an answer to an action that did not ask)
reaches nobody and is counted (`xapp_control_responses_unmatched`).

#### Exactly one answer to the RIC

Three things can end a control: the answer of the dApp, the timer of the E2 agent, the disconnect of the dApp. The first
one answers the RIC. The others find the control answered:

- the E2 agent holds the wait of a control in one object. The outcome of the E3 side reaches it through the E2 executor
  and only while the object lives; the timer runs on the same executor. Whatever comes second finds no wait and is
  dropped (debug log);
- the bridge holds each control that waits under its token with a deadline (`control_timeout` from the moment the
  control is handed over). An answer after the deadline is not reported as `applied`: it is dropped and counted in
  `late_answers`. So is an answer for a token the bridge no longer holds;
- a control whose deadline passed without any event leaves the table of the bridge when the next control arrives. The
  table holds 128 controls; beyond that a control is refused as `overloaded`.

Counters of the bridge (`dapp_e2sm_bridge::get_metrics()`): `controls_relayed`, `controls_applied`, `controls_rejected`,
`controls_refused`, `controls_lost`, `controls_expired`, `late_answers`, `map_changes`, `controls_pending`.

#### Latency

Measured by `e2sm_dapp_e3_loop_test.control_to_acknowledge_latency_through_the_dapp`: 400 controls from a scripted RIC
on a DU E2 agent to a dApp on a loopback SCTP association that answers at once, Release build, microseconds from the RIC
Control Request entering the E2 agent.

| Step                                                            | min | median | p90 | p99 | max |
| --------------------------------------------------------------- | --- | ------ | --- | --- | --- |
| the dApp has the `E3-XAppControlAction`                         | 14  | 16     | 17  | 21  | 41  |
| the RIC has the RIC Control Acknowledge with the dApp's outcome | 26  | 29     | 31  | 37  | 93  |

Before, the acknowledge left after 4 µs (median) and said only that the control was queued; the dApp had the control
after 13 µs. The answer of the dApp costs one SCTP round trip on the E3 side and nothing else: no step waits for a timer
tick or a polling period. With a dApp built on libe3 (`libe3_interop_dapp`, both grammars) one control takes about 60 µs
from request to acknowledge in the same test binary.

#### What follows from waiting

- A dApp that does not answer an action with `requestAck` (an older dApp that does not know the field) makes every
  control that asks end in `control-timer-expired` after 150 ms, although the dApp received it. An xApp for such a dApp
  sends "no ack".
- An E2 agent runs its RIC control procedures one after the other. A control that waits for its dApp delays the controls
  behind it on that E2 node, at most by the control timeout each.
- An outcome above 8192 octets, or one that the dApp sent in fragments, is left out of the control outcome so that the
  answer fits the E2AP PDU (see [Limits](#limits)). The answer still says what the dApp did.

## The 13 differences

libe3's interoperability page lists how the earlier OCUDU module differed from flexric and OAI (its items 5.12 to 5.24).
The table gives the choice made for each. "Align" follows flexric and OAI. "Keep" stays with what E2AP or robustness
asks for, and is raised upstream.

| #   | Difference                                                                                          | Chosen                                                                                 | Why                                                                                                                                                          |
| --- | --------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| 1   | RAN function revision 0 in E2 Setup, flexric sends 1                                                | **Align**: revision 1                                                                  | The revision of the service model was ignored by a helper shared by all service models. The helper now asks each service model                               |
| 2   | No dApp E3 subscription map in the definition                                                       | **Align**: the map is in report style 1 and control style 1 when a dApp has a function | An xApp needs the map to address a dApp. An empty map is left out, because flexric's encoder cannot hold an empty list                                       |
| 3   | No RIC Service Update                                                                               | **Align**: sent when the map changes                                                   | The definition carries the map, so it changes with it. OCUDU had no such procedure; it is added                                                              |
| 4   | Style names `E3 Data Report`, `E3 Subscription Map`, `dApp Control`                                 | **Align**: `DAPP-E3-DATA-REPORT`, `DAPP-E3-SUBSCRIPTION-MAP`, `DAPP-CONTROL-STYLE-1`   | The xApp framework selects the control style by name. Upstream ask: select by style number, since the name is free text                                      |
| 5   | Event trigger section present, absent in OAI                                                        | **Keep**                                                                               | The grammar allows it and it announces the one trigger format. To verify against flexric's decoder (see [Interoperability status](#interoperability-status)) |
| 6   | Outcome timestamp echoes the control header's                                                       | **Align**: the time the outcome is built                                               | Loop latency tracing needs the build time on the gNB clock                                                                                                   |
| 7   | Failure is a RIC Control Failure with cause and outcome, flexric only acknowledges                  | **Keep**                                                                               | E2AP defines RIC Control Failure for this, and an acknowledge of a control that failed misleads the xApp. flexric's failure path exists and is never called  |
| 8   | Control without "ack requested" is applied and not answered, flexric aborts                         | **Keep**                                                                               | Robustness                                                                                                                                                   |
| 9   | `data-size` unlike the octet count: dropped or `control-message-invalid`, flexric ignores the field | **Joint**: always send equal values, keep the check on receipt                         | The two readings of a mismatch differ between implementations, so a mismatch is never a valid message                                                        |
| 10  | One indication per subscription per 10 ms poll                                                      | **Align**: one indication per report, when it arrives                                  | Removes up to 10 ms from each report                                                                                                                         |
| 11  | Payload caps of 16319 and 16287 octets                                                              | **Fixed** in the ASN.1 runtime                                                         | The length determinant now fragments from 16384 items on (X.691, 11.9.3.8), for every E2 service model                                                       |
| 12  | Enabled on the DU-high only, by a flag                                                              | **Keep**, and also on the E2 node of the gNB in the `gnb` application                  | Both nodes of a co-located gNB can serve the function                                                                                                        |
| 13  | Unknown report style is not admitted, flexric aborts                                                | **Keep**                                                                               | Robustness. The RIC Subscription Response now lists the action as not admitted, with cause `action-not-supported`                                            |

Other points where OCUDU and the specification of libe3 differ, which the 13 do not cover:

| Point                                      | OCUDU                                                                                                                                                                                                 | Specification                                                                     |
| ------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------- |
| Revision of the first RIC Service Update   | 2: each update announces a new revision                                                                                                                                                               | 1, which repeats the E2 Setup. libe3 lists that as a defect of flexric (its 3.10) |
| Control without `sequence-id`, or with `0` | relayed like any other: E3AP requires a sequence identifier, so the E3 agent assigns one for the wire. The answer of the dApp is matched without it, and the control outcome carries no `sequence-id` | acknowledged at once and **not applied**                                          |
| Timeout of a control                       | RIC Control Failure `control-timer-expired`                                                                                                                                                           | RIC Control Acknowledge                                                           |
| PrintableString alphabet                   | checked on encode, not on decode                                                                                                                                                                      | checked on both in libe3                                                          |

## Limits

| Limit                          | Value                                                                                                                                                                                                                                              |
| ------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Report and control payload     | 1..32768 octets in the grammar and in the codec                                                                                                                                                                                                    |
| `e3-control-outcome`           | not bounded by the codec. The bridge carries at most 8192 octets of a dApp's account                                                                                                                                                               |
| E2AP PDU on SCTP               | **9100 octets** (`network_gateway_sctp_max_len` of the SCTP gateway that E2, F1, NG and E1 share). A larger PDU is dropped by the gateway with an error log, so a report above about 9000 octets does not reach the RIC until that limit is raised |
| dApps on the map               | 256, of 64 functions each (grammar). More are left out                                                                                                                                                                                             |
| Wait for the answer of a dApp  | 150 ms (`e2sm_dapp_config::control_timeout`)                                                                                                                                                                                                       |
| Controls that wait at one time | 128 in the bridge; 64 answers owed per dApp and 64 queued actions in the E3 agent                                                                                                                                                                  |
| dApp map change detection      | none: the E3 connection registry calls the bridge on the change                                                                                                                                                                                    |
| E3 identifiers                 | dApp and RAN function `1..65535`, sequence `1..4294967295`                                                                                                                                                                                         |

RIC control procedures run one after the other on the E2 agent. A control that waits for the answer of its dApp delays
the controls behind it on that E2 node by at most the control timeout.

## Enable

The service model needs the E3AP endpoint of the dApp service and the flag on the E2 agent:

```yaml
dapp:
  e3ap_sctp:
    bind_address: 127.0.0.1
    port: 36423

e2:
  enable_du_e2: true
  # In the gnb application, the E2 node of the gNB serves the function too.
  enable_cu_cp_e2: true
  addrs: [127.0.0.1]
  port: 36421
  e2sm_dapp_enabled: true
```

- `e2sm_dapp_enabled` is off by default.
- Without `dapp.e3ap_sctp` the function is not announced, and the log says that E2SM-DAPP is enabled on a node without
  an E3 agent. The same holds for the stand-alone CU-CP and CU applications.
- The E2 Setup Request then lists RAN function 255 with the OID above.

## Test

```sh
ninja -C build e2sm_dapp_asn1_test e2sm_dapp_test e2sm_dapp_e3_bridge_test asn1_utils_test asn1_e2ap_test
cd build && ctest -L e2ap && ./tests/unittests/asn1/asn1_utils_test && ./tests/unittests/asn1/asn1_e2ap_test
```

| Test                                                                                                       | What it proves                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| ---------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `e2sm_dapp_asn1_test`                                                                                      | The codec packs each of the 31 reference vectors that flexric's encoder produced to the same bytes and unpacks them to equal values (`e2sm_dapp_golden.h` and `e2sm_dapp_fixtures.inc`, both from libe3 and unchanged). Outcome payloads of 127 to 100000 octets match asn1c's encoding. Present zero against absent, `2^(8k-1)` integers, the RAN function instance, refusals on encode, truncated and malformed input, extension additions of a peer                                                                                                          |
| `e2sm_dapp_test`                                                                                           | A DU and a CU-CP E2 agent between a scripted RIC and a scripted E3 side: one test per row of [the 13 differences](#the-13-differences), the RIC Service Update with acknowledge, failure and timeout, each control outcome, one answer whichever of outcome, timer and disconnect comes first, late and repeated completions, destruction with a control pending                                                                                                                                                                                                |
| `e2sm_dapp_e3_bridge_test`, suites `dapp_e2sm_bridge` and `dapp_e3_connection_registry`                    | The bridge on a scripted E3 agent: each end of a control, two controls in flight with the same sequence identifier, late answers, the bound of the table, detach with a control waiting. The change signal of the registry                                                                                                                                                                                                                                                                                                                                      |
| `e2sm_dapp_e3_bridge_test`, suite `e2sm_dapp_e3_loop_test`                                                 | The real E3AP endpoint with dApps on SCTP against DU E2 agents: E3 subscription to RIC Service Update and map indication without a polling delay, `E3-DAppReport` to RIC Indication, RIC Control to `E3-XAppControlAction` with `requestAck` and acknowledge with the dApp's outcome, refusal to RIC Control Failure with the dApp's account, "no ack", a control without sequence identifier, dApp disconnect before the answer, answer after the timeout, two controls in flight to two dApps answered in the opposite order, and the latency of 400 controls |
| `e2sm_dapp_e3_bridge_test`, suite `libe3/e2sm_dapp_libe3_loop_test` (with `-DOCUDU_DAPP_LIBE3_INTEROP=ON`) | The same loop with a dApp built on libe3, in its own grammar and in the shared one: its report to the RIC, the xApp control to it, its `E3-ControlResponse` to the RIC Control Acknowledge                                                                                                                                                                                                                                                                                                                                                                      |
| `dapp_runtime_test`, `dapp_e3ap_sctp_server.*xapp*`                                                        | The E3 agent, with APER and Protobuf peers: answers named by token in any order, repeated and stray answers, refusal on submit, a dApp gone before the action leaves, a dApp that disconnects owing answers, the bound of the answers owed                                                                                                                                                                                                                                                                                                                      |
| `asn1_utils_test`, `asn1_e2ap_test`                                                                        | Fragmented length determinants: octet strings and open types of 0 to 150000 octets, RIC Indication with 16383, 16384, 65536 and 100000 octet messages                                                                                                                                                                                                                                                                                                                                                                                                           |

The reference vectors are regenerated with `tools/e2sm_dapp_golden/regen.sh` of libe3, against a flexric checkout. Do
not edit the two vendored files.

## Interoperability status

| With                                                                      | Status                                                                                                                                                                                                   |
| ------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| flexric's encoder (commit `71631466`)                                     | byte for byte on the 31 reference vectors, both directions                                                                                                                                               |
| asn1c (pinned `third_party/asn1c`) on the same grammar                    | OCUDU encodings of definitions, headers, messages and outcomes up to 100000 octets decode, pass the constraint check and encode back to the same bytes; asn1c's encodings of long outcomes match OCUDU's |
| flexric's Near-RT RIC and `xapp_spectrum`, the xApp framework, an OAI gNB | not run                                                                                                                                                                                                  |

## References

- libe3, Northeastern University: <https://github.com/wineslab/libe3>. E2SM-DAPP specification in `docs/e2sm-dapp/`,
  interoperability page `docs/interop.md` (section E2SM-DAPP, items 5.12 to 5.29).
- flexric with `dapp_sm`: <https://github.com/duranta-project/flexric>.
- OpenAirInterface with E3AP and E2SM-DAPP: <https://github.com/duranta-project/openairinterface5g/pull/729>.
- O-RAN.WG3.TS.E2AP: RIC Service Update (8.3.2), RIC Control (8.2.4), RIC Subscription (8.2.1).
- ITU-T X.691, 11.9.3.8: fragmentation of length determinants.
