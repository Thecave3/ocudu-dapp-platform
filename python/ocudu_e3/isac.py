# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-ISAC (RAN function 12 on OCUDU by default): sensing products and sensing tasks over E3.

The service model is ``schemas/e3/e3sm-isac-v1.asn1``. A RAN advertises it as ``"E3SM-ISAC"``.

Products are telemetry. Each indication is one record: a header (cell, carrier, bandwidth, spacing,
resource, calibration), and for most products one tensor that numpy reads directly::

    with E3Client(host, capabilities=E3AP_SUPPORTED_CAPABILITIES) as client:
        client.setup()
        client.subscribe(["powerSpectrum", "detections"], ran_function="E3SM-ISAC",
                         subscription_data=isac.subscription_data(client.codec, [
                             isac.ProductConfig("powerSpectrum", frequency_resolution="resourceBlock")]))
        indication = client.next_indication()
        product = indication.record                      # isac.GridProduct
        power = product.tensor.array()                   # [symbol][resource block], linear power
        offsets = product.tensor.axes[1].coordinates()   # Hz from the centre of the carrier
        print(indication.radio_time, product.header.carrier_frequency_hz)

Tasks are controls that the RAN applies at a slot on the air, when its configuration lets dApps set
them::

    result = client.quiet_window([(20, 4)], target_time=40, validity_slots=200)
    print(result.applied_time, result.muted_permille)
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import List, Optional, Sequence, Tuple, Union

from .schema import E3Codec, ISAC_PRODUCT_IDS, ISAC_PRODUCT_NAMES, read_u64

#: Control identifiers of the tasks.
TASK_SENSING_SCHEDULE = 1
TASK_QUIET_WINDOW = 2
TASK_SOUNDING_REQUEST = 3

#: Values of ``ISAC-ExpectedUseValue``, the octets of :attr:`GridProduct.expected_use`.
EXPECTED_USE = ("unknown", "plannedEmpty", "uplinkData", "uplinkControl", "sounding", "randomAccessOrCommon",
                "referenceSignal", "reservedQuiet")
USE_PLANNED_EMPTY = 1
USE_RESERVED_QUIET = 7

_NUMPY_TYPES = {
    "int8": "i1", "uint8": "u1", "int16": "<i2", "uint16": "<u2", "int32": "<i4", "fp16": "<f2", "fp32": "<f4",
    "complexFp32": "<c8",
}
#: Octets of one element of each element type.
ELEMENT_BYTES = {
    "int8": 1, "uint8": 1, "int16": 2, "uint16": 2, "int32": 4, "fp16": 2, "bf16": 2, "fp32": 4,
    "complexInt16": 4, "complexBf16": 4, "complexFp16": 4, "complexFp32": 8,
}


def _np():
    try:
        import numpy
    except ImportError as error:  # pragma: no cover - numpy is a soft dependency of the client
        raise RuntimeError("ocudu_e3.isac needs numpy to turn a tensor into an array") from error
    return numpy


@dataclass
class Axis:
    """One axis of a tensor. Element ``i`` lies at ``start + i * step`` in the unit of the kind
    (Hz for ``subcarrier``, ``resourceBlock`` and ``doppler``; seconds for ``delay``; degrees for
    ``angle``); the port and symbol axes have no coordinate but their index."""

    kind: str
    size: int
    start: Optional[float] = None
    step: Optional[float] = None

    def coordinates(self):
        numpy = _np()
        if self.start is None or self.step is None:
            return numpy.arange(self.size, dtype=numpy.float64)
        return self.start + self.step * numpy.arange(self.size, dtype=numpy.float64)

    def to_asn(self) -> dict:
        out = {"kind": self.kind, "size": int(self.size)}
        if self.start is not None:
            out["start"] = float(self.start)
        if self.step is not None:
            out["step"] = float(self.step)
        return out


@dataclass
class Tensor:
    """``ISAC-Tensor``: the samples of a product. ``data`` holds the octets whether they arrived in
    the indication or through the shared region of the subscription."""

    element_type: str
    axes: List[Axis]
    unit: str = "unspecified"
    scale: Optional[float] = None
    data: bytes = b""

    @property
    def shape(self) -> Tuple[int, ...]:
        return tuple(axis.size for axis in self.axes)

    def axis(self, kind: str) -> Axis:
        for item in self.axes:
            if item.kind == kind:
                return item
        raise KeyError(f"the tensor has no {kind} axis; axes: {[item.kind for item in self.axes]}")

    def array(self):
        """The samples as a numpy array of :attr:`shape`, in the unit of the tensor (``scale``
        applied). Complex bfloat16 samples become complex64."""
        numpy = _np()
        count = 1
        for size in self.shape:
            count *= size
        if len(self.data) != count * ELEMENT_BYTES[self.element_type]:
            raise ValueError(f"the tensor holds {len(self.data)} octets, its axes describe {count} "
                             f"{self.element_type} elements")
        if self.element_type == "complexBf16":
            # A bfloat16 is the upper half of a float32.
            halves = numpy.frombuffer(self.data, dtype="<u2").astype(numpy.uint32) << 16
            values = halves.view(numpy.float32).view(numpy.complex64)
        elif self.element_type in _NUMPY_TYPES:
            values = numpy.frombuffer(self.data, dtype=_NUMPY_TYPES[self.element_type])
        else:
            raise ValueError(f"no numpy view of element type {self.element_type}")
        values = values.reshape(self.shape)
        return values * self.scale if self.scale is not None and self.scale != 1.0 else values

    @classmethod
    def from_asn(cls, value: dict) -> "Tensor":
        return cls(
            element_type=value["elementType"],
            axes=[Axis(item["kind"], item["size"], item.get("start"), item.get("step")) for item in value["axes"]],
            unit=value["unit"],
            scale=value.get("scale"),
            data=bytes(value["data"]),
        )

    def to_asn(self) -> dict:
        out = {"elementType": self.element_type, "axes": [axis.to_asn() for axis in self.axes], "unit": self.unit,
               "data": bytes(self.data)}
        if self.scale is not None:
            out["scale"] = float(self.scale)
        return out


@dataclass
class ProductHeader:
    """``ISAC-ProductHeader``. The slot of the record is ``indication.radio_time``."""

    cell: int
    source_sequence: int
    dropped: int
    monotonic_ns: int
    bandwidth_hz: int
    subcarrier_spacing_hz: int
    #: First symbol, symbols, first subcarrier (from the lowest of the carrier), step, subcarriers.
    resource: dict
    #: ``unknown``, ``uncalibrated``, ``relative`` or ``absolute``.
    calibration: str
    array_generation: int
    carrier_frequency_hz: Optional[int] = None
    full_scale_dbm: Optional[float] = None

    @classmethod
    def from_asn(cls, value: dict) -> "ProductHeader":
        return cls(
            cell=value["cell"],
            source_sequence=read_u64(value["sourceSequence"]),
            dropped=read_u64(value["dropped"]),
            monotonic_ns=read_u64(value["monotonicNs"]),
            carrier_frequency_hz=read_u64(value["carrierFrequencyHz"]) if "carrierFrequencyHz" in value else None,
            bandwidth_hz=value["bandwidthHz"],
            subcarrier_spacing_hz=value["subcarrierSpacingHz"],
            resource=dict(value["resource"]),
            calibration=value["calibration"]["state"],
            full_scale_dbm=value["calibration"].get("fullScaleDbm"),
            array_generation=value["arrayGeneration"],
        )

    def to_asn(self) -> dict:
        out = {
            "cell": self.cell, "sourceSequence": self.source_sequence.to_bytes(8, "big"),
            "dropped": self.dropped.to_bytes(8, "big"), "monotonicNs": self.monotonic_ns.to_bytes(8, "big"),
            "bandwidthHz": self.bandwidth_hz, "subcarrierSpacingHz": self.subcarrier_spacing_hz,
            "resource": dict(self.resource), "calibration": {"state": self.calibration},
            "arrayGeneration": self.array_generation,
        }
        if self.carrier_frequency_hz is not None:
            out["carrierFrequencyHz"] = self.carrier_frequency_hz.to_bytes(8, "big")
        if self.full_scale_dbm is not None:
            out["calibration"]["fullScaleDbm"] = float(self.full_scale_dbm)
        return out


@dataclass
class Sounding:
    """``ISAC-Sounding``: the transmission a channel product was estimated from."""

    signal: str
    nof_transmit_ports: int
    ue: Optional[int] = None
    resource_identifier: Optional[int] = None
    noise_variance: Optional[float] = None
    reference_power_db: Optional[float] = None
    received_power_db: Optional[float] = None
    #: Delay of the transmission against the uplink timing of the RAN (its timing advance estimate).
    measured_delay_ns: Optional[float] = None
    #: Delay that the RAN removed from the channel estimate; ``None``: none.
    removed_delay_ns: Optional[float] = None
    frequency_offset_hz: Optional[float] = None

    @classmethod
    def from_asn(cls, value: dict) -> "Sounding":
        return cls(
            signal=value["signal"], nof_transmit_ports=value["nofTransmitPorts"], ue=value.get("ue"),
            resource_identifier=value.get("resourceIdentifier"), noise_variance=value.get("noiseVariance"),
            reference_power_db=value.get("referencePowerDb"), received_power_db=value.get("receivedPowerDb"),
            measured_delay_ns=value.get("measuredDelayNs"), removed_delay_ns=value.get("removedDelayNs"),
            frequency_offset_hz=value.get("frequencyOffsetHz"),
        )

    def to_asn(self) -> dict:
        out = {"signal": self.signal, "nofTransmitPorts": self.nof_transmit_ports}
        for key, item in (("ue", self.ue), ("resourceIdentifier", self.resource_identifier),
                          ("noiseVariance", self.noise_variance), ("referencePowerDb", self.reference_power_db),
                          ("receivedPowerDb", self.received_power_db), ("measuredDelayNs", self.measured_delay_ns),
                          ("removedDelayNs", self.removed_delay_ns),
                          ("frequencyOffsetHz", self.frequency_offset_hz)):
            if item is not None:
                out[key] = item
        return out


@dataclass
class GridProduct:
    """``iqGrid`` (axes receivePort, symbol, subcarrier) or ``powerSpectrum`` (axes symbol, then
    subcarrier or resourceBlock)."""

    kind: str
    header: ProductHeader
    nof_receive_ports: int
    tensor: Tensor
    #: What the scheduler planned per symbol and resource block (values of :data:`EXPECTED_USE`),
    #: its shape ``(symbols, resource blocks)`` and whether the plan covers every allocation.
    expected_use: Optional[bytes] = None
    expected_use_shape: Optional[Tuple[int, int]] = None
    expected_use_complete: bool = False

    def expected_use_array(self):
        """The plan as a ``uint8`` array ``[symbol][resource block]``, or ``None`` without a plan."""
        if self.expected_use is None:
            return None
        return _np().frombuffer(self.expected_use, dtype="u1").reshape(self.expected_use_shape)


@dataclass
class ChannelProduct:
    """``channelFrequencyResponse`` or ``channelImpulseResponse``: axes receivePort, transmitPort,
    then subcarrier or delay."""

    kind: str
    header: ProductHeader
    sounding: Sounding
    tensor: Tensor


@dataclass
class MapProduct:
    """``delayDopplerMap`` (axes doppler, delay) or ``angleSpectrum`` (axis angle)."""

    kind: str
    header: ProductHeader
    sounding: Sounding
    nof_observations: int
    tensor: Tensor
    observation_interval: Optional[float] = None


@dataclass
class Detection:
    """``ISAC-Detection``: a propagation path (``target``) or energy the RAN did not schedule
    (``emitter``). Fields the detector cannot state are ``None``."""

    kind: str
    power_db: float
    confidence: int
    delay_ns: Optional[float] = None
    range_m: Optional[float] = None
    doppler_hz: Optional[float] = None
    velocity_mps: Optional[float] = None
    azimuth_deg: Optional[float] = None
    frequency_offset_hz: Optional[float] = None
    occupied_bandwidth_hz: Optional[float] = None
    snr_db: Optional[float] = None
    ue: Optional[int] = None

    _FIELDS = (("delayNs", "delay_ns"), ("rangeM", "range_m"), ("dopplerHz", "doppler_hz"),
               ("velocityMps", "velocity_mps"), ("azimuthDeg", "azimuth_deg"),
               ("frequencyOffsetHz", "frequency_offset_hz"), ("occupiedBandwidthHz", "occupied_bandwidth_hz"),
               ("snrDb", "snr_db"), ("ue", "ue"))

    @classmethod
    def from_asn(cls, value: dict) -> "Detection":
        return cls(kind=value["kind"], power_db=value["powerDb"], confidence=value["confidence"],
                   **{name: value.get(key) for key, name in cls._FIELDS})

    def to_asn(self) -> dict:
        out = {"kind": self.kind, "powerDb": float(self.power_db), "confidence": int(self.confidence)}
        for key, name in self._FIELDS:
            if getattr(self, name) is not None:
                out[key] = getattr(self, name)
        return out


@dataclass
class DetectionList:
    """``detections``: what a detector of the RAN found in one observation."""

    kind: str
    header: ProductHeader
    source: str
    detections: List[Detection]
    threshold_db: Optional[float] = None

    @property
    def emitters(self) -> List[Detection]:
        return [item for item in self.detections if item.kind == "emitter"]

    @property
    def targets(self) -> List[Detection]:
        return [item for item in self.detections if item.kind == "target"]


@dataclass
class QuietWindowState:
    """One quiet window in force: its origin (``configuration``, ``e3Task``, ``hostApplication``),
    its resource block ranges ``(first, count)`` and, where known, its slots."""

    origin: str
    prb_ranges: List[Tuple[int, int]]
    quietness: str
    dapp_identifier: Optional[int] = None
    start_frame: Optional[int] = None
    start_slot: Optional[int] = None
    duration_slots: Optional[int] = None
    remaining_slots: Optional[int] = None
    repeat_period_slots: Optional[int] = None
    repeat_count: Optional[int] = None

    def covers(self, prb: int) -> bool:
        return any(first <= prb < first + count for first, count in self.prb_ranges)


@dataclass
class TaskState:
    """``sensingTasks``: the sensing tasks in force in a cell at ``indication.radio_time``."""

    kind: str
    cell: int
    dropped: int
    monotonic_ns: int
    generation: int
    quiet_windows: List[QuietWindowState]
    muted_permille: int
    #: ``{"periodSlots", "offsetSlots", "durationSlots", "quietness"}`` or ``None``.
    sensing_schedule: Optional[dict] = None
    schedule_origin: Optional[str] = None


Product = Union[GridProduct, ChannelProduct, MapProduct, DetectionList, TaskState]


@dataclass
class IsacIndication:
    """One indication of E3SM-ISAC. ``record`` is the product; ``stream`` its name."""

    telemetry_id: int
    record: Product
    by_reference: Optional[object] = None
    radio_time: Optional[object] = None
    subscription_id: Optional[int] = None
    indication_sequence: Optional[int] = None

    @property
    def stream(self) -> str:
        return ISAC_PRODUCT_NAMES.get(self.telemetry_id, f"product-{self.telemetry_id}")

    @property
    def cell_id(self) -> int:
        header = getattr(self.record, "header", None)
        return header.cell if header is not None else self.record.cell

    def attach_bulk(self, data: bytes) -> None:
        """Fill the tensor of a product whose octets arrived through the shared region."""
        tensor = getattr(self.record, "tensor", None)
        if tensor is not None:
            tensor.data = bytes(data)


def _ranges(value) -> List[Tuple[int, int]]:
    return [(item["firstPrb"], item["nofPrbs"]) for item in value]


def _product(kind: str, body: dict) -> Product:
    if kind in ("iqGrid", "powerSpectrum"):
        use = body.get("expectedUse")
        return GridProduct(
            kind=kind, header=ProductHeader.from_asn(body["header"]), nof_receive_ports=body["nofReceivePorts"],
            tensor=Tensor.from_asn(body["tensor"]),
            expected_use=bytes(use["use"]) if use else None,
            expected_use_shape=(use["nofSymbols"], use["nofResourceBlocks"]) if use else None,
            expected_use_complete=bool(use["complete"]) if use else False,
        )
    if kind in ("channelFrequencyResponse", "channelImpulseResponse"):
        return ChannelProduct(kind=kind, header=ProductHeader.from_asn(body["header"]),
                              sounding=Sounding.from_asn(body["sounding"]), tensor=Tensor.from_asn(body["tensor"]))
    if kind in ("delayDopplerMap", "angleSpectrum"):
        return MapProduct(kind=kind, header=ProductHeader.from_asn(body["header"]),
                          sounding=Sounding.from_asn(body["sounding"]), nof_observations=body["nofObservations"],
                          observation_interval=body.get("observationInterval"), tensor=Tensor.from_asn(body["tensor"]))
    if kind == "detections":
        return DetectionList(kind=kind, header=ProductHeader.from_asn(body["header"]), source=body["source"],
                             threshold_db=body.get("thresholdDb"),
                             detections=[Detection.from_asn(item) for item in body["detections"]])
    if kind == "sensingTasks":
        windows = [
            QuietWindowState(
                origin=item["origin"], prb_ranges=_ranges(item["prbRanges"]), quietness=item["quietness"],
                dapp_identifier=item.get("dAppIdentifier"), start_frame=item.get("startFrame"),
                start_slot=item.get("startSlot"), duration_slots=item.get("durationSlots"),
                remaining_slots=item.get("remainingSlots"), repeat_period_slots=item.get("repeatPeriodSlots"),
                repeat_count=item.get("repeatCount"),
            )
            for item in body["quietWindows"]
        ]
        return TaskState(kind=kind, cell=body["cell"], dropped=read_u64(body["dropped"]),
                         monotonic_ns=read_u64(body["monotonicNs"]), generation=read_u64(body["generation"]),
                         sensing_schedule=dict(body["sensingSchedule"]) if "sensingSchedule" in body else None,
                         schedule_origin=body.get("scheduleOrigin"), quiet_windows=windows,
                         muted_permille=body["mutedPermille"])
    raise ValueError(f"unknown E3SM-ISAC product {kind!r}")


def decode_indication(codec: E3Codec, payload: bytes) -> IsacIndication:
    """Decode ``ISAC-IndicationData``."""
    kind, body = codec.decode("ISAC-IndicationData", payload)["product"]
    return IsacIndication(telemetry_id=ISAC_PRODUCT_IDS[kind], record=_product(kind, body))


def decode_function_data(codec: E3Codec, data: bytes) -> dict:
    """``ISAC-RanFunctionData`` with text and 64-bit fields converted: the products and tasks the
    RAN serves, and per cell the carrier, the antenna array as far as the RAN knows it, the minimum
    lead of a task and the budget tasks are held to."""
    decoded = codec.decode("ISAC-RanFunctionData", data)
    for item in decoded["products"] + decoded["tasks"]:
        item["name"] = bytes(item["name"]).decode("utf-8", "replace")
    for cell in decoded["cells"]:
        if "carrierFrequencyHz" in cell:
            cell["carrierFrequencyHz"] = read_u64(cell["carrierFrequencyHz"])
    return decoded


@dataclass(frozen=True)
class ProductConfig:
    """``ISAC-ProductConfig``: the parameters of one product of a subscription. ``product`` is its
    name or telemetry identifier. Fields left ``None`` take the RAN's defaults."""

    product: Union[str, int]
    cell: Optional[int] = None
    sample_every_n: int = 1
    drop_policy: str = "coalesceLatest"
    minimum_interval_us: Optional[int] = None
    ue_filter: Sequence[int] = ()
    #: ``"subcarrier"`` or ``"resourceBlock"`` (powerSpectrum).
    frequency_resolution: Optional[str] = None
    nof_delay_bins: Optional[int] = None
    #: A power of two (delayDopplerMap, and detections from it).
    nof_doppler_bins: Optional[int] = None
    nof_angle_bins: Optional[int] = None
    threshold_db: Optional[float] = None
    #: ``"powerSpectrum"``, ``"channelImpulseResponse"`` or ``"delayDopplerMap"`` (detections).
    detection_source: Optional[str] = None

    def to_asn(self) -> dict:
        out = {"telemetryId": product_id(self.product)}
        if self.cell is not None:
            out["cell"] = int(self.cell)
        if self.sample_every_n != 1:
            out["sampleEveryN"] = int(self.sample_every_n)
        if self.drop_policy != "coalesceLatest":
            out["dropPolicy"] = self.drop_policy
        for key, value in (("minimumIntervalUs", self.minimum_interval_us), ("nofDelayBins", self.nof_delay_bins),
                           ("nofDopplerBins", self.nof_doppler_bins), ("nofAngleBins", self.nof_angle_bins)):
            if value is not None:
                out[key] = int(value)
        if self.ue_filter:
            out["ueFilter"] = [int(ue) for ue in self.ue_filter]
        if self.frequency_resolution is not None:
            out["frequencyResolution"] = self.frequency_resolution
        if self.threshold_db is not None:
            out["thresholdDb"] = float(self.threshold_db)
        if self.detection_source is not None:
            out["detectionSource"] = self.detection_source
        return out


def product_id(product: Union[str, int]) -> int:
    """The telemetry identifier of a product given by name or number."""
    if isinstance(product, int):
        return product
    try:
        return ISAC_PRODUCT_IDS[product]
    except KeyError as error:
        raise ValueError(f"unknown E3SM-ISAC product {product!r}; known: {sorted(ISAC_PRODUCT_IDS)}") from error


def subscription_data(codec: E3Codec, configs: Sequence[ProductConfig]) -> bytes:
    """``ISAC-SubscriptionData`` for ``E3Client.subscribe(..., subscription_data=...)``."""
    return codec.encode("ISAC-SubscriptionData", {"configs": [config.to_asn() for config in configs]})


def _task(codec: E3Codec, cell: Optional[int], task: tuple) -> bytes:
    body = {"task": task}
    if cell is not None:
        body["cell"] = int(cell)
    return codec.encode("ISAC-TaskRequest", body)


def quiet_window_task(codec: E3Codec, prb_ranges: Sequence[Tuple[int, int]], *, cell: Optional[int] = None,
                      quietness: str = "noNewUplinkData") -> bytes:
    """``ISAC-TaskRequest`` for a quiet window: the complete set of quiet resource blocks of the
    cell as ``(first, count)`` ranges. An empty list clears the window."""
    ranges = [{"firstPrb": int(first), "nofPrbs": int(count)} for first, count in prb_ranges]
    return _task(codec, cell, ("quietWindow", {"prbRanges": ranges, "quietness": quietness}))


def sensing_schedule_task(codec: E3Codec, period_slots: int, offset_slots: int = 0, duration_slots: int = 1, *,
                          cell: Optional[int] = None, quietness: str = "noNewUplinkData") -> bytes:
    """``ISAC-TaskRequest`` for the sensing-slot schedule: the slots whose count in the hyper frame,
    modulo ``period_slots``, lies in ``[offset_slots, offset_slots + duration_slots)``. A period of
    zero keeps no slot for sensing."""
    return _task(codec, cell, ("sensingSchedule", {"periodSlots": int(period_slots), "offsetSlots": int(offset_slots),
                                                   "durationSlots": int(duration_slots), "quietness": quietness}))


def sounding_request_task(codec: E3Codec, ue: int, *, signal: str = "uplinkSounding", nof_occasions: int = 1,
                          period_slots: int = 1, cell: Optional[int] = None) -> bytes:
    """``ISAC-TaskRequest`` for a sounding of a UE. OCUDU does not serve this task."""
    return _task(codec, cell, ("soundingRequest", {"signal": signal, "ue": int(ue), "nofOccasions": int(nof_occasions),
                                                   "periodSlots": int(period_slots)}))


def group_prbs(prbs: Sequence[int]) -> List[Tuple[int, int]]:
    """Turn a list of resource block indices into the ``(first, count)`` ranges of a quiet window."""
    ranges: List[Tuple[int, int]] = []
    for prb in sorted(set(int(item) for item in prbs)):
        if ranges and ranges[-1][0] + ranges[-1][1] == prb:
            ranges[-1] = (ranges[-1][0], ranges[-1][1] + 1)
        else:
            ranges.append((prb, 1))
    return ranges


@dataclass
class TaskResult:
    """What the RAN did with a sensing task (``ISAC-TaskOutcome``)."""

    #: ``applied``, or the reason of a refusal: ``notAuthorised``, ``budgetExceeded``,
    #: ``unsupported``, ``notApplied``.
    result: str
    #: Resource blocks muted per slot, the share of the uplink that the tasks of the cell mute, and
    #: the share the RAN allows, both in thousandths.
    muted_prbs: Optional[int] = None
    muted_permille: Optional[int] = None
    budget_permille: Optional[int] = None
    #: The first slot on the air the task covers (needs the granted ``radioTime`` capability).
    applied_time: Optional[object] = None

    @classmethod
    def from_outcome(cls, codec: E3Codec, outcome: Optional[bytes], applied_time=None) -> "TaskResult":
        decoded = codec.decode("ISAC-TaskOutcome", outcome) if outcome else {}
        return cls(result=decoded.get("result", "applied"), muted_prbs=decoded.get("mutedPrbs"),
                   muted_permille=decoded.get("mutedPermille"), budget_permille=decoded.get("budgetPermille"),
                   applied_time=applied_time)
