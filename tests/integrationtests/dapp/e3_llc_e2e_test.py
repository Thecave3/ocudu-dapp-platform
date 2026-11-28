#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""E3SM-LLC against a real DU: the scheduler, MAC and RLC of ``odu`` with the dummy RU and a test-mode UE.

A dApp (the Python E3 client) connects to the E3AP endpoint of the DU and

* checks that the DU serves E3SM-LLC (found by name) with the E2SM-LLC function definition and no control;
* subscribes to the periodic lower layers measurements (DL RLC buffer status, DL HARQ statistics, slot time
  stamp) and checks that they arrive on the slot grid of the period, for the UE of the test mode, with a
  buffer and HARQ feedback;
* subscribes to the copies of CSI and checks that the reports of the UE arrive with their report
  configuration, their channel and their bits;
* measures the time from the start of the scheduler's decision of the slot of a report to its arrival.

The UE is that of the DU test mode: its downlink buffer, its HARQ feedback and its CSI are what the test
mode injects at the MAC, not a radio. The measurements are printed as one JSON object and written to
``--report`` when given.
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

from ocudu_e3 import E3AP_SUPPORTED_CAPABILITIES, E3Client, E3Error, E3ProtocolError, llc  # noqa: E402

TEST_RNTI = 0x44
PERIOD_MS = 10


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
    rnti: {TEST_RNTI:#x}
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
    llc: true
cell_cfg:
  dl_arfcn: 637212
  band: 78
  channel_bandwidth_MHz: 20
  common_scs: 30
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
            client = E3Client("127.0.0.1", port, dapp_name="e3-llc-e2e", capabilities=E3AP_SUPPORTED_CAPABILITIES, timeout=5.0)
            client.setup()
            return client
        except (E3Error, OSError) as error:
            last = str(error)
            if client is not None:
                client.close()
            time.sleep(0.2)
    raise RuntimeError(last)


def percentiles(samples):
    ordered = sorted(samples)
    pick = lambda fraction: ordered[min(len(ordered) - 1, int(fraction * len(ordered)))]  # noqa: E731
    return {"count": len(ordered), "min": ordered[0], "p50": pick(0.50), "p99": pick(0.99), "max": ordered[-1]}


def run(client, nof_reports):
    report = {}
    setup = client.setup_result
    require(setup.granted("radioTime"), "the DU did not grant radioTime")
    function = setup.ran_function(llc.SERVICE_MODEL_LLC)
    require(function is not None, "the DU does not serve E3SM-LLC")
    require(function.oid == llc.LLC_OID, f"unexpected object identifier {function.oid}")
    require(function.telemetry_ids == [1, 2] and function.control_ids == [], f"unexpected identifiers {function}")
    require(sorted(function.data["report_styles"]) == [1, 2], "the function definition does not list the REPORT styles")
    require(function.data["control_styles"] == {}, "the function definition lists a CONTROL style")
    report["function"] = {"id": function.ran_function_id, "version": function.version, "name": function.data["name"]}

    # What is not served is refused.
    try:
        llc.subscribe_measurements(client, measurements=("dl-pdcp-buffer-status",))
        raise RuntimeError("the DL PDCP buffer status was admitted")
    except E3ProtocolError as error:
        require(error.cause == "invalidRequest", f"unexpected cause {error.cause}")

    # Periodic measurements on the grid of the period.
    measurements = llc.subscribe_measurements(client, period_ms=PERIOD_MS)
    require(measurements.granted_periodicity_us == PERIOD_MS * 1000, f"granted {measurements.granted_periodicity_us} us")
    seen = []
    delays_us = []
    deadline = time.monotonic() + 30
    while len(seen) < nof_reports and time.monotonic() < deadline:
        indication = client.next_indication(timeout=1.0)
        if indication is None or indication.telemetry_id != llc.REPORT_STYLE_MEASUREMENTS:
            continue
        delays_us.append((time.time_ns() - indication.slot.utc_ns) // 1000)
        seen.append(indication)
    require(len(seen) == nof_reports, f"{len(seen)} of {nof_reports} measurement reports arrived")
    slots_per_period = PERIOD_MS * 2
    indices = [indication.radio_time.slot_index for indication in seen]
    require(all(index % slots_per_period == 0 for index in indices), f"reports off the grid: {indices[:8]}")
    require(all(b - a == slots_per_period for a, b in zip(indices, indices[1:])), f"reports are not one period apart: {indices[:8]}")
    require(all(b.sequence - a.sequence == 1 for a, b in zip(seen, seen[1:])), "an indication is missing")
    buffers = [buffer for indication in seen for buffer in indication.rlc_buffers]
    harq = [entry for indication in seen for entry in indication.harq_statistics]
    require(all(indication.time_stamps for indication in seen), "a report lacks its slot time stamp measurement")
    # radioTime is the slot that was measured, which is also the stamp of each RLC, PDCP and HARQ item. The slot time
    # stamp measurement is the slot when the message is built (O-RAN.WG3.TS.E2SM-LLC, Section 8.2.1.4.2): it may be
    # later than the measured slot when the cell is loaded, never earlier. A report without RLC, PDCP or HARQ item
    # carries only that stamp.
    for i in seen:
        per_frame = i.radio_time.slots_per_frame
        cycle = 1024 * per_frame
        measured = [item.slot for item in (*i.rlc_buffers, *i.pdcp_buffers, *i.harq_statistics)]
        require(
            all((i.radio_time.frame, i.radio_time.slot) == (s.sfn, s.slot) for s in measured),
            f"radioTime {i.radio_time.frame}.{i.radio_time.slot} and the slot of a measurement differ",
        )
        for stamp in i.time_stamps:
            lag = (stamp.sfn * per_frame + stamp.slot - i.radio_time.frame * per_frame - i.radio_time.slot) % cycle
            require(lag < cycle // 2, f"the slot time stamp {stamp.sfn}.{stamp.slot} precedes radioTime {i.radio_time.frame}.{i.radio_time.slot}")
    require(buffers, "no DL RLC buffer status was reported")
    require(all(buffer.ue.rnti == TEST_RNTI for buffer in buffers), "a buffer of another UE was reported")
    require(any(buffer.buffer_bytes > 0 for buffer in buffers), "the buffer of the test UE is empty in every report")
    require(harq, "no DL HARQ statistics were reported")
    require(all(entry.ue.rnti == TEST_RNTI and entry.codeword == 0 for entry in harq), "unexpected HARQ entry")
    require(sum(entry.ack for entry in harq) > 0, "no positive HARQ report was counted")
    require(all(entry.mu_ack == 0 and entry.mu_nack == 0 and entry.mu_dtx == 0 for entry in harq), "MU-MIMO counts are not zero")
    report["measurements"] = {
        "reports": len(seen),
        "period_slots": slots_per_period,
        "ue": {"gnb_cu_ue_f1ap_id": buffers[0].ue.gnb_cu_ue_f1ap_id, "rnti": buffers[0].ue.rnti},
        "lcids": sorted({buffer.lcid for buffer in buffers}),
        "buffer_bytes": {"min": min(b.buffer_bytes for b in buffers), "max": max(b.buffer_bytes for b in buffers)},
        "time_to_live": {"min": min(b.time_to_live for b in buffers), "max": max(b.time_to_live for b in buffers)},
        "harq": {"ack": sum(e.ack for e in harq), "nack": sum(e.nack for e in harq), "dtx": sum(e.dtx for e in harq)},
        "slot_decision_to_receipt_us": percentiles(delays_us),
    }
    client.unsubscribe(measurements)

    # Copies of the CSI reports of the UE.
    copies = llc.subscribe_csi_copy(client, condition_id=5)
    reports = []
    deadline = time.monotonic() + 30
    while len(reports) < 5 and time.monotonic() < deadline:
        indication = client.next_indication(timeout=1.0)
        if indication is None or indication.telemetry_id != llc.REPORT_STYLE_INFORMATION_COPY:
            continue
        require(indication.condition_id == 5, f"unexpected condition {indication.condition_id}")
        reports.extend(indication.csi_reports)
    require(len(reports) >= 5, f"{len(reports)} CSI copies arrived")
    require(all(r.ue.rnti == TEST_RNTI for r in reports), "a CSI report of another UE was copied")
    require(all(r.part1 for r in reports), "a CSI copy has no bits")
    report["csi"] = {
        "copies": len(reports),
        "channels": sorted({r.channel for r in reports}),
        "report_config_ids": sorted({r.report_config_id for r in reports}),
        "part1_bits": sorted({len(r.part1) for r in reports}),
        "first_part1": reports[0].part1,
        "with_part2": sum(1 for r in reports if r.part2 is not None),
    }
    client.unsubscribe(copies)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--odu", required=True)
    parser.add_argument("--preflight-helper", required=True)
    parser.add_argument("--reports", type=int, default=100)
    parser.add_argument("--report")
    args = parser.parse_args()
    if not sctp_available():
        print("SKIPPED: this kernel cannot open SCTP sockets (load the sctp module); the DU's E3 agent needs them")
        return SKIP_RETURN_CODE

    with tempfile.TemporaryDirectory(prefix="ocudu-e3-llc-") as temporary:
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
                report = run(client, args.reports)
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
