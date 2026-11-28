# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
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
    RawIndication,
    E3AP_CAUSES,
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
    XAppControlAnswer,
)
from . import kpm
from . import llc
from .kpm import KpmIndication
from .llc import LlcIndication
from .radio_time import RadioTime, TimeAlignment
from .shared_region import ReadCounters
from .ran_events import RanEvent, RanEventsIndication, Snssai
from .rc import PolicyMember, PolicyRatioGroup, SliceQuotaResult
from . import isac
from .isac import IsacIndication, ProductConfig, TaskResult
from .schema import (
    ISAC_PRODUCT_IDS,
    RAN_EVENTS_IDS,
    RAN_FUNCTION_RAN_EVENTS,
    RAN_FUNCTION_ISAC,
    RAN_FUNCTION_RC,
    E3AP_CAPABILITIES,
    E3AP_DEFAULT_CAPABILITIES,
    E3AP_SUPPORTED_CAPABILITIES,
    RAN_FUNCTION_MANAGEMENT,
    RAN_FUNCTION_TELEMETRY,
    SERVICE_MODEL_MANAGEMENT,
    SERVICE_MODEL_RAN_EVENTS,
    SERVICE_MODEL_ISAC,
    SERVICE_MODEL_RC,
    SERVICE_MODEL_TELEMETRY,
    TELEMETRY_IDS,
    TELEMETRY_NAMES,
    E3Codec,
    load_codec,
    locate_schemas,
)
from .telemetry import (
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
    "RAN_FUNCTION_ISAC",
    "RawIndication",
    "RAN_FUNCTION_RC",
    "ISAC_PRODUCT_IDS",
    "isac",
    "IsacIndication",
    "ProductConfig",
    "TaskResult",
    "PolicyMember",
    "PolicyRatioGroup",
    "SliceQuotaResult",
    "ControlResult",
    "E3AP_CAUSES",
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
    "XAppControlAnswer",
    "E3AP_CAPABILITIES",
    "E3AP_DEFAULT_CAPABILITIES",
    "E3AP_SUPPORTED_CAPABILITIES",
    "SubscriptionConfig",
    "TelemetryStream",
    "RAN_FUNCTION_MANAGEMENT",
    "RAN_FUNCTION_TELEMETRY",
    "SERVICE_MODEL_MANAGEMENT",
    "SERVICE_MODEL_RAN_EVENTS",
    "SERVICE_MODEL_ISAC",
    "SERVICE_MODEL_RC",
    "SERVICE_MODEL_TELEMETRY",
    "TELEMETRY_IDS",
    "TELEMETRY_NAMES",
    "E3Codec",
    "load_codec",
    "locate_schemas",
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

__version__ = "0.5.0"
