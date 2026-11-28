# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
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
OCUDU serves REPORT style 2 (DL RLC buffer status, DL HARQ statistics, slot time stamp, and the DL
PDCP buffer status in a gNB that runs the CU-UP with the DU) and REPORT style 1 for CSI and for SRS.
An SRS copy holds, per receive antenna and SRS symbol, a U-plane section of O-RAN.WG4.CUS
(:class:`SrsSection`, whose :meth:`~SrsSection.iq` decompresses it); a dApp on the same host may take
large copies by reference (``subscribe_srs_copy(..., by_reference=True)``). See ``docs/e2/e2sm_llc.md``.

The CONTROL services, when the RAN gives dApps the authority (``control_ids`` of the function is then
``[1, 2]``): a dApp takes DL logical channels of a UE from the scheduler of the DU (style 1) and
serves them with DL grants per slot (style 2).

    llc.delegate_channels(client, ue_id, [4])                     # from the next slots on
    grant = llc.Grant(1, ue_id, {4: 1200}, llc.Dci11(llc.riv_bits(51, 0, 20), time_resource=0, mcs=12))
    outcome = llc.schedule(client, [llc.SlotGrants(slot.advanced(4), [grant])])
    print(outcome.processing_time_margin_s, outcome.slots[0].grants[0].fully_executed)
    llc.release_channels(client, ue_id, [4])
"""

from __future__ import annotations

import os
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple, Union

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

#: RIC Style Types of the CONTROL services: the control identifiers of the RAN function.
CONTROL_STYLE_LC_HANDLING = 1
CONTROL_STYLE_SCHEDULING = 2
#: Causes for which a logical channel of a grant did not get its bytes (clause 8.3.27).
GRANT_CAUSES = {
    0: "other",
    1: "information arrived too late",
    2: "LCID overwritten by other transmissions",
    3: "reached maximum number of DCIs for the slot",
    4: "UE not available",
    5: "resources used for retransmissions",
    6: "insufficient RLC queue depth",
}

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


def srs_trigger(condition_id: int = 1, ue_ids: Optional[Sequence[int]] = None) -> bytes:
    """``E2SM-LLC-EventTrigger`` format 1 with one condition: the reception of SRS of the given UEs or,
    without any, of any UE. The indications name ``condition_id``: the SRS element names no UE, so a
    condition per UE is how a dApp tells the copies of several UEs apart."""
    item = {"ric-eventTriggerCondition-ID": int(condition_id), "lowerLayersInfoType": "srs"}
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


def srs_copy_action() -> bytes:
    """``E2SM-LLC-ActionDefinition`` of REPORT style 1 for the copy of SRS."""
    return load_codec().encode(
        "E2SM-LLC-ActionDefinition",
        {
            "ric-Style-Type": REPORT_STYLE_INFORMATION_COPY,
            "ric-actionDefinition-formats": ("actionDefinition-Format1", {"lowerLayersInfoType": "srs"}),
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


def subscribe_srs_copy(
    client,
    *,
    condition_id: int = 1,
    ue_ids: Optional[Sequence[int]] = None,
    by_reference: bool = False,
    minimum_by_reference_bytes: Optional[int] = None,
    subscription_time_s: Optional[int] = None,
):
    """Subscribe ``client`` to the copy of every SRS reception of the given UEs (or of any UE).

    With ``by_reference`` (needs the granted ``byReference`` and ``dataChannel`` capabilities, on the
    host of the RAN) a copy of at least ``minimum_by_reference_bytes`` arrives in a row of a shared
    region; the client reads it and :attr:`LlcIndication.srs` holds it as if it came in band."""
    return client.subscribe(
        [REPORT_STYLE_INFORMATION_COPY],
        ran_function=SERVICE_MODEL_LLC,
        subscription_data=subscription_data(srs_trigger(condition_id, ue_ids), srs_copy_action()),
        by_reference=by_reference,
        minimum_by_reference_bytes=minimum_by_reference_bytes,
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
class PdcpBuffer:
    """DL PDCP buffer status of one DRB of a UE."""

    ue: UeId
    drb_id: int
    #: Bytes of the SDUs of the PDCP TX window.
    buffer_bytes: int
    #: Head-of-line time to live in units of 0.5 ms, as received (0..1032).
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


def _sign_extend(value: int, width: int) -> int:
    return value - (1 << width) if value & (1 << (width - 1)) else value


@dataclass(frozen=True)
class SrsSection:
    """The raw SRS of one receive antenna and SRS symbol: a U-plane section from octet 13 of
    O-RAN.WG4.CUS, Table 8.3.2-1 (E2SM-LLC, Section 8.3.19)."""

    #: ``srsCompressionHeader``: the ``udCompHdr`` of a static format.
    compression_header: int
    #: The octets of the section, as received.
    raw: bytes
    #: Whether the section carries its own ``udCompHdr`` (a format that is not static).
    dynamic: bool = False

    @property
    def section_id(self) -> int:
        return (self.raw[0] << 4) | (self.raw[1] >> 4)

    @property
    def start_prb(self) -> int:
        return ((self.raw[1] & 0x03) << 8) | self.raw[2]

    @property
    def num_prbu(self) -> int:
        """``numPrbu``: 0 means every PRB of the carrier."""
        return self.raw[3]

    @property
    def ud_comp_hdr(self) -> int:
        return self.raw[4] if self.dynamic else self.compression_header

    @property
    def iq_width(self) -> int:
        width = self.ud_comp_hdr >> 4
        return 16 if width == 0 else width

    @property
    def compression_method(self) -> int:
        """``udCompMeth``: 0 no compression, 1 block floating point."""
        return self.ud_comp_hdr & 0x0F

    @property
    def prb_bytes(self) -> int:
        return (1 if self.compression_method == 1 else 0) + (24 * self.iq_width + 7) // 8

    @property
    def payload(self) -> bytes:
        return self.raw[6:] if self.dynamic else self.raw[4:]

    @property
    def nof_prbs(self) -> int:
        return len(self.payload) // self.prb_bytes

    def iq(self) -> List[complex]:
        """The resource elements of the section, 12 per PRB, at the scale of the resource grid of the
        RAN: the full scale of the IQ width (no compression) or of 16 bits (block floating point) is 1."""
        method, width, size = self.compression_method, self.iq_width, self.prb_bytes
        if method not in (0, 1):
            raise ValueError(f"udCompMeth {method} is not read")
        out: List[complex] = []
        payload = self.payload
        for prb in range(len(payload) // size):
            chunk = payload[prb * size : (prb + 1) * size]
            exponent, scale = 0, (1 << (width - 1)) - 1
            if method == 1:
                exponent, scale = chunk[0] & 0x0F, 32767
                chunk = chunk[1:]
            bits = int.from_bytes(chunk, "big")
            total = len(chunk) * 8
            values = [
                _sign_extend((bits >> (total - (i + 1) * width)) & ((1 << width) - 1), width) << exponent for i in range(24)
            ]
            out.extend(complex(values[2 * i] / scale, values[2 * i + 1] / scale) for i in range(12))
        return out


@dataclass
class SrsCopy:
    """An SRS reception as the RAN received it: one list of sections per receive antenna, in the order
    of O-RAN.WG4.CUS, Clause 12.5.4, each with one section per SRS symbol from l0."""

    antennas: List[List[SrsSection]]
    slot: Optional[SlotTimeStamp] = None

    @property
    def nof_symbols(self) -> int:
        return len(self.antennas[0]) if self.antennas else 0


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
    pdcp_buffers: List[PdcpBuffer] = field(default_factory=list)
    harq_statistics: List[HarqStatistics] = field(default_factory=list)
    csi_reports: List[CsiReport] = field(default_factory=list)
    #: The SRS copy of an indication of REPORT style 1 for SRS.
    srs: Optional[SrsCopy] = None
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
    #: ``E3-IndicationMessage.byReference``: the row that held the message, for a copy by reference.
    by_reference: Optional[object] = None

    @property
    def stream(self) -> str:
        return LLC_NAMES.get(self.telemetry_id, f"llc-{self.telemetry_id}")


def decode_indication(
    payload: bytes,
    telemetry_id: Optional[int] = None,
    codec: Optional[LlcCodec] = None,
    message_by_reference: Optional[bytes] = None,
) -> LlcIndication:
    """Read ``E3-IndicationMessage.protocolData`` of an E3SM-LLC indication.

    An indication by reference carries an empty message: its octets are the row that
    ``E3-IndicationMessage.byReference`` names, given here as ``message_by_reference``."""
    codec = codec or load_codec()
    container = codec.decode("E3LLC-IndicationData", payload)
    header = bytes(container["indicationHeader"])
    message = bytes(container["indicationMessage"])
    if not message and message_by_reference is not None:
        message = bytes(message_by_reference)
    if not message:
        # By reference, and the row was not given: the header alone.
        _kind, header_body = codec.decode("E2SM-LLC-IndicationHeader", header)["ric-indicationHeader-formats"]
        out = LlcIndication(
            telemetry_id=int(telemetry_id) if telemetry_id is not None else REPORT_STYLE_INFORMATION_COPY,
            condition_id=header_body.get("ric-eventTriggerCondition-ID"),
            header=header,
        )
        return out
    out = decode_e2sm_indication(header, message, codec)
    if telemetry_id is not None:
        out.telemetry_id = int(telemetry_id)
    return out


def _has_section_comp_hdr(comp_hdr: int, raw: bytes) -> bool:
    """Whether a section carries its udCompHdr: its length is then that of a dynamic section.

    E2SM-LLC makes srsCompressionHeader mandatory in its grammar, so the element does not tell; the
    length does, since a dynamic section is two octets longer than whole PRBs of its format."""
    width = (comp_hdr >> 4) or 16
    size = (1 if comp_hdr & 0x0F == 1 else 0) + (24 * width + 7) // 8
    return len(raw) >= 6 and (len(raw) - 6) % size == 0 and (len(raw) - 4) % size != 0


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
        elif info_kind == "sRS":
            out.srs = SrsCopy(
                antennas=[
                    [
                        SrsSection(
                            compression_header=bytes(symbol["srsCompressionHeader"])[0],
                            raw=bytes(symbol["rawSRS"]),
                            # A section of a dynamic format repeats udCompHdr after its header and a reserved octet.
                            dynamic=_has_section_comp_hdr(bytes(symbol["srsCompressionHeader"])[0], bytes(symbol["rawSRS"])),
                        )
                        for symbol in antenna["srsSymbol-List"]
                    ]
                    for antenna in info["srsReceiveAntenna-List"]
                ],
                slot=out.slot,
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
        elif measurement == "dlPdcpBufferStatus":
            for ue in value["dlPdcpUeIdentifiers-List"]:
                ue_id = UeId.from_asn(ue["ueID"])
                for bearer in ue["dlPdcpUeBearers-List"]:
                    out.pdcp_buffers.append(
                        PdcpBuffer(ue_id, int(bearer["drbID"]), int(bearer["dlPdcpBufferOccupancy"]), int(bearer["dlPdcpHolTimeToLive"]), stamp)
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


# ---------------------------------------------------------------------------
# Controls
# ---------------------------------------------------------------------------


def _slot_info(sfn: int, slot: int, scs_khz: int = 30) -> dict:
    return {"systemFrameNumber": int(sfn), "slotIndex": (f"scs-{int(scs_khz)}", int(slot))}


def _slot_of(when, scs_khz: Optional[int]) -> dict:
    """``SlotInfo`` of a :class:`~ocudu_e3.RadioTime` or of a ``(frame, slot)`` pair."""
    if isinstance(when, RadioTime):
        return _slot_info(when.frame, when.slot, scs_khz or 15 * when.slots_per_frame // 10)
    frame, slot = when
    return _slot_info(frame, slot, scs_khz or 30)


def _ue(ue_id: Union[int, UeId]) -> tuple:
    """``UEID`` of a UE of a gNB-DU, by its gNB-CU UE F1AP ID. A :class:`UeId` read from a report keeps
    its cell, which a DU of several cells needs to place the UE."""
    if isinstance(ue_id, UeId):
        body = {"gNB-CU-UE-F1AP-ID": ue_id.gnb_cu_ue_f1ap_id}
        if ue_id.rnti is not None and ue_id.nr_cell_identity is not None and ue_id.plmn is not None:
            # The NR cell identity is 36 bits, left aligned in its five octets.
            body["cell-RNTI"] = {
                "c-RNTI": ue_id.rnti,
                "cell-Global-ID": (
                    "nR-CGI",
                    {"pLMNIdentity": bytes(ue_id.plmn), "nRCellIdentity": ((ue_id.nr_cell_identity << 4).to_bytes(5, "big"), 36)},
                ),
            }
        return ("gNB-DU-UEID", body)
    return ("gNB-DU-UEID", {"gNB-CU-UE-F1AP-ID": int(ue_id)})


def control_header(style: int, action: int = 1) -> bytes:
    """``E2SM-LLC-ControlHeader`` format 1: the RIC Style Type and the Control Action ID."""
    return load_codec().encode(
        "E2SM-LLC-ControlHeader",
        {"ric-controlHeader-formats": ("controlHeader-Format1", {"ric-StyleType": int(style), "ric-ControlAction-ID": int(action)})},
    )


def control_data(header: bytes, message: bytes) -> bytes:
    """``E3LLC-ControlData``: what goes in ``E3-DAppControlAction.actionData``."""
    return load_codec().encode("E3LLC-ControlData", {"controlHeader": bytes(header), "controlMessage": bytes(message)})


@dataclass(frozen=True)
class ChannelHandling:
    """The logical channels of one UE in a Logical Channel Handling Control (clause 8.3.25).

    ``add`` and ``release`` map an LCID to the slot from which the dApp schedules the channel, or
    from which the DU does again: a :class:`~ocudu_e3.RadioTime` or a ``(frame, slot)`` pair. The
    grammar asks for an entry in both; see :func:`delegate_channels` and :func:`release_channels`
    for what OCUDU reads when a control only adds or only releases.
    """

    ue: Union[int, UeId]
    add: Dict[int, object]
    release: Dict[int, object]


def lc_handling_control(ues: Sequence[ChannelHandling], scs_khz: Optional[int] = None) -> bytes:
    """``E2SM-LLC-ControlMessage`` with a ``logicalChannelHandlingControl``."""
    items = []
    for ue in ues:
        if not ue.add or not ue.release:
            raise ValueError("the grammar asks every UE of a control for a channel to add and one to release")
        items.append(
            {
                "ueID": _ue(ue.ue),
                "logicalChanContByNearRTRicToAdd-List": [
                    {"logicalChannelID": int(lcid), "startingSlotNumber": _slot_of(when, scs_khz)}
                    for lcid, when in ue.add.items()
                ],
                "logicalChanContByNearRTRicToRel-List": [
                    {"logicalChannelID": int(lcid), "startingSlotNumber": _slot_of(when, scs_khz)}
                    for lcid, when in ue.release.items()
                ],
            }
        )
    return load_codec().encode(
        "E2SM-LLC-ControlMessage",
        {
            "ric-controlMessage-formats": (
                "controlMessage-Format1",
                {"controlType": ("logicalChannelHandlingControl", {"logicalChannelUEID-List": items})},
            )
        },
    )


def riv(bwp_rbs: int, rb_start: int, nof_rbs: int) -> int:
    """Resource indication value of a run of VRBs (TS 38.214, Section 5.1.2.2.2)."""
    if nof_rbs < 1 or rb_start < 0 or rb_start + nof_rbs > bwp_rbs:
        raise ValueError(f"RBs {rb_start}..{rb_start + nof_rbs} do not lie in a BWP of {bwp_rbs} RBs")
    if nof_rbs - 1 <= bwp_rbs // 2:
        return bwp_rbs * (nof_rbs - 1) + rb_start
    return bwp_rbs * (bwp_rbs - nof_rbs + 1) + (bwp_rbs - 1 - rb_start)


def riv_bits(bwp_rbs: int, rb_start: int, nof_rbs: int, *, dynamic_switch: bool = False) -> Tuple[int, int]:
    """The frequency domain resource field of DCI format 1_1 for a run of VRBs (resource allocation
    type 1), as ``(value, number of bits)``. With ``dynamic_switch`` the field has the leading bit
    that selects type 1 for a UE configured with ``resourceAllocation dynamicSwitch``."""
    nof_bits = max(1, (bwp_rbs * (bwp_rbs + 1) // 2 - 1).bit_length())
    value = riv(bwp_rbs, rb_start, nof_rbs)
    if dynamic_switch:
        value |= 1 << nof_bits
        nof_bits += 1
    return value, nof_bits


def _bit_string(value: int, nof_bits: int) -> Tuple[bytes, int]:
    nof_octets = (nof_bits + 7) // 8
    return ((value << (nof_octets * 8 - nof_bits)).to_bytes(nof_octets, "big"), nof_bits)


@dataclass(frozen=True)
class Dci10:
    """The fields of DCI format 1_0 that a grant states (clause 8.3.26)."""

    #: Resource indication value, see :func:`riv`.
    freq_resource: int
    time_resource: int
    mcs: int
    #: 0 grants a new transport block; another value retransmits the oldest granted block that waits.
    rv: int = 0
    interleaved: bool = False

    def to_asn(self) -> tuple:
        body = {
            "freqDomainResources": int(self.freq_resource),
            "timeDomainResources": int(self.time_resource),
            "mcs": int(self.mcs),
            "redundancyVersion": int(self.rv),
        }
        if self.interleaved:
            body["vrbToPrbMapping"] = "interleaved"
        return ("dci-10", body)


@dataclass(frozen=True)
class Dci11:
    """The fields of DCI format 1_1 that a grant states (clause 8.3.26), for one transport block."""

    #: Frequency domain resource field as ``(value, number of bits)``, see :func:`riv_bits`.
    freq_resource: Tuple[int, int]
    time_resource: int
    mcs: int
    rv: int = 0
    #: Antenna ports field as ``(value, number of bits)``; 4 to 6 bits.
    antenna_ports: Tuple[int, int] = (0, 4)
    interleaved: bool = False

    def to_asn(self) -> tuple:
        body = {
            "freqDomainResources": _bit_string(*self.freq_resource),
            "timeDomainResources": int(self.time_resource),
            # Mandatory in the grammar; it applies with dynamic PRB bundling only.
            "prbBundlingSizeIndicator": 0,
            "mcs-TB1": int(self.mcs),
            "redundancyVersion-TB1": int(self.rv),
            "antennaPorts": _bit_string(*self.antenna_ports),
            "dmrsSequenceInit": 0,
        }
        if self.interleaved:
            body["vrbToPrbMapping"] = "interleaved"
        return ("dci-11", body)


@dataclass(frozen=True)
class Grant:
    """One DL grant of a slot: the UE, the bytes of each logical channel, and the DCI."""

    #: 1..63, unique in its slot. The outcome names the grant by it.
    grant_id: int
    ue: Union[int, UeId]
    #: LCID -> bytes of the logical channel in the transport block.
    lc_bytes: Dict[int, int]
    dci: Union[Dci10, Dci11]

    def to_asn(self) -> dict:
        return {
            "grantID": int(self.grant_id),
            "ueID": _ue(self.ue),
            "logicalChannel-List": [
                {"logicalChannelID": int(lcid), "noofBytes-TB1": int(nof_bytes)} for lcid, nof_bytes in self.lc_bytes.items()
            ],
            "dlControlInfoType": self.dci.to_asn(),
        }


@dataclass(frozen=True)
class SlotGrants:
    """The grants of one slot: a :class:`~ocudu_e3.RadioTime` or a ``(frame, slot)`` pair."""

    slot: object
    grants: Sequence[Grant]


def dl_scheduling_control(slots: Sequence[SlotGrants], scs_khz: Optional[int] = None) -> bytes:
    """``E2SM-LLC-ControlMessage`` with a ``dlSchedulingControl`` of single-user grants.

    The grammar asks every slot for a spatial multiplexing group and a precoder. This writes the one
    group without resources and the one precoder of a single coefficient (0, 0) that OCUDU reads as
    "the precoding of the DU"; OCUDU refuses explicit precoders and groups that share resources.
    """
    items = []
    for slot in slots:
        if not 1 <= len(slot.grants) <= 63:
            raise ValueError("a slot carries 1 to 63 grants")
        items.append(
            {
                "slotInfo": _slot_of(slot.slot, scs_khz),
                "dlGrant-List": [grant.to_asn() for grant in slot.grants],
                "pdschSMG-List": [{"precoderID": 0, "startRB": 0, "noofRBs": 0, "startSymbol": 0, "noofSymbols": 0}],
                "csiRsPrecodingBand-List": [],
                "precoder-List": [{"precoderCoeff-List": [{"precoderCoeff-I": 0, "precoderCoeff-Q": 0}]}],
            }
        )
    return load_codec().encode(
        "E2SM-LLC-ControlMessage",
        {
            "ric-controlMessage-formats": (
                "controlMessage-Format1",
                {"controlType": ("dlSchedulingControl", {"dlSlotToBeScheduled-List": items})},
            )
        },
    )


def _ntp_to_utc_ns(ntp: bytes) -> int:
    seconds = int.from_bytes(ntp[:4], "big")
    fraction = int.from_bytes(ntp[4:], "big")
    if seconds < _NTP_UNIX_OFFSET_S:
        seconds += 1 << 32
    return (seconds - _NTP_UNIX_OFFSET_S) * 1_000_000_000 + ((fraction * 1_000_000_000) >> 32)


@dataclass(frozen=True)
class GrantOutcome:
    """What the RAN did with one grant."""

    grant_id: int
    #: Every logical channel got the bytes that the grant asked for.
    fully_executed: bool
    #: Otherwise, per logical channel: LCID -> (bytes scheduled, cause). See :data:`GRANT_CAUSES`.
    lc_outcomes: Dict[int, Tuple[int, int]] = field(default_factory=dict)

    @property
    def executed(self) -> bool:
        """The grant carried bytes: in full, or fewer than asked."""
        return self.fully_executed or any(nof_bytes > 0 for nof_bytes, _ in self.lc_outcomes.values())


@dataclass(frozen=True)
class AdditionalAllocation:
    """A DL allocation that the DU made in a slot of the control beside the grants."""

    nof_bytes: int
    ue: Optional[UeId] = None
    lcid: Optional[int] = None
    start_symbol: Optional[int] = None
    nof_symbols: Optional[int] = None
    start_rb: Optional[int] = None
    nof_rbs: Optional[int] = None


@dataclass(frozen=True)
class SlotOutcome:
    sfn: int
    slot: int
    grants: List[GrantOutcome]
    additional: List[AdditionalAllocation]
    #: Positions of the CSI-RS precoding bands that were not executed, with their causes.
    csi_rs_bands_not_executed: Dict[int, int]


@dataclass(frozen=True)
class LlcControlOutcome:
    """``E2SM-LLC-ControlOutcome``: of a Logical Channel Handling Control the received timestamp, of
    a DL Scheduling Control also the processing time margin and the outcome of every slot."""

    #: UTC at which the RAN received the control, in nanoseconds since the Unix epoch.
    received_utc_ns: int
    #: Time between the reception and the latest arrival that the first slot of the control allowed,
    #: in seconds (resolution 2^-15 s). Negative: the control came that much too late for that slot.
    processing_time_margin_s: Optional[float] = None
    slots: List[SlotOutcome] = field(default_factory=list)
    #: Slot at which the control took effect, or the slot that the RAN was in when it refused it.
    applied_time: Optional[RadioTime] = None


def decode_control_outcome(data: bytes, codec: Optional[LlcCodec] = None) -> LlcControlOutcome:
    """Read an ``E2SM-LLC-ControlOutcome``."""
    codec = codec or load_codec()
    kind, body = codec.decode("E2SM-LLC-ControlOutcome", data)["ric-controlOutcome-formats"][1]["controlType"]
    if kind == "logicalChannelHandling":
        return LlcControlOutcome(_ntp_to_utc_ns(bytes(body)))
    slots = []
    for item in body["scheduledSlotOutcome-List"]:
        grants = []
        for grant in item["dlGrantOutcome-List"]:
            level, detail = grant["executionLevel"]
            if level == "fullyExecuted":
                grants.append(GrantOutcome(int(grant["grantID"]), True))
            else:
                grants.append(
                    GrantOutcome(
                        int(grant["grantID"]),
                        False,
                        {
                            int(lc["logicalChannelID"]): (int(lc["noofBytesScheduled"]), int(lc["cause"]))
                            for lc in detail["scheduledLogicalChannelOutcome-List"]
                        },
                    )
                )
        additional = [
            AdditionalAllocation(
                int(entry["noofBytesScheduled"]),
                UeId.from_asn(entry["ueid"]) if "ueid" in entry else None,
                entry.get("logicalChannelID"),
                entry.get("startSymbol"),
                entry.get("noofSymbols"),
                entry.get("startRB"),
                entry.get("noofRBs"),
            )
            for entry in item["additionalDlAllocation-List"]
        ]
        bands = {int(band["csiRsPrecodingBandID"]): int(band["cause"]) for band in item["csiRsPrecodingBandsNotExecuted-List"]}
        _, slot = item["slotInfo"]["slotIndex"]
        slots.append(SlotOutcome(int(item["slotInfo"]["systemFrameNumber"]), int(slot), grants, additional, bands))
    return LlcControlOutcome(
        _ntp_to_utc_ns(bytes(body["receivedTimestamp"])), int(body["processingTimeMargin"]) / 32768.0, slots
    )


def _send(client, style: int, message: bytes, target_time, validity_slots, timeout) -> LlcControlOutcome:
    if timeout is None:
        # The answer comes when the scheduler has passed the last slot of the control.
        timeout = max(client.timeout, 15.0)
    try:
        result = client.control(
            SERVICE_MODEL_LLC,
            style,
            control_data(control_header(style), message),
            request_ack=True,
            timeout=timeout,
            target_time=target_time,
            validity_slots=validity_slots,
        )
    except Exception as error:
        # A refusal of a control that the RAN could read carries its outcome: the received timestamp
        # and, for grants, why each was not executed.
        outcome = getattr(error, "outcome", None)
        if outcome:
            decoded = decode_control_outcome(outcome)
            error.llc_outcome = LlcControlOutcome(
                decoded.received_utc_ns, decoded.processing_time_margin_s, decoded.slots, getattr(error, "applied_time", None)
            )
        raise
    decoded = decode_control_outcome(result.outcome)
    return LlcControlOutcome(decoded.received_utc_ns, decoded.processing_time_margin_s, decoded.slots, result.applied_time)


def delegate_channels(
    client,
    ue: Union[int, UeId],
    lcids: Sequence[int],
    *,
    start=None,
    target_time=None,
    validity_slots: Optional[int] = None,
    scs_khz: Optional[int] = None,
    timeout: Optional[float] = None,
) -> LlcControlOutcome:
    """Take DL logical channels (data radio bearers, LCID 4..32) of a UE from the scheduler of the DU.

    From the slot ``start`` (a :class:`~ocudu_e3.RadioTime` or ``(frame, slot)``) or, with
    ``target_time`` (E3 ``targetTime``, the default being the next slot), from that slot on, the DU
    gives the channels no DL bytes of its own: the dApp serves them with :func:`schedule`.
    ``validity_slots`` returns them to the DU after that many slots. The DU also takes them back when
    the dApp grants nothing for the UE during the watchdog time of the RAN, and when the dApp
    disconnects. The call returns when the scheduler has applied the control.

    The grammar asks for a channel to release as well: this names SRB 1, whose release changes
    nothing, as a signalling bearer is never delegated.
    """
    if start is None and target_time is None:
        target_time = "next"
    # With a target of the envelope the starting slots of the message are not read.
    when = start if start is not None else (0, 0)
    message = lc_handling_control([ChannelHandling(ue, {int(lcid): when for lcid in lcids}, {1: when})], scs_khz)
    return _send(client, CONTROL_STYLE_LC_HANDLING, message, target_time, validity_slots, timeout)


def release_channels(
    client,
    ue: Union[int, UeId],
    lcids: Sequence[int],
    *,
    start=None,
    target_time=None,
    scs_khz: Optional[int] = None,
    timeout: Optional[float] = None,
) -> LlcControlOutcome:
    """Hand DL logical channels of a UE back to the scheduler of the DU.

    The grammar asks for a channel to add as well: this names the released channels in both lists
    from the same slot, which OCUDU reads as a release.
    """
    if start is None and target_time is None:
        target_time = "next"
    when = start if start is not None else (0, 0)
    channels = {int(lcid): when for lcid in lcids}
    message = lc_handling_control([ChannelHandling(ue, channels, channels)], scs_khz)
    return _send(client, CONTROL_STYLE_LC_HANDLING, message, target_time, None, timeout)


def schedule(
    client, slots: Sequence[SlotGrants], *, scs_khz: Optional[int] = None, timeout: Optional[float] = None
) -> LlcControlOutcome:
    """Send DL grants for up to 63 slots and wait for their outcome.

    The RAN places each grant in its slot as stated, or not at all, and answers when the scheduler
    has passed the last slot. A control of which no grant was executed raises
    :class:`~ocudu_e3.E3ProtocolError`; its ``llc_outcome`` says why, grant by grant, and its cause
    is ``targetTimeMissed`` when every slot came too late.
    """
    return _send(client, CONTROL_STYLE_SCHEDULING, dl_scheduling_control(slots, scs_khz), None, None, timeout)
