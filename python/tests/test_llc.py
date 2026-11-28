# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-LLC (RAN function 13) in the Python client: the REPORT services of O-RAN E2SM-LLC over E3.

Offline: reference encodings that asn1c and asn1tools both produce from the O-RAN module
(tests/unittests/e2/e2sm_llc_golden.inc, which the C++ codec of the RAN is pinned to as well) decode
here field by field, and what this client writes for a subscription is those octets.

Live (``--server <e3ap_test_server>``): against the loopback agent with its synthetic RAN, a dApp
subscribes to the periodic measurements and to the CSI copies and reads them. The agent has no radio:
its two UEs, their buffers, HARQ counters and CSI bits are the patterns of
tests/unittests/dapp/fixtures/synthetic_slot_cell.h.
"""

from __future__ import annotations

import argparse
import os
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from e3_test_agent import TestAgent, sctp_available  # noqa: E402
from ocudu_e3 import E3AP_SUPPORTED_CAPABILITIES, E3Client, E3ProtocolError, TimeAlignment, llc  # noqa: E402

SERVER = os.environ.get("OCUDU_E3AP_TEST_SERVER")

# tests/unittests/e2/e2sm_llc_golden.inc: name -> (type, octets by asn1c and asn1tools).
GOLDEN = {
    "ran_function_definition_report": ("E2SM-LLC-RANFunctionDefinition", "60184f52414e2d4532534d2d4c4c43000018312e332e362e312e342e312e35333134382e312e312e322e3509804c6f776572204c617965727320436f6e74726f6c0201010e804c6f776572204c617965727320496e666f726d6174696f6e204576656e7401010001020380506572696f64696301020201010e004c6f776572204c617965727320496e666f726d6174696f6e20436f707901010101010101010001020c004c6f776572204c6179657273204d6561737572656d656e74730102010201010102"),
    "event_trigger_periodic_10ms": ("E2SM-LLC-EventTrigger", "200009"),
    "event_trigger_periodic_one_ue": ("E2SM-LLC-EventTrigger", "280000000000000000020007"),
    "event_trigger_csi_any_ue": ("E2SM-LLC-EventTrigger", "0000000040"),
    "action_definition_csi": ("E2SM-LLC-ActionDefinition", "00010108"),
    "action_definition_rlc_harq_stamp": ("E2SM-LLC-ActionDefinition", "0001024000020230"),
    "indication_header_plain": ("E2SM-LLC-IndicationHeader", "00"),
    "indication_header_condition": ("E2SM-LLC-IndicationHeader", "10012b"),
    "indication_rlc_harq_stamp": ("E2SM-LLC-IndicationMessage", "2080020133ecc6c220800000000000010c0007010c0046010000f11000066c0010020001000003ff060301e2400002583e0500ffffffff00000008000800080200ff00040800020133ecc6c220800000004000010c0007010c0046010000f11000066c0010000203b601300102010001000100080008400100017f020080030080000101030100000001010102010301040105010600020221ecc6c2208000000060"),
    "indication_pdcp_buffer_status": ("E2SM-LLC-IndicationMessage", "2000020133ecc6c2208000000020000008000701000205dc0000143e01000003ff"),
    "indication_harq_statistics": ("E2SM-LLC-IndicationMessage", "2000020133ecc6c220800000004000010c0007010c0046010000f11000066c0010000203b601300102010001000100080008400100017f0200800300800001010301000000010101020103010401050106"),
    "indication_csi_pusch_two_parts": ("E2SM-LLC-IndicationMessage", "00006428ecc6c220800000004000010800074050012f12a55ac081000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f2040010108ff018400084000010200"),
    "e3_subscription_periodic_all_measurements": ("E3LLC-SubscriptionData", "0003200009080001024000020230"),
    "e3_indication_measurements": ("E3LLC-IndicationData", "00010080a22080020133ecc6c220800000000000010c0007010c0046010000f11000066c0010020001000003ff060301e2400002583e0500ffffffff00000008000800080200ff00040800020133ecc6c220800000004000010c0007010c0046010000f11000066c0010000203b601300102010001000100080008400100017f020080030080000101030100000001010102010301040105010600020221ecc6c2208000000060"),
    "e3_indication_csi": ("E3LLC-IndicationData", "000310012b4a00006428ecc6c220800000004000010800074050012f12a55ac081000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f2040010108ff018400084000010200"),
}


def golden(name: str) -> bytes:
    return bytes.fromhex(GOLDEN[name][1])


class LlcCodecTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.codec = llc.load_codec()

    def test_the_modules_are_the_o_ran_ones_with_their_licence(self):
        paths = llc.locate_schemas()
        self.assertEqual([path.name for path in paths], ["o-ran-wg3-e2sm.asn", "o-ran-wg3-e2sm-llc.asn", "e3sm-llc-v1.asn1"])
        # The copies shipped in the package are the files of the tree, and carry their licence.
        package = Path(llc.__file__).resolve().parent / "schema"
        for path in paths:
            shipped = package / ("o-ran" if path.suffix == ".asn" else "") / path.name
            self.assertEqual(shipped.read_bytes(), path.read_bytes(), shipped)
        self.assertIn("Standards Collaboration Copyright License", (package / "o-ran" / "LICENSE").read_text())

    def test_every_reference_vector_reads_and_writes_back(self):
        for name, (type_name, octets) in GOLDEN.items():
            decoded = self.codec.decode(type_name, bytes.fromhex(octets))
            self.assertEqual(self.codec.encode(type_name, decoded).hex(), octets, name)

    def test_subscriptions_are_the_reference_octets(self):
        self.assertEqual(llc.periodic_trigger(10), golden("event_trigger_periodic_10ms"))
        self.assertEqual(llc.csi_trigger(1), golden("event_trigger_csi_any_ue"))
        self.assertEqual(llc.csi_copy_action(), golden("action_definition_csi"))
        action = llc.measurements_action(("dl-rlc-buffer-status", "dl-harq-statistics", "slot-time-stamp"))
        self.assertEqual(action, golden("action_definition_rlc_harq_stamp"))
        self.assertEqual(
            llc.subscription_data(llc.periodic_trigger(10), action), golden("e3_subscription_periodic_all_measurements")
        )
        # A trigger for one UE differs from the reference one only in the Logical OR that this client states.
        decoded = self.codec.decode("E2SM-LLC-EventTrigger", llc.periodic_trigger(1, [7]))
        item = decoded["ric-eventTrigger-formats"][1]["associatedUEInfo"]["ueInfo-List"][0]
        self.assertEqual(item["ueType"], ("ueType-Choice-Individual", {"ueID": ("gNB-DU-UEID", {"gNB-CU-UE-F1AP-ID": 7})}))
        with self.assertRaises(ValueError):
            llc.measurements_action(("dl-rlc-buffer",))

    def test_function_definition(self):
        definition = llc.decode_function_data(golden("ran_function_definition_report"))
        self.assertEqual(definition["name"], "ORAN-E2SM-LLC")
        self.assertEqual(definition["oid"], "1.3.6.1.4.1.53148.1.1.2.5")
        self.assertEqual(definition["description"], "Lower Layers Control")
        self.assertEqual(definition["event_trigger_styles"], {1: "Lower Layers Information Event", 2: "Periodic"})
        self.assertEqual(definition["report_styles"], {1: "Lower Layers Information Copy", 2: "Lower Layers Measurements"})
        self.assertEqual(definition["control_styles"], {})

    def test_controls_are_the_reference_octets(self):
        # The reference vectors of the controls, from the file that the C++ codec of the RAN is pinned to.
        inc = Path(__file__).resolve().parents[2] / "tests" / "unittests" / "e2" / "e2sm_llc_golden.inc"
        if not inc.exists():
            self.skipTest("the reference vectors of the tree are not at hand")
        import re

        vectors = {name: (kind, octets) for name, kind, octets in re.findall(r'\{"([^"]+)", "([^"]+)", "([0-9a-f]*)"\}', inc.read_text())}
        self.assertGreater(len(vectors), 50)
        for name, (type_name, octets) in vectors.items():
            decoded = self.codec.decode(type_name, bytes.fromhex(octets))
            self.assertEqual(self.codec.encode(type_name, decoded).hex(), octets, name)

        self.assertEqual(llc.control_header(1).hex(), vectors["control_header_style1"][1])
        self.assertEqual(llc.control_header(2).hex(), vectors["control_header_style2"][1])
        # "Hold channel 5 from frame 512 slot 19 and hand it back from frame 513 slot 3."
        hold = self.codec.decode("E2SM-LLC-ControlMessage", bytes.fromhex(vectors["control_lc_hold_and_release"][1]))
        item = hold["ric-controlMessage-formats"][1]["controlType"][1]["logicalChannelUEID-List"][0]
        add = item["logicalChanContByNearRTRicToAdd-List"][0]
        release = item["logicalChanContByNearRTRicToRel-List"][0]
        built = llc.lc_handling_control(
            [
                llc.ChannelHandling(
                    item["ueID"][1]["gNB-CU-UE-F1AP-ID"],
                    {add["logicalChannelID"]: (add["startingSlotNumber"]["systemFrameNumber"], add["startingSlotNumber"]["slotIndex"][1])},
                    {release["logicalChannelID"]: (release["startingSlotNumber"]["systemFrameNumber"], release["startingSlotNumber"]["slotIndex"][1])},
                )
            ],
            scs_khz=int(add["startingSlotNumber"]["slotIndex"][0].split("-")[1]),
        )
        self.assertEqual(built.hex(), vectors["control_lc_hold_and_release"][1])
        with self.assertRaises(ValueError):
            llc.lc_handling_control([llc.ChannelHandling(7, {5: (0, 0)}, {})])

        # Outcomes.
        outcome = llc.decode_control_outcome(bytes.fromhex(vectors["control_outcome_lc"][1]))
        self.assertEqual(outcome.received_utc_ns, 1763460000_500_000_000)
        self.assertIsNone(outcome.processing_time_margin_s)
        low = llc.decode_control_outcome(bytes.fromhex(vectors["control_outcome_dl_sched_margin_min"][1]))
        high = llc.decode_control_outcome(bytes.fromhex(vectors["control_outcome_dl_sched_margin_max"][1]))
        self.assertAlmostEqual(low.processing_time_margin_s, -32767 / 32768)
        self.assertAlmostEqual(high.processing_time_margin_s, 32767 / 32768)
        mixed = llc.decode_control_outcome(bytes.fromhex(vectors["control_outcome_dl_sched_mixed"][1]))
        self.assertTrue(any(grant.fully_executed for slot in mixed.slots for grant in slot.grants))
        partial = [grant for slot in mixed.slots for grant in slot.grants if not grant.fully_executed]
        self.assertTrue(partial)
        for grant in partial:
            for lcid, (nof_bytes, cause) in grant.lc_outcomes.items():
                self.assertIn(cause, llc.GRANT_CAUSES)
                self.assertGreaterEqual(nof_bytes, 0)
        additional = llc.decode_control_outcome(bytes.fromhex(vectors["control_outcome_dl_sched_additional_allocations"][1]))
        self.assertTrue(any(slot.additional for slot in additional.slots))
        bands = llc.decode_control_outcome(bytes.fromhex(vectors["control_outcome_dl_sched_csi_rs_not_executed"][1]))
        self.assertTrue(any(slot.csi_rs_bands_not_executed for slot in bands.slots))

    def test_dl_scheduling_control_states_single_user_grants(self):
        self.assertEqual(llc.riv(51, 0, 51), 51 * (51 - 51 + 1) + 50)
        self.assertEqual(llc.riv(51, 10, 12), 51 * 11 + 10)
        self.assertEqual(llc.riv_bits(51, 10, 12), (571, 11))
        self.assertEqual(llc.riv_bits(51, 10, 12, dynamic_switch=True), (571 | (1 << 11), 12))
        with self.assertRaises(ValueError):
            llc.riv(51, 45, 10)
        ue = llc.UeId(7, rnti=0x4601, nr_cell_identity=0x66C001, plmn=bytes.fromhex("00f110"))
        message = llc.dl_scheduling_control(
            [
                llc.SlotGrants((512, 7), [llc.Grant(1, ue, {4: 1200, 5: 0}, llc.Dci11(llc.riv_bits(51, 0, 20), 3, 12, rv=2, antenna_ports=(2, 4)))]),
                llc.SlotGrants((512, 8), [llc.Grant(2, 9, {4: 70000}, llc.Dci10(llc.riv(51, 4, 8), 1, 9, interleaved=True))]),
            ]
        )
        decoded = self.codec.decode("E2SM-LLC-ControlMessage", message)
        kind, body = decoded["ric-controlMessage-formats"][1]["controlType"]
        self.assertEqual(kind, "dlSchedulingControl")
        first, second = body["dlSlotToBeScheduled-List"]
        self.assertEqual(first["slotInfo"], {"systemFrameNumber": 512, "slotIndex": ("scs-30", 7)})
        grant = first["dlGrant-List"][0]
        self.assertEqual(llc.UeId.from_asn(grant["ueID"]), ue)
        self.assertEqual([(lc["logicalChannelID"], lc["noofBytes-TB1"]) for lc in grant["logicalChannel-List"]], [(4, 1200), (5, 0)])
        dci_kind, dci = grant["dlControlInfoType"]
        self.assertEqual(dci_kind, "dci-11")
        self.assertEqual(dci["freqDomainResources"], ((llc.riv(51, 0, 20) << 5).to_bytes(2, "big"), 11))
        self.assertEqual((dci["timeDomainResources"], dci["mcs-TB1"], dci["redundancyVersion-TB1"]), (3, 12, 2))
        self.assertEqual(dci["antennaPorts"], (b"\x20", 4))
        self.assertNotIn("mcs-TB2", dci)
        # The group and the precoder that the grammar asks for and that leave the precoding to the DU.
        self.assertEqual(first["pdschSMG-List"], [{"precoderID": 0, "startRB": 0, "noofRBs": 0, "startSymbol": 0, "noofSymbols": 0}])
        self.assertEqual(first["precoder-List"], [{"precoderCoeff-List": [{"precoderCoeff-I": 0, "precoderCoeff-Q": 0}]}])
        dci_kind, dci = second["dlGrant-List"][0]["dlControlInfoType"]
        self.assertEqual(dci_kind, "dci-10")
        self.assertEqual(dci["freqDomainResources"], llc.riv(51, 4, 8))
        self.assertEqual(dci["vrbToPrbMapping"], "interleaved")
        self.assertEqual(
            self.codec.decode("E3LLC-ControlData", llc.control_data(llc.control_header(2), message)),
            {"controlHeader": llc.control_header(2), "controlMessage": message},
        )

    def test_pdcp_buffer_status_decodes_field_by_field(self):
        indication = llc.decode_e2sm_indication(golden("indication_header_plain"), golden("indication_pdcp_buffer_status"))
        self.assertEqual(indication.rlc_buffers, [])
        self.assertEqual([(b.ue.gnb_cu_ue_f1ap_id, b.drb_id, b.buffer_bytes, b.time_to_live) for b in indication.pdcp_buffers],
                         [(7, 1, 1500, 20), (7, 32, 0, 1023)])
        self.assertEqual(indication.pdcp_buffers[0].time_to_live_ms, 10.0)
        self.assertEqual((indication.slot.sfn, indication.slot.slot), (513, 19))

    def test_measurements_decode_field_by_field(self):
        indication = llc.decode_indication(golden("e3_indication_measurements"), 2)
        self.assertEqual(indication.stream, "llc.measurements")
        self.assertIsNone(indication.condition_id)
        self.assertEqual(indication.header, golden("indication_header_plain"))
        self.assertEqual(indication.message, golden("indication_rlc_harq_stamp"))
        # Slot 19 of frame 513 at 30 kHz; 3972448800.5 s after 1900 is 2025-11-18 10:00:00.5 UTC.
        self.assertEqual((indication.slot.sfn, indication.slot.slot, indication.slot.scs_khz), (513, 19, 30))
        self.assertEqual(indication.slot.utc_ns, 1763460000_500_000_000)
        self.assertEqual([(b.ue.gnb_cu_ue_f1ap_id, b.lcid, b.buffer_bytes, b.time_to_live) for b in indication.rlc_buffers],
                         [(7, 1, 0, 1023), (7, 4, 123456, 600), (7, 32, 4294967295, 0), (8, 5, 255, 1032)])
        self.assertEqual(indication.rlc_buffers[1].time_to_live_ms, 300.0)
        # The UE identifier carries the C-RNTI and the cell when the RAN states them.
        self.assertEqual(indication.rlc_buffers[0].ue.rnti, 0x4601)
        self.assertEqual(indication.rlc_buffers[0].ue.nr_cell_identity, 0x00066C001)
        self.assertEqual(indication.rlc_buffers[0].ue.plmn, b"\x00\xf1\x10")
        self.assertIsNone(indication.rlc_buffers[3].ue.rnti)
        self.assertEqual(
            [(h.ue.gnb_cu_ue_f1ap_id, h.codeword, h.ack, h.nack, h.dtx, h.mu_ack, h.mu_nack, h.mu_dtx) for h in indication.harq_statistics],
            [(7, 0, 950, 48, 2, 0, 0, 0), (8, 0, 0, 127, 128, 32768, 1, 65536), (8, 1, 1, 2, 3, 4, 5, 6)],
        )
        self.assertEqual([(s.sfn, s.slot) for s in indication.time_stamps], [(514, 1)])

    def test_two_codewords_are_read_as_the_ran_writes_them(self):
        # asn1tools alone reads SIZE(1|2,...) as a root of the single size 1: see llc._module_text.
        header = golden("indication_header_plain")
        indication = llc.decode_e2sm_indication(header, golden("indication_harq_statistics"))
        self.assertEqual([h.codeword for h in indication.harq_statistics], [0, 0, 1])

    def test_csi_copies_decode_field_by_field(self):
        indication = llc.decode_indication(golden("e3_indication_csi"), 1)
        self.assertEqual(indication.stream, "llc.information_copy")
        self.assertEqual(indication.condition_id, 300)
        self.assertEqual((indication.slot.sfn, indication.slot.slot, indication.slot.scs_khz), (100, 8, 30))
        reports = indication.csi_reports
        self.assertEqual([(r.ue.gnb_cu_ue_f1ap_id, r.channel, r.report_config_id) for r in reports],
                         [(7, "pusch", 47), (7, "pusch", 1), (8, "pusch", 2)])
        # 18 bits of part 1, first bit first: a5 5a c0.
        self.assertEqual(reports[0].part1, "101001010101101011")
        self.assertEqual(len(reports[0].part2), 256)
        self.assertEqual(reports[1].part2, "1")
        self.assertEqual(reports[2].part1, "")
        self.assertIsNone(reports[2].part2)

    def _tree_vectors(self) -> dict:
        inc = Path(__file__).resolve().parents[2] / "tests" / "unittests" / "e2" / "e2sm_llc_golden.inc"
        if not inc.exists():
            self.skipTest("the reference vectors of the tree are not at hand")
        import re

        return {name: bytes.fromhex(octets) for name, _kind, octets in re.findall(r'\{"([^"]+)", "([^"]+)", "([0-9a-f]*)"\}', inc.read_text())}

    @staticmethod
    def _srs_re(port: int, symbol: int, index: int) -> complex:
        """The resource elements of the reference SRS copies (tests/unittests/e2/e2sm_llc_vectors/generate.py)."""
        return complex(((port * 37 + symbol * 11 + index * 5) % 255 - 127) / 128, ((port * 19 + symbol * 23 + index * 13) % 251 - 125) / 128)

    def test_srs_copies_decode_to_the_resource_elements(self):
        vectors = self._tree_vectors()
        # Block floating point of 9 bits, static: 2 antennas, 2 symbols, PRBs 10 to 12.
        indication = llc.decode_e2sm_indication(vectors["indication_header_condition"], vectors["indication_srs_copy_bfp9_static"])
        self.assertEqual(indication.condition_id, 300)
        copy = indication.srs
        self.assertIsNotNone(copy)
        self.assertEqual((len(copy.antennas), copy.nof_symbols), (2, 2))
        for port, antenna in enumerate(copy.antennas):
            for symbol, section in enumerate(antenna):
                self.assertEqual((section.compression_header, section.dynamic), (0x91, False))
                self.assertEqual((section.section_id, section.start_prb, section.num_prbu, section.nof_prbs), (0, 10, 3, 3))
                self.assertEqual((section.iq_width, section.compression_method), (9, 1))
                iq = section.iq()
                self.assertEqual(len(iq), 36)
                for prb in range(3):
                    want = [self._srs_re(port, symbol, prb * 12 + i) for i in range(12)]
                    largest = max(max(abs(v.real), abs(v.imag)) for v in want)
                    for got, expected in zip(iq[prb * 12 : prb * 12 + 12], want):
                        # One step of 9 bits at the exponent of the PRB: the mantissas are truncated.
                        self.assertLessEqual(abs(got.real - expected.real), largest / 128 + 1e-4)
                        self.assertLessEqual(abs(got.imag - expected.imag), largest / 128 + 1e-4)
        # No compression, 16 bits, dynamic: the section carries its udCompHdr.
        section = llc.decode_e2sm_indication(vectors["indication_header_condition"], vectors["indication_srs_copy_none16_dynamic"]).srs.antennas[0][0]
        self.assertEqual((section.dynamic, section.ud_comp_hdr, section.start_prb, section.nof_prbs), (True, 0x00, 270, 2))
        for i, got in enumerate(section.iq()):
            self.assertAlmostEqual(got.real, self._srs_re(0, 0, i).real, delta=1 / 32767)
            self.assertAlmostEqual(got.imag, self._srs_re(0, 0, i).imag, delta=1 / 32767)
        # The carrier: numPrbu 0.
        carrier = llc.decode_e2sm_indication(vectors["indication_header_condition"], vectors["indication_srs_copy_bfp9_carrier"]).srs
        self.assertEqual(len(carrier.antennas), 3)
        self.assertEqual((carrier.antennas[2][0].num_prbu, carrier.antennas[2][0].nof_prbs), (0, 273))

    def test_an_srs_copy_by_reference_reads_as_in_band(self):
        vectors = self._tree_vectors()
        in_band = llc.decode_indication(vectors["e3_indication_srs_carrier"], 1)
        by_reference = llc.decode_indication(
            vectors["e3_indication_srs_by_reference"], 1, message_by_reference=vectors["indication_srs_copy_bfp9_carrier"]
        )
        self.assertEqual(by_reference.condition_id, in_band.condition_id)
        self.assertEqual(by_reference.message, in_band.message)
        self.assertEqual(by_reference.srs.antennas[1][0].raw, in_band.srs.antennas[1][0].raw)
        # Without its row, the header alone.
        header_only = llc.decode_indication(vectors["e3_indication_srs_by_reference"], 1)
        self.assertEqual(header_only.condition_id, 300)
        self.assertIsNone(header_only.srs)

    def test_srs_subscriptions_are_the_reference_octets(self):
        vectors = self._tree_vectors()
        self.assertEqual(llc.srs_copy_action(), vectors["action_definition_srs"])
        decoded = self.codec.decode("E2SM-LLC-EventTrigger", llc.srs_trigger(7, [101]))
        item = decoded["ric-eventTrigger-formats"][1]["message-List"][0]
        self.assertEqual((item["ric-eventTriggerCondition-ID"], item["lowerLayersInfoType"]), (7, "srs"))

    def test_the_ntp_era_after_2036_is_read(self):
        stamp = llc.SlotTimeStamp.from_asn(
            {"slotInfo": {"systemFrameNumber": 1, "slotIndex": ("scs-15", 2)}, "slotStartTime": bytes(8)}
        )
        # 2036-02-07 06:28:16 UTC.
        self.assertEqual(stamp.utc_ns, 2085978496_000_000_000)
        self.assertEqual(stamp.scs_khz, 15)


live = unittest.skipUnless(SERVER and sctp_available(), "needs --server <e3ap_test_server> and SCTP")


@live
class LiveLlcTests(unittest.TestCase):
    """A dApp against the loopback agent and its SYNTHETIC RAN: two UEs with gNB-CU UE F1AP IDs 1000 and 1001."""

    @classmethod
    def setUpClass(cls):
        cls.agent = TestAgent(SERVER, extra_arguments=("--synthetic-ran", "1", "--llc", "1"))
        cls.port = cls.agent.start()

    @classmethod
    def tearDownClass(cls):
        cls.agent.cleanup()

    def client(self) -> E3Client:
        client = E3Client("127.0.0.1", self.port, dapp_name="llc-test", capabilities=E3AP_SUPPORTED_CAPABILITIES)
        client.setup()
        self.addCleanup(client.close)
        return client

    def test_the_ran_advertises_e3sm_llc_with_the_o_ran_identifier(self):
        client = self.client()
        function = client.ran_function(llc.SERVICE_MODEL_LLC)
        self.assertEqual(function.ran_function_id, 13)
        self.assertEqual(function.version, "01.00.05")
        self.assertEqual(function.oid, llc.LLC_OID)
        self.assertEqual(function.telemetry_ids, [1, 2])
        self.assertEqual(function.control_ids, [])
        self.assertEqual(function.data["name"], "ORAN-E2SM-LLC")
        self.assertEqual(sorted(function.data["report_styles"]), [1, 2])
        self.assertEqual(function.data["control_styles"], {})

    def test_periodic_measurements_arrive_on_the_grid_of_the_period(self):
        client = self.client()
        subscription = llc.subscribe_measurements(client, period_ms=5)
        # 5 ms: the RAN states the period it applies, in microseconds.
        self.assertEqual(subscription.granted_periodicity_us, 5000)
        indications = []
        deadline = time.monotonic() + 10
        while len(indications) < 12 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is not None:
                indications.append(indication)
        self.assertEqual(len(indications), 12)
        previous = None
        for indication in indications:
            self.assertIsInstance(indication, llc.LlcIndication)
            self.assertEqual(indication.telemetry_id, 2)
            self.assertEqual(indication.subscription_id, subscription.subscription_id)
            # Every 10 slots of 30 kHz, and the radio time of the indication is the slot of its measurements.
            self.assertEqual(indication.radio_time.slot_index % 10, 0)
            self.assertEqual((indication.radio_time.frame, indication.radio_time.slot), (indication.slot.sfn, indication.slot.slot))
            self.assertEqual(indication.radio_time.utc_ns // 1000, indication.slot.utc_ns // 1000)
            self.assertLess(abs(indication.slot.utc_ns - time.time_ns()), 5_000_000_000)
            if previous is not None:
                self.assertEqual(indication.sequence, previous.sequence + 1)
                self.assertEqual(indication.radio_time.slot_index - previous.radio_time.slot_index, 10)
            # The two synthetic UEs, one data radio bearer each, with a budget of 300 ms.
            self.assertEqual([(b.ue.gnb_cu_ue_f1ap_id, b.ue.rnti, b.lcid) for b in indication.rlc_buffers],
                             [(1000, 0x4601, 4), (1001, 0x4602, 4)])
            for index, buffer in enumerate(indication.rlc_buffers):
                age = (indication.radio_time.slot_index + 20 * index) % 40
                self.assertEqual(buffer.buffer_bytes, 60000 - 1500 * age)
                # The age in slots of 0.5 ms is the age in units of the time to live.
                self.assertEqual(buffer.time_to_live, 600 - age)
            # The slot time stamp measurement states a slot at or after that of the measurements.
            self.assertEqual(len(indication.time_stamps), 1)
            self.assertGreaterEqual(indication.time_stamps[0].utc_ns, indication.slot.utc_ns)
            if previous is not None:
                # One positive report per slot and per UE, a negative one every 10 slots: over 10 slots, 10 and 1.
                self.assertEqual([(h.ue.gnb_cu_ue_f1ap_id, h.codeword, h.ack, h.nack) for h in indication.harq_statistics],
                                 [(1000, 0, 10, 1), (1001, 0, 10, 1)])
                self.assertTrue(all(h.mu_ack == 0 and h.mu_nack == 0 and h.mu_dtx == 0 for h in indication.harq_statistics))
            previous = indication
        client.unsubscribe(subscription)

    def test_a_period_in_slots_and_a_ue_filter(self):
        client = self.client()
        subscription = llc.subscribe_measurements(
            client, period_ms=1000, measurements=("dl-rlc-buffer-status",), ue_ids=[1001],
            time_alignment=TimeAlignment(every_n_slots=4, phase=1),
        )
        # The slot grid replaces the period of the trigger: 4 slots of 0.5 ms.
        self.assertEqual(subscription.granted_periodicity_us, 2000)
        for _ in range(5):
            indication = client.next_indication(timeout=2.0)
            self.assertIsNotNone(indication)
            self.assertEqual(indication.radio_time.slot_index % 4, 1)
            self.assertEqual([b.ue.gnb_cu_ue_f1ap_id for b in indication.rlc_buffers], [1001])
            self.assertEqual(indication.harq_statistics, [])

    def test_csi_copies_arrive_with_their_condition(self):
        client = self.client()
        subscription = llc.subscribe_csi_copy(client, condition_id=42)
        self.assertIsNone(subscription.granted_periodicity_us)
        reports = []
        deadline = time.monotonic() + 10
        while len(reports) < 6 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is None:
                continue
            self.assertEqual(indication.telemetry_id, 1)
            self.assertEqual(indication.condition_id, 42)
            for report in indication.csi_reports:
                # The slot in which the synthetic UE "sent" the report: every 20 slots.
                self.assertEqual(indication.radio_time.slot_index % 20, 0)
                self.assertEqual((indication.slot.sfn, indication.slot.slot), (indication.radio_time.frame, indication.radio_time.slot))
                reports.append((indication.radio_time.slot_index, report))
        self.assertGreaterEqual(len(reports), 6)
        for slot_index, report in reports:
            self.assertIn(report.ue.gnb_cu_ue_f1ap_id, (1000, 1001))
            self.assertEqual((report.channel, report.report_config_id, report.part2), ("pucch", 0, None))
            # Seven bits: the low bits of the report count of the UE.
            expected = (slot_index // 20 + (report.ue.gnb_cu_ue_f1ap_id - 1000)) & 0x7F
            self.assertEqual(report.part1, format(expected, "07b"))

    @staticmethod
    def _synthetic_srs_re(ue: int, port: int, index: int) -> complex:
        """tests/unittests/dapp/fixtures/synthetic_slot_cell.h, synthetic_srs_re()."""
        return complex(((ue * 41 + port * 37 + index * 5) % 255 - 127) / 128, ((ue * 7 + port * 19 + index * 13) % 251 - 125) / 128)

    def _check_srs_copies(self, client, by_reference: bool):
        subscription = llc.subscribe_srs_copy(
            client, condition_id=9, ue_ids=[1001], by_reference=by_reference, minimum_by_reference_bytes=1000 if by_reference else None
        )
        self.assertIsNone(subscription.granted_periodicity_us)
        copies = []
        deadline = time.monotonic() + 10
        while len(copies) < 3 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is None or indication.srs is None:
                continue
            self.assertEqual((indication.telemetry_id, indication.condition_id), (1, 9))
            self.assertEqual(indication.by_reference is not None, by_reference)
            # Every 40 slots, at slot count 30 modulo 40.
            self.assertEqual((indication.slot.sfn, indication.slot.slot), (indication.radio_time.frame, indication.radio_time.slot))
            copies.append(indication.srs)
        self.assertGreaterEqual(len(copies), 3)
        for copy in copies:
            self.assertEqual((len(copy.antennas), copy.nof_symbols), (2, 1))
            for port, antenna in enumerate(copy.antennas):
                section = antenna[0]
                # Block floating point of 9 bits, static, the 51 PRBs of the cell.
                self.assertEqual((section.compression_header, section.dynamic, section.start_prb, section.num_prbu), (0x91, False, 0, 51))
                iq = section.iq()
                self.assertEqual(len(iq), 51 * 12)
                # UE 1001 is DU UE index 1.
                for i in range(0, len(iq), 17):
                    self.assertAlmostEqual(iq[i].real, self._synthetic_srs_re(1, port, i).real, delta=1 / 128 + 1e-4)
                    self.assertAlmostEqual(iq[i].imag, self._synthetic_srs_re(1, port, i).imag, delta=1 / 128 + 1e-4)

    def test_srs_copies_arrive_per_antenna_in_band(self):
        self._check_srs_copies(self.client(), by_reference=False)

    def test_srs_copies_arrive_by_reference(self):
        client = self.client()
        if not (client.granted("byReference") and client.granted("dataChannel")):
            self.skipTest("the agent did not grant byReference and dataChannel")
        self._check_srs_copies(client, by_reference=True)

    def test_what_the_ran_does_not_serve_is_refused_with_a_text(self):
        client = self.client()
        # The DL PDCP buffer status: a DU has no PDCP entity.
        with self.assertRaises(E3ProtocolError) as pdcp:
            llc.subscribe_measurements(client, measurements=("dl-pdcp-buffer-status",))
        self.assertEqual(pdcp.exception.cause, "invalidRequest")
        self.assertIn("PDCP", pdcp.exception.detail)
        codec = llc.load_codec()
        srs_trigger = codec.encode(
            "E2SM-LLC-EventTrigger",
            {"ric-eventTrigger-formats": ("eventTrigger-Format1", {"message-List": [{"ric-eventTriggerCondition-ID": 1, "lowerLayersInfoType": "srs"}]})},
        )
        # An SRS trigger with the copy of CSI: the copy is of the information whose arrival triggers it.
        with self.assertRaises(E3ProtocolError) as srs:
            client.subscribe([1], ran_function=llc.SERVICE_MODEL_LLC, subscription_data=llc.subscription_data(srs_trigger, llc.csi_copy_action()))
        self.assertEqual(srs.exception.cause, "invalidRequest")
        self.assertIn("SRS", srs.exception.detail)
        # A period other than that of the event trigger.
        with self.assertRaises(E3ProtocolError) as period:
            client.subscribe(
                [2], ran_function=llc.SERVICE_MODEL_LLC, periodicity_us=7000,
                subscription_data=llc.subscription_data(llc.periodic_trigger(5), llc.measurements_action(("slot-time-stamp",))),
            )
        self.assertEqual(period.exception.cause, "invalidRequest")
        # The style of the other trigger.
        with self.assertRaises(E3ProtocolError):
            client.subscribe([2], ran_function=llc.SERVICE_MODEL_LLC, subscription_data=llc.subscription_data(llc.periodic_trigger(5), llc.csi_copy_action()))


def main() -> int:
    global SERVER
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=SERVER)
    arguments, remaining = parser.parse_known_args()
    SERVER = arguments.server
    # Re-evaluate the skip decorator now that SERVER may be set.
    if SERVER:
        LiveLlcTests.__unittest_skip__ = False
    program = unittest.main(argv=[sys.argv[0]] + remaining, exit=False, verbosity=2)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
