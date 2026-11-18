<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# dApp security and containment model

Guided path: the [step-by-step tutorial series](README.md#start-here) walks
every workflow this reference covers.

Working version **v1**. This guide states the trust boundaries precisely:
what signing proves, what each E3 carrier authenticates, what the Class-C
process route contains, and what an operator must do before production
exposure. Packaging detail: [extension_model.md](extension_model.md); carrier
wire detail: [e3_wire.md](e3_wire.md); explicit caveats:
[known_limitations.md](known_limitations.md).

## Trust boundaries

Class A and B dApps are **signed, operator-trusted native code loaded into the
DU process**. Signatures establish provenance and approval; they do not
sandbox hostile code. Admission verifies, before any module code runs: the
artifact SHA-256 and SPDX SBOM digest bound by the manifest, the detached
`ecdsa-p256-sha256` signature against the offline **trust store**
(`package_trust_store`), the trust policy epoch against the YAML
`minimum_trust_policy_epoch` floor, the per-package `package_sequence` against
the policy's `minimum_sequence` (rollback protection), key revocation, ABI
version, declared interfaces, backend, placement, and the bounded PUSCH
profiles. `package_signature_mode: allow_unsigned` (lab only) admits a
*missing* sidecar; a present bad signature fails closed in every mode.

The **native preflight** helper (`native_preflight_helper`, required whenever
a `dapp:` block exists) executes the package lifecycle in a disposable process
before host admission: it receives only the approved artifact descriptor and
an allowlisted environment, closes unrelated descriptors, disables dumps and
privilege gain, applies resource limits and a seccomp deny-list, binds its
lifetime to the host, and is killed as a process group on timeout. It catches
crashes, hangs, and lifecycle failures; it does not convert an untrusted
native package into safe code.

At runtime, Class A/B failures return conventional authority to the host with
attributable fallback/exception/deadline/breaker metrics; the scheduler
consumes bounded, validated intent only ([capabilities.md](capabilities.md)).

## Carrier authentication and authority

| Carrier | Authentication | Authority granted |
|---------|----------------|-------------------|
| `dapp.local_e3` (`AF_UNIX` seqpacket) | **Credentialed**: `SO_PEERCRED` UID equality (`allowed_uid`, default the DU euid) on a mode-0600 socket; clients verify the server UID symmetrically (`lib/dapp/e3/local_client.cpp`, `local_connector.cpp`) | Full management service model |
| `dapp.e3ap_sctp` (E3AP over SCTP) | **None.** After `accept`, the peer's literal address is compared against `allowed_peers` — an empty list admits all (`lib/dapp/e3/sctp_association_server.cpp`). No TLS/DTLS, no token layer in v1 | **Full management authority, equal to the local socket**: UE release to idle, UE handover, RU TX/RX gain changes, and complete dApp lifecycle/configuration/model control, plus all telemetry |

| E3 data channel (`AF_UNIX` seqpacket, `e3ap_sctp.data_channel*`) | **One-time token** of the E3 setup response: 16 random octets, bound to the association and the dApp identifier, single use, 30 s; `SO_PEERCRED` recorded, user optionally enforced (`data_channel_uid`). It inherits the trust of the E3AP association that issued the token and adds none | **Read-only** access to the shared regions that the dApp's own subscriptions use. No message of a dApp on this channel has any effect on the RAN |

Treat the E3AP port exactly like root access to the management socket.
`allowed_peers` is an address filter, not authentication — any host that can
source an admitted address holds the authority above.

## E3 data channel and shared regions

Bulk data by reference ([e3_data_channel.md](e3_data_channel.md)) crosses a process boundary through memory. What
holds, and what does not:

- **A consumer cannot write a region.** A region is a memory file sealed with
  `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE | F_SEAL_SEAL` after the writer's one mapping exists, and the
  descriptor a dApp receives is opened read-only. The kernel refuses a write, a writable mapping, a resize and a
  change of the seals through any descriptor of the file, also one that the dApp opens again through `/proc`
  (`dapp_e3_shared_region.a_consumer_can_neither_write_nor_map_writable_nor_resize`). A dApp therefore cannot
  corrupt what the RAN or another dApp reads, nor truncate a mapping under the gNB (`SIGBUS`).
- **No name, no residue.** Regions are not in `/dev/shm`: no other process can open, pre-create or squat on one,
  and a crash leaves none. Only the descriptor grants access. The one named object of the E3 agent is the sensing ring
  `/e3_l2_sensing` of the Spectrum compatibility function, which exists only with `spectrum_sm: true`, is
  world-readable as that service model defines it, and lists which symbols and resource blocks the scheduler left
  free in each uplink slot: an operator who enables the function publishes that to every user of the host.
- **The token is a bearer secret for one connection.** It travels in the E3 setup response, so it is as
  confidential as that association: E3AP over SCTP has no encryption, and on a non-loopback bind an observer of the
  association can read the token. It is useless off the host (the channel is an `AF_UNIX` socket) and after its one
  use, and a stolen token must also beat the dApp to the socket and state the right dApp identifier. Refusals say
  nothing about why; tokens are compared in constant time. The resume token of a connection travels on the
  authenticated channel only.
- **Reaching the socket is not being served.** The file mode (`data_channel_mode`) or the network namespace
  (abstract address) decides who can connect; a connection without a valid token gets one refusal and is closed.
  At most 32 unauthenticated connections exist at a time, each for at most 2 s; the worker of the agent never
  waits for a peer. Descriptors sent by a peer are never received.
- **Not isolation between dApps.** Every dApp that holds a region can read every row of it, and the subscriptions
  by reference of a RAN function share one region: the RNTI filter and the rate of a subscription are delivery
  filters, not access control. A dApp that ignores a revocation keeps its mapping of a region that others still
  use. A region without a user is retired (every row unreadable by the seqlock rule) before it is freed, but the
  pages a dApp still maps stay with it until it unmaps. Treat every dApp admitted to by-reference delivery of a
  function as trusted with all the bulk data of that function.
- **Quotas** bound what a dApp can make the gNB allocate: regions and bytes per dApp, and bytes in total.
- **Across containers** the peer credentials are those the gNB's user namespace sees; `data_channel_uid` is
  meaningful only when the dApp container maps its user into it.

## Class-C process containment

Class C may run in-process (trusted) or under the supervised process route
when bounded fault isolation is worth the transport cost. The route uses
bounded SHM rings with leases, epochs, and sequence validation
(`ipc/publication_route.h`), non-blocking producer admission (overload drops
sensing publications before they can block UL or scheduler work), and a
credentialed control channel: `ipc/seqpacket_channel` enables `SO_PASSCRED`
and rejects any control packet whose sender UID differs from the expected UID
(the DU euid) or whose PID differs from the supervised child once pinned
(`lib/dapp/ipc/seqpacket_channel.cpp`).

Before transferring routes, the supervisor verifies from `/proc/<pid>/status`
that the worker applied **`no_new_privs`**, and — when
`class_c_process_require_seccomp_filter: true` — that it runs in **seccomp
filter mode** (`Seccomp: 2`); a worker that has not is never admitted
(`lib/dapp/runtime/class_c_process_supervisor_support.cpp`). Irrevocable
RLIMITs apply before route transfer: core dumps disabled by default
(`class_c_process_max_core_file_bytes: 0` — core files can contain RF
samples), bounded open files and address space, plus authenticated
heartbeats, bounded restart attempts, and route withdrawal before kill
([yaml_configuration.md](yaml_configuration.md) § Class-C process). The
reference workers install a seccomp deny-list against executable-image
replacement, process injection, and privileged kernel administration. This
boundary is **fault containment, not hostile multi-tenancy**; Landlock,
namespaces, distinct service identities, and cgroups remain deployment
hardening layers.

## Production requirements

1. **Signature mode `required`**, with a maintained trust store, a nonzero
   `minimum_trust_policy_epoch`, and rotation/revocation procedures; protect
   signing keys offline.
2. **Keep the SCTP carriers on loopback** (the default `bind_address:
   127.0.0.1`) or behind an external boundary — IPsec, VPN, or network
   policy — before any off-host exposure. Never expose the local socket
   off-host; it has no TLS profile.
3. **Least privilege**: run the DU without unnecessary capabilities, restrict
   device and filesystem access, protect core files, and require seccomp for
   supervised workers where the deployment policy demands it.
4. **Data minimization** on telemetry: subscribe to derived streams where
   possible, apply RNTI filters, and set `telemetry_*_hard_floor_ms` caps on
   production cells ([capabilities.md](capabilities.md) § Telemetry).
5. **Alert** on admission rejections, signature failures, deadline and
   breaker incidents, queue drops, and process restarts (`incidents`,
   `health`; [e3_management.md](e3_management.md)).
