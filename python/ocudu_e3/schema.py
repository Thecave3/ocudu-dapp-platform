# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Schema discovery and APER codec construction."""

from __future__ import annotations

import os
import sys
from pathlib import Path
from typing import Iterable, Sequence

MANAGEMENT_SCHEMA = "e3sm-ocudu-dapp-mgmt-v1.asn1"
# The shared E3AP grammar: libe3 0.6.0's E3AP 1.0.0 root plus the additions libe3 and OCUDU both
# declare. One wire; optional features are negotiated per connection as E3-Capabilities.
E3AP_SCHEMA = "e3ap-shared-1.0.0.asn1"
TELEMETRY_SCHEMA = "e3sm-ocudu-telemetry-v1.asn1"
MANAGEMENT_CARRIER_SCHEMA = "e3sm-ocudu-dapp-mgmt-carrier-v1.asn1"
RAN_EVENTS_SCHEMA = "e3sm-ocudu-ran-events-v1.asn1"
RC_SCHEMA = "e3sm-rc-v1.asn1"
ISAC_SCHEMA = "e3sm-isac-v1.asn1"
ALL_SCHEMAS = (E3AP_SCHEMA, TELEMETRY_SCHEMA, MANAGEMENT_CARRIER_SCHEMA, MANAGEMENT_SCHEMA, RAN_EVENTS_SCHEMA, RC_SCHEMA, ISAC_SCHEMA)

#: Names of the service models this package implements, as a RAN advertises them in
#: ``ranFunctionName``. A dApp finds a RAN function by this name: the number a RAN serves it under
#: is that RAN's choice (``E3Client.ran_function(name)``).
SERVICE_MODEL_TELEMETRY = "E3SM-OCUDU-PHY-DATA"
SERVICE_MODEL_MANAGEMENT = "E3SM-DAPP-MGMT"
#: Selected E2SM-RC controls over E3. Served only when the RAN enables it.
SERVICE_MODEL_RC = "E3SM-RC"
#: The RAN seams and the slot snapshot.
SERVICE_MODEL_RAN_EVENTS = "E3SM-OCUDU-RAN-EVENTS"
#: Sensing products and sensing tasks.
SERVICE_MODEL_ISAC = "E3SM-ISAC"
#: The Spectrum service model of the OpenAirInterface dApp framework (Northeastern University), which
#: OCUDU can serve as a compatibility function. This package does not decode it: its indications
#: arrive as ``RawIndication``.
SERVICE_MODEL_SPECTRUM = "spectrum_sm"

#: The numbers OCUDU serves these service models under by default. They identify a service model
#: only for a RAN function that states no name (a RAN of the root grammar, or a client that set up
#: as a root-grammar peer); everywhere else the advertised name decides.
RAN_FUNCTION_TELEMETRY = 10
RAN_FUNCTION_MANAGEMENT = 11
MANAGEMENT_CONTROL_REQUEST = 1
RAN_FUNCTION_RAN_EVENTS = 17
RAN_FUNCTION_RC = 15
RAN_FUNCTION_ISAC = 12
RAN_FUNCTION_SPECTRUM = 1
#: The REPORT services of O-RAN E2SM-LLC over E3 (``ocudu_e3.llc``).
SERVICE_MODEL_LLC = "E3SM-LLC"
RAN_FUNCTION_LLC = 13
#: The REPORT services of O-RAN E2SM-KPM over E3 (``ocudu_e3.kpm``).
SERVICE_MODEL_KPM = "E3SM-KPM"
RAN_FUNCTION_KPM = 14
WELL_KNOWN_RAN_FUNCTIONS = {
    RAN_FUNCTION_LLC: SERVICE_MODEL_LLC,
    RAN_FUNCTION_KPM: SERVICE_MODEL_KPM,
    RAN_FUNCTION_TELEMETRY: SERVICE_MODEL_TELEMETRY,
    RAN_FUNCTION_MANAGEMENT: SERVICE_MODEL_MANAGEMENT,
    RAN_FUNCTION_RC: SERVICE_MODEL_RC,
    RAN_FUNCTION_RAN_EVENTS: SERVICE_MODEL_RAN_EVENTS,
    RAN_FUNCTION_ISAC: SERVICE_MODEL_ISAC,
    RAN_FUNCTION_SPECTRUM: SERVICE_MODEL_SPECTRUM,
}
#: Control of RAN function 15: slice-level PRB quota (E2SM-RC CONTROL style 2, action 6).
RC_CONTROL_SLICE_PRB_QUOTA = 1

#: Telemetry identifiers of E3SM-OCUDU-RAN-EVENTS.
RAN_EVENTS_IDS = {
    "ue.identity": 1,
    "fapi.dl_tti": 2,
    "fapi.ul_tti": 3,
    "fapi.ul_dci": 4,
    "fapi.tx_data": 5,
    "fapi.crc": 6,
    "fapi.uci": 7,
    "fapi.srs": 8,
    "fapi.rach": 9,
    "fapi.rx_data": 10,
    "slice.allocation": 11,
    "seam.stats": 12,
    "slot.snapshot": 13,
    "sched.input": 14,
    "sched.harq": 15,
    "ue.lifecycle": 16,
    "rrc.procedure": 17,
    "ngap.procedure": 18,
    "e1ap.bearer": 19,
    "msg.copy": 20,
    "pdcp.dl": 21,
    "pdcp.ul": 22,
    "rlc.dl": 23,
    "rlc.ul": 24,
    "pdcp.event": 25,
    "rlc.event": 26,
    "bearer.identity": 27,
    "slot.clock": 28,
    "slot.control_applied": 29,
}
RAN_EVENTS_NAMES = {value: key for key, value in RAN_EVENTS_IDS.items()}

#: Telemetry identifiers of E3SM-ISAC: the products.
ISAC_PRODUCT_IDS = {
    "iqGrid": 1,
    "powerSpectrum": 2,
    "channelFrequencyResponse": 3,
    "channelImpulseResponse": 4,
    "delayDopplerMap": 5,
    "angleSpectrum": 6,
    "detections": 7,
    "sensingTasks": 8,
}
ISAC_PRODUCT_NAMES = {value: key for key, value in ISAC_PRODUCT_IDS.items()}

TELEMETRY_IDS = {
    "pusch.symbols": 1,
    "pusch.crc": 2,
    "srs.channel": 3,
    "pusch.dmrs_channel": 4,
    "gnb.metrics_json": 5,
    "pusch.grid": 8,
}
TELEMETRY_NAMES = {value: key for key, value in TELEMETRY_IDS.items()}

# Store interface identifiers used by the pull path (dataSubscriptions/dataPoll).
STORE_INTERFACES = {
    "pusch.symbols": 0x00020001,
    "pusch.crc": 0x00020002,
    "srs.channel": 0x00020003,
    "pusch.dmrs_channel": 0x00020004,
    "gnb.metrics_json": 0x00020005,
    "pusch.grid": 0x00020006,
}

E3AP_DEFAULT_PORT = 36423
# The root bound of one message's payload: larger service-model payloads travel in fragments, and
# only on a connection where the fragmentation capability was granted.
E3AP_MAX_FRAGMENT_BYTES = 32768
E3AP_MAX_PAYLOAD_BYTES = 16 * 1024 * 1024
# E3-SubscriptionRequest.periodicity is in microseconds, 0..60 s.
E3AP_MAX_PERIODICITY_US = 60_000_000
E3AP_MAX_SUBSCRIPTION_TIME_S = 86_400

# E3-Capabilities, in bit order. The names are the grammar's.
E3AP_CAPABILITIES = (
    "fragmentation",
    "byReference",
    "radioTime",
    "dataChannel",
    "subscriptionModification",
    "serviceUpdate",
)
# What this client implements, and therefore all it may ask for.
E3AP_SUPPORTED_CAPABILITIES = frozenset(
    {"fragmentation", "byReference", "dataChannel", "subscriptionModification", "radioTime"}
)
# What E3Client asks for unless told otherwise. A dApp that wants slot-aligned streams, the slot
# of its indications or slot-targeted controls passes ``capabilities=E3AP_SUPPORTED_CAPABILITIES``.
# ``byReference`` and ``dataChannel`` go together: the RAN grants both or neither, because a region
# reaches the dApp over the data channel only.
E3AP_DEFAULT_CAPABILITIES = frozenset({"fragmentation", "byReference", "dataChannel", "subscriptionModification"})


def encode_capabilities(names: Iterable[str]) -> tuple[bytes, int]:
    """An E3-Capabilities value for asn1tools: ``(octets, number of bits)``.

    Written with the fewest bits that hold the highest set one (at least one), as the RAN writes
    it, so equal sets are equal octets and an empty set is still present on the wire.
    """
    bits = 0
    top = 0
    for name in names:
        try:
            index = E3AP_CAPABILITIES.index(name)
        except ValueError as error:
            raise ValueError(f"unknown E3 capability {name!r}; known: {list(E3AP_CAPABILITIES)}") from error
        bits |= 1 << index
        top = max(top, index)
    nof_bits = top + 1
    octets = bytearray((nof_bits + 7) // 8)
    for index in range(nof_bits):
        if bits >> index & 1:
            octets[index // 8] |= 0x80 >> (index % 8)
    return bytes(octets), nof_bits


def decode_capabilities(value) -> frozenset[str]:
    """The names in a decoded E3-Capabilities; bits this client does not know are ignored."""
    octets, nof_bits = value
    return frozenset(
        name
        for index, name in enumerate(E3AP_CAPABILITIES)
        if index < nof_bits and octets[index // 8] & (0x80 >> (index % 8))
    )


def _candidate_directories(explicit: str | os.PathLike[str] | None) -> Iterable[Path]:
    if explicit:
        yield Path(explicit)
    env = os.environ.get("OCUDU_E3_SCHEMA_DIR")
    if env:
        yield Path(env)
    legacy = os.environ.get("OCUDU_DAPP_E3_SCHEMA")
    if legacy:
        yield Path(legacy).parent
    here = Path(__file__).resolve()
    # Source tree: <repo>/python/ocudu_e3/schema.py -> <repo>/schemas/e3
    yield here.parents[2] / "schemas" / "e3"
    # Installed tree: <prefix>/share/ocudu/dapp/python/ocudu_e3 -> <prefix>/share/ocudu/dapp/schema
    yield here.parents[2] / "schema"
    yield Path(sys.prefix) / "share" / "ocudu" / "dapp" / "schema"
    yield Path("/usr/local/share/ocudu/dapp/schema")
    yield Path("/usr/share/ocudu/dapp/schema")
    # pip wheel: synced copies shipped inside the package (see schema/README.md).
    # Deliberately last so a source checkout's schemas/e3 wins over the copies.
    yield here.parent / "schema"


def locate_schemas(explicit_dir: str | os.PathLike[str] | None = None) -> list[Path]:
    """Return the E3 ASN.1 module paths, searching the usual locations.

    The search order is: the explicit directory, ``OCUDU_E3_SCHEMA_DIR``, the
    directory of ``OCUDU_DAPP_E3_SCHEMA``, the source tree relative to this
    package, and the installed ``share/ocudu/dapp/schema`` prefixes.
    """
    for directory in _candidate_directories(explicit_dir):
        paths = [directory / name for name in ALL_SCHEMAS]
        if all(path.is_file() for path in paths):
            return paths
    raise FileNotFoundError(
        "cannot locate the OCUDU E3 ASN.1 modules; set OCUDU_E3_SCHEMA_DIR to the schemas/e3 directory"
    )


class E3Codec:
    """Thin wrapper over an ``asn1tools`` APER compilation of the E3 modules."""

    def __init__(self, paths: Sequence[Path]):
        try:
            import asn1tools
        except ImportError as error:  # pragma: no cover - environment dependent
            raise RuntimeError("the OCUDU E3 client requires the asn1tools package") from error
        self.paths = [Path(path) for path in paths]
        # Names, versions and text are bounded OCTET STRINGs in the shared grammar, so asn1tools and
        # asn1c (the agent, libe3) agree on every type; text crosses this API as UTF-8 bytes.
        self._codec = asn1tools.compile_files([str(path) for path in self.paths], "per")

    def encode(self, type_name: str, value) -> bytes:
        return self._codec.encode(type_name, value)

    def decode(self, type_name: str, data: bytes):
        return self._codec.decode(type_name, data)

    # E3AP envelope helpers -------------------------------------------------

    def encode_pdu(self, pdu_id: int, message_name: str, body: dict, timestamp_ns: int | None = None) -> bytes:
        """Encode one E3-PDU; ``timestamp_ns`` fills the optional envelope timestamp."""
        pdu = {"id": pdu_id, "msg": (message_name, body)}
        if timestamp_ns is not None:
            pdu["timestamp"] = int(timestamp_ns)
        return self.encode("E3-PDU", pdu)

    def decode_pdu(self, data: bytes) -> tuple[int, str, dict]:
        pdu_id, _timestamp, name, body = self.decode_pdu_with_timestamp(data)
        return pdu_id, name, body

    def decode_pdu_with_timestamp(self, data: bytes) -> tuple[int, int | None, str, dict]:
        """Decode one E3-PDU returning (id, timestamp_ns or None, message name, body)."""
        decoded = self.decode("E3-PDU", data)
        name, body = decoded["msg"]
        timestamp = decoded.get("timestamp")
        return int(decoded["id"]), (int(timestamp) if timestamp is not None else None), name, body


def load_codec(schema_dir: str | os.PathLike[str] | None = None) -> E3Codec:
    """Locate and compile the E3 schemas."""
    return E3Codec(locate_schemas(schema_dir))


def u64(value: int) -> bytes:
    """Fixed-width network-order unsigned integer used by the schemas."""
    return int(value).to_bytes(8, "big", signed=False)


def read_u64(value: bytes) -> int:
    return int.from_bytes(value, "big", signed=False)


def read_i64(value: bytes) -> int:
    return int.from_bytes(value, "big", signed=True)
