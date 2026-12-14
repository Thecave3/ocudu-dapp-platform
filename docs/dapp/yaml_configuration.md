<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# dApp YAML / CLI configuration reference

Guided path: the [step-by-step tutorial series](README.md#start-here) walks every workflow this reference covers.

Working version **v1**. The same schema is shared by dynamic, split-8, and split-7.2 DU front-ends. Fields are validated
by `dapp_config_validator` before service construction. Absence of the entire `dapp:` block leaves the modem path
unchanged.

## Root `dapp:` fields

| Key                                                                                                  | Type                           | Default / notes                                                                                                                                                                                      |
| ---------------------------------------------------------------------------------------------------- | ------------------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `catalog_root`                                                                                       | path                           | Root of approved artifacts; **required whenever a `dapp:` block exists**                                                                                                                             |
| `native_preflight_helper`                                                                            | path                           | Absolute preflight binary; **required whenever a `dapp:` block exists**. Not group/other-writable. Owner must be root or the gNB euid; **root may use a developer-owned helper** (e.g. under `sudo`) |
| `native_preflight_timeout_ms`                                                                        | u32 (ms)                       | Default 500 (1..60000); do not raise for qualification evidence                                                                                                                                      |
| `package_manifests`                                                                                  | list of relative paths         | Catalog-relative manifest names only                                                                                                                                                                 |
| `initial_instances`                                                                                  | list                           | ≤64; each names a listed manifest                                                                                                                                                                    |
| `package_signature_mode`                                                                             | `required` \| `allow_unsigned` | Production: `required`                                                                                                                                                                               |
| `package_trust_store`                                                                                | absolute path                  | Required when mode is `required`                                                                                                                                                                     |
| `minimum_trust_policy_epoch` (default **1**; **must be 0** with `allow_unsigned` and no trust store) | u64                            | Nonzero with required signatures                                                                                                                                                                     |
| `max_transactions`                                                                                   | u32                            | Default 4096 (1..65536); retained idempotent management transactions                                                                                                                                 |
| `max_queued_jobs`                                                                                    | u32                            | Default 64 (1..4096); queued dApp management jobs                                                                                                                                                    |
| `max_retained_jobs`                                                                                  | u32                            | Default 1024 (1..65536); retained dApp management job records                                                                                                                                        |
| `max_scheduler_ul_prbs_avoided`                                                                      | u32                            | Cap on Class-B avoid mask width; zero disables this authority                                                                                                                                        |
| `pusch_route_slots`                                                                                  | u32                            | Default 1 (1..8); instances each Class-A PUSCH hook (channel estimator, equalizer, receiver) can hold at once for per-UE routing over E3 ([pusch_routing.md](pusch_routing.md))                      |
| `scheduler_evaluation_only`                                                                          | bool                           | Measure Class B without authority (validate, then discard)                                                                                                                                           |
| `scheduler_allow_mcs`                                                                                | bool                           | Commit Class-B MCS intents for newTx                                                                                                                                                                 |
| `scheduler_allow_prb_limits`                                                                         | bool                           | Commit min/max PRB limits                                                                                                                                                                            |
| `scheduler_allow_prb_preference`                                                                     | bool                           | Soft PRB start/length preferences                                                                                                                                                                    |
| `scheduler_allow_prb_assignment`                                                                     | bool                           | Hard multi-UE PRB assignments (needs free-VRB snapshot)                                                                                                                                              |
| `scheduler_allow_tpc`                                                                                | bool                           | UL TPC command overrides                                                                                                                                                                             |
| `scheduler_allow_layers`                                                                             | bool                           | Layer/RI overrides                                                                                                                                                                                   |
| `scheduler_allow_beam`                                                                               | bool                           | Per-UE DL beam identifier overrides (`INTENT_BEAM_V1`)                                                                                                                                               |
| `scheduler_max_beam_id`                                                                              | u16                            | Optional upper bound on Class-B `beam_id` overrides (0 = unbounded)                                                                                                                                  |
| `scheduler_max_mcs_delta_from_host`                                                                  | i16                            | Default 28 (0..28); max \|dApp−host\| MCS when host LA valid                                                                                                                                         |
| `class_c_process_*`                                                                                  | see below                      | Supervised worker limits                                                                                                                                                                             |
| `portable_e3_data`                                                                                   | optional block                 | Bounded host store behind every E3 data path (auto-enabled by the SCTP carriers)                                                                                                                     |
| `quiet_*`                                                                                            | see below                      | Duty bounds for quiet intents                                                                                                                                                                        |
| `local_e3`                                                                                           | optional block                 | Credentialed same-host management socket                                                                                                                                                             |
| `e3ap_sctp`                                                                                          | optional block                 | E3AP endpoint over SCTP, on the grammar shared with libe3 (out-of-process dApps, dashboards); see [e3_alignment.md](e3_alignment.md)                                                                 |
| `telemetry_*_min_interval_ms` / `telemetry_*_hard_floor_ms`                                          | u32                            | Publication floors for the upper-PHY telemetry streams (exact keys below)                                                                                                                            |

There is **no** `scheduler_deadline` YAML key: the Class-B complete boundary (typically 100 µs) is a host default in the
service configuration, not an operator knob.

Class-A **soft** equalizer/CE wall budgets are also **host factory defaults** (not YAML keys today): see
[quickstart.md](quickstart.md) § Class-A equalizer health under UL traffic for the authoritative numbers (demodulator
2000 µs, channel estimator 800 µs, 8-consecutive-miss latch) and the `dmrs.reserved[0]` convention.

Class-B allow flags map into ABI `allowed_output_flags` (subset of `OCUDU_DAPP_SCHEDULER_ALLOW_KNOWN_MASK_V1`). The host
invoke path must accept those known bits; an older gate that only permitted avoid-mask rejects MCS/PRB/TPC as
`INVALID_INPUT` and records `class_b.policy.fallbacks`. Hard PRB assignment additionally requires a post-retx free-VRB
mask on the input. Reference package algorithms and defaults: `ocudu-dapp-sdk/docs/class_b_scheduler_baseline.md`.

Topology-derived lane counts (`nof_pusch_lanes`, SRS, scheduler) are filled by the DU factory from cell configuration;
operators normally do not hand-edit them.

## `initial_instances[]`

| Key                    | Values                          | Notes                                   |
| ---------------------- | ------------------------------- | --------------------------------------- |
| `package_manifest`     | relative path                   | Must appear in `package_manifests`      |
| `placement`            | `in_process` / `out_of_process` | Must match signed manifest              |
| `backend`              | `cpu` / `cuda` / …              | Must match manifest + host              |
| `target`               | `shadow` \| `active` only       | No other startup targets                |
| `lifecycle_timeout_ms` | positive                        | Per prepare/arm/shadow/activate/cleanup |

Startup is synchronous, all-or-nothing, **before** E3 ingress. Failure unwinds every selected instance in reverse.

## `local_e3`

| Key                  | Notes                                               |
| -------------------- | --------------------------------------------------- |
| `socket_path`        | Filesystem path for the AF_UNIX management endpoint |
| `allowed_uid`        | Optional peer UID restriction                       |
| `request_timeout_ms` | Client/server request bound                         |

Without `local_e3`, embedded management may be unavailable for external clients even if `ENABLE_E3` is compiled.

## `e3ap_sctp`

| Key                                     | Default           | Notes                                                                                                                                                                                                                                                                                                                                                                                                                                                                         |
| --------------------------------------- | ----------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `bind_address`                          | `127.0.0.1`       | Literal IPv4/IPv6 address. Anything but loopback exposes the agent to the network; add an external boundary first                                                                                                                                                                                                                                                                                                                                                             |
| `port`                                  | `36423`           | SCTP port                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `allowed_peers`                         | empty (admit all) | Literal peer addresses admitted after accept                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `maximum_associations`                  | 8                 | Concurrent dApp associations                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `maximum_subscriptions_per_association` | 8                 | Data-profile subscriptions one association may hold (1..1024)                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `idle_timeout_ms`                       | 30000             | Close quiet associations (1 s..1 h)                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| `setup_timeout_ms`                      | 5000              | Close associations that never complete E3 setup                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `maximum_subscriptions_per_dapp`        | 16                | Subscriptions per association                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `ran_identifier`                        | `ocudu-gnb`       | `ranIdentifier` in setup responses (≤64 bytes)                                                                                                                                                                                                                                                                                                                                                                                                                                |
| `ran_events`                            | `true`            | Serve RAN function 17 (`E3SM-OCUDU-RAN-EVENTS`): the RAN seams and the slot snapshot. Nothing is observed until a dApp subscribes                                                                                                                                                                                                                                                                                                                                             |
| `indication_period_us`                  | 1000              | Longest an object published by the RAN waits in the E3 agent before it is sent to a subscribed dApp (100 µs..100 ms). The agent ticks at this period only while a dApp holds a subscription; an endpoint without subscriptions ticks every 5 ms                                                                                                                                                                                                                               |
| `seam_poll_period_us`                   | 1000              | Period of the seam drain worker that feeds RAN function 17 (100 µs..100 ms)                                                                                                                                                                                                                                                                                                                                                                                                   |
| `llc`                                   | `true`            | Serve RAN function 13 (`E3SM-LLC`): the REPORT services of O-RAN E2SM-LLC (DL RLC buffer status, DL HARQ statistics, slot time stamp, CSI copy). Nothing is collected until a dApp or an xApp subscribes. See [../e2/e2sm_llc.md](../e2/e2sm_llc.md)                                                                                                                                                                                                                          |
| `llc_control`                           | `false`           | Accept the CONTROL services of RAN function 13: any dApp on this endpoint may take DL logical channels (data radio bearers) of UEs from the scheduler of the DU and send their DL grants slot by slot. Without it function 13 lists no CONTROL style. See [../e2/e2sm_llc.md](../e2/e2sm_llc.md#the-control-services)                                                                                                                                                         |
| `llc_delegation_timeout_slots`          | 200               | Slots without an executed grant of the controller after which the DU takes the delegated channels of a UE back (0: never; 0..1000000). One core serves E2 and E3: with both authorities the shorter watchdog and the longer lead hold                                                                                                                                                                                                                                         |
| `llc_minimum_lead_slots`                | 2                 | Smallest distance between the arrival of a control of RAN function 13 and the first slot that it names (1..20480)                                                                                                                                                                                                                                                                                                                                                             |
| `kpm`                                   | `true`            | Serve RAN function 14 (`E3SM-KPM`): the REPORT services of O-RAN E2SM-KPM, from the KPM core that the E2 agent of the DU also serves. Nothing is collected until a dApp or an xApp subscribes. The measurements need the scheduler and RLC metrics of the DU (`metrics.layers`)                                                                                                                                                                                               |
| `rc_control`                            | `false`           | Serve RAN function 15 (`E3SM-RC`): any dApp on this endpoint may set the PRB quota of slices at a target slot                                                                                                                                                                                                                                                                                                                                                                 |
| `rc_reports`                            | `false`           | Serve the REPORT services of O-RAN E2SM-RC through RAN function 15: Call Process Outcome, UE Information and On Demand Report, and Message Copy with `message_copy`. One core serves them to the E2 agent of the CU-CP and to dApps ([../e2/ran_function_core.md](../e2/ran_function_core.md#the-e2sm-rc-report-core))                                                                                                                                                        |
| `message_copy`                          | `false`           | Offer copies of the RRC, F1AP, NGAP, E1AP and XnAP messages of the CU-CP as encoded: stream `msg.copy` of RAN function 17 and, with `rc_reports`, E2SM-RC REPORT style 1. The copies carry UE identities and NAS messages ([security_model.md](security_model.md#message-copies))                                                                                                                                                                                             |
| `rc_minimum_lead_slots`                 | 2                 | Smallest distance between the arrival of a control of RAN function 15 and its target slot (1..20480)                                                                                                                                                                                                                                                                                                                                                                          |
| `isac`                                  | `true`            | Serve RAN function 12 (`E3SM-ISAC`): the sensing products of the uplink grid and of the SRS channel estimates                                                                                                                                                                                                                                                                                                                                                                 |
| `isac_default_interval_us`              | 100000            | Interval between two records of a sensing product when a subscription states none (0: every observation)                                                                                                                                                                                                                                                                                                                                                                      |
| `isac_hard_floor_interval_us`           | 0                 | Shortest interval between two records of a sensing product that a subscription may ask for                                                                                                                                                                                                                                                                                                                                                                                    |
| `isac_tasks`                            | `false`           | Let dApps set the sensing tasks of RAN function 12: quiet windows and the sensing-slot schedule. Any dApp on this endpoint may then set them, within the budget below                                                                                                                                                                                                                                                                                                         |
| `isac_minimum_lead_slots`               | 2                 | Smallest distance between the arrival of a sensing task and the slot at which the scheduler takes it up (1..20480)                                                                                                                                                                                                                                                                                                                                                            |
| `isac_air_lead_slots`                   | 8                 | Smallest number of slots before its target at which a task is handed to the scheduler (0..1024), so that the target is the first quiet slot on the air. The RAN uses the largest of this value and of the distance between the decision of an uplink grant and its slot on the air that the scheduler of the cell states (its largest k2, plus the NTN offset): a value below that distance is raised, not trusted. The lead that results is advertised as `minimumLeadSlots` |
| `isac_budget_window_slots`              | 100               | Slots over which the share of the uplink that sensing tasks mute is counted (1..10240)                                                                                                                                                                                                                                                                                                                                                                                        |
| `isac_maximum_muted_permille`           | 100               | Largest share of the uplink RBs of a budget window that sensing tasks may mute, in thousandths (0..1000)                                                                                                                                                                                                                                                                                                                                                                      |
| `isac_maximum_quiet_prbs`               | 16                | Largest number of RBs that a quiet window may mute in one slot (0..275)                                                                                                                                                                                                                                                                                                                                                                                                       |
| `spectrum_sm`                           | `false`           | Serve RAN function 1, the Spectrum service model of the OpenAirInterface dApp framework, over function 12. Creates the POSIX shared memory object `/e3_l2_sensing`; its controls need `isac_tasks`                                                                                                                                                                                                                                                                            |
| `data_channel`                          | `true`            | Serve the E3 data channel: the local socket on which dApps of this host collect the descriptors of their shared regions ([e3_data_channel.md](e3_data_channel.md)). `false`: neither `dataChannel` nor `byReference` is granted and every dApp is served in band                                                                                                                                                                                                              |
| `data_channel_path`                     | empty             | Address of the data channel socket. Empty: an abstract address of the network namespace of the gNB (`@ocudu-e3-data-<pid>-<random>`), reachable by dApps in that namespace. A path in the file system (for example `/run/ocudu-e3/data.sock`) serves dApps in other containers that mount its directory **at the same path**. The gNB refuses to start on a path where another process listens, replaces a socket file that nobody listens on, and removes its own at exit    |
| `data_channel_mode`                     | `"0660"`          | File mode of a socket in the file system, octal. It decides who can _connect_; the token decides who is _served_                                                                                                                                                                                                                                                                                                                                                              |
| `data_channel_uid`                      | absent            | User that a peer of the data channel must run as (`SO_PEERCRED`). Absent: every user that can reach the socket and presents a valid token                                                                                                                                                                                                                                                                                                                                     |
| `shared_region_rows`                    | 8                 | Rows of a shared region (1..64). Each row holds one object of up to the largest payload (4 MiB): a region is `rows` x 4 MiB                                                                                                                                                                                                                                                                                                                                                   |
| `shared_region_row_retention_us`        | 1000              | Shortest time for which a row keeps an object (0..1 s); stated to the dApp as `leaseExpiryNs`. It bounds the rate of by-reference objects of a region to `rows / retention`. Zero: no guarantee, no bound                                                                                                                                                                                                                                                                     |
| `shared_region_budget_mib`              | 128               | Memory of all shared regions together (1..1024). A subscription beyond it is refused with `resourceExhausted`                                                                                                                                                                                                                                                                                                                                                                 |
| `shared_regions_per_dapp`               | 8                 | Shared regions one dApp may hold (1..64)                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `shared_region_budget_per_dapp_mib`     | 64                | Memory of the shared regions one dApp may hold (1..1024)                                                                                                                                                                                                                                                                                                                                                                                                                      |

### `e3ap_sctp.security`

Authentication, roles and isolation of the dApps ([security_model.md](security_model.md#roles-and-authority)).

| Key                         | Default | Notes                                                                                                                                                                                                                                                        |
| --------------------------- | ------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `dtls.certificate`          | absent  | Certificate of the gNB, PEM. With the `dtls` block the endpoint speaks DTLS over SCTP with mutual authentication: a dApp without a certificate of `ca_certificates` is refused before E3 setup. Needs OpenSSL with SCTP support and `net.sctp.auth_enable=1` |
| `dtls.private_key`          | absent  | Private key of the gNB, PEM                                                                                                                                                                                                                                  |
| `dtls.ca_certificates`      | absent  | Authorities that sign the certificates of the dApps, PEM                                                                                                                                                                                                     |
| `dtls.handshake_timeout_ms` | 5000    | Time that a new association has to complete the handshake (100..60000)                                                                                                                                                                                       |
| `roles`                     | empty   | List of roles: `name`, `operator` (may use the dApp management function), `all_functions`, `by_reference` (default `true`), `functions` (list of `ran_function` or `ran_function_name`, `all_telemetry`, `telemetry`, `all_controls`, `controls`)            |
| `bindings`                  | empty   | List, first match wins: `role` and at least one of `common_name`, `subject`, `alt_name` (`dns:<name>`, `uri:<uri>`), `uid`, `address`, `interface` (`e2`, `e3`); `data_channel_uid` is the user that the data channel of the peer must run as                |
| `default_role`              | empty   | Role of a dApp that no binding names. Empty: such a dApp is refused (`authorizationRejected`)                                                                                                                                                                |
| `bypass`                    | `false` | No roles at all: every dApp holds every function, the management function and the message copies included. For tests; a warning is printed                                                                                                                   |
| `isolate_regions`           | `auto`  | `on`: each dApp's subscriptions by reference use regions of their own; `off`: the dApps of a function share its regions; `auto`: on when roles or bindings are configured                                                                                    |

Without roles, bindings and `default_role` every dApp has the role `default`: every RAN function, telemetry and control
that the node offers (the switches above), except RAN function 11 and the message copies. With DTLS and no
`data_channel_uid`, the data channel takes the user of the gNB only.

```yaml
dapp:
  e3ap_sctp:
    bind_address: 10.0.0.5
    llc_control: true
    message_copy: true
    security:
      dtls:
        certificate: /etc/ocudu/pki/gnb.crt
        private_key: /etc/ocudu/pki/gnb.key
        ca_certificates: /etc/ocudu/pki/dapp-ca.crt
      roles:
        - name: scheduler
          functions:
            - { ran_function_name: E3SM-LLC, all_telemetry: true, controls: [1] }
            - { ran_function: 10, all_telemetry: true }
        - name: analytics
          functions:
            - { ran_function: 17, all_telemetry: true, telemetry: [20] }
          by_reference: false
        - name: operator
          operator: true
          all_functions: true
      bindings:
        - { role: scheduler, common_name: dapp-scheduler }
        - { role: analytics, alt_name: "dns:analytics.example" }
        - { role: operator, common_name: noc }
```

The keys `shared_region_mode` and `shared_region_name_prefix` of the embedded server configuration are gone with the
named POSIX regions they described.

Enabling `e3ap_sctp` without `portable_e3_data` creates the store with its defaults; the store is where telemetry and
the sensing publications are queued for the E3AP indication drain. Management control actions on E3AP need the operator
role (`security.roles[].operator`); they then carry the same authority as `local_e3`.

With `e3ap_sctp` the application creates the slot control plane of the DU scheduler and shares it with the endpoint, and
the endpoint grants the E3AP `radioTime` capability: indications state their slot, `slot.snapshot` is delivered on the
slot grid, and controls of RAN function 15 take a target slot. With `ran_events` it also starts the seam drain worker.
Without `e3ap_sctp` neither exists. While no dApp is subscribed no seam is armed and no snapshot is written: the radio
threads pay the unarmed hooks only (see [seams.md](seams.md) and [slot_timing.md](slot_timing.md)).

With `llc` (or with `e2.e2sm_llc_enabled` of the DU, which serves the same reports to xApps as E2SM-LLC) the application
also creates the Lower Layers Control core and starts the seam drain worker, whether `ran_events` is set or not. One
core serves both interfaces. `e2.e2sm_llc_enabled` alone, without the `dapp` section, creates the slot control plane,
the drain worker and the core for the E2 agent.

`llc_control` (or `e2.e2sm_llc_control_enabled` for the Near-RT RIC) gives the core the authority to execute controls;
each interface lists and accepts the CONTROL styles only under its own switch. The corresponding E2 keys of the DU are
`e2.e2sm_llc_control_enabled` (default `false`), `e2.e2sm_llc_delegation_timeout_slots` (200) and
`e2.e2sm_llc_minimum_lead_slots` (2).

To try the controls without a radio, `odu` with the dummy RU and a test-mode UE needs a UE whose DL traffic is that of a
data radio bearer: `test_mode.test_ue.pdsch_drb: true` (default `false`, which keeps the injected DL traffic on SRB1, as
before) puts it on LCID 4. The example configuration is in `tests/integrationtests/dapp/e3_llc_control_e2e_test.py`.

In the gNB, `e2.enable_cu_cp_e2` with `e2.e2sm_rc_enabled` creates the core of the E2SM-RC REPORT services and the seam
drain worker before the O-DU; the E3 agent of the O-DU then serves that core with `rc_reports`, and Message Copy follows
`e2.e2sm_rc_message_copy` of the CU-CP (default `false`). Without the E2 agent of the CU-CP, `rc_reports` makes a core
for the E3 agent alone, with Message Copy from `message_copy`. The core keeps the seams `ue.identity`, `rrc.procedure`,
`ngap.procedure` and `e1ap.bearer` armed while it exists, so that a report can name the UE, and `msg.copy` while Message
Copy has a subscriber.

`rc_control` offers the controls of RAN function 15 to the endpoint, and `isac_tasks` the sensing tasks; which dApps may
use them is the role of each dApp (`security`). The geometry of the receive array that function 12 advertises comes from
`expert_phy.doa_enabled`, `doa_antenna_distance_over_wavelength` and `doa_cross_polarized`; without them the array is
advertised as unknown ([e3sm_isac.md](e3sm_isac.md#the-antenna-array)). Combine it with `allowed_peers`. The functions
are described in [e3_ran_functions.md](e3_ran_functions.md).

## Telemetry publication floors

| Key                                       | Default                             | Stream                                                                                                             |
| ----------------------------------------- | ----------------------------------- | ------------------------------------------------------------------------------------------------------------------ |
| `telemetry_pusch_symbols_min_interval_ms` | 50                                  | `pusch.symbols` (equalized I/Q per UE)                                                                             |
| `telemetry_pusch_crc_min_interval_ms`     | 0 (every TB)                        | `pusch.crc`                                                                                                        |
| `telemetry_srs_channel_min_interval_ms`   | 20                                  | `srs.channel`                                                                                                      |
| `telemetry_pusch_dmrs_min_interval_ms`    | 20                                  | `pusch.dmrs_channel`                                                                                               |
| `telemetry_pusch_grid_min_interval_ms`    | 100                                 | `pusch.grid` (raw REs, largest stream)                                                                             |
| `telemetry_pusch_symbols_hard_floor_ms`   | 10 (set 0 explicitly for full rate) | `pusch.symbols`                                                                                                    |
| `telemetry_pusch_crc_hard_floor_ms`       | 1 (set 0 explicitly for full rate)  | `pusch.crc`                                                                                                        |
| `telemetry_srs_channel_hard_floor_ms`     | 5 (set 0 explicitly for full rate)  | `srs.channel`                                                                                                      |
| `telemetry_pusch_dmrs_hard_floor_ms`      | 5 (set 0 explicitly for full rate)  | `pusch.dmrs_channel`                                                                                               |
| `telemetry_pusch_grid_hard_floor_ms`      | 20                                  | `pusch.grid` — raw-grid captures stage the accelerated grid to the host on the PUSCH thread, hence a default bound |

`*_min_interval_ms` is the **default** per-RNTI floor, used for subscribers that do not ask for a rate (a dashboard). A
subscription may request its own capture interval (`Telemetry-SubscriptionConfig.minimumIntervalMs`, or the
procedure-level `periodicity`); `0` asks for every event. The producer runs at the fastest interval among its active
subscribers, and the E3AP carrier thins each subscription back to its own interval, so a full-rate recorder does not
change what a dashboard on the same stream receives. The default and requested floors are applied **per RNTI**; the
configured `*_hard_floor_ms` is enforced as an **aggregate per-stream bound**: the stream as a whole never publishes
more often than the hard floor, regardless of how many UEs are active, and no subscriber can request below it. Both
values are advertised per stream in the setup response (`minimumIntervalUs`, `hardFloorIntervalUs`). The floors are
applied **before** any capture work (GPU copies): an idle stream costs one atomic acquire load per event, an active
stream three atomic loads plus the timestamp check. Set a hard floor on production cells where an operator must be able
to cap the telemetry load regardless of what subscribers request. When a telemetry sink exists it replaces
`expert_phy.zmq_diag_endpoint` as the upper-PHY diagnostics consumer.

## Class-C process (flat `class_c_process_*` keys)

| Key                                       | Default                | Notes                                                   |
| ----------------------------------------- | ---------------------- | ------------------------------------------------------- |
| `class_c_process_ring_slots`              | 4 (2..64)              | Shared-memory slots per isolated Class-C producer route |
| `class_c_process_payload_capacity_bytes`  | 4 MiB (64 KiB..64 MiB) | Max metadata + tensor bytes copied into one route slot  |
| `class_c_process_startup_timeout_ms`      | 1000                   | Worker readiness bound                                  |
| `class_c_process_stop_timeout_ms`         | 1000                   | Grace period before kill                                |
| `class_c_process_restart_backoff_ms`      | 100                    | Delay between restart attempts                          |
| `class_c_process_heartbeat_period_ms`     | 1000                   | Authenticated heartbeat challenge interval              |
| `class_c_process_heartbeat_timeout_ms`    | 3000                   | Max heartbeat response time                             |
| `class_c_process_management_timeout_ms`   | 1000                   | Max time for one configuration/model operation          |
| `class_c_process_max_address_space_bytes` | 0 (inherit host)       | Irrevocable RLIMIT_AS before route transfer             |
| `class_c_process_max_core_file_bytes`     | 0 (dumps disabled)     | Irrevocable RLIMIT_CORE                                 |
| `class_c_process_require_seccomp_filter`  | false                  | Require seccomp filter mode before route admission      |
| `class_c_process_max_open_files`          | 512 (16..1048576)      | Irrevocable RLIMIT_NOFILE                               |
| `class_c_process_max_restart_attempts`    | 3 (0..100)             | Supervised restart budget                               |

Workers must set `no_new_privs` before route transfer. See process hardening in `dapp_operations`.

## Portable E3 data (`portable_e3_data` block)

Requires at least one carrier (`local_e3` or `e3ap_sctp`); the SCTP carriers auto-create it with defaults when absent.
Used by independent consumers (`ref_*_e3_cpu`, dashboards), not by high-rate SHM/CUDA routes.

| Key                      | Default                | Notes                                                                                   |
| ------------------------ | ---------------------- | --------------------------------------------------------------------------------------- |
| `maximum_subscriptions`  | 32 (1..32)             | Live portable data subscriptions                                                        |
| `maximum_retained_bytes` | 128 MiB (1 MiB..1 GiB) | Total preallocated payload queue bytes                                                  |
| `maximum_object_bytes`   | 4 MiB (1 B..64 MiB)    | Largest tensor admitted to E3 chunking; also bounds the largest E3AP indication payload |
| `maximum_metadata_bytes` | 64 KiB (1 KiB..64 KiB) | Largest metadata envelope                                                               |
| `minimum_chunk_bytes`    | 4 KiB (1 KiB..64 KiB)  | Smallest negotiable tensor chunk                                                        |
| `maximum_chunk_bytes`    | 64 KiB (1 KiB..64 KiB) | Largest negotiable tensor chunk                                                         |
| `minimum_lease_us`       | 100000 (1..60000000)   | Shortest subscription liveness lease                                                    |
| `maximum_lease_us`       | 10000000 (1..60000000) | Longest subscription liveness lease                                                     |

## Quiet reservation duty (flat `quiet_*` keys)

| Key                                     | Default | Meaning                                              |
| --------------------------------------- | ------- | ---------------------------------------------------- |
| `quiet_max_retained_prb_slots`          | 512     | Outstanding quiet PRB-slot volume per cell           |
| `quiet_max_prbs_per_slot`               | 16      | Per-slot suppress cap                                |
| `quiet_duty_window_slots`               | 100     | Rolling slot window for duty accounting              |
| `quiet_max_prb_slots_per_window`        | 64      | Max quiet PRB-slot volume in any rolling window      |
| `quiet_max_source_prb_slots_per_window` | 64      | Per-dApp-instance window cap (multi-source fairness) |

Denials return bypass + `policyRejection` incidents; they do not open the dApp breaker by themselves.

## Package signatures

```yaml
package_signature_mode: required
package_trust_store: /etc/ocudu/dapp-trust.json
minimum_trust_policy_epoch: 1
```

`allow_unsigned` admits a **missing** sidecar only; present bad signatures fail closed. Tools:
`ocudu-dapp-package keygen|sign|trust|inspect`.

## Minimal examples

**Lab unsigned receiver:**

```yaml
dapp:
  catalog_root: /opt/ocudu/dapps
  native_preflight_helper: /opt/ocudu/bin/ocudu-dapp-preflight # absolute path, required
  package_signature_mode: allow_unsigned
  minimum_trust_policy_epoch: 0 # must be 0 when no trust store is configured
  package_manifests:
    - my_receiver_cuda.manifest.json
  local_e3:
    socket_path: /run/ocudu/dapp-management.sock
    request_timeout_ms: 1000
```

**Reference cell with E3AP telemetry for an out-of-process dashboard:**

```yaml
dapp:
  catalog_root: /opt/ocudu/dapps
  native_preflight_helper: /opt/ocudu/bin/ocudu-dapp-preflight # absolute path, required
  package_signature_mode: allow_unsigned # lab posture; see the signing tutorial
  minimum_trust_policy_epoch: 0
  package_manifests: [...]
  local_e3:
    socket_path: /run/ocudu/reference-cell/e3.sock
    request_timeout_ms: 3000
  e3ap_sctp:
    bind_address: 127.0.0.1
    port: 36423
    ran_identifier: ocudu-reference-cell
  telemetry_pusch_symbols_min_interval_ms: 50
```

**Declarative dual start:**

```yaml
dapp:
  catalog_root: /opt/ocudu/dapps
  native_preflight_helper: /opt/ocudu/bin/ocudu-dapp-preflight # absolute path, required
  package_signature_mode: allow_unsigned
  minimum_trust_policy_epoch: 0 # must be 0 when no trust store is configured
  package_manifests:
    - my_receiver_cuda.manifest.json
    - ref_spectrumd_cpu.manifest.json
  initial_instances:
    - package_manifest: my_receiver_cuda.manifest.json
      placement: in_process
      backend: cuda
      target: shadow
      lifecycle_timeout_ms: 1000
    - package_manifest: ref_spectrumd_cpu.manifest.json
      placement: out_of_process
      backend: cpu
      target: active
      lifecycle_timeout_ms: 2000
  local_e3:
    socket_path: /run/ocudu/dapp-management.sock
    request_timeout_ms: 1000
```

## Related

- [quickstart.md](quickstart.md)
- [e3_management.md](e3_management.md)
- Doxygen `dapp_operations`, `dapp_release_provisioning`
