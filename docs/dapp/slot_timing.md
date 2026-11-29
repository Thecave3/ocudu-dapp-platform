<!-- SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Open-MPI -->

# Slot timing: slot clock, slot snapshots and slot mailbox

The scheduler decides one slot at a time. This page describes the _slot control plane_: the objects that let code
outside the scheduler thread observe that boundary, and act exactly on it, without ever blocking it.

The model follows the TTI-synchronous control of **Microsoft Janus** (the scheduler calls a hook every slot with the
current SFN and slot) and serves the slot-level control of **O-RAN E2SM-LLC**. The typed seams that it uses are
described in [seams.md](seams.md).

## Where the code lives

| Path                                                    | Content                                                           |
| ------------------------------------------------------- | ----------------------------------------------------------------- |
| `include/ocudu/scheduler/slot_control/slot_time.h`      | `slot_time` (plain-data slot) and `slot_clock_reading`.           |
| `include/ocudu/scheduler/slot_control/slot_snapshot.h`  | `slot_snapshot` and its fixed-capacity lists.                     |
| `include/ocudu/ran/slot_target.h`                       | `slot_target`: next slot, absolute SFN and slot, or relative.     |
| `include/ocudu/scheduler/slot_control/slot_actuation.h` | `slot_actuation` (typed control record), outcomes, submit status. |
| `include/ocudu/scheduler/slot_control/slot_actor.h`     | `slot_actor`: in-process per-slot observer and actor.             |
| `include/ocudu/scheduler/slot_control/slot_control.h`   | Consumer API: `slot_control_plane`, `slot_cell_control`.          |
| `lib/scheduler/slot_control/`                           | Implementation, library `ocudu_slot_control`.                     |

The headers are public headers of the scheduler because the scheduler owns the data and the boundary. The implementation
is a library of its own (`ocudu_slot_control`, which depends only on `ocudu_ran` and `ocudu_seams`), so that an E3 or E2
component links the plane without linking the scheduler.

## Wiring

The application creates one plane with `create_slot_control_plane()` and hands it to the DU high through
`du_high_dependencies::slot_control`. The gNB and DU applications do so when the E3AP endpoint is configured
(`dapp.e3ap_sctp`, `apps/units/flexible_o_du/split_helpers/flexible_o_du_factory.cpp`) and share the plane with the E3
agent; without the endpoint they create nothing. It travels through `mac_config::slot_control` to
`scheduler_config::slot_control`. The same `std::shared_ptr` goes to every consumer. A scheduler that receives no plane
creates a private one, so the scheduler code has a single path.

`slot_control_plane::cell(cell_index)` returns the control of a cell and creates it on first use, so a consumer may
subscribe before the cell exists. The control lives as long as the plane.

## Timeline

All slots on this page are slots of the **scheduler timeline**: the slot `sl_tx` that `cell_scheduler::run_slot` is
deciding. This slot is ahead of the slot on the air by the processing delay of the cell. A controller that derives "now"
from the slot clock below is already on this timeline and needs no further offset.

The start of a slot _on the air_ is not in a reading. The LLC core computes it from the slot number and the readings,
off the scheduler thread, for the slot time stamps of E2SM-LLC and E3SM-LLC
([../e2/e2sm_llc.md](../e2/e2sm_llc.md#slot-time-stamp-utc-and-tai)).

## Slot clock

At the start of `run_slot` the scheduler publishes the slot, a 64-bit slot count that never wraps (it advances by the
number of slots run or skipped), and the monotonic time of the start of the decision.

- `slot_cell_control::read_clock(slot_clock_reading&)` returns the last reading at any time. The wall-clock time is
  derived on the reader side from the monotonic stamp, so the scheduler does not read a second clock.
- The seam `slot.clock` (`seams::slot_clock_record`, version 2) carries the same reading as one record per slot per cell
  while it is armed, and RAN function 17 exports it as stream 28
  ([e3_ran_functions.md](e3_ran_functions.md#function-17-e3sm-ocudu-ran-events)).

A remote peer computes future target slots from one reading: slot `S` starts at
`realtime_ns + (S - slot) * slot_duration`.

**Absolute time.** A reading also states what the wall-clock time is worth:

| Field           | Meaning                                                                                                                                                                                                                                                                                              |
| --------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `sync_flags`    | `synchronised`: the kernel states that a discipline (NTP, or PTP through `phc2sys`) holds the clock (`adjtimex()`: no `STA_UNSYNC`, no `TIME_ERROR`). `tai_known`: the kernel knows the TAI-UTC offset, which `phc2sys -w` or chrony with a leap second table sets                                   |
| `tai_ns`        | TAI of the start of the decision, `realtime_ns` plus the offset; zero unless both flags hold. GPS time since the GPS epoch is `tai_ns` minus (315964800 + 19) s                                                                                                                                      |
| `max_error_us`  | the estimated maximum error of the clock that the kernel keeps (`maxerror`)                                                                                                                                                                                                                          |
| `timing_source` | `radio` (the radio sets the slot boundaries: SDR, ZMQ, dummy RU), or `host_clock_gps_epoch` (the real-time timing worker of the Open Fronthaul counts the slots of the host wall clock from the GPS epoch plus `gps_alpha` and `gps_beta`; the gNB and DU applications set it for an OFH radio unit) |

The tree has no other time source: neither the OFH radio unit nor the SDR drivers report GPS or TAI time to the DU, so
the absolute time is that of the host clock and only as good as its discipline. When the flags say "not synchronised"
the wall-clock time is still the host's, and a peer treats it as such.

The kernel state is read with one system call, by `read_clock()` on the consumer side, at most once a second, and kept
in one atomic word; the scheduler thread only loads that word, and only while the seam is armed. The fronthaul counts
slots from the wall clock as UTC seconds since the GPS epoch, without leap seconds: its SFN is not the one of true GPS
time (18 leap seconds since 1980, 1800 frames), whatever this reading states.

The TAI and the epoch are not in the `cellInfo` management operation: that would change the shared E3AP grammar, and the
`slot.clock` stream and the `utc` of every `E3-RadioTime` already give a peer the epoch of the cell.

Cost on the scheduler thread: four stores into one cache line that the thread owns, plus the unarmed seam hook. The
monotonic time is the one that `run_slot` already reads for its own duration measurement.

## Slot snapshot

At the end of `run_slot`, **if the cell has at least one snapshot reader**, the scheduler writes a `slot_snapshot` of
the slot that it completed:

| Part                     | Capacity | Content                                                                                                                                                                                                   |
| ------------------------ | -------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Header                   | —        | slot clock reading, decision duration, cell bandwidth, RBs used by UE data, list counts, truncation flags                                                                                                 |
| `slices`                 | 16       | PLMN, S-NSSAI, dedicated / minimum / maximum RBs, priority, RBs held by PDSCH and PUSCH in the slot                                                                                                       |
| `dl_grants`, `ul_grants` | 64 each  | RNTI, UE index, RBs, symbols, MCS and table, layers, HARQ id, RV, new-data flag, retransmission count, k1 or k2, TBS. The grants are the PDSCHs and the PUSCHs **on the air in the slot of the snapshot** |
| `ues`                    | 1024     | pending DL and UL bytes, wideband CQI, DL and UL layers, recommended DL and UL MCS, PUSCH SNR, OLLA offsets, power headroom, pending SR, fallback, pending HARQ retransmissions                           |

The PMI and the per-process HARQ state are not part of the snapshot.

**The slot of a grant.** The scheduler keeps one result per slot on the air, and the snapshot of slot _S_ is that result
at the end of the decision of _S_: its `ul_grants` are the PUSCHs that are received in _S_, whose grants the scheduler
decided `k` (k2) slots **before** _S_; its `dl_grants` are the PDSCHs transmitted in _S_, acknowledged `k` (k1) slots
after. `k` is therefore not an offset to add to the slot of the snapshot. Adding it places every PUSCH k2 slots late: a
consumer that checks a quiet window of E3SM-ISAC that way sees the last uplink slot before the window as a grant inside
it (this was reported against the release as a grant at target + 2 on a DDDSU cell with k2 = 4: the PUSCH was on the air
at target − 2). The uplink grant of _S_ that is decided in _S_ shows in the snapshot of _S_ + k2.
`scheduler_dapp_quiet_window` checks both readings on FDD and three TDD patterns.

`subscribe_snapshot()` / `unsubscribe_snapshot()` count the readers. Without a reader the scheduler pays one relaxed
load and one branch per slot. `read_snapshot(slot_snapshot&)` copies the last completed snapshot (header plus the used
part of each list).

The snapshots live in a ring of 16 entries per cell (`SLOT_SNAPSHOT_HISTORY` + 1). The scheduler fills the entry after
the one that it published last and publishes it by incrementing a counter; entry `n` modulo 16 holds publication `n`. A
reader copies an entry and accepts the copy only if the counter is then less than 15 ahead of the publication it wanted:
the scheduler has not started to write that entry again. The writer never waits and never retries, and it writes one
snapshot per slot whatever the size of the ring.

The ring is what lets a reader take the snapshot of every slot. A reader is a thread that sleeps between its looks at
the cell, and a scheduler that was held up decides the slots that it owes one after the other, a few tens of
microseconds apart. With one snapshot kept, each of those cost the reader a snapshot. A reader follows the publications
by number instead:

| Method                               | Meaning                                                                                                        |
| ------------------------------------ | -------------------------------------------------------------------------------------------------------------- |
| `nof_snapshots()`                    | number of snapshots published for the cell; they are numbered from one and the number never wraps              |
| `read_snapshot(number, snapshot)`    | copies that publication; false when the cell has not published it or keeps it no longer (the last 15 are kept) |
| `read_snapshot_clock(number, clock)` | copies its slot clock only, to decide whether the snapshot is wanted before copying it                         |

The ring costs memory (16 snapshots of about 50 KiB per cell, allocated when the cell control is created) and cache
locality of the write: the snapshot write of `slot_control_benchmark` takes 11 ns with one UE, 78 ns with 64 UEs (69 ns
with two entries) and 640 ns with 1024 UEs (550 ns), and only while the cell has a reader.

The per-UE fields are read from the same scheduler objects that the Class B policy adapter reads for its candidate
features (`ue_cell` link adaptation and channel state managers).

### Levels of the snapshot

A reader states what it needs (`subscribe_snapshot(slot_snapshot_detail)`), and the scheduler writes the highest level
that a reader of the cell needs; `slot_snapshot::detail` says which. Lists that a level does not include are empty.

| Level     | What the scheduler writes                                                                                                           | Readers                                                                                                             |
| --------- | ----------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------- |
| `summary` | the header: slot clock, decision time, RBs of the cell, RBs and transport blocks (new and all, per direction) of the UE data grants | the slot-granularity E2SM-KPM measurements of the DU                                                                |
| `grants`  | the header, the slice list and the grant lists                                                                                      | `slot.snapshot` of E3 function 17 without `snapshotUes`                                                             |
| `full`    | the header, the slices, the grants and one row per UE                                                                               | `slot.snapshot` with `snapshotUes`; the slot actor that asks for a snapshot; `subscribe_snapshot()` without a level |

The rows of the UEs are what costs: each needs the link adaptation of the UE (`calculate_dl_mcs()`,
`calculate_ul_mcs()`), its channel state and its HARQ entity. Measured with the scheduler benchmark, 32 UEs, a reader of
each level and nothing else (`OCUDU_BENCH_OBSERVE=snapshot_<level>`; `kpm` for the summary reader of the KPM
measurements), 11 alternated pinned rounds on a quiet host (load average 1.3 to 1.4), median [interquartile range] of
the median slot time, ns:

| Reader    | Slot time            | Difference                           |
| --------- | -------------------- | ------------------------------------ |
| none      | 16096 [16000..16160] |                                      |
| `summary` | 16224 [16096..16288] | +128 ns (+0.8 %), equal within noise |
| `grants`  | 16256 [16192..16416] | +160 ns (+1.0 %), equal within noise |
| `full`    | 18944 [18752..19200] | +2848 ns (+17.7 %)                   |

The synthetic write of `slot_control_benchmark` below does not see this cost, because it copies prepared rows instead of
computing them.

## Lower layers snapshot

`include/ocudu/scheduler/slot_control/slot_lower_layers_snapshot.h`. What the measurements of **O-RAN WG3 E2SM-LLC**
REPORT style 2 need from the scheduler and the slot snapshot does not hold: per UE, the downlink logical channels with
their pending bytes, the packet delay budget of their 5QI and, where the scheduler was told it, the age of their
head-of-line packet; and the cumulative numbers of positive, negative and undetected HARQ-ACK reports of its downlink
transport blocks in the cell. The lists are flat: up to 1024 UEs and 4096 logical channels, truncated with a flag beyond
that.

It is a snapshot of its own, not a part of the slot snapshot, because its readers want it at their report period
(milliseconds), not at every slot, and because 4096 logical channels would more than double a slot snapshot.

| Method of `slot_cell_control`                  | Meaning                                                                                                                                                                                                                       |
| ---------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `set_lower_layers_snapshot_period(n)`          | the scheduler writes the snapshot of every slot whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot` is a multiple of `n`; zero stops it. One owner per cell (the LLC service). The first call allocates the ring |
| `nof_lower_layers_snapshots()`                 | number of snapshots published, never wraps                                                                                                                                                                                    |
| `read_lower_layers_snapshot(number, snapshot)` | copies that publication; the cell keeps the last 3                                                                                                                                                                            |

Cost on the scheduler thread: without a period, one relaxed load and one branch per slot, on the cache line that the
slot clock already reads. On a due slot, one pass over the UEs of the cell and their logical channels. The HARQ counters
are three integers of `ue_cell` that `ue_cell::handle_dl_ack_info` increments for every report, with or without a
reader: an increment of a field of an object that the function already writes. The ring (4 snapshots of about 70 KiB) is
allocated when a period is first set, not before.

## Slot mailbox

A _slot actuation_ is a typed, plain-data control record with a target slot. A submitter hands it to the mailbox of a
cell from any thread; the scheduler applies it at the start of the decision of the target slot, before any allocation of
that slot.

```text
 submitter (E3, E2, management)                 scheduler thread of the cell
 ──────────────────────────────                 ────────────────────────────
 submit(client, actuation)
   validate against static limits                 run_slot(sl_tx) start:
   resolve the target against the slot clock        publish the slot clock
   lead < minimum lead ──► target_slot_missed       mailbox has work? ── no ──► continue (1 load + 1 branch)
   push into the bounded ring ──────────────────►   run the slot actor, if any
   ◄── queued                                       take the new actuations, order them by target
                                                    restore what expired timed actuations replaced
 poll_outcomes(client) ◄── outcome ring ◄────────   target == now ─► apply     target < now ─► target_slot_missed
```

**Actuation kinds.** Five kinds are implemented.

- `slot_actuation_kind::slice_allocation`: the dedicated, minimum and maximum RBs of up to 16 slices named by PLMN and
  S-NSSAI (the control side of the seam `slice.allocation`). A slice that an actuation does not name keeps its limits.
- `slot_actuation_kind::quiet_window`: up to 16 ranges of uplink RBs that the scheduler keeps free of new PUSCH.
- `slot_actuation_kind::sensing_schedule`: a sensing-slot schedule (period, offset, duration) that replaces the
  configured one.
- `slot_actuation_kind::lc_delegation`: per UE (up to 16), DL LCIDs that the scheduler of the DU stops serving and LCIDs
  that it serves again: the scheduler side of the logical channel handling control of **O-RAN WG3** E2SM-LLC (clause
  8.3.25), submitted by the LLC control executor for E2 and E3. Only data radio bearers; an SRB makes the actuation
  invalid. It applies in full or not at all (`discarded` when it names a UE or bearer that the cell does not have, or a
  17th UE). It does **not** follow the per-kind revert below: each delegated channel carries its own end slot (the
  validity of the actuation that added it), each UE a watchdog (`watchdog_slots`: slots without an executed grant after
  which the scheduler takes the channels of the UE back), so that the delegations of different UEs and controllers do
  not undo each other.
- `slot_actuation_kind::dl_grant_set`: the DL grants of an external scheduler for one slot of the cell (clause 8.3.26),
  up to 16 of up to 4 logical channels each. The target is absolute or relative and at most 64 slots ahead; the
  actuation has no validity. At application the set is copied into the grant table of the cell (64 slots; a slot keeps
  the sets that fit in full and refuses the rest); in the decision of its slot the scheduler places each grant before
  its own UE allocations, or skips it with a cause. The rules are in
  [e2sm_llc.md](../e2/e2sm_llc.md#the-grant-injector-every-safety-decision).

What the scheduler does with these two kinds after their application is reported in a second ring of the cell, the
_logical channel control records_ (`open_lc_control_records()`, `poll_lc_control_records()`, 128 entries, allocated on
first open, one reader): a `dl_grant_outcome` per slot and set (the status of every grant, the bytes of every channel,
the size of the transport block, the allocations that the DU made itself in the slot) and a `delegation_end` when the
scheduler ends a delegation itself (validity, watchdog, bearer or UE removed, reconfiguration). Nothing is written while
nobody has opened the ring, and with no grant for a slot the scheduler does one load and one branch.

The two sensing kinds carry an _air offset_: the state that they set holds from that many slots after the slot of
application, so that a submitter can make a window begin at an exact slot on the air although grants for the next uplink
slots are already out. The scheduler states how far ahead it issues them: `slot_cell_control::ul_grant_lead_slots()` is
the largest k2 of the PUSCH time-domain list of the cell plus its NTN offset, published when the cell is created (4 for
the default FDD cell, 8 for DDDSU, 11 for DDDDDDDSUU and DSUU; the list holds larger k2 values than the grants of a
lightly loaded cell use). An actuation whose air offset is at least that value finds no grant out for its first slot;
one with a smaller offset leaves the grants that are out for its first slots as they are.

The mailbox keeps the sensing state of the cell itself and the scheduler handler is not involved. The state
(`slot_sensing_state`) holds, for each of the two kinds:

| Entry                               | Holds in the transmission slots                                                                                                                                                                             |
| ----------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `quiet[0]`, `schedule[0]`           | of the last actuation applied: from its air offset to its end                                                                                                                                               |
| `quiet[1]`, `schedule[1]`           | before entry zero begins: what entry zero replaced. After a timed actuation ended: that actuation                                                                                                           |
| `quiet_resumed`, `schedule_resumed` | from the end of a timed entry zero on: what the scheduler restores at that end. The scheduler allocates the first slots after the end _before_ it restores, so the restored state has to hold there already |
| `quiet_past`, `schedule_past`       | of the last 16 entries that left the pair, with their final ranges                                                                                                                                          |

`quiet_at(slot_count)` and `schedule_at(slot_count)` answer what holds in a transmission slot, whether the scheduler is
about to allocate it or it is over: of the entries whose range has the slot, the one applied last decides (an entry
without RBs keeps none quiet). The scheduler asks through `slot_cell_control::mark_quiet_prbs()`; other threads copy the
state with `read_sensing_state()` and ask the copy, which is how the E3 agent learns, some slots after the fact, which
RBs of a received grid were reserved. Two cases need more than the pair, and both were wrong while the scheduler looked
at the pair alone:

- a timed window that replaced a window without an end: the uplink slots right after it, up to the grant lead, were
  allocated before the first window was restored, and were granted on its RBs;
- more than two windows applied within the grant lead (one per slot, each for one slot): the scheduler knew the last two
  when it allocated the slot of the first.

The cost on the scheduler thread is one relaxed load per uplink slot decision while nothing of the state holds in the
slot that the scheduler decides or in a later one: before the first sensing actuation of the cell, and again once the
last window and the last schedule have ended or were closed (the scheduler clears the flag when its slot count reaches
the last end). While something holds, the question scans the entries above (at most 19 per kind). The two kinds are the
sensing tasks of E3SM-ISAC ([e3sm_isac.md](e3sm_isac.md#tasks)). Other kinds (per-UE maximum MCS, TPC) are not
implemented; the LLC grants are the `dl_grant_set` kind above.

**Target slot** (`slot_target`, the E3 `targetSlot` choice):

| Target                                  | Meaning                                                                                    | Late?                                    |
| --------------------------------------- | ------------------------------------------------------------------------------------------ | ---------------------------------------- |
| `slot_target::next()`                   | The first slot that the scheduler decides after it receives the actuation.                 | Never missed.                            |
| `slot_target::at(sfn, slot)`            | The next occurrence of that SFN and slot, at most half a hyper frame (5.12 s) ahead.       | Missed if it lies behind.                |
| `slot_target::at(hyper_sfn, sfn, slot)` | That exact slot.                                                                           | Missed if it lies behind.                |
| `slot_target::after(n)`, n in 1..20480  | `n` slots after the slot that the scheduler last started when the actuation was submitted. | Missed if `n` is below the minimum lead. |

**Validity.** (Not for `lc_delegation` and `dl_grant_set`, above.) `validity_slots = N` restores, `N` slots after the
application, the state that preceded the actuation (for a slice allocation: the RB limits of all configured slices).
Zero keeps the actuation. A later actuation of the same kind supersedes a timed one: a later timed actuation keeps the
original state as the one to restore, a later persistent actuation cancels the restoration.

**Minimum lead.** `minimum_lead_slots()` is the smallest distance between the slot that the scheduler last started and
the target of an absolute or relative actuation; `submit` answers `target_slot_missed` together with the slot seen when
the lead is shorter. The default is one slot, which is what the mailbox itself needs. The component that exposes the
mailbox to a remote controller sets it with `set_minimum_lead_slots()` to cover its own transport and decoding time, and
advertises that value.

**Submission never reaches the scheduler thread with unchecked data.** `submit` checks the record (kind, list sizes,
`dedicated <= minimum <= maximum <= 275`, target ranges) and returns `invalid`, `target_slot_missed`, `mailbox_full` or
`no_slot_clock` at once. The submitters share a 64-entry lock-free queue, so `submit` takes no lock and may itself be
called from a real-time thread: the MAC calls it from the cell executor for the slice reconfigurations of the DU.

**Outcomes** (`slot_actuation_outcome`): `applied`, `applied_partially` (the actuation names an object that the cell
does not have; the rest is applied), `target_slot_missed` (the slot passed between the submission and the scheduler, or
fell in a slot that the scheduler skipped), `reverted`, `superseded`, `discarded` (more than 64 actuations waiting, or
the cell stopped). Each outcome carries the request identifier, the slot at which the scheduler acted (the _applied
slot_) or the slot it saw when it found the target missed, both slot counts and the monotonic time of that slot. A
submitter opens a client with `open_mailbox_client()` (8 per cell) and polls its own 128-entry outcome ring with
`poll_outcomes()`; `nof_lost_outcomes()` counts what a client that does not poll loses. Every outcome is also a record
of the seam `slot.control_applied`, whatever the kind of the actuation and its submitter (the slice policy core for
E2SM-RC, E2SM-CCC, E3SM-RC and the remote command; the ISAC tasks; the LLC control executor for E2SM-LLC and E3SM-LLC),
so a control loop can measure its actuation latency end to end. RAN function 17 exports it as stream 29, with the
request identifier of the submitter, the kind, the result, and the slot counts of the outcome and of the target. The
interfaces also answer the controller with the applied slot (table below); the seam is the one place where every outcome
of every interface is seen.

**Scheduler-side bounds.** At most 64 actuations wait for their slot, kept ordered by target. A slot takes at most 64
new actuations from the ring. There is no allocation, no lock and no validation on the scheduler thread.

### Slice allocation end to end

The slice-level PRB quota (the RRM policy ratio of TS 28.541) reaches the scheduler through one core, whatever its
origin:

```text
 E2SM-RC CONTROL style 2 action 6 (target slot, validity) ─┐
 E2SM-CCC O-RRMPolicyRatio                                 ─┤
 E3SM-RC control 1 (target slot, validity)                 ─┼► slice policy core ► slot mailbox ► applied at
 remote command rrm_policy_ratio_set                       ─┘        │              run_slot start ► inter-slice scheduler
                                                                     └► after "applied": stored configuration of the
                                                                        DU manager (du_configurator::handle_rrm_policy_commit)
```

The core is `ran_functions::slice_policy_service` (`include/ocudu/ran_functions/slice_policy/slice_policy_service.h`,
[../e2/ran_function_core.md](../e2/ran_function_core.md#the-slice-policy-core)). Each interface decodes its own encoding
into one request (RRM policy ratio groups, optional cell, optional target slot, optional validity) and encodes the
outcome of the core. Validation, the conversion of ratios into RBs, the submission to the mailbox and the stored
configuration are in the core alone.

- **Without a validity** the request is a configuration change. The scheduler applies it at the target slot, or at the
  next slot that it decides when the request has no target. The core rewrites the stored configuration of the DU manager
  when the scheduler reports `applied`, with the RB limits that were applied, and not before: a request that misses its
  target or is discarded changes neither the scheduler nor the stored configuration. A cell that restarts therefore
  resumes with the limits that its scheduler last had.
- **With a validity** (`validity_slots = N`) the request is a timed override. It changes the scheduler only, for the
  members that it names, and the stored configuration is not rewritten. `N` slots after the application the scheduler
  restores the limits that preceded the override, which are those of the stored configuration. A second override before
  the first expires keeps that original state as the one to restore.
- **A request without a validity ends an override in force**, at the slot at which it is applied: the scheduler first
  restores the limits that the override replaced and then applies the request, so that the slices which the request does
  not name are back at their stored limits. This holds also for a request that repeats the stored values: the later
  control wins. Scheduler and stored configuration agree after every request without a validity and after every expiry.
- A request without a cell applies to every cell of the DU, with the same target. The answer states the slot of the
  first cell, or of the cell that refused or missed the request.
- A member that the cell has no slice for is reported (`applied_partially`) and the rest is applied.
- **Default slices.** A cell has two slices that no RRM policy member configures: the slice of the signalling bearers
  and the default slice of the data bearers. Both carry the default member (PLMN 001.01, SST 0, no SD). A request that
  names it changes the default slice of the data bearers, which is what a dApp controls on a cell without configured
  slices, and the end of a validity restores it. The slice of the signalling bearers is never changed by a request.

Where each interface states the target slot and reads the slot of the application:

| Interface                 | Target slot                                                                                              | Validity                 | Slot of the application                                                                                            |
| ------------------------- | -------------------------------------------------------------------------------------------------------- | ------------------------ | ------------------------------------------------------------------------------------------------------------------ |
| E3SM-RC control 1         | E3AP `targetTime` (`next`, `relativeSlots`, `absolute`)                                                  | E3AP `validitySlots`     | E3AP `appliedTime`, and `slotCount` in `E3RC-ControlOutcome`                                                       |
| E2SM-RC style 2 action 6  | RAN parameters 4000000001 to 4000000004 of the control message (hyper SFN, SFN, slot, or relative slots) | RAN parameter 4000000005 | RAN parameters 4000000011 to 4000000014 of control outcome format 1 (hyper SFN, SFN, slot, UTC of the slot in ns)  |
| E2SM-CCC O-RRMPolicyRatio | none: the service model has no element for it                                                            | none                     | `appliedTimestamp` of the accepted structure: UTC of the start of the decision of the slot, RFC 5905 64-bit format |
| Remote command            | none                                                                                                     | none                     | —                                                                                                                  |

The E2SM-RC parameters are parameters of this node, advertised with the action in the RAN function definition; a RIC
that does not send them gets the quota applied at the next slot, as before
([../e2/ran_function_core.md](../e2/ran_function_core.md#findings-for-o-ran-wg3)).

`du_cell_param_config_request::rrm_policy_ratio_list` of the DU manager, which writes the stored configuration first and
then reaches the mailbox through the MAC, is not used by any interface any more.

## Over E3

The E3 agent exposes the plane to out-of-process dApps once the application shares it
(`e3ap_sctp_server_config::slot_control`, created by the gNB and DU applications with `dapp.e3ap_sctp`). The agent then
grants the E3AP `radioTime` capability. The interface and the functions are described in
[e3_ran_functions.md](e3_ran_functions.md).

| Plane         | Over E3                                                                                                                                                                                                                                                                                                                                                  |
| ------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Slot clock    | `E3-RadioTime` on indications (`radioTime`) and control responses (`appliedTime`): frame, slot, slots per frame, hyper frame, cell and `utc`. `utc` is the wall-clock time of the start of the decision of the slot: exact for a slot snapshot and for an applied control, extrapolated from the last clock reading for the slot of a PHY or FAPI record |
| Slot snapshot | stream `slot.snapshot` of RAN function 17, with `timeAlignment {everyNSlots, phase, cell}`: one record at every slot whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot` equals `phase` modulo `everyNSlots`                                                                                                                                |
| Slot mailbox  | control 1 of RAN function 15 (`E3SM-RC`, slice-level PRB quota) and the sensing tasks of RAN function 12 (`E3SM-ISAC`) with `targetTime` (`next`, `absolute`, `relativeSlots`) and `validitySlots`; the answer carries `appliedTime`, or cause `targetTimeMissed` with the slot seen. For function 12 the target is the first slot on the air            |

- The cell keeps the snapshots of its last 15 slots. A sampler thread of function 17 follows them by number, reads the
  snapshot of each slot that a subscription wants and sleeps through the others; the scheduler never waits for it. A
  wanted slot that the scheduler skipped, or that left the ring before the sampler read it (the sampler was more than 15
  slots behind), is counted in the `dropped` field of the next record.
- Function 15 opens one mailbox client per cell and raises the minimum lead of the cell to `rc_minimum_lead_slots`
  (default 2). It advertises the lead in its function data. A relative target counts from the slot that the scheduler
  last started when the control reached the agent.
- The E3 control goes through the slice policy core, as the E2 controls do: without a validity it rewrites the stored DU
  configuration once the scheduler applied it.

**Control latency.** `tests/integrationtests/dapp/e3_slot_control_e2e_test.py` runs `odu` with the dummy RU in real time
(30 kHz, 20 MHz, one test-mode UE) and a Python dApp on SCTP on the same host. 500 controls, each targeted two slots
after its arrival (the minimum lead):

| Interval                                                                                               | min     | 50th    | 90th    | 99th         | max     |
| ------------------------------------------------------------------------------------------------------ | ------- | ------- | ------- | ------------ | ------- |
| dApp sends the control → start of the decision of the slot that applies it                             | 0.50 ms | 0.83 ms | 1.02 ms | 1.09 ms      | 1.18 ms |
| dApp sends the control → dApp has the `E3-ControlResponse`                                             | 5.2 ms  | 5.2 ms  | 9.3 ms  | 9.5 ms       | 9.6 ms  |
| the same, with the agent ticking every 200 µs while a control is pending (`deferred_control_interval`) | 0.85 ms | 1.11 ms | 1.11 ms | not recorded | 1.20 ms |

No control missed its slot. The first row is the lead (two slots, 1 ms) minus the position of the arrival in its slot,
plus the transport. The second row is set by the 5 ms tick at which the agent polls the outcomes: the scheduler has
acted long before the dApp is told. The same test checks, in the `slice.allocation` stream, that a quota targeted 400
slots ahead with a validity of 100 slots is in force from exactly the target slot for exactly 100 slots.
`dapp_e3_scheduler_slot_control` checks the same against the snapshot of every slot in the scheduler test bench.

## Slot actor

`slot_actor` is the in-process counterpart of a Janus control codelet, in typed C++ instead of eBPF. The scheduler
thread calls `on_slot(now, completed, sink)` at the start of the decision of every slot, with the slot clock reading,
the snapshot of the last completed slot and a sink for actuations. An actuation pushed with a next-slot target, or a
target equal to `now`, applies before the decision of that same slot; later targets wait in the pending list. Outcomes
go to the mailbox client named in `slot_actor_config`.

The scheduler enforces a budget: each call is timed, and after `max_consecutive_overruns` consecutive calls over
`budget` (defaults: 3 calls, 20 µs) a circuit breaker stops calling the actor. `actor_stats()` reports the calls, the
overruns, the longest call and whether the breaker tripped; `set_actor()` after `clear_actor()` resets it. A cell has
one actor. `clear_actor()` returns once the scheduler is no longer inside the actor.

This is a C++ interface for host code. It is not yet bound to the signed dApp package ABI, so a packaged dApp cannot
register a slot actor, and the Class B intents do not go through the mailbox.

## Deterministic replay

`scheduler_slot_replay_test` runs a scenario in the scheduler test bench from a fixed start slot: two UEs in two slices
under load, and a script of six actuations (absolute, relative, next-slot, timed and persistent). It runs the scenario
twice and asserts that the outcomes (request, result, applied slot) and the snapshot of each of the 120 slots (slice
limits, slice usage, every grant) are identical. The replay runs in the scheduler test bench, not in the dummy-RU test
bench.

## Cost on the scheduler thread

Measured on an NVIDIA Grace host (Neoverse-V2, aarch64), Release build.

| Path                                                                                                                                                                     | Cost                                                                                                                                             |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------ |
| Slot start with an empty mailbox and no actor: clock publication, `slot.clock` hook, mailbox check (`slot_control_benchmark`)                                            | 2.2 ns per slot (2.3 ns when measured again with the slot clock synchronisation state: the unarmed path does not read the synchronisation state) |
| The same with seam `slot.clock` armed: the wall-clock read, the cached synchronisation word, the TAI, a 48-byte record copied into the ring, and a drain every 512 slots | 117 ns per slot (0.02 % of a core at 2000 slots per second)                                                                                      |
| Submit, apply and poll one actuation per slot (submitter and scheduler work together)                                                                                    | 95 ns per slot                                                                                                                                   |
| Submit, apply and poll 64 actuations per slot                                                                                                                            | 5.1 µs per slot                                                                                                                                  |
| Snapshot                                                                                                                                                                 | none without a reader; with a reader, proportional to the grants and UEs of the slot                                                             |

`scheduler_multi_ue_benchmark` (TDD, 32 UEs), `scheduler_no_ues_benchmark` and `du_high_benchmark`, median of 11
alternated runs before and after the slot control plane and the seams were added:

| Benchmark, 50th percentile  | Before   | After    |
| --------------------------- | -------- | -------- |
| TDD scheduling, 32 UEs      | 16096 ns | 15808 ns |
| SSB + SIB scheduling        | 512 ns   | 512 ns   |
| SSB + SIB + RACH scheduling | 1760 ns  | 1760 ns  |
| DU high, DL, 1 UE           | 70657 ns | 70689 ns |

The differences are within one tick of the 32 ns clock of the host and within the run-to-run spread (about 1 %).

The layer counts of the snapshot header (KPM measurements `CARR.AverageLayers*`, `RRU.MaxLayer*Mimo`) are one
multiply-add and one maximum per grant, written only while the cell has a snapshot reader.
`scheduler_multi_ue_benchmark` (TDD, 32 UEs, DL and UL traffic, 3000 repetitions, pinned to one core), 11 rounds
alternated between the scheduler without and with them, on a host with a load average of 83 (other builds), median
[interquartile range] of the median slot time, ns:

| Reader                | Without              | With                 | Difference                                    |
| --------------------- | -------------------- | -------------------- | --------------------------------------------- |
| none                  | 17568 [17440..17728] | 17600 [17537..17792] | +32 ns (+0.2 %), noise: the code does not run |
| `kpm` (summary level) | 17664 [17536..17728] | 17825 [17728..17952] | +161 ns (+0.9 %), the ranges touch            |

With a snapshot reader and every seam armed (a dApp subscribed to `slot.snapshot` and to the seam streams over E3), the
same benchmarks cost 2.9 µs more per slot for 32 UEs, 0.25 µs more without UEs, and 0.3 to 0.6 µs more in the DU high
with one UE. With an E3 agent and no subscription they do not move. The table and the method are in
[seams.md](seams.md).

## Mapping to Janus and to E2SM-LLC

| Concept                                     | Janus / jbpf                                                   | E2SM-LLC (O-RAN WG3)                                                                           | OCUDU                                                                                                                |
| ------------------------------------------- | -------------------------------------------------------------- | ---------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------- |
| Per-slot call with the current SFN and slot | `mac_sched_slice_mgmt` hook, called every slot                 | —                                                                                              | `slot_actor::on_slot`, seam `slot.clock`                                                                             |
| Slice allocation read                       | GET of `slice_mgmt` codelet                                    | —                                                                                              | `slot_snapshot::slices`, seam `slice.allocation`                                                                     |
| Slice allocation write at a slot            | SET applied when the request SFN/slot matches the current slot | — (E2SM-RC and E2SM-CCC define no slot; OCUDU adds RAN parameters to E2SM-RC style 2 action 6) | `slice_allocation` actuation with a `slot_target`                                                                    |
| Indication of the applied allocation        | output map of the codelet                                      | RIC Control Acknowledge outcome                                                                | `slot_actuation_outcome`, seam `slot.control_applied`                                                                |
| Slot-specific control                       | codelet compares SFN/slot                                      | RIC Control style 2, per-slot scheduling and precoding control for up to 63 slots              | `slot_target::at(hyper_sfn, sfn, slot)`; kinds `lc_delegation` and `dl_grant_set` (single-user grants; no precoders) |
| Late control                                | request silently not applied                                   | control outcome with a cause                                                                   | `target_slot_missed` with the slot seen                                                                              |
| Lead time                                   | —                                                              | not carried by the service model                                                               | `minimum_lead_slots()`                                                                                               |
| Hook budget                                 | pre-emption checkpoints in the bytecode                        | —                                                                                              | actor budget and circuit breaker                                                                                     |
| Slot-level reports                          | per-hook output maps                                           | REPORT styles at slot granularity                                                              | `slot_snapshot`                                                                                                      |

## Consumer sketch

```cpp
#include "ocudu/scheduler/slot_control/slot_control.h"

std::shared_ptr<ocudu::slot_control_plane> plane = ocudu::create_slot_control_plane();
// ... hand `plane` to du_high_dependencies::slot_control before the DU is created ...

ocudu::slot_cell_control* cell = plane->cell(ocudu::to_du_cell_index(0));

ocudu::slot_clock_reading now;
if (cell->read_clock(now)) { /* now.slot, now.slot_count, now.monotonic_ns, now.realtime_ns */ }

cell->subscribe_snapshot();
auto snapshot = std::make_unique<ocudu::slot_snapshot>();   // about 36 KB, keep it off the stack
if (cell->read_snapshot(*snapshot)) { /* snapshot->nof_dl_grants, snapshot->slices[...], ... */ }
cell->unsubscribe_snapshot();

// Slot-targeted control: slice {plmn, sst 1, sd 1} gets 10..40 RBs at SFN 512 slot 7, for 200 slots.
const ocudu::slot_mailbox_client_id me = cell->open_mailbox_client();   // once, at start-up
ocudu::slot_actuation act;
act.request_id     = 42;
act.target         = ocudu::slot_target::at(512, 7);
act.validity_slots = 200;
act.kind           = ocudu::slot_actuation_kind::slice_allocation;
act.slice_allocation.nof_slices = 1;
act.slice_allocation.slices[0]  = {plmn_bcd, /*sd*/ 1, /*sst*/ 1, 0, /*ded*/ 0, /*min*/ 10, /*max*/ 40};
const ocudu::slot_submit_result r = cell->submit(me, act);
if (r.status != ocudu::slot_submit_status::queued) { /* r.status, r.slot_seen: answer the controller now */ }

// Later, from the same non-real-time thread or executor:
ocudu::slot_actuation_outcome out[16];
for (size_t i = 0, n = cell->poll_outcomes(me, out); i != n; ++i) {
  // out[i].request_id, out[i].result, out[i].slot (applied slot, or slot seen when missed), out[i].slot_count
}
```

## Tests

- `slot_cell_control_test`: clock readings, skipped slots, the `slot.clock` seam, the TAI and synchronisation state of a
  reading and of the seam record, reader counting, and a torn-read stress with a reader at full speed against a writer
  that publishes far faster than one snapshot per slot.
- `slot_cell_control_test` (mailbox cases): exact-slot application across the SFN wrap, ordering, submission checks,
  late and skipped targets, validity and supersession, full mailbox and pending list, per-client outcomes and their
  overflow, the `slot.control_applied` seam, the slot actor with its budget breaker, and three concurrent submitters
  against the scheduler thread. The suite is clean under ThreadSanitizer. Sensing state: a window from its air offset to
  its end and the previous window from that end on; five windows applied in five slots in a row, each in its own slot,
  seen from every slot from which the scheduler may allocate it; what held in a past slot after the window ended, was
  replaced, was closed; the slot count from which nothing holds.
- `scheduler_dapp_quiet_window` (FDD, DDDSU, DDDDDDDSUU, DSUU): the published grant lead equals the largest k2 of the
  cell; with a window at the minimum lead of the mailbox and that air offset, no PUSCH with new data is on the air on a
  quiet RB in any slot of the window, the window that it replaced holds before it and from the slot after it, and the
  snapshot of every slot lists exactly the PUSCHs on the air in it.
- `scheduler_slot_control_test`: in the scheduler test bench, the snapshot of each of 200 slots equals the decision of
  that slot (grants, slices, UEs), and no snapshot is written without a reader; a slice allocation targeted at slot X
  shows in the snapshot of X and not before, and the grants of X obey it; timed allocations revert; a slice
  reconfiguration request applies at the next slot without a target and at the target with one; the deterministic replay
  above.
- `du_manager_du_rrm_config_update_test`: the slot control of a DU parameter request reaches the MAC.
- `scheduler_slot_control_test` (`scheduler_lc_delegation_test.*`, `scheduler_dl_grant_test.*`): the two LLC kinds in
  the scheduler test bench: delegations with their own validities and watchdogs, all or nothing, end records; grants
  placed at exactly their slot or skipped with a cause, HARQ ownership, late and far sets. Their cost is in
  [e2sm_llc.md](../e2/e2sm_llc.md#cost-on-the-scheduler-thread).
