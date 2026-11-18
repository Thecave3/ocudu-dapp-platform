# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-License-Identifier: BSD-3-Clause-Clear
"""E3SM-LLC (RAN function 13 on OCUDU by default): the REPORT services of O-RAN E2SM-LLC over E3.

E2SM-LLC is the O-RAN WG3 service model "Lower Layers Control" (O-RAN.WG3.TS.E2SM-LLC-R005-v01.00.05).
A dApp exchanges with the RAN the octets that an xApp exchanges with it over E2: it subscribes with an
E2SM-LLC event trigger definition and action definition and receives E2SM-LLC indication headers and
messages. This module builds the former and reads the latter, with ``asn1tools`` on the O-RAN module
itself (``o-ran-wg3-e2sm-llc.asn``, shipped with its licence in ``schema/o-ran``).

    llc_function = client.ran_function(llc.SERVICE_MODEL_LLC)
    subscription = llc.subscribe_measurements(
        client, period_ms=10, measurements=("dl-rlc-buffer-status", "dl-harq-statistics", "slot-time-stamp"))
    for indication in client.indications():
        for buffer in indication.rlc_buffers:
            print(buffer.ue.rnti, buffer.lcid, buffer.buffer_bytes, buffer.time_to_live_ms)

What the RAN serves is in the function definition (``client.ran_function(SERVICE_MODEL_LLC).data``).
OCUDU serves REPORT style 2 (DL RLC buffer status, DL HARQ statistics, slot time stamp) and REPORT
style 1 for CSI; it refuses SRS copies and the DL PDCP buffer status. See ``docs/e2/e2sm_llc.md``.
"""

from __future__ import annotations

import os
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable, List, Optional, Sequence, Tuple

from .radio_time import RadioTime, TimeAlignment

#: Name under which a RAN advertises the service model.
SERVICE_MODEL_LLC = "E3SM-LLC"
#: The number OCUDU serves it under by default.
RAN_FUNCTION_LLC = 13
#: Object identifier of the ASN.1 module E2SM-LLC-IEs, which the RAN advertises for the function.
LLC_OID = "1.3.6.1.4.1.53148.1.1.2.5"

#: Telemetry identifiers: the RIC Style Types of the REPORT services.
REPORT_STYLE_INFORMATION_COPY = 1
REPORT_STYLE_MEASUREMENTS = 2
LLC_IDS = {"llc.information_copy": REPORT_STYLE_INFORMATION_COPY, "llc.measurements": REPORT_STYLE_MEASUREMENTS}
LLC_NAMES = {value: key for key, value in LLC_IDS.items()}

#: Lower layers measurement types, as the grammar names them.
MEASUREMENTS = ("dl-rlc-buffer-status", "dl-pdcp-buffer-status", "dl-harq-statistics", "slot-time-stamp")

E2SM_COMMON_SCHEMA = "o-ran-wg3-e2sm.asn"
E2SM_LLC_SCHEMA = "o-ran-wg3-e2sm-llc.asn"
E3SM_LLC_SCHEMA = "e3sm-llc-v1.asn1"

_NTP_UNIX_OFFSET_S = 2208988800
_SCS_KHZ = {"scs-15": 15, "scs-30": 30, "scs-60": 60, "scs-120": 120}


def _candidate_sets(explicit: str | os.PathLike[str] | None) -> Iterable[Tuple[Path, Path, Path]]:
    def flat(directory: Path) -> Iterable[Tuple[Path, Path, Path]]:
        yield directory / E2SM_COMMON_SCHEMA, directory / E2SM_LLC_SCHEMA, directory / E3SM_LLC_SCHEMA
        yield directory / "o-ran" / E2SM_COMMON_SCHEMA, directory / "o-ran" / E2SM_LLC_SCHEMA, directory / E3SM_LLC_SCHEMA

    if explicit:
        yield from flat(Path(explicit))
    env = os.environ.get("OCUDU_E3_LLC_SCHEMA_DIR")
    if env:
        yield from flat(Path(env))
    here = Path(__file__).resolve()
    # Source tree: <repo>/python/ocudu_e3/llc.py -> <repo>/schemas.
    schemas = here.parents[2] / "schemas"
    yield schemas / "e2" / "e2sm" / E2SM_COMMON_SCHEMA, schemas / "e2" / "e2sm-llc" / E2SM_LLC_SCHEMA, schemas / "e3" / E3SM_LLC_SCHEMA
    # Installed tree, then the copies shipped inside the package.
    yield from flat(here.parents[2] / "schema")
    yield from flat(Path(sys.prefix) / "share" / "ocudu" / "dapp" / "schema")
    yield from flat(Path("/usr/local/share/ocudu/dapp/schema"))
    yield from flat(Path("/usr/share/ocudu/dapp/schema"))
    yield from flat(here.parent / "schema")


def locate_schemas(explicit_dir: str | os.PathLike[str] | None = None) -> List[Path]:
    """The three modules of E3SM-LLC: E2SM common, E2SM-LLC and the E3 containers.

    Search order: the explicit directory, ``OCUDU_E3_LLC_SCHEMA_DIR`` (the modules side by side, or
    the two O-RAN ones under ``o-ran/``), the source tree, the installed ``share/ocudu/dapp/schema``
    prefixes, and the copies shipped in the package.
    """
    for paths in _candidate_sets(explicit_dir):
        if all(path.is_file() for path in paths):
            return list(paths)
    raise FileNotFoundError(
        "cannot locate the E2SM-LLC ASN.1 modules; set OCUDU_E3_LLC_SCHEMA_DIR to a directory that holds "
        f"{E2SM_COMMON_SCHEMA}, {E2SM_LLC_SCHEMA} and {E3SM_LLC_SCHEMA}"
    )


def _module_text(paths: Sequence[Path]) -> str:
    """The text of the modules for asn1tools.

    asn1tools 0.169 takes the first value of a size constraint written as a union as its whole
    root: it would encode two HARQ codewords of ``SIZE(1|2,...)`` as an extension. The effective
    constraint of X.691 is the range from the smallest to the largest value, which is what asn1c and
    the RAN apply, so the two unions of the module are read as those ranges. The files are not
    changed.
    """
    text = "\n".join(Path(path).read_text() for path in paths) + "\n"
    for union, span in (("SIZE(1|2|4,...)", "SIZE(1..4,...)"), ("SIZE(1|2,...)", "SIZE(1..2,...)")):
        text = text.replace(union, span)
    return text


class LlcCodec:
    """APER codec of E2SM-LLC and of the E3SM-LLC containers."""

    def __init__(self, paths: Sequence[Path]):
        try:
            import asn1tools
        except ImportError as error:  # pragma: no cover - environment dependent
            raise RuntimeError("E3SM-LLC requires the asn1tools package") from error
        self.paths = [Path(path) for path in paths]
        self._codec = asn1tools.compile_string(_module_text(self.paths), "per")

    def encode(self, type_name: str, value) -> bytes:
        return bytes(self._codec.encode(type_name, value))

    def decode(self, type_name: str, data: bytes):
        return self._codec.decode(type_name, bytes(data))


_codec: Optional[LlcCodec] = None


def load_codec(schema_dir: str | os.PathLike[str] | None = None) -> LlcCodec:
    """The codec of E3SM-LLC, compiled on first use (about a second) and kept."""
    global _codec
    if schema_dir is not None:
        return LlcCodec(locate_schemas(schema_dir))
    if _codec is None:
        _codec = LlcCodec(locate_schemas())
    return _codec


# ---------------------------------------------------------------------------
# Subscriptions
# ---------------------------------------------------------------------------


def _ue_info(ue_ids: Optional[Sequence[int]]) -> Optional[dict]:
    """``EventTrigger-UE-Info`` for UEs given by their gNB-CU UE F1AP ID, connected by "or"."""
    if not ue_ids:
        return None
    return {
        "ueInfo-List": [
            {
                "eventTriggerUEID": index + 1,
                "ueType": ("ueType-Choice-Individual", {"ueID": ("gNB-DU-UEID", {"gNB-CU-UE-F1AP-ID": int(ue_id)})}),
                "logicalOR": "true",
            }
            for index, ue_id in enumerate(ue_ids)
        ]
    }


def periodic_trigger(period_ms: int, ue_ids: Optional[Sequence[int]] = None) -> bytes:
    """``E2SM-LLC-EventTrigger`` format 2: a report every ``period_ms`` (1..65535), for the UEs
    with the given gNB-CU UE F1AP IDs or, without any, for every UE."""
    body = {"reportingPeriod": int(period_ms)}
    info = _ue_info(ue_ids)
    if info is not None:
        body["associatedUEInfo"] = info
    return load_codec().encode("E2SM-LLC-EventTrigger", {"ric-eventTrigger-formats": ("eventTrigger-Format2", body)})


def csi_trigger(condition_id: int = 1, ue_ids: Optional[Sequence[int]] = None) -> bytes:
    """``E2SM-LLC-EventTrigger`` format 1 with one condition: the arrival of a CSI report of the
    given UEs or, without any, of any UE. The indications name ``condition_id``."""
    item = {"ric-eventTriggerCondition-ID": int(condition_id), "lowerLayersInfoType": "csi"}
    info = _ue_info(ue_ids)
    if info is not None:
        item["associatedUEInfo"] = info
    return load_codec().encode(
        "E2SM-LLC-EventTrigger", {"ric-eventTrigger-formats": ("eventTrigger-Format1", {"message-List": [item]})}
    )


def measurements_action(measurements: Sequence[str]) -> bytes:
    """``E2SM-LLC-ActionDefinition`` of REPORT style 2 for measurement types named as in the
    grammar (:data:`MEASUREMENTS`)."""
    for name in measurements:
        if name not in MEASUREMENTS:
            raise ValueError(f"unknown lower layers measurement {name!r}; known: {list(MEASUREMENTS)}")
    return load_codec().encode(
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": REPORT_STYLE_MEASUREMENTS,
            "ric-actionDefinition-formats": (
                "actionDefinition-Format2",
                {"measurementToReport-List": [{"lowerLayers-Meas-Type": name} for name in measurements]},
            ),
        },
    )


def csi_copy_action() -> bytes:
    """``E2SM-LLC-ActionDefinition`` of REPORT style 1 for the copy of CSI."""
    return load_codec().encode(
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": REPORT_STYLE_INFORMATION_COPY,
            "ric-actionDefinition-formats": ("actionDefinition-Format1", {"lowerLayersInfoType": "csi"}),
        },
    )


def subscription_data(event_trigger: bytes, action_definition: bytes) -> bytes:
    """``E3LLC-SubscriptionData``: what goes in ``E3-SubscriptionRequest.subscriptionData``."""
    return load_codec().encode(
        "E3LLC-SubscriptionData", {"eventTrigger": bytes(event_trigger), "actionDefinition": bytes(action_definition)}
    )


def subscribe_measurements(
    client,
    period_ms: int = 10,
    measurements: Sequence[str] = ("dl-rlc-buffer-status", "dl-harq-statistics", "slot-time-stamp"),
    *,
    ue_ids: Optional[Sequence[int]] = None,
    time_alignment: Optional[TimeAlignment] = None,
    subscription_time_s: Optional[int] = None,
):
    """Subscribe ``client`` (an :class:`~ocudu_e3.E3Client`) to periodic lower layers measurements.

    ``period_ms`` is the reporting period of the event trigger. ``time_alignment`` (needs the
    granted ``radioTime`` capability) replaces it by a slot grid: this is how to ask for a period in
    slots. The RAN answers with the period it applies in ``granted_periodicity_us``.
    """
    return client.subscribe(
        [REPORT_STYLE_MEASUREMENTS],
        ran_function=SERVICE_MODEL_LLC,
        subscription_data=subscription_data(periodic_trigger(period_ms, ue_ids), measurements_action(measurements)),
        time_alignment=time_alignment,
        subscription_time_s=subscription_time_s,
    )


def subscribe_csi_copy(
    client, *, condition_id: int = 1, ue_ids: Optional[Sequence[int]] = None, subscription_time_s: Optional[int] = None
):
    """Subscribe ``client`` to the copy of every CSI report that the RAN receives from the given
    UEs (or from any UE)."""
    return client.subscribe(
        [REPORT_STYLE_INFORMATION_COPY],
        ran_function=SERVICE_MODEL_LLC,
        subscription_data=subscription_data(csi_trigger(condition_id, ue_ids), csi_copy_action()),
        subscription_time_s=subscription_time_s,
    )


# ---------------------------------------------------------------------------
# Indications
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class UeId:
    """A UE of a gNB-DU, as E2SM identifies it."""

    #: gNB-CU UE F1AP ID.
    gnb_cu_ue_f1ap_id: int
    #: C-RNTI and NR cell identity, when the RAN states them (``cell-RNTI`` of UEID-GNB-DU).
    rnti: Optional[int] = None
    nr_cell_identity: Optional[int] = None
    #: PLMN identity of the cell as its three octets.
    plmn: Optional[bytes] = None

    @classmethod
    def from_asn(cls, value) -> "UeId":
        kind, body = value
        if kind != "gNB-DU-UEID":
            raise ValueError(f"UE identified as {kind}, not as a UE of a gNB-DU")
        rnti = cell = plmn = None
        if "cell-RNTI" in body:
            rnti = int(body["cell-RNTI"]["c-RNTI"])
            cgi_kind, cgi = body["cell-RNTI"]["cell-Global-ID"]
            if cgi_kind == "nR-CGI":
                octets, nof_bits = cgi["nRCellIdentity"]
                cell = int.from_bytes(octets, "big") >> (len(octets) * 8 - nof_bits)
                plmn = bytes(cgi["pLMNIdentity"])
        return cls(int(body["gNB-CU-UE-F1AP-ID"]), rnti, cell, plmn)


@dataclass(frozen=True)
class SlotTimeStamp:
    """``SlotTimeStamp``: a slot and its start in UTC.

    On OCUDU the UTC is the wall-clock time at which the scheduler started to decide the slot,
    which precedes the slot on the air by the processing delay of the cell.
    """

    sfn: int
    slot: int
    scs_khz: int
    #: Start of the slot in nanoseconds since the Unix epoch, from the NTP 64-bit time stamp.
    utc_ns: int
    #: The NTP time stamp as received: seconds since 1900 (of the NTP era) and a 32-bit fraction.
    ntp: bytes = b""

    @classmethod
    def from_asn(cls, value: dict) -> "SlotTimeStamp":
        kind, slot = value["slotInfo"]["slotIndex"]
        ntp = bytes(value["slotStartTime"])
        seconds = int.from_bytes(ntp[:4], "big")
        fraction = int.from_bytes(ntp[4:], "big")
        # NTP era 0 ends on 2036-02-07: seconds below the offset of 1970 belong to era 1.
        if seconds < _NTP_UNIX_OFFSET_S:
            seconds += 1 << 32
        utc_ns = (seconds - _NTP_UNIX_OFFSET_S) * 1_000_000_000 + ((fraction * 1_000_000_000) >> 32)
        return cls(int(value["slotInfo"]["systemFrameNumber"]), int(slot), _SCS_KHZ.get(kind, 0), utc_ns, ntp)


@dataclass(frozen=True)
class RlcBuffer:
    """DL RLC buffer status of one logical channel of a UE."""

    ue: UeId
    lcid: int
    #: Buffer occupancy in bytes.
    buffer_bytes: int
    #: Head-of-line time to live in units of 0.5 ms, as received (0..1023).
    time_to_live: int
    slot: Optional[SlotTimeStamp] = None

    @property
    def time_to_live_ms(self) -> float:
        return self.time_to_live / 2.0


@dataclass(frozen=True)
class HarqStatistics:
    """DL HARQ feedback counts of one codeword of a UE since the previous report."""

    ue: UeId
    codeword: int
    ack: int
    nack: int
    dtx: int
    mu_ack: int = 0
    mu_nack: int = 0
    mu_dtx: int = 0
    slot: Optional[SlotTimeStamp] = None


@dataclass(frozen=True)
class CsiReport:
    """A CSI report as the RAN received it."""

    ue: UeId
    #: ``"pucch"`` or ``"pusch"``.
    channel: str
    #: ``CSI-ReportConfigId`` of the report (TS 38.331).
    report_config_id: int
    #: The CSI fields of part 1 as a string of ``0`` and ``1``, first bit first (TS 38.212).
    part1: str
    #: The CSI fields of part 2, or ``None`` for a report without one.
    part2: Optional[str] = None
    slot: Optional[SlotTimeStamp] = None


def _bits(value) -> str:
    octets, nof_bits = value
    return "".join("1" if octets[i // 8] & (0x80 >> (i % 8)) else "0" for i in range(nof_bits))


@dataclass
class LlcIndication:
    """One E3SM-LLC indication: an E2SM-LLC indication header and message."""

    #: REPORT style of the indication (the telemetry identifier).
    telemetry_id: int
    #: Condition of the event trigger that caused a copy (REPORT style 1).
    condition_id: Optional[int] = None
    #: Slot of the copied information (REPORT style 1), or of the first measurement.
    slot: Optional[SlotTimeStamp] = None
    rlc_buffers: List[RlcBuffer] = field(default_factory=list)
    harq_statistics: List[HarqStatistics] = field(default_factory=list)
    csi_reports: List[CsiReport] = field(default_factory=list)
    #: The slot time stamp measurements: the slot at the time the RAN made the indication.
    time_stamps: List[SlotTimeStamp] = field(default_factory=list)
    #: The octets of the E2SM-LLC indication header and message, as an xApp receives them over E2.
    header: bytes = b""
    message: bytes = b""
    #: ``E3-IndicationMessage.radioTime`` (needs the granted ``radioTime`` capability).
    radio_time: Optional[RadioTime] = None
    subscription_id: Optional[int] = None
    #: ``E3-IndicationMessage.sequence``: counted by the RAN from one per subscription.
    sequence: Optional[int] = None

    @property
    def stream(self) -> str:
        return LLC_NAMES.get(self.telemetry_id, f"llc-{self.telemetry_id}")


def decode_indication(payload: bytes, telemetry_id: Optional[int] = None, codec: Optional[LlcCodec] = None) -> LlcIndication:
    """Read ``E3-IndicationMessage.protocolData`` of an E3SM-LLC indication."""
    codec = codec or load_codec()
    container = codec.decode("E3LLC-IndicationData", payload)
    header = bytes(container["indicationHeader"])
    message = bytes(container["indicationMessage"])
    out = decode_e2sm_indication(header, message, codec)
    if telemetry_id is not None:
        out.telemetry_id = int(telemetry_id)
    return out


def decode_e2sm_indication(header: bytes, message: bytes, codec: Optional[LlcCodec] = None) -> LlcIndication:
    """Read an E2SM-LLC indication header and message, wherever they come from."""
    codec = codec or load_codec()
    _kind, header_body = codec.decode("E2SM-LLC-IndicationHeader", header)["ric-indicationHeader-formats"]
    kind, body = codec.decode("E2SM-LLC-IndicationMessage", message)["ric-indicationMessage-formats"]
    out = LlcIndication(
        telemetry_id=REPORT_STYLE_INFORMATION_COPY if kind == "indicationMessage-Format1" else REPORT_STYLE_MEASUREMENTS,
        condition_id=header_body.get("ric-eventTriggerCondition-ID"),
        header=bytes(header),
        message=bytes(message),
    )
    if kind == "indicationMessage-Format1":
        out.slot = SlotTimeStamp.from_asn(body["slotTimeStamp"])
        info_kind, info = body["lowerLayersInfoType"]
        if info_kind == "cSI":
            for ue in info["csiUeIdentifier-List"]:
                ue_id = UeId.from_asn(ue["ueID"])
                for report in ue["csiReport-List"]:
                    out.csi_reports.append(
                        CsiReport(
                            ue=ue_id,
                            channel=ue["channelCarryingUCI"],
                            report_config_id=int(report["csiReportConfigID"]),
                            part1=_bits(report["csiFieldsCsiReport-Part1"]),
                            part2=_bits(report["csiFieldsCsiReport-Part2"]) if "csiFieldsCsiReport-Part2" in report else None,
                            slot=out.slot,
                        )
                    )
        return out
    for item in body["lowerLayersMeasurement-List"]:
        stamp = SlotTimeStamp.from_asn(item["slotTimeStamp"])
        measurement, value = item["lowerLayersMeasurementType"]
        if measurement == "slotTimeStamp":
            out.time_stamps.append(stamp)
            continue
        if out.slot is None:
            out.slot = stamp
        if measurement == "dlRlcBufferStatus":
            for ue in value["dlRlcUeIdentifiers-List"]:
                ue_id = UeId.from_asn(ue["ueID"])
                for bearer in ue["dlRlcUeBearers-List"]:
                    out.rlc_buffers.append(
                        RlcBuffer(ue_id, int(bearer["lcID"]), int(bearer["dlRlcBufferOccupancy"]), int(bearer["dlRlcHolTimeToLive"]), stamp)
                    )
        elif measurement == "dlHarqStatistics":
            for ue in value["dlHarqUeIdentifier-List"]:
                ue_id = UeId.from_asn(ue["harqUeID"])
                for codeword, counts in enumerate(ue["dlHarqCodeword-List"]):
                    out.harq_statistics.append(
                        HarqStatistics(
                            ue=ue_id,
                            codeword=codeword,
                            ack=int(counts["dlSu-ACK-Count"]),
                            nack=int(counts["dlSu-NACK-Count"]),
                            dtx=int(counts["dlSu-DTX-Count"]),
                            mu_ack=int(counts["dlMu-ACK-Count"]),
                            mu_nack=int(counts["dlMu-NACK-Count"]),
                            mu_dtx=int(counts["dlMu-DTX-Count"]),
                            slot=stamp,
                        )
                    )
    if out.slot is None and out.time_stamps:
        out.slot = out.time_stamps[0]
    return out


def decode_function_data(data: bytes, codec: Optional[LlcCodec] = None) -> dict:
    """``E2SM-LLC-RANFunctionDefinition``: the name of the function and the styles it serves.

    Returns ``{"name", "oid", "description", "event_trigger_styles": {type: name},
    "report_styles": {type: name}, "control_styles": {type: name}}``.
    """
    codec = codec or load_codec()
    decoded = codec.decode("E2SM-LLC-RANFunctionDefinition", data)
    name = decoded["ranFunction-Name"]
    return {
        "name": name["ranFunction-ShortName"],
        "oid": name["ranFunction-E2SM-OID"],
        "description": name["ranFunction-Description"],
        "event_trigger_styles": {
            int(style["ric-EventTriggerStyle-Type"]): style["ric-EventTriggerStyle-Name"]
            for style in decoded.get("ranFunctionDefinition-EventTrigger", {}).get("ric-EventTriggerStyle-List", [])
        },
        "report_styles": {
            int(style["ric-ReportStyle-Type"]): style["ric-ReportStyle-Name"]
            for style in decoded.get("ranFunctionDefinition-Report", {}).get("ric-ReportStyle-List", [])
        },
        "control_styles": {
            int(style["ric-ControlStyle-Type"]): style["ric-ControlStyle-Name"]
            for style in decoded.get("ranFunctionDefinition-Control", {}).get("ric-ControlStyle-List", [])
        },
    }
