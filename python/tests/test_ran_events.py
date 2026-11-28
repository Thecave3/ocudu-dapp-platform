# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-OCUDU-RAN-EVENTS (RAN function 17) and E3SM-RC (RAN function 15) in the Python client.

Offline: the octets that the agent's asn1c codec writes (pinned by
tests/unittests/dapp/e3_ran_events_codec_test.cpp and e3_rc_function_test.cpp) decode here with
asn1tools, field by field, and what this client writes is what the agent's codec writes.

Live (``--server <e3ap_test_server>``): against the loopback agent, whose slot clock, slices and
seam records are synthetic, a dApp subscribes to the slot snapshot on the slot grid and to
``slice.allocation``, changes the PRB quota of a slice at a target slot and sees the change at
exactly that slot.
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

import ocudu_e3  # noqa: E402
from e3_test_agent import TestAgent, sctp_available  # noqa: E402
from ocudu_e3 import (  # noqa: E402
    E3AP_SUPPORTED_CAPABILITIES,
    RAN_FUNCTION_MANAGEMENT,
    RAN_FUNCTION_RAN_EVENTS,
    RAN_FUNCTION_RC,
    RAN_FUNCTION_TELEMETRY,
    E3Client,
    E3ProtocolError,
    PolicyMember,
    PolicyRatioGroup,
    RadioTime,
    Snssai,
    TimeAlignment,
    load_codec,
    ran_events,
    rc,
)
from ocudu_e3.radio_time import encode_time_target  # noqa: E402
from ocudu_e3.schema import RAN_EVENTS_IDS  # noqa: E402

SERVER = os.environ.get("OCUDU_E3AP_TEST_SERVER")
#: The service model of the RAN events, by the name a RAN advertises for it.
EVENTS = "E3SM-OCUDU-RAN-EVENTS"

# tests/unittests/dapp/e3_ran_events_vectors.h: golden_indication_hex, golden_subscription_hex.
INDICATION_GOLDEN_HEX = (
    "00033000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c5000f11080800000ab0209040002"
    "000a0028000c000700333000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c2be063460105"
    "80210480ff002bc07fffff7e04c0fe00a104c0ff007d0000000000000000050006000000000000000003ff8405000000010000000246"
    "0101f500f11000000000000019b00007000000000000019b004d000100033000026002010011001300041861684accc3cd15000000e5f4c8"
    "f368c0ee6b2801000000000000000c62000000000001e240403db800330033001400104400f110808000000102000001000a001400140010"
    "0000f110008003010001000a00150014001002460100000004001400020c1b01020300800104400bb902460200010004001480020c1b0102"
    "0300000104400bb900027e00004601800186a04007d00f0201801b140480ff002b03c0fe010380ff01038002031c00014602800186a04007"
    "d00f0201700480ff002b03c0fe010380ff01"
)
SUBSCRIPTION_GOLDEN_HEX = "7e000000460100014801f380"
# tests/unittests/dapp/e3_ran_events_vectors.h: golden_appended_hex (the streams from 14 on).
APPENDED_GOLDEN_HEX = (
    "00143000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c80116000000003460126007828"
    "0249f07000003000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c800f5fc08000034601"
    "000001007b7c96973000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c800b0031800003"
    "0004800f12063000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c811141000346010580"
    "021b0102400bb90104003000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c81102a0003"
    "460105801b0102400bb90404083000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8208"
    "40000346010002803000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c82061800030002"
    "003000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c830d000000000100000002460101"
    "f53000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8311650000000100000002460101"
    "f56012d6873000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c84140400000000010000"
    "00020000000123456789004d3000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c841764"
    "8000000001000000020000000123456789004d1009c43000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b280100"
    "0000000000000c850c0000000000010000000200293000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b28010000"
    "00000000000c8514728000000001000000020029c0ee6b28001003203000026002010011001300041861684accc3cd15000000e5f4c8f368"
    "c0ee6b2801000000000000000c875a70011170400248280a006490032c00000000001295d000034003290004000000000012a57000010005"
    "0000000000001d4c4008340000000002e4a9604002bc0064000000000000000900000000001f40b5a40000123456789abc30000260020100"
    "11001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c884240011170400228277440780002000000000000ea"
    "600076000000000000e67800010000000100014050140000000001d905c00075000000000000000000000000000130000260020100110013"
    "00041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c895200000340014a2724000000000000000000000000000000"
    "0040019000060000000000094ed000000000000023280002000540018e00004012c00000000017b8ff8000000000000040012c0062000000"
    "0000003000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8a3d00000340012827130040"
    "00000000000000007d00003c00000000000079180002000140038400000000005b8d8000000000003c000000000000000000003000026002"
    "010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8b144001117040020d000400064011948001879a"
    "00033000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8c100000034001412404054005"
    "e3000000023000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8d146800030104800100"
    "0280020001000980801234563000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8d0e00"
    "80011170018001000200090080"
)

# tests/unittests/dapp/e3_ran_events_vectors.h: golden_slot_hex (streams 28 and 29).
SLOT_GOLDEN_HEX = (
    "00033000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8e1e6000000001234567890007"
    "18776f28ca5f4d1518776f3167be7f15800c403000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b280100000000"
    "0000000c8e14000000000000000014000018776f28c3038000003000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee"
    "6b2801000000000000000c8f1d4001020304050607082000000000000003ea00000000000003e80005033000026002010011001300041861"
    "684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c8f1c00000000000000004d010000000000000fa00000000000000fa000"
    "01"
)
# tests/unittests/dapp/e3_ran_events_vectors.h: golden_msg_copy_hex (stream 20).
MSG_COPY_GOLDEN_HEX = (
    "00013000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b2801000000000000000c861b604005000000060000"
    "0000010000000246010000061dec89d057663000026002010011001300041861684accc3cd15000000e5f4c8f368c0ee6b280100"
    "0000000000000c862f5f8901000e4023288000000001000000020003c0ee6b28010000000123456789004d0029c0ee6b28000004"
    "200e000f"
)


class RanEventsCodecTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.codec = load_codec()

    def test_the_agents_octets_decode_field_by_field(self):
        records = ran_events.decode_records(self.codec, bytes.fromhex(INDICATION_GOLDEN_HEX))
        self.assertEqual([record.stream for record in records], ["slice.allocation", "fapi.crc", "ue.identity", "slot.snapshot"])

        slice_record = records[0]
        self.assertEqual(slice_record.cell, 2)
        self.assertEqual(
            slice_record.radio_time,
            RadioTime(frame=513, slot=17, slots_per_frame=20, hyper_frame=4, utc_ns=1756800000123456789, cell=2),
        )
        self.assertEqual((slice_record.monotonic_ns, slice_record.sequence, slice_record.dropped), (987654321000, 4000000001, 12))
        self.assertEqual(
            slice_record.fields,
            {
                "plmnIdentity": "00101", "sNSSAI": Snssai(1, 0xAB), "sliceId": 2, "priority": 9, "nofSlices": 4,
                "dedicatedRbs": 2, "minRbs": 10, "maxRbs": 40, "pdschRbs": 12, "puschRbs": 7, "cellNofRbs": 51,
            },
        )
        self.assertEqual(slice_record["maxRbs"], 40)
        self.assertEqual(slice_record.telemetry_id, RAN_EVENTS_IDS["slice.allocation"])

        crc = records[1].fields
        self.assertEqual((crc["handle"], crc["rnti"], crc["harqId"], crc["tbCrcStatus"], crc["rapId"]), (99, 0x4601, 5, True, 33))
        self.assertEqual((crc["ulSinrMetric"], crc["timingAdvanceOffsetNs"], crc["rssi"], crc["rsrp"]), (21.5, -130, -40.25, -62.5))

        identity = records[2]
        self.assertIsNone(identity.cell)
        self.assertIsNone(identity.radio_time)
        self.assertEqual((identity.monotonic_ns, identity.sequence, identity.dropped), (5, 6, 0))
        self.assertEqual(
            identity.fields,
            {
                "source": "du", "event": "update", "duUeIndex": 5, "cuCpUeIndex": 0x100000002, "cRnti": 0x4601, "nrPci": 501,
                "plmnIdentity": "00101", "nrCellIdentity": 0x19B0, "tac": 7, "gnbDuId": 411, "gnbDuUeF1apId": 77,
                "pCellIndex": 1, "cuCpDuIndex": 3,
            },
        )

        snapshot = records[3].fields
        self.assertEqual((snapshot["slotCount"], snapshot["decisionNs"]), (123456, 15800))
        self.assertEqual((snapshot["cellNofDlRbs"], snapshot["dlRbsUsed"], snapshot["ulRbsUsed"]), (51, 20, 16))
        self.assertEqual((snapshot["grantsTruncated"], snapshot["uesTruncated"]), (False, True))
        self.assertEqual([s["sNSSAI"] for s in snapshot["slices"]], [Snssai(1, 1), Snssai(1, None)])
        self.assertEqual([s["maxRbs"] for s in snapshot["slices"]], [20, 21])
        dl, ul = snapshot["dlGrants"][0], snapshot["ulGrants"][0]
        self.assertEqual((dl["rnti"], dl["rbStart"], dl["rbSize"], dl["mcsIndex"], dl["tbSize"], dl["newData"]), (0x4601, 4, 20, 27, 3001, True))
        self.assertEqual((ul["rnti"], ul["rbBitmap"], ul["newData"], ul["k"]), (0x4602, True, False, 4))
        first, second = snapshot["ues"]
        self.assertEqual((first["rnti"], first["dlPendingBytes"], first["widebandCqi"], first["pendingSr"]), (0x4601, 100000, 15, True))
        self.assertEqual((first["dlMcs"], first["ulMcs"], first["powerHeadroom"], first["dlOlla"]), (27, 20, 12.0, -0.25))
        self.assertEqual((second["fallback"], second["dlRetxPending"], second["ulRetxPending"]), (True, True, True))
        self.assertNotIn("dlMcs", second)
        self.assertNotIn("powerHeadroom", second)

    def test_an_srs_pdu_of_ul_tti_states_its_resource_parameters(self):
        # Extension additions of RanEvents-FapiUlTtiPdu, see tests/unittests/dapp/e3_ran_events_vectors.h: ul_tti_srs.
        golden = self.codec.decode("RanEvents-IndicationData", bytes.fromhex(INDICATION_GOLDEN_HEX))
        header = golden["records"][0]["header"]
        pdu = {
            "pduType": "srs", "pduIndex": 2, "rnti": 0x4602, "handle": 7, "bwpStart": 0, "bwpSize": 52, "rbStart": 0,
            "rbSize": 0, "startSymbolIndex": 13, "nrOfSymbols": 1, "nrOfLayers": 0, "mcsIndex": 0, "mcsTable": 0,
            "qamModOrder": 0, "rvIndex": 0, "harqProcessId": 0, "newData": False, "puschData": False,
            "puschUci": False, "tbSize": 0, "formatType": 0, "srFlag": False, "bitLenHarq": 0,
            "csiPart1BitLength": 0, "numPrachOcas": 0, "indexFdRa": 0, "prachStartPreamble": 0,
            "numPreambleIndices": 0,
        }
        srs = {"srsRepetitions": 1, "srsResourceType": 2, "srsPeriodicitySlots": 40, "srsSlotOffset": 7}

        def records_of(body):
            payload = self.codec.encode(
                "RanEvents-IndicationData", {**golden, "records": [{"header": header, "body": ("fapiUlTti", body)}]})
            return payload, ran_events.decode_records(self.codec, payload)

        plain_octets, plain = records_of(pdu)
        srs_octets, with_srs = records_of({**pdu, **srs})
        self.assertEqual(plain[0].stream, "fapi.ul_tti")
        self.assertNotIn("srsPeriodicitySlots", plain[0].fields)
        self.assertGreater(len(srs_octets), len(plain_octets))
        record = with_srs[0]
        self.assertEqual(
            (record["srsRepetitions"], record["srsResourceType"], record["srsPeriodicitySlots"], record["srsSlotOffset"]),
            (1, 2, 40, 7))
    def test_the_appended_streams_decode_field_by_field(self):
        records = ran_events.decode_records(self.codec, bytes.fromhex(APPENDED_GOLDEN_HEX))
        self.assertEqual([record.stream for record in records], ["sched.input"] * 3 + ["sched.harq"] * 2 + ["ue.lifecycle"] * 2 + ["rrc.procedure"] * 2 + ["ngap.procedure"] * 2 + ["e1ap.bearer"] * 2 + ["pdcp.dl", "pdcp.ul", "rlc.dl", "rlc.ul", "pdcp.event", "rlc.event"] + ["bearer.identity"] * 2)
        self.assertEqual(records[0].telemetry_id, RAN_EVENTS_IDS["sched.input"])
        self.assertEqual(records[0].cell, 2)

        bsr, phr, buffer_state = (record.fields for record in records[:3])
        self.assertEqual((bsr["kind"], bsr["duUeIndex"], bsr["rnti"], bsr["bsrFormat"]), ("ulBsr", 3, 0x4601, "longBsr"))
        self.assertEqual(
            bsr["lcgBufferSizes"],
            [{"lcgId": 0, "bufferSize": 120}, {"lcgId": 2, "bufferSize": 150000}, {"lcgId": 7, "bufferSize": 0}],
        )
        self.assertNotIn("phType", bsr)
        self.assertEqual((phr["kind"], phr["phType"], phr["servCellIndex"], phr["phEntries"], phr["phTruncated"]), ("ulPhr", "type1", 0, 1, False))
        self.assertEqual((phr["phMin"], phr["phMax"], phr["pCmaxMin"], phr["pCmaxMax"]), (-5, -4, 22, 23))
        self.assertEqual((buffer_state["kind"], buffer_state["lcid"], buffer_state["dlBufferBytes"]), ("dlBufferState", 4, 987654))
        self.assertNotIn("rnti", buffer_state)
        self.assertEqual(buffer_state["lcgBufferSizes"], [])

        retx, feedback = records[3].fields, records[4].fields
        self.assertEqual(records[3].telemetry_id, RAN_EVENTS_IDS["sched.harq"])
        self.assertEqual((retx["direction"], retx["event"], retx["duUeIndex"], retx["rnti"]), ("dl", "retx", 3, 0x4601))
        self.assertEqual((retx["harqProcessId"], retx["newDataIndicator"], retx["rvIndex"]), (5, True, 2))
        self.assertEqual((retx["mcsIndex"], retx["mcsTable"], retx["nrOfLayers"], retx["tbSize"]), (27, 1, 2, 3001))
        self.assertEqual((retx["nofRetxs"], retx["maxNofRetxs"], retx["tbDiscarded"]), (1, 4, False))
        self.assertNotIn("harqFeedback", retx)
        self.assertEqual((feedback["direction"], feedback["event"], feedback["harqFeedback"]), ("ul", "feedback", "nack"))
        self.assertEqual((feedback["nofRetxs"], feedback["tbDiscarded"]), (4, True))
        self.assertNotIn("rvIndex", feedback)

        creation, removal = records[5].fields, records[6].fields
        self.assertEqual(records[5].telemetry_id, RAN_EVENTS_IDS["ue.lifecycle"])
        self.assertEqual(
            creation,
            {"event": "creation", "duUeIndex": 3, "cRnti": 0x4601, "pCellIndex": 2, "startsInFallback": True, "cfra": False},
        )
        self.assertEqual(removal, {"event": "removal", "duUeIndex": 3, "pCellIndex": 2, "startsInFallback": False, "cfra": False})

        self.assertEqual(records[7].telemetry_id, RAN_EVENTS_IDS["rrc.procedure"])
        self.assertEqual(
            records[7].fields,
            {"procedure": "rrcSetup", "event": "started", "cuCpUeIndex": 0x100000002, "cRnti": 0x4601, "nrPci": 501},
        )
        self.assertEqual(
            records[8].fields,
            {
                "procedure": "rrcReconfiguration", "event": "completed", "cuCpUeIndex": 0x100000002, "cRnti": 0x4601,
                "nrPci": 501, "outcome": "failure", "durationUs": 1234567,
            },
        )

        self.assertEqual(records[9].telemetry_id, RAN_EVENTS_IDS["ngap.procedure"])
        self.assertEqual(
            records[9].fields,
            {
                "procedure": "pduSessionResourceSetup", "event": "started", "cuCpUeIndex": 0x100000002,
                "amfUeNgapId": 0x0123456789, "ranUeNgapId": 77,
            },
        )
        self.assertEqual(
            records[10].fields,
            {
                "procedure": "pduSessionResourceSetup", "event": "completed", "cuCpUeIndex": 0x100000002,
                "amfUeNgapId": 0x0123456789, "ranUeNgapId": 77, "outcome": "success", "durationUs": 2500,
            },
        )

        self.assertEqual(records[11].telemetry_id, RAN_EVENTS_IDS["e1ap.bearer"])
        self.assertEqual(
            records[11].fields,
            {"procedure": "bearerContextSetup", "event": "started", "cuCpUeIndex": 0x100000002, "gnbCuCpUeE1apId": 41},
        )
        self.assertEqual(
            records[12].fields,
            {
                "procedure": "bearerContextModification", "event": "completed", "cuCpUeIndex": 0x100000002,
                "gnbCuCpUeE1apId": 41, "gnbCuUpUeE1apId": 4000000000, "outcome": "success", "durationUs": 800,
            },
        )

        self.assertEqual(records[13].telemetry_id, RAN_EVENTS_IDS["pdcp.dl"])
        self.assertEqual(
            records[13].fields,
            {
                "ueIndex": 70000, "rbType": "drb", "rbId": 2, "rlcMode": "am", "windowUs": 10250, "discardTimerMs": 100,
                "reestablished": True, "stopped": False, "nofSdus": 812, "sduBytes": 1218000, "nofDroppedSdus": 3,
                "nofPdus": 809, "nofRetxPdus": 4, "pduBytes": 1222000, "nofControlPdus": 1, "nofDiscardedSdus": 5,
                "discardedBytes": 7500, "delayMaxUs": 2100, "delaySumNs": 48540000,
                "delayHistogram": [700, 100, 0, 0, 0, 9, 0, 0], "bufferSdus": 31, "bufferBytes": 46500,
                "holArrivalNs": 0x123456789ABC,
            },
        )
        self.assertEqual(records[14].telemetry_id, RAN_EVENTS_IDS["pdcp.ul"])
        self.assertEqual(
            records[14].fields,
            {
                "ueIndex": 70000, "rbType": "drb", "rbId": 2, "rlcMode": "um", "windowUs": 10100, "reestablished": False,
                "stopped": True, "nofPdus": 120, "nofControlPdus": 2, "pduBytes": 60000, "nofSdus": 118, "sduBytes": 59000,
                "nofDroppedPdus": 1, "nofIntegrityFailures": 0, "nofLostPdus": 1, "nofReorderingTimeouts": 1,
                "delayMaxUs": 20500, "delaySumNs": 31000000, "delayHistogram": [117, 0, 0, 0, 0, 0, 0, 1],
            },
        )
        self.assertEqual(records[15].telemetry_id, RAN_EVENTS_IDS["rlc.dl"])
        self.assertEqual(
            records[15].fields,
            {
                "duUeIndex": 3, "rbType": "drb", "rbId": 1, "rlcMode": "am", "part": "lower", "windowUs": 10020,
                "stopped": False, "nofSdus": 0, "nofDroppedSdus": 0, "sduBytes": 0, "nofDiscardedSdus": 0,
                "nofDiscardFailures": 0, "nofPdus": 400, "nofRetxPdus": 6, "pduBytes": 610000, "retxBytes": 9000,
                "nofStatusTx": 2, "nofStatusRx": 5, "nofSdusSent": 398, "nofMaxRetx": 0, "delayMaxUs": 4800,
                "delaySumNs": 398000000, "delayHistogram": [0, 0, 0, 300, 98, 0, 0, 0],
            },
        )
        self.assertEqual(records[16].telemetry_id, RAN_EVENTS_IDS["rlc.ul"])
        self.assertEqual(
            records[16].fields,
            {
                "duUeIndex": 3, "rbType": "drb", "rbId": 1, "rlcMode": "um", "windowUs": 10003, "stopped": False,
                "nofPdus": 64, "nofControlPdus": 0, "pduBytes": 32000, "nofSdus": 60, "sduBytes": 31000, "nofLostPdus": 2,
                "nofMalformedPdus": 1, "delayMaxUs": 900, "delaySumNs": 6000000, "delayHistogram": [0, 0, 60, 0, 0, 0, 0, 0],
            },
        )
        self.assertEqual(records[17].telemetry_id, RAN_EVENTS_IDS["pdcp.event"])
        self.assertEqual(
            records[17].fields,
            {"ueIndex": 70000, "rbType": "drb", "rbId": 2, "direction": "dl", "event": "discard", "count": 262150,
             "bytes": 4500, "delayUs": 100250, "value": 3},
        )
        self.assertEqual(records[18].telemetry_id, RAN_EVENTS_IDS["rlc.event"])
        self.assertEqual(
            records[18].fields,
            {"duUeIndex": 3, "rbType": "drb", "rbId": 1, "rlcMode": "am", "direction": "dl", "event": "pduRetx",
             "firstSegment": True, "lastSegment": False, "sn": 1029, "bytes": 1507, "delayUs": 0, "value": 2},
        )
        self.assertEqual(records[19].telemetry_id, RAN_EVENTS_IDS["bearer.identity"])
        self.assertEqual(
            records[19].fields,
            {"source": "du", "event": "setup", "ueIndex": 3, "drbId": 1, "lcid": 4, "f1uUlTeid": 0x10002,
             "f1uDlTeid": 0x20001, "fiveQi": 9, "sNSSAI": Snssai(1, 0x123456)},
        )
        self.assertEqual(
            records[20].fields,
            {"source": "cuUp", "event": "setup", "ueIndex": 70000, "drbId": 1, "f1uUlTeid": 0x10002, "fiveQi": 9,
             "sNSSAI": Snssai(1)},
        )

    def test_the_slot_clock_and_the_applied_controls_decode_field_by_field(self):
        records = ran_events.decode_records(self.codec, bytes.fromhex(SLOT_GOLDEN_HEX))
        self.assertEqual([record.stream for record in records], ["slot.clock"] * 2 + ["slot.control_applied"] * 2)
        self.assertEqual(records[0].telemetry_id, 28)
        self.assertEqual(records[2].telemetry_id, 29)
        synchronised, free_running, missed, quiet = records
        self.assertEqual(
            synchronised.fields,
            {"slotCount": 0x123456789, "hyperFrame": 7, "utc": 1763000000123456789, "tai": 1763000037123456789,
             "synchronised": True, "maxErrorUs": 12, "timingSource": "hostClockGpsEpoch"},
        )
        self.assertEqual(
            ran_events.slot_clock_gps_ns(synchronised),
            1763000037123456789 - (315964800 + 19) * 1_000_000_000,
        )
        self.assertEqual(
            free_running.fields,
            {"slotCount": 20, "hyperFrame": 0, "utc": 1763000000000000000, "synchronised": False,
             "timingSource": "radio"},
        )
        self.assertIsNone(ran_events.slot_clock_gps_ns(free_running))
        # The header slot has 20 slots per frame: the start of a later slot is extrapolated by 0.5 ms per slot.
        slots_per_frame = free_running.radio_time.slots_per_frame
        self.assertEqual(
            ran_events.slot_start_utc_ns(free_running, 30),
            1763000000000000000 + 10 * (10_000_000 // slots_per_frame),
        )
        self.assertEqual(
            missed.fields,
            {"requestId": 0x0102030405060708, "result": "targetSlotMissed", "kind": "sliceAllocation",
             "slotCount": 1002, "targetSlotCount": 1000, "hyperFrame": 5, "client": 3},
        )
        self.assertEqual(ran_events.control_lateness_slots(missed), 2)
        self.assertEqual(
            quiet.fields,
            {"requestId": 77, "result": "applied", "kind": "quietWindow", "slotCount": 4000,
             "targetSlotCount": 4000, "hyperFrame": 1},
        )
        self.assertEqual(ran_events.control_lateness_slots(quiet), 0)

    def test_message_copies_decode_with_their_octets(self):
        records = ran_events.decode_records(self.codec, bytes.fromhex(MSG_COPY_GOLDEN_HEX))
        self.assertEqual([record.stream for record in records], ["msg.copy"] * 2)
        self.assertEqual(records[0].telemetry_id, 20)
        self.assertEqual(
            records[0].fields,
            {
                "interface": "rrc", "direction": "incoming", "messageType": 5, "procedureCode": 0, "messageBytes": 6,
                "truncated": False, "cuCpUeIndex": 0x100000002, "cRnti": 0x4601, "srb": 0,
                "message": bytes([0x1D, 0xEC, 0x89, 0xD0, 0x57, 0x66]),
            },
        )
        self.assertEqual(
            records[1].fields,
            {
                "interface": "ngap", "direction": "outgoing", "messageType": 1, "procedureCode": 14,
                "messageBytes": 9000, "truncated": True, "cuCpUeIndex": 0x100000002, "gnbCuUeF1apId": 3,
                "gnbDuUeF1apId": 4000000001, "amfUeNgapId": 0x0123456789, "ranUeNgapId": 77, "gnbCuCpUeE1apId": 41,
                "gnbCuUpUeE1apId": 4000000000, "message": bytes([0x20, 0x0E, 0x00, 0x0F]),
            },
        )

    def test_what_this_codec_writes_reads_back_the_same(self):
        # Not octet for octet: asn1c and asn1tools write a REAL with different (both valid) mantissa lengths.
        decoded = self.codec.decode("RanEvents-IndicationData", bytes.fromhex(INDICATION_GOLDEN_HEX))
        again = self.codec.decode("RanEvents-IndicationData", self.codec.encode("RanEvents-IndicationData", decoded))
        self.assertEqual(again, decoded)

    def test_subscription_data_is_what_the_agent_reads(self):
        encoded = ran_events.subscription_data(
            self.codec, cell=0, rnti_filter=[0x4601], sample_every_n=2, drop_policy="coalesceLatest",
            maximum_records_per_second=500, snapshot_ues=True,
        )
        self.assertEqual(encoded.hex(), SUBSCRIPTION_GOLDEN_HEX)
        self.assertEqual(self.codec.decode("RanEvents-SubscriptionData", ran_events.subscription_data(self.codec)), {})
        with self.assertRaises(ValueError):
            ran_events.subscription_data(self.codec, drop_policy="newest")

    def test_plmn_octets_follow_ts_38_473(self):
        self.assertEqual(ran_events.plmn_from_text("00101"), bytes.fromhex("00f110"))
        self.assertEqual(ran_events.plmn_to_text(bytes.fromhex("00f110")), "00101")
        self.assertEqual(ran_events.plmn_to_text(ran_events.plmn_from_text("310410")), "310410")
        with self.assertRaises(ValueError):
            ran_events.plmn_from_text("1")


# tests/unittests/dapp/e3_rc_function_test.cpp: the_codec_matches_the_golden_vectors_that_python_shares.
RC_CONTROL_GOLDEN_HEX = "20000200060000004000f11080800000010000f11000a87850"
RC_OUTCOME_GOLDEN_HEX = "20000000000001e240"


class RcCodecTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.codec = load_codec()

    def test_the_control_message_is_what_the_agent_reads(self):
        group = PolicyRatioGroup([PolicyMember("00101", sst=1, sd=1), PolicyMember("00101", sst=1)], min_ratio=40, max_ratio=60, dedicated_ratio=20)
        self.assertEqual(rc.control_message(self.codec, [group], cell=0).hex(), RC_CONTROL_GOLDEN_HEX)
        decoded = self.codec.decode("E3RC-ControlMessage", bytes.fromhex(RC_CONTROL_GOLDEN_HEX))
        self.assertEqual(decoded["header"], {"ricStyleType": 2, "ricControlActionID": 6, "cell": 0})
        self.assertEqual(decoded["message"][0], "sliceLevelPrbQuota")

    def test_the_function_data_carries_the_definition_of_the_report_services(self):
        data = {"actions": [{"controlIdentifier": 1, "ricStyleType": 2, "ricControlActionID": 6,
                             "name": b"Slice-level PRB quota", "slotTargeted": True}],
                "cells": [], "reportDefinition": bytes([0xDE, 0xF1, 0x9E])}
        decoded = rc.decode_function_data(self.codec, self.codec.encode("E3RC-RanFunctionData", data))
        self.assertEqual(bytes(decoded["reportDefinition"]), bytes([0xDE, 0xF1, 0x9E]))
        header, message = rc.report_octets(rc.report_subscription_data(b"\x01\x02", b"\x03"))
        self.assertEqual((header, message), (b"\x01\x02", b"\x03"))

    def test_the_outcome_is_what_the_agent_writes(self):
        outcome = self.codec.decode("E3RC-ControlOutcome", bytes.fromhex(RC_OUTCOME_GOLDEN_HEX))
        self.assertEqual(outcome["result"], "appliedPartially")
        result = rc.SliceQuotaResult.from_control(self.codec, type("R", (), {"outcome": bytes.fromhex(RC_OUTCOME_GOLDEN_HEX), "applied_time": None}))
        self.assertEqual((result.applied_partially, result.slot_count, result.applied_time), (True, 123456, None))

    def test_ratios_and_members_are_checked_before_they_are_sent(self):
        member = PolicyMember("00101", sst=1, sd=1)
        for minimum, maximum, dedicated in ((30, 20, 0), (10, 20, 15), (0, 101, 0)):
            with self.assertRaises(ValueError):
                PolicyRatioGroup([member], min_ratio=minimum, max_ratio=maximum, dedicated_ratio=dedicated)
        with self.assertRaises(ValueError):
            PolicyRatioGroup([])


class RadioTimeTests(unittest.TestCase):
    def test_a_slot_advances_across_frames_and_hyper_frames(self):
        start = RadioTime(frame=1023, slot=18, slots_per_frame=20, hyper_frame=1023, utc_ns=5, cell=1)
        self.assertEqual(start.advanced(1), RadioTime(1023, 19, 20, 1023, None, 1))
        self.assertEqual(start.advanced(2), RadioTime(0, 0, 20, 0, None, 1))
        self.assertEqual(RadioTime(5, 3, 20).advanced(45), RadioTime(7, 8, 20))
        self.assertTrue(RadioTime(5, 3, 20, hyper_frame=2).same_slot(RadioTime(5, 3, 20)))
        self.assertFalse(RadioTime(5, 3, 20, hyper_frame=2).same_slot(RadioTime(5, 3, 20, hyper_frame=3)))
        self.assertEqual(RadioTime(1, 2, 20, hyper_frame=1).slot_index, (1024 + 1) * 20 + 2)

    def test_time_targets_and_alignments_are_checked_before_they_are_sent(self):
        self.assertEqual(encode_time_target("next"), ("next", None))
        self.assertEqual(encode_time_target(8), ("relativeSlots", 8))
        self.assertEqual(encode_time_target(RadioTime(5, 3, 20, cell=0)), ("absolute", {"frame": 5, "slot": 3, "slotsPerFrame": 20, "cell": 0}))
        for bad in (0, 20481, "soon"):
            with self.assertRaises(ValueError):
                encode_time_target(bad)
        self.assertEqual(TimeAlignment(10, 3, cell=1).to_asn(), {"everyNSlots": 10, "phase": 3, "cell": 1})
        for every, phase in ((0, 0), (10, 10), (10241, 0)):
            with self.assertRaises(ValueError):
                TimeAlignment(every, phase)


def live(cls):
    return unittest.skipUnless(SERVER, "set OCUDU_E3AP_TEST_SERVER or pass --server to run live tests")(cls)


@live
class LiveRanFunctionTests(unittest.TestCase):
    """Against e3ap_test_server --synthetic-ran 1, whose cell is synthetic: 30 kHz, 51 RBs, slices {00101, 1, 1}
    (10..20 RBs) and {00101, 1, 2} (0..51 RBs), one slot every 500 us. See the head of
    tests/unittests/dapp/fixtures/e3ap_test_server.cpp."""

    agent: TestAgent
    #: Numbers under which the agent serves telemetry, management, E3SM-RC and the RAN events.
    function_ids = (RAN_FUNCTION_TELEMETRY, RAN_FUNCTION_MANAGEMENT, RAN_FUNCTION_RC, RAN_FUNCTION_RAN_EVENTS)
    #: Number under which it serves E3SM-ISAC, which python/tests/test_isac.py covers.
    isac_id = 12

    @classmethod
    def setUpClass(cls):
        if not sctp_available():
            raise unittest.SkipTest("this kernel cannot open an SCTP association over loopback")
        cls.agent = TestAgent(
            SERVER,
            extra_arguments=("--synthetic-ran", "1", "--ran-function-ids",
                             ",".join(str(i) for i in cls.function_ids + (cls.isac_id,))),
        )
        cls.agent.start()

    @classmethod
    def tearDownClass(cls):
        cls.agent.cleanup()

    def client(self, **kwargs) -> E3Client:
        kwargs.setdefault("dapp_name", "python-ran-functions")
        kwargs.setdefault("timeout", 5.0)
        kwargs.setdefault("capabilities", E3AP_SUPPORTED_CAPABILITIES)
        client = E3Client("127.0.0.1", self.agent.port, **kwargs)
        self.addCleanup(client.close)
        client.setup()
        return client

    def slice_records(self, client: E3Client, until_slot_index: int, seconds: float = 10.0):
        """slice.allocation records of slice SD 1, in order, up to and including the given slot."""
        records = []
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            indication = client.next_indication(timeout=0.5)
            if indication is None or indication.stream != "slice.allocation":
                continue
            records.extend(record for record in indication.records if record["sNSSAI"] == Snssai(1, 1))
            if records and records[-1].radio_time.slot_index >= until_slot_index:
                return records
        self.fail("the slice.allocation stream did not reach the slot")

    def test_setup_grants_radio_time_and_describes_functions_15_and_17(self):
        client = self.client()
        setup = client.setup_result
        self.assertTrue(setup.granted("radioTime"))
        events = client.ran_function(EVENTS)
        self.assertIs(events, setup.ran_functions[self.function_ids[3]])
        self.assertEqual((events.name, events.version, events.control_ids), ("E3SM-OCUDU-RAN-EVENTS", "1.0.0", []))
        # msg.copy carries UE identities and NAS messages: the loopback agent, as a gNB, offers it only when configured.
        offered = sorted(value for name, value in RAN_EVENTS_IDS.items() if name != "msg.copy")
        self.assertEqual(events.telemetry_ids, offered)
        self.assertEqual(
            {stream["name"]: stream["telemetryId"] for stream in events.data["streams"]},
            {name: value for name, value in RAN_EVENTS_IDS.items() if name != "msg.copy"},
        )
        self.assertEqual([stream["name"] for stream in events.data["streams"] if stream["slotAligned"]], ["slot.snapshot"])
        control = client.ran_function("E3SM-RC")
        self.assertIs(control, setup.ran_functions[self.function_ids[2]])
        self.assertEqual((control.name, control.telemetry_ids, control.control_ids), ("E3SM-RC", [], [1]))
        self.assertEqual(control.data["cells"], [{"cell": 0, "nofPrbs": 51, "minimumLeadSlots": 2}])
        action = control.data["actions"][0]
        self.assertEqual((action["ricStyleType"], action["ricControlActionID"], action["slotTargeted"]), (2, 6, True))
        # A client that did not ask for radioTime is told no slot and cannot use the slot grid.
        plain = self.client(capabilities=ocudu_e3.E3AP_DEFAULT_CAPABILITIES)
        self.assertFalse(plain.granted("radioTime"))
        with self.assertRaises(E3ProtocolError):
            plain.subscribe(["slot.snapshot"], ran_function=EVENTS, time_alignment=TimeAlignment(10))

    def test_every_service_model_is_found_by_its_name_under_the_number_of_this_ran(self):
        client = self.client()
        setup = client.setup_result
        names = ("E3SM-OCUDU-PHY-DATA", "E3SM-DAPP-MGMT", "E3SM-RC", "E3SM-OCUDU-RAN-EVENTS")
        self.assertEqual(tuple(client.ran_function(name).ran_function_id for name in names), self.function_ids)
        self.assertEqual(sorted(setup.ran_functions), sorted(self.function_ids + (self.isac_id,)))
        self.assertEqual((setup.telemetry.ran_function_id, setup.management.ran_function_id), self.function_ids[:2])
        self.assertIs(client.ran_function(self.function_ids[3]), client.ran_function(EVENTS))
        self.assertIs(client.ran_function(EVENTS, version="1"), client.ran_function(EVENTS))
        self.assertIsNone(setup.ran_function(EVENTS, version="2"))
        self.assertTrue(setup.telemetry.streams, "the telemetry function data is read whatever its number")
        # Telemetry by default, its stream names and its decoder; management through its helpers.
        telemetry = client.subscribe(["pusch.crc"], periodicity_us=0)
        self.assertEqual((telemetry.ran_function_id, telemetry.telemetry_ids), (self.function_ids[0], [2]))
        # The RAN events by name: its stream names, and its decoder for the indications of that subscription.
        events = client.subscribe(["fapi.crc"], ran_function=EVENTS)
        self.assertEqual((events.ran_function_id, events.telemetry_ids), (self.function_ids[3], [6]))
        seen = {}
        deadline = time.monotonic() + 10
        while len(seen) < 2 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is not None:
                seen[indication.subscription_id] = indication
        self.assertEqual(type(seen[telemetry.subscription_id].record).__name__, "PuschCrcRecord")
        self.assertEqual((seen[events.subscription_id].stream, seen[events.subscription_id].records[0].stream), ("fapi.crc", "fapi.crc"))
        self.assertEqual(client.health()["code"], "success")
        # A service model that this RAN does not serve is refused before anything is sent.
        with self.assertRaises(E3ProtocolError) as unknown:
            client.subscribe(["fapi.crc"], ran_function="E3SM-NOT-SERVED")
        self.assertEqual(unknown.exception.cause, "unsupportedRanFunction")
        self.assertIn("E3SM-OCUDU-RAN-EVENTS", unknown.exception.detail)
        self.assertIsNone(setup.ran_function("E3SM-NOT-SERVED"))

    def test_a_root_grammar_client_knows_the_functions_by_the_default_numbers_only(self):
        # A peer of the root grammar is sent no name: only the numbers OCUDU uses by default tell the service model.
        client = self.client(capabilities=None)
        self.assertEqual({function.name for function in client.setup_result.ran_functions.values()}, {""})
        if self.function_ids == LiveRanFunctionTests.function_ids:
            self.assertEqual(client.ran_function(EVENTS).ran_function_id, RAN_FUNCTION_RAN_EVENTS)
            self.assertIsNotNone(client.ran_function(EVENTS).data)
            self.assertEqual(client.health()["code"], "success")
        else:
            self.assertEqual({function.service_model for function in client.setup_result.ran_functions.values()}, {""})
            with self.assertRaises(E3ProtocolError) as unknown:
                client.ran_function(EVENTS)
            self.assertEqual(unknown.exception.cause, "unsupportedRanFunction")
            # The number still reaches the function: the dApp then names the streams by their identifiers.
            subscription = client.subscribe([2], ran_function=self.function_ids[0])
            self.assertEqual(subscription.ran_function_id, self.function_ids[0])

    def test_a_slot_snapshot_by_reference_is_read_from_the_shared_region(self):
        client = self.client()
        self.assertTrue(client.granted("dataChannel"))
        subscription = client.subscribe(
            ["slot.snapshot"], ran_function=EVENTS, time_alignment=TimeAlignment(every_n_slots=20, phase=5),
            by_reference=True, minimum_by_reference_bytes=0, subscription_data=None,
        )
        self.assertEqual(subscription.shared_region.memory_domain, "sharedFd")
        self.assertIsNotNone(subscription.region_reader)
        seen = []
        deadline = time.monotonic() + 10
        while len(seen) < 3 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is not None and indication.stream == "slot.snapshot":
                seen.append(indication)
        self.assertEqual(len(seen), 3)
        for indication in seen:
            self.assertIsNotNone(indication.by_reference)
            self.assertEqual((indication.by_reference.layout_id, indication.by_reference.element_type), (1, "uint8"))
            (record,) = indication.records
            self.assertTrue(indication.radio_time.same_slot(record.radio_time))
            self.assertEqual(record.radio_time.slot_index % 20, 5)
            self.assertEqual([s["sNSSAI"] for s in record["slices"]], [Snssai(1, 1), Snssai(1, 2)])
        self.assertEqual(client.torn_reads, 0)
        # A subscription by reference to seam streams alone names no region and is served in band.
        seams = client.subscribe(["slice.allocation"], ran_function=EVENTS, by_reference=True)
        self.assertIsNone(seams.shared_region)
        self.assertTrue(self.slice_records(client, 0))

    def test_slot_snapshot_arrives_on_the_slot_grid(self):
        client = self.client()
        subscription = client.subscribe(
            ["slot.snapshot"], ran_function=EVENTS, time_alignment=TimeAlignment(every_n_slots=20, phase=5)
        )
        # Twenty slots of 500 us.
        self.assertEqual(subscription.granted_periodicity_us, 10000)
        seen = []
        deadline = time.monotonic() + 10
        while len(seen) < 6 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is not None and indication.stream == "slot.snapshot":
                seen.append(indication)
        self.assertEqual(len(seen), 6)
        for indication in seen:
            (record,) = indication.records
            self.assertEqual(indication.subscription_id, subscription.subscription_id)
            # The E3AP radio time of the indication is the slot of its record.
            self.assertTrue(indication.radio_time.same_slot(record.radio_time))
            self.assertEqual((indication.radio_time.cell, indication.radio_time.slots_per_frame), (0, 20))
            self.assertEqual(record.radio_time.slot_index % 20, 5)
            self.assertIsNotNone(record.radio_time.utc_ns)
            self.assertEqual(record.dropped, 0)
            self.assertEqual([s["sNSSAI"] for s in record["slices"]], [Snssai(1, 1), Snssai(1, 2)])
            self.assertEqual((record["cellNofDlRbs"], record["dlGrants"], record["ulGrants"]), (51, [], []))
            self.assertNotIn("ues", record.fields)
        indices = [indication.radio_time.slot_index for indication in seen]
        self.assertEqual([b - a for a, b in zip(indices, indices[1:])], [20] * 5)
        # The UTC of the slots advances with them: 10 ms per indication on average. The synthetic cell paces its
        # slots with a sleeping thread, so a single interval may be off on a loaded host.
        times = [indication.radio_time.utc_ns for indication in seen]
        self.assertTrue(all(later > earlier for earlier, later in zip(times, times[1:])), times)
        self.assertAlmostEqual((times[-1] - times[0]) / 1e6, 50.0, delta=25.0)
        # A stream that follows events cannot be put on the grid.
        with self.assertRaises(E3ProtocolError) as refused:
            client.subscribe(["slice.allocation"], ran_function=EVENTS, time_alignment=TimeAlignment(20))
        self.assertEqual(refused.exception.cause, "invalidRequest")
        self.assertIn("slot aligned", refused.exception.detail)
        with self.assertRaises(E3ProtocolError):
            client.subscribe(["slot.snapshot"], ran_function=EVENTS)
        # A cell that the function does not serve would never deliver: it is refused, and the refusal says which
        # cells there are.
        with self.assertRaises(E3ProtocolError) as other_cell:
            client.subscribe(["slot.snapshot"], ran_function=EVENTS, time_alignment=TimeAlignment(20, cell=3))
        self.assertEqual(other_cell.exception.cause, "invalidRequest")
        self.assertIn("names cell 3, which this RAN function does not serve (cells: 0)", other_cell.exception.detail)
        with self.assertRaises(E3ProtocolError) as other_cell:
            client.subscribe(["fapi.crc"], ran_function=EVENTS, subscription_data=ran_events.subscription_data(client.codec, cell=3))
        self.assertIn("does not serve", other_cell.exception.detail)
        with self.assertRaises(E3ProtocolError) as other_cell:
            client.slice_prb_quota([PolicyRatioGroup([PolicyMember("00101", sst=1, sd=1)])], cell=3)
        self.assertEqual(other_cell.exception.cause, "invalidRequest")
        self.assertIn("does not control", other_cell.exception.detail)

    def test_a_modification_restarts_neither_the_sequence_nor_the_loss_count(self):
        client = self.client()
        events = client.subscribe(["slice.allocation"], ran_function=EVENTS, periodicity_us=5000)
        crc = client.subscribe(["pusch.crc"], periodicity_us=0)

        def read(count):
            """The next ``count`` indications of each of the two streams, in order."""
            seen = {events.subscription_id: [], crc.subscription_id: []}
            deadline = time.monotonic() + 10
            while min(len(items) for items in seen.values()) < count and time.monotonic() < deadline:
                indication = client.next_indication(timeout=1.0)
                if indication is not None:
                    seen[indication.subscription_id].append(indication)
            return seen[events.subscription_id], seen[crc.subscription_id]

        slices, blocks = read(3)
        # The RAN numbers the indications of each stream of a subscription from one.
        self.assertEqual([i.sequence for i in slices], list(range(1, len(slices) + 1)))
        self.assertEqual([i.indication_sequence for i in blocks], list(range(1, len(blocks) + 1)))
        client.modify_subscription(events, periodicity_us=10000)
        client.modify_subscription(crc, configs=[ocudu_e3.SubscriptionConfig("pusch.crc", minimum_interval_ms=0, drop_policy="dropOldest")])
        more_slices, more_blocks = read(3)
        # Each stream goes on where it was: the next number, and a loss count that does not go back.
        self.assertEqual([i.sequence for i in slices + more_slices], list(range(1, len(slices) + len(more_slices) + 1)))
        self.assertEqual([i.indication_sequence for i in blocks + more_blocks], list(range(1, len(blocks) + len(more_blocks) + 1)))
        dropped = [record.dropped for i in slices + more_slices for record in i.records]
        self.assertEqual(dropped, sorted(dropped))
        dropped = [i.dropped_objects for i in blocks + more_blocks]
        self.assertEqual(dropped, sorted(dropped))

    def test_seam_records_arrive_typed_and_filtered_by_ue(self):
        client = self.client()
        client.subscribe(
            ["fapi.crc"], ran_function=EVENTS,
            subscription_data=ran_events.subscription_data(client.codec, rnti_filter=[0x4602]),
        )
        records = []
        deadline = time.monotonic() + 10
        while len(records) < 5 and time.monotonic() < deadline:
            indication = client.next_indication(timeout=1.0)
            if indication is not None:
                self.assertEqual(indication.stream, "fapi.crc")
                records.extend(indication.records)
        self.assertGreaterEqual(len(records), 5)
        for record in records:
            self.assertEqual((record.stream, record.cell, record["rnti"]), ("fapi.crc", 0, 0x4602))
            self.assertIn(record["tbCrcStatus"], (True, False))
            self.assertGreaterEqual(record["ulSinrMetric"], 20.0)
            self.assertNotIn("rapId", record.fields)
            self.assertIsNotNone(record.radio_time)
        # The other UE was filtered out: every second record of the seam is missing.
        sequences = [record.sequence for record in records]
        self.assertTrue(all(b - a == 2 for a, b in zip(sequences, sequences[1:])), sequences)

    def test_a_slice_quota_is_applied_at_its_target_slot_and_reverts_after_its_validity(self):
        client = self.client()
        client.subscribe(["slice.allocation"], ran_function=EVENTS, periodicity_us=20000)
        first = self.slice_records(client, 0)[-1]
        self.assertEqual((first["minRbs"], first["maxRbs"], first["cellNofRbs"]), (10, 20, 51))

        # 20, 40 and 60 percent of the cell from a slot 200 ms ahead, for 100 slots.
        lead, validity = 400, 100
        target = first.radio_time.advanced(lead)
        quota = PolicyRatioGroup([PolicyMember("00101", sst=1, sd=1)], min_ratio=40, max_ratio=60, dedicated_ratio=20)
        result = client.slice_prb_quota([quota], cell=0, target_time=target, validity_slots=validity)
        self.assertFalse(result.applied_partially)
        self.assertTrue(result.applied_time.same_slot(target), (result.applied_time, target))
        self.assertEqual(result.applied_time.cell, 0)
        self.assertIsNotNone(result.applied_time.utc_ns)

        # The stream of the slice shows the quota from exactly the target slot, for exactly its validity.
        records = [first] + self.slice_records(client, target.slot_index + validity + 20)
        self.assertEqual(client.pending_indication_drops, 0)
        self.assertTrue(all(record.dropped == 0 for record in records))
        indices = [record.radio_time.slot_index for record in records]
        self.assertEqual(indices, list(range(indices[0], indices[0] + len(indices))), "one record of the slice per slot")
        for record in records:
            offset = record.radio_time.slot_index - target.slot_index
            limits = (record["dedicatedRbs"], record["minRbs"], record["maxRbs"])
            self.assertEqual(limits, (10, 20, 30) if 0 <= offset < validity else (0, 10, 20), f"slot {offset} from the target")

    def test_a_late_target_is_refused_with_the_slot_the_ran_saw(self):
        client = self.client()
        quota = PolicyRatioGroup([PolicyMember("00101", sst=1, sd=2)], min_ratio=0, max_ratio=50)
        # One slot is closer than the minimum lead that the function advertises (two).
        with self.assertRaises(E3ProtocolError) as missed:
            client.slice_prb_quota([quota], target_time=1)
        self.assertEqual(missed.exception.cause, "targetTimeMissed")
        self.assertIsNotNone(missed.exception.applied_time)
        self.assertEqual(missed.exception.applied_time.slots_per_frame, 20)
        # A slot that passed.
        with self.assertRaises(E3ProtocolError) as passed:
            client.slice_prb_quota([quota], target_time=RadioTime(missed.exception.applied_time.frame, missed.exception.applied_time.slot, 20,
                                                                  hyper_frame=missed.exception.applied_time.hyper_frame))
        self.assertEqual(passed.exception.cause, "targetTimeMissed")
        # Ratios that the scheduler cannot hold, and a slice of another PLMN.
        with self.assertRaises(E3ProtocolError) as unknown:
            client.control("E3SM-RC", 1, b"\xff\xff\xff", request_ack=True)
        self.assertEqual(unknown.exception.cause, "invalidRequest")
        partial = client.slice_prb_quota(
            [PolicyRatioGroup([PolicyMember("00101", sst=1, sd=2), PolicyMember("99999", sst=1, sd=2)], max_ratio=100)], target_time="next"
        )
        self.assertTrue(partial.applied_partially)


@live
class RenumberedRanFunctionTests(LiveRanFunctionTests):
    """The same RAN serving its service models under other numbers, as another RAN may: a client that finds a function
    by its advertised name does everything it does under the default numbers."""

    function_ids = (40, 41, 45, 47)
    isac_id = 52


def main() -> int:
    global SERVER
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=SERVER)
    arguments, remaining = parser.parse_known_args()
    SERVER = arguments.server
    # Re-evaluate the skip decorator now that SERVER may be set.
    if SERVER:
        LiveRanFunctionTests.__unittest_skip__ = False
        RenumberedRanFunctionTests.__unittest_skip__ = False
    program = unittest.main(argv=[sys.argv[0]] + remaining, exit=False, verbosity=2)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
