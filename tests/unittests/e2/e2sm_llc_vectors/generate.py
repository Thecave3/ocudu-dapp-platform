#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
# Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.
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



def srs_re(port, symbol, index):
    """Resource element of the SRS copies: multiples of 1/128 below 1, which BF16 holds exactly."""
    real = ((port * 37 + symbol * 11 + index * 5) % 255 - 127) / 128
    imag = ((port * 19 + symbol * 23 + index * 13) % 251 - 125) / 128
    return real, imag


def quantize(value, width):
    """A value of the grid as an integer of the IQ width: nearest, ties to even, symmetric saturation."""
    full = (1 << (width - 1)) - 1
    lowest = -32768 if width == 16 else -full
    return max(lowest, min(full, round(value * full)))


def cus_prbs(samples, method, width):
    """PRB fields of a U-plane section (O-RAN.WG4.CUS, Table 8.3.2-1): no compression, or block floating point
    (Annex A.1.2) from the 16-bit samples, the exponent in udCompParam."""
    out = bytearray()
    for prb in range(len(samples) // 12):
        res = samples[prb * 12 : prb * 12 + 12]
        flat = [part for re in res for part in re]
        if method == "none":
            ints = [quantize(x, width) for x in flat]
            prefix = b""
        else:
            ints16 = [quantize(x, 16) for x in flat]
            largest = max(v if v >= 0 else -v - 1 for v in ints16)
            exponent = max(0, largest.bit_length() - (width - 1))
            ints = [v >> exponent for v in ints16]
            prefix = bytes([exponent])
        bits = "".join(format(v & ((1 << width) - 1), f"0{width}b") for v in ints)
        bits += "0" * (-len(bits) % 8)
        out += prefix + int(bits, 2).to_bytes(len(bits) // 8, "big")
    return bytes(out)


def srs_section(port, symbol, start_prb, nof_prbs, method, width, static):
    """Raw SRS of one receive port and symbol: section header from octet 13, udCompHdr when dynamic, PRBs."""
    comp_hdr = ((0 if width == 16 else width) << 4) | (0 if method == "none" else 1)
    num_prbu = 0 if nof_prbs > 255 else nof_prbs
    head = bytes([0, (start_prb >> 8) & 0x03, start_prb & 0xFF, num_prbu])
    if not static:
        head += bytes([comp_hdr, 0])
    samples = [srs_re(port, symbol, i) for i in range(nof_prbs * 12)]
    return comp_hdr, head + cus_prbs(samples, method, width)


def srs_copy(nof_ports, nof_symbols, start_prb, nof_prbs, method, width, static):
    """The SRS element of a copy, as the core builds it."""
    antennas = []
    for port in range(nof_ports):
        symbols = []
        for symbol in range(nof_symbols):
            comp_hdr, raw = srs_section(port, symbol, start_prb, nof_prbs, method, width, static)
            symbols.append({"srsCompressionHeader": bytes([comp_hdr]), "rawSRS": raw})
        antennas.append({"srsSymbol-List": symbols})
    return ("sRS", {"srsReceiveAntenna-List": antennas})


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

    # SRS copies as the core builds them. The resource elements are those of srs_re().
    add(
        "indication_srs_copy_bfp9_static",
        "E2SM-LLC-IndicationMessage",
        format1(srs_copy(2, 2, 10, 3, "bfp", 9, True)),
    )
    add(
        "indication_srs_copy_none16_dynamic",
        "E2SM-LLC-IndicationMessage",
        format1(srs_copy(1, 1, 270, 2, "none", 16, False)),
    )
    add(
        "indication_srs_copy_bfp9_carrier",
        "E2SM-LLC-IndicationMessage",
        format1(srs_copy(3, 1, 0, 273, "bfp", 9, True)),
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
    # An SRS copy of the carrier in band, above 16383 octets, and the same copy by reference: the header, and an empty
    # message whose octets are in the row that the E3 indication names.
    add(
        "e3_indication_srs_carrier",
        "E3LLC-IndicationData",
        {
            "indicationHeader": encoded["indication_header_condition"],
            "indicationMessage": encoded["indication_srs_copy_bfp9_carrier"],
        },
    )
    add(
        "e3_indication_srs_by_reference",
        "E3LLC-IndicationData",
        {"indicationHeader": encoded["indication_header_condition"], "indicationMessage": b""},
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

    # The RAN function definition with both CONTROL styles, each with its action and its formats.
    add(
        "ran_function_definition_control_styles",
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
                        "ric-ControlAction-List": [
                            {"ric-ControlAction-ID": 1, "ric-ControlAction-Name": "DL Scheduling Parameters Control"}
                        ],
                        "ric-ControlHeaderFormat-Type": 1,
                        "ric-ControlMessageFormat-Type": 1,
                        "ric-ControlOutcomeFormat-Type": 1,
                    },
                ]
            },
        },
    )

    # CONTROL style 2: DL scheduling control (clause 8.3.26) and its outcome (clause 8.3.27).
    def lc(lcid, tb1, tb2=None):
        item = {"logicalChannelID": lcid, "noofBytes-TB1": tb1}
        if tb2 is not None:
            item["noofBytes-TB2"] = tb2
        return item

    def dci10(freq, time, mcs, rv, cs_rnti=None, interleaved=False):
        dci = {"freqDomainResources": freq, "timeDomainResources": time, "mcs": mcs, "redundancyVersion": rv}
        if cs_rnti is not None:
            dci["useCsiRnti"] = cs_rnti
        if interleaved:
            dci["vrbToPrbMapping"] = "interleaved"
        return ("dci-10", dci)

    def dci11(freq, time, bundling, mcs, rv, ports, dmrs, **optional):
        dci = {
            "freqDomainResources": freq,
            "timeDomainResources": time,
            "prbBundlingSizeIndicator": bundling,
            "mcs-TB1": mcs,
            "redundancyVersion-TB1": rv,
            "antennaPorts": ports,
            "dmrsSequenceInit": dmrs,
        }
        dci.update(optional)
        return ("dci-11", dci)

    def grant(grant_id, ue, channels, dci, bwp=None):
        item = {"grantID": grant_id, "ueID": ue, "logicalChannel-List": channels, "dlControlInfoType": dci}
        if bwp is not None:
            item["bwpID"] = bwp
        return item

    def smg(precoder_id, start_rb, rbs, start_symbol, symbols, priority=None):
        item = {
            "precoderID": precoder_id,
            "startRB": start_rb,
            "noofRBs": rbs,
            "startSymbol": start_symbol,
            "noofSymbols": symbols,
        }
        if priority is not None:
            item["smgPriority"] = priority
        return item

    def band(precoder_id, ue, resource, start_rb, rbs):
        return {"precoderID": precoder_id, "ueid": ue, "nzpCsiRsResourceID": resource, "startRB": start_rb, "noofRBs": rbs}

    def precoder(coefficients, compression=None):
        item = {"precoderCoeff-List": [{"precoderCoeff-I": i, "precoderCoeff-Q": q} for i, q in coefficients]}
        if compression is not None:
            item["compressionInformation"] = {
                "precoderCompressionHeader": compression[0],
                "precoderCompressionParam": compression[1],
            }
        return item

    def sched_slot(slot_info, grants, smgs, precoders, bands=()):
        return {
            "slotInfo": slot_info,
            "dlGrant-List": list(grants),
            "pdschSMG-List": list(smgs),
            "csiRsPrecodingBand-List": list(bands),
            "precoder-List": list(precoders),
        }

    def scheduling(*slots):
        return {
            "ric-controlMessage-formats": (
                "controlMessage-Format1",
                {"controlType": ("dlSchedulingControl", {"dlSlotToBeScheduled-List": list(slots)})},
            )
        }

    add(
        "control_header_style2",
        "E2SM-LLC-ControlHeader",
        {"ric-controlHeader-formats": ("controlHeader-Format1", {"ric-StyleType": 2, "ric-ControlAction-ID": 1})},
    )
    # One slot, one grant by DCI 1_0, one SMG, one precoder of one coefficient.
    add(
        "control_dl_sched_minimal",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(513, "scs-30", 19),
                [grant(1, du_ue(7), [lc(4, 1500)], dci10(275, 3, 16, 0))],
                [smg(0, 0, 25, 2, 12)],
                [precoder([(1, 0)])],
            )
        ),
    )
    # A grant by DCI 1_1 with every optional element, of the grant and of the DCI.
    add(
        "control_dl_sched_dci11_every_field",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(1023, "scs-120", 79),
                [
                    grant(
                        63,
                        du_ue(7, 0x4601),
                        [lc(4, 1500, 700)],
                        dci11(
                            (b"\xff\xff\x80", 18),
                            15,
                            1,
                            27,
                            3,
                            (b"\xa8", 6),
                            1,
                            **{
                                "useCsiRnti": {"spsConfigIndex": 7},
                                "carrierIndicator": 7,
                                "vrbToPrbMapping": "interleaved",
                                "mcs-TB2": 31,
                                "redundancyVersion-TB2": 2,
                                "transmissionConfigIndication": 5,
                                "srsRequest": (b"\xa0", 3),
                            },
                        ),
                        bwp=4,
                    )
                ],
                [smg(63, 10, 52, 0, 14, priority=31)],
                [precoder([(127, -128)])],
            )
        ),
    )
    # Grants by DCI 1_1 without optional elements, at the bounds of the sizes of its BIT STRINGs.
    add(
        "control_dl_sched_dci11_plain",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(0, "scs-15", 0),
                [
                    grant(1, du_ue(1), [lc(1, 1)], dci11((b"", 0), 0, 0, 0, 0, (b"\x90", 4), 0)),
                    grant(
                        2,
                        du_ue(2),
                        [lc(32, 2)],
                        dci11((bytes(range(1, 35)) + b"\x80", 273), 7, 0, 9, 1, (b"\x58", 5), 1, **{"useCsiRnti": {}}),
                    ),
                    grant(3, du_ue(3), [lc(5, 3)], dci11((b"\x01", 8), 1, 1, 1, 2, (b"\xfc", 6), 0, **{"srsRequest": (b"\x40", 2)})),
                ],
                [smg(0, 0, 1, 0, 1)],
                [precoder([(0, 0)])],
            )
        ),
    )
    # DCI 1_0 scrambled by the CS-RNTI: activation and deactivation, with and without the index of the SPS
    # configuration, and the interleaved mapping.
    add(
        "control_dl_sched_dci10_cs_rnti",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(100, "scs-60", 39),
                [
                    grant(1, du_ue(7), [lc(4, 300)], dci10(1099, 15, 31, 3, cs_rnti={"activation": "activate"})),
                    grant(
                        2,
                        du_ue(8),
                        [lc(5, 301)],
                        dci10(0, 0, 0, 0, cs_rnti={"spsConfigIndex": 7, "activation": "deactivate"}, interleaved=True),
                        bwp=0,
                    ),
                    grant(
                        3,
                        du_ue(9),
                        [lc(6, 302)],
                        dci10(37949, 1, 9, 1, cs_rnti={"spsConfigIndex": 0, "activation": "activate"}),
                    ),
                    grant(4, du_ue(10), [lc(7, 303)], dci10(-1, 2, 10, 2, interleaved=True), bwp=1),
                ],
                [smg(1, 0, 106, 2, 12, priority=0)],
                [precoder([(1, 0)]), precoder([(0, 1)])],
            )
        ),
    )
    # Semi-persistent resources, which have no DCI.
    add(
        "control_dl_sched_semi_persistence",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(2, "scs-30", 5),
                [grant(9, du_ue(7), [lc(4, 120)], ("semiPersistence", None), bwp=2)],
                [smg(0, 4, 8, 1, 13)],
                [precoder([(3, -4)])],
            )
        ),
    )
    # Two slots with several grants of the three kinds and several logical channels, some in two transport blocks.
    two_slots = scheduling(
        sched_slot(
            slot(513, "scs-30", 19),
            [
                grant(1, du_ue(7, 0x4601), [lc(4, 1500), lc(5, 20, 10), lc(1, 0)], dci10(275, 3, 16, 0)),
                grant(
                    2,
                    du_ue(8),
                    [lc(4, 9000, 9000), lc(32, 1, 2)],
                    dci11((b"\xf0\x0f", 16), 4, 0, 20, 0, (b"\x20", 4), 0, **{"mcs-TB2": 18, "redundancyVersion-TB2": 0}),
                    bwp=1,
                ),
                grant(3, du_ue(9), [lc(6, 64)], ("semiPersistence", None)),
            ],
            [smg(0, 0, 25, 2, 12), smg(1, 25, 27, 2, 12, priority=3)],
            [precoder([(1, 0), (0, 1)]), precoder([(-1, 0), (0, -1), (16384, -16384)])],
        ),
        sched_slot(
            slot(514, "scs-30", 0),
            [
                grant(1, du_ue(7, 0x4601), [lc(4, 800)], dci10(550, 0, 5, 2)),
                grant(2, du_ue(4294967295), [lc(9, 1), lc(10, 2), lc(11, 3), lc(12, 4, 5)], dci10(12, 1, 0, 1)),
            ],
            [smg(0, 0, 52, 0, 14)],
            [precoder([(32767, -32768)])],
        ),
    )
    add("control_dl_sched_two_slots", "E2SM-LLC-ControlMessage", two_slots)
    # CSI-RS precoding bands, at the bounds of their elements.
    add(
        "control_dl_sched_csi_rs_bands",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(7, "scs-15", 9),
                [grant(1, du_ue(7), [lc(4, 100)], dci10(1, 1, 1, 1))],
                [smg(2, 0, 24, 0, 14)],
                [precoder([(1, 1)]), precoder([(2, 2)]), precoder([(3, 3)])],
                bands=[
                    band(0, du_ue(7), 0, 0, 52),
                    band(63, du_ue(8, 0x4601), 191, 52, 54),
                    band(1, du_ue(9), 100, 270, 5),
                ],
            )
        ),
    )
    # A compressed precoder, an uncompressed one and one whose compression octets are empty, with coefficients at the
    # limits of 1, 2, 4 and 8 octets.
    add(
        "control_dl_sched_precoder_compression",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(8, "scs-30", 8),
                [grant(1, du_ue(7), [lc(4, 100)], dci10(1, 1, 1, 1))],
                [smg(0, 0, 24, 0, 14), smg(1, 24, 24, 0, 14), smg(2, 48, 4, 0, 14)],
                [
                    precoder(
                        [(0, -1), (127, -128), (128, -129), (32767, -32768), (32768, -32769), (2147483647, -2147483648)],
                        compression=(b"\x91", b"\x01\x02\x03"),
                    ),
                    precoder([(2147483648, -2147483649), (9223372036854775807, -9223372036854775808)]),
                    precoder([(5, 6)], compression=(b"", b"")),
                ],
            )
        ),
    )
    # A precoder of 300 coefficients: the count of a list of up to 65535 items takes two octets.
    add(
        "control_dl_sched_300_coefficients",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(8, "scs-30", 9),
                [grant(1, du_ue(7), [lc(4, 100)], dci10(1, 1, 1, 1))],
                [smg(0, 0, 24, 0, 14)],
                [precoder([(i * 100 - 15000, 15000 - i * 101) for i in range(300)], compression=(b"\x91", b"\x00"))],
            )
        ),
    )
    # Unconstrained integers of 1 to 8 octets in the numbers of bytes, in the resources and in the SMG.
    add(
        "control_dl_sched_large_integers",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(9, "scs-30", 1),
                [
                    grant(
                        1,
                        du_ue(7),
                        [
                            lc(1, 0, 127),
                            lc(2, 128, 255),
                            lc(3, 256, 32767),
                            lc(4, 32768, 65535),
                            lc(5, 65536, 8388607),
                            lc(6, 8388608, 2147483647),
                            lc(7, 2147483648, 4294967296),
                            lc(8, 1099511627775, 9223372036854775807),
                            lc(9, -1, -9223372036854775808),
                        ],
                        dci10(2147483648, 0, 0, 0),
                    )
                ],
                [smg(0, 65536, 2147483648, -129, 1099511627776)],
                [precoder([(0, 0)])],
            )
        ),
    )
    # The largest lists of a slot: 63 grants, 63 logical channels in one of them and 63 SMGs.
    add(
        "control_dl_sched_63_grants",
        "E2SM-LLC-ControlMessage",
        scheduling(
            sched_slot(
                slot(10, "scs-30", 10),
                [
                    grant(
                        1 + i,
                        du_ue(1000 + i),
                        [lc(1 + j % 32, j) for j in range(63)] if i == 0 else [lc(1 + i % 32, i * 100)],
                        dci10(i, i % 16, i % 32, i % 4),
                    )
                    for i in range(63)
                ],
                [smg(i, i * 4, 4, 2, 12) for i in range(63)],
                [precoder([(i, -i)]) for i in range(64)],
            )
        ),
    )

    def lc_outcome(lcid, scheduled, cause):
        return {"logicalChannelID": lcid, "noofBytesScheduled": scheduled, "cause": cause}

    def executed(grant_id):
        return {"grantID": grant_id, "executionLevel": ("fullyExecuted", None)}

    def not_executed(grant_id, *channels):
        return {
            "grantID": grant_id,
            "executionLevel": ("notFullyExecuted", {"scheduledLogicalChannelOutcome-List": list(channels)}),
        }

    def not_executed_band(band_id, cause):
        return {"csiRsPrecodingBandID": band_id, "cause": cause}

    def slot_outcome(slot_info, grants, additional=(), bands=()):
        return {
            "slotInfo": slot_info,
            "dlGrantOutcome-List": list(grants),
            "additionalDlAllocation-List": list(additional),
            "csiRsPrecodingBandsNotExecuted-List": list(bands),
        }

    def outcome(margin, *slots):
        return {
            "ric-controlOutcome-formats": (
                "controlOutcome-Format1",
                {
                    "controlType": (
                        "dlSchedulingParameters",
                        {"receivedTimestamp": NTP, "processingTimeMargin": margin, "scheduledSlotOutcome-List": list(slots)},
                    )
                },
            )
        }

    # Every grant of two slots fully executed.
    add(
        "control_outcome_dl_sched_fully_executed",
        "E2SM-LLC-ControlOutcome",
        outcome(
            330,
            slot_outcome(slot(513, "scs-30", 19), [executed(1), executed(2), executed(3)]),
            slot_outcome(slot(514, "scs-30", 0), [executed(1), executed(2)]),
        ),
    )
    # Grants not fully executed, with several logical channels and the causes 0 to 6 of clause 8.3.27.
    add(
        "control_outcome_dl_sched_mixed",
        "E2SM-LLC-ControlOutcome",
        outcome(
            -1,
            slot_outcome(
                slot(513, "scs-30", 19),
                [
                    executed(1),
                    not_executed(2, lc_outcome(4, 4500, 5), lc_outcome(32, 0, 2)),
                    not_executed(63, lc_outcome(6, 0, 4)),
                ],
            ),
            slot_outcome(
                slot(514, "scs-30", 0),
                [
                    not_executed(
                        1,
                        lc_outcome(1, 0, 0),
                        lc_outcome(2, 10, 1),
                        lc_outcome(3, 200, 2),
                        lc_outcome(4, 3000, 3),
                        lc_outcome(5, 40000, 4),
                        lc_outcome(6, 500000, 5),
                        lc_outcome(7, 2147483648, 6),
                    ),
                    executed(2),
                ],
            ),
        ),
    )

    # Additional allocations with every combination of the six optional elements, 32 in each of two slots.
    def additional(combination):
        item = {"noofBytesScheduled": combination * 1000}
        if combination & 1:
            item["ueid"] = du_ue(combination)
        if combination & 2:
            item["logicalChannelID"] = 1 + combination % 32
        if combination & 4:
            item["startSymbol"] = combination % 14
        if combination & 8:
            item["noofSymbols"] = 14 - combination % 14
        if combination & 16:
            item["startRB"] = combination * 4
        if combination & 32:
            item["noofRBs"] = 300 - combination
        return item

    add(
        "control_outcome_dl_sched_additional_allocations",
        "E2SM-LLC-ControlOutcome",
        outcome(
            100,
            slot_outcome(slot(1, "scs-30", 1), [executed(1)], additional=[additional(i) for i in range(32)]),
            slot_outcome(slot(1, "scs-30", 2), [executed(1)], additional=[additional(i) for i in range(32, 64)]),
        ),
    )
    # CSI-RS precoding bands not executed, with the causes 0 to 4 of clause 8.3.27.
    add(
        "control_outcome_dl_sched_csi_rs_not_executed",
        "E2SM-LLC-ControlOutcome",
        outcome(
            12,
            slot_outcome(
                slot(7, "scs-15", 9),
                [executed(1)],
                bands=[
                    not_executed_band(0, 0),
                    not_executed_band(1, 1),
                    not_executed_band(2, 2),
                    not_executed_band(62, 3),
                    not_executed_band(63, 4),
                ],
            ),
            slot_outcome(
                slot(8, "scs-15", 0),
                [not_executed(5, lc_outcome(4, 1, 1))],
                additional=[additional(1), additional(62)],
                bands=[not_executed_band(3, 1)],
            ),
        ),
    )
    # The bounds of the processing time margin, and zero.
    for name, margin in (("min", -32767), ("zero", 0), ("max", 32767)):
        add(
            f"control_outcome_dl_sched_margin_{name}",
            "E2SM-LLC-ControlOutcome",
            outcome(margin, slot_outcome(slot(0, "scs-15", 0), [executed(1)])),
        )
    # The largest lists of a slot outcome: 63 grants, 63 logical channels, 63 additional allocations and 63 bands.
    add(
        "control_outcome_dl_sched_63_grants",
        "E2SM-LLC-ControlOutcome",
        outcome(
            -32767,
            slot_outcome(
                slot(10, "scs-30", 10),
                [not_executed(1, *[lc_outcome(1 + j % 32, j, j % 7) for j in range(63)])]
                + [executed(1 + i) for i in range(1, 63)],
                additional=[additional(i) for i in range(63)],
                bands=[not_executed_band(i, i % 5) for i in range(63)],
            ),
        ),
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
        # REUSE-IgnoreStart
        "// SPDX-License-Identifier: BSD-3-Clause-Open-MPI",
        # REUSE-IgnoreEnd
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
