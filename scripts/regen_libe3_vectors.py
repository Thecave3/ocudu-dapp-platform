#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Regenerate the pinned libe3 wire vectors.

The vectors are bytes written by upstream libe3's own encoders. They are pinned in three files
that must say the same thing:

* ``python/tests/fixtures/libe3_vectors.json``: per APER vector the name, ``hex`` (what libe3
  writes), ``shared_hex`` (what the shared grammar writes for the same content) and the decoded
  ``fields``; per Protobuf vector the name and ``hex``;
* ``tests/unittests/dapp/e3ap_libe3_vectors.inc``: ``{name, libe3 hex, shared hex or ""}`` for the
  C++ APER codec test;
* ``tests/unittests/dapp/e3ap_libe3_protobuf_vectors.inc``: ``{name, hex}`` for the Protobuf one.

``hex`` and ``shared_hex`` differ only for a message that carries an extension addition and whose
type declares more additions in the shared grammar than in libe3's: APER writes one presence bit
per declared addition. ``shared_hex`` is computed here with asn1tools from the shared grammar
(decode libe3's bytes, encode again); the C++ codec test checks the same column against asn1c.

Two ways to run it::

    # After bumping third_party/libe3, with the interop tool built (OCUDU_DAPP_LIBE3_INTEROP=ON):
    # asks libe3's Asn1E3Encoder and ProtobufE3Encoder for every vector and rewrites all three files.
    python3 scripts/regen_libe3_vectors.py --vectors build/tests/unittests/dapp/interop/libe3/libe3_interop_vectors

    # Without the tool: rebuild the JSON fixture from the two .inc files (which then are the
    # source), decoding the fields with asn1tools on the vendored libe3 grammar.
    python3 scripts/regen_libe3_vectors.py --from-pinned

Needs ``asn1tools`` and the ``ocudu_e3`` package of this tree.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[1]
FIXTURE = REPO / "python" / "tests" / "fixtures" / "libe3_vectors.json"
INCLUDE = REPO / "tests" / "unittests" / "dapp" / "e3ap_libe3_vectors.inc"
PROTOBUF_INCLUDE = REPO / "tests" / "unittests" / "dapp" / "e3ap_libe3_protobuf_vectors.inc"
SCHEMAS = REPO / "schemas" / "e3"

sys.path.insert(0, str(REPO / "python"))

_ROW = re.compile(r'^\{"([^"]+)", "([0-9a-f]+)"(?:, "([0-9a-f]*)")?\},$')


def read_include(path: pathlib.Path) -> tuple[list[str], list[tuple[str, str, str]]]:
    """The leading comment lines and the ``(name, hex, third column or "")`` rows of a .inc file."""
    comments, rows = [], []
    for line in path.read_text().splitlines():
        match = _ROW.match(line.strip())
        if match:
            rows.append((match.group(1), match.group(2), match.group(3) or ""))
        elif line.startswith("//"):
            comments.append(line)
        elif line.strip():
            raise SystemExit(f"{path}: cannot parse {line!r}")
    return comments, rows


def tool_vectors(tool: str, encoding: str) -> list[dict]:
    """Every vector of libe3's encoder for one encoding, with the fields libe3 decodes from it."""
    encoded = subprocess.run([tool, "encode", encoding], capture_output=True, text=True, check=True).stdout
    vectors = []
    for row in (json.loads(line) for line in encoded.splitlines() if line.strip()):
        decoded = subprocess.run([tool, "decode", row["hex"], encoding], capture_output=True, text=True,
                                 check=True).stdout
        fields = json.loads(decoded)
        if "error" in fields:
            raise SystemExit(f"libe3 cannot decode its own {encoding} {row['name']} vector: {fields['error']}")
        vectors.append({"name": row["name"], "hex": row["hex"], "fields": fields})
    return vectors


def _plain(value, key=None):
    """A decoded asn1tools value as JSON: text as text, other octets as hex, enumerations by name."""
    from ocudu_e3.libe3 import TEXT_FIELDS

    if isinstance(value, dict):
        return {name: _plain(item, name) for name, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [_plain(item) for item in value]
    if isinstance(value, (bytes, bytearray)):
        return bytes(value).decode("utf-8") if key in TEXT_FIELDS else bytes(value).hex()
    return value


def asn1tools_fields(libe3, hex_text: str) -> dict:
    """The fields of one APER vector as the vendored libe3 grammar reads them."""
    decoded = libe3.decode("E3-PDU", bytes.fromhex(hex_text))
    kind, body = decoded["msg"]
    fields = {"name": kind[0].upper() + kind[1:], "id": decoded["id"]}
    if "timestamp" in decoded:
        fields["timestamp"] = decoded["timestamp"]
    fields.update(_plain(body))
    return fields


def shared_hex(shared, libe3, hex_text: str) -> str:
    """What the shared grammar writes for the content of a libe3 vector."""
    encoded = bytes.fromhex(hex_text)
    decoded = shared.decode("E3-PDU", encoded)
    if decoded != libe3.decode("E3-PDU", encoded):
        raise SystemExit(f"the shared grammar and libe3's read {hex_text} differently")
    rewritten = shared.encode("E3-PDU", decoded)
    if libe3.decode("E3-PDU", rewritten) != decoded:
        raise SystemExit(f"libe3's grammar does not read what the shared grammar writes for {hex_text}")
    return rewritten.hex()


def write_include(path: pathlib.Path, comments: list[str], rows: list[tuple]) -> None:
    lines = list(comments)
    lines += ["{" + ", ".join(f'"{column}"' for column in row) + "}," for row in rows]
    path.write_text("\n".join(lines) + "\n")


def git_short(path: pathlib.Path) -> str:
    return subprocess.run(["git", "-C", str(path), "rev-parse", "--short", "HEAD"], capture_output=True, text=True,
                          check=False).stdout.strip() or "unknown"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--vectors", help="path to libe3_interop_vectors: regenerate everything from libe3's encoders")
    source.add_argument("--from-pinned", action="store_true",
                        help="rebuild the JSON fixture from the two .inc files, without the libe3 tool")
    args = parser.parse_args()

    import asn1tools

    from ocudu_e3.libe3 import load_libe3_codec

    libe3 = load_libe3_codec(SCHEMAS)
    shared = asn1tools.compile_files([str(SCHEMAS / "e3ap-shared-1.0.0.asn1")], "per")
    libe3_dir = REPO / "third_party" / "libe3"
    version = (libe3_dir / "VERSION").read_text().strip() if (libe3_dir / "VERSION").exists() else "unknown"
    commit = git_short(libe3_dir)
    asn1c = git_short(REPO / "third_party" / "asn1c")

    if args.vectors:
        aper = tool_vectors(args.vectors, "asn1")
        protobuf = tool_vectors(args.vectors, "protobuf")
        for one, other in zip(aper, protobuf, strict=True):
            if one["fields"] != other["fields"]:
                raise SystemExit(f"libe3 decodes its APER and Protobuf {one['name']} vectors differently")
        origin = (f"libe3 {version} (wineslab/libe3 {commit}) Asn1E3Encoder and ProtobufE3Encoder via "
                  f"tests/interop/libe3/libe3_interop_vectors encode; asn1c mouse07410 {asn1c}")
        aper_comments = [
            f"// APER vectors of libe3 {version}'s own Asn1E3Encoder (third_party/libe3 at {commit}, asn1c {asn1c}), printed by",
            '// tests/interop/libe3/libe3_interop_vectors "encode asn1". {name, bytes libe3 writes, bytes the shared',
            "// grammar writes}; the third column is empty where the two are the same octets. Generated by",
            "// scripts/regen_libe3_vectors.py together with python/tests/fixtures/libe3_vectors.json.",
        ]
        protobuf_comments = [
            f"// Protobuf vectors from libe3 {version}'s own ProtobufE3Encoder (third_party/libe3 at {commit}), printed by",
            '// tests/interop/libe3/libe3_interop_vectors "encode protobuf". See e3ap_protobuf_codec_test.cpp.',
        ]
    else:
        aper_comments, aper_rows = read_include(INCLUDE)
        protobuf_comments, protobuf_rows = read_include(PROTOBUF_INCLUDE)
        aper = [{"name": name, "hex": text, "fields": asn1tools_fields(libe3, text), "pinned_shared_hex": third or text}
                for name, text, third in aper_rows]
        protobuf = [{"name": name, "hex": text} for name, text, _ in protobuf_rows]
        origin = (f"libe3 {version} (wineslab/libe3 {commit}): APER vectors of its own encoder as pinned in "
                  f"tests/unittests/dapp/e3ap_libe3_vectors.inc, Protobuf vectors as pinned in "
                  f"tests/unittests/dapp/e3ap_libe3_protobuf_vectors.inc; fields decoded with asn1tools on the "
                  f"vendored libe3 grammar (scripts/regen_libe3_vectors.py --from-pinned)")

    for vector in aper:
        vector["shared_hex"] = shared_hex(shared, libe3, vector["hex"])
        pinned = vector.pop("pinned_shared_hex", None)
        if pinned is not None and pinned != vector["shared_hex"]:
            raise SystemExit(f"{INCLUDE.name} pins other shared-grammar bytes for {vector['name']} than asn1tools writes")
    first = aper[0]["fields"]
    FIXTURE.write_text(json.dumps({
        "source": origin,
        "message_id": first["id"],
        "timestamp": first["timestamp"],
        "vectors": [{"name": v["name"], "hex": v["hex"], "shared_hex": v["shared_hex"], "fields": v["fields"]} for v in aper],
        "protobuf_vectors": protobuf,
    }, indent=1) + "\n")
    written = [FIXTURE]
    if args.vectors:
        write_include(INCLUDE, aper_comments,
                      [(v["name"], v["hex"], "" if v["shared_hex"] == v["hex"] else v["shared_hex"]) for v in aper])
        write_include(PROTOBUF_INCLUDE, protobuf_comments, [(v["name"], v["hex"]) for v in protobuf])
        written += [INCLUDE, PROTOBUF_INCLUDE]
    print(f"{len(aper)} APER + {len(protobuf)} Protobuf vectors from libe3 {version} ({commit}) -> "
          + ", ".join(str(path.relative_to(REPO)) for path in written))


if __name__ == "__main__":
    main()
