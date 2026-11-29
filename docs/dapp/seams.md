<!-- SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Open-MPI -->

# RAN seams: typed observation points without eBPF

A _seam_ is a named, versioned observation point compiled into OCUDU. A call site offers a typed record to the seam.
While nobody subscribes, the call site pays one relaxed atomic load and one branch that is predicted not taken. While
somebody subscribes, the record is copied into a lock-free ring and a non-real-time worker hands it to the consumers.
Nothing a consumer does can block or slow the RAN thread: when a ring is full, the record is dropped and counted.

The hook catalogue follows the one that **Microsoft Janus / jbpf** published for its vRAN integration (`jbpf` hooks in
`srsRAN_Project_jbpf`, codelets in `jrtc-apps`). OCUDU keeps the _places_ and the _contents_ of those hooks and replaces
the mechanism: no bytecode, no verifier, no JIT. Code that runs inline is host code or a signed in-process dApp;
everything else receives copies.

Slot-synchronous reads and writes (slot clock, slot snapshot, slot mailbox) are described in
[slot_timing.md](slot_timing.md).

## Where the code lives

| Path                                                      | Content                                                                                                             |
| --------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------- |
| `include/ocudu/instrumentation/seams/seam.h`              | Seam identifiers, descriptors, `armed()`, `emit()` and the `OCUDU_SEAM` hook. The only header a call site includes. |
| `include/ocudu/instrumentation/seams/seam_records.h`      | Record header and the typed records. Plain data, no RAN types.                                                      |
| `include/ocudu/instrumentation/seams/seam_registry.h`     | Consumer API: list, arm, disarm, filter, drain, counters.                                                           |
| `include/ocudu/instrumentation/seams/seam_drain_worker.h` | Non-real-time worker and the tap interface.                                                                         |
| `lib/instrumentation/seams/`                              | Implementation, library `ocudu_seams`.                                                                              |

The registry sits in `instrumentation`, beside the tracers, because it is the same kind of object: a process-wide
facility that call sites in every layer reach through a header, and that costs nothing while it is off. The library has
no dependency (not even on the logger), so the scheduler, the FAPI adaptors, the DU manager and the CU-CP can all host
seams without new link edges between them.

## The hook

```cpp
#include "ocudu/instrumentation/seams/seam.h"

// One line at the call site. The statements run only while the seam is armed.
OCUDU_SEAM(fapi_crc, emit_crc_records(msg));
```

`OCUDU_SEAM(name, statements...)` expands to `if (unlikely(armed(seam_id::name))) { statements; }`. The record is built
by a function that is kept out of line, so the hot function grows by one load, one compare and one branch. The builder
fills a plain-data record and calls `seams::emit(record, where)`. `where` is a `seam_point`: cell index, RNTI, SFN, slot
and numerology, each optional. The registry uses it to filter and stamps it into the record header.

## What happens to a record

```text
 RAN thread                                  non-real-time
 ──────────                                  ─────────────
 OCUDU_SEAM(x, emit(rec, where))
   armed? ── no ──► return               (1 relaxed load + 1 branch)
   filter (cell / RNTI / one-in-N) ── miss ──► count, return
   claim a ring slot ── full ──► count a drop, return
   stamp header, copy payload, publish
                                             seam_drain_worker::run_once()
                                               ├─► taps (E3 streams, E2SM providers, recorders, dApps)
                                               └─► seam.stats records
```

- **Ring.** One bounded multi-producer, single-consumer ring per seam, allocated on the first subscription and kept for
  the life of the process. Slots have a fixed size (32-byte header plus the record of the seam, rounded to a cache
  line). A producer claims a slot with one compare-and-swap; the claim loop is bounded (16 attempts) so that contention
  cannot stall a real-time thread. There is no allocation, no lock and no system call on the producer side. The time
  stamp is a `steady_clock` read, which is a vDSO call on Linux.
- **Header.** Monotonic time in nanoseconds, the position of the record in its seam, the seam identifier, the payload
  size, and the `seam_point`.
- **Records.** Fixed-size plain data of at most 256 bytes, with a version in the descriptor. The one exception is
  `msg.copy`, whose record is a 64-byte fixed part followed by the octets of a message, up to 8192 bytes in all
  (`max_variable_record_payload_bytes`): the ring copies only the octets that the record states. A message that carries
  a list (a FAPI request with many PDUs) produces one record per element. Records never contain RAN C++ types, so a
  refactor of the RAN does not change them.
- **Bulk area.** A payload too large for a ring (the resource elements of an SRS reception, tens to hundreds of
  kilobytes) goes by reference: the record names a slot of the bulk area of its seam and the generation of the slot
  (`seam_bulk_area.h`). The area is a fixed set of equal slots, allocated and touched when the consumer reserves it and
  kept for the life of the process. A producer takes a slot with one compare and swap per slot it looks at, fills and
  publishes it, and emits the record with `try_emit()`; a record that the ring refuses gives its slot back. The consumer
  opens the slot, reads it and closes it. A published slot that nobody opens within its lease (50 ms) goes back to the
  producers, and a consumer that opens it late finds another generation. Only `srs.raw` has one.
- **Filter.** One filter per seam: a cell, an RNTI, and a decimation factor. It runs before the copy.
- **Arming.** `seam_registry::arm()` and `disarm()` count subscribers. The seam is armed while the count is not zero.
- **Drain worker.** `seam_drain_worker` owns the consumer side of every ring. It either runs its own thread
  (`start(poll_period)`) or is driven from an existing non-real-time executor (`run_once()`). While no tap is subscribed
  the thread sleeps for up to a second at a time, so a worker without consumers costs one wake-up per second. When the
  last tap of a seam leaves, the worker discards the records that the seam still holds, so that a later subscriber
  receives nothing that precedes its subscription. A _tap_ subscribes to a set of seams and receives `(header, payload)`
  on the worker thread. A tap bounds its own work.

## Consumer API

```cpp
#include "ocudu/instrumentation/seams/seam_drain_worker.h"

using namespace ocudu::seams;

// (1) List what this binary offers.
for (const seam_descriptor& d : seam_registry::descriptors()) {
  // d.id, d.name, d.layer, d.trigger, d.cost, d.record_version, d.record_bytes
}

// (2) Subscribe a tap. Subscribing arms the seams, removing the tap disarms them.
struct my_tap final : seam_tap {
  void on_record(const seam_record_header& h, ocudu::span<const uint8_t> payload) noexcept override { /* ... */ }
} tap;
seam_drain_worker worker;
const seam_id ids[] = {seam_id::seam_stats};
worker.add_tap(tap, ids);
worker.start(std::chrono::milliseconds(1));   // or call worker.run_once() from an executor
// ...
worker.remove_tap(tap);

// (3) Low-level access without a worker: arm, drain, read the counters.
seam_registry& reg = seam_registry::instance();
reg.arm(seam_id::seam_stats);
reg.drain(seam_id::seam_stats, tap);
seam_stats_record counters = reg.stats(seam_id::seam_stats);
reg.disarm(seam_id::seam_stats);
```

A seam has one consumer at a time. Use one `seam_drain_worker` per process and add taps to it. Arm seams after `main()`
has started: the registry is not ready during the static initialization of another translation unit.

## Self-metering: `seam.stats`

Every seam counts, since process start: `hits` (records offered while armed), `filtered`, `emitted`, `dropped`, and a
copy-time histogram sampled on one record out of 64 (bounds 32, 64, 128, 256, 512, 1024, 4096 ns, plus the sum, the
count and the maximum). The registry counts the buckets on 64 bits; the record keeps 32-bit buckets, as the E3 encoding
does, which saturate at 2^32 - 1 instead of wrapping (a bucket reaches it after about a month at 100k records/s).
`seam_registry::stats(id)` reads them at any time. The drain worker also emits them as records of the seam `seam.stats`,
once per second by default (`set_stats_period`), for every seam that has subscribers or has fired. This is the
counterpart of the Janus `report_stats` hook and `jbpf_stats_report`.

## Cost

Measured with `tests/benchmarks/instrumentation/seam_hook_benchmark` on an NVIDIA Grace host (Neoverse-V2, aarch64),
Release build, best of 7 runs, one producer:

| Case                                       | Cost per call-site visit | Plan budget          |
| ------------------------------------------ | ------------------------ | -------------------- |
| Unarmed hook                               | 0.3 ns                   | 1 ns                 |
| Armed, record rejected by the filter       | 4.8 ns                   | 20 ns                |
| Armed, 24-byte record (`slice.allocation`) | 40 ns                    | —                    |
| Armed, 96-byte record (`seam.stats`)       | 41 ns                    | —                    |
| Armed, 168-byte record (`fapi.uci`)        | 42 ns                    | 150 ns for 256 bytes |

An armed record costs about 40 ns whatever its size: the time stamp (a `steady_clock` read) and the slot claim dominate,
the copy does not. A seam that emits one record per PDU therefore costs about 40 ns per PDU while it is armed, plus the
time to build the record.

The existing benchmarks do not move with every seam compiled in and unarmed. Median of 11 alternated runs of the
binaries before and after this work, 50th percentile:

| Benchmark                                      | Before   | After    |
| ---------------------------------------------- | -------- | -------- |
| `scheduler_multi_ue_benchmark`, TDD, 32 UEs    | 16096 ns | 15808 ns |
| `scheduler_no_ues_benchmark`, SSB + SIB        | 512 ns   | 512 ns   |
| `scheduler_no_ues_benchmark`, SSB + SIB + RACH | 1760 ns  | 1760 ns  |
| `du_high_benchmark`, DL, 1 UE                  | 70657 ns | 70689 ns |

The spread between runs is about 1 % and the clock of the host ticks every 32 ns, so these are equal.

### The scheduler, RRC, NGAP and E1AP seams

`sched.input`, `sched.harq` and `ue.lifecycle` add fifteen hooks to the scheduler: ten in `scheduler_impl.cpp` (one per
indication of the MAC and per UE request) and five in `cell_harq_manager.cpp` (one per transmission, per feedback and
per timeout of a HARQ process). `scheduler_multi_ue_benchmark`, TDD, 32 UEs, 3000 repetitions, pinned to one core, 5
runs alternated between the binary before these seams and the binary with them compiled in and unarmed, median of the
runs:

| Case                            | Percentile | Before   | After    |
| ------------------------------- | ---------- | -------- | -------- |
| DL traffic                      | 50th       | 16416 ns | 16384 ns |
| DL traffic                      | 99th       | 30209 ns | 30272 ns |
| DL and UL traffic (`-B 100000`) | 50th       | 16992 ns | 16832 ns |
| DL and UL traffic (`-B 100000`) | 99th       | 52128 ns | 50976 ns |

The 50th percentile of one binary moves by 2 to 3 % between runs on this host, which other builds were loading during
the measurement, so these are equal. The benchmark was not run with the seams armed.

`seam_hook_benchmark` with the new records: armed copy of the 56-byte `sched.input` record 40.6 ns, of the 20-byte
`sched.harq` record 39.6 ns, of the 8-byte `ue.lifecycle` record 40.4 ns, of the 24-byte `rrc.procedure` record 40.2 ns,
of the 32-byte `ngap.procedure` record 40.2 ns, of the 24-byte `e1ap.bearer` record 39.8 ns; unarmed hook 0.30 ns.
`rrc.procedure`, `ngap.procedure` and `e1ap.bearer` run on the CU-CP executor and have no benchmark of their own: a
procedure whose start was not reported pays one test of a flag where it ends.

The FAPI adaptors host four hooks per slot on the MAC side and one per indication on the PHY side.
`tests/benchmarks/fapi_adaptor/fapi_translator_benchmark` drives both translators with one slot of work per repetition.
Median of 11 runs alternated with a build without seams, mean per slot:

| Translator work of one slot                               | Without seams | Seams unarmed | Seams armed |
| --------------------------------------------------------- | ------------- | ------------- | ----------- |
| MAC to FAPI, 7 DL and 4 UL PDUs (13 records)              | 310 ns        | 298 ns        | 930 ns      |
| MAC to FAPI, every PDU type filled (332 records)          | 6016 ns       | 6024 ns       | 21128 ns    |
| PHY to FAPI, PUSCH data and UCI, PUCCH, PRACH (5 records) | 180 ns        | 179 ns        | 432 ns      |

The unarmed hooks are not measurable. An armed FAPI seam costs 46 to 51 ns per record, which is the copy measured above
plus the time to build the record.

### The message copies

`msg.copy` adds two hooks to each of the CU-CP F1AP, the NGAP, the CU-CP E1AP and the XnAP (one where a message is
received, one where it is sent) and one beside each place where the RRC UE logs a message. They run on the executors of
the CU-CP, not on a radio thread. `tests/benchmarks/instrumentation/msg_copy_benchmark`, same host, Release build,
docker `--cpuset-cpus=40-47`, `taskset` to cores 42 to 45, best of 7 runs, three runs of the binary:

| Case                                                                                     | Cost per message                        |
| ---------------------------------------------------------------------------------------- | --------------------------------------- |
| Unarmed hook                                                                             | 0.296 to 0.297 ns                       |
| Armed, RRC copy of 64 / 512 / 2048 octets (the octets that the RRC holds)                | 48 to 49 / 60 / 93 to 96 ns             |
| Armed, RRC copy of 8128 octets (the largest), of 9000 octets (truncated)                 | 360 to 390 ns, 355 to 370 ns            |
| Armed, F1AP UL RRC Message Transfer packed for the copy, 20 / 200 / 2000-octet container | 423 to 435 / 459 to 475 / 613 to 637 ns |

An armed copy of an application protocol message costs about half a microsecond on the executor of the layer, most of it
the second packing of the PDU; an RRC copy costs the copy of its octets. `seam_hook_benchmark` with the seam compiled
in, 7 rounds alternated with the binary of `a492969991` (the commit before): unarmed hook +0.295 to +0.297 ns in both.
`du_high_benchmark -R 3000` (DL, 1 UE; the DU has no hook of this seam), 11 rounds alternated: 50th percentile median
77057 ns [76832..77168] before, 77440 ns [77216..78272] after; 99th 93153 [92208..117537] and 94240 [91680..123232]:
within 0.5 %, equal by the rule above. The tree has no benchmark of the CU-CP or of the F1AP of the CU-CP, so the
procedures that host the hooks were not timed before and after; the hooks add one load and one branch to a path that
packs, logs and dispatches an ASN.1 message.

### With an E3 agent in the process

The E3 agent serves the seams as RAN function 17 (next section). Its cost on the radio threads was measured with the
same three benchmarks, each in four states. The benchmarks take the state from the environment variable
`OCUDU_BENCH_OBSERVE` (`tests/benchmarks/instrumentation/bench_observation.h`):

- _before_: the binaries of the commit before the E3 RAN functions (`a63bc665e2`);
- _E3 off_: the binaries of this work, nothing created (`off`);
- _E3 on, no subscription_: the slot control plane is shared and the seam drain worker runs, as in a gNB with
  `e3ap_sctp` and no dApp subscribed (`idle`);
- _everything subscribed_: every seam is armed with a tap, and the slot snapshot has a reader, so the scheduler writes
  it at every slot (`all`).

Median of 11 alternated runs of 3000 repetitions, 50th percentile, same host as above, pinned to eight cores:

| Benchmark                                      | Before   | E3 off   | E3 on, no subscription | Everything subscribed |
| ---------------------------------------------- | -------- | -------- | ---------------------- | --------------------- |
| `scheduler_multi_ue_benchmark`, TDD, 32 UEs    | 16288 ns | 16160 ns | 16225 ns               | 19104 ns              |
| `scheduler_no_ues_benchmark`, SSB + SIB        | 512 ns   | 544 ns   | 512 ns                 | 736 ns                |
| `scheduler_no_ues_benchmark`, SSB + SIB + RACH | 1792 ns  | 1824 ns  | 1792 ns                | 2048 ns               |
| `du_high_benchmark`, DL, 1 UE                  | 70656 ns | 70496 ns | 70337 ns               | 70944 ns              |

The first three columns are equal: the differences are one tick of the 32 ns clock of the host and inside the spread
between runs (the 50th percentiles of the 11 runs of one column span 16001 to 19040 ns for the 32-UE scheduler and 70144
to 71008 ns for the DU high). An agent without a subscription costs the radio threads nothing measurable. With
everything subscribed a slot costs about 0.25 µs more without UEs and about 2.9 µs more with 32 UEs under load; nearly
all of it is the slot snapshot, which copies the grants and the state of every UE ([slot_timing.md](slot_timing.md)),
the rest is three seam records per slot. In these benchmarks the armed seams that fire are `slot.clock` and
`slice.allocation` (about 9000 records in 3000 slots); the armed cost of the FAPI seams is in the table of
`fapi_translator_benchmark` above.

`seam_hook_benchmark` after this work: unarmed hook 0.30 ns, armed and filtered 4.8 ns, armed copy 41 ns. The hook and
the registry are unchanged.

### The PDCP and RLC seams: rate decision

#### Rate of the PDCP and RLC seams

- Options: per-event by default / aggregated by default with per-event on request
- Recommendation: aggregated by default, per-event on request
- Decision: The PDCP and RLC seams are two-tier.
  - **Default, aggregated.** `pdcp.dl`, `pdcp.ul`, `rlc.dl` and `rlc.ul` emit one summary per entity (per side of a
    transmitting RLC entity) and window of 10 ms of activity. While the seam is armed the entity adds the event to plain
    counters of the current window, on the thread that owns the entity: no atomic, no lock, no allocation. The first
    event of a window starts a one-shot timer of the entity, created with the entity and never allocated on the data
    path; its expiry emits the record. An idle entity emits nothing. Discards and drops are counters of the summary, so
    a congestion burst costs a few additions per SDU and no record.
  - **On request, per event.** `pdcp.event` and `rlc.event` emit one record per SDU or PDU and are armed only while a
    subscriber names them. A burst of discards is one record: one expiry of the PDCP discard timer, one PDCP status
    report, one discard request of the PDCP to the RLC (a block of SDUs). The CPU cost of a burst is therefore one
    record, whatever its size.
  - **Bounded.** Every record goes through the bounded ring of its seam (4096 slots for a summary seam, 16384 for an
    event seam). A full ring drops the record and counts it in `seam.stats`; nothing blocks.
- Notes: per-SDU latency is carried as a sum, a maximum and an 8-bucket histogram per window (bounds 100 µs to 10 ms),
  so a summary is self-contained and needs no pairing of arrival and departure events. The cost is measured below.

### The PDCP and RLC seams: cost

Measured on the same host as above, Release build, pinned to eight cores while other builds loaded the host. The
benchmarks of the PDCP and RLC entities ran 15 times, alternating the binaries of the commit before the seams (_before_)
with the binaries of this work in four states of `OCUDU_BENCH_SEAMS`
(`tests/benchmarks/instrumentation/bench_l2_seams.h`): nothing armed (_off_), the four summary seams armed (_summary_),
the two event seams armed (_events_), both (_all_). Median of the 15 runs, with the interquartile range:

| Benchmark                                                               | Before            | Off               | Summary          | Events            | All               |
| ----------------------------------------------------------------------- | ----------------- | ----------------- | ---------------- | ----------------- | ----------------- |
| `rlc_am_tx_benchmark`, mean `pull_pdu` time of 200000 PDUs (MAC thread) | 467 ns (465-470)  | 468 ns (463-475)  | 471 ns (467-481) | 544 ns (538-548)  | 542 ns (535-547)  |
| `rlc_am_tx_benchmark`, 50th percentile of `pull_pdu`                    | 448 ns            | 448 ns            | 448 ns           | 512 ns            | 512 ns            |
| `rlc_am_rx_benchmark`, in-order PDUs, 50th percentile                   | 224 ns            | 224 ns            | 224 ns           | 320 ns            | 352 ns            |
| `rlc_am_rx_benchmark`, even then odd PDUs, 50th percentile              | 800 ns (736-896)  | 768 ns (736-800)  | 768 ns (768-800) | 864 ns (864-960)  | 864 ns (864-1120) |
| `pdcp_tx_benchmark -a0 -w 1`, time per SDU, 50th percentile             | 846 ns (788-860)  | 788 ns (742-812)  | 843 ns (796-892) | 853 ns (800-904)  | 845 ns (825-877)  |
| `pdcp_rx_benchmark -a0 -w 1`, time per PDU, 50th percentile             | 885 ns (861-1059) | 934 ns (891-1018) | 922 ns (878-967) | 964 ns (937-1020) | 940 ns (913-1069) |

- **Unarmed.** _Before_ and _off_ are equal: the differences are inside the spread between runs and of both signs. A
  hook is two relaxed loads of the armed flags and one branch, 0.3 ns in `seam_hook_benchmark`; an SDU crosses two to
  four hooks per entity.
- **Summary armed.** 3 ns more per PDU on the MAC thread (0.7 %), a few additions per event; the window timer and the
  record cost one run of a timer and one 40 ns copy per entity and 10 ms. The PDCP benchmarks, whose time is dominated
  by the crypto worker hand-off, do not resolve it.
- **Events armed.** About 75 ns more per RLC PDU: two records (the PDU and the SDU sent) of 40 ns each. That is the
  price of the opt-in streams, and the reason they are not the default.
- `seam_hook_benchmark`: armed copy of the 128-byte `pdcp.dl` and `rlc.dl` records 41.4 ns and 41.3 ns, of the 104-byte
  `pdcp.ul` 41.2 ns, of the 96-byte `rlc.ul` 41.2 ns, of the 24-byte `pdcp.event`, `rlc.event` and `bearer.identity`
  39.8, 40.0 and 40.0 ns; unarmed hook 0.30 ns. The 48-byte `slot.clock` record (version 2) and the 40-byte
  `slot.control_applied` record: 41.7 and 41.6 ns. The ring memory of the 29 seams of that build (before `msg.copy`),
  allocated when each is armed for the first time, is 10.9 MB.
- The benchmarks do not tick the timers of the entities: they measure the per-event work of an armed summary seam and
  not its once-per-window record, which `seam_hook_benchmark` measures.

## Over E3: RAN function 17

An out-of-process dApp subscribes to the seams through RAN function 17, `E3SM-OCUDU-RAN-EVENTS`
([e3_ran_functions.md](e3_ran_functions.md), `schemas/e3/e3sm-ocudu-ran-events-v1.asn1`). Each seam of the catalogue
below except `uci.csi_raw`, `rlc.dl_buffer_state` and `srs.raw` is one telemetry stream of typed ASN.1 records.

```text
 RAN thread          seam drain worker (thread)             E3 agent worker                     dApp
 ──────────          ──────────────────────────             ───────────────                     ────
 OCUDU_SEAM ─► ring ─► tap of function 17
                         filters of each subscription
                         (cell, RNTI, 1 in N, rate cap)
                         bounded queue per stream ─────────► encode RanEvents-IndicationData
                                                             (up to 64 records), fragment ──────► E3 indication
```

- A subscription arms the seams it names, and the last subscription that leaves disarms them. With the agent running and
  no subscription, every seam is unarmed.
- The filters of a subscription run on the drain worker. The registry keeps its one host-side filter per seam open, so
  an armed seam copies every record of its call site.
- Nothing is encoded on a radio thread or on the drain worker.
- The application starts the drain worker with the E3AP endpoint (`dapp.e3ap_sctp.ran_events`, `seam_poll_period_us`,
  [yaml_configuration.md](yaml_configuration.md)).

## How to add a seam

1. Add an enumerator at the end of `seam_id` in `seam.h`, before `count`. Values are never reused.
2. Add the record to `seam_records.h`: a trivially copyable struct of fixed-width integers, at most 256 bytes, with
   `static constexpr seam_id id = seam_id::<name>;`. Do not use RAN types, pointers or bit-fields. A record that carries
   a variable payload follows `msg_copy_record`: a fixed part, then the payload, emitted with the size that it fills, at
   most `max_variable_record_payload_bytes`. A payload larger than that goes into a bulk area, as `srs_raw_record` does:
   the consumer reserves the area before it arms the seam.
3. Add the descriptor to the table in `lib/instrumentation/seams/seam_registry.cpp`, in enumerator order: name, layer,
   trigger, cost class, record version, record size and ring capacity (a power of two that covers the burst between two
   drains).
4. Write the builder next to the call site, out of line, and add the hook: `OCUDU_SEAM(<name>, builder(args));`. Link
   the library that hosts the call site with `ocudu_seams`.
5. Add a unit test that arms the seam, drives the call site and checks the record, and add the row to the catalogue
   below. Change `record_version` whenever the layout of a record changes.
6. To export the seam over E3, add its record to `schemas/e3/e3sm-ocudu-ran-events-v1.asn1`, its mapping to
   `lib/dapp/e3/ran_functions/ran_events_codec.cpp` (one description serves the encoder and the decoder) and its stream
   to the table of that file and of `python/ocudu_e3/schema.py`.

Rules for the call site: no allocation, no lock, no logging and no unbounded loop inside the hook; build the record on
the stack; never emit from inside a loop whose length is not bounded by a protocol constant.

## Catalogue

Every seam is off until a consumer subscribes. "Cell" in the record header is the DU cell index for the scheduler and DU
seams and the FAPI sector identifier for the FAPI seams.

| Seam                   | Hook location                                                                                                                                                                                                                                                                                                                                                                                                                     | Trigger                                                                                                                        | Record (`seam_records.h`)                                                                                                                                                                                                                                                                                                                                                                                                                                |
| ---------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `seam.stats`           | drain worker                                                                                                                                                                                                                                                                                                                                                                                                                      | periodic (1 s)                                                                                                                 | `seam_stats_record`: hits, filtered, emitted, dropped, copy-time histogram of one seam                                                                                                                                                                                                                                                                                                                                                                   |
| `slot.clock`           | `cell_scheduler::run_slot` start                                                                                                                                                                                                                                                                                                                                                                                                  | slot                                                                                                                           | `slot_clock_record` (version 2): slot, non-wrapping slot count, monotonic, wall-clock and TAI time, synchronisation of the host clock, source of the slot boundaries                                                                                                                                                                                                                                                                                     |
| `slot.control_applied` | slot mailbox                                                                                                                                                                                                                                                                                                                                                                                                                      | event                                                                                                                          | `slot_control_applied_record`: request, result, applied slot and count, target count                                                                                                                                                                                                                                                                                                                                                                     |
| `ue.identity`          | `du_ue_manager` add / update C-RNTI / remove; CU-CP `ue_manager` add / update / set PLMN / remove                                                                                                                                                                                                                                                                                                                                 | event                                                                                                                          | `ue_identity_record`: source (DU or CU-CP), event, DU UE index, CU-CP UE index, C-RNTI, PCI, PLMN, NCI, TAC, gNB-DU id, gNB-DU UE F1AP id, PCell index, CU-CP DU index, with a mask of the fields that the layer knows                                                                                                                                                                                                                                   |
| `fapi.dl_tti`          | `mac_to_fapi_fastpath_translator`, before `send_dl_tti_request`                                                                                                                                                                                                                                                                                                                                                                   | slot, one record per PDU                                                                                                       | `fapi_dl_tti_record`: PDU type, RNTI, BWP, RBs, symbols, layers, codewords, MCS and table, modulation, RV, TBS, precoding matrix index and PRG size; for PDCCH the CCE, aggregation level and DCI size                                                                                                                                                                                                                                                   |
| `fapi.ul_tti`          | same, before `send_ul_tti_request`                                                                                                                                                                                                                                                                                                                                                                                                | slot, one record per PDU                                                                                                       | `fapi_ul_tti_record`: PDU type, RNTI, handle, BWP, RBs, symbols, layers, MCS, RV, HARQ id, new-data flag, TBS, PUCCH format, expected HARQ-ACK and CSI part 1 bits, SR, PRACH occasion; for an SRS PDU the repetition factor, the resource type, the periodicity and the slot offset of the resource                                                                                                                                                     |
| `fapi.ul_dci`          | same, before `send_ul_dci_request`                                                                                                                                                                                                                                                                                                                                                                                                | slot, one record per PDCCH                                                                                                     | `fapi_ul_dci_record`: RNTI, CORESET BWP, symbols, CCE, aggregation level, DCI size, precoding matrix index                                                                                                                                                                                                                                                                                                                                               |
| `fapi.tx_data`         | same, before `send_tx_data_request`                                                                                                                                                                                                                                                                                                                                                                                               | slot, one record per TB                                                                                                        | `fapi_tx_data_record`: PDU index, codeword, TB size (no payload)                                                                                                                                                                                                                                                                                                                                                                                         |
| `fapi.crc`             | `phy_to_fapi_results_event_fastpath_translator`, before `on_crc_indication`                                                                                                                                                                                                                                                                                                                                                       | event                                                                                                                          | `fapi_crc_record`: handle, RNTI, HARQ id, CRC, RAPID, SINR, TA offset, RSSI, RSRP                                                                                                                                                                                                                                                                                                                                                                        |
| `fapi.uci`             | same, before `on_uci_indication` (PUSCH and PUCCH)                                                                                                                                                                                                                                                                                                                                                                                | event                                                                                                                          | `fapi_uci_record`: source PDU type and PUCCH format, SINR, TA, RSSI, RSRP, SR, HARQ-ACK (bits, or NACK/ACK/DTX per bit for formats 0 and 1), **raw CSI part 1 and part 2 bits** with detection status and reported length, truncation flags                                                                                                                                                                                                              |
| `fapi.srs`             | same, before `on_srs_indication`                                                                                                                                                                                                                                                                                                                                                                                                  | event                                                                                                                          | `fapi_srs_record`: handle, RNTI, TA offset, dimensions of the channel matrix, positioning RSRP (no matrix)                                                                                                                                                                                                                                                                                                                                               |
| `fapi.rach`            | same, before `on_rach_indication`                                                                                                                                                                                                                                                                                                                                                                                                 | event, one record per preamble                                                                                                 | `fapi_rach_record`: occasion, preamble index, TA, power, SNR, average RSSI                                                                                                                                                                                                                                                                                                                                                                               |
| `fapi.rx_data`         | same, before `on_rx_data_indication`                                                                                                                                                                                                                                                                                                                                                                                              | event                                                                                                                          | `fapi_rx_data_record`: handle, RNTI, HARQ id, RAPID, TB size (no payload)                                                                                                                                                                                                                                                                                                                                                                                |
| `slice.allocation`     | `ue_scheduler_impl::post_process_results`, end of the UE scheduling of a slot                                                                                                                                                                                                                                                                                                                                                     | slot, one record per slice                                                                                                     | `slice_allocation_record`: PLMN, S-NSSAI, slice id, priority, dedicated / minimum / maximum RBs, PDSCH and PUSCH RBs held in the slot, cell RBs                                                                                                                                                                                                                                                                                                          |
| `uci.csi_raw`          | `uci_cell_decoder::decode_uci` (MAC), where the CSI report configuration of the UCI is known                                                                                                                                                                                                                                                                                                                                      | event, one record per decoded CSI report                                                                                       | `uci_csi_raw_record`: DU UE index, RNTI, `CSI-ReportConfigId`, channel (PUCCH / PUSCH), bits of part 1 and of part 2 as received                                                                                                                                                                                                                                                                                                                         |
| `rlc.dl_buffer_state`  | `rlc_tx_mac_buffer_state_updater::on_buffer_state_update` (DU manager), where the RLC entity reports its buffer to the MAC; `mac_sdu_tx_adapter::on_buffer_state_update` (DU manager), where the MAC reads the buffer of a DRB after its pulls                                                                                                                                                                                    | event                                                                                                                          | `rlc_dl_buffer_state_record`: DU UE index, LCID, pending bytes, arrival time of the head-of-line packet                                                                                                                                                                                                                                                                                                                                                  |
| `sched.input`          | `scheduler_impl::handle_ul_bsr_indication`, `handle_ul_phr_indication`, `handle_ul_ta_report_indication`, `handle_dl_buffer_state_indication`, `handle_dl_mac_ce_indication`, `handle_crnti_ce_received`: where the MAC hands the indication to the scheduler, on the thread of the caller                                                                                                                                        | event                                                                                                                          | `sched_input_record`: kind, DU UE index, RNTI; UL BSR format and buffer size per LCG; PHR type, serving cell, PH and P_CMAX,f,c intervals; DL buffer state LCID and bytes; LCID of a DL MAC CE; T_TA of a Timing Advance Report                                                                                                                                                                                                                          |
| `sched.harq`           | `cell_harq_manager.cpp`: `dl_harq_process_handle::save_grant_params` and `ul_harq_process_handle::save_grant_params` (new transmission and retransmission, once the grant is known), `dl_harq_process_handle::dl_ack_info`, `ul_harq_process_handle::ul_crc_info` (feedback), `cell_harq_repository::handle_harq_ack_timeout` (timeout)                                                                                           | event, one record per transmission and per feedback of a HARQ process                                                          | `sched_harq_record`: direction, event, DU UE index, RNTI, HARQ process id, NDI, RV, MCS and table, layers, TBS, retransmission count and its maximum, feedback (NACK / ACK / DTX / none arrived / not rescheduled), transport block discarded                                                                                                                                                                                                            |
| `ue.lifecycle`         | `scheduler_impl::handle_ue_creation_request`, `handle_ue_reconfiguration_request`, `handle_ue_config_applied`, `handle_ue_removal_request`, once the request is accepted                                                                                                                                                                                                                                                          | event                                                                                                                          | `ue_lifecycle_record`: event, DU UE index, C-RNTI (creation and reconfiguration), PCell index, starts in fallback, expects CFRA                                                                                                                                                                                                                                                                                                                          |
| `rrc.procedure`        | `rrc_setup_procedure`, `rrc_reconfiguration_procedure`, `rrc_reestablishment_procedure` (start at the beginning of the coroutine, completion where the outcome is known), `rrc_ue_impl::get_rrc_ue_release_context` (the RRCRelease message)                                                                                                                                                                                      | event                                                                                                                          | `rrc_procedure_record`: procedure, event (started / completed), CU-CP UE index, C-RNTI, PCI, outcome, duration in microseconds                                                                                                                                                                                                                                                                                                                           |
| `ngap.procedure`       | `ngap_initial_context_setup_procedure`, `ngap_ue_context_release_procedure`, `ngap_pdu_session_resource_setup_procedure`, `ngap_pdu_session_resource_modify_procedure`, `ngap_pdu_session_resource_release_procedure`: start at the beginning of the coroutine, completion where the procedure sends its outcome                                                                                                                  | event                                                                                                                          | `ngap_procedure_record`: procedure, event (started / completed), CU-CP UE index, AMF UE NGAP ID, RAN UE NGAP ID, outcome, duration in microseconds                                                                                                                                                                                                                                                                                                       |
| `msg.copy`             | CU-CP F1AP (`f1ap_cu_impl`: Rx in `handle_message`, Tx in the logging notifier), NGAP (`ngap_impl`: `log_rx_pdu`, the logging notifier), CU-CP E1AP (`e1ap_cu_cp_impl`: `handle_message`, the logging notifier), XnAP (`xnap_impl::handle_message`, the logging notifier), RRC UE (`rrc_ue_impl`: every place where an RRC message is logged, before PDCP): beside the PDU logging, where the pcap writers take the same messages | event, one record per message                                                                                                  | `msg_copy_record`: interface, direction, type of PDU or RRC logical channel, procedure code or RRC message ID, length, truncation flag, CU-CP UE index, C-RNTI, gNB-CU and gNB-DU UE F1AP IDs, AMF and RAN UE NGAP IDs, gNB-CU-CP and gNB-CU-UP UE E1AP IDs, SRB, with a mask of the identifiers known; then up to 8128 octets of the encoded message                                                                                                    |
| `pdcp.dl`              | `pdcp_entity_tx`: SDU arrival and drops (`handle_sdu`), PDU submission (`write_data_pdu_to_lower_layers`, `write_control_pdu_to_lower_layers`), transmit and delivery notifications, discards (`discard_pdu`), re-establishment, stop                                                                                                                                                                                             | periodic, one record per entity and window of 10 ms of activity                                                                | `pdcp_dl_record`: UE index (CU-UP for a DRB, CU-CP for an SRB), bearer, RLC mode, discard timer, SDUs and bytes, SDUs dropped before the lower layer, PDUs, retransmitted PDUs and bytes, control PDUs, discarded SDUs and bytes, SDU delay (sum, maximum, 8-bucket histogram), TX window SDUs and bytes and the arrival of its oldest SDU at the end of the window                                                                                      |
| `pdcp.ul`              | `pdcp_entity_rx`: PDU reception and drops (`handle_pdu`, `handle_data_pdu`, `apply_reordering`), integrity failures, SDU delivery (`deliver_sdu`), COUNTs skipped by t-Reordering (`advance_rx_window`), re-establishment, stop                                                                                                                                                                                                   | periodic, as `pdcp.dl`                                                                                                         | `pdcp_ul_record`: UE index, bearer, data and control PDUs and bytes, delivered SDUs and bytes, dropped PDUs, integrity failures, lost COUNTs, t-Reordering expiries, delivery delay (sum, maximum, histogram)                                                                                                                                                                                                                                            |
| `rlc.dl`               | TM, UM and AM `rlc_tx_*_entity`: upper side in `handle_sdu` and `discard_sdu`; lower side where `pull_pdu` builds a PDU, sends the last byte of an SDU, sends or handles a status report, and where a PDU reaches the maximum number of retransmissions                                                                                                                                                                           | periodic, one record per side of an entity and window of 10 ms of activity                                                     | `rlc_dl_record`: DU UE index, bearer, mode, side; upper: SDUs and bytes, SDUs dropped by a full queue, PDCP discards and discard failures; lower: PDUs, retransmissions and bytes, status reports sent and received, SDUs sent with their delay (sum, maximum, histogram), maximum retransmissions                                                                                                                                                       |
| `rlc.ul`               | TM, UM and AM `rlc_rx_*_entity`: `handle_pdu`, SDU delivery, losses, malformed PDUs, stop                                                                                                                                                                                                                                                                                                                                         | periodic, as `rlc.dl`                                                                                                          | `rlc_ul_record`: DU UE index, bearer, mode, data and control PDUs and bytes, delivered SDUs and bytes, losses, malformed PDUs, reassembly delay (sum, maximum, histogram)                                                                                                                                                                                                                                                                                |
| `pdcp.event`           | the call sites of `pdcp.dl` and `pdcp.ul`                                                                                                                                                                                                                                                                                                                                                                                         | event, one record per SDU, PDU, notification, drop, re-establishment and t-Reordering expiry; one record per burst of discards | `pdcp_event_record`: UE index, bearer, direction, event, COUNT, bytes, delay, and the number of SDUs of a discard, the cause of a drop or the COUNTs lost at a t-Reordering expiry                                                                                                                                                                                                                                                                       |
| `rlc.event`            | the call sites of `rlc.dl` and `rlc.ul`, and the delivery notification of an AM entity                                                                                                                                                                                                                                                                                                                                            | event, one record per SDU, PDU, status report and maximum retransmission; one record per discard request                       | `rlc_event_record`: DU UE index, bearer, mode, direction, event, SN (RLC, or PDCP for SDU arrivals, discards and deliveries), segment flags, bytes, delay, value                                                                                                                                                                                                                                                                                         |
| `bearer.identity`      | CU-UP `pdu_session_manager_impl` (DRB setup, new F1-U tunnel, DRB removal, PDU session removal); DU `create_drb` and `du_ue_drb::stop`                                                                                                                                                                                                                                                                                            | event                                                                                                                          | `bearer_identity_record`: source, event, UE index of the side, DRB, LCID (DU), F1-U UL and DL GTP-TEIDs, 5QI, S-NSSAI                                                                                                                                                                                                                                                                                                                                    |
| `srs.raw`              | the SRS task of `uplink_processor_impl::process_srs`, after the estimate is reported and before the PDU is finished; builder `emit_srs_raw_copy()` (`lib/phy/upper/signal_processors/srs/srs_raw_copy.cpp`)                                                                                                                                                                                                                       | event, one record per SRS reception                                                                                            | `srs_raw_record`: slot and generation of the bulk area slot that holds the resource elements (BF16, per receive port, SRS symbol and subcarrier) of the PRBs of the SRS, first PRB and number of PRBs, PRBs of the grid, SRS symbols, receive ports and their grid indices, the SRS resource (transmit ports, comb, comb offset, cyclic shift, C_SRS, B_SRS, n_RRC, n_shift, sequence id, k0), the time of the copy; cell, C-RNTI and slot in the header |
| `e1ap.bearer`          | CU-CP `bearer_context_setup_procedure`, `bearer_context_modification_procedure`, `bearer_context_release_procedure`: start at the beginning of the coroutine, completion where the answer of the CU-UP (or its absence) is handled                                                                                                                                                                                                | event                                                                                                                          | `e1ap_bearer_record`: procedure, event (started / completed), CU-CP UE index, gNB-CU-CP UE E1AP ID, gNB-CU-UP UE E1AP ID, outcome, duration in microseconds                                                                                                                                                                                                                                                                                              |

Limits of this catalogue:

- `ue.identity` covers the DU UE manager and the CU-CP UE manager. The CU-UP index and the NGAP, E1AP and CU-side F1AP
  UE identifiers are not reported. The records of the DU and of the CU-CP of one UE join on PCI and C-RNTI.
- `fapi.uci` holds at most 16 bytes of HARQ-ACK, 16 bytes of CSI part 1 and 96 bytes of CSI part 2; longer payloads are
  truncated and flagged, and the reported length is kept. The CSI report configuration identifier is not part of the
  FAPI indication and is therefore not in the record. `uci.csi_raw` carries it: the MAC keeps, per slot and RNTI, the
  CSI report configuration that the scheduler expects, and `csi_report_configuration::report_cfg_id` is the identifier
  of that configuration. The MAC handles CSI reports of at most 101 bits per part, which the record holds whole. A
  report that the PHY did not decode, or whose configuration the MAC does not know, produces no record.
- `rlc.dl_buffer_state` reports the buffer state of an RLC entity each time the entity evaluates it: when an SDU arrives
  or is discarded and when a status report changes it. That includes the states that an AM or UM entity holds back from
  the MAC while it has more than one PDU of data (`on_buffer_state_withheld`, called only while the seam is armed). An
  entity does not evaluate its buffer when the MAC pulls a PDU from it; the MAC reads the buffer of each logical channel
  that it pulled from once it has assembled the PDUs of a slot, and for a DRB that reading is a record too, when its
  head-of-line packet is not that of the previous record of the pulls. A buffer that drains without new arrivals
  therefore states the arrival of the packet now at the head of the line. The scheduler does not receive the
  head-of-line arrival (the adapter to the MAC does not forward it), which is why this seam exists. `uci.csi_raw` and
  `rlc.dl_buffer_state` are not exported by RAN function 17; RAN function 13 (E3SM-LLC) and E2SM-LLC consume them
  ([../e2/e2sm_llc.md](../e2/e2sm_llc.md)).
- `sched.input` holds the first entry of a PHR, the number of entries of the report and a truncation flag (the scheduler
  handles Single Entry PHRs only). The DL buffer state, the DL MAC CE and the C-RNTI CE indications do not state the
  RNTI, so their records carry the DU UE index only and pass an RNTI filter. The UCI, SRS and CRC indications are not
  repeated here: `fapi.uci`, `fapi.srs`, `fapi.crc` and `uci.csi_raw` carry them.
- `sched.harq` records carry no cell index (the HARQ manager of a cell does not know it): they join the other streams on
  the DU UE index and the RNTI, and a cell filter does not select them. The RV is known when the grant is made and is
  absent from the feedback and timeout records. A process whose feedback is disabled (NTN) is released without a timeout
  record. An UL process with PUSCH repetitions reports one feedback per occasion.
- `ue.lifecycle` reports the requests that the scheduler accepted, on the thread of the caller: the cell of the UE
  applies them at a later slot. A request that the scheduler refuses (unknown UE, invalid configuration) leaves no
  record. The identities of the UE in the other layers are in `ue.identity`.
- `rrc.procedure`: the RRC procedures are coroutines with several exits, so each holds one `rrc_procedure_seam` object.
  Success is reported where the procedure reaches it; every other end is reported as a failure when the procedure object
  is destroyed, which is when the task scheduler of the UE drops the finished task, so the duration of a failed
  procedure includes that delay. An RRC reestablishment that falls back to an RRC setup is a failed reestablishment
  followed by the records of the setup. An RRC reconfiguration requested for a UE that is not connected is refused
  before it starts and leaves no record. The RRC release has no answer from the UE: its two records are made together
  when the RRCRelease message is built. A procedure that starts while the seam is not armed reports nothing. The index
  of the old UE of a reestablishment (the `meta` of the Janus hook) is not carried.
- `ngap.procedure` uses the same object as `rrc.procedure` (`ngap_procedure_seam`). Success means that the procedure
  sent its successful outcome to the AMF; the PDU sessions that a setup or a modification could not serve are in that
  message and not in the record. A request that the NGAP refuses before the procedure starts (unknown UE, inconsistent
  identifiers, invalid GUAMI) leaves no record. A UE context release whose UE is gone when the CU-CP answers ends as a
  failure, reported when the procedure object is destroyed. The records carry no RNTI. The NG setup, NG reset, handover,
  path switch and NAS transport procedures have no record.
- `e1ap.bearer` covers the CU-CP side. A request that the E1AP refuses before the procedure starts (no CU-UP connection,
  bearer context already present, unknown UE, E1 release in progress) leaves no record. The gNB-CU-UP UE E1AP ID is the
  one known at the start of the procedure, so the records of a setup do not carry it. A timeout and a cancelled
  transaction are failures. The bearer context inactivity notification and the CU-UP side (`e1_cuup_bearer_context_*`)
  have no record.
- `fapi.dl_tti` and `fapi.ul_dci` report the precoding matrix index of the first PRG only, and no beam indices.
- `pdcp.dl` and `pdcp.ul` come from the PDCP entities of the CU-UP (DRBs) and of the CU-CP (SRBs); the UE index of a
  record is the one of the unit that hosts the entity. The SDU delay of `pdcp.dl` ends where the first PDU of the SDU is
  submitted to the lower layer (TS 28.552, 5.1.3.3.1); a retransmitted PDU is counted but has no delay. The TX window
  holds the SDUs that the lower layer has not reported transmitted (RLC UM) or delivered (RLC AM), and its oldest SDU is
  the one whose discard timer expires first. An SDU that the entity forwards to a target gNB is counted as received and
  has no PDU.
- `rlc.dl` emits two records per window of an active entity, one per side, because the sides run on the UE executor and
  on the cell executor. The last window of the lower side of a removed entity is emitted when the cell executor stops
  it. The SN of a TM PDU is zero. `rlc.event` has no RLC SN for the losses of a UM or TM entity.
- The summary of a window is emitted when the timer of the window expires, at the next tick of the timer manager after
  10 ms; window_us is wall-clock time. A consumer joins the records of the CU-UP and of the DU through
  `bearer.identity`: the F1-U UL TEID of a DRB is the same on both sides. `bearer.identity` reports a DRB only when it
  is set up while the seam is armed: KPM and LLC, which join the two sides, arm it for the life of their cores.
- `msg.copy` copies the messages of the CU-CP. The F1AP of a DU (in a split DU without CU-CP) is not copied, nor are the
  E1AP messages of the CU-UP side. The F1AP, NGAP, E1AP and XnAP messages are structures in the CU-CP, so the builder
  packs each one once more while the seam is armed (on the executor of the layer, as the pcap writer does); a message
  that does not pack is not copied. The RRC messages are copied as the RRC packed them, before PDCP. A message longer
  than 8128 octets is truncated, flagged, and keeps its length. The UE identifiers are those that the message carries
  and those that the layer finds for it: the CU-CP UE index is absent for a message whose UE the layer does not know yet
  (an F1AP Initial UL RRC Message Transfer). The copies carry UE identities and NAS messages; see
  [security_model.md](security_model.md#message-copies) for who may read them.
- The control side of `slice.allocation` is the slot mailbox, see [slot_timing.md](slot_timing.md).
- `srs.raw` copies through the host read path of the uplink grid: the host grid, or on a CUDA-visible grid the pinned
  mirror of the fronthaul decompression (the live grid when the mirror is not coherent), never a device snapshot, so a
  reused pooled grid is copied at its current slot (`resource_grid_cuda_visible_impl.h`, `prepare_host_read()`). More
  than 255 PRBs are copied as the whole carrier. A reception whose copy finds no free slot of the bulk area is not
  copied; `seam_bulk_area::stats()` counts it. The record carries the C-RNTI, not the DU UE index: the LLC core joins it
  with `ue.identity`. It is consumed by RAN function 13 (E3SM-LLC) and E2SM-LLC
  ([../e2/e2sm_llc.md](../e2/e2sm_llc.md#srs-copy)), not by function 17. Cost: the unarmed hook is not measurable in
  `srs_estimator_benchmark`; armed, the copy of 4 receive ports and 1 symbol over 272 PRBs (52.8 kB) costs 1.1 µs on the
  SRS executor (1.3 µs from the mirror of a CUDA-visible grid), of 4 symbols 3.8 µs (5.4 µs).

## Mapping to the Janus / jbpf hooks

The seam catalogue is derived from the hook catalogue of Microsoft Janus and its `jbpf` framework (hooks of
`srsRAN_Project_jbpf`, codelets of `jrtc-apps`). The table lists the Janus hooks that have an OCUDU seam today.

| Janus / jbpf hook                                                                                                                                                                                                             | OCUDU seam                                                             | Difference                                                                                                                                             |
| ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `fapi_dl_tti_request`                                                                                                                                                                                                         | `fapi.dl_tti`                                                          | one typed record per PDU instead of the FAPI message struct                                                                                            |
| `fapi_ul_tti_request`                                                                                                                                                                                                         | `fapi.ul_tti`                                                          | idem                                                                                                                                                   |
| `fapi_ul_dci_request`                                                                                                                                                                                                         | `fapi.ul_dci`                                                          | idem                                                                                                                                                   |
| `fapi_tx_data_request`                                                                                                                                                                                                        | `fapi.tx_data`                                                         | sizes only                                                                                                                                             |
| `fapi_crc_indication`                                                                                                                                                                                                         | `fapi.crc`                                                             | —                                                                                                                                                      |
| `fapi_uci_indication`                                                                                                                                                                                                         | `fapi.uci`                                                             | raw CSI bits kept, bounded                                                                                                                             |
| `fapi_srs_indication`                                                                                                                                                                                                         | `fapi.srs`                                                             | without the channel matrix (OCUDU exports it as the `srs.channel` telemetry stream)                                                                    |
| `fapi_rach_indication`                                                                                                                                                                                                        | `fapi.rach`                                                            | one record per preamble                                                                                                                                |
| `fapi_rx_data_indication`                                                                                                                                                                                                     | `fapi.rx_data`                                                         | sizes only                                                                                                                                             |
| `du_ue_ctx_creation`, `du_ue_ctx_update_crnti`, `du_ue_ctx_deletion`                                                                                                                                                          | `ue.identity`, source DU                                               | one seam with an event field                                                                                                                           |
| `cucp_uemgr_ue_add`, `cucp_uemgr_ue_update`, `cucp_uemgr_ue_remove`                                                                                                                                                           | `ue.identity`, source CU-CP                                            | idem                                                                                                                                                   |
| `mac_sched_slice_mgmt` (read)                                                                                                                                                                                                 | `slice.allocation`                                                     | per slice, with the RBs used in the slot                                                                                                               |
| `mac_sched_slice_mgmt` (SET at a matching SFN/slot)                                                                                                                                                                           | slot mailbox `slice_allocation` actuation, seam `slot.control_applied` | validated off the scheduler thread, explicit missed-slot outcome, optional validity                                                                    |
| `mac_sched_ul_bsr_indication`, `mac_sched_ul_phr_indication`, `mac_sched_dl_mac_ce_indication`, `mac_sched_dl_buffer_state_indication`                                                                                        | `sched.input`                                                          | one seam with a kind field; also the Timing Advance Report and the C-RNTI CE                                                                           |
| `mac_sched_crc_indication`, `mac_sched_uci_indication`, `mac_sched_srs_indication`                                                                                                                                            | `fapi.crc`, `fapi.uci`, `uci.csi_raw`, `fapi.srs`                      | taken at the FAPI boundary and in the UCI decoder of the MAC, not a second time at the scheduler                                                       |
| `mac_sched_harq_dl`, `mac_sched_harq_ul`                                                                                                                                                                                      | `sched.harq`                                                           | one seam with a direction and an event field: transmission, retransmission, feedback, timeout                                                          |
| `mac_sched_ue_creation`, `mac_sched_ue_reconfig`, `mac_sched_ue_config_applied`, `mac_sched_ue_deletion`                                                                                                                      | `ue.lifecycle`                                                         | one seam with an event field                                                                                                                           |
| `rrc_ue_procedure_started`, `rrc_ue_procedure_completed`                                                                                                                                                                      | `rrc.procedure`                                                        | one seam with an event field, with the duration of the procedure; setup, reconfiguration, reestablishment and release (not the UE capability transfer) |
| `rrc_ue_add`, `rrc_ue_update_context`, `rrc_ue_update_id`, `rrc_ue_remove`                                                                                                                                                    | `ue.identity`, source CU-CP                                            | the CU-CP UE manager reports the identity, not the RRC UE; the 5G-S-TMSI is not carried                                                                |
| `ngap_procedure_started`, `ngap_procedure_completed`                                                                                                                                                                          | `ngap.procedure`                                                       | one seam with an event field, with the duration; initial context setup, UE context release, PDU session resource setup, modify and release             |
| `e1_cucp_bearer_context_setup`, `e1_cucp_bearer_context_modification`, `e1_cucp_bearer_context_release`                                                                                                                       | `e1ap.bearer`                                                          | one seam with a procedure and an event field: the start and the outcome of each procedure, with its duration                                           |
| the F1AP, E1AP, NGAP and XnAP message hooks of the Janus paper                                                                                                                                                                | `msg.copy`                                                             | one seam for every interface and for RRC, with the UE identifiers of every interface, the procedure code and a size cap                                |
| `pdcp_dl_new_sdu`, `pdcp_dl_dropped_sdu`, `pdcp_dl_tx_data_pdu`, `pdcp_dl_tx_control_pdu`, `pdcp_dl_handle_tx_notification`, `pdcp_dl_handle_delivery_notification`, `pdcp_dl_discard_pdu`, `pdcp_dl_reestablish`             | `pdcp.dl` (summary per window), `pdcp.event` (per event, opt-in)       | aggregated by default, see the rate decision; a burst of discards is one event                                                                         |
| `pdcp_ul_rx_data_pdu`, `pdcp_ul_rx_control_pdu`, `pdcp_ul_rx_pdu_dropped`, `pdcp_ul_deliver_sdu`, `pdcp_ul_reestablish`                                                                                                       | `pdcp.ul`, `pdcp.event`                                                | idem                                                                                                                                                   |
| `rlc_dl_new_sdu`, `rlc_dl_lost_sdu`, `rlc_dl_discard_sdu`, `rlc_dl_sdu_send_completed`, `rlc_dl_sdu_delivered`, `rlc_dl_tx_pdu`, `rlc_dl_rx_status`, `rlc_dl_am_tx_pdu_retx_count`, `rlc_dl_am_tx_pdu_max_retx_count_reached` | `rlc.dl`, `rlc.event`                                                  | idem; one record per discard request of the PDCP                                                                                                       |
| `rlc_ul_rx_pdu`, `rlc_ul_sdu_delivered`                                                                                                                                                                                       | `rlc.ul`, `rlc.event`                                                  | idem                                                                                                                                                   |
| `e1_cuup_bearer_context_setup`, `e1_cuup_bearer_context_release`                                                                                                                                                              | `bearer.identity`, source CU-UP                                        | per DRB, with the F1-U tunnel that joins it to the DU                                                                                                  |
| `report_stats`, `jbpf_stats_report`                                                                                                                                                                                           | `seam.stats`                                                           | per seam: hits, filtered, emitted, dropped, copy time                                                                                                  |

Janus hooks without a seam yet: `capture_xran_packet`, `ngap_reset`, `e1_cucp_bearer_context_inactivity`, the
`e1_cuup_bearer_context_modification` hook, the creation and deletion hooks of the PDCP and RLC entities (their first
and last summary stand for them), `rlc_dl_sdu_send_started`, `rlc_ul_sdu_recv_started`.
