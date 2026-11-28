#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Shared E3AP grammar <-> libe3 alignment gate.

The shared grammar (``schemas/e3/e3ap-shared-1.0.0.asn1``) is the vendored upstream libe3 0.6.0
``e3ap-1.0.0.asn1`` (``schemas/e3/interop/libe3``) plus additions behind its extension markers.
This gate holds it to that, with no documented divergences to hide behind:

* structure: every libe3 type appears in the shared grammar with the identical root (members,
  types, constraints, optionality, tags, extension markers); behind each marker the additions
  libe3 itself declares come first, unchanged and in libe3's order; everything the shared grammar
  adds follows them, and the complete list of what it adds is pinned here, so an addition can be
  appended but never inserted, renamed or removed unnoticed;
* bytes: Python (asn1tools) reproduces every pinned vector of libe3's own encoder byte for byte
  from libe3's grammar, and from the shared grammar the bytes the C++ codec writes for the same
  content; libe3's grammar reads a PDU with shared additions as the libe3 message.

Run standalone or through ctest (``dapp_e3ap_libe3.interop``):

    OCUDU_E3_SCHEMA_DIR=schemas/e3 python3 python/tests/test_libe3_interop.py
"""
from __future__ import annotations

import json
import os
import pathlib
import re
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(REPO / "python"))

import asn1tools  # noqa: E402

LIBE3_MODULE = REPO / "schemas" / "e3" / "interop" / "libe3" / "e3ap-1.0.0.asn1"
OCUDU_SCHEMA_DIR = pathlib.Path(os.environ.get("OCUDU_E3_SCHEMA_DIR", REPO / "schemas" / "e3"))
SHARED_MODULE = OCUDU_SCHEMA_DIR / "e3ap-shared-1.0.0.asn1"
PACKAGED_MODULE = REPO / "python" / "ocudu_e3" / "schema" / "e3ap-shared-1.0.0.asn1"
VECTORS = HERE / "fixtures" / "libe3_vectors.json"
CPP_VECTORS = REPO / "tests" / "unittests" / "dapp" / "e3ap_libe3_vectors.inc"
CPP_PROTOBUF_VECTORS = REPO / "tests" / "unittests" / "dapp" / "e3ap_libe3_protobuf_vectors.inc"

# Everything the shared grammar declares beyond libe3 0.6.0, in wire order. Additions keep their
# place for good: a new one is appended to its list (and to libe3's grammar when libe3 adopts it,
# which moves it out of this ledger without moving it on the wire).
SHARED_ADDITIONS = {
    "E3-SetupRequest": ["capabilities", "dAppInstance"],
    "E3-SetupResponse": ["capabilities", "ranInstance", "maximumPayloadBytes", "maximumFragmentBytes", "dataChannel"],
    "E3-SubscriptionRequest": ["subscriptionData", "deliveryMode", "minimumByReferenceBytes", "timeAlignment"],
    "E3-SubscriptionResponse": ["sharedRegion"],
    "E3-RanFunctionDefinition": ["ranFunctionName", "ranFunctionVersion", "ranFunctionOid"],
    "E3-IndicationMessage": ["subscriptionId", "telemetryIdentifier", "sequence", "fragmentIndex", "fragmentCount",
                             "payloadBytes", "byReference", "radioTime"],
    "E3-DAppControlAction": ["fragmentIndex", "fragmentCount", "payloadBytes", "targetTime", "validitySlots"],
    "E3-ControlResponse": ["fragmentIndex", "fragmentCount", "payloadBytes", "appliedTime"],
    "E3-Cause": ["targetTimeMissed"],
    "E3-PDU.msg": ["subscriptionModification", "serviceUpdate"],
}
# The additions libe3 0.6.0 itself declares; the shared grammar must keep each list as its prefix.
LIBE3_ADDITIONS = {
    "E3-SetupResponse": ["cause", "detail"],
    "E3-SubscriptionResponse": ["cause", "detail", "ranFunctionIdentifier", "periodicity"],
    "E3-DAppControlAction": ["requestAck"],
    "E3-XAppControlAction": ["requestAck"],
    "E3-MessageAck": ["cause", "detail"],
}
SHARED_TYPES = {
    "E3-Identifier", "E3-Unsigned64", "E3-Capabilities", "E3-RadioTime", "E3-TimeTarget", "E3-TimeAlignment",
    "E3-DataChannel", "E3-SubscriptionModification", "E3-ServiceUpdate", "E3-DeliveryMode", "E3-MemoryDomain",
    "E3-ElementType", "E3-SharedRegion", "E3-TensorLocation", "E3-TensorDescriptor",
}


def _name(item):
    """The name of a SEQUENCE/CHOICE member (a dict) or an ENUMERATED value (a (name, number) pair)."""
    return item["name"] if isinstance(item, dict) else item[0]


class Comparison:
    """Walks a libe3 type and its shared-grammar counterpart together."""

    def __init__(self, case: unittest.TestCase):
        self.case = case
        self.libe3_additions: dict[str, list[str]] = {}
        self.shared_additions: dict[str, list[str]] = {}

    def compare(self, libe3, shared, path: str) -> None:
        if isinstance(libe3, dict):
            self.case.assertIsInstance(shared, dict, path)
            self.case.assertEqual(set(shared), set(libe3), f"{path}: attributes differ")
            for key, value in libe3.items():
                if key in ("members", "values") and isinstance(value, list):
                    self.compare_list(value, shared[key], path)
                else:
                    self.compare(value, shared[key], f"{path}.{key}")
        elif isinstance(libe3, list):
            self.case.assertIsInstance(shared, list, path)
            self.case.assertEqual(len(shared), len(libe3), path)
            for index, (one, other) in enumerate(zip(libe3, shared)):
                self.compare(one, other, f"{path}[{index}]")
        else:
            self.case.assertEqual(shared, libe3, path)

    def compare_list(self, libe3: list, shared: list, path: str) -> None:
        """Members of a SEQUENCE or CHOICE, or values of an ENUMERATED; ``None`` is the marker."""
        if None not in libe3:
            # Not extensible in libe3: it must be the same closed list here.
            self.case.assertNotIn(None, shared, f"{path}: libe3 has no extension marker here")
            return self.compare_items(libe3, shared, path)
        self.case.assertIn(None, shared, f"{path}: libe3's extension marker is missing")
        marker, shared_marker = libe3.index(None), shared.index(None)
        self.compare_items(libe3[:marker], shared[:shared_marker], f"{path} (root)")
        declared, added = libe3[marker + 1:], shared[shared_marker + 1:]
        self.case.assertNotIn(None, declared, f"{path}: a second marker in libe3's grammar")
        self.case.assertNotIn(None, added, f"{path}: a second marker, or root members after the additions")
        # libe3's own additions first, unchanged, in libe3's order ...
        self.case.assertGreaterEqual(len(added), len(declared), f"{path}: an addition libe3 declares is missing")
        self.compare_items(declared, added[: len(declared)], f"{path} (libe3's additions)")
        # ... and only then what the shared grammar adds.
        if declared:
            self.libe3_additions[path] = [_name(item) for item in declared]
        if added[len(declared):]:
            self.shared_additions[path] = [_name(item) for item in added[len(declared):]]

    def compare_items(self, libe3: list, shared: list, path: str) -> None:
        self.case.assertEqual([_name(item) for item in shared], [_name(item) for item in libe3], path)
        for one, other in zip(libe3, shared):
            self.compare(one, other, f"{path}.{_name(one)}" if isinstance(one, dict) else path)


class StructuralAlignment(unittest.TestCase):
    """The shared grammar is libe3's module plus appended additions, type for type."""

    @classmethod
    def setUpClass(cls):
        cls.libe3 = asn1tools.parse_files([str(LIBE3_MODULE)])["E3"]["types"]
        cls.shared = asn1tools.parse_files([str(SHARED_MODULE)])["E3"]["types"]

    def walk(self) -> Comparison:
        comparison = Comparison(self)
        for name, definition in self.libe3.items():
            with self.subTest(name):
                self.assertIn(name, self.shared)
                # Nested paths are reported as "<type>.<member>", e.g. "E3-PDU.msg".
                comparison.compare(definition, self.shared[name], name)
        return comparison

    def test_every_libe3_type_has_the_identical_root_and_libe3s_additions_come_first(self):
        self.assertEqual(len(self.libe3), 23, "libe3 0.6.0 declares twenty-three types")
        comparison = self.walk()
        normalised = {path.replace(" (root)", ""): names for path, names in comparison.libe3_additions.items()}
        self.assertEqual(normalised, LIBE3_ADDITIONS, "the additions libe3 0.6.0 itself declares")

    def test_the_shared_additions_are_exactly_the_pinned_ledger(self):
        comparison = self.walk()
        normalised = {path.replace(" (root)", ""): names for path, names in comparison.shared_additions.items()}
        self.assertEqual(normalised, SHARED_ADDITIONS)

    def test_the_gate_notices_an_inserted_reordered_or_missing_addition(self):
        """The comparison itself is checked: each kind of drift must fail it."""
        import copy

        response = "E3-SubscriptionResponse"

        def drifted(mutate):
            shared = copy.deepcopy(self.shared[response])
            members = shared["members"]
            mutate(members, members.index(None))
            comparison = Comparison(self)
            with self.assertRaises(AssertionError):
                comparison.compare(self.libe3[response], shared, response)

        drifted(lambda members, marker: members.insert(marker + 1, members.pop()))            # ours before libe3's
        drifted(lambda members, marker: members.insert(marker + 2, members.pop(marker + 1)))  # libe3's reordered
        drifted(lambda members, marker: members.pop(marker + 1))                              # one of libe3's missing
        drifted(lambda members, marker: members.insert(marker, members.pop()))                # an addition in the root
        drifted(lambda members, marker: members[marker + 4].update(optional=False))           # a changed addition
        drifted(lambda members, marker: members[0].update(optional=True))                     # a changed root member
        drifted(lambda members, marker: members.pop(marker))                                  # the marker dropped

    def test_new_types_are_only_those_the_additions_use(self):
        self.assertEqual(set(self.shared) - set(self.libe3), SHARED_TYPES)

    def test_the_grammar_packaged_with_the_python_client_is_the_same_file(self):
        self.assertEqual(PACKAGED_MODULE.read_text(), (REPO / "schemas" / "e3" / "e3ap-shared-1.0.0.asn1").read_text())


def cpp_rows(path: pathlib.Path) -> list[tuple]:
    return [tuple(part for part in match.groups() if part is not None) for match in
            re.finditer(r'^\{"([^"]+)", "([0-9a-f]+)"(?:, "([0-9a-f]*)")?\},$', path.read_text(), re.MULTILINE)]


class ByteAlignment(unittest.TestCase):
    """Bytes of libe3's own encoder (Asn1E3Encoder, asn1c) against Python on both grammars."""

    @classmethod
    def setUpClass(cls):
        from ocudu_e3.libe3 import Libe3Codec, load_libe3_codec
        from ocudu_e3.schema import load_codec

        cls.shared = load_codec(OCUDU_SCHEMA_DIR)
        cls.libe3 = load_libe3_codec(OCUDU_SCHEMA_DIR)
        cls.text_codec = Libe3Codec(OCUDU_SCHEMA_DIR)
        cls.document = json.loads(VECTORS.read_text())
        cls.vectors = cls.document["vectors"]

    def test_the_fixture_is_what_the_cpp_codec_tests_pin(self):
        """One set of vectors: the JSON fixture and the C++ tests' .inc files cannot drift apart."""
        self.assertEqual([(v["name"], v["hex"], "" if v["shared_hex"] == v["hex"] else v["shared_hex"]) for v in self.vectors],
                         cpp_rows(CPP_VECTORS))
        self.assertEqual([(v["name"], v["hex"]) for v in self.document["protobuf_vectors"]], cpp_rows(CPP_PROTOBUF_VECTORS))

    def test_every_libe3_message_has_a_vector(self):
        kinds = {self.libe3.decode("E3-PDU", bytes.fromhex(vector["hex"]))["msg"][0] for vector in self.vectors}
        self.assertEqual(kinds, {"setupRequest", "setupResponse", "subscriptionRequest", "subscriptionDelete",
                                 "subscriptionResponse", "indicationMessage", "dAppControlAction", "dAppReport",
                                 "xAppControlAction", "releaseMessage", "messageAck", "controlResponse"})

    def test_python_reproduces_every_libe3_vector_byte_for_byte(self):
        for vector in self.vectors:
            with self.subTest(vector["name"]):
                encoded = bytes.fromhex(vector["hex"])
                decoded = self.libe3.decode("E3-PDU", encoded)
                self.assertEqual(decoded["id"], self.document["message_id"])
                self.assertEqual(decoded["timestamp"], self.document["timestamp"])
                self.assertEqual(self.libe3.encode("E3-PDU", decoded).hex(), vector["hex"])

    def test_the_shared_grammar_reads_every_libe3_vector_and_writes_what_the_cpp_codec_writes(self):
        differing = set()
        for vector in self.vectors:
            with self.subTest(vector["name"]):
                encoded = bytes.fromhex(vector["hex"])
                decoded = self.shared.decode("E3-PDU", encoded)
                self.assertEqual(decoded, self.libe3.decode("E3-PDU", encoded), "the same fields, and no others")
                rewritten = self.shared.encode("E3-PDU", decoded)
                self.assertEqual(rewritten.hex(), vector["shared_hex"])
                # Either way round: both grammars read both encodings as the same message.
                self.assertEqual(self.shared.decode("E3-PDU", rewritten), decoded)
                self.assertEqual(self.libe3.decode("E3-PDU", rewritten), decoded)
                if vector["shared_hex"] != vector["hex"]:
                    differing.add(vector["name"])
        # The octets differ only where a message carries an addition and its type declares more
        # additions here than in libe3 (one presence bit per declared addition).
        self.assertEqual(differing, {"DAppControlActionRequestAck", "SetupResponseRefused", "SubscriptionResponseRefused",
                                     "SubscriptionResponseGranted"})

    def test_decoded_fields_are_the_pinned_ones(self):
        from ocudu_e3.libe3 import TEXT_FIELDS

        def plain(value, key=None):
            if isinstance(value, dict):
                return {name: plain(item, name) for name, item in value.items()}
            if isinstance(value, (list, tuple)):
                return [plain(item) for item in value]
            if isinstance(value, bytes):
                return value.decode() if key in TEXT_FIELDS else value.hex()
            return value

        for vector in self.vectors:
            with self.subTest(vector["name"]):
                kind, body = self.shared.decode("E3-PDU", bytes.fromhex(vector["hex"]))["msg"]
                fields = dict(vector["fields"])
                self.assertEqual(fields.pop("name").lower(), kind.lower())
                self.assertEqual((fields.pop("id"), fields.pop("timestamp")), (42, self.document["timestamp"]))
                self.assertEqual(plain(body), fields)

    def test_a_libe3_decoder_reads_pdus_with_shared_additions_as_the_libe3_message(self):
        u64 = (9).to_bytes(8, "big")
        setup = {"e3apProtocolVersion": b"1.0.0", "dAppName": b"x", "dAppVersion": b"0", "vendor": b"v"}
        function = {"ranFunctionIdentifier": 10, "telemetryIdentifierList": [1], "controlIdentifierList": [],
                    "ranFunctionData": b"\x01"}
        cases = {
            "setupRequest": (setup, {"capabilities": (b"\xc8", 5), "dAppInstance": bytes(16)}),
            "setupResponse": ({"requestId": 1, "responseCode": "positive", "ranIdentifier": b"r", "dAppIdentifier": 7,
                               "ranFunctionList": [function]},
                              {"capabilities": (b"\x80", 1), "ranInstance": bytes(16), "maximumPayloadBytes": 4194304,
                               "maximumFragmentBytes": 32768}),
            "subscriptionRequest": ({"dAppIdentifier": 101, "ranFunctionIdentifier": 10, "telemetryIdentifierList": [2],
                                     "controlIdentifierList": [], "periodicity": 60000000, "subscriptionTime": 86400},
                                    {"subscriptionData": b"\x00", "deliveryMode": "byReference", "minimumByReferenceBytes": 256,
                                     "timeAlignment": {"everyNSlots": 20, "phase": 3}}),
            "subscriptionResponse": ({"requestId": 1, "dAppIdentifier": 7, "responseCode": "positive", "subscriptionId": 4,
                                      "ranFunctionIdentifier": 10, "periodicity": 20000},
                                     {"sharedRegion": {"memoryDomain": "posixShared", "regionName": b"/r", "regionBytes": u64,
                                                       "headerBytes": 64, "rowBytes": u64, "nofRows": 1, "layoutVersion": 1}}),
            "indicationMessage": ({"dAppIdentifier": 101, "ranFunctionIdentifier": 10, "protocolData": b"\x01"},
                                  {"subscriptionId": 4, "telemetryIdentifier": 2, "sequence": u64, "fragmentIndex": 0,
                                   "fragmentCount": 2, "payloadBytes": 40000,
                                   "radioTime": {"frame": 1, "slot": 2, "slotsPerFrame": 20}}),
            "dAppControlAction": ({"dAppIdentifier": 7, "ranFunctionIdentifier": 11, "controlIdentifier": 1,
                                   "actionData": b"\x01", "requestAck": True},
                                  {"fragmentIndex": 0, "fragmentCount": 2, "payloadBytes": 40000,
                                   "targetTime": ("next", None), "validitySlots": 4}),
            "controlResponse": ({"requestId": 1, "dAppIdentifier": 7, "ranFunctionIdentifier": 11, "controlIdentifier": 1,
                                 "responseCode": "positive", "controlOutcome": b"\x01"},
                                {"fragmentIndex": 0, "fragmentCount": 2, "payloadBytes": 40000,
                                 "appliedTime": {"frame": 1, "slot": 2, "slotsPerFrame": 20}}),
        }
        # Additions nested in a root member are skipped too: the function's name, version and OID.
        named = {**function, "ranFunctionName": b"OCUDU-TELEMETRY-SM", "ranFunctionVersion": b"1.0.0",
                 "ranFunctionOid": "1.3.6.1.4.1.53148.1.1.2.10"}
        response = cases["setupResponse"][0]
        with_names = self.shared.encode("E3-PDU", {"id": 7, "msg": ("setupResponse", {**response, "ranFunctionList": [named]})})
        self.assertEqual(self.libe3.decode("E3-PDU", with_names), {"id": 7, "msg": ("setupResponse", response)})
        self.assertEqual(set(cases), {"setupRequest", "setupResponse", "subscriptionRequest", "subscriptionResponse",
                                      "indicationMessage", "dAppControlAction", "controlResponse"},
                         "every message the shared grammar adds fields to")
        for name, (root, additions) in cases.items():
            with self.subTest(name):
                extended = self.shared.encode("E3-PDU", {"id": 7, "timestamp": 1, "msg": (name, {**root, **additions})})
                plain = self.shared.encode("E3-PDU", {"id": 7, "timestamp": 1, "msg": (name, root)})
                seen = self.libe3.decode("E3-PDU", extended)
                self.assertEqual(seen, {"id": 7, "timestamp": 1, "msg": (name, root)})
                self.assertEqual(seen, self.libe3.decode("E3-PDU", plain))
                # Additions absent, or only libe3's own present with nothing declared after them in
                # use: whether the octets are libe3's depends only on the presence bitmap's length.
                self.assertEqual(self.libe3.decode("E3-PDU", self.libe3.encode("E3-PDU", seen)), seen)

    def test_an_unknown_cause_reads_as_a_value_outside_libe3s_enumeration(self):
        """targetTimeMissed is an extension value of E3-Cause: a libe3 peer still decodes the PDU."""
        refused = {"requestId": 1, "dAppIdentifier": 7, "ranFunctionIdentifier": 11, "controlIdentifier": 1,
                   "responseCode": "negative", "cause": "targetTimeMissed"}
        encoded = self.shared.encode("E3-PDU", {"id": 7, "msg": ("controlResponse", refused)})
        seen = self.libe3.decode("E3-PDU", encoded)["msg"][1]
        self.assertEqual({key: value for key, value in seen.items() if key != "cause"},
                         {key: value for key, value in refused.items() if key != "cause"})
        self.assertNotIn(seen.get("cause"), ("unspecified", "targetTimeMissed", "shuttingDown"))

    def test_names_and_text_are_octet_strings_so_no_asn1c_workaround_is_needed(self):
        """libe3 0.2.1 had SIZE-constrained UTF8String names, which asn1c and X.691 encode
        differently (ocudu_e3.libe3 used to rewrite the grammar for it). libe3 0.6.0 and the shared
        grammar use bounded OCTET STRINGs: plain asn1tools reads every vector, and a grammar that
        brought the hazard back is refused instead of being encoded differently from asn1c."""
        from ocudu_e3 import libe3 as module

        for path in (LIBE3_MODULE, SHARED_MODULE):
            self.assertNotIn("UTF8String (", re.sub(r"--.*", "", path.read_text()), path.name)
        strict = asn1tools.compile_files([str(LIBE3_MODULE)], "per")
        for vector in self.vectors:
            encoded = bytes.fromhex(vector["hex"])
            self.assertEqual(strict.encode("E3-PDU", strict.decode("E3-PDU", encoded)), encoded, vector["name"])
        import tempfile

        with tempfile.TemporaryDirectory() as directory:
            target = pathlib.Path(directory) / "interop" / "libe3"
            target.mkdir(parents=True)
            (target / "e3ap-1.0.0.asn1").write_text(
                LIBE3_MODULE.read_text().replace("E3-Name ::= OCTET STRING (SIZE (1..64))", "E3-Name ::= UTF8String (SIZE (1..64))"))
            with self.assertRaises(ValueError):
                module.load_libe3_codec(directory)

    def test_text_fields_are_utf8_and_malformed_utf8_is_rejected(self):
        setup = {"id": 1, "msg": ("setupRequest", {"e3apProtocolVersion": "1.0.0", "dAppName": "dApp-é",
                                                     "dAppVersion": "0.6.0", "vendor": "v"})}
        self.assertEqual(self.text_codec.decode(self.text_codec.encode(setup))["msg"][1]["dAppName"], "dApp-é")
        bad = self.libe3.encode("E3-PDU", {"id": 1, "msg": ("setupRequest", {
            "e3apProtocolVersion": b"1.0.0", "dAppName": b"\xff\xfe", "dAppVersion": b"0", "vendor": b"v"})})
        with self.assertRaises(UnicodeDecodeError):
            self.text_codec.decode(bad)


if __name__ == "__main__":
    unittest.main(verbosity=2)
