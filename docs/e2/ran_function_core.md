<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# RAN function cores: one implementation of a service model, served over E2 and E3

A RAN function is implemented once, as a _core_ that knows neither E2AP nor E3AP. The E2 agent and the E3 agent each
serve a core through one adapter. The layering is the one of **O-RAN WG3** (E2AP is service-model agnostic, the E2SMs
define the content) and of **Northeastern University**'s libe3 and the OAI dApp framework for E3 (E3AP and E3SMs); the
rule that an E3 service model reuses the information elements of the O-RAN E2SM where one exists holds for every
function.

```text
        xApp (near-RT RIC)                                dApp (at the node)
              | E2AP                                            | E3AP
   +----------+-------------+                       +-----------+-------------+
   | E2 adapter of the cores|                       | E3 adapter of the cores |   octets in, octets out
   | e2sm_core_adapter      |                       | e3_core_function        |
   +----------+-------------+                       +-----------+-------------+
              +---------------------+---------------------------+
                        ran_function_core (one per service model)
                 definition | subscriptions and reports | controls and outcomes
                                    |
            slot control plane, seams, metrics of the node (never on a radio thread)
```

## The interface

`include/ocudu/ran_functions/ran_function_core.h`:

| Part                        | What it is                                                                                                                                                                                                                                                                                                                                                        |
| --------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `definition()`              | what the function advertises on every interface: short name, description, object identifier, version of the specification, the encoded RAN function definition, the REPORT and CONTROL styles served, whether controls take a target slot                                                                                                                         |
| `check()`, `subscribe()`    | admission of a subscription from the octets of the event trigger definition and of the action definition of the service model, with an optional slot grid and cell. The subscription is an object: destroying it removes it                                                                                                                                       |
| `modify()`                  | replaces the parameters of a subscription. The default admits the new parameters and then removes the old subscription, so that a core that groups identical subscriptions loses no report                                                                                                                                                                        |
| `report_sink`               | receives the octets of the indication header and message, the slot and the UTC of a report. The core calls it from its own thread or executor, never from a radio thread                                                                                                                                                                                          |
| `authorises()`, `execute()` | the authority check and the execution of a control from the octets of its header and message, with an optional target slot and validity. The outcome arrives once through a completion, during the call or later: status, octets of the outcome of the service model, and the slot at which the control took effect                                               |
| `query()`                   | the answer to a query from the octets of its header and definition: the octets of the outcome of the service model, or a refusal (style not served, invalid request, information unavailable). The answer arrives once through a completion, during the call or later. The default refuses every query; the QUERY styles that a core serves are in `definition()` |
| `counters()`                | subscriptions, collections, indications, controls executed and refused                                                                                                                                                                                                                                                                                            |

There is no plug-in loading and no registry: the application creates the cores that its configuration asks for and hands
each to the agents that serve it.

## The E2 adapter

`create_e2sm_core_module()` (`include/ocudu/e2/e2sm/e2sm_core_adapter.h`) makes the E2 service model module of a core.
`e2ap_dependencies::function_cores` hands cores to the DU E2 agent.

| E2AP                                                                     | Core                                                                                                                                                                                                |
| ------------------------------------------------------------------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| E2 Setup: RAN function item                                              | identifier given at creation, object identifier, revision and encoded definition of `definition()`                                                                                                  |
| RIC Subscription: event trigger definition, REPORT action definition     | `check()`; then `subscribe()` when the subscription starts. INSERT and POLICY actions are not admitted                                                                                              |
| RIC Indication                                                           | one per report, with the octets of the core, sent from the E2 executor. The core owns the period: the report period timer of the E2 subscription procedure is not used                              |
| RIC Subscription Delete                                                  | the subscription object is destroyed                                                                                                                                                                |
| RIC Subscription Modification                                            | a modified or added action, or an action that follows a new event trigger, gets a new subscription object, admitted before the one it replaces is destroyed; a removed action's object is destroyed |
| Reset, E2 Removal, loss of the association                               | every subscription object of the agent is destroyed                                                                                                                                                 |
| RIC Subscription Modification Required, RIC Subscription Delete Required | sent when `subscribe()` refuses an action that `check()` admitted: the action, or the subscription if it has no other action, is removed ([e2ap_procedures.md](e2ap_procedures.md))                 |
| RIC Control Request                                                      | `execute()` with the octets of the RIC Control Header and Message. The procedure waits for the completion                                                                                           |
| RIC Control Acknowledge / Failure                                        | outcome octets of the core; the cause of a failure is mapped as below                                                                                                                               |

The E2 adapter holds only the subscription objects of its own subscriptions. None of these procedures touches a
subscription that the E3 adapter, or another holder, has with the same core.

| Status of the core      | E2AP cause                                                                | E3AP cause                                              |
| ----------------------- | ------------------------------------------------------------------------- | ------------------------------------------------------- |
| `invalid_request`       | ricRequest `control-message-invalid`                                      | `invalidRequest`                                        |
| `not_supported`         | ricRequest `action-not-supported`                                         | `unsupportedIdentifier`                                 |
| `not_authorised`        | ricRequest `unspecified`                                                  | `authorizationRejected`                                 |
| `target_slot_missed`    | ricRequest `control-failed-to-execute`, with the slot seen in the outcome | `targetTimeMissed`, with the slot seen in `appliedTime` |
| `resources_unavailable` | misc `control-processing-overload`                                        | `resourceExhausted`                                     |
| `failed`                | ricRequest `control-failed-to-execute`                                    | `unspecified`                                           |

## The E3 adapter

`create_e3_core_function()` (`include/ocudu/ran_functions/e3_core_function.h`) makes an `e3_ran_function`
([../dapp/e3_ran_functions.md](../dapp/e3_ran_functions.md)) of a core.

| E3AP                            | Core                                                                                                                                                                     |
| ------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Setup response: function entry  | name given at creation; version, object identifier and encoded definition of `definition()`; telemetry identifiers = REPORT styles, control identifiers = CONTROL styles |
| `subscriptionData`              | `SEQUENCE { eventTrigger OCTET STRING, actionDefinition OCTET STRING, ... }` with the octets that E2AP carries in two fields                                             |
| `timeAlignment`                 | the slot grid of the request                                                                                                                                             |
| `protocolData` of an indication | `SEQUENCE { indicationHeader OCTET STRING, indicationMessage OCTET STRING, ... }`                                                                                        |
| `radioTime` of an indication    | slot, cell and UTC of the report, when the core states a slot                                                                                                            |
| `actionData` of a control       | `SEQUENCE { controlHeader OCTET STRING, controlMessage OCTET STRING, ... }`; `targetTime` and `validitySlots` become the target and the validity of the request          |
| `E3-ControlResponse`            | outcome octets of the core, `appliedTime` from the slot of the outcome                                                                                                   |

The containers have the encoding of the two containers of E3SM-LLC (`schemas/e3/e3sm-llc-v1.asn1`), which
`octet_pair_test` checks. A subscription keeps up to 256 indications between two turns of the agent; when the dApp does
not keep up the oldest goes and the agent counts it.

## The Lower Layers Control core behind the interface

`create_llc_function_core()` (`include/ocudu/ran_functions/llc_function_core.h`) presents `llc::llc_service` through the
interface without changing it: the wrapper renames types. `llc_function_core_test` serves the same subscription through
the E3SM-LLC function and through the E3 adapter of the cores over the wrapper and compares definition, refusal texts,
period, payload octets and radio time. The E2 agent and the E3 agent still serve Lower Layers Control through its own
two adapters (`lib/e2/e2sm/e2sm_llc`, `e3sm_llc_function`), which the adapters of the cores can replace without a change
of the octets. That holds for the REPORT services. The CONTROL services of LLC
([e2sm_llc.md](e2sm_llc.md#the-control-services)) also need from an adapter the identity of the controller (the owner of
a delegated channel), an outcome that arrives after the last slot of a control, a cause mapping of their own, and the
close of a dApp association (`e3_ran_function::on_peer_closed`); the wrapper does not carry them, so controls stay on
the two LLC adapters.

## The KPM core

`kpm_function_core` (`include/ocudu/e2/e2sm/kpm_function_core.h`, `lib/e2/e2sm/e2sm_kpm/kpm_function_core.cpp`) is
E2SM-KPM as a `ran_function_core`. The E2 agents of the DU, of the CU-CP and of the CU-UP serve it through the E2
adapter of the cores, under the RAN function identifier and object identifier that E2SM-KPM had before; the E3 agent of
the DU serves it as RAN function 14 `E3SM-KPM`
([../dapp/e3_ran_functions.md](../dapp/e3_ran_functions.md#function-14-e3sm-kpm)).

- **What moved and what did not.** The measurement providers, the catalogue, the checks of an action definition
  (`e2sm_kpm_impl`) and the collectors of the five REPORT styles (`e2sm_kpm_report_service_impl`) are unchanged and are
  what the core is made of. What moved is who owns the period: the core, not the report period timer of the E2
  subscription procedure.
- **Streams.** Subscriptions with the same action definition octets and the same report period form one stream: one
  collector, one timer on the executor of the core, one collection and one encoding per report period, the same octets
  to every subscriber. `kpm_function_core_stats` counts streams, collections and indications. A subscriber that joins an
  existing stream receives its next report at the next period of the stream, which covers measurements from before it
  joined.
- **E2 behaviour kept.** One collection per report period; the granularity period of the action definition is stated in
  the message and does not drive a finer collection, as before. The indication message is taken before the header, as
  the indication procedure did, so the collection start time of the header is that of the next period (an existing
  defect that is kept so that the octets do not change; noted for a later fix). A report period of zero is one second
  and the longest is one hour.
- **Executor.** The core collects on the executor that it is given with its timers, which is the E2 executor of the
  node. The metrics reach the provider from the metrics thread of the application; the core serialises the two.
- **A DU that shares its core.** With `dapp.e3ap_sctp.kpm` the application creates the core before the DU exists, hands
  it to the E3 agent and to the O-DU high, and the O-DU high sets the F1AP UE identifiers of the DU later
  (`du_kpm_function_core::set_ue_id_translator`). The scheduler and RLC metrics are fed to the core whether or not the
  DU has an E2 agent. An E2 agent without a shared core creates its own.
- `e2sm_kpm_impl` stays an `e2sm_interface` for the unit tests that drive a collector by hand; no agent uses the period
  timer of the E2 subscription procedure for KPM any more.

### Slot-granularity measurements of the DU

The DU measures the PRB usage and counts the transport blocks slot by slot, which is the set that **Microsoft Janus**
derives from FAPI as KPM1 to KPM8; the names, units and clauses are those of **3GPP TS 28.552** as **O-RAN WG3
E2SM-KPM** carries them. The source is not FAPI but the summary of the slot snapshot of the scheduler
([../dapp/slot_timing.md](../dapp/slot_timing.md#levels-of-the-snapshot)): its header states the RBs and the transport
blocks of the UE data grants of the slot.

| Janus      | Measurement (TS 28.552)                                       | Unit             | What the DU reports for a report period                                                                                                  |
| ---------- | ------------------------------------------------------------- | ---------------- | ---------------------------------------------------------------------------------------------------------------------------------------- |
| KPM1, KPM2 | `RRU.PrbTotDl`, `RRU.PrbTotUl` (5.1.1.2.1, 5.1.1.2.2)         | %, integer       | 100 x RBs of the PDSCHs (PUSCHs) with UE data / RBs of the cell, both summed over the slots with downlink (uplink) symbols, rounded down |
| KPM3, KPM4 | `RRU.PrbTotDlDist`, `RRU.PrbTotUlDist` (5.1.1.2.3, 5.1.1.2.4) | slots            | per bin, the slots with downlink (uplink) symbols whose usage is in the bin. One sample per slot and cell                                |
| KPM5, KPM6 | `TB.TotNbrDlInitial`, `TB.TotNbrDl` (5.1.1.7.1, 5.1.1.7.3)    | transport blocks | codewords of the PDSCHs with UE data that carry new data, and all of them, in the slots of the period                                    |
| KPM7, KPM8 | `TB.TotNbrUlInit`, `TB.TotNbrUl` (5.1.1.7.6, 5.1.1.7.8)       | transport blocks | PUSCHs with new data, and all PUSCHs, counted in the slot of the PUSCH (not of its DCI)                                                  |

Every Janus KPM of the set has a name in the catalogue. The measurements are served at the E2 node level (REPORT style
1).

- **Aggregator.** `e2sm_kpm_slot_aggregator` (`lib/e2/e2sm/e2sm_kpm`) keeps cumulative counters behind the DU
  measurement provider. A thread of its own follows the slot snapshots of the cells by number, as the sampler of E3
  function 17 does, and takes from their header the RBs used, the bandwidth and the transport block counts. It asks the
  scheduler for the summary level of the snapshots, which holds no list. Nothing of it runs on a radio thread.
- **What is counted as used.** The RBs of the PDSCH and PUSCH grants of UEs, as the periodic metrics of the scheduler
  count them. SSB, SIB, RAR, paging, PDCCH, PUCCH, PRACH and reference signals are not counted, so the totals are below
  "for any purpose" of TS 28.552. A slot is a downlink (uplink) slot when the TDD pattern of the cell gives it at least
  one downlink (uplink) symbol; every slot of an FDD cell is both. The header counts every grant of the slot, also those
  beyond the 64 that the grant list of a fuller snapshot holds.
- **Bins.** A distribution has ten bins of 10 % (`kpm_prb_usage_nof_bins`); bin n counts the usage from 10 (n - 1) % up
  to, not including, 10 n %, and bin 10 includes 100 %. E2SM-KPM carries a bin as the label `distBinX`. A report holds
  one record per label of a measurement information item, so a subscriber lists the measurement once with its bins as
  labels (as FlexRIC's KPM monitor does), or once per bin with one label each. The RAN function definition advertises
  the bins as the bin range definition of the measurement. An action definition that states other bin ranges for it, a
  bin above 10, a distribution without a bin label and a label that is not a bin next to bins are refused.
- **Zero cost without a subscription.** The core tells the provider when a stream starts and ends, with its measurement
  names (`e2sm_kpm_meas_provider::start_stream()`, `stop_stream()`). The aggregator becomes a reader of the summary of
  the slot snapshots with the first stream that holds one of these measurements and releases it with the last one, and
  its thread ends. A stream of other measurements holds nothing. Without such a stream the scheduler pays what it pays
  without the KPM core: one relaxed load per slot. No seam is armed for KPM.
- **Report windows.** The counters never reset. The core tells the provider which stream it collects
  (`begin_collection()`, `end_collection()`); the provider reads the counters once per collection and reports the
  difference to the reading of the previous report of that stream. Streams with different report periods thus each
  measure their own period, and all measurements of one report cover the same slots. The first report of a stream covers
  the time since its subscription.
- **A node without a source does not advertise.** The distributions and the transport block counts need the slot control
  plane and the cells (`kpm_function_core_config::slot_control`, `cells`). A core without them neither advertises nor
  admits those measurements. `RRU.PrbTotDl` and `RRU.PrbTotUl` existed before: without the slot control plane, and at
  the UE level, they stay the value of the last periodic metrics of the scheduler.
- **Wiring.** The gNB and DU applications create the core with the slot control plane of the DU scheduler when E2SM-KPM
  is enabled on the E2 agent of the DU or `dapp.e3ap_sctp.kpm` is set. An E2 agent that is created without a core (unit
  tests) creates one without it.
- **Limits.** The usage measurements and the transport block counts sum the cells of the DU, and a cell global identity
  in the action definition does not select a cell, as for the other measurements of the provider. The UE-level usage is
  not measured per slot. The error counts of TS 28.552 5.1.1.7 (`TB.IntialErrNbrDl`, `TB.ErrTotNbrDl`,
  `TB.ResidualErrNbrDl` and the uplink ones) are not part of the Janus set and are not implemented; seam `sched.harq`
  carries the feedback. A report is made at the report period; the granularity period does not split it, as for every
  measurement.

### Measurement labels and test conditions of the DU

A label of an E2SM-KPM measurement information item selects a sub-counter of the measurement; the report holds one
record per label of the item, for the node or, in REPORT styles 2, 4 and 5, for each UE in turn. A label may combine its
fields (a slice and a 5QI, a bin and a slice). The labels that each measurement takes at each level are the Labels
column of the [measurement catalogue audit](kpm_measurement_audit.md); a label with any other field, or noLabel next to
another field, is refused with the cause action-not-supported. The catalogue bounds them: a label that
`e2sm_kpm_metric_defs.h` does not list for a measurement is never admitted. E2 and E3 function 14 serve them from the
one KPM core.

| Labels                                        | Measurements                                                                                                                                               | Source                                                                                                                                                                                     |
| --------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `sliceID`, `fiveQI`, `plmnID`                 | PDCP: `DRB.PdcpSduVolumeDL`, `DRB.PdcpSduVolumeUL`, `DRB.PdcpSduDelayDl`, `DRB.PdcpPacketDropRateDl`, `DRB.PacketLossRateUl`; node and UE level            | the PDCP summaries (seams `pdcp.dl`, `pdcp.ul`) counted per class (5QI, S-NSSAI) of DRB, which the CU-UP states on seam `bearer.identity`                                                  |
| `sliceID`, `fiveQI`, `plmnID`                 | `DRB.UEThpDl`, `DRB.UEThpUl`; node and UE level                                                                                                            | the data bursts that the scheduler counts per UE (volume and time, TS 28.552 5.1.1.3.1): a label selects the UEs that have a DRB of the class that the DU states on seam `bearer.identity` |
| `sliceID`, `fiveQI`, `plmnID`                 | RLC: `DRB.RlcSduTransmittedVolumeDL`, `DRB.RlcSduTransmittedVolumeUL`, `DRB.RlcPacketDropRateDl`, `DRB.RlcSduDelayDl`, `DRB.RlcDelayUl`; node and UE level | the last RLC metrics of each DRB, selected by the class that the DU states on seam `bearer.identity`                                                                                       |
| `distBinX` with `sliceID`, `fiveQI`, `plmnID` | `DRB.PdcpSduDelayDlDist`; node and UE level                                                                                                                | the delay histogram of seam `pdcp.dl`: eight bins with its bucket bounds, in microseconds, advertised as the bin range definition                                                          |
| `sliceID`, `plmnID`                           | `RRU.PrbUsedDl`, `RRU.PrbUsedUl`; node level                                                                                                               | the slice list of the slot snapshots: mean RBs per slot of the PDSCHs (PUSCHs) of each RRM policy member                                                                                   |
| `sliceID` (CU-CP)                             | `SM.PDUSessionSetupReq`, `SM.PDUSessionSetupSucc`; node level                                                                                              | the PDU session counters of the NGAP of the CU-CP, kept per S-NSSAI                                                                                                                        |
| `plmnID` (CU-CP)                              | `RRC.ConnMean`, `RRC.ConnMax`, `RRC.InactiveConnMean`; node level                                                                                          | the RRC connection counts of each DU of the CU-CP: a label selects the DUs whose cells all serve the PLMN, and a DU with cells of that PLMN and another has no value                       |

- **Where.** The DRB labels need seam `bearer.identity`, which the KPM source follows on a DU that runs the CU-UP in its
  process (`kpm_function_core_config::pdcp_seams`): a split DU refuses them. `plmnID` of a DRB measurement is served
  when every cell of the DU serves one PLMN (`kpm_cell_config::plmn`); it then selects all DRBs or none. The slices of
  the scheduler state their own PLMN. A DRB that the DU set up before its KPM core started has no class: no label
  selects it, noLabel counts it.
- **S-NSSAI.** A label or condition without SD selects the S-NSSAI without SD only. The default DRB slice of the
  scheduler (a DRB whose S-NSSAI is no RRM policy member) is selected by no label of `RRU.PrbUsedDl`.
- **Cost.** The DRB classes come from a seam that changes at signalling rate and that the source follows for its life.
  The PDCP counters per class add a map lookup per PDCP summary on the drain worker, only while a stream holds the PDCP
  source. The slice list of the snapshots (grants level) is asked of the scheduler only while a stream with a `sliceID`
  or `plmnID` label of `RRU.PrbUsedDl` or `RRU.PrbUsedUl` exists. The RLC metrics of each DRB are kept at the rate of
  the metrics. Every label is computed at the collection of the report, on the executor of the core.
- **Test conditions.** REPORT styles 3 and 4 evaluate `5QI` (integer; equal, greater than, less than) and `S-NSSAI` (the
  octets of TS 38.413: SST, then SD; equal) on the DRBs that the DU states on seam `bearer.identity`: a UE satisfies the
  condition when one of its DRBs does. In style 3 the one label condition of a measurement other than noLabel selects
  its sub-counter. GBR, AMBR, DL RSRP and RSRQ are not on the DU; the DU measures the UL RSRP relative to the full scale
  of its receiver, not in dBm; IsStat has no source; QCI and IsCatM do not exist in NR.
- **Not served.** QFI (the counters are per DRB), QCI, ARP, bit rate range, MU-MIMO layer, sum, min, max, avg,
  `distBinY`, `distBinZ`, SSB index and the beam and MIMO modes: the reasons are in the label rows of
  [the conformance report](../conformance.md#e2sm-kpm-behaviours). The CU-UP provider serves noLabel only: its PDCP
  metrics state no 5QI and no S-NSSAI, and its E2 agent has no seam drain worker to follow seam `bearer.identity`; on a
  gNB, the DU serves the PDCP measurements with these labels.

**Counters over the period of a report (CU-CP, DU transport block errors).** The CU-CP keeps its counters of TS 28.552
(RRC, NG, PDU session, mobility, paging) since its start, per DU and per AMF, and reports them at its metrics period.
The KPM provider adds the increments of every report to totals that never go down (a DU that leaves takes nothing away),
and each report stream of the core measures the totals since its previous report: a measurement of type CC counts the
events of the granularity period, as TS 28.552 defines it, at the resolution of the metrics period of the CU-CP. The
transport block errors of the DU come the same way from the periodic metrics of the scheduler. A read outside a report
(a test, a debug path) states the totals since the provider started. `e2sm_kpm_collection_benchmark` (NVIDIA Grace,
pinned, 2000 repetitions, median): a report of the CU-CP with its 38 measurements and 8 `sliceID` labels, collected and
encoded, 13.7 us (1157 octets); one metrics report of a CU-CP with 4 DUs and 2 AMFs handed to the provider, 0.8 us, on
the metrics executor.

**`gnb.metrics_json` of E3 function 10 is a debug stream, not a measurement interface.** E3SM-KPM (function 14) is the
measurement interface; the JSON stream stays, by decision of the owner, as the debug view of the complete metrics report
of the gNB, and is not a measurement interface: its content follows the metrics report of the application and has no
schema of its own. Its users:

| User                                                                                                                                                         | What it reads from `gnb.metrics_json`                                                                                                       |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------- |
| Dashboards (subscribers of `gnb.metrics_json`)                                                                                                               | the whole metrics report: per-UE MCS, BLER, SINR, bit rates, the MAC cell metrics, the CU-CP metrics, the resource usage of the application |
| SDK examples (`ocudu-dapp-sdk`): `e3_telemetry_python/record_telemetry.py`, `srs_channel_watch.py`, `e3_srs_dataset/capture_srs_dataset.py`, `e3_mcp_server` | the same report, or parts of it                                                                                                             |

The DU measurement provider fills 20 measurements (PRB availability and use, the distributions of the PRB usage,
transport block counts, throughput, RLC volume, delay and drops). There is no E2SM-KPM measurement in the catalogue of
the node for most of what a dashboard shows. A new consumer of measurements uses function 14. A dashboard can also read
the same JSON report from the metrics WebSocket of the gNB (port 8001).

## The slice policy core

The slice-level PRB quota is one mechanism behind four encodings, none of which is the octets of another, so its core is
typed and not a `ran_function_core`: `ran_functions::slice_policy_service`
(`include/ocudu/ran_functions/slice_policy/slice_policy_service.h`).

| Adapter                               | Encoding                                            | Where                                          |
| ------------------------------------- | --------------------------------------------------- | ---------------------------------------------- |
| E2SM-RC CONTROL style 2 action 6      | RAN parameter tree of control message format 1      | `e2sm_rc_control_action_2_6_du_executor`       |
| E2SM-CCC `O-RRMPolicyRatio`           | configuration structure of control message format 2 | `e2sm_ccc_control_o_rrm_policy_ratio_executor` |
| E3SM-RC control 1 (E3 function 15)    | `E3RC-ControlMessage`                               | `lib/dapp/e3/ran_functions/rc_function.cpp`    |
| Remote command `rrm_policy_ratio_set` | JSON                                                | `rrm_policy_ratio_remote_command`              |

A request is: RRM policy ratio groups, an optional cell (index or NR CGI; none means every cell), an optional target
slot, an optional validity, and the origin for the authority check. The core validates it, converts the ratios into RBs,
submits one actuation per cell to the slot mailbox, and completes the request when the scheduler reported. What a
validity means for the stored configuration of the DU, and the rule that a later control ends an override, are stated in
[../dapp/slot_timing.md](../dapp/slot_timing.md#slice-allocation-end-to-end).

- **Who collects the outcome.** The core has no thread. `poll()` collects the outcomes of the scheduler and completes
  the requests; whoever waits calls it: the E3 agent at its tick, a RIC Control procedure at every timer tick of the E2
  executor (`e2sm_execute_slice_policy`), the remote command in its own loop. A completion may therefore run on the
  thread of another interface, and the adapters only store the outcome there.
- **Stored configuration.** The O-DU high binds the core to its DU manager (`odu::du_slice_policy_store`):
  `du_configurator::handle_rrm_policy_commit()` rewrites the RB limits of the cell configuration on the DU manager
  executor without reaching the scheduler, and `get_rrm_policies()` reads them back.
- **Authority.** `slice_policy_config::e2_authorised`, `e3_authorised` and `local_authorised`. The application sets
  `e3_authorised` from `dapp.e3ap_sctp.rc_control`. There is no per-RIC or per-dApp role yet.
- **Read-back.** `read()` returns the stored limits, the limits last applied without a validity, and the limits of an
  override in force. Over E3 a dApp reads the scheduler state of every slot in `slot.snapshot` and `slice.allocation`.

- **Changes.** `add_change_listener()` reports each change of the limits that the scheduler of a cell has in force, once
  the scheduler applied it: a request without validity, the start of an override, its expiry. The limits in force are
  those of the override, else of the last request without validity, else the configured ones
  (`slice_policy_cell::configured`, which `odu::make_slice_policy_cells()` fills from the cell configuration). A change
  names only the members whose RBs changed, with the limits before (when known) and after, the ratios of the request
  that set them, and the slot of the application. A request that leaves every limit as it was is no change. The changes
  are found in `poll()` and the listeners are called after the core releases its lock; the outcomes of one poll form one
  change, so a request that replaces an override in the same slot is not reported as a return to the limits before both.
  A listener that needs an expiry when no request waits polls the core itself.

### E2SM-CCC REPORT on the change events

`lib/e2/e2sm/e2sm_ccc/e2sm_ccc_report_service.{h,cpp}`. REPORT style 2 (cell-level configuration) upon event trigger
style 1 (upon change) in format 2 (cell-level configuration change), action definition format 2, indication header
format 1 and indication message format 2, for the configuration structure `O-RRMPolicyRatio` and its three attributes
that change at run time: `rRMPolicyMaxRatio`, `rRMPolicyMinRatio`, `rRMPolicyDedicatedRatio`. Event trigger style 2 is
the periodic trigger of format 3, which the periodic REPORT of the cell-level structures serves; see
[E2SM-CCC](e2sm_ccc.md) for both and for the one source of `O-RRMPolicyRatio`. Until the two were joined this service
announced format 2 under style 2.

- **Advertisement.** The RAN function definition names the cells of the DU that the core controls (no longer a
  placeholder cell) and, on the three ratios only, the event trigger style and the REPORT style. `resourceType` and
  `rRMPolicyMemberList` keep CONTROL only: they do not change at run time.
- **Admission.** The trigger may name a cell of the DU and a subset of the three ratios; the action definition a cell,
  `reportType` `change` or `all`, and attributes among the three and `rRMPolicyMemberList`. Anything else is refused:
  another structure, another attribute, node-level triggers, another style or format. A periodic trigger (format 3) goes
  to the periodic service.
- **Report.** The service listens to the core. When an attribute that the trigger names changed for a cell that it
  names, one indication leaves from the E2 executor: header reason `uponChange` with the UTC of the slot of the
  application (RFC 5905 format), message format 2 with, per member that changed, one `O-RRMPolicyRatio` holding the
  member and the attributes that the action asks for (changed ones, or all), the old values when the core knew them,
  change type `modification` (or `addition` for a member that it did not know). The ratios are those of the request;
  configured limits are stated as the smallest ratio that gives their RBs.
- **Any interface.** The change of a quota made over E2SM-RC, E2SM-CCC, E3SM-RC or the remote command is reported alike,
  because it is a change of the core and not of an adapter. While it reports, the service polls the core every 10 ms on
  the E2 executor, so that the expiry of an override is reported when nobody waits for an outcome.
- **Not served.** No report upon subscription (the reason `uponSubscription`), REPORT style 1 (no node-level structure
  changes at run time), the other structures of the cell.
- **E3.** The change event is the source that E3 function 15 (E3SM-RC) would carry as a telemetry; it is not carried
  yet. What it needs: a telemetry identifier and an `E3RC-PolicyChange` type in `e3sm-rc-v1.asn1` (cell, members with
  ratios before and after, applied slot), its codec, admission of a subscription by the function, a listener that queues
  the encoded change for the agent, and the same in the Python schema copy and the SDK.

**E2SM-RC CONTROL style 2 action 6 is slice level.** Before this core the executor configured one UE: it limited the
PDSCH and PUSCH grants of the UE of the control header to the ratios and did not change the quota of any slice. The RAN
parameters of the action are the RRM policy ratio list of TS 28.541 (members by PLMN and S-NSSAI, minimum, maximum and
dedicated ratio); none of them is a limit of a UE. The executor therefore hands the ratios to the slice policy core and
no longer configures the UE. The UE ID of control header format 1 is mandatory, but for this action its value selects
nothing: the quota applies to the slices of the RRM policy members in every cell of the DU. The executor therefore
applies the quota whatever UE the header names, a UE that the DU has, one that is gone (a RIC that tracked a UE before a
re-attach) or one of another identity type, and logs the UE that it does not know. Refusing the action for a stale UE ID
would make a slice-level control depend on a UE that the RIC has to track, which neither the action nor its RAN
parameters ask for. A control message that the action cannot execute (no RRM policy ratio group, a group without members
or without one of its three ratios, a malformed RAN parameter) is answered with the cause `control-message-invalid`, as
the UE-level actions answer a UE that is not there. The text of the specification (clause 8.4.3.6 by the numbering that
the tree cites) is not in the tree; this reading rests on the name of the action and on its RAN parameters, and was not
checked against the clause. `du_configurator::configure_ue_mac_scheduler()` and `du_ue_ric_configuration_procedure` have
no production caller left; they stay because unit tests and test doubles of the DU manager, of E2 and of the remote
commands use them.

**Ratios.** The core requires `dedicated <= minimum <= maximum <= 100`, as the slot mailbox always did. The DU manager
path that E2SM-CCC and the remote command used before ignored the dedicated ratio: a request with a dedicated ratio
above its minimum is now refused on every interface.

### Findings for O-RAN WG3

- **E2SM-RC has no RAN parameter for the slot of a control.** OCUDU adds, to CONTROL style 2 action 6, RAN parameters
  4000000001 to 4000000005 in the control message (target hyper SFN, target SFN, target slot, target relative slots,
  validity slots) and 4000000011 to 4000000014 in control outcome format 1 (applied hyper SFN, SFN, slot, UTC of the
  slot in nanoseconds). They are advertised in the RAN function definition and a RIC that does not use them is served as
  before. **Whether E2SM-RC reserves a range of RAN parameter identifiers for parameters of a vendor could not be
  established:** the text of the specification is not in the tree and is not among the O-RAN specifications that ETSI
  publishes; the ASN.1 module (v1.03, as shipped with FlexRIC) defines
  `RANParameter-ID ::= INTEGER (1..4294967295, ...)` and reserves nothing. The identifiers were chosen far above the
  ranges that the tables of the specification use. If the specification reserves a range, the identifiers move into it
  (`e2sm_rc_slot_param`, one enumeration). Proposal to WG3: standard RAN parameters for the target slot, the validity
  and the applied slot of a control, as E2SM-LLC has in its control messages.
- **E2SM-CCC has no element for the slot of a configuration change.** The control outcome carries an applied time stamp
  only. OCUDU fills it with the UTC of the start of the decision of the slot of the application.

## What "identical semantics" means, and how the tests prove it

For a service model on a core, the two interfaces differ only in the envelope:

| Property      | How it is the same                                                                                                                                         | Proof                                                                                                                                                                                      |
| ------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Advertisement | one `definition()`: the octets of the E2 RAN function item are the `ranFunctionData` of E3, with the same object identifier                                | `kpm_function_core_test.e2_and_e3_advertise_the_same_function`, `llc_function_core_test`                                                                                                   |
| Admission     | one `check()`: what is refused over E2 (RIC Subscription Failure with a cause) is refused over E3 (`invalidRequest` with the text of the core)             | `kpm_function_core_test.requests_that_cannot_be_served_are_refused_on_both_interfaces`, `e2sm_core_adapter_test`, `e3_core_function_test`                                                  |
| Reports       | one collection and one encoding per report of a stream: the octets of the RIC Indication header and message are the two OCTET STRINGs of E3 `protocolData` | `kpm_function_core_test.the_same_subscription_over_e2_and_e3_is_one_collection_and_the_same_octets` (five periods, `nof_collections == 5` for two subscribers), `scheduler_llc_e2_e3_test` |
| Controls      | one request type, one validation, one slot mailbox, one stored configuration: the same quota sent at the same slot is applied at the same slot             | `slice_policy_parity_test` (E2SM-RC, E2SM-CCC, E3SM-RC on three benches started at the same slot: same applied slot, limits, commits and read-back)                                        |
| Outcome       | the slot of the application, in the form of each interface                                                                                                 | the same test: E2SM-RC outcome parameters, E2SM-CCC applied timestamp, E3 `appliedTime`                                                                                                    |

What the interfaces do not share: the period in slots (`timeAlignment`) and the validity and target of a control are
native to E3AP and were added to E2SM-RC as parameters of this node; E2SM-CCC has neither.

## What is on a core, and what is still E2-only or E3-only

| Service                                                                                     | E2                                                       | E3                                    | State                                                                                                                                              |
| ------------------------------------------------------------------------------------------- | -------------------------------------------------------- | ------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| E2SM-LLC REPORT                                                                             | RAN function 5                                           | RAN function 13                       | one core (`llc_service`), its own two adapters; fits the common interface through a wrapper                                                        |
| E2SM-KPM REPORT styles 1 to 5                                                               | RAN function 2 (DU, CU-CP, CU-UP)                        | RAN function 14 (DU)                  | one core, the adapters of the cores. **E3-less on the CU-CP and CU-UP**: those nodes have no E3 agent                                              |
| Slice-level PRB quota                                                                       | E2SM-RC style 2 action 6, E2SM-CCC `O-RRMPolicyRatio`    | RAN function 15 control 1             | one typed core                                                                                                                                     |
| E2SM-RC style 3 action 1, handover; style 4 action 4, RRC Connection Release                | CU-CP                                                    | —                                     | **E2-only**: the CU-CP has no E3 agent and the procedures are not on a core                                                                        |
| E2SM-RC style 2 actions 1, 2, 4, 5 (DRX, SR periodicity, configured grant, CQI table)       | DU, through the gNB-DU initiated UE Context Modification | —                                     | **E2-only**: E3SM-RC 1.0.0 has no UE-addressed control                                                                                             |
| E2SM-CCC REPORT style 2, `O-RRMPolicyRatio`                                                 | the change events of the slice policy core               | not carried by function 15 yet        | **E2-only**, see "E2SM-CCC REPORT on the change events"                                                                                            |
| E2SM-RC REPORT styles 1, 2, 4, 5                                                            | the E2SM-RC function of the CU-CP (RAN function 3)       | RAN function 15, telemetry 1, 2, 4, 5 | one core (`rc_report_function_core`), the report service of the E2 adapter and the E3 adapter of the cores, see "The E2SM-RC REPORT core"          |
| E2SM-RC REPORT style 3, E2 Node Information                                                 | RAN function 3 (DU)                                      | —                                     | **E2-only**, the served cells of the F1 Setup ([conformance_tracking.md](conformance_tracking.md#e2sm-rc-report-style-3))                          |
| E2SM-RC QUERY style 2, UE Information                                                       | RAN function 3 (CU-CP), RIC Query                        | —                                     | `query()` of the REPORT core; **E2-only**: E3AP has no query procedure ([conformance_tracking.md](conformance_tracking.md#e2sm-rc-query-services)) |
| E2SM-RC QUERY style 1, E2 Node Information                                                  | RAN function 3 (DU), RIC Query                           | —                                     | **E2-only**, the cells of the source of REPORT style 3                                                                                             |
| E2SM-RC CONTROL style 255, Multiple Actions Control                                         | DU and CU-CP                                             | —                                     | **E2-only**, the actions of the other styles through their services                                                                                |
| E2SM-DAPP                                                                                   | RAN function of the E2 agents                            | the E3 side is the dApp it relays to  | by construction two-sided, not a core                                                                                                              |
| RAN events and seams (function 17), PHY data (10), ISAC (12), Spectrum (1), management (11) | —                                                        | E3                                    | **E3-only**, see the mapping below                                                                                                                 |

### Seams toward E2

No E2 service model is defined for raw seam records (where O-RAN defines the information elements, they are used). A
seam reaches an xApp through the E2SM that carries its content:

| Seam                                                                                                   | E2SM that carries it                                                                                                                      | State                                                                                         |
| ------------------------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------- |
| `uci.csi_raw`                                                                                          | E2SM-LLC REPORT style 1, Lower Layers Information Copy (CSI)                                                                              | served over E2 and E3                                                                         |
| `rlc.dl_buffer_state`, the lower layers snapshot of the scheduler                                      | E2SM-LLC REPORT style 2 (DL RLC buffer status, DL HARQ statistics, slot time stamp)                                                       | served over E2 and E3                                                                         |
| `fapi.srs`                                                                                             | E2SM-LLC REPORT style 1 (SRS)                                                                                                             | not implemented                                                                               |
| the slot snapshot (summary: PRB usage and transport blocks of the slot)                                | E2SM-KPM measurements: PRB usage totals and distributions, initial and total TB counts                                                    | served over E2 and E3, see "Slot-granularity measurements of the DU"                          |
| the slices of the slot snapshot (grants level)                                                         | E2SM-KPM `RRU.PrbUsedDl` and `RRU.PrbUsedUl` with the labels `sliceID` and `plmnID`                                                       | served over E2 and E3, see "Measurement labels and test conditions of the DU"                 |
| `bearer.identity`, `pdcp.dl`, `pdcp.ul`                                                                | E2SM-KPM DRB measurements with the labels `sliceID`, `fiveQI` and `plmnID`, `DRB.PdcpSduDelayDlDist`, the 5QI and S-NSSAI test conditions | served over E2 and E3 on a DU that runs the CU-UP in its process                              |
| `sched.input` (BSR, PHR), `fapi.crc`, `fapi.uci`                                                       | E2SM-KPM per-UE measurements where TS 28.552 names one                                                                                    | not implemented                                                                               |
| `msg.copy`                                                                                             | E2SM-RC REPORT style 1 (Message Copy)                                                                                                     | served over E2 and E3                                                                         |
| `rrc.procedure`, `ngap.procedure`, `e1ap.bearer`                                                       | E2SM-RC REPORT style 2 (Call Process Outcome) and style 4 (UE Information, RRC state)                                                     | served over E2 and E3                                                                         |
| `ue.identity`                                                                                          | the UE ID of the E2SM-RC reports; E2SM-RC REPORT style 5 (On Demand Report, UE context)                                                   | served over E2 and E3; the identity is also used by LLC and KPM                               |
| `ue.lifecycle`                                                                                         | E2SM-RC REPORT style 4 (L2 state triggers)                                                                                                | not served: the core evaluates the RRC state trigger only; the MAC lifecycle has no RRC state |
| `slot.clock`, `slot.control_applied`                                                                   | the slot time stamp of E2SM-LLC; the control outcomes of E2SM-RC and E2SM-CCC                                                             | served                                                                                        |
| `fapi.dl_tti`, `fapi.ul_tti`, `fapi.ul_dci`, `fapi.tx_data`, `fapi.rx_data`, `fapi.rach`, `seam.stats` | none: no O-RAN E2SM carries FAPI messages                                                                                                 | E3-only (function 17)                                                                         |

## The E2SM-RC REPORT core

`rc_report_function_core` (`include/ocudu/e2/e2sm/rc_report_function_core.h`,
`lib/e2/e2sm/e2sm_rc/rc_report_function_core.cpp`) serves REPORT styles 1, 2, 4 and 5 of **O-RAN WG3 E2SM-RC** from the
seams of the CU-CP. The E2 agent of the CU-CP serves it inside its E2SM-RC RAN function (identifier 3, which keeps its
CONTROL style 3), and the E3 agent of the O-DU as telemetry of RAN function 15
([../dapp/e3_ran_functions.md](../dapp/e3_ran_functions.md#function-15-e3sm-rc)).

| Style                  | Event trigger                                                                                                                                                  | Source                                                                            | Report                                                                                                                         |
| ---------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------ |
| 1 Message Copy         | format 1: message event, NI message (NG, Xn, F1, E1; procedure code and type of message optional) or NR RRC message (class and message ID), direction optional | seam `msg.copy`                                                                   | header format 1 with the condition, message format 1: 2 NI Message or 3 RRC Message (the encoded message), 4 UE ID             |
| 2 Call Process Outcome | format 2: call process type and breakpoint                                                                                                                     | seams `rrc.procedure`, `ngap.procedure`, `e1ap.bearer`, at the end of a procedure | header format 1, message format 2: the UE ID with 1 Current UE ID, 3 Current RRC State, 6 Cell Global ID                       |
| 4 UE Information       | format 4: UE information change, RRC state (connected, idle, any)                                                                                              | the end of an RRC setup or reestablishment (connected) and the RRC release (idle) | header format 1 with the condition, message format 2: the UE ID with 202 RRC State Changed To                                  |
| 5 On Demand Report     | format 5                                                                                                                                                       | the UEs that the core knows, once at the start of a subscription                  | header format 1, message format 5: 1 UE Context Information, a LIST of one STRUCTURE per UE (UE ID, C-RNTI, RRC state, NR CGI) |

- **Advertised = implemented.** The definition of the core lists the four event trigger styles (format N for style N),
  the call process types of style 2 with their breakpoints, and the four REPORT styles with their RAN parameters; the
  E2SM-RC packer of the CU-CP registers each style with its event trigger style through `add_report_style()`, as the DU
  registers style 3, and adds the call process types. An action is handed to the core when the core admits it, and to
  the source of style 3 otherwise.
- **QUERY style 2, UE Information.** The core also answers the UE Information query of the RIC Query procedure
  (`query()`, query header format 1, definition format 1, outcome format 2) from the UEs that it tracks, with RAN
  parameters 1 Current UE ID, 3 Current RRC State and 6 Cell Global ID. It reads the query on the caller's thread and
  answers on its own, which holds the UEs; a query that finds the queue full, or that the core does not reach before it
  stops, is refused with information unavailable
  ([conformance_tracking.md](conformance_tracking.md#e2sm-rc-query-services)).
- **Teardown.** A REPORT action of the core runs through the report service of the E2 adapter: when `subscribe()`
  refuses an action that `check()` admitted, the service calls `end_reports()` and the E2 node sends RIC Subscription
  Modification Required or Delete Required. When the E2 node removes the action (RIC Subscription Delete, Delete
  Required, removal of the RIC), the service is destroyed, which removes the subscription from the core and, for the
  last style-1 subscription, disarms `msg.copy`. Style 1 is listed only when the node is configured to copy messages
  (`e2.e2sm_rc_message_copy`, `dapp.e3ap_sctp.message_copy`). A condition that the core does not evaluate (associated UE
  information, UE events, an interface identifier, an RRC state trigger other than the RRC state, an LTE RRC message) is
  refused at admission, over E2 with a RIC Subscription Failure and over E3 with `invalidRequest` or
  `unsupportedIdentifier`.
- **UE ID.** `UEID-GNB`: the AMF UE NGAP ID (zero before the AMF assigned one), the GUAMI with the PLMN of the CU-CP,
  the gNB-CU UE F1AP ID and the gNB-CU-CP UE E1AP ID when the seams stated them, and the RAN UE ID, which is the CU-CP
  UE index: the key on which every seam of the node joins.
- **Threads.** The core taps the seam drain worker of the process. The tap queues the records (1024 at most; more are
  dropped and counted) and a thread of the core updates the identities of the UEs, evaluates the conditions, encodes the
  indications and hands them to the sinks. Nothing of it runs on the thread of the CU-CP or on the drain worker beyond a
  copy into the queue.
- **Cost.** The core keeps `ue.identity`, `rrc.procedure`, `ngap.procedure` and `e1ap.bearer` armed while it exists: a
  few records per UE procedure on the CU-CP executor, 40 ns each. `msg.copy` is armed only while a style-1 subscription
  exists ([../dapp/seams.md](../dapp/seams.md#cost)).
- **Wiring.** The gNB creates the core and the seam drain worker before the CU-CP when `e2.enable_cu_cp_e2` and
  `e2.e2sm_rc_enabled` are set, hands the core to the E2 agent of the CU-CP, and hands the core and the worker to the
  O-DU, whose E3 agent serves the core with `dapp.e3ap_sctp.rc_reports`. Without the E2 agent of the CU-CP, the O-DU
  makes a core for its E3 agent alone. A split CU-CP (`ocucp`) has no seam drain worker and serves no REPORT.

### Findings for O-RAN WG3 (REPORT services)

- **The text of E2SM-RC is not in the tree.** The RAN parameter identifiers of Section 8.2 (style 1: 2, 3, 4; style 2:
  1, 3, 6; style 4: 202; style 5: 1) are those that the open-source reference implementation of the RIC side (FlexRIC,
  `rc_data_ie.h`, "8.2.x RAN Parameters for Report Service Style x") lists; they were not checked against the clauses.
- **Call process types.** Style 2 reports at a breakpoint of a call process type. The types that E2SM-RC defines are
  those of the INSERT and POLICY services; none names the RRC, NGAP and E1AP procedures of a UE in the CU-CP. The core
  lists its own (12 procedures, each with a successful and an unsuccessful breakpoint) in the RAN function definition,
  which an xApp reads. Proposal: standard call process types for the UE-associated procedures of the CU-CP, so that Call
  Process Outcome is portable.
- **Indication message format 4 is empty in the E2SM v05.00 grammar** (the alternative is `NULL`), while implementations
  of earlier versions serve style 5 with format 4 (UE and cell information lists). The core uses format 5 (the requested
  RAN parameters). The members of the UE structure of UE Context Information are not defined by the grammar; the core
  describes its own in the RAN function definition.
- **GUAMI and AMF UE NGAP ID are mandatory in `UEID-GNB`**, so a UE that has no NG context yet (RRC Setup Request, RRC
  Setup) cannot be identified correctly; the core states zero. A RAN UE ID alone is valid in the other choices of `UEID`
  only.
- **A truncated copy is not a message.** E2SM-RC has no field for the length of a copied message or for a partial copy;
  the core does not report a message longer than its copy (8128 octets).

## Counters of the RAN functions

`ran_functions::function_counter_table` (`include/ocudu/ran_functions/function_counters.h`) holds one table per process
for the E2 agents and the E3 agent. Its rows are keyed by interface, RAN function, peer and subscription:

| Row                                                                                                | Counts                                                                 | Who counts                                                                                                                                                                                                                                                                                                 |
| -------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| subscription (E2: RIC Requestor ID, RIC Instance ID; E3: dApp identifier, subscription identifier) | indications sent, indications dropped                                  | E2: the E2 transport for every indication it sends or drops (queue full, stale, deleted subscription, association down), and the report service for a report that did not reach the E2 executor; E3: the agent for every indication it sends or drops, and the sink for a report that the function dropped |
| controls of one peer to one function                                                               | controls executed, controls refused, slot of the last executed control | E2: the RIC control procedure, also for a control refused before the service model; E3: the agent, also for a control refused before the function                                                                                                                                                          |

A subscription row lives as long as its subscription; a modification keeps it, so its counts go on. The rows of controls
are bounded to 256 (the oldest goes). The slot comes from the outcome of the control: the slice policy core and the
generic cores report the slot at which the scheduler applied it. Nothing of the table runs on a radio thread; a count is
one relaxed atomic increment for an indication and one short lock for a control.

The management inventory (`E3SM-OCUDU-DAPP-MGMT`, `InventoryResult.ranFunctionCounters`) carries the table, which the E3
agent hands to the connection registry; `dappctl inventory` prints it and the Python client returns it. The global
counters of the agents (`e3ap_sctp_server::metrics()`) and of each core (`ran_function_core::counters()`) stay as they
were.

**Snapshot queue of function 17.** `queue_snapshots` stays 32. A snapshot copy is 40392 bytes (`sizeof(slot_snapshot)`),
so the queue holds at most 1.23 MiB per subscription to the slot snapshot stream; 1024 would hold 39.4 MiB. The drops
that were measured (a client that sleeps 2 ms per indication received 8348 of 60000 snapshots at 2000 slots per second)
come from a consumer slower than the stream, which loses the same share whatever the depth of the queue; a deeper queue
only absorbs a pause, and 32 snapshots are 16 ms at 2000 slots per second. No measurement here showed a pause that 32
does not absorb, so the depth was not raised.

## Cost

Measured on the GH200 `ds6g` (72 Neoverse-V2 cores, shared; load average 1.3 to 3.6), Release build, with the method of
the performance report of the convergence work: base and new alternate within a round, the order reverses every round,
11 rounds, docker `--cpuset-cpus=40-47`, `taskset` to cores 42 to 45; median [interquartile range] in nanoseconds per
slot. "Base" is `727b7c3b2b`. Nothing is subscribed in either tree.

| Benchmark                                                                   | Statistic | Base                 | This work            |
| --------------------------------------------------------------------------- | --------- | -------------------- | -------------------- |
| Scheduler, TDD, 32 UEs, DL (`scheduler_multi_ue_benchmark -R 5000`)         | p50       | 16032 [16000..16128] | 16096 [16001..16160] |
|                                                                             | p99       | 26880 [26816..27072] | 27008 [26848..27072] |
| Scheduler, TDD, 32 UEs, DL + UL (`-R 5000 -B 100000`)                       | p50       | 16384 [16352..16512] | 16512 [16480..16544] |
|                                                                             | p99       | 47233 [46592..47456] | 46880 [46656..47328] |
| Scheduler, no UE, SSB + SIB (`scheduler_no_ues_benchmark -R 20000`)         | p50       | 512 [512..544]       | 512 [512..544]       |
| Scheduler, no UE, SSB + SIB + RACH                                          | p50       | 1760 [1760..1792]    | 1761 [1760..1792]    |
| DU high, DL, 1 UE, RLC UM (`du_high_benchmark -R 3000`)                     | p50       | 70688 [70560..70848] | 70689 [70496..70784] |
|                                                                             | p99       | 79265 [78913..79841] | 79584 [78944..79873] |
| Scheduler, 32 UEs in a slice, limits never changed (`-R 5000 -s 100000000`) | p50       | 28225 [28160..28576] | 28192 [28096..28384] |
| Scheduler, 32 UEs in a slice, limits changed every slot (`-s 1`)            | p50       | 28544 [28320..28672] | 28544 [28288..28897] |
| Slice reconfiguration request of that benchmark                             | p50       | 128 [128..128]       | 128 [128..128]       |

- **Equal within noise** in every row by the rule of that report (overlapping ranges, or medians within one 32 ns clock
  tick or 1 %). The largest difference of a median is the DL + UL scheduler, +128 ns (+0.8 %), with ranges that touch;
  this is the row that exercises the one change on a radio path, the second ring that keeps the final PUSCH RB count of
  each slot (one store per slice and slot). It was not isolated further.
- **The KPM core is not on a radio path.** It reads the measurement provider, which the periodic metrics of the
  scheduler and of the RLC feed as before. Time of one report period of the core with a scripted provider and two
  measurements, 20000 periods, five runs on the same cores (`kpm_function_core_test`,
  `DISABLED_cost_of_a_report_period_with_one_and_with_two_interfaces`): **1.50 to 1.54 µs with a subscriber on E2, 1.33
  to 1.34 µs on E3, 1.83 to 1.86 µs with both**, against 0.03 µs for the timers alone. The collection counter is 20000
  in each case: the second interface adds its delivery (0.3 µs), not a second collection. The benchmarks of the
  scheduler and of the DU high have no metrics path, so "KPM subscribed" cannot change their slot time and was not run
  as a variant.
- **Slot-granularity KPM measurements.** Same method, 11 rounds. "Subscribed" reproduces on the scheduler what a
  subscription to these measurements holds (`OCUDU_BENCH_OBSERVE=kpm`): a reader of the slot snapshot of the cell at the
  summary level. "Before the fix" is the first version of these measurements (`6e06465dd9`), whose subscription read the
  full snapshot and armed the seam `sched.harq`. Series `quiet_*`, run on a quiet host (load average 1.3 to 1.4, no
  other container) after the series under the load of a parallel build had shown wider ranges:

  | Benchmark                                        | Statistic | Nothing subscribed   | Subscribed           | Before the fix, subscribed |
  | ------------------------------------------------ | --------- | -------------------- | -------------------- | -------------------------- |
  | Scheduler, 32 UEs, DL (`-R 5000`)                | p50       | 16096 [16000..16160] | 16224 [16096..16288] | 19136 [19136..19488]       |
  |                                                  | p99       | 26848 [26816..26944] | 27040 [26912..27232] | 30784 [30593..30976]       |
  | Scheduler, 32 UEs, DL + UL (`-R 5000 -B 100000`) | p50       | 16448 [16352..16512] | 16513 [16416..16608] | 19936 [19808..20160]       |
  |                                                  | p99       | 46752 [46432..46944] | 46944 [46721..47456] | 53696 [53281..53984]       |
  | DU high, DL, 1 UE (`du_high_benchmark -R 3000`)  | p50       | 71137 [71072..71233] | 71168 [71073..71328] | 71808 [71649..71840]       |
  |                                                  | p99       | 80609 [79904..81537] | 80705 [78913..81760] | 82401 [81441..83072]       |

  With a subscription the slot time is now **equal within noise** to the slot time without one (medians within 128 ns,
  0.8 %, with overlapping ranges); before the fix the subscription cost **+3.0 to +3.5 µs per slot at the median with 32
  UEs (+19 to +21 %)** and +0.7 µs with one UE on the DU high. Where it went, measured before the fix with a reader of
  each level and of the seam alone (series `detail_*`, load average 7.7 to 10.9, 32 UEs, DL, p50): the rows of the UEs
  of the snapshot cost +2.9 µs, the seam `sched.harq` +0.5 µs, the header, slices and grants +0.1 to +0.2 µs. The rows
  need the link adaptation of every UE (`calculate_dl_mcs()`, `calculate_ul_mcs()`), which the measurements never read.
  The fix: a reader states the level of the snapshot that it needs and the scheduler writes the highest level that a
  reader of the cell needs (`slot_snapshot_detail`, [../dapp/slot_timing.md](../dapp/slot_timing.md)); the transport
  block counts that came from the seam are now in the header, so these measurements read the summary only and arm no
  seam. A reader of the full snapshot (E3 function 17 with `snapshotUes`) still pays the rows: 18944 [18752..19200] in
  the same series. The aggregator runs on its own thread and was not timed.

- **Cost of a slice control before the scheduler has it** (decoding, validation, submission to the mailbox; 300
  controls, five runs, `DISABLED_cost_of_a_slice_control_on_each_path`): the core alone 0.25 µs; E3SM-RC 1.5 to 1.7 µs;
  E2SM-RC, from the octets of the control message, 3.2 to 3.4 µs; E2SM-CCC 7.6 to 8.4 µs, a figure that includes one
  slot of the test scheduler. None of this runs on a radio thread. On the scheduler thread a control is one actuation of
  the mailbox, whose cost the two slice rows above show unchanged.
- **Not measured**: the E2 control-to-applied-slot latency against a RIC, and the cost of the KPM collection of the real
  DU provider with many UEs.

## Tests

| Test                                                                           | What it shows                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| ------------------------------------------------------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ran_function_core_test` (`octet_pair_test.*`)                                 | the container codec: equal to the E3SM-LLC containers, truncations, extension additions                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `ran_function_core_test` (`e3_core_function_test.*`)                           | the E3 adapter over a scripted core: advertisement, octets of a subscription, slot grid, radio time, refusals, loss of the oldest report, modification without a repeated report, controls with target and validity, outcome during the call and from another thread, cause mapping, authority, a core that never answers                                                                                                                                                                                                                                  |
| `ran_function_core_test` (`llc_function_core_test.*`)                          | the Lower Layers Control core through the interface: the same octets as its own E3 adapter                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `e2sm_core_adapter_test`                                                       | the E2 adapter on a DU E2 agent with a scripted RIC and a scripted core: E2 Setup, subscription octets, indications from the E2 executor, deletion, subscription failures with cause, control acknowledge with outcome, control failure with cause and outcome, an agent that stops before the outcome                                                                                                                                                                                                                                                     |
| `scheduler_slice_policy_test`                                                  | the slice policy core on the scheduler test bench behind its three adapters: the same quota over E2SM-RC, E2SM-CCC and E3SM-RC applied at the same slot with the same limits, stored configuration and read-back; a target slot over E2SM-RC and E3; stored configuration only after `applied`; a missed target; a timed override and its expiry; a control without validity that ends an override, also when it repeats the stored values; refusals; authority; the default slices; the PUSCH RBs of a slice                                              |
| `e2_ric_control_procedure_test` (`slice_quota_*`)                              | E2SM-RC CONTROL style 2 action 6 against a scripted core: the request of the core, target and validity parameters, inconsistent targets, the outcome with the applied slot, a missed target, an outcome that arrives ticks later                                                                                                                                                                                                                                                                                                                           |
| `scheduler_slice_policy_test` (`a_change_is_reported_*`, `e2sm_ccc_reports_*`) | the change events of the slice policy core on the scheduler test bench: one per applied change with the limits before and after, none for a repeated request, the start and the expiry of an override, no call after removal; E2SM-CCC REPORT: the definition with the cells of the DU and the report on the three ratios, refusals, the octets of an indication for a change made over E2SM-CCC and over E3SM-RC, the expiry of an override reported by the polling of the service                                                                        |
| `e2sm_ccc_control_executor_test`                                               | the `O-RRMPolicyRatio` executor against a scripted core                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `du_high_test` (`du_high_rrm_policy_tester.*`)                                 | the remote command through the core on a real DU high: the grants obey the quota and the stored configuration of the DU manager follows                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `scheduler_kpm_slot_measurements_test`                                         | the KPM core of a DU on the scheduler test bench, three UEs with downlink and uplink traffic and retransmissions: the usage totals, the bins and the transport block counts of each report against the results of the scheduler for the slots of its period; two streams with different periods; no snapshot written and no seam armed before the first and after the last stream that asks for them, and after the core goes; the same octets over E2 and E3 from one collection; advertisement and admission with and without each source; the bin rules |
| `rc_report_function_core_test`                                                 | the E2SM-RC REPORT core behind a CU-CP E2 agent and the E3 adapter: the REPORT part of the E2SM-RC definition equal to that of the core and of function 15, the same octets over E2 and E3 for a copied message, conditions on NI and RRC messages and on the direction, no report of a truncated copy, the call process outcome at its breakpoint with the E1AP and NGAP identifiers, the RRC state changes with their conditions, the on-demand report of the UEs, refusals, style 1 only with the configuration                                         |
| `kpm_function_core_test`                                                       | the KPM core behind a DU E2 agent and the E3 adapter: the same advertisement, one collection and the same octets over E2 and E3 for five report periods, the octets of the collector of the E2 agent, streams, refusals on both interfaces, the DU provider                                                                                                                                                                                                                                                                                                |
