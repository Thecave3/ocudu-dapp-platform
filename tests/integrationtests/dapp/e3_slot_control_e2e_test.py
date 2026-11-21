#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-License-Identifier: BSD-3-Clause-Clear

"""Slot timing over E3 against a real DU: the scheduler of ``odu`` with the dummy RU and a test-mode UE.

A dApp (the Python E3 client) connects to the E3AP endpoint of the DU and

* checks that the DU serves RAN functions 15 (E3SM-RC) and 17 (E3SM-OCUDU-RAN-EVENTS) and grants radioTime;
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
    RAN_FUNCTION_RAN_EVENTS,
    RAN_FUNCTION_RC,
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
CONFIGURED_MIN_RATIO = 10
CONFIGURED_MAX_RATIO = 40


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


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
        client = E3Client("127.0.0.1", port, dapp_name="e3-slot-control-e2e", capabilities=E3AP_SUPPORTED_CAPABILITIES, timeout=5.0)
        try:
            client.setup()
            return client
        except (E3Error, OSError) as error:
            last = str(error)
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
    require(RAN_FUNCTION_RAN_EVENTS in setup.ran_functions, "the DU does not serve RAN function 17")
    require(RAN_FUNCTION_RC in setup.ran_functions, "the DU does not serve RAN function 15 although rc_control is on")
    cell = setup.ran_functions[RAN_FUNCTION_RC].data["cells"][0]
    nof_prbs, minimum_lead = cell["nofPrbs"], cell["minimumLeadSlots"]
    require(minimum_lead == 2, f"unexpected minimum lead {minimum_lead}")
    report["cell"] = {"nofPrbs": nof_prbs, "minimumLeadSlots": minimum_lead}
    rbs = lambda ratio: ratio * nof_prbs // 100  # noqa: E731

    # Slot snapshots of the real scheduler, every 20 slots, with the per-UE state.
    snapshots = client.subscribe(
        ["slot.snapshot"], ran_function_id=RAN_FUNCTION_RAN_EVENTS, time_alignment=TimeAlignment(every_n_slots=20, phase=3),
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
    client.subscribe(["slice.allocation"], ran_function_id=RAN_FUNCTION_RAN_EVENTS, periodicity_us=20000)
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--odu", required=True)
    parser.add_argument("--preflight-helper", required=True)
    parser.add_argument("--latency-controls", type=int, default=200)
    parser.add_argument("--report")
    args = parser.parse_args()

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
