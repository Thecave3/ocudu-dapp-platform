# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-KPM (RAN function 14): the REPORT services of O-RAN E2SM-KPM for dApps.

The service model defines no information element of its own. A dApp sends the RAN the octets of an
``E2SM-KPM-EventTriggerDefinition`` and of an ``E2SM-KPM-ActionDefinition``, and receives the octets
of ``E2SM-KPM-IndicationHeader`` and ``E2SM-KPM-IndicationMessage``: what an xApp exchanges with the
node over E2, from the same collection of the measurements.

This module always reads and writes the two containers of ``e3sm-kpm-v1.asn1``. It reads and writes
the E2SM-KPM octets themselves when it is given the ASN.1 module of E2SM-KPM (``E2SM-KPM-IEs``):
**that module is not shipped**, because the O-RAN ALLIANCE does not publish it under a licence that
allows redistribution here (the E2SM-LLC and E2SM common modules are, and are shipped). Point
``OCUDU_E2SM_KPM_ASN1`` at a copy of it, or pass ``kpm_module`` to :func:`load_codec`. Without it an
indication carries the octets and no decoded value, and a subscription is made from octets that the
caller supplies.
"""

from __future__ import annotations

import os
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence

from .radio_time import RadioTime
from .schema import SERVICE_MODEL_KPM

#: Telemetry identifiers: the RIC Style Types of the REPORT services of E2SM-KPM.
REPORT_STYLE_NODE = 1
REPORT_STYLE_SINGLE_UE = 2
REPORT_STYLE_CONDITION_UE = 3
REPORT_STYLE_COMMON_CONDITION_UE = 4
REPORT_STYLE_MULTIPLE_UES = 5

E3SM_KPM_SCHEMA = "e3sm-kpm-v1.asn1"
E2SM_COMMON_SCHEMA = "o-ran-wg3-e2sm.asn"

_NTP_UNIX_OFFSET_S = 2208988800


def _container_candidates(explicit: str | os.PathLike[str] | None) -> Iterable[Path]:
    if explicit:
        yield Path(explicit)
    env = os.environ.get("OCUDU_E3_SCHEMA_DIR")
    if env:
        yield Path(env)
    here = Path(__file__).resolve()
    yield here.parents[2] / "schemas" / "e3"
    yield here.parents[2] / "schema"
    yield Path(sys.prefix) / "share" / "ocudu" / "dapp" / "schema"
    yield Path("/usr/local/share/ocudu/dapp/schema")
    yield Path("/usr/share/ocudu/dapp/schema")
    yield here.parent / "schema"


def _common_candidates() -> Iterable[Path]:
    here = Path(__file__).resolve()
    yield here.parents[2] / "schemas" / "e2" / "e2sm" / E2SM_COMMON_SCHEMA
    for directory in _container_candidates(None):
        yield directory / "o-ran" / E2SM_COMMON_SCHEMA
        yield directory / E2SM_COMMON_SCHEMA


def locate_container_schema(explicit_dir: str | os.PathLike[str] | None = None) -> Path:
    """The module of the E3SM-KPM containers, which is shipped."""
    for directory in _container_candidates(explicit_dir):
        path = directory / E3SM_KPM_SCHEMA
        if path.is_file():
            return path
    raise FileNotFoundError(f"cannot locate {E3SM_KPM_SCHEMA}; set OCUDU_E3_SCHEMA_DIR")


class KpmCodec:
    """APER codec of the E3SM-KPM containers and, with the O-RAN module, of E2SM-KPM."""

    def __init__(self, container_schema: Path, kpm_module: Optional[Path] = None):
        try:
            import asn1tools
        except ImportError as error:  # pragma: no cover - environment dependent
            raise RuntimeError("E3SM-KPM requires the asn1tools package") from error
        self._containers = asn1tools.compile_files([str(container_schema)], "per")
        self._kpm = None
        self.kpm_module = Path(kpm_module) if kpm_module else None
        if self.kpm_module is not None:
            if not self.kpm_module.is_file():
                raise FileNotFoundError(f"no E2SM-KPM ASN.1 module at {self.kpm_module}")
            files = [str(self.kpm_module)]
            text = self.kpm_module.read_text()
            # The module imports the common information elements, unless the copy holds them itself.
            if "E2SM-COMMON-IEs" in text and "\nE2SM-COMMON-IEs" not in text:
                common = next((path for path in _common_candidates() if path.is_file()), None)
                if common is None:
                    raise FileNotFoundError(f"cannot locate {E2SM_COMMON_SCHEMA}, which E2SM-KPM-IEs imports")
                files.append(str(common))
            self._kpm = asn1tools.compile_files(files, "per")

    @property
    def decodes_e2sm(self) -> bool:
        """True when the E2SM-KPM module is at hand."""
        return self._kpm is not None

    def subscription_data(self, event_trigger: bytes, action_definition: bytes) -> bytes:
        return bytes(
            self._containers.encode(
                "E3KPM-SubscriptionData",
                {"eventTrigger": bytes(event_trigger), "actionDefinition": bytes(action_definition)},
            )
        )

    def indication_data(self, payload: bytes) -> tuple[bytes, bytes]:
        container = self._containers.decode("E3KPM-IndicationData", bytes(payload))
        return bytes(container["indicationHeader"]), bytes(container["indicationMessage"])

    def encode(self, type_name: str, value) -> bytes:
        if self._kpm is None:
            raise RuntimeError(_NO_MODULE)
        return bytes(self._kpm.encode(type_name, value))

    def decode(self, type_name: str, data: bytes):
        if self._kpm is None:
            raise RuntimeError(_NO_MODULE)
        return self._kpm.decode(type_name, bytes(data))


_NO_MODULE = (
    "the E2SM-KPM ASN.1 module (E2SM-KPM-IEs) is not shipped: set OCUDU_E2SM_KPM_ASN1 to a copy of it, "
    "or supply the encoded octets"
)

_CODECS: Dict[tuple, KpmCodec] = {}


def load_codec(
    kpm_module: str | os.PathLike[str] | None = None, schema_dir: str | os.PathLike[str] | None = None
) -> KpmCodec:
    """The codec, with E2SM-KPM when ``kpm_module`` or ``OCUDU_E2SM_KPM_ASN1`` names its module."""
    module = kpm_module or os.environ.get("OCUDU_E2SM_KPM_ASN1") or None
    key = (str(module) if module else None, str(schema_dir) if schema_dir else None)
    if key not in _CODECS:
        _CODECS[key] = KpmCodec(locate_container_schema(schema_dir), Path(module) if module else None)
    return _CODECS[key]


# ---------------------------------------------------------------------------
# Subscriptions
# ---------------------------------------------------------------------------


def event_trigger(period_ms: int, codec: Optional[KpmCodec] = None) -> bytes:
    """``E2SM-KPM-EventTriggerDefinition`` of format 1: a report every ``period_ms``."""
    codec = codec or load_codec()
    return codec.encode(
        "E2SM-KPM-EventTriggerDefinition",
        {"eventDefinition-formats": ("eventDefinition-Format1", {"reportingPeriod": int(period_ms)})},
    )


def node_action(measurements: Sequence[str], granularity_ms: int = 1000, codec: Optional[KpmCodec] = None) -> bytes:
    """``E2SM-KPM-ActionDefinition`` of REPORT style 1 for node-level measurements by name, each
    without a label."""
    codec = codec or load_codec()
    items = [
        {"measType": ("measName", str(name)), "labelInfoList": [{"measLabel": {"noLabel": "true"}}]}
        for name in measurements
    ]
    return codec.encode(
        "E2SM-KPM-ActionDefinition",
        {
            "ric-Style-Type": REPORT_STYLE_NODE,
            "actionDefinition-formats": (
                "actionDefinition-Format1",
                {"measInfoList": items, "granulPeriod": int(granularity_ms)},
            ),
        },
    )


def subscription_data(event_trigger_octets: bytes, action_definition_octets: bytes, codec: Optional[KpmCodec] = None) -> bytes:
    """``E3-SubscriptionRequest.subscriptionData`` of E3SM-KPM from the two E2SM-KPM encodings."""
    return (codec or load_codec()).subscription_data(event_trigger_octets, action_definition_octets)


def subscribe(
    client,
    event_trigger_octets: bytes,
    action_definition_octets: bytes,
    style: int = REPORT_STYLE_NODE,
    *,
    subscription_time_s: Optional[int] = None,
):
    """Subscribe ``client`` (an :class:`~ocudu_e3.E3Client`) with the octets of an E2SM-KPM event
    trigger definition and action definition. ``style`` is the REPORT style of the action."""
    return client.subscribe(
        [int(style)],
        ran_function=SERVICE_MODEL_KPM,
        subscription_data=subscription_data(event_trigger_octets, action_definition_octets),
        subscription_time_s=subscription_time_s,
    )


def subscribe_node_measurements(
    client, measurements: Sequence[str], period_ms: int = 1000, granularity_ms: int = 1000, **kwargs
):
    """Subscribe to node-level measurements by name (REPORT style 1). Needs the E2SM-KPM module."""
    return subscribe(client, event_trigger(period_ms), node_action(measurements, granularity_ms), REPORT_STYLE_NODE, **kwargs)


# ---------------------------------------------------------------------------
# Indications
# ---------------------------------------------------------------------------


@dataclass
class KpmIndication:
    """One E3SM-KPM indication: an E2SM-KPM indication header and message."""

    #: REPORT style of the indication (the telemetry identifier).
    telemetry_id: Optional[int] = None
    #: The octets of the E2SM-KPM indication header and message, as an xApp receives them over E2.
    header: bytes = b""
    message: bytes = b""
    #: The decoded header and message, or ``None`` without the E2SM-KPM module.
    header_value: Optional[Dict[str, Any]] = None
    message_value: Optional[Any] = None
    #: Start of the collection, seconds since the Unix epoch (from ``colletStartTime``).
    collection_start_s: Optional[int] = None
    #: Measurement names of a message of format 1, in the order of the records.
    measurement_names: List[str] = field(default_factory=list)
    #: Records of a message of format 1: one list of values per granularity period; ``None`` is "no value".
    records: List[List[Optional[float]]] = field(default_factory=list)
    #: ``E3-IndicationMessage.radioTime`` (needs the granted ``radioTime`` capability).
    radio_time: Optional[RadioTime] = None
    subscription_id: Optional[int] = None
    #: ``E3-IndicationMessage.sequence``: counted by the RAN from one per subscription.
    sequence: Optional[int] = None

    @property
    def stream(self) -> str:
        return f"kpm.style{self.telemetry_id}"

    @property
    def decoded(self) -> bool:
        return self.message_value is not None

    def latest(self) -> Dict[str, Optional[float]]:
        """The values of the last granularity period by measurement name (format 1)."""
        if not self.records:
            return {}
        return dict(zip(self.measurement_names, self.records[-1]))


def _record_value(item) -> Optional[float]:
    kind, value = item
    if kind in ("integer", "real"):
        return float(value) if kind == "real" else int(value)
    return None


def decode_e2sm_indication(header: bytes, message: bytes, codec: Optional[KpmCodec] = None) -> KpmIndication:
    """Read the octets of an E2SM-KPM indication header and message, as far as the codec can."""
    codec = codec or load_codec()
    out = KpmIndication(header=bytes(header), message=bytes(message))
    if not codec.decodes_e2sm:
        return out
    decoded_header = codec.decode("E2SM-KPM-IndicationHeader", header)
    kind, body = decoded_header["indicationHeader-formats"]
    out.header_value = {"format": kind, **body}
    stamp = bytes(body.get("colletStartTime", b""))
    if len(stamp) == 4:
        out.collection_start_s = int.from_bytes(stamp, "big") - _NTP_UNIX_OFFSET_S
    kind, body = codec.decode("E2SM-KPM-IndicationMessage", message)["indicationMessage-formats"]
    out.message_value = (kind, body)
    if kind == "indicationMessage-Format1":
        out.measurement_names = [
            item["measType"][1] if item["measType"][0] == "measName" else f"id-{item['measType'][1]}"
            for item in body.get("measInfoList", [])
        ]
        out.records = [[_record_value(record) for record in data["measRecord"]] for data in body["measData"]]
    return out


def decode_indication(payload: bytes, telemetry_id: Optional[int] = None, codec: Optional[KpmCodec] = None) -> KpmIndication:
    """Read ``E3-IndicationMessage.protocolData`` of an E3SM-KPM indication."""
    codec = codec or load_codec()
    header, message = codec.indication_data(payload)
    out = decode_e2sm_indication(header, message, codec)
    if telemetry_id is not None:
        out.telemetry_id = int(telemetry_id)
    return out


def decode_function_data(data: bytes, codec: Optional[KpmCodec] = None) -> Optional[Dict[str, Any]]:
    """Read ``ranFunctionData``: the E2SM-KPM RAN function description, as the REPORT styles with
    the measurement names of each. ``None`` without the E2SM-KPM module."""
    codec = codec or load_codec()
    if not codec.decodes_e2sm:
        return None
    description = codec.decode("E2SM-KPM-RANfunction-Description", data)
    styles = []
    for style in description.get("ric-ReportStyle-List", []):
        styles.append(
            {
                "style": style["ric-ReportStyle-Type"],
                "name": style["ric-ReportStyle-Name"],
                "measurements": [item["measName"] for item in style.get("measInfo-Action-List", [])],
            }
        )
    return {"short_name": description["ranFunction-Name"]["ranFunction-ShortName"], "report_styles": styles}
