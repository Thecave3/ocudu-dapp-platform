<!-- SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc. -->
<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# E3SM-ISAC: sensing products and sensing tasks over E3

E3SM-ISAC is the service model through which a dApp senses with the RAN: it reads what the receiver of the RAN already
sees, as _products_, and asks the RAN to make room for sensing, as _tasks_. It is defined once, in ASN.1
(`schemas/e3/e3sm-isac-v1.asn1`, module `E3SM-ISAC`, version 1.0.0), and served by the E3 agent as RAN function 12.

The module names nothing of OCUDU. It was written to be co-authored with the two groups whose work it has to cover, and
the mapping tables at the end of this page are the proposal to them:

- **Northeastern University** (the OpenAirInterface dApp framework and libe3): the Spectrum service model, E3 RAN
  function 1. OCUDU also serves that model itself, as a compatibility function over E3SM-ISAC
  ([below](#the-spectrum-service-model-ran-function-1)).
- **NVIDIA** (Aerial, cuSense): the sensing rows of the L1-KPM service model, E3 RAN function 2.

The slot-synchronous tasks follow the control model of **Microsoft Janus** (a SET applies at a slot and is reported
back), as the slot mailbox does ([slot_timing.md](slot_timing.md)). The interface that every function is built on is
described in [e3_ran_functions.md](e3_ran_functions.md).

|                                 |                                                                                                                                            |
| ------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------ |
| Advertised name, version        | `E3SM-ISAC`, `1.0.0`                                                                                                                       |
| Default RAN function identifier | 12 (`e3ap_sctp_server_config::ran_function_ids.isac`); a dApp finds the function by its name                                               |
| Served when                     | `e3ap_sctp.isac` is set (default) and the agent has the portable data store                                                                |
| Messages                        | `ISAC-RanFunctionData`, `ISAC-SubscriptionData`, `ISAC-IndicationData`, `ISAC-TaskRequest`, `ISAC-TaskOutcome`                             |
| Code                            | `include/ocudu/dapp/e3/e3sm_isac.h` (types, codec), `lib/dapp/e3/ran_functions/isac_function.cpp`, `isac_processing.cpp`, `isac_tasks.cpp` |
| Python                          | `ocudu_e3.isac`, `E3Client.quiet_window`, `E3Client.sensing_schedule` (`python/README.md`)                                                 |

## What E3AP carries and what the service model carries

Three things are E3AP's and are not repeated in the module:

| Thing                                 | E3AP field                                                                              | Needs capability |
| ------------------------------------- | --------------------------------------------------------------------------------------- | ---------------- |
| The slot of a product                 | `E3-IndicationMessage.radioTime` (frame, slot, slots per frame, hyper frame, UTC, cell) | `radioTime`      |
| When a task applies, and for how long | `E3-DAppControlAction.targetTime`, `validitySlots`                                      | `radioTime`      |
| The slot at which a task took effect  | `E3-ControlResponse.appliedTime`                                                        | `radioTime`      |
| The octets of a large tensor          | `E3-IndicationMessage.byReference` (`E3-TensorDescriptor`)                              | `byReference`    |

A dApp that does not negotiate `radioTime` receives products without their slot; it should negotiate it.

Everything else is the service model's: an ASN.1 record per product, and one generic tensor. No product carries
FlatBuffers or any second encoding.

## The tensor

`ISAC-Tensor` describes the samples of a product: `elementType` (the values of `E3-ElementType`), up to four `axes`, a
`unit`, an optional `scale`, and `data`. `data` is empty when the octets travel by reference. Elements are
little-endian, a complex element is the real part followed by the imaginary part, and the last axis varies fastest.

Each `ISAC-Axis` has a kind, a size and, where the axis has a physical coordinate, `start` and `step`: element `i` lies
at `start + i * step`.

| Axis kind                     | Coordinate                                                                                                                      |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| `receivePort`                 | index into the ports of the array of the cell (`ISAC-Array.ports`)                                                              |
| `transmitPort`                | port of the sounding transmitter                                                                                                |
| `symbol`                      | OFDM symbol of the slot                                                                                                         |
| `subcarrier`, `resourceBlock` | hertz, offset from the centre of the carrier (the centre of the block for a resource block)                                     |
| `delay`                       | seconds                                                                                                                         |
| `doppler`                     | hertz                                                                                                                           |
| `angle`                       | degrees from the broadside of the array, positive towards the side from which a wave reaches receive port _i_ later than port 0 |

Units: `amplitude` and `power` are linear and relative to the full scale of the receiver; `channelGain` and
`channelPower` are linear ratios of received to transmitted amplitude and power. `ISAC-Calibration` in the header of a
product says whether full scale has a known absolute level. OCUDU states `uncalibrated` everywhere: no receive chain of
the RAN is calibrated in level, and nothing in the configuration says otherwise.

## Products

Products are telemetry. Every record starts with `ISAC-ProductHeader`: cell, the number of the observation at its
source, the observations that this subscription lost before it, the monotonic time of the RAN host, the centre of the
carrier (absent when unknown), bandwidth, subcarrier spacing, the part of the carrier that the record covers
(`ISAC-Resource`), the calibration state, and the generation of the array description that the receive ports refer to.

| Id  | Product                    | Record                | Tensor                                                                                                                | Made from                                                                                                                                                |
| --- | -------------------------- | --------------------- | --------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 1   | `iqGrid`                   | `ISAC-GridProduct`    | receivePort × symbol × subcarrier, complex amplitude, in the element type of the receiver (complex bfloat16 on OCUDU) | the uplink grid of a slot, unchanged                                                                                                                     |
| 2   | `powerSpectrum`            | `ISAC-GridProduct`    | symbol × subcarrier or symbol × resourceBlock, power, `fp32`                                                          | \|x\|² averaged over the receive ports (and over the 12 subcarriers of a block)                                                                          |
| 3   | `channelFrequencyResponse` | `ISAC-ChannelProduct` | receivePort × transmitPort × subcarrier, channel gain, complex `fp32`                                                 | the SRS channel estimate of the PHY, unchanged                                                                                                           |
| 4   | `channelImpulseResponse`   | `ISAC-ChannelProduct` | receivePort × transmitPort × delay                                                                                    | inverse DFT of product 3 over the next power of two of the tones, scaled so that a path of gain _g_ peaks at _g_; no window                              |
| 5   | `delayDopplerMap`          | `ISAC-MapProduct`     | doppler × delay, channel power                                                                                        | Doppler DFT over the last _N_ soundings of one UE and resource at one interval, of the Hann-windowed impulse responses, power summed over the port pairs |
| 6   | `angleSpectrum`            | `ISAC-MapProduct`     | angle, channel power                                                                                                  | conventional (Bartlett) beam scan between −90° and +90° over the receive ports                                                                           |
| 7   | `detections`               | `ISAC-DetectionList`  | none                                                                                                                  | see below                                                                                                                                                |
| 8   | `sensingTasks`             | `ISAC-TaskState`      | none                                                                                                                  | the sensing state of the cell, see [tasks](#tasks)                                                                                                       |

`ISAC-GridProduct` also carries `expectedUse`: what the scheduler planned on every resource block of every symbol
(`plannedEmpty`, `uplinkData`, `uplinkControl`, `sounding`, `randomAccessOrCommon`, `referenceSignal`, `reservedQuiet`),
so that a detector knows where energy was _not_ scheduled. This is the information that Janus obtains from FAPI idle
slots, and that the Spectrum service model carries as sensing ranges.

The plan has two sources. The receiver states what it was told to receive in the slot (the PUSCH, PUCCH and SRS PDUs of
the slot, `upper_phy_dapp_hook_provider.cpp`), and everything else is `plannedEmpty`: it does not know why a resource
block is empty. Whether the block was _reserved_ is the knowledge of the scheduler, and function 12 adds it when it
makes the record, on the worker of the agent: it reads the sensing state of the cell
([slot_timing.md](slot_timing.md#slot-mailbox)) for the slot of the grid and writes `reservedQuiet` on every element
that reads `plannedEmpty` and lies

- on a resource block of the quiet window that held in that slot, or
- anywhere in the slot, when the slot is a sensing slot of the schedule in force (of a task, or of the configuration).

The rules of the value:

- An element of a quiet block that **carries a transmission keeps its use**. A quiet resource is free of new uplink data
  only: a retransmission, uplink control or sounding on it reads `uplinkData`, `uplinkControl`, `sounding`, and that is
  what a detector has to expect there. So "the quiet blocks are quiet" reads as: no element of them is `plannedEmpty`,
  and none is new uplink data; not as: every element is `reservedQuiet`.
- The slot of the grid is the slot **on the air**, and the sensing state remembers the windows that are over (the last
  16 that were replaced or ended, besides those in force): a grid that is read some slots after its window ended, was
  replaced or was closed is still marked for the window that held in its slot.
- The reservations that the host grants to in-process applications (`dapp.quiet_*`, origin `hostApplication` in the
  sensing tasks product) are **not** marked: their blocks read `plannedEmpty`. The applications that hold them receive
  the plan through the Class-C interface and know their own reservations.
- Before this, nothing wrote the value: the quiet blocks of a window read `plannedEmpty` on a gNB, and only the test
  agent, whose synthetic scene wrote the plan itself, showed `reservedQuiet`. The scene now publishes the plan as a
  receiver does, so the tests exercise the function.

`ISAC-ChannelProduct` and `ISAC-MapProduct` carry `ISAC-Sounding`: the signal (uplink sounding on OCUDU), the UE
(C-RNTI), the resource, the transmit ports, the noise variance, the reference and received power, the delay that the RAN
measured (`measuredDelayNs`, the timing-advance estimate) and the delay that it removed from the estimate
(`removedDelayNs`). OCUDU measures the delay and leaves it in the estimate, so `removedDelayNs` is absent and the delays
of products 4, 5 and 7 count from the uplink timing of the RAN.

**A quantity that was not measured is absent, never zero.** `noiseVariance`, `referencePowerDb`, `receivedPowerDb` and
`measuredDelayNs` are absent from an occasion for which the SRS estimator of the PHY gave no value: no sounding power
was received (the estimate of a grid that does not hold the sounding gives a power of minus infinity, no noise and a
delay of zero), or the estimator gave no such quantity. The channel products of the occasion are made from its estimate
as usual. The router of the PHY states such values as NaN, and the delay as `OCUDU_DAPP_SRS_ISAC_TA_NOT_MEASURED_V1`, in
`ocudu_dapp_srs_isac_metadata_v1`, and the Class-C publication carries them so; `srs.channel` of function 10 states the
delay of such an occasion as absent as well. Until `wg2_loopback_fixes` they were stated as 0: on the live cell of the
release validation one record in four read a delay, a power and a noise of zero next to a correct estimate.

One more pattern of that validation is **not explained yet**: on a cell with the CUDA SRS estimator, one occasion in
four (SFN ≡ 1 mod 4) states a delay of about 0 ns with the power of the sounding (-36.159 dB against -36.162 dB), while
the host estimate of the same grid, made in the same call by the router, shows the 260 ns of the others. It is seen in
`fapi.srs` and `srs.channel` as well, so it comes from the estimator result of the PHY, not from E3. The host estimator
measures that sounding at every delay
(`srs_estimator_test.the_comb_4_sounding_of_the_loopback_cell_is_ measured_at_every_delay`), and an estimate that
removed no delay could not keep the power (the 260 ns turn the phase 9 times over the 288 tones). The accelerated
estimator therefore read, for those occasions, data in which the sounding has no delay; which data that is (the device
snapshot of the grid that `srs_estimator_cuda_impl` reads against the host grid) needs the CUDA PHY to establish. Such a
record is a measurement as far as the RAN knows, and is not marked.

**Detections.** A detection is a `target` (a propagation path of a sounding: the line of sight or a reflector) or an
`emitter` (energy where the RAN scheduled nothing). The detector that the dApp selects with `detectionSource` decides
which fields are present.

| Source                   | Kind    | Fields                                                                                                     | How                                                                                                                                                                                                    |
| ------------------------ | ------- | ---------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `powerSpectrum`          | emitter | `frequencyOffsetHz`, `occupiedBandwidthHz`, `powerDb` (relative to full scale), `snrDb`, `confidence`      | mean power of each resource block over the symbols in which it is planned empty or reserved quiet; the noise floor is the median over those blocks; a run of blocks above `thresholdDb` is one emitter |
| `channelImpulseResponse` | target  | `delayNs`, `rangeM`, `azimuthDeg`, `powerDb` (relative to the strongest path), `snrDb`, `confidence`, `ue` | peaks of the Hann-windowed impulse response, power summed over the port pairs, above `thresholdDb` over the median and within 28 dB of the strongest; the peak is interpolated between bins            |
| `delayDopplerMap`        | target  | as above, and `dopplerHz`, `velocityMps`                                                                   | peaks of the delay-Doppler map                                                                                                                                                                         |

`rangeM` is `delayNs` times the speed of light: a difference of one-way path lengths, not a monostatic range.
`velocityMps` is `dopplerHz` times the wavelength: the rate at which the path shortens. `azimuthDeg` is present only
when the RAN knows the geometry of its array. `confidence` is a heuristic: 50 at the threshold, 100 at 10 dB above it. A
detection published by an application (source `application`) is in the grammar and not served.

### Subscribing

The procedures are those of every function: `telemetryIdentifierList` names products, `periodicity` is the shortest time
between two records, `deliveryMode byReference` with `minimumByReferenceBytes` moves large tensors into the shared
region of the function (see below). `subscriptionData` is `ISAC-SubscriptionData`, one `ISAC-ProductConfig` per product
that needs parameters:

| Field                               | Applies to | Meaning                                                                                                       |
| ----------------------------------- | ---------- | ------------------------------------------------------------------------------------------------------------- |
| `cell`                              | all        | records of one cell                                                                                           |
| `sampleEveryN`, `minimumIntervalUs` | all        | one record in N; shortest time between two records, per UE for the channel products (overrides `periodicity`) |
| `dropPolicy`                        | all        | what the queue of the source does when it is full; the products of one source state one policy                |
| `ueFilter`                          | 3 to 7     | soundings of these UEs only                                                                                   |
| `frequencyResolution`               | 2          | `subcarrier` (default) or `resourceBlock`                                                                     |
| `nofDelayBins`                      | 4, 5, 7    | delay bins kept, from delay zero (default: all)                                                               |
| `nofDopplerBins`                    | 5, 7       | soundings per map, a power of two up to 64 (default 16)                                                       |
| `nofAngleBins`                      | 6          | angles between −90° and +90° (default 181)                                                                    |
| `thresholdDb`, `detectionSource`    | 7          | threshold over the noise floor (default 10 dB) and the detector                                               |

`timeAlignment` is refused: the products follow the observations of the receiver, not the slot grid. The rate of a grid
product is at most the rate at which the uplink route publishes; a delay-Doppler product asks its source for every
sounding, whatever the rate of its own records.

### Delivery by reference

A dApp of the same host that was granted `byReference` and `dataChannel` and has connected the data channel
([e3_data_channel.md](e3_data_channel.md)) may subscribe with `deliveryMode byReference`. The function then holds **one
shared region**, a sealed anonymous memory file that the agent lends from its budget and whose descriptor the dApp
receives on the data channel. Every subscription by reference of the function uses that region, whichever dApp holds it;
it is released with the last of them. A row holds the uplink grid of one slot of the widest cell that the function
describes (receive ports x 14 symbols x subcarriers x 8 octets, rounded up to 64 KiB; 1.5 MB for 273 resource blocks and
four ports), so the region of a 100 MHz cell with four ports and eight rows takes 12 MiB of the budget of the dApp, not
the 32 MiB of rows of the largest payload. The tensor of a product (`iqGrid`, `powerSpectrum`, the channel products, the
maps, the angle spectrum) of at least `minimumByReferenceBytes` is written into the next row and the indication carries
the record without `data` and an `E3-TensorDescriptor` with `memoryDomain sharedFd`, the row, the generation of the
write, the element type, the dimensions and `leaseExpiryNs`. `detections` and `sensingTasks` have no tensor and are
always in band; a subscription of those alone has no region.

A row is not taken back before its retention (`shared_region_row_retention_us`) has passed. When the next row is still
within it, or the tensor does not fit a row, **that record travels in band** instead of being dropped: a dApp reads
`data` when it is present and the row otherwise. A product is computed per subscription (its filters and parameters
differ), so two subscriptions to the same product write two rows.

### Where the products are made

Nothing new runs on a radio thread. The upper PHY already publishes the uplink grid and the SRS channel estimate into
the portable data store for the Class-C routes, and only while a subscription wants them
(`upper_phy_dapp_portable_e3_target`); the function polls the store on the worker of the E3 agent, reads the OCC3
metadata of the publication, derives the product and encodes it there. The OCC3 FlatBuffers envelope remains the
internal Class-C format and no longer leaves the RAN over E3. Function 10 no longer serves `classc.spectrum` and
`classc.srs_isac` (its telemetry 6 and 7).

The cost of one record on the worker is in [performance](#performance). The derived products are bounded by the
parameters of the subscription: a delay-Doppler map over 2048 delay bins costs 1.6 ms of the worker, over 64 bins about
30 times less.

## Tasks

Tasks are controls. A task is slot targeted: `targetTime` is **the first slot on the air** that the task covers,
`validitySlots` the number of slots after which it ends, and `appliedTime` in the answer is that first slot.

| Id  | Task              | Body                                                                    | Served by OCUDU                        |
| --- | ----------------- | ----------------------------------------------------------------------- | -------------------------------------- |
| 1   | `sensingSchedule` | `ISAC-SensingSchedule`: period, offset and duration in slots, quietness | yes                                    |
| 2   | `quietWindow`     | `ISAC-QuietWindow`: resource block ranges, quietness                    | yes                                    |
| 3   | `soundingRequest` | `ISAC-SoundingRequest`: signal, UE, occasions, period                   | **no**: in the grammar, not advertised |

- **Quiet window.** The body is the complete set of resource blocks that tasks keep quiet in the cell. It replaces the
  set in force, whichever dApp installed it; an empty list clears it. Without `validitySlots` the window stays until it
  is replaced. When the validity of a window ends, the window that it replaced is in force again if it has not ended.
- **Sensing schedule.** The uplink slots whose count in the hyper frame, modulo the period, lies in
  `[offset, offset + duration)` are sensing slots: every resource block is quiet. The task replaces the schedule of the
  configuration (`dapp.sensing_slots`) from its target slot, for its validity. A period of zero keeps no slot.
- **Quietness.** OCUDU enforces `noNewUplinkData`: the scheduler grants no new uplink data on a quiet resource.
  Retransmissions, uplink control and sounding go on, and the downlink is not touched. The stricter levels of the
  grammar are refused as `unsupported`, and the function data lists the one level.

### From the dApp to the scheduler

```text
 dApp                     E3 agent worker                          scheduler thread of the cell
 ────                     ───────────────                          ────────────────────────────
 E3-DAppControlAction ─►  decode ISAC-TaskRequest
   targetTime T           check cell, ranges, quietness
   validitySlots V        check the budget against the sensing state of the cell
                          build one slot actuation, target T - L, validity V + L
                          submit to the slot mailbox ─────────────► at the start of the decision of T - L:
                                                                     keep the sensing state: window [T, T + V)
                          ◄──────────── outcome ◄────────────────── report "applied"
 E3-ControlResponse  ◄──  appliedTime = T, ISAC-TaskOutcome          from then on, for every uplink slot that it
                                                                     allocates: quiet RBs join the mask of RBs
                                                                     that new PUSCH avoids
```

_L_ is the **air lead** of the cell: the larger of `isac_air_lead_slots` (default 8) and of the distance between the
decision of an uplink grant and its slot on the air that the scheduler of the cell states
(`slot_cell_control::ul_grant_lead_slots()`: the largest k2 of the PUSCH time-domain list of the cell, plus its NTN
offset; k2 goes up to 11 in this scheduler). A record taken up _L_ slots before _T_ therefore finds no grant already
issued for _T_ or later, whatever the configuration says, and the window opens exactly at _T_ on the air. The scheduler
test bench checks that slot by slot on FDD and on the TDD patterns DDDSU, DDDDDDDSUU and DSUU, with the window submitted
at the minimum lead (`scheduler_dapp_quiet_window`).

What the target means, per function, since the two differ:

| Function                        | `targetTime` is                                                                                                                                                                                            | `appliedTime` is           |
| ------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------- |
| 12, E3SM-ISAC (and 1, Spectrum) | the first slot **on the air** that the task covers. The scheduler takes the task up _L_ slots earlier                                                                                                      | that first slot on the air |
| 15, E3SM-RC slice quota         | the slot whose **decision** the quota applies from. The downlink of that slot follows it at once; an uplink slot follows it when its grant is decided from that slot on, that is k2 slots later on the air | the slot of that decision  |

What a window guarantees, and what it does not:

- No PUSCH **with new data of a connected UE** is on the air on a quiet resource block in any slot from _T_ to the end
  of the validity, whatever its k2. When the window ends, the window that it replaced holds again from the very next
  slot on the air (the scheduler allocates those slots before it restores the window; it asks what holds in the slot
  that it allocates, not what holds now).
- Several windows that wait for their first slot each hold in their own slots: a dApp may submit a window per slot.
- Not moved: retransmissions, PUCCH, SRS (the quietness is `noNewUplinkData`), and the PUSCH that does not go through
  the UE data scheduler: Msg3 of a random access, and the grants of the fallback scheduler to a UE that has no dedicated
  configuration yet (connection set-up, re-establishment). The plan shows them (`randomAccessOrCommon`, `uplinkData`).
- The downlink is not touched.
- A target closer than `isac_minimum_lead_slots` + _L_ is refused with `targetTimeMissed`, the slot that the RAN was in
  and the lead in the text of the refusal. Nothing is applied late, and no window is accepted for whose first slots a
  grant may be out.

The mailbox gained two actuation kinds for this, `quiet_window` and `sensing_schedule`
(`include/ocudu/scheduler/slot_control/slot_actuation.h`); the mailbox keeps the resulting sensing state of the cell
itself and restores the previous state when a validity ends, as it does for slice allocations. Enforcement is the
existing one: the dApp scheduler policy merges the quiet reservations of the host, the configured sensing slots and now
the sensing state of the mailbox into the one mask of uplink resource blocks that new transmissions avoid
(`scheduler_dapp_policy.cpp`, `prepare_authoritative_avoidance`). There is no second enforcement path.

### Authority and budget

- **Authority** has two levels, as for function 15: the switch `e3ap_sctp.isac_tasks` (off by default), then the role of
  the dApp, which grants the tasks ([security_model.md](security_model.md#roles-and-authority)). Without the switch the
  function advertises no control, and the grammar value `notAuthorised` is unused.
- **Budget**, checked on the agent thread before anything reaches the scheduler, and advertised per cell in
  `ISAC-TaskBudget`: the resource blocks of a quiet window per slot (`isac_maximum_quiet_prbs`, default 16), and the
  share of the uplink resource blocks of a window of slots (`isac_budget_window_slots`, default 100) that the quiet
  window and the sensing schedule mute together (`isac_maximum_muted_permille`, default 100, that is 10 %). A window
  without validity counts as muted in every slot. A task over the budget is refused with cause `resourceExhausted` and
  an `ISAC-TaskOutcome` that says `budgetExceeded` and states both shares. The muted share that the outcome states is,
  in thousandths and rounded up, `quiet RBs × min(validity, window) / (cell RBs × window)` for the quiet window (the
  whole window for one without validity) plus `duration / period` for the sensing schedule in force. A dApp can compute
  it from the function data before it asks.
- **Lead.** A target closer than `isac_minimum_lead_slots` plus the air lead of the cell (advertised as
  `minimumLeadSlots`, 10 by default) is refused with cause `targetTimeMissed` and the slot that the RAN was in. A task
  is never applied late. The function data states the lead that the RAN applies: when the scheduler of a cell states a
  grant lead above `isac_air_lead_slots`, `minimumLeadSlots` follows it for every dApp that sets up from then on (the
  scheduler of a cell may be created after the agent).
- The reservations that the host grants to in-process Class-C applications keep their own authority and budget
  (`dapp.quiet_*`); they are not counted against the budget of the tasks.

### The state of the tasks

Product 8, `sensingTasks`, reports what is in force in a cell at the slot of the indication: the sensing schedule with
its origin (`configuration` or `e3Task`), the quiet window of the tasks with the dApp that set it, its first slot,
length and remaining slots, the reservations of in-process applications (origin `hostApplication`, with their repeat),
and the muted share. It is sent when it changes and at an interval (1 s unless the subscription states one). It replaces
the `quietReservations` operation of the management service model, which is removed; `python3 -m ocudu_e3 sensing-tasks`
prints it.

## Function data: cells, array, bounds

`ISAC-RanFunctionData` lists the products with their element type, default and smallest interval, largest tensor,
whether they may travel by reference and the bounds of their parameters; the tasks with the quietness levels that the
RAN enforces; and per cell `ISAC-CellContext`: PCI, centre of the uplink carrier, bandwidth, subcarrier spacing,
resource blocks, the minimum lead and the budget of the tasks, and the antenna array.

### The antenna array

`ISAC-Array` describes the receive ports of a cell: a layout (`unknown`, `uniformLinear`, `uniformPlanar`, `arbitrary`),
the element spacing in wavelengths for a uniform layout, and per port a position in metres (absent when unknown), a
polarisation and a calibration state, each of which has the value `unknown`.

OCUDU fills it from what its configuration states and from nothing else:

| Configuration                                                  | Array description                                                                                                                                                       |
| -------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `expert_phy.doa_enabled: false` (default)                      | layout `unknown`; every port without a position, polarisation `unknown`, calibration `unknown`. The function then serves no `angleSpectrum` and no `azimuthDeg`         |
| `doa_enabled: true`, `doa_antenna_distance_over_wavelength: d` | layout `uniformLinear`, spacing _d_; port _i_ at _x = i · d · λ_ on the array axis when the carrier is known                                                            |
| and `doa_cross_polarized: true`                                | ports _2i_ and _2i + 1_ share element _i_; polarisations `orthogonalFirst` and `orthogonalSecond` (the configuration says that they are orthogonal, not which is which) |

The calibration of every port is `unknown`: the RU interface of this tree states neither a phase alignment nor an
absolute gain. A deployment that calibrates its array has no key to say so yet; adding one is the natural next step. The
array is in the function data of the service model that uses it, not in `cellInfo` of the management model: RAN context
belongs to the service model that needs it.

## The Spectrum service model (RAN function 1)

With `e3ap_sctp.spectrum_sm: true` the agent also serves the Spectrum service model of the OpenAirInterface dApp
framework (E3SM-SPEC version 1, by **Northeastern University**), so that a dApp written for it runs against OCUDU. The
grammar is vendored unchanged from the specification in libe3 (`schemas/e3/interop/libe3/e3sm-spectrum-v1.asn1`). The
function (`spectrum_function.cpp`) is an adapter over what E3SM-ISAC is served from:

| Spectrum service model                                                 | Served from                                                                                                                                                                                        |
| ---------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Spectrum-RanFunctionData`: name `spectrum_sm`, version 1, description | constants; telemetry 1 to 5, controls 1 and 2                                                                                                                                                      |
| Sensing indication and the sensing ring `/e3_l2_sensing`               | the `expectedUse` plan of each uplink grid publication: rectangles of symbols and resource blocks in which nothing is planned become sensing ranges, written to the ring in the layout of clause 6 |
| Cell configuration indication, once a second                           | the DU configuration: carrier resource blocks, offset to carrier, numerology, point A, slots per frame, TDD pattern, PCI                                                                           |
| Control 1, PRB block                                                   | a quiet window through the task executor of E3SM-ISAC; `validityPeriod` in milliseconds becomes `validitySlots`                                                                                    |
| Control 2, sensing policy                                              | a sensing schedule, when the masks keep whole slots in one run per frame                                                                                                                           |
| Answer to a control                                                    | `Spectrum-ApplyOutcomeData`: installation time, time and frame/slot of the first slot on the air                                                                                                   |

Tested with a dApp built on the unmodified libe3 0.6.0 and on the proposed shared-grammar series
(`tests/interop/libe3/libe3_spectrum_dapp.cpp`, ctest `dapp_e3ap_libe3.spectrum_sm`), and with the Python client
(`dapp_e3ap_python.spectrum_sm`); the octets of the service model are written and read with asn1tools from the grammar
of the specification.

Differences from the reference RAN, which an operator and a dApp author need to know:

- A block mutes **new uplink data only**: not the downlink, not retransmissions, uplink control or sounding. The
  reference RAN blocks every channel in both directions.
- A block is bounded by the **budget** of the cell and refused over it (`resourceExhausted`). The reference RAN accepts
  any list.
- `validityPeriod` is **honoured**. The reference RAN decodes it and does not use it.
- A block is not dropped when its dApp disconnects or the service stops; it ends with its validity or when it is
  cleared.
- The sensing policy keeps **whole slots**; a mask of single symbols, or two runs of slots in a frame, are refused.
- The octets of the service model are **APER**. The framework writes them in the encoding of the session, so a Protobuf
  session of that dApp is not served.
- The sensing ring is the **one named POSIX shared memory object** that this RAN creates (`/e3_l2_sensing`, mode 0644,
  530 kB). It is an exception to the rule that E3 lends memory as sealed descriptors over the data channel only, made
  for compatibility: the indication of the model carries `shmName` and `shmWriteIdx`, and a dApp of the framework opens
  that name with `shm_open` and reads the layout of clause 6. It exists only with `spectrum_sm: true`, it holds no I/Q,
  only the sensing ranges of each slot, and any user of the host can read it. Two RAN processes on one host cannot both
  serve it. Function 1 uses no region of the data channel: its indications are small and in band, and a subscription by
  reference to it is served in band.
- A **Protobuf session is refused** by the function, for subscriptions and controls (`unsupportedRanFunction`): the
  agent tells a function the encoding of its peer (`e3_peer::encoding`).
- PRB indices are counted from the lowest resource block of the carrier.

The NVIDIA L1-KPM compatibility function (RAN function 2) is **not implemented and not planned**: the proposal to NVIDIA
is to align L1-KPM and cuSense with the shared model instead. [nvidia_l1kpm_alignment.md](nvidia_l1kpm_alignment.md)
maps every telemetry identifier of L1-KPM (1 to 79 and 1000) to the OCUDU functions, with the gaps and the asks.

## Mapping tables

### OAI Spectrum service model (function 1) to E3SM-ISAC

| Spectrum field                                                                                               | E3SM-ISAC                                                              | Note                                                                                                                                                      |
| ------------------------------------------------------------------------------------------------------------ | ---------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Spectrum-RanFunctionData.name`, `version`, `description`                                                    | `E3-RanFunctionDefinition.ranFunctionName`, `ranFunctionVersion`       | E3AP states them for every function                                                                                                                       |
| `SensingIndication.timestamp`                                                                                | `ISAC-ProductHeader.monotonicNs`                                       | same clock, same caveat: host only                                                                                                                        |
| `SensingIndication.sfn`, `slot`                                                                              | `E3-IndicationMessage.radioTime`                                       | plus hyper frame, slots per frame, UTC, cell                                                                                                              |
| `SensingIndication.beam`                                                                                     | —                                                                      | **no field**: E3SM-ISAC has no beam index; a beam axis of the tensor, or a field of the header, is an open point                                          |
| `SensingIndication.shmName`, `shmWriteIdx`                                                                   | `E3-IndicationMessage.byReference` (`E3-TensorDescriptor`)             | generic descriptor with a generation, so a reader detects an overwrite                                                                                    |
| `SensingIndication.nRanges`; ring `start_symbol`, `num_symbols`, `rb_start`, `rb_size`                       | `ISAC-GridProduct.expectedUse`                                         | the ranges are the rectangles where the plan says `plannedEmpty` or `reservedQuiet`; the plan also says what the other resources carry                    |
| ring `seq`, `timestamp_ns`                                                                                   | `ISAC-ProductHeader.sourceSequence`, `monotonicNs`                     |                                                                                                                                                           |
| ring header `version`, `slot_count`, `slot_stride`, `max_ranges`, `range_size`                               | `E3-SharedRegion`                                                      | generic region description                                                                                                                                |
| `CellConfigIndication.timestamp`                                                                             | —                                                                      | the cell context is function data, sent once at setup                                                                                                     |
| `ulCarrierPRBs`, `ulSubcarrierSpacing`                                                                       | `ISAC-CellContext.nofResourceBlocks`, `subcarrierSpacingHz`            |                                                                                                                                                           |
| `ulOffsetToCarrier`, `ulArfcnPointA`                                                                         | `ISAC-CellContext.carrierFrequencyHz`, `bandwidthHz`                   | the centre and width in hertz instead of the NR raster terms; **point A and the offset themselves have no field**                                         |
| `slotsPerFrame`                                                                                              | `E3-RadioTime.slotsPerFrame`                                           |                                                                                                                                                           |
| `tddSlotPattern`                                                                                             | —                                                                      | **no field**: proposed addition to `ISAC-CellContext`                                                                                                     |
| `nrPci`                                                                                                      | `ISAC-CellContext.physicalCellId`                                      |                                                                                                                                                           |
| `PRBBlacklistControl.blacklistedPRBs`                                                                        | `ISAC-QuietWindow.prbRanges`                                           | ranges instead of a list; complete set, empty clears, as in the Spectrum model                                                                            |
| `PRBBlacklistControl.validityPeriod` (ms)                                                                    | `E3-DAppControlAction.validitySlots`                                   | slots, and a target slot besides                                                                                                                          |
| (the block applies to uplink and downlink, all symbols)                                                      | `ISAC-Quietness`                                                       | E3SM-ISAC states the level; `radioSilence` is the Spectrum behaviour; OCUDU enforces `noNewUplinkData` only                                               |
| `SensingPolicyControl.maskPerSlot`                                                                           | `ISAC-SensingSchedule`                                                 | **partly**: period, offset and duration in whole slots; a per-symbol mask has no counterpart                                                              |
| `SensingPolicyControl.deactivate`                                                                            | `ISAC-SensingSchedule.periodSlots` = 0, or the end of the validity     |                                                                                                                                                           |
| `SensingPolicyControl.validityPeriod`                                                                        | `validitySlots`                                                        |                                                                                                                                                           |
| `DAppReportData` (`timestamp`, `prbBlacklistReport.blacklistedPRBs`)                                         | `E3-DAppReport` with an `ISAC-DetectionList`                           | proposed: the dApp reports what it detected, not only which blocks it holds (see [The E2 path](#the-e2-path-design-note))                                 |
| `XAppControlData` (`prbBlockedControl`, `configControl`: `noiseFloorThreshold`, `averagingFrames`, `enable`) | —                                                                      | **not mapped**: xApp-to-dApp configuration is E2SM-DAPP and the dApp's own model; `thresholdDb` of `ISAC-ProductConfig` is the nearest RAN-side parameter |
| `ApplyOutcomeData.timestamp`, `installedTimestamp`                                                           | —                                                                      | wall-clock bookkeeping; not carried                                                                                                                       |
| `PRBBlockApplyOutcome.onAirTimestamp`, `sfn`, `slot`                                                         | `E3-ControlResponse.appliedTime` (`utc`, frame, slot)                  |                                                                                                                                                           |
| (limits 1 to 9 of the PRB block, prose)                                                                      | `ISAC-TaskBudget`, `ISAC-TaskDescriptor.quietness`, `ISAC-TaskOutcome` | stated on the wire: what the RAN enforces, the budget, why a task was refused                                                                             |

### NVIDIA cuSense rows (L1-KPM, function 2) to E3SM-ISAC

From the message examples that libe3 pins (`tests/fixtures/aerial/e3_message_examples.json`) and its interop notes. This
is the first, sensing-only table. **The complete and current mapping, per telemetry identifier and across functions 10,
12 and 17, is [nvidia_l1kpm_alignment.md](nvidia_l1kpm_alignment.md)**; where the two differ, that page is right. In
particular the `iq_samples` of L1-KPM are the post-FFT grid, which `iqGrid` covers: time-domain IQ is not an L1-KPM
stream.

| cuSense / L1-KPM field                                                                                                                                                                 | E3SM-ISAC                                                                            | Note                                                                                                                                                                                            |
| -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| stream descriptor `stream_id`, `description`, `status`                                                                                                                                 | `ISAC-ProductDescriptor.name`, `kind`; advertised or not                             |                                                                                                                                                                                                 |
| `data_type` (`array(int16)`, `array(complex64)`, `array(float32)`)                                                                                                                     | `ISAC-Tensor.elementType`, `ISAC-ProductDescriptor.elementType`                      |                                                                                                                                                                                                 |
| `delivery_method.transport_type` (`shared_memory` / `protocolData`)                                                                                                                    | `E3-SubscriptionRequest.deliveryMode`, `ISAC-ProductDescriptor.byReference`          | negotiated per subscription                                                                                                                                                                     |
| `shared_memory_info.memory_key`, `memory_size_bytes`, `num_rows`                                                                                                                       | `E3-SharedRegion`                                                                    |                                                                                                                                                                                                 |
| `timestamp`, `timestamp_tai`                                                                                                                                                           | `ISAC-ProductHeader.monotonicNs`, `E3-RadioTime.utc`                                 | **TAI has no field**; UTC of the slot is carried                                                                                                                                                |
| `sfn`, `slot`, `cell_id`                                                                                                                                                               | `E3-IndicationMessage.radioTime`                                                     |                                                                                                                                                                                                 |
| `n_bs_ants`, `n_rx_ant_srs`                                                                                                                                                            | `ISAC-GridProduct.nofReceivePorts`; size of the `receivePort` axis                   | and the array description, which L1-KPM does not have                                                                                                                                           |
| `iq_samples` {`shm_name`, `fh_buffer_index`, `fh_write_index`} (fronthaul IQ, int16)                                                                                                   | product `iqGrid` with `byReference`                                                  | frequency-domain grid; **time-domain fronthaul IQ has no product**                                                                                                                              |
| `h_estimates` {..., `hest_row_byte_offset`}, per UE `h_offset`, `h_size`, `n_subcarriers`, `n_dmrs_estimates`, `dmrs_symb_pos`, `n_layers`, `layer_offset`, `ue_grp_idx`               | product `channelFrequencyResponse` with `ISAC-Sounding.signal demodulationReference` | the grammar has the signal value; OCUDU does not serve DM-RS channels through this model (they are `pusch.dmrs_channel` of function 10). One record per UE instead of offsets into a shared row |
| `rb_start`, `rb_size`, `start_symbol_index`, `nr_of_symbols`                                                                                                                           | `ISAC-Resource`                                                                      |                                                                                                                                                                                                 |
| `rnti`                                                                                                                                                                                 | `ISAC-Sounding.ue`                                                                   |                                                                                                                                                                                                 |
| `sinr`, `noise_var`, `rsrp`, `rssi`                                                                                                                                                    | `ISAC-Sounding.noiseVariance`, `referencePowerDb`, `receivedPowerDb`                 | **SINR has no field** (derivable)                                                                                                                                                               |
| `timing_advance`, `srs_toa`                                                                                                                                                            | `ISAC-Sounding.measuredDelayNs`                                                      |                                                                                                                                                                                                 |
| `cfo_hz`                                                                                                                                                                               | `ISAC-Sounding.frequencyOffsetHz`                                                    |                                                                                                                                                                                                 |
| `mcs_index`, `mcs_table_index`, `qam_mod_order`, `target_code_rate`, `tb_size`, `pdu_len`, `tb_crc_fail`, `cb_errors`, `cb_count`, `harq_process_id`, `rv_index`, `new_data_indicator` | —                                                                                    | **not mapped**: link KPIs, not sensing. They belong to a KPM model (function 14) and to `pusch.*` of function 10                                                                                |
| `srs_iq_samples` {...}                                                                                                                                                                 | product `iqGrid` restricted to the SRS symbols                                       | not served separately by OCUDU                                                                                                                                                                  |
| `srs_hest` {...}, `srs_hest_offset`, `srs_hest_size`, `srs_hest_n_prb_grps`, `srs_prg_size`, `srs_n_valid_prg`, `srs_ant_ports`                                                        | product `channelFrequencyResponse`                                                   | per tone with `subcarrierStep` = comb; **a PRB-group granularity has no field** other than the step of the axis                                                                                 |
| `srs_rb_snr` {...}, `srs_wideband_snr`                                                                                                                                                 | —                                                                                    | **no product**: a per-resource-block SNR tensor would be a ninth product                                                                                                                        |
| `srs_cell_start_sym`, `srs_cell_n_srs_sym`                                                                                                                                             | `ISAC-Resource.firstSymbol`, `nofSymbols`                                            | OCUDU states the slot only: its Class-C publication does not carry the SRS symbols                                                                                                              |
| `srs_comb_size`, `srs_freq_position`                                                                                                                                                   | `ISAC-Resource.subcarrierStep`, `firstSubcarrier`                                    |                                                                                                                                                                                                 |
| `srs_signal_energy`, `srs_noise_energy`, `srs_sc_corr`                                                                                                                                 | `ISAC-Sounding.referencePowerDb`, `noiseVariance`; —                                 | the subcarrier correlation has no field                                                                                                                                                         |
| rows without a marker, no FP16 scale (libe3 interop note)                                                                                                                              | `E3-TensorDescriptor.generation`; `ISAC-Tensor.scale`                                | both are stated                                                                                                                                                                                 |
| (cuSense output: targets, range-Doppler maps)                                                                                                                                          | products `delayDopplerMap`, `detections`                                             | the RAN-side products; a dApp reports its own through `E3-DAppReport`                                                                                                                           |

## What is not implemented

| Item                                                                                     | State                                                                                                                                  |
| ---------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------- |
| Task 3, `soundingRequest` (SRS or CSI-RS sounding on request)                            | in the grammar; not served, not advertised. The scheduler has aperiodic SRS; a per-UE trigger through the mailbox is the missing piece |
| Quietness above `noNewUplinkData`                                                        | refused as `unsupported`                                                                                                               |
| Detections published by a dApp (`detectionSource application`)                           | in the grammar; not served                                                                                                             |
| Downlink sounding (`downlinkReference`), DM-RS channels                                  | signal values of the grammar; no product on OCUDU                                                                                      |
| Level calibration, port calibration, element positions other than a uniform linear array | carried as `unknown`                                                                                                                   |
| `timeAlignment` for products                                                             | refused                                                                                                                                |
| A product per beam, time-domain IQ, per-resource-block SNR                               | not in the grammar (see the mapping tables)                                                                                            |
| Sensing slots of `dapp.sensing_slots.portable_spectrum_only` following a schedule task   | the PHY keeps the configured schedule for _which grids it publishes_; the scheduler follows the task                                   |
| L1-KPM compatibility function (function 2)                                               | not planned; complete mapping in [nvidia_l1kpm_alignment.md](nvidia_l1kpm_alignment.md)                                                |
| The E2 path and a contribution to O-RAN WG3                                              | notes below                                                                                                                            |

## Validation

Two tests, registered in ctest, print their measured values on lines that start with `ISAC-BENCH`.

`isac_sensing_benchmark_test` (`tests/integrationtests/dapp/`) needs no radio. It writes a synthetic scene into uplink
resource grids, where the SRS estimator tests and the channel emulator place their channels, runs the producers of the
RAN on them (the SRS estimator of the PHY, the Class-C data router, the portable E3 targets, the store), and scores what
a dApp on SCTP receives from function 12. Waveform: 30 kHz, 52 resource blocks, four receive antennas half a wavelength
apart, SRS on every second subcarrier of the whole carrier, one sounding per frame. It resolves 53 ns in delay (bins of
32.55 ns), 6.25 Hz in Doppler within ±50 Hz, and about 26° in angle.

| Measured (20 trials × 16 soundings at 20 dB per resource element) | Direct path        | Reflection, −6 dB    | Reflection, −9 dB    | Bound in the test, and why                                                                                                       |
| ----------------------------------------------------------------- | ------------------ | -------------------- | -------------------- | -------------------------------------------------------------------------------------------------------------------------------- |
| Scene: delay, Doppler, angle                                      | 150 ns, 0 Hz, −15° | 360 ns, +18 Hz, +30° | 670 ns, −27 Hz, −40° | paths more than one resolution cell apart                                                                                        |
| Delay error per sounding, max                                     | 0.55 ns            | 0.78 ns              | 0.93 ns              | ¼ bin (8.1 ns) for the direct path, ½ bin for the weaker ones: interpolation error plus the −31 dB side lobes of the other paths |
| Delay error per map, max                                          | 0.16 ns            | 0.16 ns              | 0.21 ns              | as above                                                                                                                         |
| Doppler error, max                                                | 0.010 Hz           | 0.073 Hz             | 0.131 Hz             | ¼ bin (1.56 Hz)                                                                                                                  |
| Angle error per sounding, max                                     | 0.13°              | 0.25°                | 0.47°                | 5°: the paths leak into each other in delay only                                                                                 |
| Angle error per map, max                                          | 0.03°              | 0.05°                | 0.10°                | 3°: one path per delay-Doppler cell                                                                                              |
| Paths missed / spurious, 320 soundings and 20 maps                | 0 / 0              |                      |                      | 0 / 0                                                                                                                            |

Emitter detector, 300 slots per level, emitter on 4 of 52 resource blocks. The model is the statistic of the detector:
the mean power of 672 resource elements per block against the median block.

| Threshold | False alarm (model) | Detection at −10 dB (model) | Detection at −6 dB (model) |
| --------- | ------------------- | --------------------------- | -------------------------- |
| 0.25 dB   | 0.973 (0.965)       | 0.997 (0.999)               | 1.000 (1.000)              |
| 0.50 dB   | 0.063 (0.040)       | 0.710 (0.763)               | 1.000 (1.000)              |
| 0.75 dB   | 0.000 (0.000)       | 0.047 (0.072)               | 1.000 (1.000)              |
| 1.00 dB   | 0.000 (0.000)       | 0.000 (0.000)               | 0.850 (0.899)              |
| 1.50 dB   | 0.000 (0.000)       | 0.000 (0.000)               | 0.003 (0.002)              |

The test accepts 0.2 between a measured rate and the model: 300 trials estimate a probability to ±0.09 at worst, and the
median floor moves the steep part of the curve.

`scheduler_dapp_policy.a_quiet_window_costs_the_uplink_the_share_of_the_resource_blocks_that_it_mutes` measures the cost
in the scheduler test bench, one UE with a full uplink buffer, 400 slots:

| Quiet resource blocks of 52 | Muted  | Resource blocks lost | Uplink bytes lost |
| --------------------------- | ------ | -------------------- | ----------------- |
| 4                           | 7.7 %  | 6.9 %                | 7.3 %             |
| 8                           | 15.4 % | 13.8 %               | 13.3 %            |
| 13                          | 25.0 % | 22.8 %               | 22.2 %            |
| 26                          | 50.0 % | 47.9 %               | 47.9 %            |

The loss is slightly below the muted share because the grant never used every resource block of the carrier (49.9 of 52
per slot without a window).

The benchmark runs in the unit and scheduler test benches, not in a RUSim loopback: it is deterministic and needs
neither a radio nor a UE. A loopback run with the channel-emulator dApp as ground truth is the next step.

## Performance

Measured on the NVIDIA Grace host of the project (Neoverse-V2), Release build.

**Radio threads.** Function 12 adds no hook on a radio thread. What changed there:

| Path                                                                                                                                | Cost                                                                                                                                                                           |
| ----------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| The scheduler policy asks the slot control for quiet resource blocks, cell without any sensing actuation (`slot_control_benchmark`) | 1 ns per uplink slot decision (slot start alone 2.2 ns, with the question 3.2 ns): one relaxed load. The same holds again once every window and schedule of the cell has ended |
| The same with a quiet window of 16 resource blocks in force                                                                         | 10.1 ns per slot with the question (9.2 ns before the sensing state kept its history)                                                                                          |
| Submit, apply and poll one quiet-window actuation                                                                                   | 151 ns (110 ns before; the extra 41 ns are the history entry and the end of the state, computed once per applied actuation, not per slot). A slice allocation: 111 ns          |

Base `727b7c3b2b` against `wg2_loopback_fixes`, medians of 7 alternated runs of 200000 slots pinned to one core of the
Grace host, spread within 0.8 ns. | The uplink route copies a grid or an estimate into the store | only while a
subscription wants it, as before for `classc.*` |

Scheduler and DU-high benchmarks before (`77bd9747ad`) and after this work, median of the 50th percentile over 11
alternated runs pinned to four cores, nanoseconds, interquartile range in brackets. `off`: no E3 agent. `idle`: an agent
without a subscription. `all`: every seam armed and the slot snapshot read (function 17); function 12 arms none of them,
so this column shows only that the rest is unchanged.

| Benchmark                   | off, before          | off, after           | idle, before         | idle, after          | all, before          | all, after           |
| --------------------------- | -------------------- | -------------------- | -------------------- | -------------------- | -------------------- | -------------------- |
| TDD scheduling, 32 UEs      | 15776 [15712..15841] | 15680 [15584..15713] | 15808 [15649..15904] | 15712 [15648..15840] | 18592 [18528..18688] | 18720 [18593..18816] |
| SSB + SIB scheduling        | 512 [512..512]       | 512 [512..512]       | 512 [512..512]       | 512 [512..544]       | 736 [736..736]       | 736 [736..736]       |
| SSB + SIB + RACH scheduling | 1760 [1760..1760]    | 1792 [1760..1792]    | 1760 [1760..1760]    | 1792 [1760..1792]    | 2016 [1984..2016]    | 2016 [2016..2048]    |
| DU high, DL, 1 UE           | 71297 [71233..71425] | 71137 [70817..71265] | 71232 [71168..71328] | 71136 [71009..71201] | 71841 [71744..72000] | 71713 [71616..71904] |

Every pair is equal within one tick of the 32 ns clock of the host or within the spread between runs; the host was
shared (load average 11) during the series. These benchmarks run the scheduler without the dApp policy, so they show
that the mailbox and the scheduler proper did not slow down; the cost of the question that the dApp policy asks is the
micro-benchmark above. A subscription to function 12 costs the radio threads what a subscription to `classc.spectrum` or
`classc.srs_isac` cost before: the copy of the publication into the store, on the uplink route, measured in
`dapp_runtime_benchmark` and not changed by this work.

**E3 worker**, one record, single thread (`isac_product_benchmark`), microseconds:

| Product                                             | 20 MHz, 51 RBs, 4 ports | 100 MHz, 273 RBs, 4 ports |
| --------------------------------------------------- | ----------------------- | ------------------------- |
| `iqGrid` in band (133 KiB / 716 KiB)                | 183                     | 1000                      |
| `iqGrid` by reference                               | 6                       | 41                        |
| `powerSpectrum` per resource block / per subcarrier | 67 / 94                 | 372 / 489                 |
| `detections` of emitters                            | 63                      | 350                       |
| `channelFrequencyResponse`                          | 16                      | 74                        |
| `channelImpulseResponse` (512 / 2048 bins)          | 50                      | 223                       |
| `angleSpectrum`, 181 angles                         | 45                      | 63                        |
| `detections` of paths in one sounding               | 190                     | 328                       |
| `delayDopplerMap`, 16 soundings                     | 379                     | 1589                      |
| `detections` of paths in a delay-Doppler map        | 555                     | 1921                      |

The worker serves every dApp of the endpoint. A dApp that wants a wide grid at a high rate should take it by reference,
and one that wants maps should bound `nofDelayBins`.

## The E2 path: design note

Nothing of this is implemented.

- **Raw sensing input to the RIC** is E2SM-LLC REPORT style 1 (SRS and CSI copies,
  [../e2/e2sm_llc.md](../e2/e2sm_llc.md)). It should read the same store publications as function 12, so that the RIC
  and a dApp see the same estimate.
- **Sensing results to an xApp** travel as `E3-DAppReport` and E2SM-DAPP. The proposal is that a sensing dApp reports an
  `ISAC-DetectionList` (and, when it has one, an `ISAC-MapProduct`) as its report payload, under the E3 RAN function 12,
  so that an xApp reads the same record whether the RAN or a dApp made the detection. The E2 side needs no new hook on a
  radio thread: the report path of E2SM-DAPP exists.
- **Tasks from an xApp** would use the slot mailbox through the same executor (`isac_task_executor`) as functions 12 and
  1, which keeps one budget. E2SM-RC has no slot target; an E2SM-LLC or a future E2SM sensing control would carry one.

## Towards O-RAN WG3: next steps

1. Send this page and the module to Northeastern and NVIDIA with the mapping tables, and ask for the fields marked as
   open (beam, TDD pattern, point A, per-resource-block SNR, time-domain IQ, TAI) to be decided together.
2. Register RAN function 12 in the shared identifier table proposed to libe3 (it is listed there as reserved for ISAC),
   with the name `E3SM-ISAC` and an OID once OCUDU has an arc.
3. Extract the parts that are RAT-neutral and already agreed across the three stacks (the tensor description, the array
   description, the detection record, slot-targeted quiet windows with a stated quietness and budget) as the
   contribution to WG3, alongside the E2SM-LLC contribution (LLC-CONTRIB): as sensing products for E2SM-LLC REPORT, and
   as the seed of a sensing service model.

## Tests

| Test                                                                                                | What it shows                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| --------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `dapp_e3_isac_codec`                                                                                | every message round trips; vectors shared with Python; a 1.5 MB tensor; refusals                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `dapp_e3_isac_function`                                                                             | advertisement by source and array knowledge; grid, spectrum and emitters; channel products and paths; maps and moving paths; by-reference; filters; refusals; tasks: authority, a window at its target slot and through its validity, persistence and clearing, lead, budget, schedule; host reservations in the task state; the plan of the grids of a window read after the window ended: `reservedQuiet` on exactly its blocks and slots, a retransmission on a quiet block keeps its use; a scheduler with a grant lead above the configured air lead: the lead advertised, a target inside it refused, the window taken up that far ahead |
| `slot_mailbox_test`, `scheduler_dapp_policy`, `scheduler_dapp_quiet_window`                         | the actuation kinds; the scheduler grants no new PUSCH on quiet resource blocks in exactly the air slots of a window, on FDD and three TDD patterns, at the minimum lead; the window that a timed window replaced holds again from the slot after it; windows applied one per slot; what held in a past slot; the schedule override; the cost                                                                                                                                                                                                                                                                                                  |
| `dapp_e3ap_python.isac`                                                                             | asn1tools against asn1c; every product and the closed loop against the loopback agent, also renumbered                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         |
| `dapp_e3ap_python.spectrum_sm`, `dapp_e3ap_libe3.spectrum_sm`, `dapp_e3ap_libe3_shared.spectrum_sm` | the Spectrum service model with the Python client and with a libe3 dApp                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `dapp_e3_slot_control_e2e`                                                                          | `odu` with the dummy RU and a test UE: function 12 states the cell and no array it was not told; the power spectrum of the real receiver arrives with the plan of the scheduler; a quiet window of four resource blocks is applied at exactly its target slot, no uplink data is planned on them in the 120 uplink slots of the window (400 slots), they read `reservedQuiet` in every grid of the window and nothing else does, in or outside the window, and they are used again after it                                                                                                                                                    |
| `isac_sensing_benchmark`, `isac_product_benchmark`                                                  | accuracy and cost                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
