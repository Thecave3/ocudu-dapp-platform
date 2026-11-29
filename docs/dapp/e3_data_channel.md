<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E3 data channel and shared regions

Bulk data that a dApp on the same host subscribes to by reference does not travel in E3AP messages. The RAN writes it
into a **shared region** and the indication carries a descriptor of where it is. This page specifies how the dApp
obtains the region (the **data channel**), what the region is, and what each side guarantees.

It replaces the named POSIX shared-memory regions (`shm_open`, `/dev/shm/ocudu-e3-…`) of earlier builds, which are gone:
there is one way to deliver by reference.

| Part                                                                        | Where                                                                                           | Status                       |
| --------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------- | ---------------------------- |
| Region layout (64-octet region header, rows with a 64-octet seqlock header) | `include/ocudu/dapp/e3/shared_region_layout.h`                                                  | unchanged, `layoutVersion` 1 |
| Data channel messages                                                       | `include/ocudu/dapp/e3/data_channel_protocol.h`                                                 | version 1, this page         |
| RAN side                                                                    | `lib/dapp/e3/data_channel.cpp`, `shared_region.cpp`                                             | implemented                  |
| dApp side, C++ (header only, no OCUDU dependency)                           | `include/ocudu/dapp/e3/data_channel_client.h`                                                   | implemented                  |
| dApp side, Python                                                           | `python/ocudu_e3/data_channel.py`, used by `E3Client`                                           | implemented                  |
| E2 "bulk by reference" for a co-located RIC                                 | [../e2/e2_bulk_by_reference.md](../e2/e2_bulk_by_reference.md), `lib/e2/bulk/e2_bulk_plane.cpp` | implemented                  |

## The sequence

```text
dApp                                   RAN (E3 agent)
 | E3-SetupRequest {capabilities: byReference, dataChannel, ...}  (SCTP or ZMQ)
 |-------------------------------------->|
 |   E3-SetupResponse {capabilities, dataChannel {path, token}}
 |<--------------------------------------|
 | connect(path)  [AF_UNIX SOCK_SEQPACKET]
 | HELLO {token, dAppIdentifier}  ------>|   token: this association, this dApp, once, within 30 s
 |<------ HELLO_ACK {accepted, resumeToken}
 | E3-SubscriptionRequest {deliveryMode byReference}
 |-------------------------------------->|   the function names its region(s)
 |<------ REGION {name, geometry} + fd   |   on the data channel, before the response
 |   E3-SubscriptionResponse {sharedRegion {regionName, ...}}
 |<--------------------------------------|
 | mmap(fd, PROT_READ)                   |
 |   E3-IndicationMessage {byReference {regionName, rowIndex, byteOffset, generation, leaseExpiryNs}}
 |<--------------------------------------|   copy the row, check the generation
 | E3-SubscriptionDelete ---------------->|
 |<------ REVOKE {name}                  |   before the response
 |<------ E3-SubscriptionResponse        |
```

Rules that follow from it:

- The agent grants `byReference` and `dataChannel` **together or not at all**. A dApp that asks for one without the
  other is granted neither, and nothing is ever sent on the channel to a dApp that did not negotiate it.
- A subscription by reference is refused (`invalidRequest`) until the dApp has connected the channel and its hello was
  acknowledged. A dApp waits for `HELLO_ACK` before it subscribes by reference.
- The descriptor of a region is sent before the response that names it, and a revocation before the response to the
  delete or modification that causes it. A dApp that reads the channel when it reads the response is in step.
- A dApp on another host can be granted the capability (the agent cannot tell) and cannot connect. It subscribes in
  band, with `fragmentation`. Nothing else changes for it.

## Channel protocol, version 1

The channel is generic transport. It says nothing about the RAN: it carries tokens, names and file descriptors.

- Socket: `AF_UNIX`, `SOCK_SEQPACKET`. The address is the `path` of `E3-DataChannel`. A leading `@` names the abstract
  namespace (the first octet of `sun_path` is zero, the rest of the text follows, no terminator); anything else is a
  path in the file system.
- Every message is **one packet**: an 8-octet header and the body of its type. Integers are little-endian.
- The largest packet is 128 octets. A receiver reads with a 128-octet buffer and treats a truncated packet (`MSG_TRUNC`,
  `MSG_CTRUNC`) as malformed.

Header:

| Offset | Size | Field        | Value                                                       |
| ------ | ---- | ------------ | ----------------------------------------------------------- |
| 0      | 4    | `magic`      | `0x43443345` (the octets `E3DC`)                            |
| 4      | 1    | `version`    | 1                                                           |
| 5      | 1    | `type`       | below                                                       |
| 6      | 2    | `body_bytes` | octets after the header; must equal the packet size minus 8 |

Messages:

| Type | Name        | Direction                | Body                                                                                                                                                                                   | Descriptor                   |
| ---- | ----------- | ------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------- |
| 1    | `HELLO`     | dApp → RAN, first packet | `token[16]`, `dapp_identifier u16`, `reserved u16 = 0` (20 octets)                                                                                                                     | none                         |
| 2    | `HELLO_ACK` | RAN → dApp               | `status u8` (0 accepted, 1 refused), `reserved[3]`, `resume_token[16]` (20 octets)                                                                                                     | none                         |
| 3    | `REGION`    | RAN → dApp               | `region_bytes u64`, `row_bytes u64`, `header_bytes u16`, `row_header_bytes u16`, `nof_rows u16`, `layout_version u16`, `name_bytes u8`, `reserved[7]`, then `name` (32 + 1..63 octets) | exactly one, in `SCM_RIGHTS` |
| 4    | `REVOKE`    | RAN → dApp               | `name_bytes u8`, `reserved[3]`, then `name`                                                                                                                                            | none                         |
| 5    | `BYE`       | either                   | `reason u8`, `reserved[3]`                                                                                                                                                             | none                         |

`BYE` reasons: 0 normal, 1 protocol error, 2 timeout, 3 overloaded, 4 session ended.

Behaviour:

1. **Hello.** The dApp sends `HELLO` with the token of its setup response and its dApp identifier. The RAN answers
   `HELLO_ACK`. On refusal it closes the connection; one status covers every reason (unknown, used or expired token,
   another dApp's identifier), so the answer tells a guesser nothing.
2. **Token.** 16 random octets (`getrandom`). It admits one connection, of the dApp identifier it was issued to, on the
   association it was issued for, for `token_lifetime` (30 s). It is compared in constant time against every live
   session. A new setup on the association replaces it.
3. **Resume.** `HELLO_ACK` carries the token of the _next_ connection of the same session. A dApp whose channel breaks
   while its E3 association lives connects again with it and is sent every region it holds once more. The resume token
   is single use too and ends with the association. Mappings that the dApp already holds stay valid across the break;
   delivery does not stop.
4. **Regions.** After the hello the RAN sends one `REGION` per region granted, with the read-only descriptor. The
   message is self-describing: a dApp can map and check the region from it alone. `name` is the `regionName` of
   `E3-SharedRegion` and of `E3-TensorLocation.posixShared`.
5. **Revocation.** `REVOKE` names a region that no subscription of the dApp uses any more. The dApp unmaps it. The RAN
   cannot unmap it for the dApp; see [what revocation guarantees](#leases-revocation-and-crashes).
6. **Nothing else from the dApp.** After `HELLO` the dApp sends only `BYE`. Any other packet, a second `HELLO` included,
   ends the connection with `BYE {protocol error}`. Descriptors that a dApp attaches to a packet are never received: the
   RAN reads without a control buffer and the kernel closes them.
7. **Overload.** With `maximum_pending_connections` (32) connections waiting for their hello, a further one is told
   `BYE {overloaded}` and closed. Its token is **not** spent: the dApp tries again after a short pause.

Bounds: 64 connections; 32 awaiting a hello; 2 s to send the hello; 2 s for a peer to take a queued message; 256
messages queued per peer; `SO_SNDBUF` bounded to `send_buffer_bytes` (default 64 KiB) on each accepted socket so large
host `net.core.wmem_default` settings (e.g. 32 MiB from `scripts/ocudu_performance`) cannot mask slow-peer backpressure
or defeat `send_timeout`; region names of 1 to 63 characters of `[A-Za-z0-9_.-]`; regions of at most 256 MiB.

Robustness, each with a test in `dapp_e3_data_channel` (`tests/unittests/dapp/e3_data_channel_test.cpp`):

| Condition                                                                          | Behaviour                                                                                                                                                                                                  |
| ---------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Malformed packet (short, long, wrong magic, version, length, type, reserved field) | `BYE {protocol error}`, connection closed, counted; other sessions and the dApp's own token unaffected                                                                                                     |
| Peer that never sends a hello                                                      | closed after `hello_timeout`                                                                                                                                                                               |
| Peer that does not read                                                            | messages queue, the worker never waits; closed after `send_timeout`; it resumes with its resume token                                                                                                      |
| Peer that died                                                                     | closed at the hang-up                                                                                                                                                                                      |
| Process out of file descriptors                                                    | the connection stays in the backlog, the listener pauses 100 ms instead of spinning, and is served once descriptors return; a region that cannot be created refuses its subscription (`resourceExhausted`) |
| Descriptors sent by the peer                                                       | never enter the agent                                                                                                                                                                                      |
| Reconnect                                                                          | resume token, regions sent again                                                                                                                                                                           |
| 2000 connect/grant/exit cycles over every exit path                                | descriptor table back to its size                                                                                                                                                                          |

**Thread model.** The channel has no thread. Its sockets do not block and are registered in one epoll descriptor, which
the transport of the agent (SCTP or ZMQ) watches next to its own sockets through the carrier hook
`sctp_carrier::event_descriptor()` / `on_event()`. A hello is served when it arrives, not at the next timer tick, and an
idle channel costs no wake-up. Timeouts run from the timer of the agent. Everything runs on the worker of the agent; no
radio thread touches the channel or a descriptor.

## Regions

A region is an **anonymous sealed memory file**:

1. `memfd_create(MFD_CLOEXEC | MFD_ALLOW_SEALING)`, `ftruncate` to its size, `posix_fallocate` (so that a full tmpfs
   refuses the subscription instead of raising `SIGBUS` in the gNB later).
2. The writer maps it once, `PROT_READ | PROT_WRITE`, `MAP_POPULATE`.
3. Seals: `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE | F_SEAL_SEAL`. The size is fixed; no new writable mapping
   and no `write()` are possible, for any holder of any descriptor of the file, for good; the seals cannot be changed.
   The kernel refuses `F_SEAL_WRITE` while the writer's mapping exists, which is why `F_SEAL_FUTURE_WRITE` (Linux 5.3)
   is the seal used. A kernel without it refuses the region, and by-reference subscriptions with it.
4. The descriptor that consumers receive is the file opened again `O_RDONLY` through `/proc/self/fd`. Without `/proc`
   the sealed descriptor itself is passed; the seals refuse a write through it all the same.

**The read-only guarantee** is therefore enforced by the kernel twice, and proved by
`dapp_e3_shared_region.a_consumer_can_neither_write_nor_map_writable_nor_resize`: `pwrite` fails, a `PROT_WRITE` shared
mapping fails, `mprotect` of a read-only mapping to writable fails, `ftruncate` fails, and opening `/proc/self/fd/N`
again for writing yields a descriptor that still cannot write, map writable, resize or change the seals. A named region
with mode bits could not give this against a peer of the same user.

What the change removes: nothing is entered in `/dev/shm`, so there is no name to collide with, to squat on or to find
left over after a crash, and the size of the `/dev/shm` mount (64 MiB by default in a container) no longer bounds
by-reference delivery.

**One exception, off by default.** With `e3ap_sctp.spectrum_sm: true` the compatibility function for the Spectrum
service model of the OpenAirInterface framework (RAN function 1) creates the named object `/e3_l2_sensing`, because the
dApps of that framework open it by the name their indications carry. It is not a region of this channel, it is not
accounted to the region budget (530 kB, fixed), and it holds sensing ranges, no I/Q
([e3sm_isac.md](e3sm_isac.md#the-spectrum-service-model-ran-function-1)).

**Layout.** As before (`shared_region_layout.h`, `layoutVersion` 1): a 64-octet region header, then `nofRows` rows of
`rowBytes`, each a 64-octet row header (seqlock generation, sequence, byte length, telemetry, cell, time) followed by
the tensor. A reader copies the bytes that a descriptor names and reads the row generation again; a different value is a
torn read and the copy is discarded. The object is then lost to that reader, which counts it
([who counts a lost object](#who-counts-a-lost-object)); the RAN does not.

**One region, many readers.** The subscriptions by reference of a RAN function share one region. For function 10
(`E3SM-OCUDU-PHY-DATA`) an object is taken from the portable store **once** and written to a row **once**, whatever the
number of subscriptions: each subscription follows the ring of recent objects with a cursor of its own, applies its own
filters and rate, and is sent an indication that names the same row. The store hands its queued chunks to the ring in
place (`portable_data_store::take()`), so the tensor is copied once on the worker of the agent, from the store queue
into the row; an object that has no row yet stays in the store queue, under the drop policy of its stream.

- Subscriptions with the same store parameters (stream, cell, sampling, queue depth, drop policy, requested interval)
  share one store subscription. The per-publication copy bound of the store (8 MiB) and its 32 slots then count the
  stream once, not once per subscriber.
- A reader that keeps up is never passed: the ring takes no new object while that would overwrite one such a reader has
  not been offered. A reader whose association is full, or that has not drained for 20 ms, loses the objects that the
  ring passes meanwhile; they are counted in its `droppedObjects` and in `indications_dropped`. One slow dApp can delay
  the others by at most those 20 ms, once.
- An object below the smallest by-reference threshold of its readers takes no row and is delivered in band.
- Function 17 (`E3SM-OCUDU-RAN-EVENTS`) delivers `slot.snapshot` by reference when its encoding reaches the threshold:
  see [e3_ran_functions.md](e3_ran_functions.md).

**Quotas.** `shared_region_budget_mib` (128) bounds all regions together; `shared_regions_per_dapp` (8) and
`shared_region_budget_per_dapp_mib` (64) bound what one dApp holds. A subscription that would exceed one is refused with
`resourceExhausted` and leaves nothing behind (no store subscription, no region, no descriptor sent). With the defaults
the region of function 10 is 8 rows of 4 MiB: 32 MiB for all its by-reference subscribers together, where the named
regions took 16 MiB per subscription.

### Leases, revocation and crashes

- **Row lease.** A committed row keeps its bytes for `shared_region_row_retention_us` (1000) at least: the writer does
  not take the row again before, and leaves the next object in the store queue instead. The descriptor states the end of
  that time as `leaseExpiryNs`, in nanoseconds of the realtime clock of the RAN host (the clock of the row header). A
  reader that copies before then finds the generation unchanged. Zero disables the guarantee and the field.
- **How long a row really lasts.** The lease is the floor. The writer goes round the rows, so a row keeps its object
  until the writer has written as many later ones as the region has rows: `rows × interval between two objects`. The
  descriptor of the region states the rows (`nofRows`).

  | Region                                                     | Rows                                    | Row                                | Objects                                                      | A row lasts                                                                                                       |
  | ---------------------------------------------------------- | --------------------------------------- | ---------------------------------- | ------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------- |
  | function 10 (`pusch.symbols`, `pusch.grid`, `srs.channel`) | `shared_region_rows` (8)                | 4 MiB                              | tens per second                                              | hundreds of milliseconds                                                                                          |
  | function 12 (E3SM-ISAC tensors)                            | `shared_region_rows` (8)                | one uplink grid of the widest cell | one per tensor product, per subscription and per observation | 8 tensors: 8 uplink slots (20 ms on a DDDSU cell at 30 kHz) with one grid product subscribed once, less with more |
  | function 17 (`slot.snapshot`)                              | 64, or `shared_region_rows` when larger | 128 KiB                            | one per slot of the grid of the subscription                 | 64 slots of that grid: 32 ms for every slot at 30 kHz, 64 ms at 15 kHz, 8 ms at 120 kHz                           |

  The region of the slot snapshots had the 8 rows of the others and rows of 512 KiB: 4 ms at one snapshot per slot of a
  30 kHz cell. A dApp that the operating system holds up for one scheduling quantum does not read within 4 ms, and on a
  loaded host a Python reader lost 90 of 5911 snapshots that way. The largest snapshot encodes into 54 KiB, so rows of
  128 KiB lose nothing, and 64 of them take 8 MiB of the budget of the dApp where 8 rows of 512 KiB took 4.

### Who counts a lost object

Three things can keep an object from a dApp, and each has one place where it is counted. Together they account for every
object; none of them is counted twice.

| What happened                                                                                                                                                      | Counted by                          | Where a dApp reads it                                                                                                                                       |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------ | ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------- |
| The RAN could not make the object: full queue, rate cap, a seam ring that overflowed, a slot without a snapshot                                                    | the RAN function                    | `dropped` of a record header (function 17), `droppedObjects` (function 10), `dropped` of `ISAC-ProductHeader` (function 12): cumulative, in the next object |
| The RAN made the indication and could not send it: queue of the association full, payload too large for the peer                                                   | the agent (`indications_dropped`)   | a gap in `E3-IndicationMessage.sequence`                                                                                                                    |
| The RAN sent the indication **and the dApp copied its row too late**: the row holds a later object (`overwritten`), or the writer took it during the copy (`torn`) | **the reader, and only the reader** | a gap in the sequence of the indications that the client library delivers, and the counters below                                                           |

The third kind cannot be counted by the RAN. It wrote the object, announced it and gave the row its lease; it does not
learn whether a holder of the mapping read it, and it takes no lock and makes no system call for a reader (the writer of
a region of function 10 runs on the worker of the agent, but nothing of this may ever reach a radio thread, and a reader
that had to acknowledge would make the RAN wait for the slowest dApp). So `dropped` stays 0 for it, by design, and the
reference readers count it:

| Reader                        | Counters                                                                                                                                                                                                                                                                                                     |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| C++ (`data_channel_client.h`) | `e3_region_mapping::read_checked()` returns `copied`, `overwritten`, `torn` or `invalid`; `e3_region_mapping::counters()` and `e3_data_channel_client::read_counters()` (all regions of the session, revoked ones included) give `copied`, `overwritten`, `torn`, `invalid`, `lost()` and `oldest_copied_ns` |
| Python (`ocudu_e3`)           | `SharedRegionReader.read_checked()` and `.counters`; `E3Client.by_reference_reads` (the session) and `E3Client.by_reference_reads_of[subscription_id]`: `copied`, `overwritten`, `torn`, `unmapped`, `lost`, `oldest_copied_ns`. `E3Client.torn_reads` remains the total of the lost ones                    |

`oldest_copied_ns` is the largest age of a row at the time it was copied (the realtime clock of the host against the
time in the row header). It is the early warning: a reader whose value approaches the time a row lasts, in the table
above, is about to lose objects. A dApp that sees `overwritten` grow reads sooner (take the indication from the socket
as it arrives and copy the row then, as the Python client does, and process it afterwards), asks for a slower stream
(`everyNSlots`, `periodicity`), or asks the operator for more rows (`shared_region_rows`). A dApp that must not lose an
object subscribes in band: there the queue of the association holds it, and a full queue is counted by the RAN.

- **Subscription end** (delete, expiry of `subscriptionTime`, modification to in band, release, loss of the
  association): the dApp is sent `REVOKE` for every region that none of its subscriptions uses any more.
- **Region end.** When the last holder of a region is gone the region is **retired** before it is freed: every row takes
  an odd generation above every generation a descriptor ever named, and the header `write_index` becomes `NO_ROW`. A
  reader that still maps the region discards every copy from then on, whether or not it has read the revocation. Its
  mapping keeps the pages alive until it unmaps; the memory returns to the system then.
- **What revocation does not do.** A region that other dApps still use stays live, and a dApp that ignores `REVOKE` and
  keeps its mapping can go on reading the rows of the streams in it. The per-subscription filters (RNTI, rate) select
  what a dApp is _sent_, not what its mapping can read: every reader of a region can read every row of it. Access
  control is at the grant of the region. See [security_model.md](security_model.md).
- **Crash of the dApp:** its connection hangs up, its association is lost, its grants end. Nothing of it remains in the
  agent.
- **Crash of the agent:** the listening socket and every descriptor close with the process; the memory of a region is
  freed when its last mapping goes. Nothing is left in `/dev/shm`. A socket _file_ (when a path is configured) is the
  one thing that can remain; the next start replaces a socket file that nobody listens on and refuses to start on one
  that is live.

Tests: `dapp_e3_shared_region.*`, `dapp_e3_data_channel.no_descriptor_is_left_after_churn`,
`dapp_e3ap_sctp_server.subscription_expiry_reclaims_shared_memory_and_admission_budget`,
`…shared_region_memory_returns_to_zero_across_modifications`,
`…subscriptions_by_reference_share_one_region_and_one_store_subscription_per_stream`.

## Containers: why named regions are gone, and what a deployment mounts

The product runs the gNB in one container and dashboards and dApps in others, on one host
(`modes/oran72/docker-compose.yml` of the loopback testbed: `rul-gnb` and `rul-dash` on a bridge network, each with its
own network, IPC and mount namespace).

|                                | Named region in `/dev/shm` (removed)                                                                                         | Descriptor over the data channel                           |
| ------------------------------ | ---------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------- |
| What the containers must share | the IPC namespace (`ipc: shareable` + `ipc: container:…`) or the `/dev/shm` mount: **all** POSIX and System V IPC of the gNB | **one directory** holding one socket                       |
| Access control                 | file mode bits; a peer of the same user can open the region for writing                                                      | token bound to the E3 session; read-only descriptor; seals |
| After a crash                  | names remain in `/dev/shm`                                                                                                   | nothing (a stale socket file is replaced)                  |
| Size bound                     | the `/dev/shm` mount                                                                                                         | the memory accounting of the container                     |

The loopback validation found that by-reference delivery "cannot be used from another container in the oran72 compose
setup (no shared IPC)". The data channel needs less than that fix did, so named regions were removed completely rather
than kept as a second way.

- **Same network namespace** (a dApp on the host with a host-network gNB, or a sidecar with
  `network_mode: service:gnb`): nothing to configure. The default address is abstract (`@ocudu-e3-data-<pid>-<random>`),
  reachable exactly where the E3 SCTP loopback is.
- **Separate containers** (the product layout): set `dapp.e3ap_sctp.data_channel_path` to a path in a directory that
  both containers mount **at the same path**, because the setup response states the path as the gNB sees it.

```yaml
# gNB configuration
dapp:
  e3ap_sctp:
    data_channel_path: /run/ocudu-e3/data.sock
    data_channel_mode: "0660" # "0666" when the dApp runs as another user without a common group
```

```yaml
# compose: one volume, mounted by the gNB and by each by-reference consumer
services:
  gnb:
    volumes: ["e3-data:/run/ocudu-e3"]
  dash:
    volumes: ["e3-data:/run/ocudu-e3"]
volumes:
  e3-data:
```

File descriptor passing and the mapping work across containers of one host: the kernel is the same, and a memory file
belongs to no mount or IPC namespace. `SO_PEERCRED` reports the peer's user as the namespace of the gNB sees it; a
process ID from another PID namespace reads as 0.

## GPU consumers

A memory file is host memory. It serves a GPU consumer exactly as the named region did, and no better; measured on a
GH200 (`impl/PERF.md` §8.5, `tests/benchmarks/dapp/shared_region_backing_benchmark.cpp`).

| Case                                                                    | Path                                                                                                                                                                                                                                  | Change in this work                                                                                                                                                                                                                                                                                         |
| ----------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| (a) The producer's data is **GPU resident** (Class-C CUDA publications) | CUDA IPC: the `acceleratorIpc` location of the tensor descriptor (memory handle, ready-event handle) and the export pool of the Class-C process ABI (`include/ocudu/dapp/ipc/publication_route.h`, `lib/phy/upper/.../*export_pool*`) | **none.** No product change; a memory file neither helps nor hinders it. The E3 agent still does not _produce_ `acceleratorIpc` descriptors (known limitation, unchanged)                                                                                                                                   |
| (b) **Host region, GPU consumer**                                       | the dApp maps the region read-only, optionally registers the mapping (`cudaHostRegister(base, bytes, cudaHostRegisterDefault)`), and copies rows to the device (`cudaMemcpy`)                                                         | none needed: registration succeeds on a `PROT_READ` mapping of the sealed memory file at the cost of the named region (32 µs for 6 MiB), and the copy takes the same time (11.8 µs for 1.5 MB, registered or not). `cudaHostRegisterReadOnly` is `cudaErrorNotSupported` on that platform for every backing |
| (c) **Unified / coherent memory** (Grace Hopper, GB10)                  | the consumer may use the mapping in place where the platform shares host pages with the device; the `managedCoherent` memory domain is declared in the grammar                                                                        | not produced by the agent: regions are `sharedFd` only                                                                                                                                                                                                                                                      |

Run with the GPU of the build host: `shared_region_backing_benchmark -m gpu` (needs a CUDA build), see
[Evidence](#evidence).

A device copy is asynchronous work on a row that the writer will reuse: copy the row to memory of the dApp first (the
checked copy), or complete the device copy and check the generation before `leaseExpiryNs`.

## Evidence

Method as `impl/PERF.md` §2/§5: GH200 (72 Neoverse-V2 cores, 64 KiB pages), builder container pinned to cores 40–47
(agent 42, publisher 43, subscribers 44–47), `e3_agent_benchmark` over loopback SCTP, **11 alternated runs** of base and
new, median [Q1..Q3]. Base is `77bd9747ad` (named `shm_open` regions, one region and one store subscription per
subscriber); new is this work. The container has a 2 GiB `/dev/shm`; with the default of 64 MiB the baseline cannot
create more than four of its regions.

Series names: `small` = 45-octet PUSCH CRC record, `large367k` / `large734k` / `large` = PUSCH symbol objects of 367 kB
/ 734 kB / 1.47 MB; `byref` / `inband` = delivery; `100hz` / `2khz` paced, `sat` = as fast as the agent delivers with
two objects in flight; `sN` = N subscribers. "Equal within noise": the interquartile ranges overlap or the medians
differ by less than 1 %. The host is shared: the load average during each series is in the last column. Three earlier
series are not reported: the first two measured earlier code (and in the first the baseline runs were not isolated from
each other, see below), the third ran under a load average of up to 30.

**Latency, publication call to the subscriber holding the checked copy (µs).**

| Series                   | p50 base             | p50 new              | p99 base             | p99 new              | p99.9 base / new | Verdict p50; p99                                         | Load avg  |
| ------------------------ | -------------------- | -------------------- | -------------------- | -------------------- | ---------------- | -------------------------------------------------------- | --------- |
| small_inband_2khz_s1     | 759 [635..956]       | 1008 [681..1530]     | 1571 [1483..2166]    | 2413 [1324..2912]    | 1589 / 2574      | equal within noise (+32.9%); equal within noise (+53.6%) | 2.0..2.9  |
| small_byref_2khz_s1      | 886 [554..1122]      | 1028 [715..1293]     | 1572 [1074..2050]    | 2043 [1553..2506]    | 2079 / 2077      | equal within noise (+16.0%); equal within noise (+29.9%) | 1.6..2.0  |
| small_byref_sat_s16      | failed               | 2151 [2141..2156]    | failed               | 2663 [2654..2675]    | failed / 2718    | n/a; n/a                                                 | 1.6..1.8  |
| large367k_byref_100hz_s1 | 595 [583..600]       | 592 [587..599]       | 1106 [1103..1112]    | 1110 [1100..1124]    | 1130 / 1165      | equal within noise (-0.5%); equal within noise (+0.4%)   | 1.6..3.1  |
| large367k_byref_sat_s1   | 1120 [1119..1120]    | 1109 [1108..1110]    | 1267 [1130..1452]    | 1146 [1131..1448]    | 1268 / 1147      | equal within noise (-1.0%); equal within noise (-9.5%)   | 3.1..3.1  |
| large367k_byref_sat_s4   | 1302 [1299..1306]    | 1150 [1149..1152]    | 1350 [1343..1366]    | 1181 [1180..1220]    | 1386 / 1204      | better by 11.6%; better by 12.5%                         | 3.1..3.2  |
| large367k_byref_sat_s16  | 1985 [1956..2009]    | 1285 [1280..1288]    | 2160 [2149..2647]    | 1376 [1373..1390]    | 2228 / 1412      | better by 35.3%; better by 36.3%                         | 3.2..3.6  |
| large734k_byref_sat_s1   | 1186 [1181..1190]    | 1152 [1151..1153]    | 1253 [1240..1474]    | 1237 [1187..1530]    | 1257 / 1238      | better by 2.9%; equal within noise (-1.3%)               | 3.6..5.9  |
| large_byref_100hz_s1     | 710 [707..740]       | 718 [685..780]       | 1224 [1220..1263]    | 1253 [1215..1466]    | 1284 / 1820      | equal within noise (+1.1%); equal within noise (+2.4%)   | 4.4..8.1  |
| large_byref_sat_s1       | 1203 [1201..1205]    | 1174 [1174..1175]    | 1228 [1222..1246]    | 1194 [1189..1204]    | 1237 / 1195      | better by 2.4%; better by 2.8%                           | 4.4..4.4  |
| large_byref_sat_s4       | 1602 [1560..1609]    | 1220 [1218..1222]    | 1723 [1693..1728]    | 1250 [1247..1255]    | 1792 / 1258      | better by 23.9%; better by 27.5%                         | 4.1..4.1  |
| large_byref_sat_s16      | failed               | 1232 [1220..1276]    | failed               | 1491 [1471..1601]    | failed / 1718    | n/a; n/a                                                 | 2.3..8.0  |
| large_inband_sat_s1      | 11409 [11397..11438] | 11446 [11432..11467] | 11798 [11621..12032] | 11849 [11815..12233] | 13628 / 13768    | equal within noise (+0.3%); equal within noise (+0.4%)   | 8.0..16.8 |

**Throughput, agent CPU and producer CPU.**

| Series                   | objects/s per subscriber base | new               | MB/s per subscriber base / new | delivered base / new | agent CPU us/object base | new                     | Verdict CPU                | allocations/object base / new | publisher CPU us/object base / new | torn reads base / new | runs failed base / new |
| ------------------------ | ----------------------------- | ----------------- | ------------------------------ | -------------------- | ------------------------ | ----------------------- | -------------------------- | ----------------------------- | ---------------------------------- | --------------------- | ---------------------- |
| small_inband_2khz_s1     | 1999 [1999..2000]             | 1999 [1999..2000] | 0.1 / 0.1                      | 1.0000 / 1.0000      | 8.7 [8.6..9.0]           | 8.6 [8.6..8.8]          | equal within noise (-0.3%) | 61 / 61                       | 50.2 / 50.2                        | 0 / 0                 | 0 of 11 / 0 of 11      |
| small_byref_2khz_s1      | 1999 [1999..2000]             | 1999 [1999..1999] | 0.1 / 0.1                      | 1.0000 / 1.0000      | 8.6 [8.5..8.7]           | 8.6 [8.5..8.6]          | equal within noise (-0.8%) | 61 / 61                       | 50.2 / 50.3                        | 0 / 0                 | 0 of 11 / 0 of 11      |
| small_byref_sat_s16      | failed                        | 6073 [6017..6096] | failed / 0.3                   | failed / 1.0000      | failed                   | 99.3 [99.1..99.6]       | n/a                        | failed / 932                  | failed / 163.3                     | 0 / 0                 | 11 of 11 / 0 of 11     |
| large367k_byref_100hz_s1 | 100 [100..100]                | 100 [100..100]    | 36.7 / 36.7                    | 1.0000 / 1.0000      | 63.3 [62.1..67.9]        | 65.7 [57.8..68.7]       | equal within noise (+3.8%) | 125 / 115                     | 59.5 / 60.6                        | 0 / 0                 | 0 of 11 / 0 of 11      |
| large367k_byref_sat_s1   | 1790 [1782..1797]             | 1807 [1804..1811] | 657.0 / 663.1                  | 1.0000 / 1.0000      | 35.9 [35.4..36.7]        | 30.7 [30.2..31.3]       | better by 14.6%            | 116 / 106                     | 552.7 / 547.6                      | 0 / 0                 | 0 of 11 / 0 of 11      |
| large367k_byref_sat_s4   | 1511 [1508..1519]             | 1717 [1714..1722] | 554.6 / 630.2                  | 1.0000 / 1.0000      | 139.2 [137.6..141.9]     | 58.8 [57.7..59.1]       | better by 57.8%            | 461 / 418                     | 655.1 / 576.4                      | 0 / 0                 | 0 of 11 / 0 of 11      |
| large367k_byref_sat_s16  | 934 [832..941]                | 1469 [1462..1470] | 342.9 / 539.1                  | 1.0000 / 1.0000      | 547.3 [536.6..561.9]     | 157.8 [157.3..159.0]    | better by 71.2%            | 1835 / 1668                   | 1060.7 / 674.1                     | 0 / 0                 | 0 of 11 / 0 of 11      |
| large734k_byref_sat_s1   | 1691 [1681..1697]             | 1743 [1731..1745] | 1240.7 / 1279.3                | 1.0000 / 1.0000      | 68.0 [65.8..70.9]        | 52.6 [51.4..52.8]       | better by 22.7%            | 122 / 106                     | 585.7 / 567.9                      | 0 / 0                 | 0 of 11 / 0 of 11      |
| large_byref_100hz_s1     | 100 [100..100]                | 100 [100..100]    | 146.7 / 146.7                  | 1.0000 / 1.0000      | 118.2 [114.9..129.7]     | 107.9 [102.9..119.7]    | equal within noise (-8.7%) | 144 / 115                     | 96.8 / 95.1                        | 0 / 0                 | 0 of 11 / 0 of 11      |
| large_byref_sat_s1       | 1659 [1656..1664]             | 1703 [1701..1707] | 2434.7 / 2500.1                | 1.0000 / 1.0000      | 79.2 [77.4..80.4]        | 63.6 [63.3..64.0]       | better by 19.7%            | 135 / 106                     | 596.9 / 581.2                      | 0 / 0                 | 0 of 11 / 0 of 11      |
| large_byref_sat_s4       | 1197 [1181..1208]             | 1627 [1624..1631] | 1756.9 / 2388.0                | 1.0000 / 1.0000      | 308.9 [305.3..315.9]     | 93.2 [91.3..93.7]       | better by 69.8%            | 537 / 418                     | 828.8 / 608.7                      | 0 / 0                 | 0 of 11 / 0 of 11      |
| large_byref_sat_s16      | failed                        | 1383 [1346..1392] | failed / 2030.2                | failed / 1.0000      | failed                   | 197.6 [193.1..220.1]    | n/a                        | failed / 1668                 | failed / 715.6                     | 0 / 0                 | 11 of 11 / 0 of 11     |
| large_inband_sat_s1      | 175 [174..175]                | 174 [174..175]    | 256.4 / 255.7                  | 1.0000 / 1.0000      | 4657.2 [4650.7..4674.3]  | 4678.6 [4669.0..4685.2] | equal within noise (+0.5%) | 3045 / 3045                   | 5667.7 / 5682.8                    | 0 / 0                 | 0 of 11 / 0 of 11      |

**One-off costs of the new path (µs; median over the runs of the per-run median over the subscribers).**

| Series                   | data channel connect + hello | subscription request to response | descriptor receive + mmap |
| ------------------------ | ---------------------------- | -------------------------------- | ------------------------- |
| small_byref_2khz_s1      | 47.0 [45.2..48.0]            | 2095.8 [2091.8..2121.6]          | 19.7 [18.5..21.4]         |
| small_byref_sat_s16      | 11900.6 [10840.1..13848.7]   | 2314.5 [2170.5..2340.9]          | 7.8 [7.5..8.3]            |
| large367k_byref_100hz_s1 | 47.2 [45.2..48.4]            | 1557.2 [1548.3..1596.2]          | 18.7 [18.1..19.4]         |
| large367k_byref_sat_s1   | 46.5 [45.4..47.8]            | 1542.5 [1522.5..1564.5]          | 19.5 [18.6..19.9]         |
| large367k_byref_sat_s4   | 70.4 [68.7..74.3]            | 1492.3 [1484.5..1514.9]          | 17.8 [17.0..18.4]         |
| large367k_byref_sat_s16  | 13827.2 [10329.5..17343.8]   | 1642.3 [1549.4..1683.3]          | 7.9 [7.3..8.4]            |
| large734k_byref_sat_s1   | 54.1 [51.4..55.3]            | 1635.6 [1612.2..1655.6]          | 19.6 [18.2..21.6]         |
| large_byref_100hz_s1     | 47.1 [44.9..49.6]            | 1532.1 [1486.1..1547.6]          | 19.6 [18.4..21.1]         |
| large_byref_sat_s1       | 43.4 [41.8..45.1]            | 1310.2 [1304.2..1340.1]          | 16.8 [15.8..17.6]         |
| large_byref_sat_s4       | 69.0 [66.8..69.3]            | 1371.9 [1365.5..1391.5]          | 17.5 [17.0..18.0]         |
| large_byref_sat_s16      | 11856.9 [11306.8..17325.0]   | 1769.2 [1591.0..1800.9]          | 8.1 [7.8..8.9]            |

Reading:

- **One subscriber: latency equal, agent CPU lower.** 367 kB to 1.47 MB by reference: p50 and p99 equal within noise or
  up to 3 % better; agent CPU per object 15 to 23 % lower at saturation and equal at 100 Hz. The gain is the copy that
  `portable_data_store::take()` removes. The 45-octet records of a by-reference subscription (which travel in band) and
  the in-band control series are equal. No torn read and no lost object in any run.
- **Fan-out: 4 subscribers 58 to 70 % less agent CPU per object, 16 subscribers 71 % less**, 12 to 36 % lower latency
  and 14 to 57 % more throughput, because the object is taken from the store and written once instead of once per
  subscriber. The producer gains as well: its CPU per object falls from 829 to 609 µs with 4 subscribers of the 1.47 MB
  object and from 1061 to 674 µs with 16 of the 367 kB object, since it copies into one store queue.
- **Limits of the baseline that are gone.** 1.47 MB objects to 16 subscribers do not work on the baseline: the store
  copies at most 8 MiB per publication over all subscribers, which is five such objects (`large_byref_sat_s16`, 11 of 11
  baseline runs fail). They work here (1383 objects/s, 2.0 GB/s per subscriber). Sixteen by-reference subscriptions to a
  small stream exceed the baseline's 256 MiB region budget (`small_byref_sat_s16`: 16 regions of 16.7 MiB) and take one
  region of 33.5 MiB here.
- **Named regions leak.** A baseline run that ends early leaves its regions in `/dev/shm`; in the first series the runs
  after such a failure found `/dev/shm` full (2 GiB) and failed with `ENOSPC`. The baseline runs of the reported series
  each start from an empty `/dev/shm`. A memory file leaves nothing.
- **One-off costs.** Connecting the channel, the hello and its acknowledgement: 43 to 70 µs. Receiving the descriptor
  and mapping the region: 8 to 20 µs. The subscription that creates the region of a function takes 1.3 to 2.3 ms on the
  worker of the agent, during which it serves nothing else; nearly all of it is reserving and pre-faulting the region of
  16.8 MiB (rows of 2 MiB in the runs with large objects) or 33.5 MiB (`posix_fallocate`, `MAP_POPULATE`). The baseline
  paid that for every subscription; this pays it once per function. With 16 subscribers the channel figure is 10 to 17
  ms: the benchmark starts 16 subscriber threads on four cores at once, and the cause was not isolated further.
- **Spread of the paced small-record series.** At 2 kHz the median latency of a run lies anywhere between 0.55 and 1.5
  ms on both trees and for both deliveries (an object waits for the next 1 ms tick of the agent, and in some runs for
  the one after). The medians of base and new overlap; the cause of the spread is in neither path specifically and was
  not found.
- **Region and descriptor at the level of the kernel** (`impl/PERF.md` §8, `shared_region_backing_benchmark`, 45 B to 4
  MiB, reader in another process with the descriptor passed over a Unix socket): throughput, latency and first touch of
  a sealed memory file equal those of `shm_open`; creating it takes 11 µs instead of 27 µs; sealing adds 1.4 µs once.
  The agent-level benchmark above stops at 1.47 MB, the largest object its publisher makes.
- **GPU, run again for this work** (GH200, one run per cell, CUDA 12.9): `cudaHostRegister` of the region 30.5 µs (1.5
  MB payload) and 62.9 µs (4 MiB) on the sealed memory file against 31.9 and 54.6 µs on `shm_open`; host to device copy
  from the reader's read-only mapping 12.1 and 20.6 µs against 12.2 and 20.8 µs; device bytes verified.

**Nothing was added on a radio thread.** `git diff 77bd9747ad` is empty for `lib/phy`, `lib/scheduler`, `lib/mac`,
`lib/fapi_adaptor`, `lib/du`, `lib/dapp/ipc`, `lib/dapp/runtime` and the telemetry publisher. The portable data store
gained one function, `take()`, on its consumer side (107 lines added, none changed): the producer functions `publish()`,
`claim()`, `has_active()` and `demand()` are as they were. The regions, the ring and the channel are reached from the
worker of the agent only. With N by-reference subscribers of one stream a publication is copied into **one** store queue
instead of N, so the producer does less: the publisher's CPU per object in the table above falls with the number of
subscribers. `dapp_telemetry_isolation.no_producer_allocation` still passes.

## What a libe3 dApp implements to use the channel

For the proposal to Northeastern. Nothing here is specific to OCUDU's service models.

1. State the capability bits `byReference` (1) and `dataChannel` (3) in `E3-SetupRequest.capabilities`; use delivery by
   reference only if **both** come back granted and `E3-SetupResponse.dataChannel` is present.
2. Open `AF_UNIX`/`SOCK_SEQPACKET`, connect to `dataChannel.path` (leading `@`: abstract namespace), send `HELLO` with
   `dataChannel.token` and the dApp identifier, wait for `HELLO_ACK {accepted}`, keep its `resume_token`.
3. Receive with `recvmsg` and a control buffer (`MSG_CMSG_CLOEXEC`): for `REGION`, take the one descriptor from
   `SCM_RIGHTS`, check the geometry (`region_bytes == header_bytes + nof_rows * row_bytes`, `fstat` size equal,
   `layout_version` 1), `mmap(PROT_READ, MAP_SHARED)`, close the descriptor, key the mapping by name. For `REVOKE`,
   unmap. Close any descriptor that arrives where none is expected.
4. Send `E3-SubscriptionRequest` with `deliveryMode byReference` (and `minimumByReferenceBytes` if wanted) after the
   acknowledgement; read the channel when the response arrives.
5. For an indication with `byReference`: find the mapping by `location.posixShared.regionName`; check that the row
   generation equals `generation`; copy `byteLength` octets at `byteOffset`; read the row generation again; discard on a
   difference. Count discards.
6. On a broken channel: connect again with the resume token. On `BYE {overloaded}`: wait and retry with the same token.

That is about 250 lines; `include/ocudu/dapp/e3/data_channel_client.h` (C++, header only, depends on the two layout
headers and POSIX) and `python/ocudu_e3/data_channel.py` are complete references and can be copied.

For libe3's **RAN** side (OAI): issue the token, serve the hello, send `REGION` with `SCM_RIGHTS`, write rows with the
seqlock sequence of `shared_region_layout.h`.

### What the shared grammar should say differently

Nothing was changed in `schemas/e3/e3ap-shared-1.0.0.asn1`. Proposed for the next append-only revision, with the lead
and libe3:

1. **The comment on `E3-DeliveryMode`** says "The RAN maps one region for a subscription". It should say that the region
   may serve several subscriptions and dApps, and that the indication's `regionName` is what selects the mapping.
2. **`E3-SubscriptionResponse.sharedRegion` is a single region.** A function may deliver through more than one (per
   stream, per size class). Either make it a list in an addition
   (`sharedRegions SEQUENCE (SIZE (1..8)) OF E3-SharedRegion`) or state that the `REGION` messages of the data channel
   are authoritative and `sharedRegion` names one of them. The agent states the first region today and both clients
   already map by name from the channel.
3. **`leaseExpiryNs` has no stated clock or meaning.** Proposed text: "the time, in nanoseconds of the realtime clock of
   the RAN host, until which the RAN does not rewrite the row".
4. **`E3-TensorLocation.posixShared` is used for regions of either kind**, named or passed by descriptor. The name is
   historical; a comment should say that the memory domain (`sharedFd`) tells how the region is obtained.
   `posixShared(4)` as a _memory domain_ is no longer produced by OCUDU.
5. **The comment on `E3-DataChannel`** should point to the channel protocol (this page) and say that `byReference` over
   `sharedFd` regions needs `dataChannel`.
6. **`layoutId`** has no registry. Function 17 uses 1 for "the row holds the complete encoded indication"; the
   identifier registry of the libe3 proposal should gain a column for it, per service model.

## E2: bulk by reference for a co-located RIC

Implemented: [../e2/e2_bulk_by_reference.md](../e2/e2_bulk_by_reference.md). The E2 agent of the DU reuses what this
page specifies, unchanged: the sealed regions, the channel protocol, its tokens, resume tokens, `SO_PEERCRED` checks and
revocations, and both readers. What differs from E3:

- **Negotiation.** The RIC wraps the RIC Action Definition of a REPORT action in `OCUDU-BulkActionDefinition` (module
  `schemas/e2/e2sm-ocudu-bulk.asn`); the node wraps the RIC Indication Header in `OCUDU-BulkIndicationHeader`, which
  offers the channel (path, token, peer identifier) in band until the RIC connects. E2AP has no place for the offer in
  the subscription response.
- **Token.** Bound to the TNL association of one RIC; the peer identifier of the HELLO is the index of the RIC among the
  RICs of the node.
- **Rows.** A row holds the encoded indication message of the service model (as function 13 of E3 does for the SRS
  copy), so the RIC decodes it with its usual E2SM decoder.
- **Regions.** One per RAN function per RIC; the bulk plane of the E2 agent has its own channel, worker thread and
  budget (`e2.bulk`), apart from those of the E3 agent.
- **Fallback.** Every report that cannot go by reference travels in band, with the reason in the header; the node never
  withholds a report while the RIC connects.

## Sources

The by-reference descriptors and the data channel are OCUDU additions to the shared grammar, proposed to Northeastern
(libe3/OAI). The zero-copy and GPU-resident needs that shaped the tensor descriptor are NVIDIA Aerial's (cuSense). The
E2 extension is planned with Cohere for E2SM-LLC (O-RAN WG3). `memfd_create`, file seals and `SCM_RIGHTS` are Linux
facilities; nothing of another implementation is copied.
