# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Typed views of E3SM-OCUDU-RAN-EVENTS (RAN function 17 on OCUDU by default): the RAN seams as event
streams and the slot snapshot as a slot-aligned stream. See ``schemas/e3/e3sm-ocudu-ran-events-v1.asn1``.

    with E3Client(host, capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:   # with radioTime
        client.setup()
        events = client.subscribe(["slice.allocation", "fapi.crc"], ran_function="E3SM-OCUDU-RAN-EVENTS",
                                  subscription_data=ran_events.subscription_data(client.codec, rnti_filter=[0x4601]))
        slots = client.subscribe(["slot.snapshot"], ran_function="E3SM-OCUDU-RAN-EVENTS",
                                 time_alignment=TimeAlignment(every_n_slots=20, phase=0))
        for indication in client.indications():
            for record in indication.records:
                print(record.stream, record.radio_time, record.fields)
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Dict, Iterable, List, Optional

from .radio_time import RadioTime
from .schema import RAN_EVENTS_IDS, RAN_EVENTS_NAMES, E3Codec, read_u64

#: CHOICE alternative of ``RanEvents-Body`` -> stream name.
_BODY_STREAMS = {
    "ueIdentity": "ue.identity",
    "fapiDlTti": "fapi.dl_tti",
    "fapiUlTti": "fapi.ul_tti",
    "fapiUlDci": "fapi.ul_dci",
    "fapiTxData": "fapi.tx_data",
    "fapiCrc": "fapi.crc",
    "fapiUci": "fapi.uci",
    "fapiSrs": "fapi.srs",
    "fapiRach": "fapi.rach",
    "fapiRxData": "fapi.rx_data",
    "sliceAllocation": "slice.allocation",
    "seamStats": "seam.stats",
    "slotSnapshot": "slot.snapshot",
    "schedInput": "sched.input",
    "schedHarq": "sched.harq",
    "ueLifecycle": "ue.lifecycle",
    "rrcProcedure": "rrc.procedure",
    "ngapProcedure": "ngap.procedure",
    "e1apBearer": "e1ap.bearer",
    "msgCopy": "msg.copy",
    "pdcpDl": "pdcp.dl",
    "pdcpUl": "pdcp.ul",
    "rlcDl": "rlc.dl",
    "rlcUl": "rlc.ul",
    "pdcpEvent": "pdcp.event",
    "rlcEvent": "rlc.event",
    "bearerIdentity": "bearer.identity",
    "slotClock": "slot.clock",
    "slotControlApplied": "slot.control_applied",
}

_DROP_POLICIES = ("dropNewest", "dropOldest", "coalesceLatest")


def plmn_to_text(octets: bytes) -> str:
    """A 3-octet PLMN Identity (TS 38.473, 9.3.1.14) as "MCCMNC" digits."""
    b0, b1, b2 = bytes(octets)
    mcc = f"{b0 & 0xF}{b0 >> 4}{b1 & 0xF}"
    mnc3 = b1 >> 4
    mnc = f"{b2 & 0xF}{b2 >> 4}" if mnc3 == 0xF else f"{mnc3}{b2 & 0xF}{b2 >> 4}"
    return mcc + mnc


def plmn_from_text(plmn: str) -> bytes:
    """ "MCCMNC" digits (5 or 6) as the 3-octet PLMN Identity."""
    digits = [int(character) for character in plmn]
    if len(digits) not in (5, 6):
        raise ValueError("a PLMN is 5 or 6 digits")
    mcc, mnc = digits[:3], digits[3:]
    if len(mnc) == 2:
        return bytes([mcc[1] << 4 | mcc[0], 0xF0 | mcc[2], mnc[1] << 4 | mnc[0]])
    return bytes([mcc[1] << 4 | mcc[0], mnc[0] << 4 | mcc[2], mnc[2] << 4 | mnc[1]])


@dataclass(frozen=True)
class Snssai:
    sst: int
    sd: Optional[int] = None

    @classmethod
    def from_asn(cls, body: dict) -> "Snssai":
        return cls(body["sST"][0], int.from_bytes(body["sD"], "big") if "sD" in body else None)

    def to_asn(self) -> dict:
        body = {"sST": bytes([self.sst])}
        if self.sd is not None:
            body["sD"] = int(self.sd).to_bytes(3, "big")
        return body


def subscription_data(
    codec: E3Codec,
    *,
    cell: Optional[int] = None,
    rnti_filter: Iterable[int] = (),
    sample_every_n: Optional[int] = None,
    drop_policy: Optional[str] = None,
    maximum_records_per_second: Optional[int] = None,
    snapshot_ues: Optional[bool] = None,
) -> bytes:
    """``RanEvents-SubscriptionData`` for :meth:`E3Client.subscribe`. Every parameter applies to all
    streams of the subscription; what is left out takes the default (all cells, all UEs, every
    record, ``dropOldest``, no rate cap, no per-UE list in a slot snapshot)."""
    body: dict = {}
    if cell is not None:
        body["cell"] = int(cell)
    rntis = [int(rnti) for rnti in rnti_filter]
    if rntis:
        body["rntiFilter"] = rntis
    if sample_every_n is not None:
        body["sampleEveryN"] = int(sample_every_n)
    if drop_policy is not None:
        if drop_policy not in _DROP_POLICIES:
            raise ValueError(f"unknown drop policy {drop_policy!r}; known: {list(_DROP_POLICIES)}")
        body["dropPolicy"] = drop_policy
    if maximum_records_per_second is not None:
        body["maximumRecordsPerSecond"] = int(maximum_records_per_second)
    if snapshot_ues is not None:
        body["snapshotUes"] = bool(snapshot_ues)
    return codec.encode("RanEvents-SubscriptionData", body)


def _plain(value: Any) -> Any:
    """Fixed-width numbers, PLMNs and S-NSSAIs of a decoded record as Python values."""
    if isinstance(value, dict):
        result = {}
        for key, item in value.items():
            if key == "plmnIdentity":
                result[key] = plmn_to_text(item)
            elif key == "sNSSAI":
                result[key] = Snssai.from_asn(item)
            elif key == "name":
                result[key] = bytes(item).decode("utf-8", "replace")
            elif key == "message":
                # The encoded message of a message copy stays octets, whatever its length.
                result[key] = bytes(item)
            elif isinstance(item, (bytes, bytearray)) and len(item) == 8 and key != "payload":
                result[key] = read_u64(item)
            else:
                result[key] = _plain(item)
        return result
    if isinstance(value, list):
        return [_plain(item) for item in value]
    return value


@dataclass
class RanEvent:
    """One record of a RAN events indication."""

    #: Stream name, e.g. ``"slice.allocation"``.
    stream: str
    #: DU cell index (scheduler and DU streams) or FAPI sector (FAPI streams).
    cell: Optional[int]
    #: Slot of the record; ``None`` for records without one (``ue.identity``, ``seam.stats``).
    radio_time: Optional[RadioTime]
    monotonic_ns: int
    #: Position of the record in its observation point; a gap is what the filters or a loss removed.
    sequence: int
    #: Records of the stream this subscription lost before this one.
    dropped: int
    #: The record, with the field names of the ASN.1 module. PLMNs are "MCCMNC" strings, S-NSSAIs
    #: are :class:`Snssai`, 64-bit numbers are ``int``; absent optional fields are absent.
    fields: Dict[str, Any] = field(default_factory=dict)

    @property
    def telemetry_id(self) -> int:
        return RAN_EVENTS_IDS[self.stream]

    def __getitem__(self, name: str) -> Any:
        return self.fields[name]

    def get(self, name: str, default: Any = None) -> Any:
        return self.fields.get(name, default)


@dataclass
class RanEventsIndication:
    """One reassembled ``RanEvents-IndicationData``: a batch of records of one stream."""

    telemetry_id: int
    records: List[RanEvent]
    #: ``E3-IndicationMessage.sequence``: the number of the indication in this stream of its
    #: subscription, counted by the RAN from one and through modifications; a gap is an indication
    #: lost on the way. The records state what the RAN lost before (``RanEvent.dropped``).
    sequence: Optional[int] = None
    subscription_id: Optional[int] = None
    #: ``E3-IndicationMessage.radioTime``: the slot of the first record that has one.
    radio_time: Optional[RadioTime] = None
    #: The tensor descriptor of an indication delivered by reference: its records were read from a
    #: row of the shared region (``layoutId`` 1: the row holds the complete indication).
    by_reference: Optional[object] = None

    @property
    def stream(self) -> str:
        return RAN_EVENTS_NAMES.get(self.telemetry_id, f"telemetry-{self.telemetry_id}")


def decode_records(codec: E3Codec, payload: bytes) -> List[RanEvent]:
    """Decode one reassembled ``RanEvents-IndicationData`` payload into its records."""
    records = []
    for item in codec.decode("RanEvents-IndicationData", payload)["records"]:
        header = item["header"]
        kind, body = item["body"]
        cell = int(header["cell"]) if "cell" in header else None
        records.append(
            RanEvent(
                stream=_BODY_STREAMS.get(kind, kind),
                cell=cell,
                radio_time=RadioTime.from_asn(header["radioTime"], cell) if "radioTime" in header else None,
                monotonic_ns=read_u64(header["monotonicNs"]),
                sequence=int(header["sequence"]),
                dropped=read_u64(header["dropped"]),
                fields=_plain(body),
            )
        )
    return records


def decode_indication(codec: E3Codec, payload: bytes, telemetry_id: Optional[int] = None) -> RanEventsIndication:
    """Decode one reassembled payload of E3SM-OCUDU-RAN-EVENTS."""
    records = decode_records(codec, payload)
    if telemetry_id is None:
        telemetry_id = records[0].telemetry_id
    return RanEventsIndication(telemetry_id=int(telemetry_id), records=records)


def decode_function_data(codec: E3Codec, data: bytes) -> dict:
    """``RanEvents-RanFunctionData``: the streams the RAN offers (name, trigger, record version,
    whether the RNTI filter applies, whether the stream is slot aligned), its cells and bounds."""
    decoded = codec.decode("RanEvents-RanFunctionData", data)
    for stream in decoded["streams"]:
        stream["name"] = bytes(stream["name"]).decode("utf-8", "replace")
    return decoded


#: Seconds between the Unix epoch and the GPS epoch (1980-01-06T00:00:00 UTC).
UNIX_TO_GPS_EPOCH_SECONDS = 315964800
#: Seconds by which TAI is ahead of GPS time.
TAI_MINUS_GPS_SECONDS = 19


def slot_clock_gps_ns(record: RanEvent) -> Optional[int]:
    """GPS time of the start of the decision of a ``slot.clock`` record, in nanoseconds since the GPS
    epoch, or ``None`` when the RAN host states no TAI (clock not synchronised, or TAI offset unknown)."""
    if record.stream != "slot.clock" or "tai" not in record.fields:
        return None
    return int(record["tai"]) - (UNIX_TO_GPS_EPOCH_SECONDS + TAI_MINUS_GPS_SECONDS) * 1_000_000_000


def slot_start_utc_ns(record: RanEvent, slot_count: int) -> int:
    """Wall-clock time at which the scheduler of the cell of a ``slot.clock`` record starts to decide
    the slot whose count is ``slot_count`` (extrapolated with the nominal slot duration)."""
    if record.stream != "slot.clock" or record.radio_time is None:
        raise ValueError("a slot.clock record with its radio time is needed")
    slot_ns = 10_000_000 // record.radio_time.slots_per_frame
    return int(record["utc"]) + (int(slot_count) - int(record["slotCount"])) * slot_ns


def control_lateness_slots(record: RanEvent) -> int:
    """Slots between the target of a slot-targeted control and the slot at which the scheduler acted on
    it, from a ``slot.control_applied`` record: zero for a control applied at its target."""
    if record.stream != "slot.control_applied":
        raise ValueError("a slot.control_applied record is needed")
    return int(record["slotCount"]) - int(record["targetSlotCount"])
