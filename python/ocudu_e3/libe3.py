# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""libe3's own E3AP grammar in Python, for interoperability tests.

The vendored module (``schemas/e3/interop/libe3/e3ap-1.0.0.asn1``, libe3 0.6.0) is the root of the
shared grammar that :mod:`ocudu_e3.schema` compiles, with only the additions libe3 itself declares.
:class:`Libe3Codec` is therefore what an unpatched libe3 peer reads and writes: tests use it to
check that such a peer skips the additions it does not know and that a message without additions
is the same octets from both grammars.

Names, versions and text are bounded ``OCTET STRING`` in libe3 0.6.0, so asn1tools encodes the
grammar exactly as asn1c does; the ``UTF8String`` rewrite that libe3 0.2.1 needed is gone, and a
grammar that reintroduced a SIZE-constrained ``UTF8String`` is refused rather than silently
encoded differently from asn1c. Text fields cross :class:`Libe3Codec` as ``str``.
"""
from __future__ import annotations

import os
import pathlib
import re

import asn1tools

#: Fields of the libe3 grammar that hold UTF-8 text (bytes inside asn1tools, ``str`` here).
TEXT_FIELDS = frozenset({"e3apProtocolVersion", "dAppName", "dAppVersion", "vendor", "ranIdentifier", "detail"})

_CONSTRAINED_UTF8 = re.compile(r"UTF8String\s*\(\s*SIZE")


def libe3_grammar_path(schema_dir: str | os.PathLike | None = None) -> pathlib.Path:
    """The vendored libe3 grammar: ``<schema dir>/interop/libe3/e3ap-1.0.0.asn1``."""
    if schema_dir is None:
        schema_dir = os.environ.get("OCUDU_E3_SCHEMA_DIR") or pathlib.Path(__file__).resolve().parents[2] / "schemas" / "e3"
    return pathlib.Path(schema_dir) / "interop" / "libe3" / "e3ap-1.0.0.asn1"


def load_libe3_codec(schema_dir: str | os.PathLike | None = None):
    """asn1tools PER codec for libe3's E3AP module."""
    text = libe3_grammar_path(schema_dir).read_text()
    if _CONSTRAINED_UTF8.search(text):
        # asn1c treats that SIZE as PER-visible and X.691 (asn1tools) does not: the two would disagree.
        raise ValueError("the libe3 grammar has a SIZE-constrained UTF8String, which asn1tools and asn1c encode differently")
    return asn1tools.compile_string(text, "per")


def _to_wire(value):
    if isinstance(value, dict):
        return {key: (item.encode("utf-8") if key in TEXT_FIELDS and isinstance(item, str) else _to_wire(item))
                for key, item in value.items()}
    if isinstance(value, list):
        return [_to_wire(item) for item in value]
    if isinstance(value, tuple):
        return tuple(_to_wire(item) for item in value)
    return value


def _from_wire(value):
    if isinstance(value, dict):
        return {key: (item.decode("utf-8") if key in TEXT_FIELDS and isinstance(item, bytes) else _from_wire(item))
                for key, item in value.items()}
    if isinstance(value, list):
        return [_from_wire(item) for item in value]
    if isinstance(value, tuple):
        return tuple(_from_wire(item) for item in value)
    return value


class Libe3Codec:
    """E3-PDU encode/decode in libe3's grammar with text fields as ``str``."""

    def __init__(self, schema_dir: str | os.PathLike | None = None):
        self._codec = load_libe3_codec(schema_dir)

    def encode(self, pdu: dict) -> bytes:
        return self._codec.encode("E3-PDU", _to_wire(pdu))

    def decode(self, data: bytes) -> dict:
        return _from_wire(self._codec.decode("E3-PDU", data))
