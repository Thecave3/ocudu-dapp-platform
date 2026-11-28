# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""The Spectrum service model of the OpenAirInterface dApp framework (Northeastern University, E3
RAN function 1) served by the OCUDU agent as a compatibility function over E3SM-ISAC.

The dApp side of the service model is not OCUDU's: its octets are written and read here with
asn1tools from the grammar of the specification (schemas/e3/interop/libe3/e3sm-spectrum-v1.asn1,
copied from libe3's docs/e3sm/spectrum), and the sensing ring is read from /dev/shm as clause 6 of
that specification lays it out.

Two dApps drive the same checks against ``e3ap_test_server --synthetic-ran 1 --spectrum-sm 1``:

- this package's client, with the function addressed by its number (``SpectrumCompatibilityTests``);
- a dApp built on the unmodified libe3 library (``--libe3-dapp <libe3_spectrum_dapp>``,
  ``Libe3SpectrumTests``), which carries the octets through libe3's own encoder, link layer and
  dApp API, as a dApp of the OpenAirInterface framework does.
"""

from __future__ import annotations

import argparse
import json
import mmap
import os
import struct
import subprocess
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import asn1tools  # noqa: E402

from e3_test_agent import TestAgent, sctp_available  # noqa: E402
from ocudu_e3 import E3AP_SUPPORTED_CAPABILITIES, E3Client, E3ProtocolError, RawIndication  # noqa: E402

SERVER = os.environ.get("OCUDU_E3AP_TEST_SERVER")
LIBE3_DAPP = os.environ.get("OCUDU_LIBE3_SPECTRUM_DAPP")
GRAMMAR = Path(__file__).resolve().parents[2] / "schemas" / "e3" / "interop" / "libe3" / "e3sm-spectrum-v1.asn1"
RING = Path("/dev/shm/e3_l2_sensing")
SPECTRUM = 1
ISAC = "E3SM-ISAC"

_codec = None


def codec():
    global _codec
    if _codec is None:
        # The service model is carried in aligned PER.
        _codec = asn1tools.compile_files([str(GRAMMAR)], "per")
    return _codec


def prb_block(prbs, validity_ms=None) -> bytes:
    control = {"blacklistedPRBs": list(prbs)}
    if validity_ms is not None:
        control["validityPeriod"] = validity_ms
    return codec().encode("Spectrum-DAppControlData", {"controlPayload": ("prbBlacklistControl", control)})


def sensing_policy(masks, deactivate=False) -> bytes:
    return codec().encode("Spectrum-DAppControlData",
                          {"controlPayload": ("sensingPolicyControl", {"maskPerSlot": list(masks), "deactivate": deactivate})})


def read_ring_slot(index: int) -> dict:
    """One slot of the sensing ring, as clause 6 of E3SM-SPEC lays it out."""
    with RING.open("rb") as handle, mmap.mmap(handle.fileno(), 0, prot=mmap.PROT_READ) as region:
        version, slot_count, stride, max_ranges, range_size = struct.unpack_from("<5I", region, 0)
        assert (version, slot_count, stride, max_ranges, range_size) == (1, 256, 2072, 128, 16), "ring header"
        offset = 64 + index * stride
        sfn, slot, beam, n_ranges, timestamp, seq, _pad = struct.unpack_from("<4HQ2I", region, offset)
        ranges = [struct.unpack_from("<4i", region, offset + 24 + 16 * i) for i in range(n_ranges)]
        return {"sfn": sfn, "slot": slot, "beam": beam, "timestamp": timestamp, "seq": seq, "ranges": ranges}


def check_cell_config(test, config: dict) -> None:
    test.assertEqual((config["ulCarrierPRBs"], config["ulOffsetToCarrier"], config["ulSubcarrierSpacing"]), (51, 0, 1))
    test.assertEqual((config["ulArfcnPointA"], config["slotsPerFrame"], config["nrPci"]), (640000, 20, 1))
    test.assertEqual(bytes(config["tddSlotPattern"]), b"DDDSUDDDSU")


def check_sensing(test, indication: dict, quiet=()) -> None:
    """The indication and its ring slot against the scene of the synthetic RAN: in slot 9 of a
    frame the scheduler plans uplink data on RBs 0..15, and on 16..31 in odd frames, in all 14
    symbols; an RB that a task keeps quiet is free."""
    test.assertEqual(bytes(indication["shmName"]), b"/e3_l2_sensing")
    test.assertEqual(indication["slot"], 9)
    test.assertEqual(indication.get("beam", 0), 0)
    entry = read_ring_slot(indication["shmWriteIdx"])
    if (entry["sfn"], entry["slot"]) != (indication["sfn"], indication["slot"]):
        return  # the RAN wrote the ring slot again: the dApp drops the indication, as the specification says
    test.assertEqual(len(entry["ranges"]), indication["nRanges"])
    free = [True] * 51
    for prb in range(51):
        scheduled = prb < 16 or (prb < 32 and indication["sfn"] % 2 == 1)
        free[prb] = (not scheduled) or prb in quiet
    expected = []
    prb = 0
    while prb < 51:
        if not free[prb]:
            prb += 1
            continue
        end = prb
        while end < 51 and free[end]:
            end += 1
        expected.append((0, 14, prb, end - prb))
        prb = end
    test.assertEqual(entry["ranges"], expected, f"frame {indication['sfn']}")


class _Base(unittest.TestCase):
    agent: TestAgent

    @classmethod
    def setUpClass(cls):
        if not sctp_available():
            raise unittest.SkipTest("this kernel cannot open an SCTP association over loopback")
        cls.agent = TestAgent(SERVER, extra_arguments=("--synthetic-ran", "1", "--spectrum-sm", "1"))
        cls.agent.start()

    @classmethod
    def tearDownClass(cls):
        cls.agent.cleanup()

    def observer(self) -> E3Client:
        """A dApp of this package that watches the sensing tasks of the cell through E3SM-ISAC."""
        client = E3Client("127.0.0.1", self.agent.port, dapp_name="observer", timeout=5.0,
                          capabilities=E3AP_SUPPORTED_CAPABILITIES)
        self.addCleanup(client.close)
        client.setup()
        client.subscribe(["sensingTasks"], ran_function=ISAC)
        return client

    def tasks(self, observer: E3Client, accept, seconds: float = 10.0):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            indication = observer.next_indication(timeout=0.5)
            if indication is not None and indication.stream == "sensingTasks" and accept(indication.record):
                return indication.record
        self.fail("the sensing tasks did not reach the expected state")


@unittest.skipUnless(SERVER, "set OCUDU_E3AP_TEST_SERVER or pass --server")
class SpectrumCompatibilityTests(_Base):
    def client(self, **kwargs) -> E3Client:
        kwargs.setdefault("capabilities", E3AP_SUPPORTED_CAPABILITIES)
        client = E3Client("127.0.0.1", self.agent.port, dapp_name="spectrum-dapp", timeout=5.0, **kwargs)
        self.addCleanup(client.close)
        client.setup()
        return client

    def indications(self, client: E3Client, count: int, kind: str):
        found = []
        deadline = time.monotonic() + 10.0
        while len(found) < count and time.monotonic() < deadline:
            indication = client.next_indication(timeout=0.5)
            if not isinstance(indication, RawIndication):
                continue
            name, body = codec().decode("Spectrum-Indication", indication.payload)
            if name == kind:
                found.append(body)
        self.assertEqual(len(found), count)
        return found

    def test_the_function_is_registered_as_the_service_model_specifies(self):
        for capabilities in (E3AP_SUPPORTED_CAPABILITIES, None):
            client = self.client(capabilities=capabilities)
            function = client.setup_result.ran_functions[SPECTRUM]
            self.assertEqual((function.telemetry_ids, function.control_ids), ([1, 2, 3, 4, 5], [1, 2]))
        # The RAN function data, read from the raw setup response of a peer of the shared grammar.
        self.assertEqual((function.service_model,), ("spectrum_sm",))

    def test_sensing_indications_reference_the_ring_and_the_cell_configuration_follows_once_a_second(self):
        client = self.client()
        client.subscribe([1, 2, 3, 4, 5], ran_function_id=SPECTRUM, controls=[1, 2])
        check_cell_config(self, self.indications(client, 1, "cellConfigIndication")[0])
        frames = set()
        for indication in self.indications(client, 6, "sensingIndication"):
            check_sensing(self, indication)
            frames.add(indication["sfn"] % 2)
        self.assertEqual(frames, {0, 1})
        # The second cell configuration comes about a second after the first.
        started = time.monotonic()
        self.indications(client, 1, "cellConfigIndication")
        self.assertLess(time.monotonic() - started, 2.0)

    def test_a_prb_block_becomes_a_quiet_window_for_its_validity_and_an_empty_list_clears_it(self):
        observer = self.observer()
        client = self.client()
        client.subscribe([1], ran_function_id=SPECTRUM, controls=[1, 2])
        # RBs 20..23, one of them twice, for 200 ms: 400 slots at 30 kHz.
        result = client.control(SPECTRUM, 1, prb_block([20, 21, 22, 23, 21], validity_ms=200), request_ack=True, timeout=10.0)
        name, outcome = codec().decode("Spectrum-ApplyOutcomeData", result.outcome)["applyOutcomePayload"]
        self.assertEqual(name, "prbBlockApplyOutcome")
        self.assertIn("installedTimestamp", outcome)
        self.assertGreaterEqual(outcome["onAirTimestamp"], outcome["installedTimestamp"])
        self.assertEqual((outcome["sfn"], outcome["slot"]), (result.applied_time.frame, result.applied_time.slot))
        state = self.tasks(observer, lambda record: record.quiet_windows)
        window = state.quiet_windows[0]
        self.assertEqual((window.origin, window.prb_ranges, window.duration_slots), ("e3Task", [(20, 4)], 400))
        self.assertEqual((window.start_frame, window.start_slot), (outcome["sfn"], outcome["slot"]))
        # The sensing ranges of the slots in the window include the blocked RBs in every frame.
        seen = 0
        for indication in self.indications(client, 12, "sensingIndication"):
            offset = (indication["sfn"] * 20 + indication["slot"] - (outcome["sfn"] * 20 + outcome["slot"])) % 20480
            if offset < 400:
                check_sensing(self, indication, quiet=(20, 21, 22, 23))
                seen += 1
        self.assertGreater(seen, 4)
        # A block without a validity stays; the empty list clears it.
        client.control(SPECTRUM, 1, prb_block([5, 6]), request_ack=True, timeout=10.0)
        state = self.tasks(observer, lambda record: record.quiet_windows and record.quiet_windows[0].prb_ranges == [(5, 2)])
        self.assertIsNone(state.quiet_windows[0].duration_slots)
        client.control(SPECTRUM, 1, prb_block([]), request_ack=True, timeout=10.0)
        self.tasks(observer, lambda record: not record.quiet_windows)

    def test_a_block_over_the_budget_and_a_policy_of_single_symbols_are_refused(self):
        client = self.client()
        with self.assertRaises(E3ProtocolError) as wide:
            client.control(SPECTRUM, 1, prb_block(range(0, 40)), request_ack=True, timeout=10.0)
        self.assertEqual(wide.exception.cause, "resourceExhausted")
        with self.assertRaises(E3ProtocolError) as symbols:
            client.control(SPECTRUM, 2, sensing_policy([0] * 19 + [0x00ff]), request_ack=True, timeout=10.0)
        self.assertEqual(symbols.exception.cause, "invalidRequest")
        self.assertIn("whole slots", symbols.exception.detail)
        with self.assertRaises(E3ProtocolError) as short:
            client.control(SPECTRUM, 2, sensing_policy([16383] * 10), request_ack=True, timeout=10.0)
        self.assertIn("20 slots", short.exception.detail)
        with self.assertRaises(E3ProtocolError):
            client.control(SPECTRUM, 2, prb_block([1]), request_ack=True, timeout=10.0)

    def test_a_sensing_policy_of_whole_slots_becomes_the_sensing_schedule(self):
        observer = self.observer()
        client = self.client()
        # Slot 9 of every frame kept free: one slot in 20 is 50 thousandths of the uplink.
        client.control(SPECTRUM, 2, sensing_policy([0] * 9 + [16383] + [0] * 10), request_ack=True, timeout=10.0)
        state = self.tasks(observer, lambda record: record.sensing_schedule is not None)
        self.assertEqual((state.sensing_schedule["periodSlots"], state.sensing_schedule["offsetSlots"],
                          state.sensing_schedule["durationSlots"], state.schedule_origin), (20, 9, 1, "e3Task"))
        self.assertEqual(state.muted_permille, 50)
        client.control(SPECTRUM, 2, sensing_policy([0], deactivate=True), request_ack=True, timeout=10.0)
        self.tasks(observer, lambda record: record.sensing_schedule is None)


@unittest.skipUnless(SERVER and LIBE3_DAPP, "needs --server and --libe3-dapp (a build with OCUDU_DAPP_LIBE3_INTEROP=ON)")
class Libe3SpectrumTests(_Base):
    """The same service model through a dApp built on the unmodified libe3."""

    def run_dapp(self, *arguments: str) -> dict:
        command = [LIBE3_DAPP, "--port", str(self.agent.port), *arguments]
        completed = subprocess.run(command, capture_output=True, text=True, timeout=60)
        lines = [line for line in completed.stdout.splitlines() if line.startswith("{")]
        self.assertTrue(lines, completed.stdout + completed.stderr)
        summary = json.loads(lines[-1])
        self.assertTrue(summary.get("ok"), completed.stdout + completed.stderr)
        return summary

    def test_a_libe3_dapp_runs_the_spectrum_session(self):
        observer = self.observer()
        # E3AP in APER. In a Protobuf session the dApps of the framework expect the octets of the service model in
        # Protobuf as well, which this RAN does not write.
        for encoding in ("asn1",):
            summary = self.run_dapp("--encoding", encoding, "--indications", "6",
                                    "--control-hex", prb_block([20, 21, 22, 23], validity_ms=100).hex(),
                                    "--clear-hex", prb_block([]).hex())
            self.assertEqual(summary["ran_function_data"]["telemetry"], [1, 2, 3, 4, 5])
            self.assertEqual(summary["ran_function_data"]["controls"], [1, 2])
            data = codec().decode("Spectrum-RanFunctionData", bytes.fromhex(summary["ran_function_data"]["hex"]))
            self.assertEqual((bytes(data["name"]), data["version"]), (b"spectrum_sm", 1))
            self.assertEqual(bytes(data["description"]),
                             b"Spectrum service model for sensing range indication, PRB block and sensing policy control")
            kinds = [codec().decode("Spectrum-Indication", bytes.fromhex(text)) for text in summary["indications"]]
            configs = [body for name, body in kinds if name == "cellConfigIndication"]
            sensing = [body for name, body in kinds if name == "sensingIndication"]
            self.assertTrue(configs and len(sensing) >= 4)
            check_cell_config(self, configs[0])
            for indication in sensing:
                self.assertEqual(bytes(indication["shmName"]), b"/e3_l2_sensing")
                self.assertEqual(indication["slot"], 9)
            # libe3 read one positive answer per control, each with the apply outcome of the service model.
            self.assertEqual(summary["control_response"], "positive")
            name, outcome = codec().decode("Spectrum-ApplyOutcomeData", bytes.fromhex(summary["control_outcome_hex"]))["applyOutcomePayload"]
            self.assertEqual(name, "prbBlockApplyOutcome")
            self.assertTrue(0 <= outcome["sfn"] <= 1023 and 0 <= outcome["slot"] <= 19)
            self.assertEqual(summary["clear_response"], "positive")
            self.assertEqual(summary["message_acks"], 0)
        # After the last clear nothing is quiet.
        self.tasks(observer, lambda record: not record.quiet_windows)

    def test_a_protobuf_session_is_refused(self):
        # The dApps of the framework read the octets of the service model in the encoding of their session. The RAN
        # writes them in APER only and says so instead of sending octets that the dApp would misread.
        command = [LIBE3_DAPP, "--port", str(self.agent.port), "--encoding", "protobuf", "--indications", "1"]
        completed = subprocess.run(command, capture_output=True, text=True, timeout=60)
        lines = [line for line in completed.stdout.splitlines() if line.startswith("{")]
        self.assertTrue(lines, completed.stdout + completed.stderr)
        summary = json.loads(lines[-1])
        if summary.get("skipped"):
            self.skipTest("this libe3 has no Protobuf encoding")
        self.assertFalse(summary.get("ok"), completed.stdout)
        self.assertFalse(summary.get("indications"), completed.stdout)

    def test_the_block_of_a_libe3_dapp_is_in_force_while_the_dapp_holds_it(self):
        observer = self.observer()
        self.run_dapp("--indications", "2", "--control-hex", prb_block([30, 31], validity_ms=2000).hex())
        state = self.tasks(observer, lambda record: record.quiet_windows)
        self.assertEqual((state.quiet_windows[0].prb_ranges, state.quiet_windows[0].duration_slots), ([(30, 2)], 4000))


def main() -> int:
    global SERVER, LIBE3_DAPP
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=SERVER)
    parser.add_argument("--libe3-dapp", default=LIBE3_DAPP)
    arguments, remaining = parser.parse_known_args()
    SERVER, LIBE3_DAPP = arguments.server, arguments.libe3_dapp
    if SERVER:
        SpectrumCompatibilityTests.__unittest_skip__ = False
        if LIBE3_DAPP:
            Libe3SpectrumTests.__unittest_skip__ = False
    program = unittest.main(argv=[sys.argv[0]] + remaining, exit=False, verbosity=2)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
