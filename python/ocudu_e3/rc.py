# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""E3SM-RC (RAN function 15 on OCUDU by default): selected O-RAN E2SM-RC controls over E3.

One control: the slice-level PRB quota (E2SM-RC CONTROL style 2, action 6; the E2SM-CCC attribute
``O-RRMPolicyRatio``), applied by the scheduler at a target slot. See ``schemas/e3/e3sm-rc-v1.asn1``.
The RAN serves the function only when its configuration enables it.

With ``rc_reports`` the function also serves the REPORT services of O-RAN E2SM-RC (styles 1, 2, 4, 5)
as telemetry: the telemetry identifier is the RIC Style Type, ``reportDefinition`` of the function
data is the E2SM-RC RAN function definition, and a subscription and its indications carry the
E2SM-RC octets in the containers of E3SM-LLC, as an xApp receives them over E2. The E2SM-RC module
of O-RAN is not shipped: these helpers move the octets.

    data = rc.report_subscription_data(event_trigger_octets, action_definition_octets)
    client.subscribe([rc.REPORT_STYLE_UE_INFORMATION], ran_function="E3SM-RC", subscription_data=data)
    header, message = rc.report_octets(indication.payload)

    quota = PolicyRatioGroup([PolicyMember("00101", sst=1, sd=1)], min_ratio=10, max_ratio=40)
    result = client.slice_prb_quota([quota], target_time=8, validity_slots=200)
    print(result.applied_time, result.applied_partially)
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional, Sequence

from .radio_time import RadioTime
from .ran_events import Snssai, plmn_from_text
from .schema import E3Codec, read_u64

#: RIC Style Type and RIC Control Action ID of the slice-level PRB quota in E2SM-RC.
RIC_STYLE_RADIO_RESOURCE_ALLOCATION = 2
RIC_ACTION_SLICE_LEVEL_PRB_QUOTA = 6

#: RIC Style Types of the E2SM-RC REPORT services, the telemetry identifiers of the function.
REPORT_STYLE_MESSAGE_COPY = 1
REPORT_STYLE_CALL_PROCESS_OUTCOME = 2
REPORT_STYLE_UE_INFORMATION = 4
REPORT_STYLE_ON_DEMAND = 5


def report_subscription_data(event_trigger: bytes, action_definition: bytes) -> bytes:
    """``E3-SubscriptionRequest.subscriptionData`` of a REPORT service from the E2SM-RC event trigger
    definition and action definition octets."""
    from .kpm import load_codec

    # The containers of E3SM-KPM have the encoding of those of E3SM-LLC that the function uses.
    return load_codec().subscription_data(event_trigger, action_definition)


def report_octets(payload: bytes) -> tuple[bytes, bytes]:
    """The E2SM-RC indication header and message octets of a REPORT indication."""
    from .kpm import load_codec

    return load_codec().indication_data(payload)


@dataclass(frozen=True)
class PolicyMember:
    """RRM Policy Member: a PLMN ("MCCMNC" digits) and an S-NSSAI."""

    plmn: str
    sst: int
    sd: Optional[int] = None

    def to_asn(self) -> dict:
        return {"plmnIdentity": plmn_from_text(self.plmn), "sNSSAI": Snssai(self.sst, self.sd).to_asn()}


@dataclass(frozen=True)
class PolicyRatioGroup:
    """RRM Policy Ratio Group. The ratios are percentages of the RBs of the cell: ``min_ratio`` is
    dedicated plus prioritized, ``max_ratio`` adds the shared part, so
    ``dedicated_ratio <= min_ratio <= max_ratio``."""

    members: Sequence[PolicyMember]
    min_ratio: int = 0
    max_ratio: int = 100
    dedicated_ratio: int = 0

    def __post_init__(self):
        if not 0 <= self.dedicated_ratio <= self.min_ratio <= self.max_ratio <= 100:
            raise ValueError("PRB ratios need 0 <= dedicated <= min <= max <= 100")
        if not 1 <= len(self.members) <= 16:
            raise ValueError("a policy ratio group names 1..16 members")

    def to_asn(self) -> dict:
        return {
            "rrmPolicyMemberList": [member.to_asn() for member in self.members],
            "minPRBPolicyRatio": int(self.min_ratio),
            "maxPRBPolicyRatio": int(self.max_ratio),
            "dedicatedPRBPolicyRatio": int(self.dedicated_ratio),
        }


def control_message(codec: E3Codec, groups: Sequence[PolicyRatioGroup], *, cell: Optional[int] = None) -> bytes:
    """``E3RC-ControlMessage`` for the slice-level PRB quota. ``cell`` is the DU cell index; it may
    be left out when the DU has one cell."""
    header = {"ricStyleType": RIC_STYLE_RADIO_RESOURCE_ALLOCATION, "ricControlActionID": RIC_ACTION_SLICE_LEVEL_PRB_QUOTA}
    if cell is not None:
        header["cell"] = int(cell)
    return codec.encode(
        "E3RC-ControlMessage",
        {"header": header, "message": ("sliceLevelPrbQuota", [group.to_asn() for group in groups])},
    )


@dataclass
class SliceQuotaResult:
    """What the scheduler did with a slice PRB quota."""

    #: True when the cell has no slice for some members; the others were applied.
    applied_partially: bool
    #: Slots the scheduler of the cell had run or skipped before the slot of the application.
    slot_count: int
    #: The slot of the application (needs the granted ``radioTime`` capability).
    applied_time: Optional[RadioTime] = None

    @classmethod
    def from_control(cls, codec: E3Codec, result) -> "SliceQuotaResult":
        outcome = codec.decode("E3RC-ControlOutcome", result.outcome) if result.outcome else {}
        return cls(
            applied_partially=outcome.get("result") == "appliedPartially",
            slot_count=read_u64(outcome["slotCount"]) if "slotCount" in outcome else 0,
            applied_time=result.applied_time,
        )


def decode_function_data(codec: E3Codec, data: bytes) -> dict:
    """``E3RC-RanFunctionData``: the actions the RAN serves and, per cell, the number of RBs the
    ratios apply to and the minimum lead of a target in slots; ``reportDefinition``, when present, is
    the E2SM-RC RAN function definition of the REPORT services."""
    decoded = codec.decode("E3RC-RanFunctionData", data)
    for action in decoded["actions"]:
        action["name"] = bytes(action["name"]).decode("utf-8", "replace")
    return decoded
