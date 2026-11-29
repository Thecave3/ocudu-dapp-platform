<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E2AP procedures of the E2 agent

The E2 agent of the DU, CU-CP and CU-UP serves the procedures of **O-RAN WG3 E2AP** v08.00 that the table below lists,
for each of the Near-RT RICs that it connects to ([multi_ric.md](multi_ric.md)). Large reports reach a RIC on the host
by reference ([e2_bulk_by_reference.md](e2_bulk_by_reference.md)). The
[conformance report](../conformance.md#e2ap-procedures) has the status, tests and notes of every procedure; this page
says how they work together.

| Procedure                                 | Direction | What the node does                                                                                                                                                                                                                                                                                                                                                                     |
| ----------------------------------------- | --------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| E2 Setup                                  | node      | Sends the RAN functions and the node component configurations; retries after a failure with a time to wait, and after no answer within 5 s (new transaction ID, back-off of 1, 2, 4, 8 then 16 s), up to 5 retries; after a failed E2 Setup, closes the TNL association and sets up a new one (wait `ric_reconnection_retry_time`, doubled per failed E2 Setup in a row, at most 30 s) |
| RIC Subscription, RIC Subscription Delete | RIC       | Admits REPORT actions, reporting from the RIC Subscription Start Time until the End Time when the RIC sets them; deletes the subscription and its report services                                                                                                                                                                                                                      |
| RIC Subscription Modification             | RIC       | Removes, modifies and adds REPORT actions, replaces the event trigger                                                                                                                                                                                                                                                                                                                  |
| RIC Subscription Modification Required    | node      | Asks the RIC to remove an action that the service model can no longer serve                                                                                                                                                                                                                                                                                                            |
| RIC Subscription Delete Required          | node      | Asks the RIC to delete a subscription that has no action left that can be served, or whose RIC Subscription End Time has expired                                                                                                                                                                                                                                                       |
| RIC Indication, RIC Control               | node, RIC | As before; a RIC that does not read gets late indications dropped, never answers (see below)                                                                                                                                                                                                                                                                                           |
| RIC Query                                 | RIC       | Answered by the QUERY service of the RAN function (E2SM-RC style 1 on the DU, style 2 on the CU-CP) with RIC QUERY RESPONSE, or with RIC QUERY FAILURE (see below)                                                                                                                                                                                                                     |
| Reset                                     | both      | Removes every subscription; the RIC-initiated reset also aborts the node procedures that wait for the RIC                                                                                                                                                                                                                                                                              |
| Error Indication                          | both      | Sent for undecodable PDUs, unserved procedures and unexpected answers; a received one is logged                                                                                                                                                                                                                                                                                        |
| RIC Service Update                        | node      | Modified RAN functions when the dApp set changes; added, modified and deleted ones in answer to a query; sent again after a failure with a time to wait, once it has passed (new transaction ID), up to 2 retries                                                                                                                                                                      |
| RIC Service Query                         | RIC       | Answered with a RIC Service Update of the differences                                                                                                                                                                                                                                                                                                                                  |
| E2 Node Configuration Update              | node      | Sent when an F1, E1 or NG setup completes after the E2 Setup (addition, update), when the F1-C of the DU or the E1 of the CU-UP is lost (removal), and when an association that E2 Connection Update added is lost (TNL association removal)                                                                                                                                           |
| E2 Connection Update                      | RIC       | Adds, modifies and removes TNL associations to the RIC beside the first, for the RIC services, the support functions or both ([multi_ric.md](multi_ric.md#e2-connection-update-with-several-associations))                                                                                                                                                                             |
| RIC Subscription Audit                    | RIC       | Answered with the confirmed, unknown and missing subscriptions of the RIC ([multi_ric.md](multi_ric.md#ric-subscription-audit))                                                                                                                                                                                                                                                        |
| E2 Removal                                | both      | RIC-initiated: answered, then subscriptions and association removed, no reconnection. Node-initiated on shutdown when `e2.e2_removal_on_stop` is set                                                                                                                                                                                                                                   |

## Subscription lifecycle

A subscription holds one report service per admitted action (`e2sm_report_service`). The report service holds what the
service model needs to produce the reports: a stream of the KPM core, a subscription of a RAN function core through the
E2 adapter, an LLC subscription, a slice-policy listener of E2SM-CCC, a subscriber entry of E2SM-DAPP. Destroying the
report service releases it. Every procedure that ends an action therefore ends in the destruction of its report service,
on the E2 executor:

| Event                                                                        | Report services destroyed                                                                                                           |
| ---------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------- |
| RIC Subscription Delete                                                      | all of the subscription                                                                                                             |
| RIC Subscription Modification                                                | removed actions; modified actions and, with a new event trigger, all kept actions, once their replacement has started               |
| Action that the service model ends (`e2sm_indication_sender::end_reports()`) | that action; the RIC gets a RIC SUBSCRIPTION MODIFICATION REQUIRED, or a RIC SUBSCRIPTION DELETE REQUIRED if it was the last action |
| RIC refuses a modification required                                          | all of the subscription; the RIC gets a RIC SUBSCRIPTION DELETE REQUIRED                                                            |
| Reset (either direction), E2 Removal, loss of the TNL association            | all subscriptions                                                                                                                   |

A replacement report service starts before the one it replaces is destroyed, so that a core that groups identical
subscriptions (the KPM core groups them into streams) keeps its stream and loses no report. A subscription that is to be
deleted keeps no report service and stays known, so that the RIC SUBSCRIPTION DELETE REQUEST that follows succeeds.

The E2 agent destroys only its own report services. A RAN function core that the E3 agent also serves keeps the
subscriptions of the dApps through any E2 procedure; `e2ap_procedures_test` checks it for Reset, Modification and Delete
with a second holder of the same core.

A new event trigger reaches an event-driven service model or a core through the new report services, which are made with
it. For a subscription whose reports follow the period of the E2 subscription procedure, a new report period takes
effect at once: the indication procedure restarts its wait.

### Start and end times

The RIC Subscription Request may set a RIC Subscription Start Time and End Time (O-RAN.WG3.TS.E2AP, Sections 8.2.1.2 and
9.2.34: 64-bit time stamps of RFC 5905, UTC). The behaviour was checked against the text of E2AP v03.01; the node
targets v08.00, whose text was not available.

| Case                                                  | What the node does                                                                                                                                                                                                                                                                                                         |
| ----------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Start time in the future                              | Admits the actions and reserves their report services at once, and answers. The event trigger is enabled at the start time: the event-driven report services start then, and a periodic trigger counts its periods from then. A modification before the start time changes the actions without starting them               |
| Start time that has passed                            | Ignored, as Section 8.2.1.2 asks: the reports start at once                                                                                                                                                                                                                                                                |
| End time                                              | At the end time the event trigger is disabled: the report services of the actions end, and the node sends RIC SUBSCRIPTION DELETE REQUIRED with the cause ricRequest `ric-subscription-end-time-expired` (which Section 8.2.1.2 allows). The subscription stays known until the RIC deletes it, as for any delete required |
| End time that has passed, or not after the start time | RIC SUBSCRIPTION FAILURE with the cause ricRequest `ric-subscription-end-time-invalid` ("RIC Subscription Time invalid", Section 8.2.1.3). [Implementation-defined] what makes a time invalid: E2AP does not say                                                                                                           |

The times run on timers of the E2 executor: no polling. A timer waits at most one hour and then checks the clock again,
so a distant time follows changes of the wall clock of the host. The clock is the real-time clock of the host
(`CLOCK_REALTIME`), taken as UTC; `e2_subscription_manager_impl::set_utc_clock` replaces it in the tests. Times of NTP
era 1 (from 2036) are read as RFC 4330, Section 3 reads them.

## Error handling

| Received                                                                                               | Answer                                                                                                                                |
| ------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------- |
| PDU that does not decode                                                                               | ERROR INDICATION, cause protocol `transfer-syntax-error`                                                                              |
| Initiating message of a procedure that the node does not serve                                         | ERROR INDICATION, cause protocol `abstract-syntax-error-reject`, with the procedure code, triggering message and criticality          |
| Successful or unsuccessful outcome that no procedure waits for                                         | ERROR INDICATION, cause protocol `message-not-compatible-with-receiver-state`, with the transaction identifier if the message has one |
| ERROR INDICATION                                                                                       | logged with its cause, RIC request identifier and RAN function identifier                                                             |
| RIC CONTROL REQUEST with a RIC Call Process ID, to a function that serves controls and no call process | RIC CONTROL FAILURE, cause ricRequest `ric-call-process-id-invalid`, with the RIC Call Process ID of the request (see below)          |

### RIC Call Process ID

A RIC Call Process ID names a call process that an INSERT indication of the function started (O-RAN.WG3.TS.E2AP, Section
8.2.4). No RAN function of the node serves INSERT (KPM, RC, CCC, LLC and DAPP), so no identifier the RIC sends refers to
a call process of the node. The RIC Control procedure checks this once, after it has found the RAN function and before
the service model decodes or dispatches anything: the control is refused with RIC CONTROL FAILURE, cause ricRequest
`ric-call-process-id-invalid`, and the failure carries the identifier received. No service model sees such a control,
whatever lane its controls run in. A function that serves no control at all (E2SM-KPM; E2SM-LLC without the authority
over the scheduler) answers as for any control, `action-not-supported`. A service model that comes to serve INSERT
declares it (`e2sm_interface::serves_call_processes()`), and its controls with a RIC Call Process ID then reach it.

### RIC Query

A RIC QUERY REQUEST is answered by the service model of its RAN function (`e2sm_interface::handle_ric_query()`), which
may answer from another thread; the agent sends RIC QUERY RESPONSE with the RIC Query Outcome, or RIC QUERY FAILURE,
from the E2 executor, unless the agent is gone by then. The query does not wait in the queue of the subscription
procedures.

| Request                                                             | Answer                                                                                                                                                                                                                                                      |
| ------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| RAN function that the role of the RIC does not grant                | RIC QUERY FAILURE, cause misc `om-intervention`                                                                                                                                                                                                             |
| Unknown RAN function                                                | RIC QUERY FAILURE, cause ricRequest `ran-function-id-invalid`                                                                                                                                                                                               |
| RAN function without QUERY service (KPM, CCC, LLC, DAPP, the CU-UP) | RIC QUERY FAILURE, cause ricService `ran-function-not-supported`                                                                                                                                                                                            |
| E2SM-RC query                                                       | RIC QUERY RESPONSE, or the cause of the service model: ricRequest `action-not-supported` (style not served), `invalid-information-request`, `requested-information-unavailable` ([conformance_tracking.md](conformance_tracking.md#e2sm-rc-query-services)) |

## Sending to a Near-RT RIC that does not read

E2AP says nothing of what a node does when the RIC stops reading its association. Before this, the E2 executor sent each
PDU with a blocking `sctp_sendmsg()`. A RIC whose E2 termination stalled for about 7 s (OSC e2term, observed in
interoperability testing) blocked the executor in the send; the reports of the event-driven services (E2SM-LLC per slot,
KPM at slot granularity, E2SM-RC and E2SM-CCC reports of the seams, E2SM-DAPP) piled up behind it in the task queue of
the executor, without a bound, and reached the RIC 13 ms to 30.2 s after their slot. On the DU the E2 executor is the
strand of the DU control executor, so F1AP and the RIC Control answers waited as well.

The E2 transport of each association (`lib/e2/gateways/e2_tx_queue.cpp`) now sends without blocking:

| PDU                                                                                                      | When the association does not take it                                                                                                                                                                                            |
| -------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| RIC Indication of a report                                                                               | Waits, at most `tx_max_pending_indications` per action. One more drops the oldest of its action, which is the most out of date. A report older than its staleness bound is dropped when it is handed over or when its turn comes |
| Any other PDU (RIC Control, Subscription and other answers, node-initiated procedures, Error Indication) | Waits without a bound and is never dropped. It is sent before the indications that wait                                                                                                                                          |

- **Send path.** The PDU goes to the SCTP gateway with `MSG_DONTWAIT` (`sctp_association_sdu_notifier::try_send()`).
  When nothing waits it is sent at once on the E2 executor, as before. Otherwise it waits, and a thread of the
  association (`e2_tx`) waits for the socket to be writable (`poll()`, at most 10 ms), then sends what waits. The E2
  executor never blocks on the RIC. The SCTP gateway of F1, NG, E1 and Xn is unchanged: they keep the blocking
  `on_new_sdu()`. With DTLS the write still blocks.
- **Staleness.** The age of a report starts when the service model hands it over (for the event-driven services, on the
  thread of the core, before the E2 executor). The bound is `tx_stale_report_periods` report periods, within
  `tx_stale_report_min_age_ms` and `tx_stale_report_max_age_ms`. The period is the one of the subscription for periodic
  reports, and the interval between the reports of the action, smoothed over about eight, for event-driven ones; until
  it is known, the maximum applies. With the defaults: a 0.5 ms slot report is stale after 20 ms, a 10 ms report after
  40 ms, a report of 250 ms or more after 1 s. The node's clock is used rather than the time stamp in the report, so a
  slot clock that is not aligned with the host does not drop everything.
- **Deleted subscription.** A RIC Subscription Delete Response drops the indications of its subscription that still
  wait, so none reaches the RIC after the answer.
- **Counts.** Every dropped indication is counted in the counters of its subscription (`indications dropped` of the
  management inventory, [counters](ran_function_core.md#counters-of-the-ran-functions)); an indication counts as sent
  once the association took it. The log says when PDUs start to wait, when drops occur (at most once per second, with
  the counts per cause: queue full, stale, deleted subscription, unsent) and when nothing waits any more.
- **What it does not bound.** A PDU that the kernel took is out of the node's hands: the SCTP send buffer and the
  receive window of the RIC still hold some indications that arrive late when the RIC reads again.

| Key (`e2:`)                  | Default | Meaning                                                                                                                         |
| ---------------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------- |
| `tx_non_blocking`            | true    | Send as above. False restores the blocking send on the E2 executor (staleness still applies when the executor hands a PDU over) |
| `tx_max_pending_indications` | 8       | Indications per action that wait (1..4096)                                                                                      |
| `tx_stale_report_periods`    | 4       | Report periods to staleness; 0 never drops a stale report                                                                       |
| `tx_stale_report_min_age_ms` | 20      | Lower bound of the staleness age; if larger than the upper bound, the upper bound applies                                       |
| `tx_stale_report_max_age_ms` | 1000    | Upper bound of the staleness age, and the bound while the period is not known                                                   |

`e2_tx_queue_test` checks the bound per action and the drop of the oldest, the staleness drops, the answers that are
never dropped and overtake the indications, the deleted subscription, a failed association, the blocking mode, and, with
a real SCTP association whose peer stops reading, that the sender never blocks, that the answer and the new reports
arrive once the peer reads again, and that every report is either received or counted as dropped.

## Maximum PDU length of the SCTP associations

The SCTP gateways of every interface (E2, F1-C, NG-C, E1, Xn-C) take a PDU of up to **65535 bytes** over plain SCTP and
of up to 9100 bytes over DTLS, whose buffers keep that size (upstream merge request ocudu!2154, Angelo Feraudo). SCTP
itself sets no limit: it fragments a user message longer than the path MTU into chunks and reassembles it at the
receiver (RFC 9260, section 6.9), so the limit sizes only the buffers of the gateways.

- **Send.** `on_new_sdu()` and the non-blocking `try_send()` of the E2 transport share one check: a longer PDU, or one
  longer than 9100 bytes with DTLS, is refused with an error log before it is written (`failed`), and the association
  stays up. The E2 transport drops it as it drops any PDU that fails.
- **Requests sent whole.** Before it sends an E2 SETUP REQUEST or a RIC SERVICE UPDATE, the agent packs it and compares
  its length with the limit of its connection (`e2_connection_client::max_pdu_length()`: 65535 bytes, 9100 with DTLS). A
  longer request is not sent: an error in the log and on the console names its length, the limit and the remedy (fewer
  RAN functions offered to the RIC with `e2.functions` or `e2.rics[].functions`, or `e2.e2sm_ccc_cell_structures: false`
  if E2SM-CCC lists the cells), and the procedure fails at once instead of waiting for an answer to a request that the
  gateway dropped. A request longer than 8192 bytes is sent with a warning that names the 8 KiB of older Near-RT RICs
  (below).
- **Receive** (ocudu#1068). `recvmsg()` returns a message in parts when it is longer than the buffer given or when the
  kernel starts its partial delivery, and marks the last part with `MSG_EOR`. Each association (the client, and each
  association and the listening socket of the server) reassembles its messages in a buffer of the maximum length that it
  allocates once (`lib/gateways/sctp_message_reassembler.h`): a message is handed over whole, and a longer one is read
  to its end, dropped whole with an error log and counted, never handed over in parts. The receive functions of the
  io_broker thread no longer hold a buffer of the maximum length on their stack.
- **Memory.** Each association holds a send buffer and a receive buffer of 64 KiB.
- **E3.** The SCTP server of the E3 agent (`lib/dapp/e3/sctp_association_server.cpp`) already reassembles with `MSG_EOR`
  up to its own `maximum_message_bytes`, and closes an association that exceeds it; the E3 limit is set apart from this
  one. Over DTLS it takes the bound of 9100 bytes: a longer message is refused whole in both directions and the
  association goes on, and the agent fragments at 8192 bytes.

`sctp_network_gateway_test` sends messages of 20000 and 65535 bytes in both directions and receives them whole, drops a
message of 70000 bytes whole and receives the next one, and refuses a PDU of 65536 bytes in `try_send()` without closing
the association; `sctp_message_reassembler_test` covers the parts of a message, a part of another association and a
message over the limit.

**Interoperability.** The E2 termination of the O-RAN SC Near-RT RIC reads each SCTP message into a fixed buffer of 8
KiB up to its release 6.0.8 (128 KiB on its master branch since April 2026). An E2 Setup Request that carries the
per-cell E2SM-CCC definition is longer than that already for one cell, and a DU in operation exceeds it in every
configuration that includes E2SM-CCC, even of one cell with `e2.e2sm_ccc_cell_structures: false` (10 051 B with
E2SM-KPM, E2SM-RC, E2SM-CCC, E2SM-LLC and E2SM-DAPP, 9 435 B with E2SM-KPM, E2SM-RC and E2SM-CCC, one 106-PRB cell):
against such a RIC, set `e2.e2sm_ccc_enabled: false`, or leave E2SM-CCC out of the RAN functions offered to it
(`e2.functions`, or `e2.rics[].functions` beside RICs that take it:
[multi_ric.md](multi_ric.md#ran-functions-offered-to-each-ric)). The master branch reads the message but does not decode
the per-cell definition (observed in interoperability testing): against it, keep `e2.e2sm_ccc_cell_structures: false`,
which `e2.rics[]` also sets per RIC. A RIC that leaves the E2 Setup Request unanswered gets it again, then a new
association (E2 Setup in the table at the top of this page). The sizes for 1 to 4 cells are in
[the E2SM-CCC page](e2sm_ccc.md#the-size-of-the-e2-setup-request) and in the E2 Setup size test
(`advertised_vs_implemented_test.du_e2_setup_request_size_for_one_to_four_cells`);
`e2_setup_procedure_test.e2_setup_request_longer_than_the_connection_takes_is_not_sent`,
`e2_setup_procedure_test.ric_service_update_longer_than_the_connection_takes_is_not_sent` and
`advertised_vs_implemented_test.du_e2_setup_request_over_the_sctp_limit_is_not_sent` check the refusal.

## Security of the E2 interface

**Transport.** `e2.dtls` runs the association to the Near-RT RIC as DTLS over SCTP (RFC 6083) with mutual
authentication, through the DTLS context of the SCTP gateways. The node is the DTLS client.

| Key (`e2.dtls`)                 | Notes                                                                                                                                                                                                                                                                                      |
| ------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `cert_filename`, `key_filename` | Certificate and key of the node, PEM                                                                                                                                                                                                                                                       |
| `ca_cert_filename`              | Authority that signs the certificate of the RIC, PEM                                                                                                                                                                                                                                       |
| `ric_name`                      | Name that the certificate of the RIC must carry (a DNS subject alternative name; the common name only when the certificate has none); the identity to which `e2.security` binds a role. Empty: any certificate of the CA. A RIC without it fails the handshake, and the connection with it |

Over DTLS a PDU is at most 9100 bytes (see above): an E2 Setup Request beyond it fails the setup. The request of a DU of
273-PRB cells, in the size test (no F1 node component configuration), is 3140 bytes without E2SM-CCC, and with E2SM-CCC
22 647 bytes for one cell (per-cell definition) or 8091 and 12 763 bytes for one and two cells (cell structures off):
over DTLS, E2SM-CCC fits at most with one cell and the cell structures off, and a DU in operation adds about 2 kB of
node component configuration, which leaves no margin
([the size of the E2 Setup Request](e2sm_ccc.md#the-size-of-the-e2-setup-request)). The build needs OpenSSL with SCTP
support, and both hosts `net.sctp.auth_enable=1`, for DTLS only
([requirements](../dapp/security_model.md#requirements-of-dtls-over-sctp)). IPsec, the alternative, is set up by the
host outside the process ([../dapp/security_model.md](../dapp/security_model.md#e2-transport-security)).

**Authority of the RIC.** `e2.security` takes the roles and bindings of the model that the E3 agent uses (`roles`,
`bindings`, `default_role`, as in [../dapp/yaml_configuration.md](../dapp/yaml_configuration.md#e3ap_sctpsecurity)). The
identity of the RIC is `ric_name` with DTLS, its first address otherwise; a binding names it with `common_name` or
`address`, and `interface: e2` keeps a binding to E2. A role names RAN functions by identifier or by RAN function short
name (`ORAN-E2SM-KPM`, `ORAN-E2SM-RC`, `ORAN-E2SM-CCC`, `ORAN-E2SM-LLC`, `ORAN-E2SM-DAPP`; a core without a known short
name by its OID) and the CONTROL styles of each.

- A RIC Control Request for a style that the role does not grant is answered with RIC CONTROL FAILURE, cause
  `misc: om-intervention`, before the service model executes anything. A service model that serves several styles
  through the adapter of a RAN function core states its style only once its model decodes the header: such a control
  needs `all_controls` for its function.
- A RIC Subscription Request to a RAN function outside the role is answered with RIC SUBSCRIPTION FAILURE, cause
  `misc: om-intervention`.
- A RIC Control Request of E2SM-RC CONTROL style 255 (Multiple Actions Control) needs style 255 and every style whose
  actions it carries.
- The model has no grant for queries: a RIC Query Request to a RAN function outside the role is answered with RIC QUERY
  FAILURE, cause `misc: om-intervention`, as a subscription is, and audited as a refused subscription.
- A RIC that no binding names and without `default_role` may neither control nor subscribe; E2 Setup still runs.
- Without `e2.security` the RIC holds every RAN function that the node serves, as before.

E2AP has no cause for a refused authority; `om-intervention` (the configuration of the node refuses it) is the choice of
the node. Every refusal and every control (RAN function, style, outcome, applied slot) is written to the audit log that
the E3 agent shares ([../dapp/security_model.md](../dapp/security_model.md#audit-log)), with the association up and
down.

```yaml
e2:
  enable_du_e2: true
  addrs: [192.0.2.10]
  e2sm_llc_enabled: true
  e2sm_llc_control_enabled: true
  dtls:
    cert_filename: /etc/ocudu/pki/du.crt
    key_filename: /etc/ocudu/pki/du.key
    ca_cert_filename: /etc/ocudu/pki/ric-ca.crt
    ric_name: ric.example
  security:
    roles:
      - name: ric
        functions:
          - { ran_function_name: ORAN-E2SM-KPM, all_telemetry: true }
          - { ran_function_name: ORAN-E2SM-RC, controls: [2] }
    bindings:
      - { role: ric, interface: e2, common_name: ric.example }
```

## E2 Connection Update and several RICs

The node keeps a first TNL association per RIC, over which it runs E2 Setup; E2 Connection Update adds others to the
same RIC, and `e2.rics` connects to several RICs. Both are in [multi_ric.md](multi_ric.md), with the arbitration of the
controls of several RICs.

## Node component removals

The DU reports the loss of its F1-C association (the DU manager starts its F1-C disconnection handling) and the CU-UP
the loss of its E1 association (its E1 connection loss routine) to the node component configuration collector, which
drops the configuration of the component from later E2 Setups and, once the first E2 Setup is done, sends each RIC an E2
NODE CONFIGURATION UPDATE with the component in its removal list (interface type and component identifier). The next F1
or E1 Setup adds it again. The loss of the NG association of the CU-CP is not reported: the AMF loss routine of the
CU-CP does not reach the collector.

## Not planned

RIC Service Load Status and Update, RIC Subscription State Control, RIC Assistance (with its indication and halt) and E2
Resource Status Reporting are answered with ERROR INDICATION when the RIC starts them. The reasons are in the
conformance report: the node has no load source per RAN function; suspension is served by modification and deletion; no
service model defines assistance; resource status goes through E2SM-KPM and the management plane. RIC Subscription Audit
is served ([multi_ric.md](multi_ric.md#ric-subscription-audit)).

## Codec checks

`e2ap_procedures_test` passes every PDU that the agent sends, and every PDU that the scripted RIC sends, through the
E2AP codec: packed, unpacked and packed again, with equal encodings.
