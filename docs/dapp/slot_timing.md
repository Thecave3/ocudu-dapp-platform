<!-- SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Open-MPI -->

# Slot timing: slot clock, slot snapshots and slot mailbox

The scheduler decides one slot at a time. This page describes the *slot control plane*: the objects that let
code outside the scheduler thread observe that boundary, and act exactly on it, without ever blocking it. It
implements the TTI-boundary model of the E3/E2 convergence plan (`docs/e3-e2-convergence-plan.md`, §8, decisions
T-ARCH, T-01, T-02, T-04 to T-07 and T-09).

The model follows the TTI-synchronous control of **Microsoft Janus** (the scheduler calls a hook every slot with
the current SFN and slot) and serves the slot-level control of **O-RAN E2SM-LLC**. The typed seams that it uses
are described in [seams.md](seams.md).

## Where the code lives

| Path | Content |
|---|---|
| `include/ocudu/scheduler/slot_control/slot_time.h` | `slot_time` (plain-data slot) and `slot_clock_reading`. |
| `include/ocudu/scheduler/slot_control/slot_snapshot.h` | `slot_snapshot` and its fixed-capacity lists. |
| `include/ocudu/ran/slot_target.h` | `slot_target`: next slot, absolute SFN and slot, or relative. |
| `include/ocudu/scheduler/slot_control/slot_actuation.h` | `slot_actuation` (typed control record), outcomes, submit status. |
| `include/ocudu/scheduler/slot_control/slot_actor.h` | `slot_actor`: in-process per-slot observer and actor. |
| `include/ocudu/scheduler/slot_control/slot_control.h` | Consumer API: `slot_control_plane`, `slot_cell_control`. |
| `lib/scheduler/slot_control/` | Implementation, library `ocudu_slot_control`. |

The headers are public headers of the scheduler because the scheduler owns the data and the boundary. The
implementation is a library of its own (`ocudu_slot_control`, which depends only on `ocudu_ran` and
`ocudu_seams`), so that an E3 or E2 component links the plane without linking the scheduler.

## Wiring

The application creates one plane with `create_slot_control_plane()` and hands it to the DU high through
`du_high_dependencies::slot_control`. The gNB and DU applications do so when the E3AP endpoint is configured
(`dapp.e3ap_sctp`, `apps/units/flexible_o_du/split_helpers/flexible_o_du_factory.cpp`) and share the plane with the
E3 agent; without the endpoint they create nothing. It travels through `mac_config::slot_control` to
`scheduler_config::slot_control`. The same `std::shared_ptr` goes to every consumer. A scheduler that receives no
plane creates a private one, so the scheduler code has a single path.

`slot_control_plane::cell(cell_index)` returns the control of a cell and creates it on first use, so a consumer
may subscribe before the cell exists. The control lives as long as the plane.

## Timeline

All slots on this page are slots of the **scheduler timeline**: the slot `sl_tx` that `cell_scheduler::run_slot`
is deciding. This slot is ahead of the slot on the air by the processing delay of the cell. A controller that
derives "now" from the slot clock below is already on this timeline and needs no further offset.

## Slot clock (T-01)

At the start of `run_slot` the scheduler publishes the slot, a 64-bit slot count that never wraps (it advances by
the number of slots run or skipped), and the monotonic time of the start of the decision.

- `slot_cell_control::read_clock(slot_clock_reading&)` returns the last reading at any time. The wall-clock time
  is derived on the reader side from the monotonic stamp, so the scheduler does not read a second clock.
- The seam `slot.clock` (`seams::slot_clock_record`) carries the same reading as one record per slot per cell
  while it is armed.

A remote peer computes future target slots from one reading: slot `S` starts at
`realtime_ns + (S - slot) * slot_duration`.

The reading holds the host clocks only. GPS or TAI time from the RU is not carried.

Cost on the scheduler thread: four stores into one cache line that the thread owns, plus the unarmed seam hook.
The monotonic time is the one that `run_slot` already reads for its own duration measurement.

## Slot snapshot (T-02)

At the end of `run_slot`, **if the cell has at least one snapshot reader**, the scheduler writes a
`slot_snapshot` of the slot that it completed:

| Part | Capacity | Content |
|---|---|---|
| Header | — | slot clock reading, decision duration, cell bandwidth, RBs used by UE data, list counts, truncation flags |
| `slices` | 16 | PLMN, S-NSSAI, dedicated / minimum / maximum RBs, priority, RBs held by PDSCH and PUSCH in the slot |
| `dl_grants`, `ul_grants` | 64 each | RNTI, UE index, RBs, symbols, MCS and table, layers, HARQ id, RV, new-data flag, retransmission count, k1 or k2, TBS |
| `ues` | 1024 | pending DL and UL bytes, wideband CQI, DL and UL layers, recommended DL and UL MCS, PUSCH SNR, OLLA offsets, power headroom, pending SR, fallback, pending HARQ retransmissions |

The PMI and the per-process HARQ state are not part of the snapshot.

`subscribe_snapshot()` / `unsubscribe_snapshot()` count the readers. Without a reader the scheduler pays one
relaxed load and one branch per slot. `read_snapshot(slot_snapshot&)` copies the last completed snapshot (header
plus the used part of each list).

The snapshots live in a ring of 16 entries per cell (`SLOT_SNAPSHOT_HISTORY` + 1). The scheduler fills the entry
after the one that it published last and publishes it by incrementing a counter; entry `n` modulo 16 holds
publication `n`. A reader copies an entry and accepts the copy only if the counter is then less than 15 ahead of
the publication it wanted: the scheduler has not started to write that entry again. The writer never waits and
never retries, and it writes one snapshot per slot whatever the size of the ring.

The ring is what lets a reader take the snapshot of every slot. A reader is a thread that sleeps between its
looks at the cell, and a scheduler that was held up decides the slots that it owes one after the other, a few
tens of microseconds apart. With one snapshot kept, each of those cost the reader a snapshot. A reader follows
the publications by number instead:

| Method | Meaning |
|---|---|
| `nof_snapshots()` | number of snapshots published for the cell; they are numbered from one and the number never wraps |
| `read_snapshot(number, snapshot)` | copies that publication; false when the cell has not published it or keeps it no longer (the last 15 are kept) |
| `read_snapshot_clock(number, clock)` | copies its slot clock only, to decide whether the snapshot is wanted before copying it |

The ring costs memory (16 snapshots of about 50 KiB per cell, allocated when the cell control is created) and
cache locality of the write: the snapshot write of `slot_control_benchmark` takes 11 ns with one UE, 78 ns with
64 UEs (69 ns with two entries) and 640 ns with 1024 UEs (550 ns), and only while the cell has a reader.

The per-UE fields are read from the same scheduler objects that the Class B policy adapter reads for its
candidate features (`ue_cell` link adaptation and channel state managers).

## Lower layers snapshot (LLC-06, LLC-08)

`include/ocudu/scheduler/slot_control/slot_lower_layers_snapshot.h`. What the measurements of **O-RAN WG3
E2SM-LLC** REPORT style 2 need from the scheduler and the slot snapshot does not hold: per UE, the downlink
logical channels with their pending bytes, the packet delay budget of their 5QI and, where the scheduler was told
it, the age of their head-of-line packet; and the cumulative numbers of positive, negative and undetected HARQ-ACK
reports of its downlink transport blocks in the cell. The lists are flat: up to 1024 UEs and 4096 logical channels,
truncated with a flag beyond that.

It is a snapshot of its own, not a part of the slot snapshot, because its readers want it at their report period
(milliseconds), not at every slot, and because 4096 logical channels would more than double a slot snapshot.

| Method of `slot_cell_control` | Meaning |
|---|---|
| `set_lower_layers_snapshot_period(n)` | the scheduler writes the snapshot of every slot whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot` is a multiple of `n`; zero stops it. One owner per cell (the LLC service). The first call allocates the ring |
| `nof_lower_layers_snapshots()` | number of snapshots published, never wraps |
| `read_lower_layers_snapshot(number, snapshot)` | copies that publication; the cell keeps the last 3 |

Cost on the scheduler thread: without a period, one relaxed load and one branch per slot, on the cache line that
the slot clock already reads. On a due slot, one pass over the UEs of the cell and their logical channels. The
HARQ counters are three integers of `ue_cell` that `ue_cell::handle_dl_ack_info` increments for every report,
with or without a reader: an increment of a field of an object that the function already writes. The ring (4
snapshots of about 70 KiB) is allocated when a period is first set, not before.

## Slot mailbox (T-04, T-05, T-06)

A *slot actuation* is a typed, plain-data control record with a target slot. A submitter hands it to the
mailbox of a cell from any thread; the scheduler applies it at the start of the decision of the
target slot, before any allocation of that slot.

```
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

**Actuation kinds.** Four kinds are implemented.

- `slot_actuation_kind::slice_allocation`: the dedicated, minimum and maximum RBs of up to 16 slices named by PLMN
  and S-NSSAI (the control side of plan item J-15). A slice that an actuation does not name keeps its limits.
- `slot_actuation_kind::quiet_window`: up to 16 ranges of uplink RBs that the scheduler keeps free of new PUSCH.
- `slot_actuation_kind::sensing_schedule`: a sensing-slot schedule (period, offset, duration) that replaces the
  configured one.
- `slot_actuation_kind::lc_delegation`: per UE (up to 16), DL LCIDs that the scheduler of the DU stops serving and
  LCIDs that it serves again: the scheduler side of the logical channel handling control of **O-RAN WG3** E2SM-LLC
  (clause 8.3.25). Only data radio bearers; an SRB makes the actuation invalid. No E2 or E3 function submits it
  yet, and a delegated channel is served by nobody until per-slot grants exist: read
  [e2sm_llc.md](../e2/e2sm_llc.md#logical-channel-delegation-the-first-step-of-control-style-1) before using it.

The two sensing kinds carry an *air offset*: the state that they set holds from that many slots after the slot of
application, so that a submitter can make a window begin at an exact slot on the air although grants for the next
uplink slots are already out. The mailbox keeps the sensing state of the cell itself (two generations: the last
actuation and what it replaced), the scheduler handler is not involved, and the dApp scheduler policy reads it
with `slot_cell_control::mark_quiet_prbs()`, one relaxed load for a cell that never saw such an actuation. Other
threads read a copy with `read_sensing_state()`. They are the sensing tasks of E3SM-ISAC
([e3sm_isac.md](e3sm_isac.md#tasks), plan item ISAC-02). Other kinds of the plan (per-UE maximum MCS, TPC, LLC
grants) are not implemented.

**Target slot** (`slot_target`, the E3 `targetSlot` choice):

| Target | Meaning | Late? |
|---|---|---|
| `slot_target::next()` | The first slot that the scheduler decides after it receives the actuation. | Never missed. |
| `slot_target::at(sfn, slot)` | The next occurrence of that SFN and slot, at most half a hyper frame (5.12 s) ahead. | Missed if it lies behind. |
| `slot_target::at(hyper_sfn, sfn, slot)` | That exact slot. | Missed if it lies behind. |
| `slot_target::after(n)`, n in 1..20480 | `n` slots after the slot that the scheduler last started when the actuation was submitted. | Missed if `n` is below the minimum lead. |

**Validity.** `validity_slots = N` restores, `N` slots after the application, the state that preceded the
actuation (for a slice allocation: the RB limits of all configured slices). Zero keeps the actuation. A later
actuation of the same kind supersedes a timed one: a later timed actuation keeps the original state as the one to
restore, a later persistent actuation cancels the restoration.

**Minimum lead.** `minimum_lead_slots()` is the smallest distance between the slot that the scheduler last
started and the target of an absolute or relative actuation; `submit` answers `target_slot_missed` together with
the slot seen when the lead is shorter. The default is one slot, which is what the mailbox itself needs. The
component that exposes the mailbox to a remote controller sets it with `set_minimum_lead_slots()` to cover its own
transport and decoding time, and advertises that value.

**Submission never reaches the scheduler thread with unchecked data.** `submit` checks the record (kind, list
sizes, `dedicated <= minimum <= maximum <= 275`, target ranges) and returns `invalid`, `target_slot_missed`,
`mailbox_full` or `no_slot_clock` at once. The submitters share a 64-entry lock-free queue, so `submit` takes no
lock and may itself be called from a real-time thread: the MAC calls it from the cell executor for the slice
reconfigurations of the DU.

**Outcomes** (`slot_actuation_outcome`): `applied`, `applied_partially` (the actuation names an object that the
cell does not have; the rest is applied), `target_slot_missed` (the slot passed between the submission and the
scheduler, or fell in a slot that the scheduler skipped), `reverted`, `superseded`, `discarded` (more than 64
actuations waiting, or the cell stopped). Each outcome carries the request identifier, the slot at which the
scheduler acted — the *applied slot* — or the slot it saw when it found the target missed, both slot counts and
the monotonic time of that slot. A submitter opens a client with `open_mailbox_client()` (8 per cell) and polls
its own 128-entry outcome ring with `poll_outcomes()`; `nof_lost_outcomes()` counts what a client that does not
poll loses. Every outcome is also a record of the seam `slot.control_applied`, so a control loop can measure its
actuation latency end to end.

**Scheduler-side bounds.** At most 64 actuations wait for their slot, kept ordered by target. A slot takes at
most 64 new actuations from the ring. There is no allocation, no lock and no validation on the scheduler thread.

### Slice allocation end to end

`O-RRMPolicyRatio` reaches the scheduler through one path, whatever its origin:

```
 E2SM-CCC O-RRMPolicyRatio ─┐
 E2SM-RC style 2 action 6  ─┼► du_configurator ► du_cell_manager (ratio -> RBs, DU config update)
 remote command            ─┘     ► MAC cell reconfiguration ► scheduler::handle_slice_reconfiguration_request
                                        ► slot mailbox ► applied at run_slot start ► inter-slice scheduler
 E3SM-RC control 1 (E3 RAN function 15: ratio -> RBs, target slot, validity) ──► slot mailbox
```

- Without a target slot — every E2 control today, since E2SM-RC and E2SM-CCC carry none — the reconfiguration is
  submitted with a next-slot target. The external behaviour is the one before the mailbox: it applies at the next
  slot that the scheduler decides.
- With a target slot: set `du_cell_param_config_request::rrm_policy_slot_control` (target, request identifier and
  mailbox client). It travels as `du_cell_slice_reconfig_request::slot_control` to the scheduler, which applies the
  policy at that slot and reports the outcome to the client. A target that has passed, or that is closer than the
  minimum lead, is reported to the client as `target_slot_missed` with the slot seen. The DU configuration is
  updated when the request is handled; the scheduler follows at the target slot. A request for all cells (no
  NR-CGI) uses the same target and the same client handle on every cell.
- A timed override (`validity_slots`) is submitted straight to the mailbox with RB values. It changes scheduler
  state only and returns to the configured limits on its own, so the DU configuration never diverges.
- The E3 control of RAN function 15 is submitted straight to the mailbox as well, with or without a validity. A
  persistent E3 quota therefore leaves the stored DU configuration as it was. The DU manager forwards an
  `O-RRMPolicyRatio` to the scheduler only when it differs from that stored configuration, so an E2 control that
  repeats the stored values does not replace an E3 quota; one with other values does, from the slot it applies at.

The former scheduler event that carried slice reconfigurations is gone; the mailbox replaces it.

## Over E3 (T-03, T-05, T-06)

The E3 agent exposes the plane to out-of-process dApps once the application shares it
(`e3ap_sctp_server_config::slot_control`, created by the gNB and DU applications with `dapp.e3ap_sctp`). The
agent then grants the E3AP `radioTime` capability. The interface and the functions are described in
[e3_ran_functions.md](e3_ran_functions.md).

| Plane | Over E3 |
|---|---|
| Slot clock | `E3-RadioTime` on indications (`radioTime`) and control responses (`appliedTime`): frame, slot, slots per frame, hyper frame, cell and `utc`. `utc` is the wall-clock time of the start of the decision of the slot: exact for a slot snapshot and for an applied control, extrapolated from the last clock reading for the slot of a PHY or FAPI record |
| Slot snapshot | stream `slot.snapshot` of RAN function 17, with `timeAlignment {everyNSlots, phase, cell}`: one record at every slot whose index `(hyperFrame * 1024 + frame) * slotsPerFrame + slot` equals `phase` modulo `everyNSlots` |
| Slot mailbox | control 1 of RAN function 15 (`E3SM-RC`, slice-level PRB quota) and the sensing tasks of RAN function 12 (`E3SM-ISAC`) with `targetTime` (`next`, `absolute`, `relativeSlots`) and `validitySlots`; the answer carries `appliedTime`, or cause `targetTimeMissed` with the slot seen. For function 12 the target is the first slot on the air |

- The cell keeps the snapshots of its last 15 slots. A sampler thread of function 17 follows them by number, reads
  the snapshot of each slot that a subscription wants and sleeps through the others; the scheduler never waits for
  it. A wanted slot that the scheduler skipped, or that left the ring before the sampler read it (the sampler was
  more than 15 slots behind), is counted in the `dropped` field of the next record.
- Function 15 opens one mailbox client per cell and raises the minimum lead of the cell to
  `rc_minimum_lead_slots` (default 2). It advertises the lead in its function data. A relative target counts from
  the slot that the scheduler last started when the control reached the agent.
- The E3 control is submitted straight to the mailbox with RB values, as a timed override is: it changes the
  scheduler and not the stored DU configuration.

**Control latency.** `tests/integrationtests/dapp/e3_slot_control_e2e_test.py` runs `odu` with the dummy RU in
real time (30 kHz, 20 MHz, one test-mode UE) and a Python dApp on SCTP on the same host. 500 controls, each
targeted two slots after its arrival (the minimum lead):

| Interval | min | 50th | 90th | 99th | max |
|---|---|---|---|---|---|
| dApp sends the control → start of the decision of the slot that applies it | 0.50 ms | 0.83 ms | 1.02 ms | 1.09 ms | 1.18 ms |
| dApp sends the control → dApp has the `E3-ControlResponse` | 5.2 ms | 5.2 ms | 9.3 ms | 9.5 ms | 9.6 ms |
| the same, with the agent ticking every 200 µs while a control is pending (`deferred_control_interval`) | 0.85 ms | 1.11 ms | 1.11 ms | not recorded | 1.20 ms |

No control missed its slot. The first row is the lead (two slots, 1 ms) minus the position of the arrival in its
slot, plus the transport. The second row is set by the 5 ms tick at which the agent polls the outcomes: the
scheduler has acted long before the dApp is told. The same test checks, in the `slice.allocation` stream, that a
quota targeted 400 slots ahead with a validity of 100 slots is in force from exactly the target slot for exactly
100 slots. `dapp_e3_scheduler_slot_control` checks the same against the snapshot of every slot in the scheduler
test bench.

## Slot actor (T-07)

`slot_actor` is the in-process counterpart of a Janus control codelet, in typed C++ instead of eBPF. The
scheduler thread calls `on_slot(now, completed, sink)` at the start of the decision of every slot, with the slot
clock reading, the snapshot of the last completed slot and a sink for actuations. An actuation pushed with a
next-slot target, or a target equal to `now`, applies before the decision of that same slot; later targets wait
in the pending list. Outcomes go to the mailbox client named in `slot_actor_config`.

The scheduler enforces a budget: each call is timed, and after `max_consecutive_overruns` consecutive calls over
`budget` (defaults: 3 calls, 20 µs) a circuit breaker stops calling the actor. `actor_stats()` reports the calls,
the overruns, the longest call and whether the breaker tripped; `set_actor()` after `clear_actor()` resets it. A
cell has one actor. `clear_actor()` returns once the scheduler is no longer inside the actor.

This is a C++ interface for host code. It is not yet bound to the signed dApp package ABI, so a packaged dApp
cannot register a slot actor, and the Class B intents do not go through the mailbox.

## Deterministic replay (T-09)

`scheduler_slot_replay_test` runs a scenario in the scheduler test bench from a fixed start slot: two UEs in two
slices under load, and a script of six actuations (absolute, relative, next-slot, timed and persistent). It runs
the scenario twice and asserts that the outcomes (request, result, applied slot) and the snapshot of each of the
120 slots (slice limits, slice usage, every grant) are identical. The replay runs in the scheduler test bench,
not in the dummy-RU test bench of the plan.

## Cost on the scheduler thread

Measured on an NVIDIA Grace host (Neoverse-V2, aarch64), Release build.

| Path | Cost |
|---|---|
| Slot start with an empty mailbox and no actor: clock publication, `slot.clock` hook, mailbox check (`slot_control_benchmark`) | 2.2 ns per slot |
| Submit, apply and poll one actuation per slot (submitter and scheduler work together) | 95 ns per slot |
| Submit, apply and poll 64 actuations per slot | 5.1 µs per slot |
| Snapshot | none without a reader; with a reader, proportional to the grants and UEs of the slot |

`scheduler_multi_ue_benchmark` (TDD, 32 UEs), `scheduler_no_ues_benchmark` and `du_high_benchmark`, median of 11
alternated runs before and after the slot control plane and the seams were added:

| Benchmark, 50th percentile | Before | After |
|---|---|---|
| TDD scheduling, 32 UEs | 16096 ns | 15808 ns |
| SSB + SIB scheduling | 512 ns | 512 ns |
| SSB + SIB + RACH scheduling | 1760 ns | 1760 ns |
| DU high, DL, 1 UE | 70657 ns | 70689 ns |

The differences are within one tick of the 32 ns clock of the host and within the run-to-run spread (about 1 %).

With a snapshot reader and every seam armed (a dApp subscribed to `slot.snapshot` and to the seam streams over
E3), the same benchmarks cost 2.9 µs more per slot for 32 UEs, 0.25 µs more without UEs, and 0.3 to 0.6 µs more in
the DU high with one UE. With an E3 agent and no subscription they do not move. The table and the method are in
[seams.md](seams.md).

## Mapping to Janus and to E2SM-LLC

| Concept | Janus / jbpf | E2SM-LLC (O-RAN WG3) | OCUDU |
|---|---|---|---|
| Per-slot call with the current SFN and slot | `mac_sched_slice_mgmt` hook, called every slot | — | `slot_actor::on_slot`, seam `slot.clock` |
| Slice allocation read | GET of `slice_mgmt` codelet | — | `slot_snapshot::slices`, seam `slice.allocation` |
| Slice allocation write at a slot | SET applied when the request SFN/slot matches the current slot | — (E2SM-RC style 2 action 6 and E2SM-CCC carry no slot) | `slice_allocation` actuation with a `slot_target` |
| Indication of the applied allocation | output map of the codelet | RIC Control Acknowledge outcome | `slot_actuation_outcome`, seam `slot.control_applied` |
| Slot-specific control | codelet compares SFN/slot | RIC Control style 2, per-slot scheduling and precoding control for up to 63 slots | `slot_target::at(hyper_sfn, sfn, slot)`; the LLC control kinds are not implemented |
| Late control | request silently not applied | control outcome with a cause | `target_slot_missed` with the slot seen |
| Lead time | — | not carried by the service model | `minimum_lead_slots()` |
| Hook budget | pre-emption checkpoints in the bytecode | — | actor budget and circuit breaker |
| Slot-level reports | per-hook output maps | REPORT styles at slot granularity | `slot_snapshot` |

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

- `slot_cell_control_test`: clock readings, skipped slots, the `slot.clock` seam, reader counting, and a
  torn-read stress with a reader at full speed against a writer that publishes far faster than one snapshot per
  slot.
- `slot_cell_control_test` (mailbox cases): exact-slot application across the SFN wrap, ordering, submission
  checks, late and skipped targets, validity and supersession, full mailbox and pending list, per-client outcomes
  and their overflow, the `slot.control_applied` seam, the slot actor with its budget breaker, and three
  concurrent submitters against the scheduler thread. The suite is clean under ThreadSanitizer.
- `scheduler_slot_control_test`: in the scheduler test bench, the snapshot of each of 200 slots equals the
  decision of that slot (grants, slices, UEs), and no snapshot is written without a reader; a slice allocation
  targeted at slot X shows in the snapshot of X and not before, and the grants of X obey it; timed allocations
  revert; a slice reconfiguration request applies at the next slot without a target and at the target with one;
  the deterministic replay above.
- `du_manager_du_rrm_config_update_test`: the slot control of a DU parameter request reaches the MAC.
