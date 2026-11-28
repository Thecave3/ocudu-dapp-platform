#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""The CONTROL services of E3SM-LLC against a real DU: the scheduler, MAC and RLC adapter of ``odu`` with the
dummy RU in real time and a test-mode UE whose DL traffic is that of a data radio bearer.

A dApp (the Python E3 client) connects to the E3AP endpoint of the DU, which gives dApps the authority
(``llc_control``), and

* checks that the DU advertises E3SM-LLC with the control identifiers 1 and 2 and both CONTROL styles;
* subscribes to the DL RLC buffer status of every slot and learns the UE and its data radio bearer from it;
* delegates the logical channel of the bearer (CONTROL style 1);
* drives the bearer with DL grants per slot built from the buffer status that it receives (CONTROL style 2),
  one control of several slots after the other, and reads the outcome of every slot;
* sends grants for a slot that has passed and checks that they are refused with ``targetTimeMissed``, the slot
  seen, cause 1 and a negative processing time margin;
* releases the channel and checks that the DU serves it again.

It reports the distribution of the time from the dApp sending a control to the start of the decision of the
first slot that applied it, and to the dApp holding the response, and the processing time margins that the
DU stated. The UE is that of the DU test mode: its DL data and its HARQ feedback are what the test mode
injects at the MAC, not a radio. The measurements are printed as one JSON object and written to ``--report``.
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

from ocudu_e3 import E3AP_SUPPORTED_CAPABILITIES, E3Client, E3Error, E3ProtocolError, TimeAlignment, llc  # noqa: E402

TEST_RNTI = 0x44
DRB_LCID = 4
BWP_RBS = 51
#: Slots between the slot of the last buffer status that the dApp holds and the first slot that it grants.
LEAD_SLOTS = 6
#: Slots that one control grants.
SLOTS_PER_CONTROL = 6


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
    pdsch_drb: true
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
    llc_control: true
    llc_minimum_lead_slots: 2
    llc_delegation_timeout_slots: 400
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
            client = E3Client("127.0.0.1", port, dapp_name="e3-llc-control-e2e", capabilities=E3AP_SUPPORTED_CAPABILITIES, timeout=5.0)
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
    if not ordered:
        return {"count": 0}
    pick = lambda fraction: ordered[min(len(ordered) - 1, int(fraction * len(ordered)))]  # noqa: E731
    return {
        "count": len(ordered),
        "min": ordered[0],
        "p50": pick(0.50),
        "p90": pick(0.90),
        "p99": pick(0.99),
        "max": ordered[-1],
    }


def latest_buffer(client, wait_s=1.0):
    """The newest buffer status of the bearer that the client holds: (indication, buffer), after draining what
    arrived meanwhile."""
    newest = None
    deadline = time.monotonic() + wait_s
    while True:
        indication = client.next_indication(timeout=0.0 if newest is not None else max(0.0, deadline - time.monotonic()))
        if indication is None:
            if newest is not None or time.monotonic() >= deadline:
                return newest
            continue
        if indication.telemetry_id != llc.REPORT_STYLE_MEASUREMENTS:
            continue
        for buffer in indication.rlc_buffers:
            if buffer.lcid == DRB_LCID:
                newest = (indication, buffer)


def find_dci(client, ue):
    """Finds the time domain resource and the form of the frequency domain resource field with which the DU
    executes a grant for the UE: the dApp does not see the PDSCH configuration of the UE over E3SM-LLC."""
    tried = []
    for dynamic in (False, True):
        for time_resource in (0, 1, 2):
            newest = latest_buffer(client)
            require(newest is not None, "no buffer status arrives")
            slot = newest[0].radio_time
            slots = [
                llc.SlotGrants(
                    slot.advanced(LEAD_SLOTS + offset),
                    [llc.Grant(1, ue, {DRB_LCID: 200}, llc.Dci11(llc.riv_bits(BWP_RBS, 30, 12, dynamic_switch=dynamic), time_resource, 10))],
                )
                for offset in range(10)
            ]
            try:
                outcome = llc.schedule(client, slots)
            except E3ProtocolError as error:
                tried.append((dynamic, time_resource, error.cause, error.detail))
                continue
            executed = sum(1 for slot_outcome in outcome.slots for grant in slot_outcome.grants if grant.executed)
            if executed:
                return dynamic, time_resource, executed
            tried.append((dynamic, time_resource, "none executed", ""))
    raise RuntimeError(f"no form of grant is executed for the UE: {tried}")


def run(client, nof_controls):
    report = {}
    setup = client.setup_result
    require(setup.granted("radioTime"), "the DU did not grant radioTime")
    function = setup.ran_function(llc.SERVICE_MODEL_LLC)
    require(function is not None, "the DU does not serve E3SM-LLC")
    require(function.control_ids == [1, 2], f"unexpected control identifiers {function.control_ids}")
    require(sorted(function.data["control_styles"]) == [1, 2], f"the function definition lists {function.data['control_styles']}")
    report["function"] = {"id": function.ran_function_id, "control_ids": function.control_ids, "control_styles": function.data["control_styles"]}

    # The buffer status of every slot: the UE and its bearer.
    subscription = llc.subscribe_measurements(
        client, measurements=("dl-rlc-buffer-status", "dl-harq-statistics"), time_alignment=TimeAlignment(every_n_slots=1)
    )
    # The bearer exists from the creation of the UE; the test mode fills it when it schedules the RRC Setup of the
    # UE, a few slots later. A subscription that the DU accepts before the cell runs (a PHY whose start takes
    # seconds) sees those slots, with an empty bearer.
    deadline = time.monotonic() + 20.0
    while True:
        newest = latest_buffer(client, wait_s=max(0.0, deadline - time.monotonic()))
        require(newest is not None, "no DL RLC buffer status of the data radio bearer arrives")
        if newest[1].buffer_bytes > 0:
            break
        require(time.monotonic() < deadline, "the bearer has no data")
    ue = newest[1].ue
    require(ue.rnti == TEST_RNTI, f"unexpected UE {ue}")
    report["ue"] = {"gnb_cu_ue_f1ap_id": ue.gnb_cu_ue_f1ap_id, "rnti": ue.rnti, "lcid": DRB_LCID}

    # A grant for a channel that is not delegated is not executed.
    slot = latest_buffer(client)[0].radio_time
    try:
        llc.schedule(client, [llc.SlotGrants(slot.advanced(LEAD_SLOTS), [llc.Grant(1, ue, {DRB_LCID: 100}, llc.Dci11(llc.riv_bits(BWP_RBS, 0, 10), 0, 5))])])
        raise RuntimeError("a grant for a channel that is not delegated was executed")
    except E3ProtocolError as error:
        require("not delegated" in (error.detail or ""), f"unexpected refusal: {error.cause} {error.detail}")

    # CONTROL style 1: the dApp takes the bearer from the next slot on.
    sent_ns = time.time_ns()
    delegated = llc.delegate_channels(client, ue, [DRB_LCID])
    require(delegated.applied_time is not None and delegated.applied_time.utc_ns is not None, "no appliedTime")
    report["delegation"] = {
        "applied": [delegated.applied_time.frame, delegated.applied_time.slot],
        "send_to_applied_us": (delegated.applied_time.utc_ns - sent_ns) // 1000,
        "received_to_applied_us": (delegated.applied_time.utc_ns - delegated.received_utc_ns) // 1000,
    }

    # What a grant for this UE looks like.
    dynamic, time_resource, _ = find_dci(client, ue)
    report["dci"] = {"format": "1_1", "resource_allocation": "dynamicSwitch" if dynamic else "type1", "time_resource": time_resource}

    # CONTROL style 2: one control of several slots after the other, from the buffer status of the moment.
    send_to_applied_us = []
    send_to_response_us = []
    margins_us = []
    grants = {"sent": 0, "fully": 0, "partly": 0, "not": 0}
    causes = {}
    granted_bytes = 0
    du_bytes_on_bearer = 0
    additional_allocations = 0
    failed_controls = 0
    for _ in range(nof_controls):
        newest = latest_buffer(client)
        require(newest is not None, "the buffer status stopped")
        indication, buffer = newest
        # The bytes that wait, spread over the slots of the control: 20 RBs at MCS 20 carry about 1.6 kB.
        per_slot = min(max(buffer.buffer_bytes // SLOTS_PER_CONTROL, 1), 1500)
        slots = [
            llc.SlotGrants(
                indication.radio_time.advanced(LEAD_SLOTS + offset),
                [llc.Grant(1, ue, {DRB_LCID: per_slot}, llc.Dci11(llc.riv_bits(BWP_RBS, 20, 20, dynamic_switch=dynamic), time_resource, 20))],
            )
            for offset in range(SLOTS_PER_CONTROL)
        ]
        grants["sent"] += len(slots)
        sent_ns = time.time_ns()
        try:
            outcome = llc.schedule(client, slots)
        except E3ProtocolError as error:
            # Every slot of the control was an UL slot, or the control came too late.
            failed_controls += 1
            outcome = getattr(error, "llc_outcome", None)
            require(outcome is not None, f"a refusal without outcome: {error.cause} {error.detail}")
        send_to_response_us.append((time.time_ns() - sent_ns) // 1000)
        if outcome.applied_time is not None and outcome.applied_time.utc_ns is not None and outcome.slots and any(
            grant.executed for slot_outcome in outcome.slots for grant in slot_outcome.grants
        ):
            send_to_applied_us.append((outcome.applied_time.utc_ns - sent_ns) // 1000)
        margins_us.append(round(outcome.processing_time_margin_s * 1e6))
        for slot_outcome in outcome.slots:
            for grant in slot_outcome.grants:
                if grant.fully_executed:
                    grants["fully"] += 1
                    granted_bytes += per_slot
                elif grant.executed:
                    grants["partly"] += 1
                    granted_bytes += sum(nof_bytes for nof_bytes, _ in grant.lc_outcomes.values())
                else:
                    grants["not"] += 1
                for _, cause in grant.lc_outcomes.values():
                    causes[llc.GRANT_CAUSES.get(cause, str(cause))] = causes.get(llc.GRANT_CAUSES.get(cause, str(cause)), 0) + 1
            for allocation in slot_outcome.additional:
                additional_allocations += 1
                if allocation.ue is not None and allocation.ue.gnb_cu_ue_f1ap_id == ue.gnb_cu_ue_f1ap_id and allocation.lcid == DRB_LCID:
                    du_bytes_on_bearer += allocation.nof_bytes
    require(grants["fully"] + grants["partly"] > grants["sent"] // 4, f"few grants were executed: {grants} {causes}")
    require(du_bytes_on_bearer == 0, f"the DU scheduled {du_bytes_on_bearer} bytes of the delegated bearer itself")
    # The host is shared and the dApp is a Python process: a control now and then misses its first slot, whose grant
    # is then answered with cause 1. Most do not.
    in_time = sum(1 for margin in margins_us if margin > 0)
    require(in_time * 10 >= len(margins_us) * 9, f"{len(margins_us) - in_time} of {len(margins_us)} controls came too late")
    report["grants"] = {
        "controls": nof_controls,
        "controls_without_an_executed_grant": failed_controls,
        "slots_per_control": SLOTS_PER_CONTROL,
        "lead_slots": LEAD_SLOTS,
        **grants,
        "causes": causes,
        "granted_bytes": granted_bytes,
        "additional_allocations": additional_allocations,
        "send_to_first_applied_slot_us": percentiles(send_to_applied_us),
        "send_to_response_us": percentiles(send_to_response_us),
        "processing_time_margin_us": percentiles(margins_us),
        "controls_in_time_for_their_first_slot": in_time,
    }

    # Grants for a slot that has passed.
    slot = latest_buffer(client)[0].radio_time
    try:
        llc.schedule(client, [llc.SlotGrants(slot.advanced(-2), [llc.Grant(1, ue, {DRB_LCID: 100}, llc.Dci11(llc.riv_bits(BWP_RBS, 20, 20, dynamic_switch=dynamic), time_resource, 20))])])
        raise RuntimeError("grants for a slot that has passed were executed")
    except E3ProtocolError as error:
        require(error.cause == "targetTimeMissed", f"unexpected cause {error.cause}: {error.detail}")
        require(error.applied_time is not None, "the refusal does not state the slot seen")
        late = error.llc_outcome
        require(late.processing_time_margin_s < 0, f"the margin of a late control is {late.processing_time_margin_s}")
        require(all(cause == 1 for grant in late.slots[0].grants for _, cause in grant.lc_outcomes.values()), "cause is not 'too late'")
        report["late_control"] = {"cause": error.cause, "margin_us": round(late.processing_time_margin_s * 1e6), "slot_seen": [error.applied_time.frame, error.applied_time.slot]}

    # The channel returns to the DU, which serves it again: its HARQ feedback goes on without grants.
    llc.release_channels(client, ue, [DRB_LCID])
    acks = 0
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and acks < 20:
        indication = client.next_indication(timeout=1.0)
        if indication is None or indication.telemetry_id != llc.REPORT_STYLE_MEASUREMENTS or time.monotonic() < deadline - 4.5:
            continue
        acks += sum(entry.ack for entry in indication.harq_statistics)
    require(acks >= 20, f"the DU does not serve the released bearer: {acks} positive HARQ reports")
    slot = latest_buffer(client)[0].radio_time
    try:
        llc.schedule(client, [llc.SlotGrants(slot.advanced(LEAD_SLOTS + offset), [llc.Grant(1, ue, {DRB_LCID: 100}, llc.Dci11(llc.riv_bits(BWP_RBS, 20, 20, dynamic_switch=dynamic), time_resource, 20))]) for offset in range(10)])
        raise RuntimeError("a grant for a released channel was executed")
    except E3ProtocolError as error:
        require("not delegated" in (error.detail or ""), f"unexpected refusal: {error.cause} {error.detail}")
    report["release"] = {"positive_harq_reports_after": acks}
    client.unsubscribe(subscription)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--odu", required=True)
    parser.add_argument("--preflight-helper", required=True)
    parser.add_argument("--controls", type=int, default=200)
    parser.add_argument("--report")
    args = parser.parse_args()
    if not sctp_available():
        print("SKIPPED: this kernel cannot open SCTP sockets (load the sctp module); the DU's E3 agent needs them")
        return SKIP_RETURN_CODE

    with tempfile.TemporaryDirectory(prefix="ocudu-e3-llc-control-") as temporary:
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
                report = run(client, args.controls)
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
