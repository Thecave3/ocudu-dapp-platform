<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# dApp security and containment model

Guided path: the [step-by-step tutorial series](README.md#start-here) walks every workflow this reference covers.

Working version **v1**. This guide states the trust boundaries precisely: what signing proves, what each E3 carrier
authenticates, what the Class-C process route contains, and what an operator must do before production exposure.
Packaging detail: [extension_model.md](extension_model.md); carrier wire detail: [e3_wire.md](e3_wire.md); explicit
caveats: [known_limitations.md](known_limitations.md).

## Trust boundaries

Class A and B dApps are **signed, operator-trusted native code loaded into the DU process**. Signatures establish
provenance and approval; they do not sandbox hostile code. Admission verifies, before any module code runs: the artifact
SHA-256 and SPDX SBOM digest bound by the manifest, the detached `ecdsa-p256-sha256` signature against the offline
**trust store** (`package_trust_store`), the trust policy epoch against the YAML `minimum_trust_policy_epoch` floor, the
per-package `package_sequence` against the policy's `minimum_sequence` (rollback protection), key revocation, ABI
version, declared interfaces, backend, placement, and the bounded PUSCH profiles.
`package_signature_mode: allow_unsigned` (lab only) admits a _missing_ sidecar; a present bad signature fails closed in
every mode.

The **native preflight** helper (`native_preflight_helper`, required whenever a `dapp:` block exists) executes the
package lifecycle in a disposable process before host admission: it receives only the approved artifact descriptor and
an allowlisted environment, closes unrelated descriptors, disables dumps and privilege gain, applies resource limits and
a seccomp deny-list, binds its lifetime to the host, and is killed as a process group on timeout. It catches crashes,
hangs, and lifecycle failures; it does not convert an untrusted native package into safe code.

At runtime, Class A/B failures return conventional authority to the host with attributable
fallback/exception/deadline/breaker metrics; the scheduler consumes bounded, validated intent only
([capabilities.md](capabilities.md)).

## Carrier authentication and authority

| Carrier                               | Authentication                                                                                                                                                                                                                                                                                 | Identity of the peer                                                  | Authority granted                                                          |
| ------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------- | -------------------------------------------------------------------------- |
| `dapp.local_e3` (`AF_UNIX` seqpacket) | **Credentialed**: `SO_PEERCRED` UID equality (`allowed_uid`, default the DU euid) on a mode-0600 socket; clients verify the server UID symmetrically (`lib/dapp/e3/local_client.cpp`, `local_connector.cpp`)                                                                                   | UID and GID of the process                                            | The operator: the full management service model                            |
| `dapp.e3ap_sctp` with `security.dtls` | **Mutual DTLS over SCTP** (RFC 6083, the DTLS context of the SCTP gateways): the dApp presents a certificate that chains to `ca_certificates` and is valid now; a peer without one, with one of another authority or an expired one is refused before E3 setup (`sctp_association_server.cpp`) | Subject, common name and subject alternative names of the certificate | The role that a binding gives the identity ([Roles](#roles-and-authority)) |
| `dapp.e3ap_sctp` without DTLS         | **None.** `allowed_peers` compares the literal address after `accept`                                                                                                                                                                                                                          | The address (not authentication)                                      | The role that a binding gives the address, else the default role           |
| E3 data channel (`AF_UNIX` seqpacket) | **One-time token** of the E3 setup response, bound to the association and the dApp, single use, 30 s; **and** `SO_PEERCRED`: the user that the role binding names (`data_channel_uid`), else `data_channel_uid` of the endpoint, which a DTLS endpoint sets to the gNB's euid by default       | The association that issued the token                                 | **Read-only** access to the shared regions of the dApp's own subscriptions |
| E2 (`e2.dtls`)                        | **Mutual DTLS over SCTP** (the SCTP gateway client): the RIC presents a certificate of `ca_cert_filename` that carries `ric_name`; the node presents its own. A failed handshake fails the connection, which the agent retries (`sctp_dtls_peer_auth_test`)                                    | `ric_name`, proven by the certificate                                 | The role of the RIC (`e2.security`)                                        |
| E2 without DTLS                       | None; IPsec on the link is external to the process ([E2 and IPsec](#e2-transport-security))                                                                                                                                                                                                    | The address of the RIC                                                | The role of the RIC, else every RAN function the node serves               |

The data channel is handed only to a dApp whose role grants delivery by reference and, on a DTLS endpoint, whose
association is authenticated. Without DTLS the endpoint prints a warning at start: its peers are identified by an
address, and the token of the data channel travels unencrypted (see below).

### Roles and authority

One model serves both agents (`include/ocudu/ran_functions/authority.h`). The authority of a peer over a RAN function
has two levels:

1. **What the node offers an interface.** The switches of the configuration: `e3ap_sctp.llc_control`, `rc_control`,
   `isac_tasks`, `message_copy`, `rc_reports`; `e2.e2sm_llc_control_enabled`, `e2sm_rc_message_copy`. A function,
   telemetry or control that an interface is not offered is advertised to no peer and executed for no peer. These were
   the whole authority before roles; they remain its first level.
2. **What a role lets a peer use of it.** A role lists RAN functions (by identifier or by name), and per function the
   telemetry identifiers (E2: REPORT styles) and the control identifiers (E2: CONTROL styles), or every one of them. A
   binding gives a role to the peers it matches: certificate common name, subject or subject alternative name, UID of a
   local peer, transport address, interface. The first matching binding wins; a peer that none matches has
   `default_role`, or is refused when there is none.

Some items are **protected**: a wildcard (`all_functions`, `all_telemetry`, `all_controls`) never grants them, a role
lists them by identifier:

- the message copies, which carry UE identities and NAS messages: stream 20 `msg.copy` of RAN function 17, and E2SM-RC
  REPORT style 1 of RAN function 15;
- RAN function 11, the dApp management function, which only a role with `operator: true` may use, and only then is
  advertised to the peer.

The E3 agent resolves the role of a dApp once, at its setup, from the identity that the transport proved. A dApp without
a role gets an `E3-SetupResponse` with cause `authorizationRejected` and its association is closed. The setup response
lists the functions, telemetry and controls of the role only. A subscription that names a telemetry or a control outside
the role, a subscription by reference without `by_reference`, and a control outside the role are refused with
`authorizationRejected`, before the RAN function sees them. A dApp may take up the identifiers of a parked session
(`dAppInstance`), or supersede a live association, only under the same identity.

The E2 agent resolves the role of its Near-RT RIC when it is created. A RIC Control Request for a CONTROL style outside
the role, and a RIC Subscription Request for a RAN function outside it, are refused with cause `misc: om-intervention`.
**Assumption:** O-RAN.WG3.TS.E2AP has no cause for a refused authority and the text of O-RAN WG11 on per-RIC authority
was not available when this was written; the node reports that its configuration, which O&M sets, refuses the request. A
service model whose control style is known only after its model decodes the header (the adapter of a RAN function core)
needs `all_controls` for its function. Over E2 a role grants subscriptions per RAN function; Message Copy stays governed
by `e2.e2sm_rc_message_copy`.

A check is a binary search in a few sorted vectors of the grant: no allocation, no lock, about 4 ns
(`tests/benchmarks/dapp/authority_benchmark.cpp`). It runs on the thread of the E3 agent or on the E2 executor, at
admission and per control, never on a radio thread.

| Configuration                               | Behaviour                                                                                                                                                                                                                     |
| ------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| No `security` block, no roles (the default) | Every dApp has the role `default`: every function, telemetry and control that the node offers, except the management function and the message copies. A deployment that used function 11 or `msg.copy` over E3AP needs a role |
| Roles and bindings                          | As configured; `isolate_regions: auto` turns per-dApp regions on                                                                                                                                                              |
| `security.bypass: true`                     | No policy: every dApp holds every function, the management function and the message copies included, as before roles. For tests; a warning is printed                                                                         |
| E2 without `e2.security`                    | The RIC holds every RAN function that the node offers                                                                                                                                                                         |

### Audit log

`include/ocudu/ran_functions/audit_log.h`, shared by the E2 and E3 agents. A record states the interface, the
association, the peer (identity and role), the RAN function, the telemetry or control identifier, the outcome, the
cause, and the target and applied slots of a control. The agents record:

- an association up (with identity and role), down, or refused (failed DTLS handshake, address not admitted, no role);
- every refused setup, subscription and control, with its cause;
- every control that reached its RAN function, with its outcome.

A record is a fixed-size value pushed into a bounded lock-free queue (4096): recording never blocks, never allocates and
makes no system call; a record that finds the queue full is counted as dropped. A writer thread of the log drains the
queue every 50 ms into the logger `AUDIT` (one text line per record, in the log of the gNB) and keeps the last 256
records. No JSON is produced, and nothing of it runs on a radio thread.

A text line of a refusal ends with `refusal=<kind>`. The kinds are `no_role`, `function_not_granted`,
`telemetry_not_granted`, `control_not_granted`, `authentication` (failed DTLS handshake, address not admitted),
`data_channel` (delivery by reference not granted, data channel not connected before a subscription by reference,
connection of the data channel refused for the token or the user of the dApp, event `data_channel_refused`) and `other`
(a request out of order, malformed, unknown or beyond a limit).

### Counters of the peers

The audit records also move counters per peer, which the management inventory serves (`ranPeerCounters`, see
[e3_management.md](e3_management.md#inventory)); the full records stay in the `AUDIT` log. One source of truth: the
agent hands each record to `audit_log::record_for()`, which counts it in the counters of its peer and then queues it.
Counting is a few relaxed atomic increments on a row that the agent opened when the peer appeared; it neither blocks nor
allocates, and it runs on the executors of the agents, never on a radio thread.

A peer is named by its identity, `<identity kind>:<identity>` (for example `certificate:cn=dapp-llc`,
`address:addr=127.0.0.1`), per interface: each E3 dApp identity and each E2 RIC. Per peer:

| Counter                                                                                                                                 | Moved by                                                                                                        |
| --------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------- |
| `associationsUp`, `associationsDown`                                                                                                    | E3: setup complete, association closed. E2: TNL association up, lost                                            |
| `associationsRefused`                                                                                                                   | E3: failed DTLS handshake, address not admitted, no free association, no role at setup. E2: no role for the RIC |
| `refusedNoRole`, `refusedFunction`, `refusedTelemetry`, `refusedControl`, `refusedAuthentication`, `refusedDataChannel`, `refusedOther` | Every refusal (association, subscription, control, data channel), by its kind                                   |
| `controlsAdmitted`                                                                                                                      | A control that reached its RAN function, whatever its outcome                                                   |
| `controlsRefused`                                                                                                                       | A control refused before it reached its RAN function                                                            |
| `lastRefusalUtcNs`                                                                                                                      | UTC of the last refusal                                                                                         |
| `dappId`, `associationId`                                                                                                               | E3: dApp identifier of the last setup; association of the last record                                           |

Over E2 the role decides the RAN functions of subscriptions and the CONTROL styles; a REPORT style is not refused per
role, so `refusedTelemetry` stays zero for a RIC.

Rules of the rows:

- A peer that no audit record names is not listed: an association that never completed a setup nor was refused, or a RIC
  that never connected and had a role.
- A row counts from the first record of its identity for the life of the process. Its counts go on across the
  associations of the identity (a dApp that reconnects, several E2 agents of the node to one RIC) and are never reset; a
  restart of the process starts them at zero.
- At most 256 rows. A new identity beyond them takes the place of the oldest row that no live association holds, or of
  the oldest row when every row is held. The counts of a row that goes are lost; its records are still in the `AUDIT`
  log.
- An E2 RIC without a role is listed from the start of the agent, with the refusal of its association.

### E2 transport security

E2 runs over the SCTP gateway client of the node. With `e2.dtls` the association is DTLS over SCTP (RFC 6083) with
mutual authentication, through the same DTLS context as F1-C, NG-C, E1 and Xn-C. `ric_name` makes the handshake fail
unless the certificate of the RIC carries that name (a DNS subject alternative name; the common name only when the
certificate has no DNS name, as OpenSSL checks a host name), and it is the identity to which `e2.security` binds a role.
Over DTLS a PDU is at most 9100 bytes, the bound of the DTLS session: a longer PDU is refused whole before it is written
and the association stays up (`sctp_network_link_test.dtls_refuses_a_pdu_beyond_its_bound_and_keeps_the_association`).
An E2 Setup Request longer than that fails the setup: check the size of the setup of the node
(`advertised_vs_implemented_test.du_e2_setup_request_size_for_one_to_four_cells`) before turning DTLS on. For a DU with
E2SM-KPM, RC, LLC and DAPP of 273-PRB cells the test measures 3140 bytes without E2SM-CCC; with E2SM-CCC 22 647 bytes
for one cell with the per-cell definition and 8091 (one cell) or 12 763 (two cells) with the cell structures off. A DU
in operation adds about 2 kB of node component configuration (10 051 bytes for one 106-PRB cell with the cell structures
off in the second interoperability round). Over DTLS E2SM-CCC therefore fits at most with the cell structures off, one
cell and a short node component configuration.

**IPsec** is the other transport protection that O-RAN names for E2 (an assumption: the WG11 specification itself was
not available here). It is external to the process: an IPsec tunnel or transport-mode SA between the node and the RIC,
set up by the host (for example strongSwan with IKEv2 and certificates of the operator PKI), covering SCTP to the RIC
port (36421 by default) and, for E3, the E3AP port. With IPsec the gNB sees plain SCTP: identify the RIC by its address
in `e2.security`, and keep `bind_addrs` on the protected interface. The same holds for an E3AP endpoint behind IPsec.

### Cost

Measured with `e3_agent_benchmark` on loopback SCTP (CPU only, an aarch64 host shared with other work, three interleaved
rounds, median and range), against the binary of the tree before roles (`base`). Roles: one operator role for every dApp
(`-a operator`); DTLS: `-D`.

| Case                                           | base        | roles off   | roles       | roles + DTLS |
| ---------------------------------------------- | ----------- | ----------- | ----------- | ------------ |
| Control round trip p50 / p99 (µs)              | 21.4 / 24.9 | 21.6 / 24.7 | 21.5 / 25.1 | 30.6 / 36.1  |
| Controls per s                                 | 46199       | 45857       | 45760       | 32261        |
| Agent CPU per control (µs)                     | 16.1        | 15.9        | 15.9        | 21.8         |
| Small objects (71 B) per s, latency p50 (µs)   | 13606, 1175 | 13612, 1172 | 13601, 1172 | 13340, 1200  |
| 367 kB objects in band per s, latency p50 (µs) | 598, 3329   | 602, 3306   | 597, 3343   | 418, 4796    |
| Agent CPU per 367 kB object (µs)               | 1142        | 1131        | 1148        | 1874         |

Setting up an association, and a second run of the per-message costs (2026-11-21, OpenSSL 3.0.13 with SCTP, the same
kind of host with a live testbed beside it: indicative; `-a operator`, three interleaved rounds, median of the round
medians):

| Case                                                          | roles       | roles + DTLS |
| ------------------------------------------------------------- | ----------- | ------------ |
| SCTP connect, with the DTLS handshake (ECDSA P-256), p50 (µs) | 49          | 3570         |
| Control round trip p50 / p99 (µs)                             | 24.1 / 27.4 | 32.6 / 37.6  |
| Controls per s                                                | 41024       | 30348        |
| Agent CPU per control (µs)                                    | 18.5        | 23.7         |
| Agent CPU per small object (µs)                               | 45.7        | 58.6         |
| 367 kB objects in band, `-r 0`: per s, latency p50 (ms)       | 177, 11.3   | 125, 16.0    |
| Agent CPU per 367 kB object in band, `-r 0` (µs)              | 4584        | 7502         |

The handshake is paid once per association (a few ms); after it DTLS adds about 8 µs and 5 µs of agent CPU to a control,
and about 60 % to the agent CPU of a large object in band, which travels in 8192-byte fragments. Objects by reference do
not cross the association. The E2 association pays a handshake once per connection to the RIC: through the SCTP gateway
client it took about 0.41 s on loopback in `sctp_dtls_peer_auth_test` (the gateway sockets keep the kernel's delayed
SACK, which the E3 benchmark client turns off).

The latency of the small objects is the indication period of the agent (1 ms); a control does not wait for it. The
authority check itself is 4 ns per control and per subscription item with no allocation, and resolving a role at setup
0.23 µs (`authority_benchmark`, 16 bindings, 8 functions).

Per-dApp regions (`isolate_regions`), 367 kB objects by reference:

| Subscribers | Mode     | Objects per s | Latency p50 / p99 (µs) | Agent CPU per object (µs) | Region memory |
| ----------- | -------- | ------------- | ---------------------- | ------------------------- | ------------- |
| 1           | shared   | 1784          | 1122 / 1161            | 37.1                      | 16 MiB        |
| 1           | isolated | 1782          | 1121 / 1156            | 36.7                      | 16 MiB        |
| 4           | shared   | 1689          | 1170 / 1205            | 69.7                      | 16 MiB        |
| 4           | isolated | 1528          | 1280 / 1399            | 132.0                     | 64 MiB        |

### Requirements of DTLS over SCTP

SCTP-AUTH and OpenSSL with SCTP are needed **only for DTLS**. Plain SCTP (E2, E3AP, F1-C, NG-C, E1, Xn-C without `dtls`)
needs neither, and the hosts can keep the default `net.sctp.auth_enable=0`.

1. **OpenSSL built with SCTP support.** The distribution packages of OpenSSL are built without it. For example (OpenSSL
   3.0, a static install):

   ```bash
   ./Configure enable-sctp no-shared --prefix=/opt/openssl-sctp --libdir=lib
   make -j && make install_sw
   ```

2. **Build OCUDU against it.** There is no separate CMake option: DTLS is compiled in when CMake finds an OpenSSL
   without `OPENSSL_NO_SCTP`. Pass `-DOPENSSL_ROOT_DIR=/opt/openssl-sctp` (or `-DOPENSSL_DIR=`) and, for a static
   install, `-DOPENSSL_USE_STATIC_LIBS=TRUE`; check that the configure output says
   `OpenSSL found, with DTLS/SCTP support`. Otherwise DTLS is compiled out: an E3AP endpoint with `security.dtls`
   refuses to start (its error names OpenSSL), and a gateway with `dtls` (`e2.dtls`, F1-C, ...) stops the process at its
   first association with `DTLS is not supported`. The default builder image has no OpenSSL headers, so its builds have
   no DTLS.
3. **`net.sctp.auth_enable=1`** in the network namespace of the gNB and of every peer (SCTP-AUTH, RFC 4895, which RFC
   6083 requires): `sudo sysctl -w net.sctp.auth_enable=1` (add it to `/etc/sysctl.d/` to keep it), and for a container
   `docker run --sysctl net.sctp.auth_enable=1` (the setting is per network namespace). Without it DTLS does not fall
   back to plain SCTP: an E3AP endpoint with `security.dtls` refuses to start with an error that names
   `net.sctp.auth_enable` (`e3_sctp_dtls.without_sctp_auth_a_dtls_endpoint_does_not_start_and_names_the_setting`), a
   gateway server with `dtls` stops the process at start, and the E2 client stops it at its first connection, both with
   an error that names the setting
   (`sctp_dtls_without_sctp_auth.a_dtls_client_stops_the_process_and_names_the_setting`).
4. **Configuration.** E3AP: `dapp.e3ap_sctp.security.dtls` with `certificate`, `private_key`, `ca_certificates` and
   `handshake_timeout_ms` (default 5000); bind roles to certificates with `common_name` in the bindings. E2: `e2.dtls`
   with `cert_filename`, `key_filename`, `ca_cert_filename` and `ric_name`
   ([E2 security](../e2/e2ap_procedures.md#security-of-the-e2-interface)).

- The process ignores `SIGPIPE` (the gNB does): OpenSSL writes to the SCTP socket without `MSG_NOSIGNAL`.
- A message is at most 9100 bytes. The E3 agent sends fragments of 8192 bytes to a DTLS peer, and to a peer without the
  fragmentation capability whole payloads of at most 8192 bytes (a larger one is counted in
  `indications_not_representable`); its outbound queue grows to hold one largest object in such fragments.
- The Python client `ocudu_e3` has no DTLS: Python's `ssl` module offers neither DTLS nor SCTP-AUTH. Python dApps use
  the local carrier, a loopback endpoint, or an endpoint behind IPsec.

## E3 data channel and shared regions

Bulk data by reference ([e3_data_channel.md](e3_data_channel.md)) crosses a process boundary through memory. What holds,
and what does not:

- **A consumer cannot write a region.** A region is a memory file sealed with
  `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE | F_SEAL_SEAL` after the writer's one mapping exists, and the
  descriptor a dApp receives is opened read-only. The kernel refuses a write, a writable mapping, a resize and a change
  of the seals through any descriptor of the file, also one that the dApp opens again through `/proc`
  (`dapp_e3_shared_region.a_consumer_can_neither_write_nor_map_writable_nor_resize`). A dApp therefore cannot corrupt
  what the RAN or another dApp reads, nor truncate a mapping under the gNB (`SIGBUS`).
- **No name, no residue.** Regions are not in `/dev/shm`: no other process can open, pre-create or squat on one, and a
  crash leaves none. Only the descriptor grants access. The one named object of the E3 agent is the sensing ring
  `/e3_l2_sensing` of the Spectrum compatibility function, which exists only with `spectrum_sm: true`, is world-readable
  as that service model defines it, and lists which symbols and resource blocks the scheduler left free in each uplink
  slot: an operator who enables the function publishes that to every user of the host.
- **The token is a bearer secret for one connection.** It travels in the E3 setup response, so it is as confidential as
  that association: over DTLS it is encrypted; over plain SCTP on a non-loopback bind an observer of the association can
  read the token. It is useless off the host (the channel is an `AF_UNIX` socket) and after its one use, and a stolen
  token must also beat the dApp to the socket and state the right dApp identifier. Refusals say nothing about why;
  tokens are compared in constant time. The resume token of a connection travels on the authenticated channel only.
- **Reaching the socket is not being served.** The file mode (`data_channel_mode`) or the network namespace (abstract
  address) decides who can connect; a connection without a valid token gets one refusal and is closed. At most 32
  unauthenticated connections exist at a time, each for at most 2 s; the worker of the agent never waits for a peer.
  Descriptors sent by a peer are never received.
- **Isolation between dApps.** With `isolate_regions` (`on`, or `auto` with roles) each dApp's subscriptions by
  reference write into regions of that dApp only: another dApp holds no descriptor of them and cannot map, thus cannot
  read, a row of them. Without it the subscriptions by reference of a RAN function share one region, and every dApp that
  holds it can read every row, whatever its RNTI filter or rate; a dApp that ignores a revocation keeps its mapping of a
  region that others still use. Sharing is safe when every dApp has the same entitlement over the function (the default
  role); with roles that differ, isolate. Isolation costs one write of each object per dApp instead of one in total, and
  one region per dApp against the region budget (`shared_region_budget_mib`): see the measurements in
  [known_limitations.md](known_limitations.md). A region without a user is retired (every row unreadable by the seqlock
  rule) before it is freed, but the pages a dApp still maps stay with it until it unmaps.
- **Quotas** bound what a dApp can make the gNB allocate: regions and bytes per dApp, and bytes in total.
- **Across containers** the peer credentials are those the gNB's user namespace sees; `data_channel_uid` is meaningful
  only when the dApp container maps its user into it.

## Class-C process containment

Class C may run in-process (trusted) or under the supervised process route when bounded fault isolation is worth the
transport cost. The route uses bounded SHM rings with leases, epochs, and sequence validation
(`ipc/publication_route.h`), non-blocking producer admission (overload drops sensing publications before they can block
UL or scheduler work), and a credentialed control channel: `ipc/seqpacket_channel` enables `SO_PASSCRED` and rejects any
control packet whose sender UID differs from the expected UID (the DU euid) or whose PID differs from the supervised
child once pinned (`lib/dapp/ipc/seqpacket_channel.cpp`).

Before transferring routes, the supervisor verifies from `/proc/<pid>/status` that the worker applied
**`no_new_privs`**, and — when `class_c_process_require_seccomp_filter: true` — that it runs in **seccomp filter mode**
(`Seccomp: 2`); a worker that has not is never admitted (`lib/dapp/runtime/class_c_process_supervisor_support.cpp`).
Irrevocable RLIMITs apply before route transfer: core dumps disabled by default
(`class_c_process_max_core_file_bytes: 0` — core files can contain RF samples), bounded open files and address space,
plus authenticated heartbeats, bounded restart attempts, and route withdrawal before kill
([yaml_configuration.md](yaml_configuration.md) § Class-C process). The reference workers install a seccomp deny-list
against executable-image replacement, process injection, and privileged kernel administration. This boundary is **fault
containment, not hostile multi-tenancy**; Landlock, namespaces, distinct service identities, and cgroups remain
deployment hardening layers.

## Message copies

Seam `msg.copy` copies the RRC, F1AP, NGAP, E1AP and XnAP messages of the CU-CP as encoded ([seams.md](seams.md)). A
copy is the whole message: the identities of a UE (C-RNTI, the UE identifiers of every interface, the 5G-S-TMSI and SUCI
of an RRC Setup Request or Registration Request, the GUAMI), its capabilities, its security algorithms, its measurement
reports and location, and its NAS messages. A NAS message after the NAS security mode command is ciphered; the first
ones (Registration Request, Identity Response, Authentication) are not. The RRC messages are copied before PDCP, so the
copies of SRB1 and SRB2 are in clear whatever the AS ciphering.

| What reads the copies                                            | Authority needed                                                                                                                                                                   | Default                                                                |
| ---------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------- |
| A dApp on `e3ap_sctp`, stream `msg.copy` of RAN function 17      | the operator sets `dapp.e3ap_sctp.message_copy`, **and** the role of the dApp lists telemetry 20 of function 17                                                                    | off: the stream is not offered, and the default role does not grant it |
| A dApp on `e3ap_sctp`, E2SM-RC REPORT style 1 of RAN function 15 | `dapp.e3ap_sctp.rc_reports` and, for the core of the O-DU, `message_copy`; for the core of the CU-CP, `e2.e2sm_rc_message_copy`; **and** the role lists telemetry 1 of function 15 | off                                                                    |
| An xApp of the Near-RT RIC, E2SM-RC REPORT style 1               | `e2.e2sm_rc_message_copy` with `e2.e2sm_rc_enabled` on the CU-CP; then any RIC that the E2 agent connects to                                                                       | off: the style is neither advertised nor admitted                      |
| Code in the gNB process (a Class A or B dApp, a seam tap)        | the trust of native code: it can arm the seam                                                                                                                                      | —                                                                      |

Over E3 the copies need both the switch and a role that names them; prefer DTLS so that the role follows a certificate
rather than an address. Over E2 the switch gives them to the RIC of the agent. Treat the copies as subscriber data: they
are personal data in the sense of the data protection rules that apply to the operator. While no subscription to them
exists, the seam is unarmed and nothing is copied; the copies are never written to a file by the gNB. The pcap writers
of the gNB (`pcap.*`) give the same content to whoever reads their files.

## Production requirements

1. **Signature mode `required`**, with a maintained trust store, a nonzero `minimum_trust_policy_epoch`, and
   rotation/revocation procedures; protect signing keys offline.
2. **Authenticate the SCTP carriers** before any off-host exposure: DTLS with certificates of the operator PKI
   (`e3ap_sctp.security.dtls`, `e2.dtls`), or IPsec on the link; otherwise keep them on loopback (the default
   `bind_address: 127.0.0.1`). Bind roles to certificates, not addresses, and keep `allowed_peers` as a second factor.
   Never expose the local socket off-host.
3. **Least privilege**: run the DU without unnecessary capabilities, restrict device and filesystem access, protect core
   files, and require seccomp for supervised workers where the deployment policy demands it.
4. **Data minimization** on telemetry: subscribe to derived streams where possible, apply RNTI filters, and set
   `telemetry_*_hard_floor_ms` caps on production cells ([capabilities.md](capabilities.md) § Telemetry). Leave
   `message_copy` and `e2sm_rc_message_copy` off unless a consumer needs the messages themselves
   ([Message copies](#message-copies)).
5. **Alert** on admission rejections, signature failures, deadline and breaker incidents, queue drops, and process
   restarts (`incidents`, `health`; [e3_management.md](e3_management.md)), and on the `AUDIT` log: refused associations,
   `authorizationRejected` and `om-intervention` refusals.
