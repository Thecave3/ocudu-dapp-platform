# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3AP radio time: the slot of an indication, the target and applied slot of a control, and the
slot grid of a subscription (``E3-RadioTime``, ``E3-TimeTarget``, ``E3-TimeAlignment``).

All of it needs the ``radioTime`` capability, which the RAN grants when it has a slot clock.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional, Union

from .schema import read_u64, u64


@dataclass(frozen=True)
class RadioTime:
    """A slot of one cell: frame, slot in the frame, and the number of slots a frame has."""

    frame: int
    slot: int
    slots_per_frame: int = 20
    hyper_frame: Optional[int] = None
    #: Time at which the scheduler started to decide the slot, in nanoseconds since the Unix epoch.
    utc_ns: Optional[int] = None
    cell: Optional[int] = None

    @property
    def slot_index(self) -> int:
        """Slots since frame 0 slot 0 of hyper frame 0 (hyper frame taken as 0 when unknown)."""
        return ((self.hyper_frame or 0) * 1024 + self.frame) * self.slots_per_frame + self.slot

    def advanced(self, slots: int) -> "RadioTime":
        """The slot ``slots`` after this one, on the same cell, without a UTC."""
        total = self.frame * self.slots_per_frame + self.slot + int(slots)
        frames, slot = divmod(total, self.slots_per_frame)
        hyper = self.hyper_frame
        if hyper is not None:
            hyper = (hyper + frames // 1024) % 1024
        return RadioTime(frames % 1024, slot, self.slots_per_frame, hyper, None, self.cell)

    def same_slot(self, other: "RadioTime") -> bool:
        """True when both name the same frame and slot (and hyper frame, when both state it)."""
        if (self.frame, self.slot, self.slots_per_frame) != (other.frame, other.slot, other.slots_per_frame):
            return False
        return self.hyper_frame is None or other.hyper_frame is None or self.hyper_frame == other.hyper_frame

    def to_asn(self) -> dict:
        body = {"frame": int(self.frame), "slot": int(self.slot), "slotsPerFrame": int(self.slots_per_frame)}
        if self.hyper_frame is not None:
            body["hyperFrame"] = int(self.hyper_frame)
        if self.utc_ns is not None:
            body["utc"] = u64(self.utc_ns)
        if self.cell is not None:
            body["cell"] = int(self.cell)
        return body

    @classmethod
    def from_asn(cls, body: dict, cell: Optional[int] = None) -> "RadioTime":
        return cls(
            frame=int(body["frame"]),
            slot=int(body["slot"]),
            slots_per_frame=int(body["slotsPerFrame"]),
            hyper_frame=int(body["hyperFrame"]) if "hyperFrame" in body else None,
            utc_ns=read_u64(body["utc"]) if "utc" in body else None,
            cell=int(body["cell"]) if "cell" in body else cell,
        )


@dataclass(frozen=True)
class TimeAlignment:
    """Indications every ``every_n_slots`` slots, at the slots whose index is ``phase`` modulo it."""

    every_n_slots: int
    phase: int = 0
    cell: Optional[int] = None

    def __post_init__(self):
        if not 1 <= self.every_n_slots <= 10240 or not 0 <= self.phase < self.every_n_slots:
            raise ValueError("time alignment needs 1 <= every_n_slots <= 10240 and 0 <= phase < every_n_slots")

    def to_asn(self) -> dict:
        body = {"everyNSlots": int(self.every_n_slots), "phase": int(self.phase)}
        if self.cell is not None:
            body["cell"] = int(self.cell)
        return body


#: When a control takes effect: ``"next"`` (the next slot the RAN decides), an ``int`` (that many
#: slots after the slot in which the control reaches the RAN, 1..20480) or a :class:`RadioTime`.
TimeTarget = Union[str, int, RadioTime]


def encode_time_target(target: TimeTarget):
    """An ``E3-TimeTarget`` value for asn1tools."""
    if isinstance(target, RadioTime):
        return ("absolute", target.to_asn())
    if isinstance(target, str):
        if target != "next":
            raise ValueError("a time target is 'next', a number of slots or a RadioTime")
        return ("next", None)
    slots = int(target)
    if not 1 <= slots <= 20480:
        raise ValueError("a relative time target is 1..20480 slots")
    return ("relativeSlots", slots)
