#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Generates the reference vectors of the E2SM-LLC codec tests.

Every value of fixtures() is encoded twice from the O-RAN modules in schemas/e2: by asn1tools, and by the converter
that asn1c generates for the same modules (the value travels to it as XER). The two APER encodings must agree; the
result is written as e2sm_llc_golden.inc. The C++ test builds the same values with the codec of the tree and compares
octet for octet, and the Python package decodes them.

usage: generate.py <asn1c converter-example> <output .inc>

The converter is built from:
  asn1c -pdu=all -gen-APER -no-gen-UPER -no-gen-JER -no-gen-BER -no-gen-CBOR -no-gen-OER -no-gen-random-fill \
        -fcompound-names -findirect-choice schemas/e2/e2sm/o-ran-wg3-e2sm.asn \
        schemas/e2/e2sm-llc/o-ran-wg3-e2sm-llc.asn schemas/e3/e3sm-llc-v1.asn1
  make -f converter-example.mk
"""

import pathlib
import subprocess
import sys
import tempfile

import asn1tools

ROOT = pathlib.Path(__file__).resolve().parents[4]
MODULES = [
    str(ROOT / "schemas/e2/e2sm/o-ran-wg3-e2sm.asn"),
    str(ROOT / "schemas/e2/e2sm-llc/o-ran-wg3-e2sm-llc.asn"),
    str(ROOT / "schemas/e3/e3sm-llc-v1.asn1"),
]

# An NTP 64-bit timestamp of era 0: 3972448800.5 s after 1900-01-01, which is 2025-11-18 10:00:00.5 UTC.
NTP = bytes.fromhex("ecc6c220" "80000000")


def du_ue(f1ap_id, rnti=None):
    ue = {"gNB-CU-UE-F1AP-ID": f1ap_id}
    if rnti is not None:
        ue["cell-RNTI"] = {
            "c-RNTI": rnti,
            "cell-Global-ID": ("nR-CGI", {"pLMNIdentity": b"\x00\xf1\x10", "nRCellIdentity": (b"\x00\x06\x6c\x00\x10", 36)}),
        }
    return ("gNB-DU-UEID", ue)


def stamp(sfn, scs, slot, ntp=NTP):
    return {"slotInfo": {"systemFrameNumber": sfn, "slotIndex": (scs, slot)}, "slotStartTime": ntp}


def ue_info(*items):
    return {"ueInfo-List": list(items)}


def individual(ident, ue, logical_or=None):
    item = {"eventTriggerUEID": ident, "ueType": ("ueType-Choice-Individual", {"ueID": ue})}
    if logical_or is not None:
        item["logicalOR"] = logical_or
    return item


def group(ident, ues, cgi=None):
    group_of_ues = {"ueIdentifier-List": [{"ueID": ue} for ue in ues]}
    if cgi is not None:
        group_of_ues["cellGlobalID"] = cgi
    return {"eventTriggerUEID": ident, "ueType": ("ueType-Choice-Group", {"groupOfUEs": group_of_ues})}


NR_CGI = ("nR-CGI", {"pLMNIdentity": b"\x00\xf1\x10", "nRCellIdentity": (b"\x00\x06\x6c\x00\x10", 36)})


def fixtures(encoder):
    out = []

    def add(name, type_name, value):
        out.append((name, type_name, value))

    # RAN function definition, as the E2 node advertises it.
    add(
        "ran_function_definition_report",
        "E2SM-LLC-RANFunctionDefinition",
        {
            "ranFunction-Name": {
                "ranFunction-ShortName": "ORAN-E2SM-LLC",
                "ranFunction-E2SM-OID": "1.3.6.1.4.1.53148.1.1.2.5",
                "ranFunction-Description": "Lower Layers Control",
            },
            "ranFunctionDefinition-EventTrigger": {
                "ric-EventTriggerStyle-List": [
                    {
                        "ric-EventTriggerStyle-Type": 1,
                        "ric-EventTriggerStyle-Name": "Lower Layers Information Event",
                        "ric-EventTriggerFormat-Type": 1,
                    },
                    {
                        "ric-EventTriggerStyle-Type": 2,
                        "ric-EventTriggerStyle-Name": "Periodic",
                        "ric-EventTriggerFormat-Type": 2,
                    },
                ]
            },
            "ranFunctionDefinition-Report": {
                "ric-ReportStyle-List": [
                    {
                        "ric-ReportStyle-Type": 1,
                        "ric-ReportStyle-Name": "Lower Layers Information Copy",
                        "ric-SupportedEventTriggerStyle-Type": 1,
                        "ric-ReportActionFormat-Type": 1,
                        "ric-IndicationHeaderFormat-Type": 1,
                        "ric-IndicationMessageFormat-Type": 1,
                    },
                    {
                        "ric-ReportStyle-Type": 2,
                        "ric-ReportStyle-Name": "Lower Layers Measurements",
                        "ric-SupportedEventTriggerStyle-Type": 2,
                        "ric-ReportActionFormat-Type": 2,
                        "ric-IndicationHeaderFormat-Type": 1,
                        "ric-IndicationMessageFormat-Type": 2,
                    },
                ]
            },
        },
    )
    add(
        "ran_function_definition_name_only",
        "E2SM-LLC-RANFunctionDefinition",
        {
            "ranFunction-Name": {
                "ranFunction-ShortName": "ORAN-E2SM-LLC",
                "ranFunction-E2SM-OID": "1.3.6.1.4.1.53148.1.1.2.5",
                "ranFunction-Description": "Lower Layers Control",
                "ranFunction-Instance": 3,
            }
        },
    )
    add(
        "ran_function_definition_control",
        "E2SM-LLC-RANFunctionDefinition",
        {
            "ranFunction-Name": {
                "ranFunction-ShortName": "ORAN-E2SM-LLC",
                "ranFunction-E2SM-OID": "1.3.6.1.4.1.53148.1.1.2.5",
                "ranFunction-Description": "Lower Layers Control",
            },
            "ranFunctionDefinition-Control": {
                "ric-ControlStyle-List": [
                    {
                        "ric-ControlStyle-Type": 1,
                        "ric-ControlStyle-Name": "Logical Channels Handling Control",
                        "ric-ControlAction-List": [
                            {"ric-ControlAction-ID": 1, "ric-ControlAction-Name": "DL Logical Channels Handling Control"}
                        ],
                        "ric-ControlHeaderFormat-Type": 1,
                        "ric-ControlMessageFormat-Type": 1,
                        "ric-ControlOutcomeFormat-Type": 1,
                    },
                    {
                        "ric-ControlStyle-Type": 2,
                        "ric-ControlStyle-Name": "Scheduling Parameters Control",
                        "ric-ControlHeaderFormat-Type": 1,
                        "ric-ControlMessageFormat-Type": 1,
                        "ric-CallProcessIDFormat-Type": 70000,
                        "ric-ControlOutcomeFormat-Type": -2,
                    },
                ]
            },
        },
    )

    # Event triggers.
    add(
        "event_trigger_periodic_10ms",
        "E2SM-LLC-EventTrigger",
        {"ric-eventTrigger-formats": ("eventTrigger-Format2", {"reportingPeriod": 10})},
    )
    add(
        "event_trigger_periodic_max",
        "E2SM-LLC-EventTrigger",
        {"ric-eventTrigger-formats": ("eventTrigger-Format2", {"reportingPeriod": 65535})},
    )
    add(
        "event_trigger_periodic_one_ue",
        "E2SM-LLC-EventTrigger",
        {
            "ric-eventTrigger-formats": (
                "eventTrigger-Format2",
                {"reportingPeriod": 1, "associatedUEInfo": ue_info(individual(1, du_ue(7)))},
            )
        },
    )
    add(
        "event_trigger_csi_any_ue",
        "E2SM-LLC-EventTrigger",
        {
            "ric-eventTrigger-formats": (
                "eventTrigger-Format1",
                {"message-List": [{"ric-eventTriggerCondition-ID": 1, "lowerLayersInfoType": "csi"}]},
            )
        },
    )
    add(
        "event_trigger_csi_one_ue",
        "E2SM-LLC-EventTrigger",
        {
            "ric-eventTrigger-formats": (
                "eventTrigger-Format1",
                {
                    "message-List": [
                        {
                            "ric-eventTriggerCondition-ID": 65535,
                            "lowerLayersInfoType": "csi",
                            "associatedUEInfo": ue_info(individual(9, du_ue(0xFFFFFFFF))),
                        }
                    ]
                },
            )
        },
    )
    add(
        "event_trigger_srs_or_csi_global_group",
        "E2SM-LLC-EventTrigger",
        {
            "ric-eventTrigger-formats": (
                "eventTrigger-Format1",
                {
                    "message-List": [
                        {"ric-eventTriggerCondition-ID": 1, "lowerLayersInfoType": "srs", "logicalOR": "true"},
                        {"ric-eventTriggerCondition-ID": 2, "lowerLayersInfoType": "csi", "logicalOR": "false"},
                        {"ric-eventTriggerCondition-ID": 300, "lowerLayersInfoType": "csi"},
                    ],
                    "globalAssociatedUEInfo": ue_info(
                        individual(1, du_ue(1), "true"),
                        group(2, [du_ue(2), du_ue(3, 0x4601)], NR_CGI),
                        group(3, []),
                    ),
                },
            )
        },
    )

    # Action definitions.
    add(
        "action_definition_csi",
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": 1,
            "ric-actionDefinition-formats": ("actionDefinition-Format1", {"lowerLayersInfoType": "csi"}),
        },
    )
    add(
        "action_definition_srs",
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": 1,
            "ric-actionDefinition-formats": ("actionDefinition-Format1", {"lowerLayersInfoType": "srs"}),
        },
    )
    add(
        "action_definition_all_measurements",
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": 2,
            "ric-actionDefinition-formats": (
                "actionDefinition-Format2",
                {
                    "measurementToReport-List": [
                        {"lowerLayers-Meas-Type": "dl-rlc-buffer-status"},
                        {"lowerLayers-Meas-Type": "dl-pdcp-buffer-status"},
                        {"lowerLayers-Meas-Type": "dl-harq-statistics"},
                        {"lowerLayers-Meas-Type": "slot-time-stamp"},
                    ]
                },
            ),
        },
    )
    add(
        "action_definition_rlc_harq_stamp",
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": 2,
            "ric-actionDefinition-formats": (
                "actionDefinition-Format2",
                {
                    "measurementToReport-List": [
                        {"lowerLayers-Meas-Type": "dl-rlc-buffer-status"},
                        {"lowerLayers-Meas-Type": "dl-harq-statistics"},
                        {"lowerLayers-Meas-Type": "slot-time-stamp"},
                    ]
                },
            ),
        },
    )

    # Indication headers.
    add(
        "indication_header_plain",
        "E2SM-LLC-IndicationHeader",
        {"ric-indicationHeader-formats": ("indicationHeader-Format1", {})},
    )
    add(
        "indication_header_condition",
        "E2SM-LLC-IndicationHeader",
        {"ric-indicationHeader-formats": ("indicationHeader-Format1", {"ric-eventTriggerCondition-ID": 300})},
    )

    # Indication messages, format 2.
    def format2(*items):
        return {
            "ric-indicationMessage-formats": ("indicationMessage-Format2", {"lowerLayersMeasurement-List": list(items)})
        }

    add(
        "indication_slot_time_stamp",
        "E2SM-LLC-IndicationMessage",
        format2({"slotTimeStamp": stamp(513, "scs-30", 19), "lowerLayersMeasurementType": ("slotTimeStamp", None)}),
    )
    add(
        "indication_slot_time_stamp_every_scs",
        "E2SM-LLC-IndicationMessage",
        format2(
            {"slotTimeStamp": stamp(0, "scs-15", 9), "lowerLayersMeasurementType": ("slotTimeStamp", None)},
            {"slotTimeStamp": stamp(1023, "scs-30", 0), "lowerLayersMeasurementType": ("slotTimeStamp", None)},
            {"slotTimeStamp": stamp(255, "scs-60", 39), "lowerLayersMeasurementType": ("slotTimeStamp", None)},
            {"slotTimeStamp": stamp(256, "scs-120", 79), "lowerLayersMeasurementType": ("slotTimeStamp", None)},
        ),
    )
    rlc = (
        "dlRlcBufferStatus",
        {
            "dlRlcUeIdentifiers-List": [
                {
                    "ueID": du_ue(7, 0x4601),
                    "dlRlcUeBearers-List": [
                        {"lcID": 1, "dlRlcBufferOccupancy": 0, "dlRlcHolTimeToLive": 1023},
                        {"lcID": 4, "dlRlcBufferOccupancy": 123456, "dlRlcHolTimeToLive": 600},
                        {"lcID": 32, "dlRlcBufferOccupancy": 4294967295, "dlRlcHolTimeToLive": 0},
                    ],
                },
                {
                    "ueID": du_ue(8),
                    "dlRlcUeBearers-List": [{"lcID": 5, "dlRlcBufferOccupancy": 255, "dlRlcHolTimeToLive": 1032}],
                },
            ]
        },
    )
    harq = (
        "dlHarqStatistics",
        {
            "dlHarqUeIdentifier-List": [
                {
                    "harqUeID": du_ue(7, 0x4601),
                    "dlHarqCodeword-List": [
                        {
                            "dlSu-ACK-Count": 950,
                            "dlSu-NACK-Count": 48,
                            "dlSu-DTX-Count": 2,
                            "dlMu-ACK-Count": 0,
                            "dlMu-NACK-Count": 0,
                            "dlMu-DTX-Count": 0,
                        }
                    ],
                },
                {
                    "harqUeID": du_ue(8),
                    "dlHarqCodeword-List": [
                        {
                            "dlSu-ACK-Count": 0,
                            "dlSu-NACK-Count": 127,
                            "dlSu-DTX-Count": 128,
                            "dlMu-ACK-Count": 32768,
                            "dlMu-NACK-Count": 1,
                            "dlMu-DTX-Count": 65536,
                        },
                        {
                            "dlSu-ACK-Count": 1,
                            "dlSu-NACK-Count": 2,
                            "dlSu-DTX-Count": 3,
                            "dlMu-ACK-Count": 4,
                            "dlMu-NACK-Count": 5,
                            "dlMu-DTX-Count": 6,
                        },
                    ],
                },
            ]
        },
    )
    pdcp = (
        "dlPdcpBufferStatus",
        {
            "dlPdcpUeIdentifiers-List": [
                {
                    "ueID": du_ue(7),
                    "dlPdcpUeBearers-List": [
                        {"drbID": 1, "dlPdcpBufferOccupancy": 1500, "dlPdcpHolTimeToLive": 20},
                        {"drbID": 32, "dlPdcpBufferOccupancy": 0, "dlPdcpHolTimeToLive": 1023},
                    ],
                }
            ]
        },
    )
    add(
        "indication_rlc_buffer_status",
        "E2SM-LLC-IndicationMessage",
        format2({"slotTimeStamp": stamp(513, "scs-30", 19), "lowerLayersMeasurementType": rlc}),
    )
    add(
        "indication_harq_statistics",
        "E2SM-LLC-IndicationMessage",
        format2({"slotTimeStamp": stamp(513, "scs-30", 19), "lowerLayersMeasurementType": harq}),
    )
    add(
        "indication_pdcp_buffer_status",
        "E2SM-LLC-IndicationMessage",
        format2({"slotTimeStamp": stamp(513, "scs-30", 19), "lowerLayersMeasurementType": pdcp}),
    )
    add(
        "indication_rlc_harq_stamp",
        "E2SM-LLC-IndicationMessage",
        format2(
            {"slotTimeStamp": stamp(513, "scs-30", 19), "lowerLayersMeasurementType": rlc},
            {"slotTimeStamp": stamp(513, "scs-30", 19), "lowerLayersMeasurementType": harq},
            {"slotTimeStamp": stamp(514, "scs-30", 1), "lowerLayersMeasurementType": ("slotTimeStamp", None)},
        ),
    )
    # The largest list of measurements: 63 items.
    add(
        "indication_63_measurements",
        "E2SM-LLC-IndicationMessage",
        format2(
            *[
                {"slotTimeStamp": stamp(i, "scs-30", i % 20), "lowerLayersMeasurementType": ("slotTimeStamp", None)}
                for i in range(63)
            ]
        ),
    )
    # 300 UEs: the length of the list takes two octets.
    add(
        "indication_rlc_300_ues",
        "E2SM-LLC-IndicationMessage",
        format2(
            {
                "slotTimeStamp": stamp(1, "scs-15", 1),
                "lowerLayersMeasurementType": (
                    "dlRlcBufferStatus",
                    {
                        "dlRlcUeIdentifiers-List": [
                            {
                                "ueID": du_ue(i),
                                "dlRlcUeBearers-List": [
                                    {"lcID": 4, "dlRlcBufferOccupancy": i * 1000, "dlRlcHolTimeToLive": i}
                                ],
                            }
                            for i in range(300)
                        ]
                    },
                ),
            }
        ),
    )

    # Indication messages, format 1.
    def format1(info):
        return {
            "ric-indicationMessage-formats": (
                "indicationMessage-Format1",
                {"slotTimeStamp": stamp(100, "scs-30", 8), "lowerLayersInfoType": info},
            )
        }

    add(
        "indication_csi_pucch_part1",
        "E2SM-LLC-IndicationMessage",
        format1(
            (
                "cSI",
                {
                    "csiUeIdentifier-List": [
                        {
                            "ueID": du_ue(7, 0x4601),
                            "channelCarryingUCI": "pucch",
                            "csiReport-List": [{"csiReportConfigID": 0, "csiFieldsCsiReport-Part1": (b"\xb4", 7)}],
                        }
                    ]
                },
            )
        ),
    )
    add(
        "indication_csi_pusch_two_parts",
        "E2SM-LLC-IndicationMessage",
        format1(
            (
                "cSI",
                {
                    "csiUeIdentifier-List": [
                        {
                            "ueID": du_ue(7),
                            "channelCarryingUCI": "pusch",
                            "csiReport-List": [
                                {
                                    "csiReportConfigID": 47,
                                    "csiFieldsCsiReport-Part1": (b"\xa5\x5a\xc0", 18),
                                    "csiFieldsCsiReport-Part2": (bytes(range(1, 33)), 256),
                                },
                                {
                                    "csiReportConfigID": 1,
                                    "csiFieldsCsiReport-Part1": (b"\xff", 8),
                                    "csiFieldsCsiReport-Part2": (b"\x80", 1),
                                },
                            ],
                        },
                        {
                            "ueID": du_ue(8),
                            "channelCarryingUCI": "pusch",
                            "csiReport-List": [{"csiReportConfigID": 2, "csiFieldsCsiReport-Part1": (b"", 0)}],
                        },
                    ]
                },
            )
        ),
    )
    add(
        "indication_srs_two_antennas",
        "E2SM-LLC-IndicationMessage",
        format1(
            (
                "sRS",
                {
                    "srsReceiveAntenna-List": [
                        {"srsSymbol-List": [{"srsCompressionHeader": b"\x91", "rawSRS": bytes(range(48))}]},
                        {
                            "srsSymbol-List": [
                                {"srsCompressionHeader": b"\x00", "rawSRS": bytes(range(200))},
                                {"srsCompressionHeader": b"\x00", "rawSRS": b""},
                                {"srsCompressionHeader": b"\x00", "rawSRS": b"\x01"},
                                {"srsCompressionHeader": b"\xff", "rawSRS": b"\x02\x03"},
                            ]
                        },
                    ]
                },
            )
        ),
    )

    # Containers of E3SM-LLC. Their octet strings are encodings of the values above.
    encoded = {name: bytes(encoder.encode(type_name, value)) for name, type_name, value in out}
    add(
        "e3_subscription_periodic_all_measurements",
        "E3LLC-SubscriptionData",
        {
            "eventTrigger": encoded["event_trigger_periodic_10ms"],
            "actionDefinition": encoded["action_definition_rlc_harq_stamp"],
        },
    )
    add(
        "e3_subscription_csi",
        "E3LLC-SubscriptionData",
        {"eventTrigger": encoded["event_trigger_csi_any_ue"], "actionDefinition": encoded["action_definition_csi"]},
    )
    add(
        "e3_indication_measurements",
        "E3LLC-IndicationData",
        {
            "indicationHeader": encoded["indication_header_plain"],
            "indicationMessage": encoded["indication_rlc_harq_stamp"],
        },
    )
    add(
        "e3_indication_csi",
        "E3LLC-IndicationData",
        {
            "indicationHeader": encoded["indication_header_condition"],
            "indicationMessage": encoded["indication_csi_pusch_two_parts"],
        },
    )
    # A message above 16383 octets: its length is encoded in fragments, as per X.691 - Section 11.9.3.8.
    add(
        "e3_indication_20000_octets",
        "E3LLC-IndicationData",
        {"indicationHeader": encoded["indication_header_plain"], "indicationMessage": bytes(i % 251 for i in range(20000))},
    )

    # CONTROL style 1: control header, logical channel handling control (clause 8.3.25) and its outcome.
    def slot(sfn, scs, index):
        return {"systemFrameNumber": sfn, "slotIndex": (scs, index)}

    def channel(lcid, sfn, scs, index):
        return {"logicalChannelID": lcid, "startingSlotNumber": slot(sfn, scs, index)}

    def handling(*ues):
        return {
            "ric-controlMessage-formats": (
                "controlMessage-Format1",
                {"controlType": ("logicalChannelHandlingControl", {"logicalChannelUEID-List": list(ues)})},
            )
        }

    add(
        "control_header_style1",
        "E2SM-LLC-ControlHeader",
        {"ric-controlHeader-formats": ("controlHeader-Format1", {"ric-StyleType": 1, "ric-ControlAction-ID": 1})},
    )
    add(
        "control_header_large",
        "E2SM-LLC-ControlHeader",
        {"ric-controlHeader-formats": ("controlHeader-Format1", {"ric-StyleType": 70000, "ric-ControlAction-ID": 65535})},
    )
    add(
        "control_lc_hold_and_release",
        "E2SM-LLC-ControlMessage",
        handling(
            {
                "ueID": du_ue(7),
                "logicalChanContByNearRTRicToAdd-List": [channel(5, 513, "scs-30", 19)],
                "logicalChanContByNearRTRicToRel-List": [channel(5, 515, "scs-30", 0)],
            }
        ),
    )
    add(
        "control_lc_two_ues",
        "E2SM-LLC-ControlMessage",
        handling(
            {
                "ueID": du_ue(7, 0x4601),
                "logicalChanContByNearRTRicToAdd-List": [
                    channel(4, 0, "scs-15", 9),
                    channel(32, 1023, "scs-120", 79),
                    channel(6, 100, "scs-60", 39),
                ],
                "logicalChanContByNearRTRicToRel-List": [channel(1, 0, "scs-15", 0)],
            },
            {
                "ueID": du_ue(4294967295),
                "logicalChanContByNearRTRicToAdd-List": [channel(9, 1, "scs-30", 1)],
                "logicalChanContByNearRTRicToRel-List": [channel(10, 2, "scs-30", 2), channel(11, 3, "scs-30", 3)],
            },
        ),
    )
    add(
        "control_lc_63_channels",
        "E2SM-LLC-ControlMessage",
        handling(
            {
                "ueID": du_ue(1),
                "logicalChanContByNearRTRicToAdd-List": [channel(1 + i % 32, i, "scs-30", i % 20) for i in range(63)],
                "logicalChanContByNearRTRicToRel-List": [channel(1 + i % 32, 1000 - i, "scs-15", i % 10) for i in range(63)],
            }
        ),
    )
    add(
        "control_outcome_lc",
        "E2SM-LLC-ControlOutcome",
        {"ric-controlOutcome-formats": ("controlOutcome-Format1", {"controlType": ("logicalChannelHandling", NTP)})},
    )
    return out


def asn1tools_text():
    """Text of the modules for asn1tools.

    asn1tools 0.169 takes the first value of a size constraint written as a union as its whole root, so it encodes a
    list of two items of SIZE(1|2, ...) as an extension. The effective constraint of X.691 is the range from the
    smallest to the largest value, which is what asn1c applies; the union is rewritten as that range here.
    """
    text = "\n".join(pathlib.Path(module).read_text() for module in MODULES) + "\n"
    for union, span in (("SIZE(1|2|4,...)", "SIZE(1..4,...)"), ("SIZE(1|2,...)", "SIZE(1..2,...)")):
        if union not in text:
            raise RuntimeError(f"{union} is not in the modules any more")
        text = text.replace(union, span)
    return text


def asn1c_aper(converter, type_name, xer):
    with tempfile.NamedTemporaryFile(suffix=".xer") as source:
        source.write(xer)
        source.flush()
        result = subprocess.run(
            [converter, "-ixer", "-oaper", "-p", type_name, source.name], capture_output=True, check=False
        )
    if result.returncode != 0:
        raise RuntimeError(f"asn1c refuses {type_name}: {result.stderr.decode(errors='replace')}")
    return result.stdout


def main():
    converter, output = sys.argv[1], sys.argv[2]
    aper = asn1tools.compile_string(asn1tools_text(), "per")
    xer = asn1tools.compile_string(asn1tools_text(), "xer")
    lines = [
        "// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors",
        "// SPDX-License-Identifier: BSD-3-Clause-Open-MPI",
        "",
        "// Generated by tests/unittests/e2/e2sm_llc_vectors/generate.py. Do not edit.",
        "// APER encodings of E2SM-LLC values by asn1c and asn1tools, which agree on every one of them.",
        "",
    ]
    for name, type_name, value in fixtures(aper):
        by_asn1tools = bytes(aper.encode(type_name, value))
        by_asn1c = asn1c_aper(converter, type_name, xer.encode(type_name, value))
        if by_asn1tools != by_asn1c:
            raise RuntimeError(f"{name}: asn1tools {by_asn1tools.hex()} != asn1c {by_asn1c.hex()}")
        lines.append(f'{{"{name}", "{type_name}", "{by_asn1c.hex()}"}},')
        print(f"{name}: {len(by_asn1c)} octets")
    pathlib.Path(output).write_text("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
