#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""Slot timing over E3 against a real DU: the scheduler of ``odu`` with the dummy RU and a test-mode UE.

A dApp (the Python E3 client) connects to the E3AP endpoint of the DU and

* checks that the DU serves E3SM-RC and E3SM-OCUDU-RAN-EVENTS (found by name) and grants radioTime;
* reads slot snapshots on the slot grid and the ``slice.allocation`` seam;
* sets the PRB quota of a slice at a target slot with a validity, and checks in the ``slice.allocation``
  stream that the scheduler applied it at exactly that slot and restored the configured limits at exactly
  the end of the validity;
* checks that a target closer than the minimum lead is refused with ``targetTimeMissed``;
* measures the latency from sending a control to the slot in which the scheduler applied it.

The measurements are printed as one JSON object and written to ``--report`` when given.
"""

import argparse
import json
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "python"))

from ocudu_e3 import (  # noqa: E402
    E3AP_SUPPORTED_CAPABILITIES,
    E3Client,
    E3Error,
    E3ProtocolError,
    PolicyMember,
    PolicyRatioGroup,
    Snssai,
    TimeAlignment,
    ran_events,
)

SLICE = Snssai(1, 1)
RAN_EVENTS = "E3SM-OCUDU-RAN-EVENTS"
CONFIGURED_MIN_RATIO = 10
CONFIGURED_MAX_RATIO = 40


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


# ctest reports a test that exits with this code as skipped (SKIP_RETURN_CODE).
SKIP_RETURN_CODE = 77


def sctp_available():
    """Whether the kernel opens SCTP sockets (the sctp module): the DU's E3 agent needs them."""
    try:
        socket.socket(socket.AF_INET, socket.SOCK_STREAM, socket.IPPROTO_SCTP).close()
        return True
    except OSError:
        return False


def free_sctp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM, socket.IPPROTO_SCTP) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def write_config(path, root, port, preflight_helper):
    quote = json.dumps
    path.write_text(
        f"""# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-License-Identifier: BSD-3-Clause-Clear

log:
  filename: {quote(str(root / "du.log"))}
  all_level: warning
test_mode:
  test_ue:
    rnti: 0x44
    ri: 1
    cqi: 15
    nof_ues: 1
    pusch_active: true
    pdsch_active: true
    auto_ack_indication_delay: 1
ru_dummy:
  time_scaling: 1
dapp:
  catalog_root: {quote(str(root))}
  native_preflight_helper: {quote(str(preflight_helper))}
  package_signature_mode: allow_unsigned
  minimum_trust_policy_epoch: 0
  local_e3:
    socket_path: {quote(str(root / "e3.sock"))}
    request_timeout_ms: 2000
  e3ap_sctp:
    bind_address: 127.0.0.1
    port: {port}
    rc_control: true
    rc_minimum_lead_slots: 2
    isac_tasks: true
    isac_default_interval_us: 0
cell_cfg:
  dl_arfcn: 637212
  band: 78
  channel_bandwidth_MHz: 20
  common_scs: 30
  slicing:
    - sst: {SLICE.sst}
      sd: {SLICE.sd}
      sched_cfg:
        min_prb_policy_ratio: {CONFIGURED_MIN_RATIO}
        max_prb_policy_ratio: {CONFIGURED_MAX_RATIO}
""",
        encoding="utf-8",
    )


def connect(port, process, timeout=30.0):
    deadline = time.monotonic() + timeout
    last = "the E3AP endpoint did not come up"
    while time.monotonic() < deadline:
        require(process.poll() is None, f"the DU exited during startup with status {process.returncode}")
        # The client connects when it is made: before the DU listens, that is what fails.
        client = None
        try:
            client = E3Client("127.0.0.1", port, dapp_name="e3-slot-control-e2e", capabilities=E3AP_SUPPORTED_CAPABILITIES, timeout=5.0)
            client.setup()
            return client
        except (E3Error, OSError) as error:
            last = str(error)
            if client is not None:
                client.close()
            time.sleep(0.2)
    raise RuntimeError(last)


def slice_records(client, until_slot_index=None, seconds=10.0):
    """slice.allocation records of the controlled slice, in order, up to and including a slot."""
    records = []
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        indication = client.next_indication(timeout=0.5)
        if indication is None or indication.stream != "slice.allocation":
            continue
        records.extend(record for record in indication.records if record["sNSSAI"] == SLICE)
        if records and (until_slot_index is None or records[-1].radio_time.slot_index >= until_slot_index):
            return records
    raise RuntimeError("the slice.allocation stream did not reach the slot")


def percentiles(samples):
    ordered = sorted(samples)
    pick = lambda fraction: ordered[min(len(ordered) - 1, int(fraction * len(ordered)))]  # noqa: E731
    return {
        "count": len(ordered),
        "min": ordered[0],
        "p50": pick(0.50),
        "p90": pick(0.90),
        "p99": pick(0.99),
        "max": ordered[-1],
        "mean": round(sum(ordered) / len(ordered), 1),
    }


def run(client, nof_latency_controls):
    report = {}
    setup = client.setup_result
    require(setup.granted("radioTime"), "the DU did not grant radioTime")
    require(setup.ran_function(RAN_EVENTS) is not None, "the DU does not serve E3SM-OCUDU-RAN-EVENTS")
    require(setup.ran_function("E3SM-RC") is not None, "the DU does not serve E3SM-RC although rc_control is on")
    cell = setup.ran_function("E3SM-RC").data["cells"][0]
    nof_prbs, minimum_lead = cell["nofPrbs"], cell["minimumLeadSlots"]
    require(minimum_lead == 2, f"unexpected minimum lead {minimum_lead}")
    report["cell"] = {"nofPrbs": nof_prbs, "minimumLeadSlots": minimum_lead}
    rbs = lambda ratio: ratio * nof_prbs // 100  # noqa: E731

    # Slot snapshots of the real scheduler, every 20 slots, with the per-UE state.
    snapshots = client.subscribe(
        ["slot.snapshot"], ran_function=RAN_EVENTS, time_alignment=TimeAlignment(every_n_slots=20, phase=3),
        subscription_data=ran_events.subscription_data(client.codec, snapshot_ues=True),
    )
    seen = []
    deadline = time.monotonic() + 10
    while len(seen) < 5 and time.monotonic() < deadline:
        indication = client.next_indication(timeout=1.0)
        if indication is not None and indication.stream == "slot.snapshot":
            seen.append(indication.records[0])
    require(len(seen) == 5, "slot snapshots did not arrive")
    for record in seen:
        require(record.radio_time.slot_index % 20 == 3, f"snapshot off the grid: {record.radio_time}")
        require(any(s["sNSSAI"] == SLICE for s in record["slices"]), "the configured slice is not in the snapshot")
        require(record["cellNofDlRbs"] == nof_prbs, "the snapshot and function 15 disagree on the cell size")
    indices = [record.radio_time.slot_index for record in seen]
    require(all(b - a == 20 for a, b in zip(indices, indices[1:])), f"snapshots are not 20 slots apart: {indices}")
    require(any(record.get("ues") for record in seen), "no snapshot holds the test-mode UE")
    report["snapshot"] = {"slices": len(seen[0]["slices"]), "ues": max(len(record.get("ues", [])) for record in seen)}
    client.unsubscribe(snapshots)

    # The slice.allocation seam, batched every 20 ms.
    client.subscribe(["slice.allocation"], ran_function=RAN_EVENTS, periodicity_us=20000)
    first = slice_records(client)[-1]
    plmn = first["plmnIdentity"]
    configured = (0, rbs(CONFIGURED_MIN_RATIO), rbs(CONFIGURED_MAX_RATIO))
    require((first["dedicatedRbs"], first["minRbs"], first["maxRbs"]) == configured, f"unexpected configured limits: {first.fields}")

    # A quota 200 ms ahead that holds for 100 slots.
    lead, validity = 400, 100
    target = first.radio_time.advanced(lead)
    quota = PolicyRatioGroup([PolicyMember(plmn, sst=SLICE.sst, sd=SLICE.sd)], min_ratio=20, max_ratio=60, dedicated_ratio=5)
    result = client.slice_prb_quota([quota], cell=0, target_time=target, validity_slots=validity)
    require(not result.applied_partially, "the quota was applied partially")
    require(result.applied_time.same_slot(target), f"applied at {result.applied_time}, target {target}")
    records = [first] + slice_records(client, target.slot_index + validity + 40)
    require(all(record.dropped == 0 for record in records), "slice.allocation records were dropped")
    indices = [record.radio_time.slot_index for record in records]
    require(indices == list(range(indices[0], indices[0] + len(indices))), "a slot is missing in the slice.allocation stream")
    applied = (rbs(5), rbs(20), rbs(60))
    for record in records:
        offset = record.radio_time.slot_index - target.slot_index
        limits = (record["dedicatedRbs"], record["minRbs"], record["maxRbs"])
        expected = applied if 0 <= offset < validity else configured
        require(limits == expected, f"slot {offset} from the target: limits {limits}, expected {expected}")
    report["targeted_quota"] = {"lead_slots": lead, "validity_slots": validity, "slots_checked": len(records)}

    # Closer than the minimum lead: refused, with the slot the scheduler was in.
    try:
        client.slice_prb_quota([quota], cell=0, target_time=minimum_lead - 1)
        raise RuntimeError("a target below the minimum lead was accepted")
    except E3ProtocolError as missed:
        require(missed.cause == "targetTimeMissed", f"unexpected cause {missed.cause}")
        require(missed.applied_time is not None, "the refusal does not state the slot seen")

    # Latency from sending a control to the start of the decision of the slot that applies it, and to the answer.
    to_applied_us, to_response_us, misses = [], [], 0
    for index in range(nof_latency_controls):
        group = PolicyRatioGroup([PolicyMember(plmn, sst=SLICE.sst, sd=SLICE.sd)], min_ratio=CONFIGURED_MIN_RATIO, max_ratio=30 + index % 2 * 10)
        sent_ns = time.time_ns()
        try:
            # The closest slot that a dApp may name.
            answer = client.slice_prb_quota([group], cell=0, target_time=minimum_lead)
        except E3ProtocolError as missed:
            require(missed.cause == "targetTimeMissed", f"unexpected refusal: {missed}")
            misses += 1
            continue
        received_ns = time.time_ns()
        to_applied_us.append((answer.applied_time.utc_ns - sent_ns) // 1000)
        to_response_us.append((received_ns - sent_ns) // 1000)
        # The indications of the stream are not needed here.
        while client.next_indication(timeout=0) is not None:
            pass
    require(len(to_applied_us) >= nof_latency_controls * 9 // 10, f"{misses} of {nof_latency_controls} controls missed their slot")
    report["latency"] = {
        "target": f"{minimum_lead} slots after arrival (the minimum lead)",
        "controls": nof_latency_controls,
        "missed": misses,
        "send_to_applied_slot_us": percentiles(to_applied_us),
        "send_to_response_us": percentiles(to_response_us),
    }
    # Leave the slice as configured.
    restore = PolicyRatioGroup([PolicyMember(plmn, sst=SLICE.sst, sd=SLICE.sd)], min_ratio=CONFIGURED_MIN_RATIO, max_ratio=CONFIGURED_MAX_RATIO)
    client.slice_prb_quota([restore], cell=0)
    return report


def run_isac(client):
    """E3SM-ISAC against the real receiver and scheduler: the uplink grid of the DU as a product, and a quiet window
    that the scheduler honours from exactly its target slot, seen in the plan that travels with the grids."""
    import numpy as np

    from ocudu_e3 import isac

    report = {}
    function = client.setup_result.ran_function("E3SM-ISAC")
    require(function is not None, "the DU does not serve E3SM-ISAC")
    require(function.control_ids == [isac.TASK_SENSING_SCHEDULE, isac.TASK_QUIET_WINDOW], "isac_tasks is on: both tasks")
    cell = function.data["cells"][0]
    require(cell["nofResourceBlocks"] == 51 and cell["subcarrierSpacingHz"] == 30000, f"cell context {cell}")
    # The configuration of the test states no array geometry, and the DU claims none.
    require(cell["array"]["layout"] == "unknown", "the DU invented an array geometry")
    report["cell"] = {key: cell[key] for key in ("carrierFrequencyHz", "bandwidthHz", "nofResourceBlocks", "minimumLeadSlots")}
    report["budget"] = cell["budget"]
    report["products"] = sorted(item["name"] for item in function.data["products"])

    subscription = client.subscribe(
        ["powerSpectrum", "sensingTasks"], ran_function="E3SM-ISAC",
        subscription_data=isac.subscription_data(client.codec, [
            isac.ProductConfig("powerSpectrum", frequency_resolution="resourceBlock", drop_policy="dropOldest"),
            isac.ProductConfig("sensingTasks", minimum_interval_us=100000)]))

    def next_spectrum(seconds=10.0):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            indication = client.next_indication(timeout=0.5)
            if indication is not None and indication.stream == "powerSpectrum":
                return indication
        raise AssertionError("no powerSpectrum product arrived from the DU")

    first = next_spectrum()
    require(first.radio_time is not None, "the product has no radio time")
    require(first.record.tensor.shape == (14, 51), f"spectrum shape {first.record.tensor.shape}")
    require(first.record.expected_use is not None, "the grid carries no plan of the scheduler")
    quiet_prbs = (10, 4)
    blocks = slice(quiet_prbs[0], quiet_prbs[0] + quiet_prbs[1])

    # Before the window the test UE, which transmits in every uplink slot, is planned on these resource blocks, and
    # no resource block of the cell is reserved quiet.
    data_before = 0
    for _ in range(20):
        use = next_spectrum().record.expected_use_array()
        data_before += int((use[:, blocks] == 2).any())
        require(not (use == isac.USE_RESERVED_QUIET).any(), "a resource block is planned reservedQuiet before any task")
    require(data_before > 0, "the test UE was never planned on the resource blocks before the window")

    lead, validity = 100, 400
    target = next_spectrum().radio_time.advanced(lead)
    result = client.quiet_window([quiet_prbs], cell=0, target_time=target, validity_slots=validity)
    require(result.result == "applied" and result.applied_time.same_slot(target),
            f"the window was applied at {result.applied_time}, not at the target {target}")

    inside = outside_after = violations = not_reserved = reserved_elsewhere = reserved_outside = 0
    window_seen = False
    deadline = time.monotonic() + 20.0
    while time.monotonic() < deadline and outside_after < 10:
        indication = client.next_indication(timeout=0.5)
        if indication is None:
            continue
        if indication.stream == "sensingTasks":
            for window in indication.record.quiet_windows:
                if window.origin == "e3Task" and window.prb_ranges == [quiet_prbs]:
                    require((window.start_frame, window.start_slot) == (target.frame, target.slot), "window start")
                    window_seen = True
            continue
        if indication.stream != "powerSpectrum":
            continue
        offset = indication.radio_time.slot_index - target.slot_index
        use = indication.record.expected_use_array()
        if 0 <= offset < validity:
            inside += 1
            # No uplink data is planned on a quiet resource block in the window. (A retransmission would be; the
            # test UE acknowledges every block, so there is none.)
            violations += int((use[:, blocks] == 2).any())
            # The plan of the receiver says that nothing was transmitted there; the RAN function adds, from the
            # sensing state of the scheduler, that the blocks were reserved: every element of the quiet blocks that
            # carries nothing reads reservedQuiet and none reads plannedEmpty, and no other block is reserved.
            not_reserved += int((use[:, blocks] == isac.USE_PLANNED_EMPTY).any()
                                or not (use[:, blocks] == isac.USE_RESERVED_QUIET).any())
            other = np.delete(use, np.arange(blocks.start, blocks.stop), axis=1)
            reserved_elsewhere += int((other == isac.USE_RESERVED_QUIET).any())
        else:
            reserved_outside += int((use == isac.USE_RESERVED_QUIET).any())
            if offset >= validity:
                outside_after += int((use[:, blocks] == 2).any())
    require(window_seen, "the sensing tasks product never listed the window")
    require(inside >= 20, f"only {inside} grids arrived from the slots of the window")
    require(violations == 0, f"uplink data was planned on quiet resource blocks in {violations} of {inside} slots of the window")
    require(outside_after > 0, "the resource blocks were not used again after the window")
    require(not_reserved == 0,
            f"the quiet resource blocks were not planned reservedQuiet in {not_reserved} of {inside} slots of the window")
    require(reserved_elsewhere == 0, f"other resource blocks were planned reservedQuiet in {reserved_elsewhere} slots")
    require(reserved_outside == 0, f"resource blocks were planned reservedQuiet in {reserved_outside} slots outside the window")
    report["quiet_window"] = {
        "prb_ranges": [list(quiet_prbs)], "target": str(target), "applied": str(result.applied_time),
        "validity_slots": validity, "muted_permille": result.muted_permille,
        "uplink_grids_in_window": inside, "grids_with_data_on_quiet_prbs": violations,
        "grids_without_reserved_quiet_on_quiet_prbs": not_reserved,
    }
    client.unsubscribe(subscription)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--odu", required=True)
    parser.add_argument("--preflight-helper", required=True)
    parser.add_argument("--latency-controls", type=int, default=200)
    parser.add_argument("--report")
    args = parser.parse_args()
    if not sctp_available():
        print("SKIPPED: this kernel cannot open SCTP sockets (load the sctp module); the DU's E3 agent needs them")
        return SKIP_RETURN_CODE

    with tempfile.TemporaryDirectory(prefix="ocudu-e3-slot-") as temporary:
        root = Path(temporary)
        port = free_sctp_port()
        write_config(root / "du.yml", root, port, Path(args.preflight_helper).resolve())
        process = subprocess.Popen(
            [str(Path(args.odu).resolve()), "-c", str(root / "du.yml")],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        try:
            client = connect(port, process)
            try:
                report = run(client, args.latency_controls)
                report["isac"] = run_isac(client)
            finally:
                client.close()
        except Exception:
            process.kill()
            output, _ = process.communicate()
            sys.stderr.write(output[-4000:])
            log = root / "du.log"
            if log.is_file():
                sys.stderr.write(log.read_text(errors="replace")[-4000:])
            raise
        process.stdin.write("q\n")
        process.stdin.flush()
        try:
            process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            raise RuntimeError("the DU did not stop")
    text = json.dumps(report, indent=2)
    print(text)
    if args.report:
        Path(args.report).write_text(text + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
