# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-KPM (RAN function 14) in the Python client.

The containers are tested always: their encoding is pinned to the octets that the RAN writes
(tests/unittests/ran_functions/core, ``octet_pair_test``). The E2SM-KPM octets are decoded when
``OCUDU_E2SM_KPM_ASN1`` names the O-RAN module, which the tree does not ship; those tests are skipped
without it. The reference octets below were written by the E2SM-KPM codec of the RAN
(tests/unittests/e2/kpm_function_core_test.cpp builds the same values).
"""

from __future__ import annotations

import argparse
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

sys.path.insert(0, str(Path(__file__).resolve().parent))

from e3_test_agent import TestAgent, sctp_available  # noqa: E402
from ocudu_e3 import E3AP_SUPPORTED_CAPABILITIES, E3Client, E3ProtocolError, kpm  # noqa: E402

SERVER = os.environ.get("OCUDU_E3AP_TEST_SERVER")
KPM_MODULE = os.environ.get("OCUDU_E2SM_KPM_ASN1")

# Octets of an E2SM-KPM encoder for: a report every 100 ms; REPORT style 1 with RRU.PrbAvailDl and RRU.PrbTotDl,
# each without a label, granularity period 100 ms.
TRIGGER_100_MS = bytes.fromhex("0063")
ACTION_PRB_AVAIL_AND_TOTAL = bytes.fromhex(
    "00010100000100d05252552e507262417661696c446c0120000000b05252552e507262546f74446c012000000063"
)

live = unittest.skipUnless(SERVER and sctp_available(), "needs --server <e3ap_test_server> and kernel SCTP")


class KpmContainerTests(unittest.TestCase):
    def test_the_containers_are_two_octet_strings_as_the_ran_writes_them(self):
        codec = kpm.load_codec()
        # Extension bit, then each OCTET STRING with its length: the octets of octet_pair_test.
        self.assertEqual(codec.subscription_data(b"\xaa\xbb", b"\xcc"), bytes.fromhex("0002aabb01cc"))
        self.assertEqual(codec.indication_data(bytes.fromhex("0002aabb01cc")), (b"\xaa\xbb", b"\xcc"))
        # Extension additions of a later version are skipped.
        self.assertEqual(codec.indication_data(bytes.fromhex("8001aa01bb010100")), (b"\xaa", b"\xbb"))

    def test_an_indication_without_the_o_ran_module_carries_the_octets(self):
        codec = kpm.KpmCodec(kpm.locate_container_schema())
        self.assertFalse(codec.decodes_e2sm)
        indication = kpm.decode_indication(bytes.fromhex("0002aabb01cc"), 1, codec)
        self.assertEqual((indication.header, indication.message), (b"\xaa\xbb", b"\xcc"))
        self.assertFalse(indication.decoded)
        self.assertEqual(indication.telemetry_id, 1)
        self.assertEqual(indication.stream, "kpm.style1")
        self.assertIsNone(kpm.decode_function_data(b"\x00", codec))
        with self.assertRaises(RuntimeError):
            kpm.event_trigger(1000, codec)


@unittest.skipUnless(KPM_MODULE, "set OCUDU_E2SM_KPM_ASN1 to the E2SM-KPM ASN.1 module, which the tree does not ship")
class KpmE2smTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.codec = kpm.load_codec(KPM_MODULE)

    def test_the_subscription_octets_are_those_of_the_ran_codec(self):
        # trigger_of(20) and style1_action({"DRB.UEThpUl", "DRB.RlcSduDelayDl"}) of kpm_function_core_test.
        trigger = kpm.event_trigger(20, self.codec)
        action = kpm.node_action(["DRB.UEThpUl", "DRB.RlcSduDelayDl"], 100, self.codec)
        self.assertEqual(self.codec.decode("E2SM-KPM-EventTriggerDefinition", trigger)["eventDefinition-formats"][1]["reportingPeriod"], 20)
        decoded = self.codec.decode("E2SM-KPM-ActionDefinition", action)
        self.assertEqual(decoded["ric-Style-Type"], 1)
        names = [item["measType"][1] for item in decoded["actionDefinition-formats"][1]["measInfoList"]]
        self.assertEqual(names, ["DRB.UEThpUl", "DRB.RlcSduDelayDl"])


@live
class LiveKpmTests(unittest.TestCase):
    """A dApp against the loopback agent, whose KPM core is fed SYNTHETIC scheduler metrics of a cell of 51 RBs."""

    @classmethod
    def setUpClass(cls):
        cls.agent = TestAgent(SERVER, extra_arguments=("--synthetic-ran", "1", "--kpm", "1"))
        cls.port = cls.agent.start()

    @classmethod
    def tearDownClass(cls):
        cls.agent.cleanup()

    def client(self) -> E3Client:
        client = E3Client("127.0.0.1", self.port, dapp_name="kpm-test", capabilities=E3AP_SUPPORTED_CAPABILITIES)
        client.setup()
        self.addCleanup(client.close)
        return client

    def test_the_ran_advertises_e3sm_kpm_with_the_o_ran_identifier(self):
        function = self.client().ran_function(kpm.SERVICE_MODEL_KPM)
        self.assertEqual(function.ran_function_id, 14)
        self.assertEqual(function.version, "07.00")
        self.assertEqual(function.oid, "1.3.6.1.4.1.53148.1.2.2.2")
        self.assertEqual(function.telemetry_ids, [1, 2, 3, 4, 5])
        self.assertEqual(function.control_ids, [])
        if KPM_MODULE:
            self.assertEqual(function.data["short_name"], "ORAN-E2SM-KPM")
            style1 = next(style for style in function.data["report_styles"] if style["style"] == 1)
            self.assertIn("RRU.PrbAvailDl", style1["measurements"])

    def test_reports_arrive_at_the_period_of_the_event_trigger_with_radio_time(self):
        client = self.client()
        response = kpm.subscribe(client, TRIGGER_100_MS, ACTION_PRB_AVAIL_AND_TOTAL)
        self.assertEqual(response.granted_periodicity_us, 100000)
        indications = []
        for indication in client.indications(timeout=10.0):
            indications.append(indication)
            if len(indications) == 5:
                break
        self.assertEqual(len(indications), 5)
        for position, indication in enumerate(indications):
            self.assertIsInstance(indication, kpm.KpmIndication)
            self.assertEqual(indication.telemetry_id, 1)
            self.assertEqual(indication.sequence, position + 1)
            self.assertTrue(indication.header and indication.message)
            self.assertIsNotNone(indication.radio_time)
            if KPM_MODULE:
                self.assertEqual(indication.measurement_names, ["RRU.PrbAvailDl", "RRU.PrbTotDl"])
                self.assertEqual(len(indication.records), 1)
                # 51 RBs, none used: all of them are available.
                self.assertEqual(indication.latest()["RRU.PrbAvailDl"], 51)
        # The reports are 100 ms apart on the slot clock of the RAN, at two slots per millisecond.
        slots = [i.radio_time.slot_index for i in indications if hasattr(i.radio_time, "slot_index")]
        for earlier, later in zip(slots, slots[1:]):
            self.assertAlmostEqual(later - earlier, 200, delta=20)

    def test_requests_that_cannot_be_served_are_refused_with_a_text(self):
        client = self.client()
        with self.assertRaises(E3ProtocolError) as refused:
            kpm.subscribe(client, TRIGGER_100_MS, b"\xff\xff\xff")
        self.assertEqual(refused.exception.cause, "invalidRequest")
        with self.assertRaises(E3ProtocolError):
            kpm.subscribe(client, TRIGGER_100_MS, ACTION_PRB_AVAIL_AND_TOTAL, style=2)


def main() -> int:
    global SERVER
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=SERVER)
    arguments, remaining = parser.parse_known_args()
    SERVER = arguments.server
    # Re-evaluate the skip decorator now that SERVER may be set.
    if SERVER and sctp_available():
        LiveKpmTests.__unittest_skip__ = False
    program = unittest.main(argv=[sys.argv[0]] + remaining, exit=False, verbosity=2)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
