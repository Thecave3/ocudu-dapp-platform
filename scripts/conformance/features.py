#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""Loader and validator of the feature matrix, schemas/conformance/features.yaml.

The matrix is read with a strict reader of the YAML subset the file uses, so the conformance checks need
nothing outside the Python standard library:

- block mappings and block sequences, indented with spaces;
- one-line flow mappings ``{key: value, ...}`` and flow sequences ``[a, b]`` of scalars;
- double-quoted scalars with JSON escapes, and plain scalars free of ``,``, ``{``, ``}``, ``[``, ``]``,
  ``#`` and ``": "``;
- full-line comments.

The file stays a valid YAML document: the advertised-versus-implemented unit test reads it with yaml-cpp.
"""

from __future__ import annotations

import json
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[2]
FEATURES = ROOT / "schemas/conformance/features.yaml"

STATUSES = ("implemented", "partial", "not_implemented", "not_planned")
INVENTORY_MODES = ("enforced", "advisory", "none")
KINDS = (
    "function",
    "procedure",
    "style",
    "format",
    "action",
    "measurement",
    "condition",
    "structure",
    "attribute",
    "behaviour",
)
SPEC_KEYS = {
    "id",
    "name",
    "document",
    "version",
    "version_source",
    "inventory",
    "owner",
    "status",
    "ref",
    "notes",
    "items",
}
ITEM_KEYS = {
    "id",
    "kind",
    "section",
    "name",
    "status",
    "test",
    "ref",
    "notes",
    "node",
    "provider",
    "levels",
    "filled",
    "source",
    "params",
    "node_labels",
    "ue_labels",
}
PROVIDERS = ("du", "cu-cp", "cu-up")
LEVELS = ("node", "ue")
# Fields of an E2SM-KPM MeasurementLabel. A measurement without node_labels or ue_labels takes noLabel only.
LABELS = (
    "no_label",
    "plmn",
    "slice",
    "five_qi",
    "qfi",
    "qci",
    "qci_max",
    "qci_min",
    "arp_max",
    "arp_min",
    "bitrate_range",
    "layer_mu_mimo",
    "sum",
    "dist_bin_x",
    "dist_bin_y",
    "dist_bin_z",
    "pre_label_override",
    "start_end_ind",
    "min",
    "max",
    "avg",
    "ssb_idx",
    "non_gob_bf_mode",
    "mimo_mode",
)


class FeaturesError(Exception):
    """A feature matrix that does not respect its format."""


_KEY = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*):(?: (.*))?$")
_PLAIN_FORBIDDEN = re.compile(r"[,{}\[\]#]|: ")


def _scalar(text: str, where: str):
    text = text.strip()
    if text.startswith('"'):
        try:
            return json.loads(text)
        except json.JSONDecodeError as err:
            raise FeaturesError(f"{where}: malformed quoted scalar {text!r}: {err}") from err
    if not text or _PLAIN_FORBIDDEN.search(text) or text[0] in "'&*!|>%@`-":
        raise FeaturesError(f"{where}: scalar {text!r} must be double-quoted")
    if re.fullmatch(r"-?[0-9]+", text):
        return int(text)
    return text


def _split_flow(body: str, where: str) -> list[str]:
    """Splits the inside of a flow collection at the commas that are outside quotes and brackets."""
    parts: list[str] = []
    depth = 0
    quoted = False
    escaped = False
    start = 0
    for pos, char in enumerate(body):
        if quoted:
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == '"':
                quoted = False
        elif char == '"':
            quoted = True
        elif char in "[{":
            depth += 1
        elif char in "]}":
            depth -= 1
        elif char == "," and depth == 0:
            parts.append(body[start:pos])
            start = pos + 1
    if quoted or depth != 0:
        raise FeaturesError(f"{where}: unbalanced flow collection")
    last = body[start:]
    if last.strip():
        parts.append(last)
    return parts


def _value(text: str, where: str):
    text = text.strip()
    if text.startswith("{"):
        if not text.endswith("}"):
            raise FeaturesError(f"{where}: a flow mapping must end on its line")
        out: dict = {}
        for part in _split_flow(text[1:-1], where):
            match = _KEY.match(part.strip())
            if not match or match.group(2) is None:
                raise FeaturesError(f"{where}: malformed flow mapping entry {part.strip()!r}")
            if match.group(1) in out:
                raise FeaturesError(f"{where}: duplicate key {match.group(1)!r}")
            out[match.group(1)] = _value(match.group(2), where)
        return out
    if text.startswith("["):
        if not text.endswith("]"):
            raise FeaturesError(f"{where}: a flow sequence must end on its line")
        return [_value(part, where) for part in _split_flow(text[1:-1], where)]
    return _scalar(text, where)


def parse(text: str, name: str = "features.yaml"):
    """Parses the YAML subset described in the module docstring."""
    lines: list[tuple[int, int, str]] = []
    for number, raw in enumerate(text.split("\n"), start=1):
        if "\t" in raw:
            raise FeaturesError(f"{name}:{number}: tab character")
        stripped = raw.strip()
        if not stripped or stripped.startswith("#") or stripped == "---":
            continue
        lines.append((number, len(raw) - len(raw.lstrip(" ")), stripped))

    pos = 0

    def block(indent: int):
        nonlocal pos
        number, _, content = lines[pos]
        where = f"{name}:{number}"
        if content.startswith("- ") or content == "-":
            out_list: list = []
            while pos < len(lines) and lines[pos][1] == indent and lines[pos][2].startswith("-"):
                number, _, content = lines[pos]
                where = f"{name}:{number}"
                rest = content[1:].strip()
                if not rest:
                    pos += 1
                    out_list.append(block(lines[pos][1]))
                elif _KEY.match(rest) and not rest.startswith(("{", "[", '"')):
                    # A block mapping whose first key shares the line of the dash.
                    child = indent + 2
                    lines[pos] = (number, child, rest)
                    out_list.append(block(child))
                else:
                    pos += 1
                    out_list.append(_value(rest, where))
            return out_list
        out: dict = {}
        while pos < len(lines) and lines[pos][1] == indent and not lines[pos][2].startswith("- "):
            number, _, content = lines[pos]
            where = f"{name}:{number}"
            match = _KEY.match(content)
            if not match:
                raise FeaturesError(f"{where}: expected 'key: value', got {content!r}")
            key, rest = match.group(1), match.group(2)
            if key in out:
                raise FeaturesError(f"{where}: duplicate key {key!r}")
            pos += 1
            if rest is None or not rest.strip():
                if pos >= len(lines) or lines[pos][1] < indent or (
                    lines[pos][1] == indent and not lines[pos][2].startswith("-")
                ):
                    raise FeaturesError(f"{where}: key {key!r} has no value")
                out[key] = block(lines[pos][1])
            else:
                out[key] = _value(rest, where)
        if pos < len(lines) and lines[pos][1] > indent:
            raise FeaturesError(f"{name}:{lines[pos][0]}: unexpected indentation")
        return out

    if not lines:
        raise FeaturesError(f"{name}: empty document")
    doc = block(lines[0][1])
    if pos != len(lines):
        raise FeaturesError(f"{name}:{lines[pos][0]}: unexpected content")
    return doc


def validate(doc) -> list[str]:
    """Returns the format errors of a parsed feature matrix."""
    errors: list[str] = []
    if not isinstance(doc, dict) or doc.get("schema_version") != 1:
        return ["schema_version must be 1"]
    specs = doc.get("specs")
    if not isinstance(specs, list) or not specs:
        return ["specs must be a non-empty list"]
    seen_specs: set[str] = set()
    seen_items: set[str] = set()
    for spec in specs:
        if not isinstance(spec, dict):
            errors.append("a spec entry is not a mapping")
            continue
        sid = spec.get("id", "?")
        for key in spec:
            if key not in SPEC_KEYS:
                errors.append(f"spec {sid}: unknown key {key!r}")
        for key in ("id", "name", "document", "version", "inventory", "owner", "status"):
            if not isinstance(spec.get(key), str) or not spec.get(key):
                errors.append(f"spec {sid}: missing {key}")
        if sid in seen_specs:
            errors.append(f"spec {sid}: duplicate id")
        seen_specs.add(sid)
        if spec.get("inventory") not in INVENTORY_MODES:
            errors.append(f"spec {sid}: inventory must be one of {INVENTORY_MODES}")
        if spec.get("status") not in STATUSES:
            errors.append(f"spec {sid}: status must be one of {STATUSES}")
        items = spec.get("items", [])
        if not isinstance(items, list):
            errors.append(f"spec {sid}: items must be a list")
            continue
        if spec.get("inventory") == "enforced" and not items:
            errors.append(f"spec {sid}: an enforced inventory needs items")
        for item in items:
            if not isinstance(item, dict):
                errors.append(f"spec {sid}: an item is not a mapping")
                continue
            iid = item.get("id", "?")
            for key in item:
                if key not in ITEM_KEYS:
                    errors.append(f"item {iid}: unknown key {key!r}")
            for key in ("id", "kind", "name", "status"):
                if not isinstance(item.get(key), str) or not item.get(key):
                    errors.append(f"item {iid}: missing {key}")
            if not str(iid).startswith(f"{sid}."):
                errors.append(f"item {iid}: id must start with '{sid}.'")
            if iid in seen_items:
                errors.append(f"item {iid}: duplicate id")
            seen_items.add(iid)
            if item.get("kind") not in KINDS:
                errors.append(f"item {iid}: kind must be one of {KINDS}")
            status = item.get("status")
            if status not in STATUSES:
                errors.append(f"item {iid}: status must be one of {STATUSES}")
            if status == "implemented" and not item.get("test"):
                errors.append(f"item {iid}: status implemented needs the test that proves it")
            if status in ("partial", "not_planned") and not item.get("notes"):
                errors.append(f"item {iid}: status {status} needs notes that say what is missing or why")
            if status == "not_implemented" and not (item.get("ref") or item.get("notes")):
                errors.append(f"item {iid}: status not_implemented needs a plan ref or notes")
            for key in (
                "section",
                "test",
                "ref",
                "notes",
                "node",
                "provider",
                "levels",
                "filled",
                "source",
                "node_labels",
                "ue_labels",
            ):
                if key in item and not isinstance(item[key], str):
                    errors.append(f"item {iid}: {key} must be a string")
            if "params" in item and not (
                isinstance(item["params"], list) and all(isinstance(p, int) for p in item["params"])
            ):
                errors.append(f"item {iid}: params must be a list of integers")
            if item.get("kind") == "measurement":
                providers = [p for p in str(item.get("provider", "")).split(",") if p]
                if any(p not in PROVIDERS for p in providers):
                    errors.append(f"item {iid}: provider must list {PROVIDERS}")
                levels = [lvl for lvl in str(item.get("levels", "")).split(",") if lvl]
                if any(lvl not in LEVELS for lvl in levels):
                    errors.append(f"item {iid}: levels must list {LEVELS}")
                if item.get("filled") not in ("yes", "no", "wrong"):
                    errors.append(f"item {iid}: filled must be yes, no or wrong")
                if status == "implemented" and (item.get("filled") != "yes" or not providers or not levels):
                    errors.append(f"item {iid}: an implemented measurement is filled, by a provider, at a level")
                if status in ("not_implemented", "not_planned") and (providers or levels):
                    errors.append(f"item {iid}: a measurement that is not implemented has no provider and no level")
                for key, level in (("node_labels", "node"), ("ue_labels", "ue")):
                    labels = [lbl.strip() for lbl in str(item.get(key, "")).split(",") if lbl.strip()]
                    if any(lbl not in LABELS for lbl in labels):
                        errors.append(f"item {iid}: {key} must list {LABELS}")
                    if labels and level not in levels:
                        errors.append(f"item {iid}: {key} of a measurement not advertised at the {level} level")
    return errors


def load(path: pathlib.Path = FEATURES):
    """Loads and validates the feature matrix, and raises FeaturesError on the first format error set."""
    doc = parse(path.read_text(encoding="utf-8"), path.name)
    errors = validate(doc)
    if errors:
        raise FeaturesError("\n".join(errors))
    return doc


def items_by_id(doc) -> dict[str, dict]:
    """Returns every item of the matrix by its id."""
    return {item["id"]: item for spec in doc["specs"] for item in spec.get("items", [])}
