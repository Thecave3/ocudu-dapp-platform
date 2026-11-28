# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-ISAC (RAN function 12) in the Python client.

Offline: the octets that the agent's asn1c codec writes (pinned by
tests/unittests/dapp/e3_isac_codec_test.cpp through e3_isac_vectors.h) decode here with asn1tools,
and what this client writes for the same values is what the agent's codec writes.

Live (``--server <e3ap_test_server>``): against the loopback agent and the sensing scene of its
synthetic RAN (tests/unittests/dapp/fixtures/isac_test_source.h, isac_synthetic_scene), a dApp
reads every product, finds the emitter and the two paths of the scene where the scene puts them,
keeps the resource blocks of the emitter quiet from a target slot and sees, in the grids that
follow, that the RAN plans nothing on them from exactly that slot.
"""

from __future__ import annotations

import argparse
import contextlib
import io
import json
import os
import re
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import numpy as np  # noqa: E402

from e3_test_agent import TestAgent, sctp_available  # noqa: E402
from ocudu_e3 import E3AP_SUPPORTED_CAPABILITIES, E3Client, E3ProtocolError, cli, isac, load_codec  # noqa: E402
from ocudu_e3.schema import ISAC_PRODUCT_IDS  # noqa: E402

SERVER = os.environ.get("OCUDU_E3AP_TEST_SERVER")
ISAC = "E3SM-ISAC"
VECTORS = Path(__file__).resolve().parents[2] / "tests" / "unittests" / "dapp" / "e3_isac_vectors.h"

# The scene: carrier, emitter and paths of isac_synthetic_scene.
CARRIER_HZ = 3_619_200_000
EMITTER_PRBS = (20, 21, 22, 23)
DELAY_BIN_S = 1.0 / (512 * 60000.0)
PATHS = ((2.0 * DELAY_BIN_S, 0.0, 10.0), (20.4 * DELAY_BIN_S, 17.0, -40.0))
# Slots for which the quiet window of the command-line test stays: longer than the command takes to connect.
VALIDITY = 40000


def golden(name: str) -> bytes:
    """A hex vector of e3_isac_vectors.h."""
    text = VECTORS.read_text()
    match = re.search(r"inline const char\* " + name + r"\s*=((?:\s*\"[0-9a-f]*\")+);", text)
    if match is None:
        raise AssertionError(f"{name} is not in {VECTORS}")
    return bytes.fromhex("".join(re.findall(r'"([0-9a-f]*)"', match.group(1))))


def u64(value: int) -> bytes:
    return value.to_bytes(8, "big")


class IsacCodecTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.codec = load_codec()

    def test_function_data_decodes_and_reencodes_to_the_octets_of_the_agent(self):
        octets = golden("function_data_hex")
        data = isac.decode_function_data(self.codec, octets)
        self.assertEqual([item["name"] for item in data["products"]], ["iqGrid", "powerSpectrum", "delayDopplerMap"])
        self.assertEqual(data["products"][1]["hardFloorIntervalUs"], 1000)
        self.assertEqual([item["name"] for item in data["tasks"]], ["sensingSchedule", "quietWindow"])
        cell = data["cells"][0]
        self.assertEqual(cell["carrierFrequencyHz"], CARRIER_HZ)
        self.assertEqual(cell["array"]["layout"], "uniformLinear")
        self.assertNotIn("position", cell["array"]["ports"][0])
        self.assertAlmostEqual(cell["array"]["ports"][1]["position"]["x"], 0.0414)
        self.assertEqual(cell["array"]["ports"][1]["calibration"], "unknown")
        self.assertEqual(cell["budget"], {"windowSlots": 100, "maximumMutedPermille": 100, "maximumQuietPrbsPerSlot": 16})
        self.assertEqual(cell["minimumLeadSlots"], 2)
        # What asn1tools reads, it writes back as asn1c wrote it.
        raw = self.codec.decode("ISAC-RanFunctionData", octets)
        self.assertEqual(self.codec.encode("ISAC-RanFunctionData", raw), octets)

    def test_subscription_data_and_tasks_are_the_octets_that_the_agent_reads(self):
        configs = [
            isac.ProductConfig("powerSpectrum", cell=0, frequency_resolution="resourceBlock", minimum_interval_us=20000),
            isac.ProductConfig("detections", sample_every_n=2, drop_policy="dropOldest", ue_filter=(0x4601, 0x4602),
                               nof_delay_bins=64, nof_doppler_bins=16, nof_angle_bins=181, threshold_db=9.5,
                               detection_source="channelImpulseResponse"),
        ]
        self.assertEqual(isac.subscription_data(self.codec, configs), golden("subscription_data_hex"))
        self.assertEqual(isac.quiet_window_task(self.codec, [(10, 4), (40, 6)], cell=0), golden("quiet_window_task_hex"))
        self.assertEqual(isac.sensing_schedule_task(self.codec, 160, 7, 1), golden("sensing_schedule_task_hex"))
        result = isac.TaskResult.from_outcome(self.codec, golden("task_outcome_hex"))
        self.assertEqual((result.result, result.muted_prbs, result.muted_permille, result.budget_permille),
                         ("budgetExceeded", 10, 130, 100))
        self.assertEqual(isac.group_prbs([22, 20, 21, 30, 23, 23]), [(20, 4), (30, 1)])
        with self.assertRaises(ValueError):
            isac.product_id("noSuchProduct")

    def test_products_decode_field_by_field(self):
        indication = isac.decode_indication(self.codec, golden("iq_grid_hex"))
        self.assertEqual((indication.stream, indication.telemetry_id, indication.cell_id), ("iqGrid", 1, 0))
        grid = indication.record
        self.assertEqual(grid.header.source_sequence, 0x0102030405060708)
        self.assertEqual(grid.header.dropped, 3)
        self.assertEqual(grid.header.carrier_frequency_hz, CARRIER_HZ)
        self.assertEqual(grid.header.resource["nofSubcarriers"], 4)
        self.assertEqual(grid.header.calibration, "uncalibrated")
        self.assertEqual(grid.tensor.shape, (1, 2, 4))
        self.assertEqual(grid.tensor.unit, "amplitude")
        self.assertEqual(list(grid.tensor.axis("subcarrier").coordinates()), [-45000.0, -15000.0, 15000.0, 45000.0])
        # The octets are 1, 8, 15, ...; the scale of 0.5 applies.
        raw = np.frombuffer(bytes((i * 7 + 1) & 0xFF for i in range(64)), dtype="<c8").reshape(1, 2, 4)
        np.testing.assert_array_equal(grid.tensor.array(), raw * 0.5)
        self.assertEqual(list(grid.expected_use_array().ravel()), [isac.USE_PLANNED_EMPTY, isac.USE_RESERVED_QUIET])
        self.assertTrue(grid.expected_use_complete)

        detections = isac.decode_indication(self.codec, golden("detections_hex")).record
        self.assertEqual((detections.source, detections.threshold_db), ("channelImpulseResponse", 10.0))
        target, emitter = detections.detections
        self.assertEqual(detections.targets, [target])
        self.assertEqual(detections.emitters, [emitter])
        self.assertEqual((target.delay_ns, target.range_m, target.doppler_hz, target.velocity_mps, target.azimuth_deg),
                         (260.5, 78.1, -120.0, -9.94, 20.0))
        self.assertEqual((target.power_db, target.snr_db, target.confidence, target.ue), (-3.0, 21.5, 99, 0x4601))
        self.assertEqual((emitter.frequency_offset_hz, emitter.occupied_bandwidth_hz, emitter.power_db), (1.8e6, 720000.0, -41.25))
        self.assertIsNone(emitter.delay_ns)

    def test_a_tensor_of_complex_bfloat16_reads_as_complex64(self):
        values = np.array([1.5 - 0.5j, 2.0 + 3.0j], dtype=np.complex64)
        halves = (values.view("<f4").view("<u4") >> 16).astype("<u2").tobytes()
        tensor = isac.Tensor("complexBf16", [isac.Axis("subcarrier", 2, 0.0, 30000.0)], "amplitude", None, halves)
        np.testing.assert_array_equal(tensor.array(), values)
        with self.assertRaises(ValueError):
            isac.Tensor("fp32", [isac.Axis("delay", 3)], data=b"\x00" * 8).array()


@unittest.skipUnless(SERVER, "set OCUDU_E3AP_TEST_SERVER or pass --server")
class LiveIsacTests(unittest.TestCase):
    """Against e3ap_test_server --synthetic-ran 1."""

    agent: TestAgent
    function_ids = (10, 11, 15, 17, 12)

    @classmethod
    def setUpClass(cls):
        if not sctp_available():
            raise unittest.SkipTest("this kernel cannot open an SCTP association over loopback")
        cls.agent = TestAgent(
            SERVER, extra_arguments=("--synthetic-ran", "1", "--ran-function-ids", ",".join(str(i) for i in cls.function_ids))
        )
        cls.agent.start()

    @classmethod
    def tearDownClass(cls):
        cls.agent.cleanup()

    def client(self, **kwargs) -> E3Client:
        kwargs.setdefault("dapp_name", "python-isac")
        kwargs.setdefault("timeout", 5.0)
        kwargs.setdefault("capabilities", E3AP_SUPPORTED_CAPABILITIES)
        client = E3Client("127.0.0.1", self.agent.port, **kwargs)
        self.addCleanup(client.close)
        client.setup()
        return client

    def next(self, client: E3Client, stream: str, seconds: float = 10.0):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            indication = client.next_indication(timeout=0.5)
            if indication is not None and indication.stream == stream:
                return indication
        self.fail(f"no {stream} product arrived")

    def test_the_function_is_found_by_name_and_describes_its_cell_and_array(self):
        client = self.client()
        function = client.ran_function(ISAC)
        self.assertEqual(function.ran_function_id, self.function_ids[4])
        self.assertEqual((function.name, function.version), (ISAC, "1.0.0"))
        self.assertEqual(function.telemetry_ids, sorted(ISAC_PRODUCT_IDS.values()))
        self.assertEqual(function.control_ids, [isac.TASK_SENSING_SCHEDULE, isac.TASK_QUIET_WINDOW])
        self.assertEqual({item["name"]: item["telemetryId"] for item in function.data["products"]}, ISAC_PRODUCT_IDS)
        cell = function.data["cells"][0]
        self.assertEqual((cell["carrierFrequencyHz"], cell["nofResourceBlocks"], cell["subcarrierSpacingHz"]),
                         (CARRIER_HZ, 51, 30000))
        self.assertEqual(cell["array"]["layout"], "uniformLinear")
        self.assertEqual(len(cell["array"]["ports"]), 4)
        self.assertAlmostEqual(cell["array"]["ports"][1]["position"]["x"], 0.5 * 299792458.0 / CARRIER_HZ)
        self.assertEqual({port["calibration"] for port in cell["array"]["ports"]}, {"unknown"})
        self.assertEqual(cell["minimumLeadSlots"], 10)
        self.assertEqual(cell["budget"]["maximumMutedPermille"], 100)

    def test_grid_products_show_the_emitter_where_the_scheduler_planned_nothing(self):
        client = self.client()
        client.subscribe(
            ["iqGrid", "powerSpectrum", "detections"], ran_function=ISAC,
            subscription_data=isac.subscription_data(client.codec, [
                isac.ProductConfig("powerSpectrum", frequency_resolution="resourceBlock")]))
        grid = self.next(client, "iqGrid")
        self.assertEqual(grid.radio_time.slot, 9)
        self.assertEqual(grid.radio_time.slots_per_frame, 20)
        samples = grid.record.tensor.array()
        self.assertEqual(samples.shape, (2, 14, 612))
        self.assertEqual(grid.record.header.carrier_frequency_hz, CARRIER_HZ)
        use = grid.record.expected_use_array()
        self.assertEqual(use.shape, (14, 51))

        seen = False
        for _ in range(8):
            power = self.next(client, "powerSpectrum")
            values = power.record.tensor.array()
            self.assertEqual(values.shape, (14, 51))
            offsets = power.record.tensor.axis("resourceBlock").coordinates()
            self.assertAlmostEqual(offsets[0], (-25.5 + 0.5) * 360000.0 - 0.0, delta=180001.0)
            use = power.record.expected_use_array()
            mean = values.mean(axis=0)
            # Noise 1e-4 where nothing is planned, the emitter 20 dB above it.
            self.assertAlmostEqual(float(mean[45]), 1e-4, delta=3e-5)
            if use[0, 20] == isac.USE_PLANNED_EMPTY:
                self.assertAlmostEqual(float(mean[21]), 0.0101, delta=0.002)
                seen = True
        self.assertTrue(seen)
        # The detector of the RAN reports the emitter in the frames in which its resource blocks are planned empty.
        emitters = []
        for _ in range(8):
            detections = self.next(client, "detections")
            self.assertEqual(detections.record.source, "powerSpectrum")
            emitters.extend(detections.record.emitters)
        self.assertGreaterEqual(len(emitters), 2)
        for emitter in emitters:
            self.assertAlmostEqual(emitter.frequency_offset_hz, (22.0 - 25.5) * 360000.0)
            self.assertAlmostEqual(emitter.occupied_bandwidth_hz, 4 * 360000.0)
            self.assertAlmostEqual(emitter.snr_db, 20.0, delta=1.5)

    def test_channel_products_locate_the_two_paths_in_delay_doppler_and_angle(self):
        client = self.client()
        client.subscribe(
            ["channelFrequencyResponse", "channelImpulseResponse", "angleSpectrum", "delayDopplerMap", "detections"],
            ran_function=ISAC,
            subscription_data=isac.subscription_data(client.codec, [
                isac.ProductConfig("delayDopplerMap", nof_doppler_bins=16, nof_delay_bins=64),
                isac.ProductConfig("detections", detection_source="delayDopplerMap", nof_doppler_bins=16,
                                   nof_delay_bins=64, threshold_db=25.0)]))
        response = self.next(client, "channelFrequencyResponse")
        self.assertEqual(response.record.sounding.ue, 0x4601)
        self.assertEqual(response.record.tensor.shape, (4, 1, 306))
        self.assertEqual(response.radio_time.slot, 19)
        taps = self.next(client, "channelImpulseResponse").record.tensor
        self.assertEqual(taps.shape, (4, 1, 512))
        self.assertAlmostEqual(taps.axis("delay").step, DELAY_BIN_S)
        profile = (np.abs(taps.array()) ** 2).sum(axis=(0, 1))
        self.assertEqual(int(profile.argmax()), 2)
        angles = self.next(client, "angleSpectrum").record.tensor
        self.assertAlmostEqual(float(angles.axis("angle").coordinates()[int(angles.array().argmax())]), 10.0, delta=4.0)

        # Sixteen soundings 10 ms apart make a map; the synthetic cell needs 160 ms for them.
        product = self.next(client, "delayDopplerMap", seconds=20.0)
        self.assertEqual(product.record.nof_observations, 16)
        self.assertAlmostEqual(product.record.observation_interval, 0.01)
        values = product.record.tensor.array()
        self.assertEqual(values.shape, (16, 64))
        doppler, delay = np.unravel_index(int(values.argmax()), values.shape)
        self.assertEqual(float(product.record.tensor.axis("doppler").coordinates()[doppler]), 0.0)
        self.assertEqual(delay, 2)
        detections = self.next(client, "detections", seconds=20.0).record
        self.assertEqual(detections.source, "delayDopplerMap")
        self.assertEqual(len(detections.targets), 2)
        found = sorted(detections.targets, key=lambda item: item.delay_ns)
        for target, (delay_s, doppler_hz, azimuth) in zip(found, PATHS):
            self.assertAlmostEqual(target.delay_ns, delay_s * 1e9, delta=4.0)
            self.assertAlmostEqual(target.doppler_hz, doppler_hz, delta=1.0)
            self.assertAlmostEqual(target.azimuth_deg, azimuth, delta=2.0)
            self.assertEqual(target.ue, 0x4601)
        self.assertAlmostEqual(found[1].velocity_mps, 17.0 * 299792458.0 / CARRIER_HZ, delta=0.1)

    def test_a_grid_by_reference_is_read_from_the_shared_region(self):
        client = self.client()
        client.subscribe(["iqGrid"], ran_function=ISAC, by_reference=True, minimum_by_reference_bytes=4096)
        grid = self.next(client, "iqGrid")
        self.assertIsNotNone(grid.by_reference)
        self.assertEqual(grid.by_reference.byte_length, 2 * 14 * 612 * 8)
        self.assertEqual(grid.record.tensor.array().shape, (2, 14, 612))
        self.assertEqual(client.torn_reads, 0)

    def test_closed_loop_the_resource_blocks_of_the_emitter_are_quiet_from_the_target_slot(self):
        client = self.client()
        client.subscribe(["powerSpectrum", "detections", "sensingTasks"], ran_function=ISAC,
                         subscription_data=isac.subscription_data(client.codec, [
                             isac.ProductConfig("powerSpectrum", frequency_resolution="resourceBlock")]))
        state = self.next(client, "sensingTasks").record
        self.assertEqual(state.quiet_windows, [])
        # Detect: the emitter that the RAN reports gives the resource blocks to keep quiet.
        emitter = None
        while emitter is None:
            detections = self.next(client, "detections")
            if detections.record.emitters:
                emitter = detections.record.emitters[0]
        block_hz = 12 * detections.record.header.subcarrier_spacing_hz
        first = round(emitter.frequency_offset_hz / block_hz + 25.5 - emitter.occupied_bandwidth_hz / block_hz / 2)
        count = round(emitter.occupied_bandwidth_hz / block_hz)
        self.assertEqual((first, count), (20, 4))

        # Act: quiet from 100 slots after the slot of that detection, for 400 slots.
        target = detections.radio_time.advanced(100)
        result = client.quiet_window([(first, count)], target_time=target, validity_slots=400)
        self.assertEqual(result.result, "applied")
        self.assertTrue(result.applied_time.same_slot(target))
        self.assertEqual((result.muted_prbs, result.budget_permille), (4, 100))
        # 4 of 51 resource blocks in every slot of a window of 100 slots.
        self.assertEqual(result.muted_permille, 79)

        # Verify: the grids of the slots before the target plan uplink data on the resource blocks in odd frames;
        # from the target on, for 400 slots, every grid plans them quiet, and the emitter stands alone on them.
        target_index = target.slot_index
        quiet_grids = 0
        deadline = time.monotonic() + 15.0
        while time.monotonic() < deadline:
            indication = client.next_indication(timeout=0.5)
            if indication is None:
                continue
            if indication.stream == "sensingTasks" and indication.record.quiet_windows:
                window = indication.record.quiet_windows[0]
                self.assertEqual((window.origin, window.prb_ranges, window.duration_slots), ("e3Task", [(20, 4)], 400))
                self.assertEqual(window.dapp_identifier, client.setup_result.dapp_id)
                self.assertEqual((window.start_frame, window.start_slot), (target.frame, target.slot))
                self.assertTrue(window.covers(22) and not window.covers(24))
            if indication.stream != "powerSpectrum":
                continue
            use = indication.record.expected_use_array()[0, 20:24]
            offset = indication.radio_time.slot_index - target_index
            if 0 <= offset < 400:
                self.assertTrue((use == isac.USE_RESERVED_QUIET).all(), f"slot {offset} of the window: {use}")
                self.assertAlmostEqual(float(indication.record.tensor.array().mean(axis=0)[21]), 0.0101, delta=0.002)
                quiet_grids += 1
            else:
                self.assertFalse((use == isac.USE_RESERVED_QUIET).any(), f"slot {offset} from the target: {use}")
                if offset >= 400 and quiet_grids:
                    break
        # One grid per frame of 20 slots; a loaded host may cost the subscription a grid, which coalesces by default.
        self.assertGreaterEqual(quiet_grids, 18)
        self.assertLessEqual(quiet_grids, 20)

    def sensing_tasks(self, *options: str):
        """Runs ``python3 -m ocudu_e3 sensing-tasks`` against the agent; returns its exit code and its output."""
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = cli.main(["--port", str(self.agent.port), "--timeout", "5", "sensing-tasks", *options])
        return code, output.getvalue()

    def test_the_command_line_shows_the_schedule_and_the_quiet_windows_of_the_sensing_tasks_product(self):
        code, text = self.sensing_tasks()
        self.assertEqual(code, 0)
        self.assertRegex(text, r"^cell 0 at \d+\.\d+: muted share 0/1000\n")
        self.assertIn("  sensing schedule: none\n", text)
        self.assertIn("  quiet windows: none\n", text)
        code, text = self.sensing_tasks("--json")
        self.assertEqual(code, 0)
        (state,) = json.loads(text)
        self.assertEqual((state["cell"], state["sensing_schedule"], state["schedule_origin"]), (0, None, None))
        self.assertEqual((state["quiet_windows"], state["muted_permille"]), ([], 0))

        client = self.client()
        result = client.quiet_window([(20, 4)], validity_slots=VALIDITY)
        self.addCleanup(client.quiet_window, [])
        self.assertEqual(result.result, "applied")
        code, text = self.sensing_tasks("--json")
        self.assertEqual(code, 0)
        (state,) = json.loads(text)
        (window,) = state["quiet_windows"]
        self.assertEqual((window["origin"], window["dapp_identifier"]), ("e3Task", client.setup_result.dapp_id))
        self.assertEqual(window["prb_ranges"], [{"first_prb": 20, "nof_prbs": 4}])
        self.assertEqual((window["start_frame"], window["start_slot"]),
                         (result.applied_time.frame, result.applied_time.slot))
        self.assertEqual(window["duration_slots"], VALIDITY)
        self.assertLessEqual(window["remaining_slots"], VALIDITY)
        self.assertEqual(state["muted_permille"], 79)
        code, text = self.sensing_tasks()
        self.assertEqual(code, 0)
        self.assertRegex(
            text,
            rf"  quiet window: origin e3Task dApp {client.setup_result.dapp_id} PRBs 20\.\.23 start \d+\.\d+"
            rf" duration {VALIDITY} slots remaining \d+ slots quietness noNewUplinkData\n")

    def test_the_command_line_fails_with_a_reason_when_the_ran_does_not_serve_the_function(self):
        # Without its synthetic RAN the loopback agent has no sensing source and serves no E3SM-ISAC.
        agent = TestAgent(SERVER)
        agent.start()
        self.addCleanup(agent.cleanup)
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            code = cli.main(["--port", str(agent.port), "sensing-tasks"])
        self.assertNotEqual(code, 0)
        self.assertIn("does not serve E3SM-ISAC", errors.getvalue())

    def test_a_task_over_the_budget_or_too_close_is_refused_with_the_reason(self):
        client = self.client()
        with self.assertRaises(E3ProtocolError) as refused:
            client.quiet_window([(0, 12)])
        self.assertEqual(refused.exception.cause, "resourceExhausted")
        self.assertEqual(refused.exception.task.result, "budgetExceeded")
        self.assertEqual((refused.exception.task.muted_permille, refused.exception.task.budget_permille), (236, 100))
        with self.assertRaises(E3ProtocolError) as late:
            client.quiet_window([(0, 2)], target_time=3)
        self.assertEqual(late.exception.cause, "targetTimeMissed")
        self.assertIsNotNone(late.exception.applied_time)
        with self.assertRaises(E3ProtocolError) as dense:
            client.sensing_schedule(4, 0, 1)
        self.assertEqual(dense.exception.task.result, "budgetExceeded")
        # A schedule within the budget is applied at the first slot that the RAN can keep, and then taken back.
        result = client.sensing_schedule(40, 7, 1, validity_slots=200)
        self.assertEqual((result.result, result.muted_permille), ("applied", 25))
        self.assertIsNotNone(result.applied_time)


class RenumberedIsacTests(LiveIsacTests):
    """The same under another function number: the client finds the function by its name."""

    function_ids = (40, 41, 45, 47, 52)


def main() -> int:
    global SERVER
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=SERVER)
    arguments, remaining = parser.parse_known_args()
    SERVER = arguments.server
    if SERVER:
        LiveIsacTests.__unittest_skip__ = False
        RenumberedIsacTests.__unittest_skip__ = False
    program = unittest.main(argv=[sys.argv[0]] + remaining, exit=False, verbosity=2)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
