# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3AP client on the shared grammar: setup, subscriptions, indications, control, reconnect.

Typical use::

    from ocudu_e3 import E3Client, SubscriptionConfig

    with E3Client("127.0.0.1", 36423, dapp_name="my-dapp") as client:
        setup = client.setup()                       # setup.capabilities: what the RAN granted
        sub = client.subscribe(["pusch.symbols", "pusch.crc"], periodicity_us=20_000,
                               configs=[SubscriptionConfig("pusch.symbols", rnti_filter=[0x4601])])
        print(sub.granted_periodicity_us)            # the interval the RAN applies
        for indication in client.indications(timeout=1.0):
            print(indication.stream, indication.record)

A RAN function is found by the name of its service model, never by its number: the number is the
RAN's choice and two RANs may number the same service model differently::

        events = client.ran_function("E3SM-OCUDU-RAN-EVENTS")      # RanFunction, or E3ProtocolError
        client.subscribe(["fapi.crc"], ran_function=events)

Every E3 PDU is one SCTP message. Indications and control outcomes larger than
one message are reassembled here; callers only ever see complete objects.

There is one wire (``schemas/e3/e3ap-shared-1.0.0.asn1``: libe3's E3AP 1.0.0 root
plus the additions libe3 and OCUDU both declare). The optional features are
negotiated at setup as capabilities; ``capabilities=None`` makes the client a
peer of the root grammar only, which is what an unpatched libe3 dApp is.
"""

from __future__ import annotations

import math
import os
import threading
import time
from collections import deque
from dataclasses import dataclass, field
from typing import Callable, Dict, Iterable, Iterator, List, Optional, Sequence, Tuple, Union

from . import kpm as e3kpm
from . import llc as e3llc
from . import management as mgmt
from . import ran_events
from . import isac
from . import rc as e3rc
from .radio_time import RadioTime, TimeAlignment, TimeTarget, encode_time_target
from .schema import (
    E3AP_DEFAULT_CAPABILITIES,
    E3AP_DEFAULT_PORT,
    E3AP_MAX_FRAGMENT_BYTES,
    E3AP_MAX_PAYLOAD_BYTES,
    E3AP_MAX_PERIODICITY_US,
    E3AP_MAX_SUBSCRIPTION_TIME_S,
    E3AP_SUPPORTED_CAPABILITIES,
    MANAGEMENT_CONTROL_REQUEST,
    RAN_EVENTS_IDS,
    RC_CONTROL_SLICE_PRB_QUOTA,
    ISAC_PRODUCT_IDS,
    SERVICE_MODEL_ISAC,
    SERVICE_MODEL_MANAGEMENT,
    SERVICE_MODEL_RAN_EVENTS,
    SERVICE_MODEL_RC,
    SERVICE_MODEL_TELEMETRY,
    WELL_KNOWN_RAN_FUNCTIONS,
    TELEMETRY_IDS,
    E3Codec,
    decode_capabilities,
    encode_capabilities,
    load_codec,
    read_u64,
)
from .sctp import SctpAssociation, SctpTransportError
from .data_channel import DataChannelBusy, DataChannelClient, DataChannelError
from .shared_region import READ_UNMAPPED, ReadCounters, SharedRegion, SharedRegionReader, TensorDescriptor
from .telemetry import TelemetryIndication, attach_bulk, decode_indication

#: The E3AP version this client states. The RAN accepts any version of major 1 and so does the
#: client: features are chosen by capabilities, never by the version text.
E3AP_PROTOCOL_VERSION = "1.0.0"


class E3Error(Exception):
    """Base class for E3 client failures."""


class E3TransportError(E3Error):
    """The SCTP association failed or was closed."""


class E3ReleasedError(E3TransportError):
    """The RAN sent ``E3-ReleaseMessage`` and closed the association (idle timeout or shutdown)."""


class E3ProtocolError(E3Error):
    """The agent refused a procedure or violated the protocol."""

    def __init__(self, message: str, cause: Optional[str] = None, detail: Optional[str] = None,
                 outcome: Optional[bytes] = None, applied_time: Optional[RadioTime] = None):
        super().__init__(message if not detail else f"{message}: {detail}")
        self.cause = cause
        self.detail = detail
        #: Service-model content of a negative ``E3-ControlResponse`` (reassembled), when the RAN
        #: sent any: what the service model itself says about the failure.
        self.outcome = outcome
        #: With cause ``targetTimeMissed``: the slot the RAN was in when it found the target passed.
        self.applied_time = applied_time
        #: For a refused sensing task of E3SM-ISAC: the :class:`ocudu_e3.isac.TaskResult` that the RAN
        #: sent with the refusal, or ``None`` when it sent none.
        self.task = None


@dataclass
class RawIndication:
    """An indication of a RAN function whose service model this package does not decode: the
    reassembled service-model octets, for the caller's own codec."""

    telemetry_id: Optional[int]
    ran_function_id: Optional[int]
    payload: bytes
    radio_time: Optional[RadioTime] = None
    subscription_id: Optional[int] = None
    indication_sequence: Optional[int] = None
    by_reference: Optional[object] = None
    record: Optional[object] = None

    @property
    def stream(self) -> str:
        return f"function-{self.ran_function_id}"


@dataclass
class TelemetryStream:
    telemetry_id: int
    name: str
    description: str
    interface_id: int
    minimum_interval_us: Optional[int]
    cell_ids: List[int]
    #: Floor no subscriber may request below; ``None`` means full rate is available.
    hard_floor_interval_us: Optional[int] = None


@dataclass
class RanFunction:
    """One RAN function of the setup response.

    ``name``, ``version`` and ``oid`` say what the function is independently of the number this RAN
    gave it. They are additions of the shared grammar: empty / ``None`` from a RAN that states
    none, and always so when the client set up as a root-grammar peer.

    ``service_model`` is what the client takes the function for: the advertised ``name``, or, for
    a function that states no name, the service model OCUDU serves under that number by default
    (10, 11, 15, 17) unless another function of the RAN advertises that name. Empty when neither
    tells. It selects the stream names and the decoders, and is what
    :meth:`E3Client.ran_function` matches.
    """

    ran_function_id: int
    name: str
    version: str
    telemetry_ids: List[int]
    control_ids: List[int]
    streams: List[TelemetryStream] = field(default_factory=list)
    schema_module: Optional[str] = None
    maximum_object_bytes: Optional[int] = None
    maximum_subscriptions: Optional[int] = None
    #: Object identifier of the service model in dotted form, as E2AP's RANfunctionOID.
    oid: Optional[str] = None
    #: Decoded ``ranFunctionData`` of the functions whose service model this client knows beyond
    #: telemetry and management (``E3SM-OCUDU-RAN-EVENTS``: ``RanEvents-RanFunctionData``,
    #: ``E3SM-RC``: ``E3RC-RanFunctionData``).
    data: Optional[dict] = None
    service_model: str = ""


@dataclass
class SetupResult:
    dapp_id: int
    ran_identifier: str
    protocol_version: Optional[str]
    ran_functions: Dict[int, RanFunction]
    maximum_payload_bytes: int
    maximum_fragment_bytes: int
    #: The capabilities the RAN granted (a subset of what was requested). ``None`` when the RAN
    #: answered without the field: the connection then uses the root grammar only.
    capabilities: Optional[frozenset] = None
    #: Changes when the RAN restarts; ``None`` from a RAN that states none.
    ran_instance: Optional[bytes] = None
    #: The ``dAppInstance`` this client presented, or ``None`` when it sent none.
    dapp_instance: Optional[bytes] = None

    def granted(self, capability: str) -> bool:
        """True when the named capability is in use on this connection."""
        return self.capabilities is not None and capability in self.capabilities

    def ran_function(self, service_model: str, version: Optional[str] = None) -> Optional[RanFunction]:
        """The RAN function that serves the named service model (``"E3SM-OCUDU-RAN-EVENTS"``), or
        ``None`` when this RAN serves none. ``version`` narrows the match to that version or its
        minor versions (``"1"`` matches ``"1.0.0"``). The number of the function is
        ``ran_function_id`` of the result; it is this RAN's and need not be another's."""
        for function in self.ran_functions.values():
            if function.service_model != service_model:
                continue
            if version is None or function.version == version or function.version.startswith(version + "."):
                return function
        return None

    @property
    def telemetry(self) -> Optional[RanFunction]:
        return self.ran_function(SERVICE_MODEL_TELEMETRY)

    @property
    def management(self) -> Optional[RanFunction]:
        return self.ran_function(SERVICE_MODEL_MANAGEMENT)


@dataclass
class SubscriptionConfig:
    """Per-telemetry filter, sampling, rate, and drop policy (``Telemetry-SubscriptionConfig``).

    This is service-model content (``OCUDU-TELEMETRY-SM``), carried opaquely in
    ``subscriptionData``; its units are the service model's and did not change with the E3AP
    grammar. ``minimum_interval_ms`` is the capture interval requested from the producer, in
    **milliseconds**: ``None`` keeps the stream's advertised default floor (or the subscription's
    ``periodicity_us`` when one was given), a value lowers or raises this subscription's rate, and
    ``0`` asks for every event (full rate). The producer honours the fastest active request down
    to the advertised hard floor; other subscribers on the same stream keep their own rate because
    the carrier thins per subscription. What the RAN applies comes back in
    :attr:`E3Subscription.granted_periodicity_us`.
    """

    telemetry: Union[int, str]
    cell_id: Optional[int] = None
    sample_every_n: int = 1
    drop_policy: str = "coalesceLatest"  # dropNewest | dropOldest | coalesceLatest
    minimum_interval_ms: Optional[int] = None
    rnti_filter: Sequence[int] = ()

    def to_asn(self) -> dict:
        body = {"telemetryId": _telemetry_id(self.telemetry)}
        if self.cell_id is not None:
            body["cellId"] = int(self.cell_id)
        if self.sample_every_n != 1:
            body["sampleEveryN"] = int(self.sample_every_n)
        if self.drop_policy != "coalesceLatest":
            body["dropPolicy"] = self.drop_policy
        if self.minimum_interval_ms is not None:
            body["minimumIntervalMs"] = int(self.minimum_interval_ms)
        if self.rnti_filter:
            body["rntiFilter"] = [int(r) for r in self.rnti_filter]
        return body


@dataclass
class _SubscriptionParameters:
    """What a subscription asks for now: the request, with every later modification applied.

    It is what the client sends again after a reconnect, and the tuple the RAN compares when it
    decides whether a request repeats a subscription the dApp already holds.
    """

    ran_function_id: int
    telemetry_ids: List[int]
    control_ids: List[int]
    subscription_data: Optional[bytes] = None
    periodicity_us: Optional[int] = None
    by_reference: bool = False
    minimum_by_reference_bytes: Optional[int] = None
    time_alignment: Optional[TimeAlignment] = None
    #: Service model the caller named, when it named one: a reconnect finds the function again by
    #: it, since a RAN that restarted may number its functions differently. Not sent.
    service_model: Optional[str] = None

    def to_asn(self, dapp_id: int, subscription_time_s: Optional[int]) -> dict:
        body = {
            "dAppIdentifier": dapp_id,
            "ranFunctionIdentifier": self.ran_function_id,
            "telemetryIdentifierList": list(self.telemetry_ids),
            "controlIdentifierList": list(self.control_ids),
        }
        if subscription_time_s is not None:
            body["subscriptionTime"] = subscription_time_s
        if self.periodicity_us is not None:
            body["periodicity"] = self.periodicity_us
        if self.subscription_data is not None:
            body["subscriptionData"] = self.subscription_data
        if self.by_reference:
            body["deliveryMode"] = "byReference"
            if self.minimum_by_reference_bytes is not None:
                body["minimumByReferenceBytes"] = self.minimum_by_reference_bytes
        if self.time_alignment is not None:
            body["timeAlignment"] = self.time_alignment.to_asn()
        return body


@dataclass
class E3Subscription:
    """A live subscription. The client keeps the object current: after a modification or a
    reconnect the same object carries the new identifier, interval and shared region."""

    subscription_id: int
    ran_function_id: int
    telemetry_ids: List[int]
    control_ids: List[int] = field(default_factory=list)
    #: The interval between indications the RAN applies, in microseconds, after its floors: the
    #: largest over the subscription's streams. It differs from the request when a floor is
    #: higher. ``None`` for a subscription without telemetry and from a RAN that states none.
    granted_periodicity_us: Optional[int] = None
    # Present when the agent granted by-reference delivery.
    shared_region: Optional[SharedRegion] = None
    region_reader: Optional[SharedRegionReader] = None
    _parameters: Optional[_SubscriptionParameters] = field(default=None, repr=False, compare=False)
    # time.monotonic() at which a finite subscriptionTime runs out at the RAN.
    _expires_at: Optional[float] = field(default=None, repr=False, compare=False)


@dataclass(frozen=True)
class ReconnectPolicy:
    """When an :class:`E3Client` restores a lost session by itself.

    The first attempt is made ``initial_delay_s`` after the loss, and each failed attempt
    multiplies the wait by ``multiplier`` up to ``maximum_delay_s``: 1, 2, 4, 8, 16, 30, 30, ...
    seconds by default. ``maximum_attempts`` bounds the attempts after one loss (``None``: keep
    trying); when it is exhausted the client raises :class:`E3TransportError` and stays down.
    """

    initial_delay_s: float = 1.0
    maximum_delay_s: float = 30.0
    multiplier: float = 2.0
    maximum_attempts: Optional[int] = None

    def __post_init__(self):
        if self.initial_delay_s < 0 or self.maximum_delay_s < self.initial_delay_s or self.multiplier < 1:
            raise ValueError("reconnect delays must satisfy 0 <= initial <= maximum, and multiplier >= 1")
        if self.maximum_attempts is not None and self.maximum_attempts < 1:
            raise ValueError("maximum_attempts must be at least 1 (or None)")

    def delay_s(self, failed_attempts: int) -> float:
        """The wait before the next attempt after this many failed ones."""
        return min(self.maximum_delay_s, self.initial_delay_s * self.multiplier ** min(failed_attempts, 64))


@dataclass
class ReconnectEvent:
    """What a reconnect changed. Handed to ``E3Client.on_reconnect`` and kept in ``last_reconnect``.

    The RAN restores a dApp's identifier and, for requests equal to those it held, its
    subscription identifiers when the same ``dAppInstance`` returns within the RAN's restore grace
    (10 s by default). After a RAN restart, a longer outage or a release they are new, and a
    caller that stored identifiers elsewhere must replace them from this event.
    """

    #: Why the session was lost (the transport error, or "released by the RAN").
    reason: str
    #: Attempts this reconnect took, the successful one included.
    attempts: int
    previous_dapp_id: Optional[int]
    dapp_id: int
    #: True when ``ranInstance`` changed (the RAN restarted), False when it is the same, ``None``
    #: when the RAN states none.
    ran_restarted: Optional[bool]
    #: Old subscription identifier -> new one, for every subscription that was restored.
    subscriptions: Dict[int, int] = field(default_factory=dict)
    #: Old identifier -> the refusal, for subscriptions the RAN no longer accepts.
    failed: Dict[int, E3ProtocolError] = field(default_factory=dict)
    #: Old identifiers of subscriptions whose ``subscription_time_s`` ran out during the outage.
    expired: List[int] = field(default_factory=list)

    @property
    def dapp_id_changed(self) -> bool:
        return self.previous_dapp_id != self.dapp_id

    @property
    def changed_subscriptions(self) -> Dict[int, int]:
        """The restored subscriptions whose identifier is not the one they had."""
        return {old: new for old, new in self.subscriptions.items() if old != new}

    @property
    def identifiers_changed(self) -> bool:
        """True when any identifier the caller may hold is no longer valid."""
        return self.dapp_id_changed or bool(self.changed_subscriptions) or bool(self.failed) or bool(self.expired)


@dataclass
class ControlResult:
    """The RAN's ``E3-ControlResponse`` to one control."""

    request_id: int
    ran_function_id: int
    control_id: int
    positive: bool
    #: Service-model content of a positive response (reassembled), when the RAN sent any.
    outcome: Optional[bytes] = None
    cause: Optional[str] = None
    detail: str = ""
    #: The slot at which the control took effect (``radioTime`` capability, slot-targeted controls).
    applied_time: Optional[RadioTime] = None


@dataclass
class XAppControlAction:
    """An ``E3-XAppControlAction`` relayed by the RAN (E2SM-DAPP path)."""

    ran_function_id: int
    data: bytes
    #: Correlates the E2-E3 procedure; echo it on a control re-issued for this action.
    sequence_id: int
    #: True when the RAN wants an ``E3-ControlResponse``; the client sends it from the handler's result.
    request_ack: bool = False


#: Causes of the grammar (``E3-Cause``) that a negative answer may state.
E3AP_CAUSES = frozenset({
    "unspecified", "protocolError", "setupRequired", "setupAlreadyComplete", "unsupportedProtocolVersion",
    "unsupportedRanFunction", "unsupportedIdentifier", "invalidRequest", "notFound", "duplicate", "resourceExhausted",
    "authorizationRejected", "payloadTooLarge", "transportOverrun", "shuttingDown", "targetTimeMissed",
})


@dataclass
class XAppControlAnswer:
    """What the dApp answers to an xApp control: the content of its ``E3-ControlResponse``.

    An ``on_xapp_control`` handler returns one to say more than "done": a positive answer with
    the service model's outcome, or a refusal with a cause of the grammar, a text and, when the
    service model has something to say about the failure, an outcome as well::

        def handler(action):
            if not model_loaded:
                return XAppControlAnswer.refuse("resourceExhausted", "model not loaded")
            return XAppControlAnswer.accept(apply(action.data))

    The RAN is sent the answer only when the control asked for one (``action.request_ack``).
    """

    positive: bool = True
    #: Service-model content (``controlOutcome``); sent in fragments when it exceeds one message.
    outcome: Optional[bytes] = None
    #: Cause of a refusal, one of :data:`E3AP_CAUSES`; ``None`` on a refusal reads ``unspecified``.
    cause: Optional[str] = None
    #: Text of a refusal, cut to the 512 octets the grammar carries.
    detail: str = ""

    def __post_init__(self):
        if self.positive and (self.cause is not None or self.detail):
            raise ValueError("a positive answer states no cause and no detail")
        if self.cause is not None and self.cause not in E3AP_CAUSES:
            raise ValueError(f"unknown E3 cause {self.cause!r}; known: {sorted(E3AP_CAUSES)}")
        if self.outcome is not None and not isinstance(self.outcome, (bytes, bytearray, memoryview)):
            raise TypeError("the outcome of an xApp control is bytes")

    @classmethod
    def accept(cls, outcome: Optional[bytes] = None) -> "XAppControlAnswer":
        """The control was applied; ``outcome`` is what the service model reports about it."""
        return cls(True, outcome)

    @classmethod
    def refuse(cls, cause: str = "unspecified", detail: str = "", outcome: Optional[bytes] = None) -> "XAppControlAnswer":
        """The control was not applied, for the given cause."""
        return cls(False, outcome, cause, detail)


def _text(value) -> str:
    """Bounded UTF-8 fields travel as OCTET STRING; decode them for callers."""
    if value is None:
        return ""
    if isinstance(value, (bytes, bytearray)):
        return bytes(value).decode("utf-8", "replace")
    return str(value)


def _telemetry_id(value: Union[int, str], service_model: str = SERVICE_MODEL_TELEMETRY) -> int:
    """The telemetry identifier of a stream name of the given service model."""
    if isinstance(value, int):
        return value
    names = (
        RAN_EVENTS_IDS if service_model == SERVICE_MODEL_RAN_EVENTS
        else ISAC_PRODUCT_IDS if service_model == SERVICE_MODEL_ISAC
        else TELEMETRY_IDS
    )
    try:
        return names[value]
    except KeyError as error:
        raise ValueError(f"unknown telemetry stream {value!r}; known: {sorted(names)}") from error


def _bounded(name: str, value: Optional[int], maximum: int) -> Optional[int]:
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= maximum:
        raise ValueError(f"{name} must be an integer in 0..{maximum}")
    return value


class _FragmentAssembly:
    """Reassembles fragments keyed by (subscription, telemetry, sequence) or by PDU id."""

    def __init__(self, maximum_bytes: int):
        self.maximum_bytes = maximum_bytes
        self._partial: Dict[Tuple, Tuple[bytearray, int, int]] = {}

    def add(self, key: Tuple, fragment: bytes, index: int, count: int, total: Optional[int]) -> Optional[bytes]:
        if count <= 1 and index == 0:
            if total is not None and total != len(fragment):
                raise E3ProtocolError("single-fragment payload length mismatch")
            return bytes(fragment)
        if index == 0:
            if total is None or total > self.maximum_bytes:
                raise E3ProtocolError("fragmented payload misses a valid payloadBytes")
            self._partial[key] = (bytearray(), 0, count)
        state = self._partial.get(key)
        if state is None:
            raise E3ProtocolError("fragment arrived without its first fragment")
        buffer, expected_index, expected_count = state
        if index != expected_index or count != expected_count:
            del self._partial[key]
            raise E3ProtocolError("fragments arrived out of order")
        buffer.extend(fragment)
        if len(buffer) > self.maximum_bytes:
            del self._partial[key]
            raise E3ProtocolError("reassembled payload exceeds the bound")
        if index + 1 == count:
            del self._partial[key]
            if total is not None and len(buffer) != total:
                raise E3ProtocolError("reassembled payload length mismatch")
            return bytes(buffer)
        self._partial[key] = (buffer, index + 1, count)
        return None


class _DeferredIndication:
    """A complete indication whose service-model record is not decoded yet."""

    __slots__ = ("_client", "_body", "_payload", "_sequence", "_subscription_id")

    def __init__(self, client: "E3Client", body: dict, payload: bytes, sequence: Optional[int], subscription_id: Optional[int]):
        self._client = client
        self._body = body
        self._payload = payload
        self._sequence = sequence
        self._subscription_id = subscription_id

    def decode(self) -> "TelemetryIndication":
        return self._client._decode_indication(self._body, self._payload, self._sequence, self._subscription_id)


class E3Client:
    """Synchronous E3AP client bound to one SCTP association at a time.

    The client is safe to drive from one thread. :meth:`indications` yields
    telemetry while control procedures issued from the same thread interleave
    transparently because every PDU is matched by type and id.

    **Capabilities.** ``capabilities`` is the set of optional features of the shared grammar the
    client asks for (default: ``fragmentation``, ``byReference`` with ``dataChannel``, and ``subscriptionModification``,
    everything this client implements). What the RAN granted is in ``setup_result.capabilities``
    and a feature is used only when it was granted. ``capabilities=None`` sends neither the set
    nor a ``dAppInstance``: the client is then a peer of the root grammar, as an unpatched libe3
    dApp is, and the RAN sends it nothing beyond what libe3's own grammar has.

    **Identity.** ``dapp_instance`` (16 octets) is what tells the RAN that a dApp which sets up
    again is the one it knew. It is generated once per client object unless given; give one (for
    instance from a file) when the identity must survive a restart of the dApp process.

    **Reconnect.** Off by default: a one-shot tool should fail at once and say why. A
    long-running subscriber passes ``reconnect=True`` (or a :class:`ReconnectPolicy`); the client
    then answers a lost association or an ``E3-ReleaseMessage`` from the RAN by connecting again
    with exponential backoff (1 s doubling to 30 s), running setup with the same ``dAppInstance``
    and subscribing again from the subscriptions it remembers, each with its current parameters.
    This happens inside :meth:`next_indication` / :meth:`indications`, which keep honouring their
    timeout while the RAN is away, and at the start of any other procedure (bounded by
    ``timeout``). A procedure that was in flight when the association failed is not repeated: it
    raises :class:`E3TransportError`, because the client cannot know whether the RAN acted on it.
    ``on_reconnect`` receives a :class:`ReconnectEvent` saying which identifiers changed, and the
    :class:`E3Subscription` objects are updated in place. The first connection is always the
    caller's: the constructor raises when it fails.
    """

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = E3AP_DEFAULT_PORT,
        *,
        dapp_name: str = "ocudu-e3-python",
        dapp_version: str = "0.5.0",
        vendor: str = "OCUDU",
        codec: Optional[E3Codec] = None,
        schema_dir=None,
        timeout: float = 3.0,
        capabilities: Optional[Iterable[str]] = E3AP_DEFAULT_CAPABILITIES,
        dapp_instance: Optional[bytes] = None,
        reconnect: Union[None, bool, ReconnectPolicy] = None,
    ):
        if capabilities is not None:
            capabilities = frozenset(capabilities)
            unsupported = capabilities - E3AP_SUPPORTED_CAPABILITIES
            if unsupported:
                # A capability states what the dApp implements; never ask for what this client does not.
                raise ValueError(
                    f"this client does not implement {sorted(unsupported)}; it supports {sorted(E3AP_SUPPORTED_CAPABILITIES)}"
                )
        if dapp_instance is not None and len(dapp_instance) != 16:
            raise ValueError("dapp_instance must be 16 octets")
        self.codec = codec or load_codec(schema_dir)
        self.dapp_name = dapp_name
        self.dapp_version = dapp_version
        self.vendor = vendor
        self.timeout = timeout
        self.host = host
        self.port = port
        #: What setup asks for; ``None``: act as a root-grammar peer.
        self.capabilities: Optional[frozenset] = capabilities
        #: The identity presented at every setup of this client; ``None`` only for a root-grammar
        #: peer that was given none.
        self.dapp_instance: Optional[bytes] = (
            bytes(dapp_instance) if dapp_instance is not None else (os.urandom(16) if capabilities is not None else None)
        )
        if reconnect is True:
            reconnect = ReconnectPolicy()
        self.reconnect_policy: Optional[ReconnectPolicy] = reconnect or None
        try:
            self._association = SctpAssociation(host, port, timeout=timeout)
        except SctpTransportError as error:
            raise E3TransportError(str(error)) from error
        self._next_id = 1
        self._lock = threading.Lock()
        self.setup_result: Optional[SetupResult] = None
        self.dapp_id: Optional[int] = None
        self._data_channel: Optional[DataChannelClient] = None
        #: Why the data channel of the last setup could not be connected, if it could not.
        self.data_channel_error: Optional[str] = None
        # Management responses and telemetry share one association. Bound the
        # indications accumulated while a control request is in flight so a
        # stalled peer cannot grow client memory without limit.
        self._pending_indications = deque(maxlen=64)
        self.pending_indication_drops = 0
        self._indication_assembly = _FragmentAssembly(E3AP_MAX_PAYLOAD_BYTES)
        self._control_assembly = _FragmentAssembly(E3AP_MAX_PAYLOAD_BYTES)
        # Largest payload of one message, and whether a larger one may travel in fragments.
        self._fragment_bytes = E3AP_MAX_FRAGMENT_BYTES
        self._fragmentation = False
        #: Live subscriptions by identifier; also what a reconnect subscribes to again.
        self.subscriptions: Dict[int, E3Subscription] = {}
        # Called with (pdu id, body) for an E3-MessageAck. The RAN sends one only to refuse a
        # message that has no response of its own (a report before setup or with a wrong dApp id).
        self.on_ack: Optional[Callable[[int, dict], None]] = None
        # Called with an XAppControlAction relayed by the agent (E2SM-DAPP path). What it returns
        # is the dApp's answer: None (done), bytes (done, with that controlOutcome) or an
        # XAppControlAnswer (positive or negative, with outcome, cause and detail). When the
        # action asks for an answer the client sends it as the E3-ControlResponse. A handler that
        # raises has refused the control: the answer is negative (cause and outcome of an
        # E3ProtocolError, else "unspecified", with the text of the exception), the exception does
        # not leave next_indication(), and it is kept in xapp_control_errors and handed to
        # on_xapp_control_error with its action.
        self.on_xapp_control: Optional[
            Callable[[XAppControlAction], Union[None, bytes, XAppControlAnswer]]
        ] = None
        self.on_xapp_control_error: Optional[Callable[[XAppControlAction, Exception], None]] = None
        #: The last (action, exception) pairs of handlers that raised or answered with something
        #: that could not be sent.
        self.xapp_control_errors: deque = deque(maxlen=64)
        # Called with a ControlResult the RAN sent for a control nobody is waiting on: the refusal
        # of a control that did not ask for an answer. The last ones are kept in control_refusals.
        self.on_control_response: Optional[Callable[[ControlResult], None]] = None
        self.control_refusals: deque = deque(maxlen=64)
        # Called with the reason when the session is lost, and with a ReconnectEvent once restored.
        self.on_disconnect: Optional[Callable[[str], None]] = None
        self.on_reconnect: Optional[Callable[[ReconnectEvent], None]] = None
        self.last_reconnect: Optional[ReconnectEvent] = None
        self.reconnects = 0
        #: True from an E3-ReleaseMessage sent by the RAN until the next setup.
        self.released_by_ran = False
        # Stamp every outbound E3-PDU with the realtime clock (the envelope's root field).
        self.stamp_timestamps = True
        # Last E3-SequenceID this client assigned to a report.
        self._next_sequence = 0
        # Realtime timestamp of the last PDU received from the agent, when present.
        self.last_agent_timestamp_ns: Optional[int] = None
        #: By-reference indications that this client could not read from their row and dropped: the row
        #: held a later object already (the client was too late), it changed during the copy, or its
        #: region was not mapped. The RAN does not count them; :attr:`by_reference_reads` says which kind.
        self.torn_reads = 0
        #: Counts of the by-reference reads of the session, all subscriptions together.
        self.by_reference_reads = ReadCounters()
        #: The same per subscription identifier. An entry stays after its subscription ends.
        self.by_reference_reads_of: Dict[int, ReadCounters] = {}
        # Session loss: the reason while the session is down, None while it is up.
        self._lost: Optional[str] = None
        self._closed = False
        self._restoring = False
        self._failed_attempts = 0
        self._next_attempt_at = 0.0
        self._gave_up: Optional[str] = None
        self._previous_dapp_id: Optional[int] = None
        self._previous_ran_instance: Optional[bytes] = None
        self._sleep = time.sleep

    # ------------------------------------------------------------------
    def close(self) -> None:
        """Close the association and forget the session. A closed client does not reconnect."""
        self._closed = True
        self._association.close()
        self._close_region_readers()
        self.subscriptions.clear()
        self.dapp_id = None
        self.setup_result = None

    def fileno_data_channel(self) -> int:
        """Descriptor of the data channel socket, or -1; for callers that multiplex with ``select``."""
        return self._data_channel.fileno() if self._data_channel is not None else -1

    def __enter__(self) -> "E3Client":
        return self

    def __exit__(self, *_exc) -> None:
        self.close()

    @property
    def connected(self) -> bool:
        """True while the association is up. With reconnect enabled it turns false during an
        outage and true again once the session is restored; see :attr:`active`."""
        return self._lost is None and self._association.connected

    @property
    def active(self) -> bool:
        """True while the client is connected or will reconnect by itself."""
        if self._closed or self._gave_up is not None:
            return False
        return self.connected or (self._lost is not None and self.reconnect_policy is not None)

    def _close_region_readers(self) -> None:
        """The session is over: the data channel and every mapping received on it go with it."""
        for subscription in self.subscriptions.values():
            subscription.region_reader = None
        if self._data_channel is not None:
            self._data_channel.close()
            self._data_channel = None

    def _connect_data_channel(self, body: dict) -> None:
        """Collect the data channel that a setup response states. A channel that cannot be
        reached (the RAN is on another host, or its socket is not visible in this container) is
        not an error of the setup: delivery by reference is then unavailable, and says why."""
        self._data_channel = None
        self.data_channel_error = None
        channel = body.get("dataChannel")
        if channel is None:
            return
        client = DataChannelClient()
        for attempt in range(4):
            try:
                client.connect(_text(channel["path"]), bytes(channel["token"]), body["dAppIdentifier"], self.timeout)
            except DataChannelBusy as error:
                # Many dApps started at once. The token is still good.
                self.data_channel_error = str(error)
                self._sleep(0.05 * (attempt + 1))
                continue
            except DataChannelError as error:
                self.data_channel_error = str(error)
                return
            self.data_channel_error = None
            self._data_channel = client
            return

    def _region_reader(self, name: str, wait: bool = False) -> Optional[SharedRegionReader]:
        """The mapping of a region the RAN sent on the data channel."""
        channel = self._data_channel
        if channel is None:
            return None
        reader = channel.region(name, self.timeout if wait else 0.0)
        if reader is None and not channel.connected and channel.resume_token is not None:
            # The channel was lost while the association stayed up: its regions are sent again.
            try:
                channel.resume(self.timeout)
            except DataChannelError as error:
                self.data_channel_error = str(error)
                return None
            reader = channel.region(name, self.timeout if wait else 0.0)
        return reader

    def _take_id(self) -> int:
        with self._lock:
            value = self._next_id
            self._next_id = 1 if value == 0xFFFFFFFF else value + 1
            return value

    # ------------------------------------------------------------------
    # Session loss and reconnect
    # ------------------------------------------------------------------
    def _lose(self, reason: str, released: bool = False) -> None:
        """The association is gone: close it and, with a policy, schedule the first attempt."""
        self._association.close()
        if self._restoring or self._closed or self._lost is not None:
            return
        self._lost = reason
        self.released_by_ran = released
        self._previous_dapp_id = self.dapp_id
        self._previous_ran_instance = self.setup_result.ran_instance if self.setup_result is not None else None
        self.dapp_id = None
        # Regions and half-received payloads belong to the association that is gone.
        self._close_region_readers()
        self._indication_assembly = _FragmentAssembly(E3AP_MAX_PAYLOAD_BYTES)
        self._control_assembly = _FragmentAssembly(E3AP_MAX_PAYLOAD_BYTES)
        self._failed_attempts = 0
        if self.reconnect_policy is not None:
            self._next_attempt_at = time.monotonic() + self.reconnect_policy.delay_s(0)
        if self.on_disconnect is not None:
            self.on_disconnect(reason)

    def reconnect(self) -> ReconnectEvent:
        """Make one attempt, now, to restore the session: connect, set up with the same
        ``dAppInstance``, subscribe again from the remembered subscriptions.

        This is what the reconnect policy runs after each backoff; a caller with its own retry
        loop may call it directly. On failure the client stays disconnected, keeps its remembered
        subscriptions and raises :class:`E3TransportError` or :class:`E3ProtocolError`.
        """
        if self._closed:
            raise E3TransportError("the client is closed")
        if self._lost is None:
            self._lose("reconnect requested by the caller")
        reason = self._lost or "reconnect requested by the caller"
        self._restoring = True
        try:
            try:
                self._association = SctpAssociation(self.host, self.port, timeout=self.timeout)
            except SctpTransportError as error:
                raise E3TransportError(str(error)) from error
            self._lost = None
            self._setup_once()
            restored: List[Tuple[int, E3Subscription, dict]] = []
            failed: Dict[int, E3ProtocolError] = {}
            expired: List[int] = []
            now = time.monotonic()
            for old_id, subscription in self.subscriptions.items():
                remaining = None
                if subscription._expires_at is not None:
                    remaining = math.ceil(subscription._expires_at - now)
                    if remaining <= 0:
                        expired.append(old_id)
                        continue
                try:
                    parameters = subscription._parameters
                    if parameters.service_model is not None:
                        # The RAN that answers now may number the service model differently.
                        parameters.ran_function_id = self.ran_function(parameters.service_model).ran_function_id
                    restored.append((old_id, subscription, self._request_subscription(parameters, remaining)))
                except E3ProtocolError as error:
                    failed[old_id] = error
        except E3Error:
            self._association.close()
            self._lost = reason
            self.dapp_id = None
            raise
        finally:
            self._restoring = False
        subscriptions: Dict[int, E3Subscription] = {}
        mapping: Dict[int, int] = {}
        for old_id, subscription, response in restored:
            try:
                self._apply_subscription_response(subscription, response)
            except E3Error as error:
                failed[old_id] = error if isinstance(error, E3ProtocolError) else E3ProtocolError(str(error))
                continue
            subscriptions[subscription.subscription_id] = subscription
            mapping[old_id] = subscription.subscription_id
        self.subscriptions = subscriptions
        ran_instance = self.setup_result.ran_instance
        event = ReconnectEvent(
            reason=reason,
            attempts=self._failed_attempts + 1,
            previous_dapp_id=self._previous_dapp_id,
            dapp_id=self.dapp_id,
            ran_restarted=None
            if ran_instance is None or self._previous_ran_instance is None
            else ran_instance != self._previous_ran_instance,
            subscriptions=mapping,
            failed=failed,
            expired=expired,
        )
        self._failed_attempts = 0
        self.reconnects += 1
        self.last_reconnect = event
        if self.on_reconnect is not None:
            self.on_reconnect(event)
        return event

    def _restore_until(self, deadline: Optional[float]) -> bool:
        """Run the reconnect policy until the session is back (True) or the deadline passes (False)."""
        policy = self.reconnect_policy
        while self._lost is not None:
            if self._gave_up is not None:
                raise E3TransportError(self._gave_up)
            now = time.monotonic()
            if now < self._next_attempt_at:
                wait = self._next_attempt_at - now
                if deadline is not None:
                    if deadline <= now:
                        return False
                    wait = min(wait, deadline - now)
                self._sleep(wait)
                continue
            try:
                self.reconnect()
            except E3Error as error:
                self._failed_attempts += 1
                if policy.maximum_attempts is not None and self._failed_attempts >= policy.maximum_attempts:
                    self._gave_up = f"gave up reconnecting after {self._failed_attempts} attempts: {error}"
                    raise E3TransportError(self._gave_up) from error
                self._next_attempt_at = time.monotonic() + policy.delay_s(self._failed_attempts)
        return True

    def _require_session(self) -> int:
        """The dApp identifier of a session that is up, restoring it first when the policy allows."""
        if self._closed:
            raise E3TransportError("the client is closed")
        if self._lost is not None:
            if self.reconnect_policy is None:
                raise E3TransportError(f"not connected: {self._lost}")
            if not self._restore_until(time.monotonic() + self.timeout):
                raise E3TransportError(f"not connected ({self._lost}); reconnecting")
        if self.dapp_id is None:
            raise E3ProtocolError("call setup() before other procedures")
        return self.dapp_id

    # ------------------------------------------------------------------
    # PDU transfer
    # ------------------------------------------------------------------
    def _send(self, pdu_id: int, name: str, body: dict) -> None:
        timestamp = time.time_ns() if self.stamp_timestamps else None
        try:
            self._association.send(self.codec.encode_pdu(pdu_id, name, body, timestamp))
        except SctpTransportError as error:
            self._lose(str(error))
            raise E3TransportError(str(error)) from error

    def _receive(self, timeout: Optional[float]) -> Optional[Tuple[int, str, dict]]:
        try:
            message = self._association.receive(timeout)
        except SctpTransportError as error:
            self._lose(str(error))
            raise E3TransportError(str(error)) from error
        if message is None:
            return None
        try:
            pdu_id, timestamp, name, body = self.codec.decode_pdu_with_timestamp(message)
        except Exception as error:  # asn1tools raises its own hierarchy
            raise E3ProtocolError(f"malformed E3-PDU from the agent: {error}") from error
        if timestamp is not None:
            self.last_agent_timestamp_ns = timestamp
        return pdu_id, name, body

    def _send_payload(self, pdu_id: int, name: str, body: dict, payload_field: str, payload: bytes) -> None:
        """Send a message whose opaque payload may need fragments.

        A payload that fits one message is sent whole and carries no fragment field at all, so it
        is the octets a peer without the fragmentation capability writes. A larger one travels in
        ordered fragments under the same E3-PDU id, and only when fragmentation was granted.
        """
        if len(payload) <= self._fragment_bytes:
            self._send(pdu_id, name, {**body, payload_field: payload})
            return
        if not self._fragmentation:
            raise E3ProtocolError(
                f"a {len(payload)}-byte payload needs fragments", "payloadTooLarge", "fragmentation was not granted at setup"
            )
        if len(payload) > self.setup_result.maximum_payload_bytes:
            raise E3ProtocolError(
                f"a {len(payload)}-byte payload exceeds the RAN's bound", "payloadTooLarge",
                f"maximumPayloadBytes is {self.setup_result.maximum_payload_bytes}",
            )
        fragments = [payload[i : i + self._fragment_bytes] for i in range(0, len(payload), self._fragment_bytes)]
        for index, fragment in enumerate(fragments):
            self._send(
                pdu_id,
                name,
                {**body, payload_field: fragment, "fragmentIndex": index, "fragmentCount": len(fragments), "payloadBytes": len(payload)},
            )

    def _xapp_control_error(self, action: XAppControlAction, error: Exception) -> None:
        """A handler failed: remember it and tell the caller, without disturbing the receive loop."""
        self.xapp_control_errors.append((action, error))
        if self.on_xapp_control_error is not None:
            self.on_xapp_control_error(action, error)

    def _xapp_control_answer(self, action: XAppControlAction) -> Tuple[XAppControlAnswer, Optional[Exception]]:
        """Run the handler and turn what it did into the answer, and the error to report if any."""
        if self.on_xapp_control is None:
            return XAppControlAnswer.refuse("unsupportedRanFunction", "the dApp handles no xApp control"), None
        try:
            result = self.on_xapp_control(action)
            if result is None:
                return XAppControlAnswer.accept(), None
            if isinstance(result, XAppControlAnswer):
                return result, None
            if isinstance(result, (bytes, bytearray, memoryview)):
                return XAppControlAnswer.accept(bytes(result)), None
            raise TypeError(f"an xApp control handler returns None, bytes or XAppControlAnswer, not {type(result).__name__}")
        except Exception as error:  # the RAN is owed its answer whatever the handler did
            cause, detail, outcome = "unspecified", str(error), None
            if isinstance(error, E3ProtocolError):
                # Raising E3ProtocolError is the way to refuse with a cause from inside a call chain.
                cause = error.cause if error.cause in E3AP_CAUSES else "unspecified"
                outcome = error.outcome
            return XAppControlAnswer.refuse(cause, detail, outcome), error

    def _dispatch_xapp_control(self, pdu_id: int, body: dict) -> None:
        action = XAppControlAction(
            ran_function_id=int(body["ranFunctionIdentifier"]),
            data=bytes(body["xAppControlData"]),
            sequence_id=int(body["sequenceId"]),
            request_ack=bool(body.get("requestAck", False)),
        )
        answer, failure = self._xapp_control_answer(action)
        if action.request_ack:
            response = {
                "requestId": pdu_id,
                "dAppIdentifier": int(body["dAppIdentifier"]),
                "ranFunctionIdentifier": action.ran_function_id,
                # An xApp control names no control identifier; the response's field is mandatory.
                "controlIdentifier": 1,
                "responseCode": "positive" if answer.positive else "negative",
            }
            if not answer.positive:
                response.update(cause=answer.cause or "unspecified", detail=answer.detail.encode("utf-8")[:512])
            try:
                if answer.outcome:
                    self._send_payload(pdu_id, "controlResponse", response, "controlOutcome", bytes(answer.outcome))
                else:
                    self._send(pdu_id, "controlResponse", response)
            except E3ProtocolError as error:
                # The outcome cannot travel (too large for this connection): the RAN still gets an answer.
                failure = failure or error
                response.update(responseCode="negative", cause=error.cause or "unspecified", detail=str(error).encode("utf-8")[:512])
                self._send(pdu_id, "controlResponse", response)
        if failure is not None:
            self._xapp_control_error(action, failure)

    def _dispatch_indication(self, body: dict) -> None:
        subscription_id = body.get("subscriptionId")
        sequence = read_u64(body["sequence"]) if "sequence" in body else None
        # The indications of each telemetry of a subscription are numbered on their own.
        key = (subscription_id, body.get("telemetryIdentifier"), sequence)
        payload = self._indication_assembly.add(
            key,
            body["protocolData"],
            body.get("fragmentIndex", 0),
            body.get("fragmentCount", 1),
            body.get("payloadBytes"),
        )
        if payload is not None:
            if "byReference" in body:
                # The row of a shared region is overwritten by a later object: its bytes are copied now.
                pending = self._decode_indication(body, payload, sequence, subscription_id)
                if pending is None:
                    return
            else:
                # The service-model record is decoded when the dApp takes the indication. A procedure that
                # waits for its answer reads past the indications that arrive meanwhile, and decoding a
                # batch of records there would delay the answer by milliseconds.
                pending = _DeferredIndication(self, body, payload, sequence, subscription_id)
            if len(self._pending_indications) == self._pending_indications.maxlen:
                self.pending_indication_drops += 1
            self._pending_indications.append(pending)

    def _decode_indication(
        self, body: dict, payload: bytes, sequence: Optional[int], subscription_id: Optional[int]
    ) -> Optional[TelemetryIndication]:
        """Decode the service-model record of a complete indication; ``None`` on a torn by-reference read."""
        # The function of the subscription says how to read the payload. An indication of the root
        # grammar names no subscription: there the function number of the message does.
        subscription = self.subscriptions.get(subscription_id) if subscription_id is not None else None
        function_id = subscription.ran_function_id if subscription is not None else body.get("ranFunctionIdentifier")
        service_model = self._service_model_of(function_id)
        if service_model == SERVICE_MODEL_RAN_EVENTS:
            indication = ran_events.decode_indication(self.codec, payload, body.get("telemetryIdentifier"))
            indication.sequence = sequence
        elif service_model == SERVICE_MODEL_ISAC:
            indication = isac.decode_indication(self.codec, payload)
            indication.indication_sequence = sequence
        elif service_model == e3llc.SERVICE_MODEL_LLC:
            # E3SM-LLC has a codec of its own: the O-RAN module of E2SM-LLC.
            indication = e3llc.decode_indication(payload, body.get("telemetryIdentifier"))
            indication.sequence = sequence
        elif service_model == e3kpm.SERVICE_MODEL_KPM:
            # E3SM-KPM carries the octets of E2SM-KPM, which are decoded when the O-RAN module is at hand.
            indication = e3kpm.decode_indication(payload, body.get("telemetryIdentifier"))
            indication.sequence = sequence
        elif service_model not in (SERVICE_MODEL_TELEMETRY, ""):
            # Another service model, for example a compatibility function: its octets go to the caller.
            indication = RawIndication(body.get("telemetryIdentifier"), function_id, bytes(payload))
            indication.indication_sequence = sequence
        else:
            indication = decode_indication(self.codec, payload)
            indication.indication_sequence = sequence
        indication.subscription_id = subscription_id
        if "radioTime" in body:
            indication.radio_time = RadioTime.from_asn(body["radioTime"])
        if "byReference" in body:
            descriptor = TensorDescriptor.from_asn(body["byReference"])
            indication.by_reference = descriptor
            # The descriptor names its region; the mapping came on the data channel.
            name = getattr(descriptor.location, "region_name", None)
            reader = self._region_reader(name) if name is not None else None
            data, outcome = reader.read_checked(descriptor) if reader is not None else (None, READ_UNMAPPED)
            age_ns = reader.last_read_age_ns if data is not None else 0
            self.by_reference_reads.count(outcome, age_ns)
            if subscription_id is not None:
                self.by_reference_reads_of.setdefault(subscription_id, ReadCounters()).count(outcome, age_ns)
            if data is None:
                # The object is lost to this client and to nobody else: it is counted here, and it
                # shows as a gap in the indication sequence of its stream.
                self.torn_reads += 1
                return None
            if self._service_model_of(function_id) == SERVICE_MODEL_RAN_EVENTS:
                # The row holds the complete indication; the payload was the same without its UE list.
                complete = ran_events.decode_indication(self.codec, data, body.get("telemetryIdentifier"))
                complete.sequence = sequence
                complete.subscription_id = subscription_id
                complete.radio_time = indication.radio_time
                complete.by_reference = descriptor
                return complete
            if isinstance(indication, e3llc.LlcIndication):
                # The row holds the E2SM-LLC indication message; the payload carried the header.
                complete = e3llc.decode_e2sm_indication(indication.header, data)
                complete.telemetry_id = indication.telemetry_id
                complete.sequence = sequence
                complete.subscription_id = subscription_id
                complete.radio_time = indication.radio_time
                complete.by_reference = descriptor
                return complete
            if isinstance(indication, RawIndication):
                indication.record = data
            elif isinstance(indication, isac.IsacIndication):
                indication.attach_bulk(data)
            else:
                attach_bulk(indication.record, data)
        return indication

    def _take_indication(self) -> TelemetryIndication:
        """Remove and return the oldest pending indication, decoding it if that was deferred."""
        pending = self._pending_indications.popleft()
        return pending.decode() if isinstance(pending, _DeferredIndication) else pending

    def _control_result(self, body: dict, outcome: Optional[bytes] = None) -> ControlResult:
        return ControlResult(
            request_id=int(body["requestId"]),
            ran_function_id=int(body["ranFunctionIdentifier"]),
            control_id=int(body["controlIdentifier"]),
            positive=body.get("responseCode") == "positive",
            outcome=outcome,
            cause=body.get("cause"),
            detail=_text(body.get("detail")),
            applied_time=RadioTime.from_asn(body["appliedTime"]) if "appliedTime" in body else None,
        )

    def _dispatch(self, pdu_id: int, name: str, body: dict) -> None:
        """Handle a PDU that no procedure in flight is waiting for."""
        if name == "indicationMessage":
            self._dispatch_indication(body)
        elif name == "xAppControlAction":
            self._dispatch_xapp_control(pdu_id, body)
        elif name == "releaseMessage":
            # The RAN closes the association right after; nothing is owed in return.
            self._lose("released by the RAN", released=True)
            raise E3ReleasedError("released by the RAN")
        elif name == "controlResponse":
            # Nobody waits for it: the refusal of a control that did not ask for an answer (a
            # positive response is sent only on request, to the procedure that then waits for it).
            if body.get("responseCode") != "positive":
                result = self._control_result(body)
                self.control_refusals.append(result)
                if self.on_control_response is not None:
                    self.on_control_response(result)
        elif name == "messageAck":
            if self.on_ack is not None:
                self.on_ack(pdu_id, body)
        # Anything else outside a pending request is ignored (serviceUpdate is never requested).

    def _wait_for(
        self, predicate: Callable[[int, str, dict], bool], timeout: Optional[float], *, required: bool = True
    ) -> Optional[Tuple[int, str, dict]]:
        """Receive PDUs until one satisfies the predicate; everything else is dispatched.

        On timeout: :class:`E3TransportError`, or ``None`` when the PDU is not ``required``.
        """
        deadline = None if timeout is None else time.monotonic() + timeout
        while True:
            remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
            pdu = None if deadline is not None and remaining == 0.0 else self._receive(remaining)
            if pdu is None:
                if required:
                    raise E3TransportError("timed out waiting for the agent")
                return None
            pdu_id, name, body = pdu
            if predicate(pdu_id, name, body):
                return pdu
            self._dispatch(pdu_id, name, body)

    # ------------------------------------------------------------------
    # Procedures
    # ------------------------------------------------------------------
    def setup(self) -> SetupResult:
        """Complete E3 setup (stamped with the envelope timestamp unless ``stamp_timestamps`` is off)."""
        if self._closed:
            raise E3TransportError("the client is closed")
        return self._setup_once()

    def _ran_function(self, entry: dict, advertised: Iterable[str] = ()) -> RanFunction:
        """One entry of the setup response. ``advertised`` are the names the RAN states for its
        functions: a function without a name is taken for the service model of its well-known
        number only when no function of the RAN advertises that service model."""
        function = RanFunction(
            ran_function_id=entry["ranFunctionIdentifier"],
            name=_text(entry.get("ranFunctionName")),
            version=_text(entry.get("ranFunctionVersion")),
            telemetry_ids=list(entry.get("telemetryIdentifierList", [])),
            control_ids=list(entry.get("controlIdentifierList", [])),
            oid=entry.get("ranFunctionOid"),
        )
        function.service_model = function.name
        if not function.name:
            well_known = WELL_KNOWN_RAN_FUNCTIONS.get(function.ran_function_id, "")
            function.service_model = "" if well_known in advertised else well_known
        data = entry.get("ranFunctionData", b"")
        if function.service_model == SERVICE_MODEL_TELEMETRY and data:
            decoded = self.codec.decode("Telemetry-RanFunctionData", data)
            function.maximum_object_bytes = decoded.get("maximumObjectBytes")
            function.maximum_subscriptions = decoded.get("maximumSubscriptions")
            for stream in decoded.get("streams", []):
                function.streams.append(
                    TelemetryStream(
                        telemetry_id=stream["telemetryId"],
                        name=stream["name"].decode("utf-8", "replace"),
                        description=stream.get("description", b"").decode("utf-8", "replace"),
                        interface_id=stream["interfaceId"],
                        minimum_interval_us=read_u64(stream["minimumIntervalUs"]) if "minimumIntervalUs" in stream else None,
                        cell_ids=list(stream.get("cellIds", [])),
                        hard_floor_interval_us=read_u64(stream["hardFloorIntervalUs"]) if "hardFloorIntervalUs" in stream else None,
                    )
                )
        elif function.service_model == SERVICE_MODEL_MANAGEMENT and data:
            decoded = self.codec.decode("Mgmt-RanFunctionData", data)
            function.schema_module = decoded.get("schemaModule", b"").decode("utf-8", "replace")
            function.maximum_object_bytes = decoded.get("maximumBytes")
        elif function.service_model == SERVICE_MODEL_RAN_EVENTS and data:
            function.data = ran_events.decode_function_data(self.codec, data)
        elif function.service_model == SERVICE_MODEL_RC and data:
            function.data = e3rc.decode_function_data(self.codec, data)
        elif function.service_model == SERVICE_MODEL_ISAC and data:
            function.data = isac.decode_function_data(self.codec, data)
        elif function.service_model == e3kpm.SERVICE_MODEL_KPM and data:
            # The E2SM-KPM RAN function description; None when the O-RAN module is not at hand.
            function.data = e3kpm.decode_function_data(data)
        elif function.service_model == e3llc.SERVICE_MODEL_LLC and data:
            try:
                function.data = e3llc.decode_function_data(data)
            except (FileNotFoundError, RuntimeError):
                # The O-RAN modules are not installed: the function is listed without its styles.
                function.data = None
        return function

    def _setup_once(self) -> SetupResult:
        """Run E3 Setup and learn the RAN functions the agent offers and the features it grants."""
        pdu_id = self._take_id()
        request = {
            "e3apProtocolVersion": E3AP_PROTOCOL_VERSION.encode("utf-8"),
            "dAppName": self.dapp_name.encode("utf-8"),
            "dAppVersion": self.dapp_version.encode("utf-8"),
            "vendor": self.vendor.encode("utf-8"),
        }
        if self.capabilities is not None:
            # Present even when empty: it is what says "I know the shared grammar".
            request["capabilities"] = encode_capabilities(self.capabilities)
        if self.dapp_instance is not None:
            request["dAppInstance"] = self.dapp_instance
        self._send(pdu_id, "setupRequest", request)
        _, _, body = self._wait_for(lambda i, n, b: n == "setupResponse" and b.get("requestId") == pdu_id, self.timeout)
        if body.get("responseCode") != "positive":
            raise E3ProtocolError("E3 setup refused", body.get("cause"), _text(body.get("detail")))
        version = _text(body.get("e3apProtocolVersion"))
        if version and version != "1" and not version.startswith("1."):
            raise E3ProtocolError(f"unsupported E3AP protocol version {version!r} in setup response")
        if "dAppIdentifier" not in body:
            raise E3ProtocolError("positive setup response without a dApp identifier")
        granted = None
        if self.capabilities is not None and "capabilities" in body:
            # A feature is in use only when it is in both sets, whatever else the RAN names.
            granted = decode_capabilities(body["capabilities"]) & self.capabilities
        entries = body.get("ranFunctionList", [])
        advertised = {_text(entry.get("ranFunctionName")) for entry in entries} - {""}
        functions = {entry["ranFunctionIdentifier"]: self._ran_function(entry, advertised) for entry in entries}
        result = SetupResult(
            dapp_id=body["dAppIdentifier"],
            ran_identifier=_text(body["ranIdentifier"]),
            protocol_version=version or None,
            ran_functions=functions,
            maximum_payload_bytes=body.get("maximumPayloadBytes", E3AP_MAX_PAYLOAD_BYTES),
            maximum_fragment_bytes=body.get("maximumFragmentBytes", E3AP_MAX_FRAGMENT_BYTES),
            capabilities=granted,
            ran_instance=bytes(body["ranInstance"]) if "ranInstance" in body else None,
            dapp_instance=self.dapp_instance,
        )
        self._connect_data_channel(body)
        self._fragmentation = result.granted("fragmentation")
        self._fragment_bytes = result.maximum_fragment_bytes if self._fragmentation else E3AP_MAX_FRAGMENT_BYTES
        self.setup_result = result
        self.dapp_id = result.dapp_id
        self.released_by_ran = False
        return result

    def granted(self, capability: str) -> bool:
        """True when setup completed and the RAN granted the named capability."""
        return self.setup_result is not None and self.setup_result.granted(capability)

    def ran_function(self, service_model: Union[str, int, RanFunction], version: Optional[str] = None) -> RanFunction:
        """The RAN function of this RAN that serves a service model, found by the name the RAN
        advertises for it (``client.ran_function("E3SM-OCUDU-RAN-EVENTS")``).

        The number a RAN serves a service model under is that RAN's choice, so a dApp names the
        service model and reads the number from the result (``ran_function_id``); every method
        that takes a RAN function takes the name as well. Only a function that states no name
        (a RAN of the root grammar, or this client set up with ``capabilities=None``) is matched
        by the number OCUDU uses by default: 10, 11, 15, 17. A number looks the function up as is.
        Raises :class:`E3ProtocolError` with cause ``unsupportedRanFunction`` when this RAN serves
        no such function; :meth:`SetupResult.ran_function` returns ``None`` instead.
        """
        if isinstance(service_model, RanFunction):
            return service_model
        if self.setup_result is None:
            raise E3ProtocolError("call setup() before other procedures")
        if isinstance(service_model, int):
            function = self.setup_result.ran_functions.get(service_model)
        else:
            function = self.setup_result.ran_function(service_model, version)
        if function is None:
            served = ", ".join(
                f"{item.ran_function_id} {item.service_model or '(unnamed)'} {item.version}".strip()
                for item in self.setup_result.ran_functions.values()
            )
            raise E3ProtocolError(
                f"the RAN serves no RAN function {service_model!r}" + (f" version {version}" if version else ""),
                "unsupportedRanFunction", f"it serves: {served or 'none'}",
            )
        return function

    def _function_number(self, ran_function: Union[int, str, RanFunction]) -> int:
        """The number to put on the wire for a function given by number, name or object. A number
        is sent as it is: the RAN is the one to refuse a function it does not serve."""
        if isinstance(ran_function, int) and not isinstance(ran_function, bool):
            return ran_function
        return self.ran_function(ran_function).ran_function_id

    def _service_model_of(self, ran_function_id: Optional[int]) -> str:
        """The service model this RAN serves under a number; empty when the setup does not tell."""
        if self.setup_result is None or ran_function_id is None:
            return ""
        function = self.setup_result.ran_functions.get(ran_function_id)
        return function.service_model if function is not None else ""

    def _subscription_data(self, configs: Sequence[SubscriptionConfig], subscription_data: Optional[bytes]) -> Optional[bytes]:
        if configs and subscription_data is not None:
            raise ValueError("give configs or subscription_data, not both")
        if configs:
            return self.codec.encode("Telemetry-SubscriptionData", {"configs": [config.to_asn() for config in configs]})
        return bytes(subscription_data) if subscription_data is not None else None

    def _require_radio_time(self, what: str) -> None:
        if not self.granted("radioTime"):
            raise E3ProtocolError(f"{what} is not available", "invalidRequest", "the radioTime capability was not granted at setup")

    def _require_by_reference(self) -> None:
        if not self.granted("byReference"):
            raise E3ProtocolError("by-reference delivery is not available", "invalidRequest", "the byReference capability was not granted at setup")
        channel = self._data_channel
        if channel is not None and not channel.connected and channel.resume_token is not None:
            try:
                channel.resume(self.timeout)
            except DataChannelError as error:
                self.data_channel_error = str(error)
        if channel is None or not channel.connected:
            raise E3ProtocolError(
                "by-reference delivery is not available",
                "invalidRequest",
                self.data_channel_error or "the RAN stated no data channel in its setup response",
            )

    def _request_subscription(self, parameters: _SubscriptionParameters, subscription_time_s: Optional[int]) -> dict:
        pdu_id = self._take_id()
        self._send(pdu_id, "subscriptionRequest", parameters.to_asn(self.dapp_id, subscription_time_s))
        return self._subscription_response(pdu_id, "E3 subscription refused")

    def _subscription_response(self, pdu_id: int, refusal: str) -> dict:
        _, _, response = self._wait_for(
            lambda i, n, b: n == "subscriptionResponse" and b.get("requestId") == pdu_id, self.timeout
        )
        if response.get("responseCode") != "positive":
            raise E3ProtocolError(refusal, response.get("cause"), _text(response.get("detail")))
        return response

    def _apply_subscription_response(self, subscription: E3Subscription, response: dict) -> None:
        """Make the object say what the RAN granted: identifier, lists, interval, shared region."""
        parameters = subscription._parameters
        subscription.subscription_id = response["subscriptionId"]
        subscription.ran_function_id = response.get("ranFunctionIdentifier", parameters.ran_function_id)
        subscription.telemetry_ids = list(response.get("telemetryIdentifierList", parameters.telemetry_ids))
        subscription.control_ids = list(response.get("controlIdentifierList", parameters.control_ids))
        subscription.granted_periodicity_us = response.get("periodicity")
        # A subscription by reference whose function has no bulk data names no region.
        region = SharedRegion.from_asn(response["sharedRegion"]) if "sharedRegion" in response else None
        subscription.shared_region = region
        subscription.region_reader = None
        if region is not None:
            # The RAN sent the descriptor of the region on the data channel before this response.
            subscription.region_reader = self._region_reader(region.region_name, wait=True)
            if subscription.region_reader is None:
                detail = self._data_channel.last_error if self._data_channel is not None else None
                raise E3TransportError(
                    f"the shared region {region.region_name} did not arrive on the data channel"
                    + (f": {detail}" if detail else "")
                )
        elif self._data_channel is not None:
            # Take the revocation of a region that the subscription used before a modification.
            self._data_channel.poll(0.0)

    def subscribe(
        self,
        telemetries: Iterable[Union[int, str]] = (),
        *,
        controls: Iterable[int] = (),
        ran_function: Union[None, str, int, RanFunction] = None,
        ran_function_id: Optional[int] = None,
        configs: Sequence[SubscriptionConfig] = (),
        subscription_data: Optional[bytes] = None,
        periodicity_us: Optional[int] = None,
        subscription_time_s: Optional[int] = None,
        by_reference: bool = False,
        minimum_by_reference_bytes: Optional[int] = None,
        time_alignment: Optional[TimeAlignment] = None,
    ) -> E3Subscription:
        """Subscribe to telemetry of one RAN function and name the controls of that function the
        dApp intends to send.

        ``ran_function`` says which: the name of its service model
        (``"E3SM-OCUDU-RAN-EVENTS"``), a :class:`RanFunction` from :meth:`ran_function`, or a
        number. Absent, it is OCUDU telemetry (``"E3SM-OCUDU-PHY-DATA"``). A name is looked up in
        what this RAN advertises, so the same call works on a RAN that numbers its functions
        differently, and after a reconnect to one; :class:`E3ProtocolError` with cause
        ``unsupportedRanFunction`` when the RAN serves none. Stream names in ``telemetries`` are
        those of the function's service model. ``ran_function_id`` is the earlier spelling for a
        number and still works.

        ``time_alignment`` (needs the granted ``radioTime`` capability) asks for indications on
        the RAN's slot grid instead of at a period: every N slots, at a phase. Only slot-aligned
        streams take it (``slot.snapshot`` of E3SM-OCUDU-RAN-EVENTS); the RAN refuses it for the
        others.

        ``periodicity_us`` is the requested interval between indications in **microseconds**
        (0..60 000 000; ``0`` asks for every event, ``None`` keeps each stream's default). The RAN
        answers with the interval it applies after its floors: ``granted_periodicity_us`` of the
        returned subscription. ``configs`` (or raw ``subscription_data`` for another service
        model) are the service model's own parameters; a per-stream ``minimum_interval_ms`` there
        overrides ``periodicity_us`` for that stream.

        A positive ``subscription_time_s`` (up to 86400) expires at the agent
        even while indications flow; absent or zero lasts until delete/release
        or disconnect. The server does not announce the expiry; closing/unsubscribing
        still releases this client's SHM mapping.

        With ``by_reference`` (needs the granted ``byReference`` capability) the agent maps a
        shared-memory region for this subscription and delivers large tensors through it; the
        client maps the region read-only and fills each record's bulk field from it (a torn
        row is counted in ``torn_reads`` and skipped).

        A request equal to a subscription this dApp already holds returns that subscription (the
        same object and identifier); the RAN creates no second one.
        """
        self._require_session()
        if ran_function is not None and ran_function_id is not None:
            raise ValueError("give ran_function or ran_function_id, not both")
        named = ran_function if ran_function is not None else ran_function_id
        if named is None:
            named = SERVICE_MODEL_TELEMETRY
        function_id = self._function_number(named)
        if isinstance(named, RanFunction):
            # The object may come from an earlier session; its service model is what was meant.
            service_model = named.service_model or None
        else:
            service_model = named if isinstance(named, str) else None
        parameters = _SubscriptionParameters(
            ran_function_id=function_id,
            telemetry_ids=[_telemetry_id(item, service_model or self._service_model_of(function_id)) for item in telemetries],
            control_ids=[int(item) for item in controls],
            subscription_data=self._subscription_data(configs, subscription_data),
            periodicity_us=_bounded("periodicity_us", periodicity_us, E3AP_MAX_PERIODICITY_US),
            by_reference=bool(by_reference),
            minimum_by_reference_bytes=_bounded("minimum_by_reference_bytes", minimum_by_reference_bytes, E3AP_MAX_PAYLOAD_BYTES),
            time_alignment=time_alignment,
            service_model=service_model,
        )
        if time_alignment is not None:
            self._require_radio_time("a slot-aligned subscription")
        if not parameters.telemetry_ids and not parameters.control_ids:
            raise ValueError("at least one telemetry or control identifier is required")
        subscription_time_s = _bounded("subscription_time_s", subscription_time_s, E3AP_MAX_SUBSCRIPTION_TIME_S)
        if by_reference:
            self._require_by_reference()
        response = self._request_subscription(parameters, subscription_time_s)
        existing = self.subscriptions.get(response["subscriptionId"])
        if existing is not None:
            return existing
        subscription = E3Subscription(
            subscription_id=response["subscriptionId"],
            ran_function_id=parameters.ran_function_id,
            telemetry_ids=parameters.telemetry_ids,
            _parameters=parameters,
            _expires_at=time.monotonic() + subscription_time_s if subscription_time_s else None,
        )
        try:
            self._apply_subscription_response(subscription, response)
        except E3Error:
            # The RAN holds a subscription this client cannot use: give it back.
            self._delete_subscription(subscription.subscription_id)
            raise
        self.subscriptions[subscription.subscription_id] = subscription
        return subscription

    def modify_subscription(
        self,
        subscription: Union[int, E3Subscription],
        *,
        configs: Sequence[SubscriptionConfig] = (),
        subscription_data: Optional[bytes] = None,
        periodicity_us: Optional[int] = None,
        subscription_time_s: Optional[int] = None,
        by_reference: Optional[bool] = None,
        minimum_by_reference_bytes: Optional[int] = None,
        time_alignment: Optional[TimeAlignment] = None,
    ) -> E3Subscription:
        """Change a subscription in place (``E3-SubscriptionModification``).

        What is given replaces what the subscription had; what is left out stays. The identifier
        does not change and no indication is lost: objects already published are delivered under
        the old parameters first. Returns the same :class:`E3Subscription`, updated with what the
        RAN now grants. Needs the granted ``subscriptionModification`` capability; the RAN refuses
        parameters equal to another live subscription of this dApp with cause ``duplicate``.
        """
        dapp_id = self._require_session()
        if not self.granted("subscriptionModification"):
            raise E3ProtocolError(
                "subscription modification is not available", "invalidRequest",
                "the subscriptionModification capability was not granted at setup",
            )
        subscription_id = subscription.subscription_id if isinstance(subscription, E3Subscription) else int(subscription)
        held = self.subscriptions.get(subscription_id)
        if held is None:
            raise E3ProtocolError(f"subscription {subscription_id} is not one of this client's", "notFound")
        data = self._subscription_data(configs, subscription_data)
        periodicity_us = _bounded("periodicity_us", periodicity_us, E3AP_MAX_PERIODICITY_US)
        subscription_time_s = _bounded("subscription_time_s", subscription_time_s, E3AP_MAX_SUBSCRIPTION_TIME_S)
        minimum_by_reference_bytes = _bounded("minimum_by_reference_bytes", minimum_by_reference_bytes, E3AP_MAX_PAYLOAD_BYTES)
        body: dict = {"dAppIdentifier": dapp_id, "subscriptionId": subscription_id}
        if subscription_time_s is not None:
            body["subscriptionTime"] = subscription_time_s
        if periodicity_us is not None:
            body["periodicity"] = periodicity_us
        if data is not None:
            body["subscriptionData"] = data
        if by_reference is not None:
            if by_reference:
                self._require_by_reference()
            body["deliveryMode"] = "byReference" if by_reference else "inBand"
        if minimum_by_reference_bytes is not None:
            body["minimumByReferenceBytes"] = minimum_by_reference_bytes
        if time_alignment is not None:
            self._require_radio_time("a slot-aligned subscription")
            body["timeAlignment"] = time_alignment.to_asn()
        if len(body) == 2:
            raise ValueError("a modification must change at least one parameter")
        pdu_id = self._take_id()
        self._send(pdu_id, "subscriptionModification", body)
        response = self._subscription_response(pdu_id, "E3 subscription modification refused")
        # Remember the subscription as it is now: this is what a reconnect asks for again.
        parameters = held._parameters
        if periodicity_us is not None:
            parameters.periodicity_us = periodicity_us
        if data is not None:
            parameters.subscription_data = data
        if by_reference is not None:
            parameters.by_reference = by_reference
        if minimum_by_reference_bytes is not None:
            parameters.minimum_by_reference_bytes = minimum_by_reference_bytes
        if time_alignment is not None:
            parameters.time_alignment = time_alignment
        if subscription_time_s is not None:
            held._expires_at = time.monotonic() + subscription_time_s if subscription_time_s else None
        self._apply_subscription_response(held, response)
        return held

    def report(self, ran_function_id: Union[int, str, RanFunction], data: bytes, sequence_id: Optional[int] = None) -> int:
        """Send an E3 dApp Report (northbound, for the agent's E2SM-DAPP bridge).

        ``ran_function_id`` is the number the report states, or a service-model name or
        :class:`RanFunction` to state the number this RAN serves it under.

        A report is not answered: the call returns as soon as it is sent. The RAN refuses one it
        cannot take (before setup, wrong dApp identifier) with a negative ``E3-MessageAck``,
        which reaches ``on_ack`` whenever the client next receives.

        ``sequence_id`` (1..2^32-1) correlates the E2-E3 procedure this report starts: the agent copies
        it into the E2SM-DAPP indication and an xApp reacting to the report echoes it. When omitted
        the client assigns the next one. Returns the sequence identifier sent.
        """
        dapp_id = self._require_session()
        if not data:
            raise ValueError("report data must not be empty")
        if sequence_id is None:
            self._next_sequence = self._next_sequence % 0xFFFFFFFF + 1
            sequence_id = self._next_sequence
        if not 1 <= int(sequence_id) <= 0xFFFFFFFF:
            raise ValueError("sequence_id must be 1..4294967295")
        self._send(
            self._take_id(),
            "dAppReport",
            {
                "dAppIdentifier": dapp_id,
                "ranFunctionIdentifier": self._function_number(ran_function_id),
                "sequenceId": int(sequence_id),
                "reportData": bytes(data),
            },
        )
        return int(sequence_id)

    def _delete_subscription(self, subscription_id: int) -> dict:
        """Send the delete and return its E3-SubscriptionResponse, positive or not."""
        pdu_id = self._take_id()
        self._send(pdu_id, "subscriptionDelete", {"dAppIdentifier": self.dapp_id, "subscriptionId": subscription_id})
        _, _, response = self._wait_for(
            lambda i, n, b: n == "subscriptionResponse" and b.get("requestId") == pdu_id, self.timeout
        )
        return response

    def unsubscribe(self, subscription: Union[int, E3Subscription]) -> None:
        """Delete a subscription; the RAN confirms with an ``E3-SubscriptionResponse``."""
        self._require_session()
        subscription_id = subscription.subscription_id if isinstance(subscription, E3Subscription) else int(subscription)
        response = self._delete_subscription(subscription_id)
        # A finite subscription may have expired at the agent. Its local SHM
        # reader still belongs to us and must be released by unsubscribe().
        expired_local = subscription_id in self.subscriptions and response.get("cause") == "notFound"
        if response.get("responseCode") != "positive" and not expired_local:
            raise E3ProtocolError("E3 subscription delete refused", response.get("cause"), _text(response.get("detail")))
        removed = self.subscriptions.pop(subscription_id, None)
        if removed is not None:
            removed.region_reader = None
        if self._data_channel is not None:
            # The RAN revoked the regions that no subscription of this dApp uses any more.
            self._data_channel.poll(0.0)

    def release(self) -> None:
        """Send E3 Release and close. The RAN removes every subscription and closes the
        association without answering, and keeps nothing for a later reconnect."""
        try:
            if self.dapp_id is not None and self.connected:
                self._send(self._take_id(), "releaseMessage", {"dAppIdentifier": self.dapp_id})
        except E3TransportError:
            pass
        finally:
            self.close()

    # ------------------------------------------------------------------
    # Indications
    # ------------------------------------------------------------------
    def next_indication(self, timeout: Optional[float] = 1.0) -> Optional[TelemetryIndication]:
        """Return the next complete telemetry indication or ``None`` on timeout.

        Without a reconnect policy a lost association raises :class:`E3TransportError`
        (:class:`E3ReleasedError` when the RAN released the dApp). With one, the client reconnects
        from here: the call keeps returning ``None`` at its timeout while the RAN is away and
        indications resume once the session is restored.
        """
        if self._pending_indications:
            return self._take_indication()
        if self._closed:
            raise E3TransportError("the client is closed")
        deadline = None if timeout is None else time.monotonic() + timeout
        while True:
            if self._lost is not None:
                if self.reconnect_policy is None:
                    raise E3TransportError(f"not connected: {self._lost}")
                if not self._restore_until(deadline):
                    return None
            remaining = None if deadline is None else max(0.0, deadline - time.monotonic())
            if deadline is not None and remaining == 0.0:
                return None
            try:
                pdu = self._receive(remaining)
                if pdu is None:
                    return None
                self._dispatch(*pdu)
            except E3TransportError:
                if self.reconnect_policy is None or self._lost is None:
                    raise
                continue
            if self._pending_indications:
                return self._take_indication()

    def indications(self, timeout: Optional[float] = 1.0, stop: Optional[Callable[[], bool]] = None) -> Iterator[TelemetryIndication]:
        """Iterate over indications until ``stop()`` returns true or the association closes
        (with a reconnect policy: until the client gives up or is closed)."""
        while self.active and (stop is None or not stop()):
            indication = self.next_indication(timeout)
            if indication is not None:
                yield indication

    # ------------------------------------------------------------------
    # Control
    # ------------------------------------------------------------------
    def control(
        self,
        ran_function_id: Union[int, str, RanFunction],
        control_id: int,
        data: bytes,
        *,
        request_ack: bool = False,
        sequence_id: Optional[int] = None,
        timeout: Optional[float] = None,
        refusal_grace_s: float = 0.0,
        target_time: Optional[TimeTarget] = None,
        validity_slots: Optional[int] = None,
    ) -> Optional[ControlResult]:
        """Send one ``E3-DAppControlAction`` to a RAN function, given by the name of its service
        model (``"E3SM-RC"``), a :class:`RanFunction`, or its number on this RAN.

        There is no early acknowledgement. The RAN answers a control with exactly one
        ``E3-ControlResponse`` when the control carried ``requestAck``, and always when it refuses
        the control or the control fails:

        * ``request_ack=True``: wait (up to ``timeout``) for the response and return it as a
          :class:`ControlResult` with the reassembled ``outcome``; a negative response raises
          :class:`E3ProtocolError` with the RAN's cause and detail.
        * ``request_ack=False``: return ``None`` as soon as the control is sent. A refusal that
          arrives later reaches ``on_control_response`` and ``control_refusals`` whenever the
          client next receives. ``refusal_grace_s`` waits that long for one first and raises it.

        ``sequence_id`` is set only when re-issuing a control received as an xApp control action.
        A payload above one message travels in fragments when fragmentation was granted.

        ``target_time`` and ``validity_slots`` (granted ``radioTime`` capability, and a RAN function
        whose controls are slot targeted, such as E3SM-RC) say at which slot the RAN applies
        the control and after how many slots it reverts it: ``"next"``, a number of slots after
        the slot in which the control reaches the RAN, or a :class:`RadioTime`. The response then
        arrives once the scheduler acted and carries ``applied_time``. A control that reaches the
        RAN after its slot is refused with cause ``targetTimeMissed``; the error's ``applied_time``
        is the slot the RAN saw.
        """
        dapp_id = self._require_session()
        if not data:
            raise ValueError("control data must not be empty")
        body = {
            "dAppIdentifier": dapp_id,
            "ranFunctionIdentifier": self._function_number(ran_function_id),
            "controlIdentifier": int(control_id),
        }
        if sequence_id is not None:
            body["sequenceId"] = int(sequence_id)
        if request_ack:
            # Absent reads as false, and a control that does not ask is encoded as it always was.
            body["requestAck"] = True
        if target_time is not None or validity_slots is not None:
            self._require_radio_time("a slot-targeted control")
            if target_time is not None:
                body["targetTime"] = encode_time_target(target_time)
            if validity_slots is not None:
                body["validitySlots"] = int(validity_slots)
        pdu_id = self._take_id()
        self._send_payload(pdu_id, "dAppControlAction", body, "actionData", bytes(data))
        if not request_ack and refusal_grace_s <= 0:
            return None
        wait = (self.timeout if timeout is None else timeout) if request_ack else refusal_grace_s
        while True:
            pdu = self._wait_for(
                lambda i, n, b: n == "controlResponse" and b.get("requestId") == pdu_id, wait, required=request_ack
            )
            if pdu is None:
                return None
            response = pdu[2]
            fragment = response.get("controlOutcome")
            outcome = None
            if fragment is not None:
                outcome = self._control_assembly.add(
                    ("control", pdu_id),
                    fragment,
                    response.get("fragmentIndex", 0),
                    response.get("fragmentCount", 1),
                    response.get("payloadBytes"),
                )
                if outcome is None:
                    continue  # more fragments of this outcome follow
            if response.get("responseCode") != "positive":
                # A refusal may carry the service model's own account of it; hand it on.
                raise E3ProtocolError(
                    "control refused", response.get("cause"), _text(response.get("detail")), outcome,
                    RadioTime.from_asn(response["appliedTime"]) if "appliedTime" in response else None,
                )
            return self._control_result(response, outcome) if outcome is not None else self._control_result(response)

    def slice_prb_quota(
        self,
        groups: Sequence["e3rc.PolicyRatioGroup"],
        *,
        cell: Optional[int] = None,
        target_time: Optional[TimeTarget] = None,
        validity_slots: Optional[int] = None,
        timeout: Optional[float] = None,
    ) -> "e3rc.SliceQuotaResult":
        """Set the PRB quota of slices through the RAN function that serves E3SM-RC (E2SM-RC
        CONTROL style 2, action 6; 15 on OCUDU by default) and wait until the scheduler applied it.

        ``groups`` are RRM policy ratio groups: members (PLMN, S-NSSAI) and their minimum, maximum
        and dedicated PRB ratios in percent of the cell. ``target_time`` and ``validity_slots`` are
        those of :meth:`control`; without a target the quota applies at the next slot. The result
        states the slot at which the scheduler applied it (``applied_time``, with ``radioTime``).
        A target that is closer than the cell's minimum lead, or has passed, raises
        :class:`E3ProtocolError` with cause ``targetTimeMissed`` and the slot seen.
        """
        if timeout is None:
            # The answer comes at the target slot: wait for it, however far it is.
            timeout = max(self.timeout, 15.0)
        result = self.control(
            SERVICE_MODEL_RC,
            RC_CONTROL_SLICE_PRB_QUOTA,
            e3rc.control_message(self.codec, groups, cell=cell),
            request_ack=True,
            timeout=timeout,
            target_time=target_time,
            validity_slots=validity_slots,
        )
        return e3rc.SliceQuotaResult.from_control(self.codec, result)

    def _sensing_task(self, control_id: int, data: bytes, target_time, validity_slots, timeout) -> "isac.TaskResult":
        if timeout is None:
            # The answer comes when the scheduler took the task up: wait for it, however far the target is.
            timeout = max(self.timeout, 15.0)
        try:
            result = self.control(SERVICE_MODEL_ISAC, control_id, data, request_ack=True, timeout=timeout,
                                  target_time=target_time, validity_slots=validity_slots)
        except E3ProtocolError as error:
            # A refusal says in the outcome which rule of the service model refused the task.
            if error.outcome:
                error.task = isac.TaskResult.from_outcome(self.codec, error.outcome, error.applied_time)
            raise
        return isac.TaskResult.from_outcome(self.codec, result.outcome, result.applied_time)

    def quiet_window(
        self,
        prb_ranges: Sequence[Tuple[int, int]],
        *,
        cell: Optional[int] = None,
        target_time: Optional[TimeTarget] = None,
        validity_slots: Optional[int] = None,
        timeout: Optional[float] = None,
    ) -> "isac.TaskResult":
        """Keep uplink resource blocks quiet through the RAN function that serves E3SM-ISAC (12 on
        OCUDU by default), when the RAN lets dApps set sensing tasks.

        ``prb_ranges`` is the complete set of quiet resource blocks of the cell as ``(first, count)``
        ranges; it replaces the set in force, and an empty list clears it. ``target_time`` is the
        first slot on the air that is kept quiet (``"next"``, a number of slots ahead, or a
        :class:`RadioTime`); without it the window opens at the first slot the RAN can still keep.
        ``validity_slots`` closes the window that many slots later; without it the window stays
        until it is replaced.

        The call returns once the scheduler took the task up, with ``applied_time`` equal to the
        first quiet slot. A refusal raises :class:`E3ProtocolError`: cause ``targetTimeMissed`` (the
        target is closer than the minimum lead the function data states; ``applied_time`` is the slot
        the RAN saw), ``resourceExhausted`` (over the budget of the cell) or ``invalidRequest``. Its
        ``task`` attribute is the :class:`isac.TaskResult` of the refusal when the RAN sent one.
        """
        return self._sensing_task(isac.TASK_QUIET_WINDOW, isac.quiet_window_task(self.codec, prb_ranges, cell=cell),
                                  target_time, validity_slots, timeout)

    def sensing_schedule(
        self,
        period_slots: int,
        offset_slots: int = 0,
        duration_slots: int = 1,
        *,
        cell: Optional[int] = None,
        target_time: Optional[TimeTarget] = None,
        validity_slots: Optional[int] = None,
        timeout: Optional[float] = None,
    ) -> "isac.TaskResult":
        """Set the sensing-slot schedule of a cell through E3SM-ISAC: the uplink slots whose count
        in the hyper frame, modulo ``period_slots``, lies in ``[offset_slots, offset_slots +
        duration_slots)`` are kept free of new uplink data. A period of zero keeps none. Target,
        validity, result and refusals are those of :meth:`quiet_window`."""
        return self._sensing_task(
            isac.TASK_SENSING_SCHEDULE,
            isac.sensing_schedule_task(self.codec, period_slots, offset_slots, duration_slots, cell=cell),
            target_time, validity_slots, timeout)

    def management(self, request: dict, timeout: Optional[float] = None) -> dict:
        """Send one ``ManagementRequest`` as a control action that asks for its answer and return
        the decoded ``ManagementResponse`` (the outcome of the single ``E3-ControlResponse``).

        A management operation that fails still returns its ``ManagementResponse``, with the
        failure in its result code: the RAN answers negatively and attaches the response, and what
        failed is the service model's to say. :class:`E3ProtocolError` is raised only when the RAN
        could not read or carry out the control at all and so has no response to give."""
        payload = self.codec.encode("ManagementRequest", request)
        try:
            result = self.control(
                SERVICE_MODEL_MANAGEMENT, MANAGEMENT_CONTROL_REQUEST, payload, request_ack=True, timeout=timeout
            )
            outcome = result.outcome
        except E3ProtocolError as refusal:
            if refusal.outcome is None:
                raise
            outcome = refusal.outcome
        if outcome is None:
            raise E3ProtocolError("management control answered without an outcome")
        response = self.codec.decode("ManagementResponse", outcome)
        if response.get("transactionId") != request["header"]["transactionId"]:
            raise E3ProtocolError("management response transaction mismatch")
        return response

    # Convenience wrappers ------------------------------------------------
    def inventory(self, **kwargs) -> dict:
        return mgmt.normalize(self.management(mgmt.inventory_request(**kwargs)))

    def catalog_admit(self, package_id: Union[str, bytes], **kwargs) -> dict:
        identifier = mgmt.parse_identifier(package_id) if isinstance(package_id, str) else package_id
        return mgmt.normalize(self.management(mgmt.catalog_admit_request(identifier, **kwargs)))

    def health(self) -> dict:
        return mgmt.normalize(self.management(mgmt.health_request()))

    def metrics(self, instance_id: Union[str, bytes], schema: bool = False) -> dict:
        identifier = mgmt.parse_identifier(instance_id) if isinstance(instance_id, str) else instance_id
        return mgmt.normalize(self.management(mgmt.metrics_request(identifier, schema=schema)))

    def incidents(self, **kwargs) -> dict:
        return mgmt.normalize(self.management(mgmt.incidents_request(**kwargs)))

    def cell_info(self) -> dict:
        return mgmt.normalize(self.management(mgmt.cell_info_request()))

    def pusch_routing(self, action: str = "query", entries=(), default=None, **kwargs) -> dict:
        """Query or change the per-UE Class-A PUSCH route table (see :func:`management.pusch_routing_request`)."""
        return mgmt.normalize(self.management(mgmt.pusch_routing_request(action, entries, default, **kwargs)))
