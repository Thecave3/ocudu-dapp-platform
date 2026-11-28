# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Cross-language test: the Python E3AP client against the C++ loopback agent.

Run directly (``python3 test_e3ap_client.py --server <e3ap_test_server>``) or
through CTest. Without ``--server`` the offline tests still run (codec, capability
negotiation, the reconnect schedule against an in-process stand-in for the RAN)
and the live tests are skipped.

The live tests are the cross-language proof for the shared grammar: every addition
the Python codec (asn1tools) writes is decoded by the agent's asn1c codec and
answered, and every addition the agent writes is decoded here.
"""

from __future__ import annotations

import argparse
import os
import socket
import struct
import sys
import time
import unittest
from collections import deque
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import ocudu_e3  # noqa: E402
from e3_test_agent import TestAgent, sctp_available  # noqa: E402
from ocudu_e3 import (  # noqa: E402
    E3Client,
    E3ProtocolError,
    E3ReleasedError,
    E3TransportError,
    ReconnectPolicy,
    SubscriptionConfig,
    management,
)
from ocudu_e3.schema import decode_capabilities, encode_capabilities, u64  # noqa: E402
from ocudu_e3.sctp import SctpTransportError  # noqa: E402
from ocudu_e3.telemetry import (  # noqa: E402
    GnbMetricsJsonRecord,
    PuschCrcRecord,
    PuschSymbolsRecord,
    SrsChannelRecord,
    decode_store_publication,
)

SERVER = os.environ.get("OCUDU_E3AP_TEST_SERVER")
# APER bytes of {id 1, setupRequest{"1.0.0","x","0","v"}} in the shared grammar: a setup without
# additions is libe3 0.6.0's setup, bit for bit. tests/unittests/dapp/e3ap_codec_test.cpp pins the
# same bytes for the C++ codec (setup_request_matches_the_python_golden_vector).
SETUP_GOLDEN_HEX = "00000080312e302e30007800300076"
# The same PDU with the envelope timestamp 1756800000000000000 ns (a root field).
SETUP_TS_GOLDEN_HEX = "4000081861684ac56800000080312e302e30007800300076"
ALL_GRANTED = frozenset({"fragmentation", "byReference", "dataChannel", "subscriptionModification"})
SETUP_BODY = {"e3apProtocolVersion": b"1.0.0", "dAppName": b"x", "dAppVersion": b"0", "vendor": b"v"}


class FakeTime:
    """Stands in for the ``time`` module inside ocudu_e3.e3ap: sleeping only moves the clock."""

    def __init__(self):
        self.now = 1000.0
        self.sleeps = []

    def monotonic(self) -> float:
        return self.now

    def time_ns(self) -> int:
        return 1756800000000000000

    def sleep(self, seconds: float) -> None:
        self.sleeps.append(round(seconds, 6))
        self.now += seconds


class FakeRan:
    """An in-process RAN for the offline tests: answers what the client sends, through the real
    codec, with the agent's rules for identifiers (see E3 agent behaviour, setup and subscriptions)."""

    def __init__(self, codec):
        self.codec = codec
        self.grant = set(ALL_GRANTED)
        self.refuse_connects = 0
        self.connect_times = []
        self.clock = None
        self.received = []
        self.inbox = deque()
        self.drop = None  # set to a reason: the next receive finds the association gone
        self.functions = self.function_list()
        self.restart()

    @staticmethod
    def function_list(telemetry=10, management=11) -> list:
        """The RAN functions of the setup response, under the numbers given."""
        return [
            {"ranFunctionIdentifier": telemetry, "telemetryIdentifierList": list(range(1, 9)), "controlIdentifierList": [],
             "ranFunctionData": b"", "ranFunctionName": b"E3SM-OCUDU-PHY-DATA", "ranFunctionVersion": b"1.0.0"},
            {"ranFunctionIdentifier": management, "telemetryIdentifierList": [], "controlIdentifierList": [1],
             "ranFunctionData": b"", "ranFunctionName": b"E3SM-DAPP-MGMT", "ranFunctionVersion": b"1.0.0"},
        ]

    def restart(self) -> None:
        """Forget every dApp, as a restarted RAN does."""
        self.ran_instance = os.urandom(16)
        self.next_dapp_id = 1
        self.next_subscription_id = 1
        self.sessions = {}  # dAppInstance -> (dApp id, {request key: subscription id})
        self.refused_keys = set()

    def association(self, host, port, timeout=None):
        self.connect_times.append(self.clock.now if self.clock is not None else None)
        if self.refuse_connects:
            self.refuse_connects -= 1
            raise SctpTransportError(f"cannot connect SCTP to {host}:{port}: refused")
        self.inbox.clear()
        self.drop = None
        return FakeAssociation(self)

    def push(self, name, body, pdu_id=900) -> None:
        self.inbox.append(self.codec.encode_pdu(pdu_id, name, body))

    def handle(self, message: bytes) -> None:
        pdu_id, name, body = self.codec.decode_pdu(message)
        self.received.append((pdu_id, name, body))
        if self.drop:
            return  # the association failed before the RAN could answer
        if name == "setupRequest":
            # Names, versions and OIDs are shared-grammar fields: a root-grammar peer is sent none.
            shared = "capabilities" in body
            functions = [
                {key: value for key, value in function.items() if shared or key not in ("ranFunctionName", "ranFunctionVersion")}
                for function in self.functions
            ]
            response = {"requestId": pdu_id, "responseCode": "positive", "ranIdentifier": b"fake-ran",
                        "e3apProtocolVersion": b"1.0.0", "ranFunctionList": functions}
            instance = body.get("dAppInstance")
            if instance in self.sessions:
                self.dapp_id, self.keys = self.sessions[instance]
            else:
                self.dapp_id, self.keys = self.next_dapp_id, {}
                self.next_dapp_id += 1
                if instance is not None:
                    self.sessions[instance] = (self.dapp_id, self.keys)
            response["dAppIdentifier"] = self.dapp_id
            if "capabilities" in body:
                granted = decode_capabilities(body["capabilities"]) & self.grant
                response.update(capabilities=encode_capabilities(granted), ranInstance=self.ran_instance,
                                maximumPayloadBytes=4 * 1024 * 1024, maximumFragmentBytes=32768)
            self.push("setupResponse", response)
        elif name == "subscriptionRequest":
            key = repr(sorted((k, v) for k, v in body.items() if k not in ("dAppIdentifier", "subscriptionTime")))
            response = {"requestId": pdu_id, "dAppIdentifier": body["dAppIdentifier"], "responseCode": "positive"}
            if key in self.refused_keys:
                response.update(responseCode="negative", cause="unsupportedIdentifier", detail=b"gone")
            else:
                if key not in self.keys:
                    self.keys[key] = self.next_subscription_id
                    self.next_subscription_id += 1
                response.update(subscriptionId=self.keys[key], telemetryIdentifierList=body["telemetryIdentifierList"],
                                controlIdentifierList=body["controlIdentifierList"],
                                ranFunctionIdentifier=body["ranFunctionIdentifier"])
                if body["telemetryIdentifierList"]:
                    response["periodicity"] = max(body.get("periodicity", 10_000), 5_000)
            self.push("subscriptionResponse", response)
        elif name == "subscriptionModification":
            self.push("subscriptionResponse", {
                "requestId": pdu_id, "dAppIdentifier": body["dAppIdentifier"], "responseCode": "positive",
                "subscriptionId": body["subscriptionId"], "ranFunctionIdentifier": 10,
                "telemetryIdentifierList": [2], "controlIdentifierList": [],
                "periodicity": body.get("periodicity", 10_000)})
        elif name == "subscriptionDelete":
            known = body["subscriptionId"] in self.keys.values()
            response = {"requestId": pdu_id, "dAppIdentifier": body["dAppIdentifier"], "subscriptionId": body["subscriptionId"],
                        "responseCode": "positive" if known else "negative"}
            if known:
                response["ranFunctionIdentifier"] = 10
            else:
                response.update(cause="notFound", detail=b"no such subscription")
            self.push("subscriptionResponse", response)
        elif name == "dAppControlAction":
            response = {"requestId": pdu_id, "dAppIdentifier": body["dAppIdentifier"],
                        "ranFunctionIdentifier": body["ranFunctionIdentifier"],
                        "controlIdentifier": body["controlIdentifier"], "responseCode": "positive"}
            if body["controlIdentifier"] != 1:
                response.update(responseCode="negative", cause="unsupportedIdentifier", detail=b"unknown control identifier")
                self.push("controlResponse", response)
            elif body.get("requestAck"):
                response["controlOutcome"] = b"done:" + body["actionData"][:8]
                self.push("controlResponse", response)


class FakeAssociation:
    def __init__(self, ran: FakeRan):
        self.ran = ran
        self.connected = True

    def close(self) -> None:
        self.connected = False

    def send(self, message: bytes) -> None:
        if not self.connected:
            raise SctpTransportError("association is closed")
        self.ran.handle(message)

    def receive(self, timeout=None):
        if not self.connected:
            raise SctpTransportError("association is closed")
        if self.ran.inbox:
            return self.ran.inbox.popleft()
        if self.ran.drop:
            self.close()
            raise SctpTransportError(self.ran.drop)
        return None


class OfflineClientCase(unittest.TestCase):
    """A client wired to a FakeRan and a fake clock."""

    @classmethod
    def setUpClass(cls):
        cls.codec = ocudu_e3.load_codec()

    def setUp(self):
        self.ran = FakeRan(self.codec)
        self.clock = FakeTime()
        self.ran.clock = self.clock
        for target, value in (("ocudu_e3.e3ap.SctpAssociation", self.ran.association), ("ocudu_e3.e3ap.time", self.clock)):
            patcher = patch(target, value)
            patcher.start()
            self.addCleanup(patcher.stop)

    def client(self, **kwargs) -> E3Client:
        client = E3Client(codec=self.codec, **kwargs)
        self.addCleanup(client.close)
        return client

    def sent(self, name):
        return [body for _, kind, body in self.ran.received if kind == name]


class ClientNegotiationTests(OfflineClientCase):
    def test_setup_asks_for_the_implemented_capabilities_and_exposes_what_was_granted(self):
        client = self.client()
        setup = client.setup()
        request = self.sent("setupRequest")[0]
        self.assertEqual(decode_capabilities(request["capabilities"]), ALL_GRANTED)
        self.assertEqual(request["dAppInstance"], client.dapp_instance)
        self.assertEqual(len(client.dapp_instance), 16)
        self.assertEqual(setup.capabilities, ALL_GRANTED)
        self.assertEqual(setup.ran_instance, self.ran.ran_instance)
        self.assertEqual(setup.dapp_instance, client.dapp_instance)
        self.assertTrue(client.granted("fragmentation"))

        # The RAN grants less: only what is in both sets is in use.
        self.ran.grant = {"fragmentation", "radioTime"}
        partial = self.client().setup()
        self.assertEqual(partial.capabilities, frozenset({"fragmentation"}))
        self.assertFalse(partial.granted("byReference"))

    def test_an_empty_set_is_still_sent_and_a_root_grammar_peer_sends_nothing(self):
        empty = self.client(capabilities=())
        self.assertEqual(empty.setup().capabilities, frozenset())
        self.assertEqual(self.sent("setupRequest")[-1]["capabilities"], (b"\x00", 1))

        root = self.client(capabilities=None)
        setup = root.setup()
        request = self.sent("setupRequest")[-1]
        self.assertEqual(set(request), set(SETUP_BODY), "a root-grammar peer sends libe3's setup request")
        self.assertIsNone(root.dapp_instance)
        self.assertIsNone(setup.capabilities)
        self.assertIsNone(setup.ran_instance)
        self.assertFalse(root.granted("fragmentation"))
        # ... unless it was given an identity to present.
        named = self.client(capabilities=None, dapp_instance=bytes(range(16)))
        named.setup()
        self.assertEqual(self.sent("setupRequest")[-1]["dAppInstance"], bytes(range(16)))

    def test_capabilities_this_client_does_not_implement_are_never_requested(self):
        for name in ("serviceUpdate", "noSuchFeature"):
            with self.subTest(name), self.assertRaises(ValueError):
                E3Client(codec=self.codec, capabilities={"fragmentation", name})
        with self.assertRaises(ValueError):
            E3Client(codec=self.codec, dapp_instance=b"short")

    def test_setup_accepts_any_version_of_major_one_and_refuses_others(self):
        accepted = {"responseCode": "positive", "dAppIdentifier": 101, "ranIdentifier": b"test"}
        for version, ok in ((None, True), (b"1", True), (b"1.0.0", True), (b"1.7.3", True), (b"10.0", False), (b"2.0.0", False)):
            with self.subTest(version=version):
                client = self.client()
                body = dict(accepted) if version is None else {**accepted, "e3apProtocolVersion": version}
                client._send = Mock()
                client._wait_for = Mock(return_value=(1, "setupResponse", body))
                if ok:
                    self.assertEqual(client.setup().dapp_id, 101)
                else:
                    with self.assertRaises(E3ProtocolError):
                        client.setup()
                    self.assertIsNone(client.dapp_id)
        client = self.client()
        client._send = Mock()
        client._wait_for = Mock(return_value=(1, "setupResponse", {
            "responseCode": "negative", "ranIdentifier": b"test", "cause": "unsupportedProtocolVersion", "detail": b"E3AP 1 only"}))
        with self.assertRaises(E3ProtocolError) as refused:
            client.setup()
        self.assertEqual((refused.exception.cause, refused.exception.detail), ("unsupportedProtocolVersion", "E3AP 1 only"))


class ClientProcedureTests(OfflineClientCase):
    def test_periodicity_is_microseconds_and_the_granted_interval_is_exposed(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(["pusch.crc"], periodicity_us=20_000, subscription_time_s=86_400)
        request = self.sent("subscriptionRequest")[0]
        self.assertEqual((request["periodicity"], request["subscriptionTime"]), (20_000, 86_400))
        self.assertEqual(subscription.granted_periodicity_us, 20_000)
        self.assertEqual(subscription.ran_function_id, 10)
        # The RAN's floor is higher than the request: the subscription says what is applied.
        self.assertEqual(client.subscribe(["pusch.crc"], periodicity_us=0).granted_periodicity_us, 5_000)
        # The millisecond name is gone, loudly: a caller cannot be off by 1000 in silence.
        with self.assertRaises(TypeError):
            client.subscribe(["pusch.crc"], periodicity_ms=20)
        for bad in ({"periodicity_us": 60_000_001}, {"periodicity_us": -1}, {"periodicity_us": 1.5},
                    {"subscription_time_s": 86_401}):
            with self.subTest(bad), self.assertRaises(ValueError):
                client.subscribe(["pusch.crc"], **bad)
        with self.assertRaises(ValueError):
            client.subscribe([])

    def test_a_repeated_request_returns_the_subscription_already_held(self):
        client = self.client()
        client.setup()
        first = client.subscribe(["pusch.crc"], periodicity_us=20_000)
        self.assertIs(client.subscribe(["pusch.crc"], periodicity_us=20_000), first)
        self.assertIsNot(client.subscribe(["pusch.crc"], periodicity_us=30_000), first)
        self.assertEqual(len(client.subscriptions), 2)

    def test_delete_is_confirmed_by_a_subscription_response(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(["pusch.crc"])
        client.unsubscribe(subscription)
        self.assertNotIn(subscription.subscription_id, client.subscriptions)
        with self.assertRaises(E3ProtocolError) as refused:
            client.unsubscribe(77)
        self.assertEqual(refused.exception.cause, "notFound")

    def test_expired_subscription_delete_releases_local_reader(self):
        client = self.client()
        client.setup()
        reader = Mock()
        subscription = Mock(subscription_id=7, region_reader=reader)
        client.subscriptions[7] = subscription
        client._data_channel = Mock()
        client.unsubscribe(7)  # the RAN answers notFound: the subscription expired there
        # The mapping belongs to the data channel, which takes the revocation of the RAN.
        self.assertIsNone(subscription.region_reader)
        client._data_channel.poll.assert_called()
        self.assertNotIn(7, client.subscriptions)

    def test_modification_needs_the_capability_and_updates_the_subscription_in_place(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(["pusch.crc"], periodicity_us=20_000)
        same = client.modify_subscription(subscription, periodicity_us=100_000)
        self.assertIs(same, subscription)
        self.assertEqual(subscription.granted_periodicity_us, 100_000)
        self.assertEqual(self.sent("subscriptionModification")[0],
                         {"dAppIdentifier": 1, "subscriptionId": subscription.subscription_id, "periodicity": 100_000})
        with self.assertRaises(ValueError):
            client.modify_subscription(subscription)
        with self.assertRaises(E3ProtocolError) as unknown:
            client.modify_subscription(99, periodicity_us=1)
        self.assertEqual(unknown.exception.cause, "notFound")

        self.ran.grant = {"fragmentation"}
        other = self.client()
        other.setup()
        held = other.subscribe(["pusch.crc"])
        with self.assertRaises(E3ProtocolError) as refused:
            other.modify_subscription(held, periodicity_us=1)
        self.assertEqual(refused.exception.cause, "invalidRequest")
        with self.assertRaises(E3ProtocolError):
            other.subscribe(["pusch.symbols"], by_reference=True)
        self.assertEqual(len(self.sent("subscriptionModification")), 1, "a refused-locally request is never sent")

    def test_an_indication_read_while_a_control_waits_is_decoded_when_it_is_taken(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(["pusch.crc"])
        record = self.codec.encode("Telemetry-IndicationData", {
            "telemetryId": 2, "cellId": 0, "sequence": u64(9), "routeEpoch": u64(3), "monotonicNs": u64(7),
            "droppedObjects": bytes(8),
            "object": ("puschCrc", {"rnti": 0x4601, "radioSlot": {"sfn": 100, "slot": 3, "numerology": 1}, "crcOk": True})})

        def indication(protocol_data, sequence):
            return {"dAppIdentifier": client.dapp_id, "ranFunctionIdentifier": 10, "protocolData": protocol_data,
                    "subscriptionId": subscription.subscription_id, "telemetryIdentifier": 2, "sequence": u64(sequence)}

        # Two indications are ahead of the control response: a good one, and one whose record cannot be decoded.
        self.ran.push("indicationMessage", indication(record, 1))
        self.ran.push("indicationMessage", indication(b"\xff" * 6, 2))
        with patch("ocudu_e3.e3ap.decode_indication", wraps=ocudu_e3.e3ap.decode_indication) as decode:
            result = client.control(11, 1, b"abc", request_ack=True)
            # The control has its answer and paid for no record on the way.
            self.assertEqual(result.outcome, b"done:abc")
            self.assertEqual(decode.call_count, 0)
            first = client.next_indication(timeout=0.1)
            self.assertEqual(decode.call_count, 1)
        self.assertEqual((first.stream, first.subscription_id, first.sequence), ("pusch.crc", subscription.subscription_id, 9))
        # The record that cannot be decoded fails where the dApp takes it, not in the control.
        with self.assertRaises(Exception):
            client.next_indication(timeout=0.1)
        self.assertEqual(client.pending_indication_drops, 0)

    def test_a_control_gets_one_response_only_when_it_asks_or_is_refused(self):
        client = self.client()
        client.setup()
        # Asked: the single E3-ControlResponse is the result.
        result = client.control(11, 1, b"abc", request_ack=True)
        self.assertTrue(result.positive)
        self.assertEqual(result.outcome, b"done:abc")
        self.assertIs(self.sent("dAppControlAction")[0]["requestAck"], True)
        # Not asked: nothing is awaited, and the control is encoded as it always was.
        self.assertIsNone(client.control(11, 1, b"abc"))
        self.assertNotIn("requestAck", self.sent("dAppControlAction")[1])
        self.assertNotIn("payloadBytes", self.sent("dAppControlAction")[1])
        self.assertFalse(self.ran.inbox)
        # Refused while asking: raised with the RAN's cause.
        with self.assertRaises(E3ProtocolError) as refused:
            client.control(11, 9, b"abc", request_ack=True)
        self.assertEqual(refused.exception.cause, "unsupportedIdentifier")
        # Refused without asking: the call returned; the refusal surfaces when the client next receives.
        seen = []
        client.on_control_response = seen.append
        self.assertIsNone(client.control(11, 9, b"abc"))
        self.assertIsNone(client.next_indication(timeout=0.1))
        self.assertEqual([(r.control_id, r.positive, r.cause, r.detail) for r in seen],
                         [(9, False, "unsupportedIdentifier", "unknown control identifier")])
        self.assertEqual(list(client.control_refusals), seen)
        # ... or at once, when the caller grants it a moment.
        with self.assertRaises(E3ProtocolError):
            client.control(11, 9, b"abc", refusal_grace_s=0.5)
        self.assertIsNone(client.control(11, 1, b"abc", refusal_grace_s=0.5))

    def test_large_controls_are_fragmented_only_when_fragmentation_was_granted(self):
        client = self.client()
        client.setup()
        payload = bytes(range(256)) * 300  # 76800 octets: three fragments
        client.control(11, 1, payload)
        fragments = self.sent("dAppControlAction")
        self.assertEqual([(f["fragmentIndex"], f["fragmentCount"], f["payloadBytes"]) for f in fragments],
                         [(0, 3, 76800), (1, 3, 76800), (2, 3, 76800)])
        self.assertEqual(b"".join(f["actionData"] for f in fragments), payload)
        self.assertEqual(len({pdu_id for pdu_id, kind, _ in self.ran.received if kind == "dAppControlAction"}), 1)

        root = self.client(capabilities=None)
        root.setup()
        with self.assertRaises(E3ProtocolError) as refused:
            root.control(11, 1, payload)
        self.assertEqual(refused.exception.cause, "payloadTooLarge")
        root.control(11, 1, payload[:32768])  # one whole message is the root grammar's
        self.assertNotIn("fragmentCount", self.sent("dAppControlAction")[-1])

    def test_reports_and_release_are_not_answered(self):
        client = self.client()
        client.setup()
        self.assertEqual(client.report(1, b"\x01"), 1)
        self.assertEqual(client.report(1, b"\x01", sequence_id=77), 77)
        self.assertEqual([body["sequenceId"] for body in self.sent("dAppReport")], [1, 77])
        # A report the RAN cannot take is refused with a MessageAck, its only remaining use.
        acks = []
        client.on_ack = lambda pdu_id, body: acks.append((pdu_id, body["cause"]))
        self.ran.push("messageAck", {"requestId": 3, "responseCode": "negative", "cause": "invalidRequest"}, pdu_id=3)
        self.assertIsNone(client.next_indication(timeout=0.1))
        self.assertEqual(acks, [(3, "invalidRequest")])
        client.release()
        self.assertEqual(self.sent("releaseMessage"), [{"dAppIdentifier": 1}])
        self.assertFalse(client.connected)
        self.assertFalse(self.ran.inbox, "nothing was awaited")

    def test_close_and_release_close_shared_readers(self):
        for operation in ("close", "release", "failed_release"):
            with self.subTest(operation=operation):
                client = self.client()
                client.setup()
                reader = Mock()
                client.subscriptions[7] = Mock(region_reader=reader)
                client._data_channel = reader
                if operation == "failed_release":
                    client._send = Mock(side_effect=E3TransportError("peer went away"))
                    client.release()
                else:
                    getattr(client, operation)()
                reader.close.assert_called_once()
                self.assertFalse(client.subscriptions)
                self.assertIsNone(client.dapp_id)

    def test_a_ran_function_is_found_by_its_name_whatever_its_number(self):
        self.ran.functions = FakeRan.function_list(telemetry=42, management=43)
        events_data = self.codec.encode("RanEvents-RanFunctionData", {
            "streams": [{"telemetryId": 6, "name": b"fapi.crc", "trigger": "event", "recordVersion": 1, "hasRnti": True,
                         "slotAligned": False}],
            "cells": [0], "maximumRecordsPerIndication": 64, "queueRecords": 2048})
        self.ran.functions.append({"ranFunctionIdentifier": 44, "telemetryIdentifierList": [6], "controlIdentifierList": [],
                                   "ranFunctionData": events_data, "ranFunctionName": b"E3SM-OCUDU-RAN-EVENTS",
                                   "ranFunctionVersion": b"1.2.0"})
        # A function without a name on a default number of a service model that another function advertises
        # is not that service model.
        self.ran.functions.append({"ranFunctionIdentifier": 17, "telemetryIdentifierList": [1], "controlIdentifierList": [],
                                   "ranFunctionData": b"\x00"})
        client = self.client()
        setup = client.setup()
        self.assertEqual([(f.ran_function_id, f.service_model) for f in setup.ran_functions.values()],
                         [(42, "E3SM-OCUDU-PHY-DATA"), (43, "E3SM-DAPP-MGMT"), (44, "E3SM-OCUDU-RAN-EVENTS"), (17, "")])
        events = client.ran_function("E3SM-OCUDU-RAN-EVENTS")
        self.assertEqual((events.ran_function_id, events.version, events.data["streams"][0]["name"]), (44, "1.2.0", "fapi.crc"))
        self.assertIs(client.ran_function("E3SM-OCUDU-RAN-EVENTS", version="1.2"), events)
        self.assertIsNone(setup.ran_function("E3SM-OCUDU-RAN-EVENTS", version="2"))
        self.assertIs(client.ran_function(events), events)
        self.assertEqual((setup.telemetry.ran_function_id, setup.management.ran_function_id), (42, 43))
        # Every procedure states the number of this RAN for the service model that was named.
        client.subscribe(["pusch.crc"])
        client.subscribe(["fapi.crc"], ran_function="E3SM-OCUDU-RAN-EVENTS")
        client.subscribe([6], ran_function=events)
        client.subscribe([1], ran_function_id=17)
        self.assertEqual([(b["ranFunctionIdentifier"], b["telemetryIdentifierList"]) for b in self.sent("subscriptionRequest")],
                         [(42, [2]), (44, [6]), (44, [6]), (17, [1])])
        client.control("E3SM-DAPP-MGMT", 1, b"\x01", request_ack=True)
        client.report("E3SM-OCUDU-RAN-EVENTS", b"\x02")
        self.assertEqual(self.sent("dAppControlAction")[0]["ranFunctionIdentifier"], 43)
        self.assertEqual(self.sent("dAppReport")[0]["ranFunctionIdentifier"], 44)
        # An indication is read with the service model of its subscription, not with that of a number.
        record = {"header": {"cell": 0, "monotonicNs": u64(5), "sequence": 9, "dropped": u64(0)},
                  "body": ("fapiCrc", {"handle": 1, "rnti": 0x4601, "harqId": 0, "tbCrcStatus": True})}
        payload = self.codec.encode("RanEvents-IndicationData", {"records": [record]})
        self.ran.push("indicationMessage", {"dAppIdentifier": 1, "ranFunctionIdentifier": 44, "protocolData": payload,
                                            "subscriptionId": 2, "telemetryIdentifier": 6, "sequence": u64(1)})
        indication = client.next_indication(timeout=0.1)
        self.assertEqual((indication.stream, indication.records[0]["rnti"], indication.sequence), ("fapi.crc", 0x4601, 1))
        with self.assertRaises(E3ProtocolError) as unknown:
            client.control("E3SM-RC", 1, b"\x01")
        self.assertEqual(unknown.exception.cause, "unsupportedRanFunction")
        with self.assertRaises(ValueError):
            client.subscribe([1], ran_function=17, ran_function_id=17)

    def test_functions_without_a_name_are_known_by_the_default_numbers(self):
        # A root-grammar peer is sent no names: 10 and 11 are then telemetry and management.
        client = self.client(capabilities=None)
        setup = client.setup()
        self.assertEqual([(f.ran_function_id, f.name, f.service_model) for f in setup.ran_functions.values()],
                         [(10, "", "E3SM-OCUDU-PHY-DATA"), (11, "", "E3SM-DAPP-MGMT")])
        client.subscribe(["pusch.crc"])
        self.assertEqual(self.sent("subscriptionRequest")[0]["ranFunctionIdentifier"], 10)
        # Under other numbers nothing says which function is which, and the client does not guess.
        self.ran.functions = FakeRan.function_list(telemetry=42, management=43)
        other = self.client(capabilities=None)
        other.setup()
        with self.assertRaises(E3ProtocolError) as unknown:
            other.subscribe(["pusch.crc"])
        self.assertEqual(unknown.exception.cause, "unsupportedRanFunction")
        other.subscribe([2], ran_function=42)
        self.assertEqual(self.sent("subscriptionRequest")[-1]["ranFunctionIdentifier"], 42)

    def test_xapp_control_is_answered_when_the_ran_asks(self):
        client = self.client()
        client.setup()
        action = {"dAppIdentifier": 1, "ranFunctionIdentifier": 1, "sequenceId": 55, "xAppControlData": b"\xee"}
        seen = []

        def handler(received):
            seen.append(received)
            return b"\x01\x02"

        client.on_xapp_control = handler
        self.ran.push("xAppControlAction", action, pdu_id=40)  # does not ask: no answer
        self.ran.push("xAppControlAction", {**action, "requestAck": True}, pdu_id=41)
        self.assertIsNone(client.next_indication(timeout=0.1))
        self.assertEqual([(a.ran_function_id, a.data, a.sequence_id, a.request_ack) for a in seen],
                         [(1, b"\xee", 55, False), (1, b"\xee", 55, True)])
        responses = [(pdu_id, body) for pdu_id, kind, body in self.ran.received if kind == "controlResponse"]
        self.assertEqual(len(responses), 1)
        self.assertEqual(responses[0][0], 41)
        self.assertEqual(responses[0][1], {"requestId": 41, "dAppIdentifier": 1, "ranFunctionIdentifier": 1,
                                           "controlIdentifier": 1, "responseCode": "positive", "controlOutcome": b"\x01\x02"})
        # A dApp without a handler says so.
        client.on_xapp_control = None
        self.ran.push("xAppControlAction", {**action, "requestAck": True}, pdu_id=43)
        client.next_indication(timeout=0.1)
        negative = [body for pdu_id, kind, body in self.ran.received if kind == "controlResponse" and pdu_id == 43]
        self.assertEqual([(b["responseCode"], b["cause"], b["detail"]) for b in negative],
                         [("negative", "unsupportedRanFunction", b"the dApp handles no xApp control")])
        self.assertFalse(client.xapp_control_errors)

    def test_an_xapp_control_handler_answers_positively_or_negatively_with_outcome_cause_and_detail(self):
        client = self.client()
        client.setup()
        action = {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "sequenceId": 7, "xAppControlData": b"\x01", "requestAck": True}
        answers = iter([
            None,
            b"",
            ocudu_e3.XAppControlAnswer.accept(b"\x0a\x0b"),
            ocudu_e3.XAppControlAnswer.refuse("resourceExhausted", "model not loaded"),
            ocudu_e3.XAppControlAnswer.refuse("invalidRequest", "threshold out of range", outcome=b"\x01\x14"),
            ocudu_e3.XAppControlAnswer(positive=False),
        ])
        client.on_xapp_control = lambda _action: next(answers)
        for pdu_id in range(50, 56):
            self.ran.push("xAppControlAction", action, pdu_id=pdu_id)
        self.assertIsNone(client.next_indication(timeout=0.1))
        head = {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "controlIdentifier": 1}
        self.assertEqual(self.sent("controlResponse"), [
            {**head, "requestId": 50, "responseCode": "positive"},
            {**head, "requestId": 51, "responseCode": "positive"},
            {**head, "requestId": 52, "responseCode": "positive", "controlOutcome": b"\x0a\x0b"},
            {**head, "requestId": 53, "responseCode": "negative", "cause": "resourceExhausted", "detail": b"model not loaded"},
            {**head, "requestId": 54, "responseCode": "negative", "cause": "invalidRequest", "detail": b"threshold out of range",
             "controlOutcome": b"\x01\x14"},
            {**head, "requestId": 55, "responseCode": "negative", "cause": "unspecified", "detail": b""},
        ])
        self.assertFalse(client.xapp_control_errors, "an answer the handler chose is not an error")
        # What an answer may say is checked where it is built, not when it is sent.
        with self.assertRaises(ValueError):
            ocudu_e3.XAppControlAnswer.refuse("noSuchCause")
        with self.assertRaises(ValueError):
            ocudu_e3.XAppControlAnswer(positive=True, detail="fine")
        with self.assertRaises(TypeError):
            ocudu_e3.XAppControlAnswer.accept("text")

    def test_a_failing_xapp_control_handler_answers_negatively_and_does_not_stop_the_receive_loop(self):
        client = self.client()
        client.setup()
        action = {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "sequenceId": 7, "xAppControlData": b"\x01", "requestAck": True}
        failures = iter([
            RuntimeError("model not loaded"),
            E3ProtocolError("refused", "authorizationRejected", "not this xApp", outcome=b"\x09"),
            "a string is not an answer",
            RuntimeError("x" * 600),
        ])

        def handler(_action):
            failure = next(failures)
            if isinstance(failure, Exception):
                raise failure
            return failure

        reported = []
        client.on_xapp_control = handler
        client.on_xapp_control_error = lambda failed, error: reported.append((failed.sequence_id, type(error).__name__))
        for pdu_id in range(60, 64):
            self.ran.push("xAppControlAction", action, pdu_id=pdu_id)
        # One that did not ask is not answered, and its failure is reported all the same.
        failures = iter(list(failures) + [RuntimeError("late")])
        self.ran.push("xAppControlAction", {**action, "requestAck": False, "sequenceId": 8}, pdu_id=64)
        # An indication behind the controls still arrives: the receive loop went on through every failure.
        record = {"telemetryId": 2, "cellId": 0, "sequence": u64(1), "routeEpoch": u64(1), "monotonicNs": u64(1),
                  "droppedObjects": u64(0),
                  "object": ("puschCrc", {"rnti": 0x4601, "radioSlot": {"sfn": 1, "slot": 2, "numerology": 1}, "crcOk": True})}
        client.subscribe(["pusch.crc"])
        self.ran.push("indicationMessage", {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "subscriptionId": 1,
                                            "protocolData": self.codec.encode("Telemetry-IndicationData", record)})
        indication = client.next_indication(timeout=0.1)
        self.assertIsNotNone(indication)
        self.assertEqual(indication.stream, "pusch.crc")
        answers = [(b["requestId"], b["responseCode"], b["cause"], b["detail"], b.get("controlOutcome")) for b in self.sent("controlResponse")]
        self.assertEqual(answers[:2], [
            (60, "negative", "unspecified", b"model not loaded", None),
            (61, "negative", "authorizationRejected", b"refused: not this xApp", b"\x09"),
        ])
        self.assertEqual(answers[2][:3], (62, "negative", "unspecified"))
        self.assertIn(b"not str", answers[2][3])
        self.assertEqual(answers[3], (63, "negative", "unspecified", b"x" * 512, None))
        self.assertEqual(len(answers), 4)
        self.assertEqual(reported, [(7, "RuntimeError"), (7, "E3ProtocolError"), (7, "TypeError"), (7, "RuntimeError"), (8, "RuntimeError")])
        self.assertEqual([type(error).__name__ for _, error in client.xapp_control_errors], [name for _, name in reported])
        self.assertTrue(client.connected)

    def test_an_xapp_control_outcome_that_cannot_travel_is_answered_negatively(self):
        self.ran.grant = {"byReference"}
        client = self.client()
        client.setup()
        client.on_xapp_control = lambda _action: bytes(40000)
        self.ran.push("xAppControlAction", {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "sequenceId": 7,
                                            "xAppControlData": b"\x01", "requestAck": True}, pdu_id=70)
        self.assertIsNone(client.next_indication(timeout=0.1))
        (answer,) = self.sent("controlResponse")
        self.assertEqual((answer["responseCode"], answer["cause"]), ("negative", "payloadTooLarge"))
        self.assertNotIn("controlOutcome", answer)
        self.assertEqual(len(client.xapp_control_errors), 1)


class ReconnectOfflineTests(OfflineClientCase):
    def subscribed(self, **kwargs):
        client = self.client(**kwargs)
        client.setup()
        crc = client.subscribe(["pusch.crc"], periodicity_us=20_000)
        srs = client.subscribe(["srs.channel"], configs=[SubscriptionConfig("srs.channel", minimum_interval_ms=50)])
        return client, crc, srs

    def test_without_a_policy_a_lost_association_is_an_error(self):
        client, _, _ = self.subscribed()
        self.ran.drop = "association closed by peer"
        with self.assertRaises(E3TransportError):
            client.next_indication(timeout=1.0)
        self.assertFalse(client.connected)
        self.assertFalse(client.active)
        with self.assertRaises(E3TransportError):
            client.subscribe(["pusch.crc"])
        self.assertEqual(len(self.ran.connect_times), 1, "one-shot clients never reconnect by themselves")
        self.assertEqual(list(client.indications(timeout=0.1)), [])

    def test_backoff_doubles_from_one_second_to_thirty(self):
        client, crc, srs = self.subscribed(reconnect=True)
        events, losses = [], []
        client.on_reconnect = events.append
        client.on_disconnect = losses.append
        lost_at = self.clock.now
        self.ran.refuse_connects = 6
        self.ran.drop = "association closed by peer"
        self.assertIsNone(client.next_indication(timeout=None))
        self.assertEqual([round(at - lost_at, 3) for at in self.ran.connect_times[1:]], [1, 3, 7, 15, 31, 61, 91])
        self.assertEqual(self.clock.sleeps, [1, 2, 4, 8, 16, 30, 30])
        self.assertEqual(losses, ["association closed by peer"])
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0].attempts, 7)
        self.assertEqual(events[0].reason, "association closed by peer")
        self.assertIs(client.last_reconnect, events[0])
        self.assertTrue(client.connected)

    def test_the_wait_honours_the_callers_timeout(self):
        client, _, _ = self.subscribed(reconnect=ReconnectPolicy(initial_delay_s=5.0, maximum_delay_s=5.0))
        self.ran.drop = "association closed by peer"
        started = self.clock.now
        self.assertIsNone(client.next_indication(timeout=1.0))
        self.assertAlmostEqual(self.clock.now - started, 1.0)
        self.assertFalse(client.connected)
        self.assertTrue(client.active)
        self.assertEqual(len(self.ran.connect_times), 1, "no attempt before the backoff has passed")
        for _ in range(5):
            client.next_indication(timeout=1.0)
        self.assertTrue(client.connected)

    def test_a_restarted_ran_that_renumbers_its_functions_is_subscribed_to_by_name(self):
        client, crc, srs = self.subscribed(reconnect=True)
        numbered = client.subscribe([5], ran_function=10)
        self.ran.functions = FakeRan.function_list(telemetry=52, management=53)
        self.ran.restart()
        self.ran.drop = "association closed by peer"
        client.next_indication(timeout=None)
        requests = self.sent("subscriptionRequest")[-3:]
        # The subscriptions made by name follow the service model; the one made by number keeps its number.
        self.assertEqual([body["ranFunctionIdentifier"] for body in requests], [52, 52, 10])
        self.assertEqual((crc.ran_function_id, srs.ran_function_id, numbered.ran_function_id), (52, 52, 10))

    def test_an_interrupted_dapp_keeps_its_identifiers(self):
        client, crc, srs = self.subscribed(reconnect=True)
        instance, dapp_id, ids = client.dapp_instance, client.dapp_id, (crc.subscription_id, srs.subscription_id)
        self.ran.drop = "association closed by peer"
        client.next_indication(timeout=None)
        event = client.last_reconnect
        setups = self.sent("setupRequest")
        self.assertEqual([body["dAppInstance"] for body in setups], [instance, instance], "one identity per client object")
        self.assertEqual((event.previous_dapp_id, event.dapp_id), (dapp_id, dapp_id))
        self.assertEqual(event.subscriptions, {ids[0]: ids[0], ids[1]: ids[1]})
        self.assertFalse(event.identifiers_changed)
        self.assertIs(event.ran_restarted, False)
        # The same requests went out again, in order.
        requests = self.sent("subscriptionRequest")
        self.assertEqual(requests[2:], requests[:2])

    def test_after_a_ran_restart_callers_are_told_which_identifiers_changed(self):
        decoy = self.client()
        decoy.setup()
        decoy.subscribe(["pusch.crc"])
        client, crc, srs = self.subscribed(reconnect=True)
        self.assertEqual((client.dapp_id, crc.subscription_id, srs.subscription_id), (2, 2, 3))
        self.ran.restart()
        self.ran.drop = "association closed by peer"
        client.next_indication(timeout=None)
        event = client.last_reconnect
        self.assertTrue(event.dapp_id_changed)
        self.assertEqual((event.previous_dapp_id, event.dapp_id), (2, 1))
        self.assertEqual(event.subscriptions, {2: 1, 3: 2})
        self.assertEqual(event.changed_subscriptions, {2: 1, 3: 2})
        self.assertTrue(event.identifiers_changed)
        self.assertIs(event.ran_restarted, True)
        # The objects the caller holds, and the client's table, carry the new identifiers.
        self.assertEqual((client.dapp_id, crc.subscription_id, srs.subscription_id), (1, 1, 2))
        self.assertEqual(client.subscriptions, {1: crc, 2: srs})

    def test_modified_parameters_are_what_is_subscribed_again(self):
        client, crc, _ = self.subscribed(reconnect=True)
        client.modify_subscription(crc, periodicity_us=100_000)
        self.ran.restart()
        self.ran.drop = "association closed by peer"
        client.next_indication(timeout=None)
        self.assertEqual(self.sent("subscriptionRequest")[2]["periodicity"], 100_000)
        self.assertEqual(crc.granted_periodicity_us, 100_000)

    def test_subscriptions_the_ran_no_longer_accepts_or_that_ran_out_are_reported(self):
        client, crc, srs = self.subscribed(reconnect=True)
        timed = client.subscribe(["pusch.symbols"], subscription_time_s=10)
        longer = client.subscribe(["pusch.dmrs_channel"], subscription_time_s=100)
        self.ran.restart()
        self.ran.refused_keys = {repr(sorted((k, v) for k, v in self.sent("subscriptionRequest")[0].items()
                                             if k not in ("dAppIdentifier", "subscriptionTime")))}
        self.clock.now += 30  # the outage outlives the 10 s subscription
        self.ran.drop = "association closed by peer"
        client.next_indication(timeout=None)
        event = client.last_reconnect
        self.assertEqual(list(event.failed), [1])
        self.assertEqual(event.failed[1].cause, "unsupportedIdentifier")
        self.assertEqual(event.expired, [timed.subscription_id])
        self.assertEqual(list(client.subscriptions.values()), [srs, longer])
        self.assertTrue(event.identifiers_changed)
        # The remaining lifetime, not the original one, is asked for again (31 s have passed).
        self.assertEqual(self.sent("subscriptionRequest")[-1]["subscriptionTime"], 69)

    def test_a_release_from_the_ran_is_named_and_reconnected_from(self):
        client, _, _ = self.subscribed()
        self.ran.push("releaseMessage", {"dAppIdentifier": client.dapp_id})
        with self.assertRaises(E3ReleasedError):
            client.next_indication(timeout=1.0)
        self.assertTrue(client.released_by_ran)
        self.assertFalse(client.connected)

        client, _, _ = self.subscribed(reconnect=True)
        self.ran.push("releaseMessage", {"dAppIdentifier": client.dapp_id})
        client.next_indication(timeout=None)
        self.assertEqual(client.last_reconnect.reason, "released by the RAN")
        self.assertFalse(client.released_by_ran, "cleared by the next setup")
        self.assertTrue(client.connected)

    def test_a_bounded_policy_gives_up_and_says_so(self):
        client, _, _ = self.subscribed(reconnect=ReconnectPolicy(maximum_attempts=3))
        self.ran.refuse_connects = 99
        self.ran.drop = "association closed by peer"
        with self.assertRaises(E3TransportError) as gave_up:
            client.next_indication(timeout=None)
        self.assertIn("gave up reconnecting after 3 attempts", str(gave_up.exception))
        self.assertEqual(len(self.ran.connect_times), 1 + 3)
        self.assertFalse(client.active)
        with self.assertRaises(E3TransportError):
            client.next_indication(timeout=1.0)

    def test_a_procedure_restores_the_session_first_and_one_in_flight_is_not_repeated(self):
        client, crc, _ = self.subscribed(reconnect=ReconnectPolicy(initial_delay_s=0.5), timeout=3.0)
        self.ran.drop = "association closed by peer"
        # The control was sent; whether the RAN acted on it is unknown, so it is not sent again.
        with self.assertRaises(E3TransportError):
            client.control(11, 1, b"abc", request_ack=True)
        self.assertEqual(len(self.sent("dAppControlAction")), 1)
        # The next procedure finds the session down, restores it within its timeout, and runs.
        result = client.control(11, 1, b"abc", request_ack=True)
        self.assertEqual(result.outcome, b"done:abc")
        self.assertEqual(client.reconnects, 1)
        # A closed client stays closed.
        client.close()
        with self.assertRaises(E3TransportError):
            client.reconnect()

    def test_reconnect_policy_is_validated(self):
        self.assertEqual([ReconnectPolicy().delay_s(n) for n in range(7)], [1, 2, 4, 8, 16, 30, 30])
        for bad in ({"initial_delay_s": -1}, {"initial_delay_s": 5, "maximum_delay_s": 1}, {"multiplier": 0.5},
                    {"maximum_attempts": 0}):
            with self.subTest(bad), self.assertRaises(ValueError):
                ReconnectPolicy(**bad)


class OfflineCodecTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.codec = ocudu_e3.load_codec()

    def test_a_pdu_without_additions_is_the_libe3_pdu_at_every_id_width(self):
        from ocudu_e3.libe3 import Libe3Codec

        libe3 = Libe3Codec()
        text = {key: value.decode() for key, value in SETUP_BODY.items()}
        for pdu_id in (1, 256, 257, 65536, 65537, 16777216, 16777217, 4294967295):
            for timestamp in (None, 1756800000000000000):
                with self.subTest(pdu_id=pdu_id, timestamp=timestamp):
                    encoded = self.codec.encode_pdu(pdu_id, "setupRequest", SETUP_BODY, timestamp_ns=timestamp)
                    reference = {"id": pdu_id, "msg": ("setupRequest", text)}
                    if timestamp is not None:
                        reference["timestamp"] = timestamp
                    self.assertEqual(encoded, libe3.encode(reference))
                    self.assertEqual(libe3.decode(encoded), reference)
        # With capabilities and an instance, an unpatched libe3 still reads the setup (and skips both).
        encoded = self.codec.encode_pdu(1, "setupRequest", {
            **SETUP_BODY, "capabilities": encode_capabilities(ALL_GRANTED), "dAppInstance": bytes(16)})
        self.assertEqual(libe3.decode(encoded), {"id": 1, "msg": ("setupRequest", text)})

    def test_setup_request_golden_vector(self):
        # Fixed APER bytes for a minimal setup request; changes here mean the wire changed.
        encoded = self.codec.encode_pdu(1, "setupRequest", SETUP_BODY)
        self.assertEqual(encoded.hex(), SETUP_GOLDEN_HEX)
        pdu_id, name, body = self.codec.decode_pdu(encoded)
        self.assertEqual((pdu_id, name), (1, "setupRequest"))
        self.assertEqual(body["dAppName"], b"x")

    def test_setup_request_with_timestamp_golden_vector(self):
        encoded = self.codec.encode_pdu(1, "setupRequest", SETUP_BODY, timestamp_ns=1756800000000000000)
        self.assertEqual(encoded.hex(), SETUP_TS_GOLDEN_HEX)
        pdu_id, timestamp, name, _body = self.codec.decode_pdu_with_timestamp(encoded)
        self.assertEqual((pdu_id, timestamp, name), (1, 1756800000000000000, "setupRequest"))
        _pdu_id, _name, _body = self.codec.decode_pdu(encoded)  # 3-tuple API still works

    def test_capabilities_are_written_with_the_fewest_bits_as_the_ran_writes_them(self):
        # The agent (lib/dapp/e3/e3ap_asn1_codec.cpp) writes the bits up to the highest set one,
        # at least one. asn1tools strips trailing zero bits of a named-bit BIT STRING by itself
        # (X.691 16.2 permits it); encode_capabilities does not depend on that, and this pins both.
        cases = {
            (): ((b"\x00", 1), "0000"),
            ("fragmentation",): ((b"\x80", 1), "0080"),
            ("byReference",): ((b"\x40", 2), "0440"),
            ("fragmentation", "byReference", "subscriptionModification"): ((b"\xc8", 5), "10c8"),
            ("serviceUpdate",): ((b"\x04", 6), "1404"),
        }
        for names, (value, wire) in cases.items():
            with self.subTest(names):
                self.assertEqual(encode_capabilities(names), value)
                self.assertEqual(self.codec.encode("E3-Capabilities", value).hex(), wire)
                self.assertEqual(decode_capabilities(self.codec.decode("E3-Capabilities", bytes.fromhex(wire))), frozenset(names))
        # A longer string with trailing zeros is the same set, and asn1tools trims it to the same octets.
        self.assertEqual(self.codec.encode("E3-Capabilities", (b"\xc8\x00", 16)).hex(), "10c8")
        # Bits beyond the ones this client knows are ignored, not an error.
        self.assertEqual(decode_capabilities((b"\x80\x01", 16)), frozenset({"fragmentation"}))
        with self.assertRaises(ValueError):
            encode_capabilities(["ocuduProfile"])

    def test_additions_match_the_cpp_golden_vectors(self):
        """asn1tools writes the additions a second ASN.1 tool could plausibly get wrong exactly as
        asn1c does: a named BIT STRING (E3-Capabilities), an OBJECT IDENTIFIER (ranFunctionOid) and a
        CHOICE with a NULL alternative behind an extension marker (E3-TimeTarget). The same octets
        are pinned for the C++ codec in tests/unittests/dapp/e3ap_codec_test.cpp
        (shared_grammar_additions_match_the_python_golden_vectors); no workaround is needed."""
        instance = bytes(range(16))
        function = {"ranFunctionIdentifier": 10, "telemetryIdentifierList": [1], "controlIdentifierList": [],
                    "ranFunctionData": b"\x01", "ranFunctionName": b"OCUDU-TELEMETRY-SM", "ranFunctionVersion": b"1.0.0",
                    "ranFunctionOid": "1.3.6.1.4.1.53148.1.1.2.10"}
        control = {"dAppIdentifier": 7, "ranFunctionIdentifier": 11, "controlIdentifier": 1, "actionData": b"\xaa",
                   "requestAck": True, "validitySlots": 5}
        cases = [
            ("setupRequest", {**SETUP_BODY, "dAppInstance": instance,
                              "capabilities": encode_capabilities(["fragmentation", "byReference", "subscriptionModification"])},
             "00000480312e302e3000780030007603800210c810000102030405060708090a0b0c0d0e0f"),
            ("setupRequest", {**SETUP_BODY, "capabilities": encode_capabilities(())},
             "00000480312e302e300078003000760300020000"),
            ("setupResponse", {"requestId": 1, "responseCode": "positive", "ranIdentifier": b"r",
                               "e3apProtocolVersion": b"1.0.0", "dAppIdentifier": 7, "ranFunctionList": [function],
                               "capabilities": encode_capabilities(["fragmentation", "serviceUpdate"]),
                               "ranInstance": instance, "maximumPayloadBytes": 4194304, "maximumFragmentBytes": 32768},
             "00000f8000007220312e302e300006030009000100000000010105c013444f435544552d54454c454d455452592d534d0620312e302e300d0c2b06010401839f1c0101020a0c7802148410000102030405060708090a0b0c0d0e0f04803fffff027fff"),
            ("dAppControlAction", {**control, "targetTime": ("next", None)},
             "0000340006000a00000000aa0b1801800100020005"),
            ("dAppControlAction", {**control, "targetTime": ("absolute", {"frame": 1023, "slot": 19, "slotsPerFrame": 20, "cell": 3})},
             "0000340006000a00000000aa0b180180092203ff001300130003020005"),
            ("dAppControlAction", {**control, "targetTime": ("relativeSlots", 20480)},
             "0000340006000a00000000aa0b18018003404fff020005"),
        ]
        for name, body, golden in cases:
            with self.subTest(name=name, golden=golden[:24]):
                self.assertEqual(self.codec.encode_pdu(1, name, body).hex(), golden)
                self.assertEqual(self.codec.decode_pdu(bytes.fromhex(golden)), (1, name, body))

    def test_additions_of_every_kind_round_trip(self):
        function = {"ranFunctionIdentifier": 10, "telemetryIdentifierList": [1], "controlIdentifierList": [],
                    "ranFunctionData": b"\x01", "ranFunctionName": b"OCUDU-TELEMETRY-SM", "ranFunctionVersion": b"1.0.0",
                    "ranFunctionOid": "1.3.6.1.4.1.53148.1.1.2.10"}
        radio_time = {"frame": 1023, "slot": 639, "slotsPerFrame": 640, "hyperFrame": 7, "utc": u64(1756800000000000000), "cell": 3}
        messages = {
            "setupResponse": {"requestId": 1, "responseCode": "positive", "ranIdentifier": b"r", "ranFunctionList": [function],
                              "capabilities": (b"\xc8", 5), "ranInstance": bytes(range(16)), "maximumPayloadBytes": 16777216,
                              "maximumFragmentBytes": 32768, "dataChannel": {"path": b"@ocudu-e3", "token": bytes(16)}},
            "subscriptionRequest": {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "telemetryIdentifierList": [1],
                                    "controlIdentifierList": [], "periodicity": 60000000, "subscriptionTime": 86400,
                                    "subscriptionData": b"\x00", "deliveryMode": "byReference", "minimumByReferenceBytes": 0,
                                    "timeAlignment": {"everyNSlots": 10240, "phase": 10239, "cell": 65535}},
            "subscriptionModification": {"dAppIdentifier": 1, "subscriptionId": 2, "periodicity": 0, "deliveryMode": "inBand"},
            "serviceUpdate": {"dAppIdentifier": 1, "ranFunctionList": [function], "removedRanFunctions": [11]},
            "indicationMessage": {"dAppIdentifier": 1, "ranFunctionIdentifier": 10, "protocolData": b"\x01", "subscriptionId": 2,
                                  "telemetryIdentifier": 1, "sequence": u64(9), "fragmentIndex": 65535, "fragmentCount": 65536,
                                  "payloadBytes": 16777216, "radioTime": radio_time},
            "controlResponse": {"requestId": 1, "dAppIdentifier": 1, "ranFunctionIdentifier": 11, "controlIdentifier": 1,
                                "responseCode": "negative", "cause": "targetTimeMissed", "appliedTime": radio_time},
        }
        for target in (("next", None), ("absolute", radio_time), ("relativeSlots", 20480)):
            messages[f"dAppControlAction {target[0]}"] = {
                "dAppIdentifier": 1, "ranFunctionIdentifier": 11, "controlIdentifier": 1, "actionData": b"\x01",
                "requestAck": True, "targetTime": target, "validitySlots": 1048575}
        for name, body in messages.items():
            with self.subTest(name):
                kind = name.split()[0]
                encoded = self.codec.encode_pdu(7, kind, body)
                self.assertEqual(self.codec.decode_pdu(encoded), (7, kind, body))

    def test_tensor_descriptor_round_trip(self):
        from ocudu_e3.shared_region import TensorDescriptor, PosixSharedLocation, AcceleratorIpcLocation

        body = {
            "memoryDomain": "posixShared",
            "location": ("posixShared", {"regionName": b"e3r-1", "rowIndex": 1, "byteOffset": (128).to_bytes(8, "big")}),
            "byteLength": (734208).to_bytes(8, "big"),
            "generation": (4).to_bytes(8, "big"),
            "elementType": "complexFp32",
            "dimensions": [4, 14, 3276],
        }
        encoded = self.codec.encode("E3-TensorDescriptor", body)
        descriptor = TensorDescriptor.from_asn(self.codec.decode("E3-TensorDescriptor", encoded))
        self.assertIsInstance(descriptor.location, PosixSharedLocation)
        self.assertEqual(descriptor.location.row_index, 1)
        self.assertEqual(descriptor.byte_length, 734208)
        self.assertEqual(descriptor.dimensions, [4, 14, 3276])
        gpu = {
            "memoryDomain": "acceleratorIpcExport",
            "location": ("acceleratorIpc", {"deviceOrdinal": 0, "allocationId": (9).to_bytes(8, "big"), "memoryHandle": bytes(range(64)), "byteOffset": (0).to_bytes(8, "big")}),
            "byteLength": (16).to_bytes(8, "big"),
            "generation": (2).to_bytes(8, "big"),
        }
        descriptor = TensorDescriptor.from_asn(self.codec.decode("E3-TensorDescriptor", self.codec.encode("E3-TensorDescriptor", gpu)))
        self.assertIsInstance(descriptor.location, AcceleratorIpcLocation)
        self.assertEqual(descriptor.location.memory_handle, bytes(range(64)))
        self.assertIsNone(descriptor.location.ready_event_handle)

    def test_telemetry_indication_round_trip(self):
        payload = self.codec.encode(
            "Telemetry-IndicationData",
            {
                "telemetryId": 1,
                "cellId": 0,
                "sequence": (9).to_bytes(8, "big"),
                "routeEpoch": (3).to_bytes(8, "big"),
                "monotonicNs": (7).to_bytes(8, "big"),
                "droppedObjects": bytes(8),
                "object": (
                    "puschSymbols",
                    {
                        "rnti": 0x4601,
                        "radioSlot": {"sfn": 100, "slot": 3, "numerology": 1},
                        "nofPrb": 2,
                        "nofDataSymbols": 1,
                        "nofLayers": 1,
                        "modulationBits": 2,
                        "sinrDb": 12.5,
                        "equalizedSymbols": struct.pack("<4f", 1.0, -1.0, 0.5, 0.25),
                    },
                ),
            },
        )
        indication = ocudu_e3.decode_indication(self.codec, payload)
        self.assertEqual(indication.stream, "pusch.symbols")
        self.assertEqual(indication.sequence, 9)
        record = indication.record
        self.assertIsInstance(record, PuschSymbolsRecord)
        self.assertEqual(record.sinr_db, 12.5)
        self.assertIsNone(record.epre_db)
        samples = list(record.samples())
        self.assertEqual(len(samples), 2)
        self.assertAlmostEqual(complex(samples[0]).real, 1.0)
        self.assertAlmostEqual(complex(samples[1]).imag, 0.25)

    def test_pusch_crc_record_carries_the_code_block_count_when_the_decoder_reports_it(self):
        base = {"telemetryId": 2, "cellId": 0, "sequence": u64(1), "routeEpoch": u64(1), "monotonicNs": u64(1),
                "droppedObjects": u64(0)}
        body = {"rnti": 0x4601, "radioSlot": {"sfn": 1, "slot": 2, "numerology": 1}, "crcOk": False}
        without = self.codec.encode("Telemetry-IndicationData", {**base, "object": ("puschCrc", body)})
        self.assertIsNone(ocudu_e3.decode_indication(self.codec, without).record.nof_codeblocks)
        with_count = self.codec.encode(
            "Telemetry-IndicationData", {**base, "object": ("puschCrc", {**body, "nofCodeblocks": 37})})
        record = ocudu_e3.decode_indication(self.codec, with_count).record
        self.assertIsInstance(record, PuschCrcRecord)
        self.assertEqual(record.nof_codeblocks, 37)
        self.assertFalse(record.crc_ok)

    def test_store_metadata_layout_matches_the_host_records(self):
        header = struct.pack("<IHHQ", 0x3345544F, 1, 2, 123)
        body = struct.pack("<HHBBB3x", 0x4601, 10, 5, 1, 1)
        record = decode_store_publication(0x00020002, header + body, b"\x01")
        self.assertIsInstance(record, PuschCrcRecord)
        self.assertEqual(record.rnti, 0x4601)
        self.assertEqual(record.radio_slot.sfn, 10)
        self.assertTrue(record.crc_ok)
        with self.assertRaises(ValueError):
            decode_store_publication(0x00020002, header[:-1], b"\x01")
        # A sensing publication of the store is no telemetry record: E3SM-ISAC serves it.
        with self.assertRaises(ValueError):
            decode_store_publication(0x00010001, b"OCC3", b"\x00" * 16)


    def test_store_metadata_layout_matches_the_host_records(self):
        header = struct.pack("<IHHQ", 0x3345544F, 1, 2, 123)
        body = struct.pack("<HHBBB3x", 0x4601, 10, 5, 1, 1)
        record = decode_store_publication(0x00020002, header + body, b"\x01")
        self.assertIsInstance(record, PuschCrcRecord)
        self.assertEqual(record.rnti, 0x4601)
        self.assertEqual(record.radio_slot.sfn, 10)
        self.assertTrue(record.crc_ok)
        with self.assertRaises(ValueError):
            decode_store_publication(0x00020002, header[:-1], b"\x01")
        # A sensing publication of the store is no telemetry record: E3SM-ISAC serves it.
        with self.assertRaises(ValueError):
            decode_store_publication(0x00010001, b"OCC3", b"\x00" * 16)


def live(cls):
    return unittest.skipUnless(SERVER, "set OCUDU_E3AP_TEST_SERVER or pass --server to run live tests")(cls)


class LiveCase(unittest.TestCase):
    def new_client(self, port=None, **kwargs) -> E3Client:
        kwargs.setdefault("dapp_name", "python-test")
        kwargs.setdefault("timeout", 5.0)
        client = E3Client("127.0.0.1", port or self.agent.port, **kwargs)
        self.addCleanup(client.close)
        return client

    def exchange(self, client: E3Client, name: str, body: dict, answer: str) -> dict:
        """Send one hand-built PDU and return the body of the agent's answer to it."""
        pdu_id = client._take_id()
        client._send(pdu_id, name, body)
        return client._wait_for(lambda i, n, b: n == answer and b.get("requestId") == pdu_id, 5.0)[2]

    def collect(self, client: E3Client, wanted: int, seconds: float = 8.0, stream=None):
        seen = []
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline and len(seen) < wanted:
            indication = client.next_indication(timeout=0.5)
            if indication is not None and (stream is None or indication.stream == stream):
                seen.append(indication)
        return seen


@live
class LiveAgentTests(LiveCase):
    agent: TestAgent

    @classmethod
    def setUpClass(cls):
        if not sctp_available():
            raise unittest.SkipTest("this kernel cannot open an SCTP association over loopback")
        cls.agent = TestAgent(SERVER)
        cls.agent.start()

    @classmethod
    def tearDownClass(cls):
        cls.agent.cleanup()

    def client(self, **kwargs) -> E3Client:
        return self.new_client(**kwargs)

    # -- setup -------------------------------------------------------------
    def test_setup_grants_the_requested_capabilities_and_names_the_ran_functions(self):
        client = self.client()
        setup = client.setup()
        self.assertEqual(setup.ran_identifier, "ocudu-e3-test-agent")
        self.assertEqual(setup.protocol_version, "1.0.0")
        self.assertEqual(setup.capabilities, ALL_GRANTED)
        self.assertEqual(len(setup.ran_instance), 16)
        self.assertEqual(setup.maximum_fragment_bytes, 32768)
        self.assertGreaterEqual(setup.maximum_payload_bytes, 1024 * 1024)
        self.assertEqual(setup.dapp_instance, client.dapp_instance)
        names = {stream.name for stream in setup.telemetry.streams}
        self.assertEqual(names, set(ocudu_e3.TELEMETRY_IDS))
        self.assertEqual(setup.management.schema_module, "E3SM-OCUDU-DAPP-MGMT-V1")
        self.assertEqual(setup.management.control_ids, [1])
        self.assertEqual(setup.telemetry.control_ids, [])
        self.assertEqual(setup.management.telemetry_ids, [])
        # Name and version of each service model (additions of the shared grammar). This agent
        # states no object identifier yet; when it does it must be a dotted OID (the encoding
        # itself is pinned against the C++ codec in OfflineCodecTests).
        self.assertEqual((setup.telemetry.name, setup.telemetry.version), ("E3SM-OCUDU-PHY-DATA", "1.0.0"))
        self.assertEqual((setup.management.name, setup.management.version), ("E3SM-DAPP-MGMT", "1.0.0"))
        for function in (setup.telemetry, setup.management):
            if function.oid is not None:
                self.assertRegex(function.oid, r"^[0-2](\.\d+)+$")
        # Another client of the same process is another dApp instance, and the RAN is the same one.
        other = self.client()
        self.assertNotEqual(other.dapp_instance, client.dapp_instance)
        self.assertEqual(other.setup().ran_instance, setup.ran_instance)

    def test_an_empty_capability_set_is_answered_with_an_empty_grant(self):
        setup = self.client(capabilities=()).setup()
        self.assertEqual(setup.capabilities, frozenset())
        self.assertEqual(len(setup.ran_instance), 16, "present-but-empty still means the shared grammar")
        self.assertEqual(setup.telemetry.name, "E3SM-OCUDU-PHY-DATA")

    def test_a_partial_request_is_granted_as_asked(self):
        client = self.client(capabilities={"fragmentation"})
        self.assertEqual(client.setup().capabilities, frozenset({"fragmentation"}))
        with self.assertRaises(E3ProtocolError):
            client.subscribe(["pusch.symbols"], by_reference=True)
        # The agent agrees: by-reference without the capability is an invalid request.
        refused = self.exchange(client, "subscriptionRequest", {
            "dAppIdentifier": client.dapp_id, "ranFunctionIdentifier": 10, "telemetryIdentifierList": [1],
            "controlIdentifierList": [], "deliveryMode": "byReference"}, "subscriptionResponse")
        self.assertEqual((refused["responseCode"], refused["cause"]), ("negative", "invalidRequest"))
        refused = self.exchange(client, "subscriptionModification", {
            "dAppIdentifier": client.dapp_id, "subscriptionId": 1, "periodicity": 5}, "subscriptionResponse")
        self.assertEqual((refused["responseCode"], refused["cause"]), ("negative", "invalidRequest"))

    def test_version_text_of_major_one_is_accepted_and_others_are_refused(self):
        with patch("ocudu_e3.e3ap.E3AP_PROTOCOL_VERSION", "1.7"):
            self.assertEqual(self.client().setup().protocol_version, "1.0.0")
        with patch("ocudu_e3.e3ap.E3AP_PROTOCOL_VERSION", "2.0.0"):
            client = self.client()
            with self.assertRaises(E3ProtocolError) as refused:
                client.setup()
            self.assertEqual(refused.exception.cause, "unsupportedProtocolVersion")
            # A refused setup binds nothing: the same association may try again.
        with patch("ocudu_e3.e3ap.E3AP_PROTOCOL_VERSION", "1"):
            self.assertGreaterEqual(client.setup().dapp_id, 1)
        with self.assertRaises(E3ProtocolError) as twice:
            client.setup()
        self.assertEqual(twice.exception.cause, "setupAlreadyComplete")

    def test_a_root_grammar_client_is_sent_only_what_libe3_declares(self):
        client = self.client(capabilities=None)
        setup = client.setup()
        self.assertIsNone(setup.capabilities)
        self.assertIsNone(setup.ran_instance)
        self.assertEqual((setup.telemetry.name, setup.telemetry.version, setup.telemetry.oid), ("", "", None))
        self.assertEqual(len(setup.telemetry.streams), len(ocudu_e3.TELEMETRY_IDS), "ranFunctionData is root content")
        # libe3 0.4+ has the granted interval and the function on the subscription response.
        subscription = client.subscribe(["pusch.crc", "pusch.symbols"], periodicity_us=20_000)
        self.assertEqual(subscription.granted_periodicity_us, 20_000)
        self.assertEqual(subscription.ran_function_id, 10)
        # Indications carry no additions, and an object above one message is not representable:
        # the 59904-octet symbol records never arrive, the small CRC records do.
        raw = []
        dispatch = client._dispatch_indication
        client._dispatch_indication = lambda body: (raw.append(set(body)), dispatch(body))[1]
        seen = self.collect(client, 20)
        self.assertEqual({indication.stream for indication in seen}, {"pusch.crc"})
        self.assertEqual(set().union(*raw), {"dAppIdentifier", "ranFunctionIdentifier", "protocolData"})
        # Controls and their single response are root messages; so is the delete's confirmation.
        self.assertEqual(client.health()["code"], "success")
        client.unsubscribe(subscription)
        with self.assertRaises(E3ProtocolError):
            client.modify_subscription(1, periodicity_us=1)

    def test_a_libe3_grammar_peer_at_large_ids_reads_every_answer(self):
        """A peer that knows only libe3's own grammar: it decodes what the agent sends, and the
        shared grammar reads the same fields from those octets and no others, so the agent sent
        that peer nothing libe3 does not declare. (The octets need not be the ones libe3 would
        write: a type with more declared additions has a longer presence bitmap, which a peer
        with fewer skips; tests/unittests/dapp/e3ap_libe3_vectors.inc pins that difference.)"""
        from ocudu_e3.libe3 import load_libe3_codec

        libe3 = load_libe3_codec()
        shared = ocudu_e3.load_codec()
        for pdu_id in (257, 65537, 4294967295):
            with self.subTest(pdu_id=pdu_id), socket.socket(socket.AF_INET, socket.SOCK_STREAM, socket.IPPROTO_SCTP) as peer:
                peer.settimeout(3)
                peer.connect(("127.0.0.1", self.agent.port))
                body = {"e3apProtocolVersion": b"1.0.0", "dAppName": b"libe3-peer", "dAppVersion": b"0", "vendor": b"v"}
                peer.sendall(libe3.encode("E3-PDU", {"id": pdu_id, "msg": ("setupRequest", body)}))
                answer = peer.recv(65536)
                decoded = libe3.decode("E3-PDU", answer)
                kind, response = decoded["msg"]
                self.assertEqual(kind, "setupResponse")
                self.assertEqual(response["responseCode"], "positive")
                self.assertEqual(response["requestId"], pdu_id)
                self.assertEqual(shared.decode("E3-PDU", answer), decoded)
                self.assertEqual(libe3.encode("E3-PDU", decoded), answer, "a response without additions is libe3's octets")
                dapp_id = response["dAppIdentifier"]
                peer.sendall(libe3.encode("E3-PDU", {"id": pdu_id, "msg": ("subscriptionRequest", {
                    "dAppIdentifier": dapp_id, "ranFunctionIdentifier": 10, "telemetryIdentifierList": [2],
                    "controlIdentifierList": [], "periodicity": 50_000})}))
                granted = None
                for _ in range(50):
                    answer = peer.recv(65536)
                    decoded = libe3.decode("E3-PDU", answer)
                    self.assertEqual(shared.decode("E3-PDU", answer), decoded)
                    if decoded["msg"][0] == "indicationMessage":
                        self.assertEqual(libe3.encode("E3-PDU", decoded), answer)
                    if decoded["msg"][0] == "subscriptionResponse":
                        granted = decoded["msg"][1]
                        break
                self.assertEqual((granted["responseCode"], granted["periodicity"], granted["ranFunctionIdentifier"]),
                                 ("positive", 50_000, 10))
                peer.sendall(libe3.encode("E3-PDU", {"id": 5, "msg": ("releaseMessage", {"dAppIdentifier": dapp_id})}))

    def test_agent_stamps_pdus_with_the_realtime_clock(self):
        before = time.time_ns()
        client = self.client()
        client.setup()
        self.assertIsNotNone(client.last_agent_timestamp_ns)
        self.assertGreaterEqual(client.last_agent_timestamp_ns, before)
        self.assertLessEqual(client.last_agent_timestamp_ns, time.time_ns())

    # -- subscriptions -----------------------------------------------------
    def test_periodicity_is_microseconds_and_the_ran_states_what_it_applies(self):
        client = self.client()
        client.setup()
        crc = client.subscribe(["pusch.crc"], periodicity_us=200_000)
        self.assertEqual(crc.granted_periodicity_us, 200_000)
        self.assertEqual((crc.ran_function_id, crc.telemetry_ids, crc.control_ids), (10, [2], []))
        # 200 000 us is five a second per RNTI (two RNTIs here), not five thousand: count them.
        self.collect(client, 1)
        started = time.monotonic()
        count = len(self.collect(client, 1000, seconds=2.0))
        rate = count / (time.monotonic() - started)
        self.assertGreater(rate, 4)
        self.assertLess(rate, 25, "a millisecond reading of the field would give ~200/s")
        # A per-stream interval in the service model's data (milliseconds there) overrides it,
        # and the grant is the largest interval over the streams.
        mixed = client.subscribe(["pusch.crc", "srs.channel"], periodicity_us=10_000,
                                 configs=[SubscriptionConfig("srs.channel", minimum_interval_ms=50)])
        self.assertEqual(mixed.granted_periodicity_us, 50_000)
        self.assertNotEqual(mixed.subscription_id, crc.subscription_id)
        # The bounds of the field, through asn1c.
        self.assertEqual(client.subscribe(["pusch.crc"], periodicity_us=60_000_000, subscription_time_s=86_400)
                         .granted_periodicity_us, 60_000_000)
        every = client.subscribe(["pusch.crc"], periodicity_us=0)
        self.assertIsNotNone(every.granted_periodicity_us)
        self.assertLess(every.granted_periodicity_us, 200_000)

    def test_a_repeated_request_returns_the_same_subscription(self):
        client = self.client()
        client.setup()
        first = client.subscribe(["pusch.crc"], periodicity_us=20_000)
        self.assertIs(client.subscribe(["pusch.crc"], periodicity_us=20_000, subscription_time_s=60), first)
        other = client.subscribe(["pusch.crc"], periodicity_us=30_000)
        self.assertNotEqual(other.subscription_id, first.subscription_id)
        self.assertEqual(len(client.subscriptions), 2)

    def test_a_subscription_is_modified_in_place(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(["pusch.crc"], periodicity_us=0)
        subscription_id = subscription.subscription_id
        self.assertGreater(len(self.collect(client, 60, seconds=3.0)), 30, "full rate before the change")
        self.assertIs(client.modify_subscription(subscription, periodicity_us=500_000), subscription)
        self.assertEqual(subscription.subscription_id, subscription_id)
        self.assertEqual(subscription.granted_periodicity_us, 500_000)
        self.collect(client, 1000, seconds=0.5)  # what was already published under the old interval
        self.assertLess(len(self.collect(client, 1000, seconds=2.0)), 15, "two a second per RNTI after it")
        # Parameters equal to another live subscription of the dApp are refused, not merged.
        other = client.subscribe(["pusch.crc"], periodicity_us=70_000)
        with self.assertRaises(E3ProtocolError) as duplicate:
            client.modify_subscription(subscription, periodicity_us=70_000)
        self.assertEqual(duplicate.exception.cause, "duplicate")
        self.assertEqual(subscription.granted_periodicity_us, 500_000, "a refused change changes nothing")
        client.unsubscribe(other)
        # Service-model parameters change the same way: an RNTI filter, here.
        client.modify_subscription(subscription, periodicity_us=0,
                                   configs=[SubscriptionConfig("pusch.crc", rnti_filter=[0x4602])])
        self.collect(client, 1000, seconds=0.5)
        after = self.collect(client, 20, seconds=3.0)
        self.assertEqual({indication.record.rnti for indication in after}, {0x4602})
        gone = self.exchange(client, "subscriptionModification", {
            "dAppIdentifier": client.dapp_id, "subscriptionId": 65535, "periodicity": 1}, "subscriptionResponse")
        self.assertEqual((gone["responseCode"], gone["cause"]), ("negative", "notFound"))

    def test_delete_is_confirmed_by_a_subscription_response_and_refusals_carry_causes(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(["pusch.crc"])
        confirmed = self.exchange(client, "subscriptionDelete", {
            "dAppIdentifier": client.dapp_id, "subscriptionId": subscription.subscription_id}, "subscriptionResponse")
        self.assertEqual((confirmed["responseCode"], confirmed["subscriptionId"], confirmed["ranFunctionIdentifier"]),
                         ("positive", subscription.subscription_id, 10))
        # Gone at the RAN, still known here: unsubscribe() tidies up; an unknown one is an error.
        client.unsubscribe(subscription)
        self.assertFalse(client.subscriptions)
        with self.assertRaises(E3ProtocolError) as missing:
            client.unsubscribe(4321)
        self.assertEqual(missing.exception.cause, "notFound")
        for request, cause in (
            ({"telemetries": [999]}, "unsupportedIdentifier"),
            ({"telemetries": [1], "ran_function_id": 77}, "unsupportedRanFunction"),
            ({"telemetries": [1], "controls": [1]}, "unsupportedIdentifier"),
            ({"controls": [1], "ran_function_id": 11, "subscription_data": b"\x00"}, "invalidRequest"),
        ):
            with self.subTest(request), self.assertRaises(E3ProtocolError) as refused:
                client.subscribe(request.pop("telemetries", ()), **request)
            self.assertEqual(refused.exception.cause, cause)
            self.assertTrue(refused.exception.detail)
        # Slot alignment is declared and decodes, and is refused until radioTime is implemented.
        aligned = self.exchange(client, "subscriptionRequest", {
            "dAppIdentifier": client.dapp_id, "ranFunctionIdentifier": 10, "telemetryIdentifierList": [2],
            "controlIdentifierList": [], "timeAlignment": {"everyNSlots": 10240, "phase": 10239, "cell": 0}},
            "subscriptionResponse")
        self.assertEqual((aligned["responseCode"], aligned["cause"]), ("negative", "invalidRequest"))

    def test_a_control_only_subscription_to_the_management_function_has_no_streams(self):
        client = self.client()
        client.setup()
        subscription = client.subscribe(controls=[1], ran_function_id=11)
        self.assertEqual((subscription.ran_function_id, subscription.telemetry_ids, subscription.control_ids), (11, [], [1]))
        self.assertIsNone(subscription.granted_periodicity_us)
        client.unsubscribe(subscription)

    def test_large_objects_arrive_in_fragments_and_small_ones_whole(self):
        client = self.client()
        client.setup()
        raw = []
        dispatch = client._dispatch_indication
        client._dispatch_indication = lambda body: (raw.append(body), dispatch(body))[1]
        client.subscribe(["pusch.symbols", "pusch.crc"])
        seen = {}
        for indication in self.collect(client, 40):
            seen.setdefault(indication.stream, indication)
        self.assertEqual(set(seen), {"pusch.symbols", "pusch.crc"})
        self.assertEqual(len(seen["pusch.symbols"].record.equalized_symbols), 52 * 12 * 12 * 8)
        whole = [body for body in raw if body["telemetryIdentifier"] == 2]
        parts = [body for body in raw if body["telemetryIdentifier"] == 1]
        self.assertTrue(all("fragmentCount" not in body and "payloadBytes" not in body and "fragmentIndex" not in body
                            for body in whole), "a whole payload carries no fragment field at all")
        self.assertTrue(all(body["fragmentCount"] >= 2 and body["payloadBytes"] > 32768 for body in parts))
        self.assertTrue(all({"subscriptionId", "sequence"} <= set(body) for body in raw))

    def test_by_reference_subscription_delivers_tensors_through_shared_memory(self):
        with self.client() as client:
            client.setup()
            subscription = client.subscribe(
                ["pusch.symbols"], configs=[SubscriptionConfig("pusch.symbols", minimum_interval_ms=0)],
                by_reference=True, minimum_by_reference_bytes=256,
            )
            self.assertIsNotNone(subscription.shared_region)
            self.assertIsNotNone(subscription.region_reader)
            self.assertEqual(subscription.shared_region.memory_domain, "sharedFd")
            # The region has no name in a file system: its descriptor came on the data channel.
            self.assertFalse(os.path.exists("/dev/shm/" + subscription.shared_region.region_name))
            self.assertTrue(client.setup_result.granted("dataChannel"))
            self.assertGreaterEqual(subscription.shared_region.nof_rows, 1)
            seen = None
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                indication = client.next_indication(timeout=1.0)
                if indication is None:
                    continue
                if isinstance(indication.record, PuschSymbolsRecord) and indication.by_reference is not None:
                    seen = indication
                    break
            self.assertIsNotNone(seen, "no by-reference PUSCH symbol indication within 10 s")
            self.assertEqual(seen.by_reference.element_type, "complexFp32")
            self.assertEqual(seen.by_reference.byte_length, len(seen.record.equalized_symbols))
            self.assertGreater(len(seen.record.equalized_symbols), 256)
            # The row header agrees with the descriptor and the record.
            row = subscription.region_reader.row_header(seen.by_reference.location.row_index)
            self.assertEqual(row["generation"] % 2, 0)
            self.assertEqual(row["telemetry_id"], seen.telemetry_id)
            self.assertEqual(row["byte_length"], seen.by_reference.byte_length)
            self.assertEqual(row["sequence"], seen.sequence)
            self.assertEqual(client.torn_reads, 0)
            # Every read is counted, for the client and for the subscription, with the age of the oldest row copied.
            reads = client.by_reference_reads
            self.assertGreaterEqual(reads.copied, 1)
            self.assertEqual((reads.overwritten, reads.torn, reads.unmapped, reads.lost), (0, 0, 0, 0))
            self.assertGreater(reads.oldest_copied_ns, 0)
            self.assertLess(reads.oldest_copied_ns, 5_000_000_000)
            self.assertEqual(client.by_reference_reads_of[subscription.subscription_id].copied, reads.copied)
            self.assertEqual(subscription.region_reader.counters.copied, reads.copied)
            self.assertIsNotNone(seen.by_reference.lease_expiry_ns)
            reader = subscription.region_reader
            client.unsubscribe(subscription)
            # The RAN revoked the region before it confirmed the delete: the mapping is gone.
            self.assertIsNone(subscription.region_reader)
            self.assertTrue(reader.closed)
            self.assertEqual(client._data_channel.regions, {})

    def test_a_by_reference_object_read_too_late_is_counted_by_the_client_and_shows_as_a_gap(self):
        with self.client() as client:
            client.setup()
            subscription = client.subscribe(
                ["pusch.symbols"], configs=[SubscriptionConfig("pusch.symbols", minimum_interval_ms=0)],
                by_reference=True, minimum_by_reference_bytes=256,
            )
            rows = subscription.shared_region.nof_rows
            # Read a few objects in time, then stop reading: the indications wait in the socket while the RAN
            # goes round the rows of the region, several times.
            sequences = []
            dropped_by_ran = 0

            def take(count, seconds):
                nonlocal dropped_by_ran
                deadline = time.monotonic() + seconds
                taken = 0
                while taken < count and time.monotonic() < deadline:
                    indication = client.next_indication(timeout=0.2)
                    if indication is None or not isinstance(indication.record, PuschSymbolsRecord):
                        continue
                    sequences.append(indication.indication_sequence)
                    dropped_by_ran = max(dropped_by_ran, indication.dropped_objects)
                    taken += 1
                return taken

            self.assertEqual(take(5, 10.0), 5)
            self.assertEqual(client.torn_reads, 0)
            time.sleep(0.4)
            self.assertGreater(take(4 * rows, 10.0), 0)
            reads = client.by_reference_reads
            self.assertGreater(reads.overwritten, 0, "the client fell behind by more than the rows of the region")
            # What the client could not read is counted by the client, by kind, and nowhere else.
            self.assertEqual(client.torn_reads, reads.lost)
            self.assertEqual(reads.lost, reads.overwritten + reads.torn + reads.unmapped)
            self.assertEqual(client.by_reference_reads_of[subscription.subscription_id].lost, reads.lost)
            self.assertEqual(subscription.region_reader.counters.overwritten, reads.overwritten)
            # No object is delivered from a row that changed: every delivered one was copied whole.
            self.assertEqual(reads.copied, len(sequences))
            # Each object lost that way is a gap in the indication sequence of the stream. The RAN numbered and
            # sent it, so it is not among the objects that the RAN states as dropped.
            gaps = sum(later - earlier - 1 for earlier, later in zip(sequences, sequences[1:]))
            self.assertEqual(gaps, reads.lost, f"sequence gaps {gaps}, lost by the reader {reads.lost}, dropped by the RAN {dropped_by_ran}")

    # -- data channel ------------------------------------------------------
    def by_reference(self, client, **kwargs):
        return client.subscribe(
            ["pusch.symbols"], configs=[SubscriptionConfig("pusch.symbols", minimum_interval_ms=0)],
            by_reference=True, minimum_by_reference_bytes=256, **kwargs,
        )

    def test_the_data_channel_token_admits_one_connection_of_its_dapp(self):
        from ocudu_e3.data_channel import DataChannelClient, DataChannelError

        client = self.client()
        seen = {}
        original = client._connect_data_channel
        client._connect_data_channel = lambda body: (seen.update(body["dataChannel"]), original(body))[1]
        setup = client.setup()
        self.assertTrue(setup.granted("dataChannel") and setup.granted("byReference"))
        self.assertTrue(client._data_channel.connected)
        path, token = seen["path"].decode(), bytes(seen["token"])
        self.assertEqual(len(token), 16)
        # The token is spent, a guess is refused, and so is the resume token under another dApp identifier.
        for candidate, dapp_id in ((token, setup.dapp_id), (bytes(16), setup.dapp_id), (os.urandom(16), setup.dapp_id),
                                   (client._data_channel.resume_token, setup.dapp_id + 1)):
            with self.subTest(candidate=candidate.hex()), self.assertRaises(DataChannelError):
                DataChannelClient().connect(path, candidate, dapp_id, timeout=2.0)
        # None of that disturbed the session: by reference still works.
        subscription = self.by_reference(client)
        self.assertTrue(self.collect(client, 1, stream="pusch.symbols"))
        client.unsubscribe(subscription)

    def test_a_peer_that_did_not_negotiate_the_data_channel_gets_neither_capability(self):
        for asked in ({"fragmentation", "byReference"}, {"fragmentation", "dataChannel"}):
            with self.subTest(asked=sorted(asked)):
                client = self.client(capabilities=asked)
                setup = client.setup()
                self.assertEqual(setup.capabilities, frozenset({"fragmentation"}))
                self.assertIsNone(client._data_channel)
                with self.assertRaises(E3ProtocolError):
                    self.by_reference(client)

    def test_by_reference_needs_the_data_channel_connected_first(self):
        client = self.client()
        client._connect_data_channel = lambda body: None
        client.setup()
        # The client refuses by itself; a dApp that asks all the same is refused by the RAN.
        with self.assertRaises(E3ProtocolError):
            self.by_reference(client)
        refused = self.exchange(client, "subscriptionRequest", {
            "dAppIdentifier": client.dapp_id, "ranFunctionIdentifier": client.ran_function("E3SM-OCUDU-PHY-DATA").ran_function_id,
            "telemetryIdentifierList": [1], "controlIdentifierList": [], "deliveryMode": "byReference"}, "subscriptionResponse")
        self.assertEqual(refused["responseCode"], "negative")
        self.assertEqual(refused["cause"], "invalidRequest")
        self.assertIn("data channel", refused["detail"].decode())

    def test_a_lost_data_channel_is_resumed_and_its_regions_arrive_again(self):
        client = self.client()
        client.setup()
        subscription = self.by_reference(client)
        self.assertTrue(self.collect(client, 2, stream="pusch.symbols"))
        channel = client._data_channel
        name = subscription.shared_region.region_name
        channel.disconnect()
        # The mapping outlives the connection: delivery goes on.
        seen = self.collect(client, 2, stream="pusch.symbols")
        self.assertTrue(seen and all(item.by_reference is not None for item in seen))
        # A new subscription by reference connects the channel again and is sent the region once more.
        received = channel.regions_received
        second = self.by_reference(client, periodicity_us=1000)
        self.assertTrue(channel.connected)
        self.assertEqual(second.shared_region.region_name, name)
        channel.poll(2.0)
        self.assertGreater(channel.regions_received, received)
        self.assertTrue(self.collect(client, 2, stream="pusch.symbols"))
        self.assertEqual(client.torn_reads, 0)

    def test_dapps_share_one_region_and_none_can_write_it(self):
        clients = [self.client() for _ in range(3)]
        subscriptions = []
        for client in clients:
            client.setup()
            subscriptions.append(self.by_reference(client))
        self.assertEqual(len({item.shared_region.region_name for item in subscriptions}), 1)
        for client, subscription in zip(clients, subscriptions):
            seen = self.collect(client, 2, stream="pusch.symbols")
            self.assertEqual(len(seen), 2)
            self.assertTrue(all(item.by_reference is not None and item.record.equalized_symbols for item in seen))
            with self.assertRaises(TypeError):
                subscription.region_reader._map[0] = 0
            self.assertEqual(client.torn_reads, 0)
        # One dApp leaves: its mapping goes, the others are served on.
        reader = subscriptions[0].region_reader
        clients[0].unsubscribe(subscriptions[0])
        self.assertTrue(reader.closed)
        self.assertTrue(self.collect(clients[1], 2, stream="pusch.symbols"))

    def test_subscription_streams_records_and_honors_rnti_filter(self):
        with self.client() as client:
            client.setup()
            subscription = client.subscribe(
                ["pusch.symbols", "pusch.crc", "srs.channel", "gnb.metrics_json"],
                configs=[SubscriptionConfig("pusch.symbols", rnti_filter=[0x4602])],
            )
            self.assertEqual(len(subscription.telemetry_ids), 4)
            seen = {}
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline and len(seen) < 4:
                indication = client.next_indication(timeout=1.0)
                if indication is None:
                    continue
                seen.setdefault(indication.stream, indication)
                if indication.stream == "pusch.symbols":
                    self.assertEqual(indication.record.rnti, 0x4602, "RNTI filter must drop 0x4601")
            self.assertEqual(set(seen), {"pusch.symbols", "pusch.crc", "srs.channel", "gnb.metrics_json"})
            symbols = seen["pusch.symbols"].record
            self.assertIsInstance(symbols, PuschSymbolsRecord)
            self.assertEqual(symbols.nof_prb, 52)
            self.assertEqual(len(symbols.equalized_symbols), 52 * 12 * 12 * 8)
            self.assertIsInstance(seen["pusch.crc"].record, PuschCrcRecord)
            srs = seen["srs.channel"].record
            self.assertIsInstance(srs, SrsChannelRecord)
            self.assertAlmostEqual(srs.rsrp_db, -70.0)
            metrics = seen["gnb.metrics_json"].record
            self.assertIsInstance(metrics, GnbMetricsJsonRecord)
            self.assertEqual(metrics.json()["ue_list"][0]["ue_container"]["rnti"], 17921)
            client.unsubscribe(subscription)
            client.release()

    # -- controls ----------------------------------------------------------
    def test_management_over_control_actions(self):
        client = self.client()
        client.setup()
        inventory = client.inventory()
        self.assertEqual(inventory["code"], "success")
        self.assertIn("inventory", inventory["payload"])
        # The second query sees the first among the controls of this dApp, in the counters of the RAN functions.
        again = client.inventory()["payload"]["inventory"]
        rows = [row for row in again.get("ranFunctionCounters", [])
                if row["ranInterface"] == "e3" and row["peer"] == client.dapp_id and "subscriptionId" not in row]
        self.assertTrue(rows, again)
        self.assertGreaterEqual(rows[0]["controlsExecuted"], 1)
        self.assertIsInstance(rows[0]["controlsRefused"], int)
        health = client.health()
        self.assertEqual(health["code"], "success")
        self.assertIn("total", health["payload"]["health"])

    def test_a_control_is_answered_once_and_only_when_it_asks_or_is_refused(self):
        client = self.client()
        client.setup()
        seen = []
        dispatch = client._dispatch
        client._dispatch = lambda pdu_id, name, body: (seen.append(name), dispatch(pdu_id, name, body))[1]
        request = management.health_request()
        payload = client.codec.encode("ManagementRequest", request)
        # Asked: exactly one E3-ControlResponse, no early acknowledgement.
        result = client.control(11, 1, payload, request_ack=True)
        self.assertTrue(result.positive)
        self.assertEqual((result.ran_function_id, result.control_id), (11, 1))
        self.assertEqual(client.codec.decode("ManagementResponse", result.outcome)["transactionId"],
                         request["header"]["transactionId"])
        # Not asked and successful: the call returns at once and the RAN sends nothing at all.
        started = time.monotonic()
        self.assertIsNone(client.control(11, 1, payload))
        self.assertLess(time.monotonic() - started, 0.5)
        self.assertIsNone(client.next_indication(timeout=0.5))
        self.assertEqual(seen, [])
        # Not asked and refused: a single negative response, whenever the client next receives.
        self.assertIsNone(client.control(11, 99, b"\x00"))
        self.assertIsNone(client.next_indication(timeout=1.0))
        self.assertEqual([(r.control_id, r.cause) for r in client.control_refusals], [(99, "unsupportedIdentifier")])
        self.assertEqual(seen, ["controlResponse"])
        for arguments, cause in (((11, 99, b"\x00"), "unsupportedIdentifier"), ((10, 1, b"\x00"), "unsupportedRanFunction"),
                                 ((77, 1, b"\x00"), "unsupportedRanFunction"), ((11, 1, b"\xff\xff\xff"), "invalidRequest")):
            with self.subTest(arguments), self.assertRaises(E3ProtocolError) as refused:
                client.control(*arguments, refusal_grace_s=3.0)
            self.assertEqual(refused.exception.cause, cause)
            with self.subTest(arguments, ack=True), self.assertRaises(E3ProtocolError) as refused:
                client.control(*arguments, request_ack=True)
            self.assertEqual(refused.exception.cause, cause)
        self.assertNotIn("messageAck", seen)

    def test_a_control_with_a_target_slot_decodes_and_is_refused(self):
        """targetTime (a CHOICE with a NULL alternative behind an extension marker) and validitySlots
        are declared, decode in the agent's asn1c codec, and are refused until radioTime exists."""
        client = self.client()
        client.setup()
        base = {"dAppIdentifier": client.dapp_id, "ranFunctionIdentifier": 11, "controlIdentifier": 1, "actionData": b"\x00"}
        radio_time = {"frame": 1023, "slot": 639, "slotsPerFrame": 640, "hyperFrame": 1023,
                      "utc": u64(1756800000000000000), "cell": 65535}
        for extra in ({"targetTime": ("next", None)}, {"targetTime": ("absolute", radio_time)},
                      {"targetTime": ("absolute", {"frame": 0, "slot": 0, "slotsPerFrame": 1})},
                      {"targetTime": ("relativeSlots", 1)}, {"targetTime": ("relativeSlots", 20480), "validitySlots": 1048575},
                      {"validitySlots": 0, "requestAck": True}):
            with self.subTest(extra):
                answer = self.exchange(client, "dAppControlAction", {**base, **extra}, "controlResponse")
                self.assertEqual((answer["responseCode"], answer["cause"]), ("negative", "invalidRequest"))
                self.assertIn(b"target slot", answer["detail"])
        self.assertEqual(client.health()["code"], "success", "the association survived every one of them")

    def test_large_controls_and_outcomes_travel_in_fragments(self):
        client = self.client()
        client.setup()
        sent = []
        send = client._send
        client._send = lambda pdu_id, name, body: (sent.append((pdu_id, name, body)), send(pdu_id, name, body))[1]
        # A 100 KiB request: four fragments under one E3-PDU id, reassembled by the agent and answered
        # by the management service under the request's transaction identifier.
        request = {"header": management.header(instance_id=bytes(range(16))),
                   "operation": ("configSet", {"expectedConfigGeneration": u64(0), "boundary": "immediate", "entries": [
                       {"key": b"blob", "value": ("bytesValue", bytes(range(256)) * 400)}]})}
        response = client.management(request)
        self.assertEqual(response["transactionId"], request["header"]["transactionId"])
        controls = [(pdu_id, body) for pdu_id, name, body in sent if name == "dAppControlAction"]
        self.assertEqual([body["fragmentIndex"] for _, body in controls], [0, 1, 2, 3])
        self.assertEqual({body["fragmentCount"] for _, body in controls}, {4})
        self.assertEqual(len({pdu_id for pdu_id, _ in controls}), 1)
        # An outcome above 32 KiB: one 59904-octet PUSCH symbol record pulled through the management
        # data path comes back as a fragmented E3-ControlResponse.
        received = []
        add = client._control_assembly.add
        client._control_assembly.add = lambda key, fragment, index, count, total: (
            received.append((index, count, total)), add(key, fragment, index, count, total))[1]
        subscription_id = os.urandom(16)
        created = client.management({"header": management.header(), "operation": ("dataSubscriptions", {
            "action": "create", "subscriptionId": subscription_id,
            "interfaceId": ocudu_e3.schema.STORE_INTERFACES["pusch.symbols"]})})
        self.assertIn(created["code"], management.SUCCESS_CODES, created)
        chunks = []
        polled = {}
        deadline = time.monotonic() + 5
        while not chunks and time.monotonic() < deadline:
            polled = client.management({"header": management.header(), "operation": ("dataPoll", {
                "subscriptionId": subscription_id, "maximumChunks": 4})})
            if "payload" not in polled:
                # A slow host answers the first polls before the subscription has published: poll again.
                time.sleep(0.05)
                continue
            chunks = polled["payload"][1]["chunks"]
        self.assertTrue(chunks, f"no publication within 5 s, last answer {polled}")
        self.assertGreater(sum(len(chunk["tensorChunk"]) for chunk in chunks), 32768)
        self.assertGreaterEqual(received[-1][1], 2, "the outcome arrived in fragments")
        self.assertGreater(received[-1][2], 32768)
        client.management({"header": management.header(), "operation": ("dataSubscriptions", {
            "action": "remove", "subscriptionId": subscription_id})})

        # Without the capability the same request is refused before it is sent, and the agent
        # refuses fragments from a peer that was not granted them.
        root = self.client(capabilities=None)
        root.setup()
        with self.assertRaises(E3ProtocolError) as local:
            root.management(request)
        self.assertEqual(local.exception.cause, "payloadTooLarge")
        answer = self.exchange(root, "dAppControlAction", {
            "dAppIdentifier": root.dapp_id, "ranFunctionIdentifier": 11, "controlIdentifier": 1, "actionData": b"\x00",
            "fragmentIndex": 0, "fragmentCount": 2, "payloadBytes": 40000}, "controlResponse")
        self.assertEqual((answer["responseCode"], answer["cause"]), ("negative", "protocolError"))

    # -- reports, xApp controls, release ---------------------------------------
    def test_a_report_is_taken_silently_with_its_sequence_identifier(self):
        client = self.client()
        client.setup()
        acks = []
        client.on_ack = lambda pdu_id, body: acks.append(body)
        started = time.monotonic()
        sequence = client.report(1, b"\x01\x02\x03", sequence_id=4242)  # a Spectrum-style northbound report
        self.assertLess(time.monotonic() - started, 0.5, "nothing is awaited")
        self.assertEqual(sequence, 4242)
        self.assertEqual(self.agent.expect(f"report {client.dapp_id} ").split(), ["report", str(client.dapp_id), "1", "4242", "3"])
        self.assertIsNone(client.next_indication(timeout=0.3))
        self.assertEqual(acks, [])
        # One the RAN cannot take is refused with the only E3-MessageAck left in the protocol.
        client._send(client._take_id(), "dAppReport", {
            "dAppIdentifier": client.dapp_id % 65535 + 1, "ranFunctionIdentifier": 1, "sequenceId": 1, "reportData": b"\x00"})
        self.assertIsNone(client.next_indication(timeout=1.0))
        self.assertEqual([(ack["responseCode"], ack["cause"]) for ack in acks], [("negative", "invalidRequest")])

    def test_an_xapp_control_reaches_the_handler_with_its_sequence_identifier(self):
        client = self.client()
        client.setup()
        seen = []
        client.on_xapp_control = seen.append
        self.agent.command(f"xapp {client.dapp_id} 1 eeff 77")
        self.agent.expect("xapp sent")
        deadline = time.monotonic() + 5
        while not seen and time.monotonic() < deadline:
            client.next_indication(timeout=0.2)
        self.assertEqual([(a.ran_function_id, a.data, a.sequence_id, a.request_ack) for a in seen], [(1, b"\xee\xff", 77, False)])

    def test_the_ran_receives_the_answer_the_xapp_control_handler_chose(self):
        client = self.client()
        client.setup()

        def handler(action):
            if action.data == b"\x01":
                return ocudu_e3.XAppControlAnswer.accept(b"\xaa\xbb\xcc")
            if action.data == b"\x02":
                return ocudu_e3.XAppControlAnswer.refuse("resourceExhausted", "model not loaded", outcome=b"\x07")
            raise RuntimeError("no such operation")

        client.on_xapp_control = handler
        seen = []
        for data in ("01", "02", "03"):
            self.agent.command(f"xapp {client.dapp_id} 10 {data} 9 ack")
            self.agent.expect("xapp sent")
            deadline = time.monotonic() + 5
            response = None
            while response is None and time.monotonic() < deadline:
                # The handler runs, and the answer leaves, from inside the receive call; nothing escapes it.
                self.assertIsNone(client.next_indication(timeout=0.05))
                try:
                    response = self.agent.expect("xapp_response", timeout=0.05).split()[3:]
                except AssertionError:
                    continue
            cause = self.agent.expect("xapp_cause", timeout=2.0).split(" ", 3)[3:] if response and response[0] == "negative" else None
            seen.append((response, cause))
        # E3-Cause on the wire: resourceExhausted is 10, unspecified 0.
        self.assertEqual(seen, [(["positive", "3"], None), (["negative", "1"], ["10 model not loaded"]),
                                (["negative", "0"], ["0 no such operation"])])
        self.assertEqual([str(error) for _, error in client.xapp_control_errors], ["no such operation"])
        self.assertTrue(client.connected)

    def test_release_is_not_answered_and_frees_the_session(self):
        client = self.client()
        client.setup()
        client.subscribe(["pusch.crc"])
        instance = client.dapp_instance
        started = time.monotonic()
        client.release()
        self.assertLess(time.monotonic() - started, 0.5)
        self.assertFalse(client.connected)
        # Nothing was kept for that instance: the same identity is a new dApp with no subscriptions.
        again = self.client(dapp_instance=instance)
        again.setup()
        with self.assertRaises(E3ProtocolError) as gone:
            again.unsubscribe(1)
        self.assertEqual(gone.exception.cause, "notFound")

    def test_pusch_routing_round_trips_and_validates_over_sctp(self):
        with self.client() as client:
            client.setup()
            table = client.pusch_routing()
            self.assertEqual(table["code"], "success")
            state = table["payload"]["puschRouting"]
            self.assertEqual(state["slotsPerHook"], 2)
            self.assertEqual(state["entries"], [])
            self.assertEqual(state["defaultTarget"], {"primary": None})

            # A management operation that fails is a control that failed: the single response is
            # negative, and it still carries the ManagementResponse, whose code says what failed.
            unbound = management.pusch_route_entry(0x4601, "00112233-4455-6677-8899-aabbccddeeff")
            failed = client.pusch_routing("update", [unbound])
            self.assertNotIn(failed["code"], ("success", "dryRunSuccess", "accepted"))
            self.assertIn("not active", failed.get("errorText", ""))
            # The same refusal seen at the E3AP layer: negative, with the service model's outcome.
            payload = client.codec.encode(
                "ManagementRequest", management.pusch_routing_request("update", [unbound], None)
            )
            with self.assertRaises(E3ProtocolError) as refused:
                client.control(ocudu_e3.RAN_FUNCTION_MANAGEMENT, 1, payload, request_ack=True)
            self.assertEqual(refused.exception.cause, "invalidRequest")
            self.assertIsNotNone(refused.exception.outcome)

            dry = client.pusch_routing("replace", [management.pusch_route_entry(0x4601, "conventional")], dry_run=True)
            self.assertEqual(dry["code"], "dryRunSuccess")
            self.assertEqual(dry["payload"]["puschRouting"]["entries"], [])

            applied = client.pusch_routing("replace", [
                management.pusch_route_entry(0x4601, "conventional"),
                management.pusch_route_entry(0x4602, "conventional", cell_index=1),
            ], default="conventional")
            self.assertEqual(applied["code"], "success")
            state = applied["payload"]["puschRouting"]
            self.assertEqual(state["defaultTarget"], {"conventional": None})
            # Sorted by cell, then RNTI; entries for every cell (no cellIndex) come last.
            self.assertEqual([entry["rnti"] for entry in state["entries"]], [0x4602, 0x4601])
            self.assertEqual(state["entries"][0]["cellIndex"], 1)
            self.assertNotIn("cellIndex", state["entries"][1])
            self.assertGreater(state["generation"], table["payload"]["puschRouting"]["generation"])

            removed = client.pusch_routing("update", [management.pusch_route_entry(0x4601, "primary")])
            self.assertEqual([entry["rnti"] for entry in removed["payload"]["puschRouting"]["entries"]], [0x4602])
            cleared = client.pusch_routing("clear")
            self.assertEqual(cleared["payload"]["puschRouting"]["entries"], [])
            self.assertEqual(cleared["payload"]["puschRouting"]["defaultTarget"], {"primary": None})

        with self.assertRaises(ValueError):
            management.pusch_routing_request("query", [management.pusch_route_entry(0x4601)])
        with self.assertRaises(ValueError):
            management.pusch_routing_request("update", default="conventional")
        with self.assertRaises(ValueError):
            management.pusch_route_entry(0xFFF0)

    def test_catalog_admission_is_a_job_and_cannot_bypass_missing_trust(self):
        with self.client() as client:
            client.setup()
            before = client.inventory()["payload"]["inventory"]
            accepted = client.catalog_admit("00112233-4455-6677-8899-aabbccddeeff", dry_run=True)
            self.assertEqual(accepted["code"], "accepted")
            request = {"header": management.header(), "operation": ("jobs", {
                "action": "get", "jobId": management.parse_identifier(accepted["jobId"])})}
            deadline = time.monotonic() + 5
            while True:
                result = client.management(request)["payload"][1]["jobs"][0]
                if result["state"] in ("succeeded", "failed"):
                    break
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.01)
            self.assertEqual(result["state"], "failed")
            self.assertEqual(result["result"]["code"], "verificationFailed")
            after = client.inventory()["payload"]["inventory"]
            self.assertEqual(before["generation"], after["generation"])
            self.assertEqual(after.get("packages", []), [])



@live
class LiveReconnectTests(LiveCase):
    """Reconnection against the real agent: an association that drops, and a RAN that restarts."""

    FAST = ReconnectPolicy(initial_delay_s=0.2, maximum_delay_s=1.0)

    def setUp(self):
        if not sctp_available():
            self.skipTest("this kernel cannot open an SCTP association over loopback")
        self.agent = TestAgent(SERVER)
        self.agent.start()
        self.addCleanup(self.agent.cleanup)

    def subscribed(self, first=(), **kwargs):
        client = self.new_client(reconnect=self.FAST, **kwargs)
        client.events = []
        client.losses = []
        client.on_reconnect = client.events.append
        client.on_disconnect = client.losses.append
        client.setup()
        for stream in first:  # a subscription that comes and goes, so the next ones are not numbered from 1
            client.unsubscribe(client.subscribe([stream]))
        crc = client.subscribe(["pusch.crc"], periodicity_us=20_000)
        srs = client.subscribe(["srs.channel"], configs=[SubscriptionConfig("srs.channel", minimum_interval_ms=20)])
        self.assertTrue(self.collect(client, 5))
        return client, crc, srs

    def until_restored(self, client, seconds=20.0):
        deadline = time.monotonic() + seconds
        while not client.events and time.monotonic() < deadline:
            client.next_indication(timeout=0.2)
        self.assertEqual(len(client.events), 1, f"not restored within {seconds} s (losses: {client.losses})")
        return client.events[0]

    def test_a_dropped_association_is_restored_with_the_same_identifiers(self):
        client, crc, srs = self.subscribed()
        dapp_id, ids, ran_instance = client.dapp_id, (crc.subscription_id, srs.subscription_id), client.setup_result.ran_instance
        client._association.abort()  # the RAN sees the association vanish without a release
        event = self.until_restored(client)
        self.assertEqual(len(client.losses), 1)
        self.assertEqual((event.previous_dapp_id, event.dapp_id), (dapp_id, dapp_id), "restored under its dAppInstance")
        self.assertEqual(event.subscriptions, {ids[0]: ids[0], ids[1]: ids[1]}, "equal requests get their identifiers back")
        self.assertFalse(event.identifiers_changed)
        self.assertIs(event.ran_restarted, False)
        self.assertEqual(client.setup_result.ran_instance, ran_instance)
        self.assertEqual((crc.subscription_id, srs.subscription_id), ids)
        self.assertEqual({indication.stream for indication in self.collect(client, 30)}, {"pusch.crc", "srs.channel"})
        # A modified subscription is restored as modified, and both procedures still work.
        client.modify_subscription(crc, periodicity_us=40_000)
        client._association.abort()
        client.events.clear()
        event = self.until_restored(client)
        self.assertEqual(crc.granted_periodicity_us, 40_000)
        self.assertEqual(client.health()["code"], "success")
        self.assertEqual(client.reconnects, 2)

    def test_another_dapp_instance_does_not_inherit_the_session(self):
        client, crc, _ = self.subscribed()
        dapp_id = client.dapp_id
        client._association.abort()
        stranger = self.new_client()
        self.assertNotEqual(stranger.setup().dapp_id, dapp_id, "the identifier is parked for its own dApp")
        self.assertEqual(self.until_restored(client).dapp_id, dapp_id)

    def test_a_by_reference_subscription_is_mapped_again(self):
        client = self.new_client(reconnect=self.FAST)
        client.events, client.losses = [], []
        client.on_reconnect = client.events.append
        client.setup()
        subscription = client.subscribe(["pusch.symbols"], by_reference=True, minimum_by_reference_bytes=256)
        self.assertTrue(self.collect(client, 2, stream="pusch.symbols"))
        client._association.abort()
        self.until_restored(client)
        self.assertIsNotNone(subscription.region_reader)
        seen = self.collect(client, 2, stream="pusch.symbols")
        self.assertTrue(seen and all(indication.by_reference is not None for indication in seen))
        self.assertEqual(len(seen[0].record.equalized_symbols), 52 * 12 * 12 * 8)

    def restart_test(self, stop):
        decoy = self.new_client()
        decoy.setup()
        decoy.subscribe(["pusch.crc"])
        client, crc, srs = self.subscribed(first=["pusch.dmrs_channel"])
        before = (client.dapp_id, crc.subscription_id, srs.subscription_id)
        ran_instance = client.setup_result.ran_instance
        self.assertEqual(before, (2, 2, 3))
        port = self.agent.port
        stop()
        # The RAN is away for longer than several attempts; what it had already sent still arrives.
        deadline = time.monotonic() + 1.5
        while time.monotonic() < deadline:
            client.next_indication(timeout=0.2)
        self.assertEqual(client.events, [])
        self.assertIsNone(client.next_indication(timeout=0.2))
        self.assertFalse(client.connected)
        self.assertTrue(client.active)
        self.assertEqual(self.agent.start(port), port)
        event = self.until_restored(client)
        self.assertGreater(event.attempts, 1)
        self.assertIs(event.ran_restarted, True)
        self.assertNotEqual(client.setup_result.ran_instance, ran_instance)
        # A restarted RAN numbers from 1 again: this dApp was 2 and is now 1, and it is told so.
        self.assertTrue(event.dapp_id_changed)
        self.assertEqual((event.previous_dapp_id, event.dapp_id, client.dapp_id), (2, 1, 1))
        # ... and so it does subscriptions: these were 2 and 3 and are 1 and 2 on the new RAN.
        self.assertEqual(event.subscriptions, {2: 1, 3: 2})
        self.assertEqual(event.changed_subscriptions, {2: 1, 3: 2})
        self.assertEqual((crc.subscription_id, srs.subscription_id), (1, 2))
        self.assertTrue(event.identifiers_changed)
        self.assertEqual(client.subscriptions, {crc.subscription_id: crc, srs.subscription_id: srs})
        self.assertEqual({indication.stream for indication in self.collect(client, 30)}, {"pusch.crc", "srs.channel"})
        self.assertEqual(client.inventory()["code"], "success")
        return client

    def test_a_ran_that_shuts_down_releases_the_dapp_which_returns_when_the_ran_does(self):
        client = self.restart_test(lambda: self.agent.stop())
        self.assertEqual(client.losses, ["released by the RAN"])
        self.assertEqual(client.events[0].reason, "released by the RAN")

    def test_a_ran_that_dies_is_reconnected_to_when_it_is_back(self):
        client = self.restart_test(lambda: self.agent.kill())
        self.assertEqual(len(client.losses), 1)
        self.assertNotEqual(client.losses[0], "released by the RAN")

    def test_without_a_policy_the_release_is_reported_and_nothing_reconnects(self):
        client = self.new_client()
        client.setup()
        client.subscribe(["pusch.crc"])
        self.agent.stop()
        with self.assertRaises(E3ReleasedError):
            for _ in range(200):
                client.next_indication(timeout=0.1)
        self.assertTrue(client.released_by_ran)
        self.assertFalse(client.active)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", default=None, help="path to e3ap_test_server")
    parser.add_argument("unittest_args", nargs="*")
    args = parser.parse_args()
    global SERVER
    if args.server:
        SERVER = args.server
        os.environ["OCUDU_E3AP_TEST_SERVER"] = args.server
    # Re-evaluate the skip decorators now that SERVER may be set.
    if SERVER:
        for case in (LiveAgentTests, LiveReconnectTests):
            case.__unittest_skip__ = False
    program = unittest.main(argv=[sys.argv[0]] + args.unittest_args, exit=False, verbosity=2)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
