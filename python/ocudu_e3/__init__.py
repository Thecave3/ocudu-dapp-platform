# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-License-Identifier: BSD-3-Clause-Clear
"""Python client for the OCUDU E3 interface.

The package speaks E3AP on the shared grammar (libe3's E3AP 1.0.0 root plus the additions libe3
and OCUDU both declare, ASN.1 APER over SCTP) to the embedded OCUDU E3 agent: setup with
capability negotiation, telemetry subscriptions (granted interval, in-place modification,
fragmented or by-reference indications), the dApp management service model carried as control
actions, and reconnect under a stable ``dAppInstance``. It also decodes the
packed telemetry metadata used by the pull-based ``dataPoll`` path so the same
records are available to clients of the local management socket.

Only the Python standard library and ``asn1tools`` are required; ``numpy`` is
optional and used to expose complex sample vectors as arrays.
"""

from .data_channel import DataChannelClient, DataChannelError
from .e3ap import (
    ControlResult,
    E3Client,
    E3Error,
    E3ProtocolError,
    E3ReleasedError,
    E3Subscription,
    E3TransportError,
    RanFunction,
    ReconnectEvent,
    ReconnectPolicy,
    SetupResult,
    SubscriptionConfig,
    TelemetryStream,
    XAppControlAction,
)
from .radio_time import RadioTime, TimeAlignment
from .shared_region import ReadCounters
from .ran_events import RanEvent, RanEventsIndication, Snssai
from .rc import PolicyMember, PolicyRatioGroup, SliceQuotaResult
from .schema import (
    RAN_EVENTS_IDS,
    RAN_FUNCTION_RAN_EVENTS,
    RAN_FUNCTION_RC,
    E3AP_CAPABILITIES,
    E3AP_DEFAULT_CAPABILITIES,
    E3AP_SUPPORTED_CAPABILITIES,
    RAN_FUNCTION_MANAGEMENT,
    RAN_FUNCTION_TELEMETRY,
    SERVICE_MODEL_MANAGEMENT,
    SERVICE_MODEL_RAN_EVENTS,
    SERVICE_MODEL_RC,
    SERVICE_MODEL_TELEMETRY,
    TELEMETRY_IDS,
    TELEMETRY_NAMES,
    E3Codec,
    load_codec,
    locate_schemas,
)
try:  # Class-C decoding needs the optional ``flatbuffers`` runtime.
    from .classc import SpectrumSnapshot, SrsIsacSnapshot, decode_spectrum, decode_srs_isac
except ImportError:  # pragma: no cover - flatbuffers not installed
    SpectrumSnapshot = SrsIsacSnapshot = None  # type: ignore[assignment]

    def decode_spectrum(*_args, **_kwargs):  # type: ignore[no-redef]
        raise RuntimeError("ocudu_e3.classc requires the 'flatbuffers' package")

    decode_srs_isac = decode_spectrum  # type: ignore[assignment]
from .telemetry import (
    ClassCPortableRecord,
    GnbMetricsJsonRecord,
    PuschCrcRecord,
    PuschDmrsChannelRecord,
    PuschGrantParameters,
    PuschGridRecord,
    PuschSymbolsRecord,
    RadioSlot,
    SrsChannelRecord,
    TelemetryIndication,
    decode_indication,
    decode_store_publication,
)

__all__ = [
    "RadioTime",
    "ReadCounters",
    "TimeAlignment",
    "RanEvent",
    "RanEventsIndication",
    "Snssai",
    "RAN_EVENTS_IDS",
    "RAN_FUNCTION_RAN_EVENTS",
    "RAN_FUNCTION_RC",
    "PolicyMember",
    "PolicyRatioGroup",
    "SliceQuotaResult",
    "SpectrumSnapshot",
    "decode_spectrum",
    "SrsIsacSnapshot",
    "decode_srs_isac",
    "ControlResult",
    "DataChannelClient",
    "DataChannelError",
    "E3Client",
    "E3Error",
    "E3ProtocolError",
    "E3ReleasedError",
    "E3Subscription",
    "E3TransportError",
    "RanFunction",
    "ReconnectEvent",
    "ReconnectPolicy",
    "SetupResult",
    "XAppControlAction",
    "E3AP_CAPABILITIES",
    "E3AP_DEFAULT_CAPABILITIES",
    "E3AP_SUPPORTED_CAPABILITIES",
    "SubscriptionConfig",
    "TelemetryStream",
    "RAN_FUNCTION_MANAGEMENT",
    "RAN_FUNCTION_TELEMETRY",
    "SERVICE_MODEL_MANAGEMENT",
    "SERVICE_MODEL_RAN_EVENTS",
    "SERVICE_MODEL_RC",
    "SERVICE_MODEL_TELEMETRY",
    "TELEMETRY_IDS",
    "TELEMETRY_NAMES",
    "E3Codec",
    "load_codec",
    "locate_schemas",
    "ClassCPortableRecord",
    "GnbMetricsJsonRecord",
    "PuschCrcRecord",
    "PuschDmrsChannelRecord",
    "PuschSymbolsRecord",
    "PuschGrantParameters",
    "PuschGridRecord",
    "RadioSlot",
    "SrsChannelRecord",
    "TelemetryIndication",
    "decode_indication",
    "decode_store_publication",
]

__version__ = "0.4.0"
