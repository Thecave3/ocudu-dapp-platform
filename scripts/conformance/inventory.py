#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""Inventory of the normative items of the E2 and E3 specifications the tree carries, checked against the
feature matrix (schemas/conformance/features.yaml).

The tree ships no ASN.1 source of E2AP and of the E2 service models, only the C++ generated from it. The
inventory therefore reads:

- the generated headers under include/ocudu/asn1 (procedure codes, the alternatives of the format CHOICEs,
  the test condition types, the E2SM-CCC configuration structures and the version banners);
- the tables the E2 agent keeps where the specification has no ASN.1 (RIC styles, the E2SM-KPM measurement
  catalogue and the measurements the providers register);
- the ASN.1 modules under schemas/e3, which it lists without enforcing them while the E3 entries of the
  matrix are placeholders.

The check fails when an item of an enforced specification has no entry, when an entry of an inventoried
kind names an item that no longer exists, when the version of a specification changes, or when an
implemented or partial entry names a test that does not exist.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

import features  # noqa: E402  pylint: disable=wrong-import-position

E2AP_COMMON = "include/ocudu/asn1/e2ap/common.h"
E2SM_KPM_IES = "include/ocudu/asn1/e2sm/e2sm_kpm_ies.h"
E2SM_RC_IES = "include/ocudu/asn1/e2sm/e2sm.h"
E2SM_CCC_IES = "include/ocudu/asn1/e2sm_ccc/e2sm_ccc.h"
KPM_METRIC_DEFS = "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_metric_defs.h"
KPM_PACKER = "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_asn1_packer.cpp"
KPM_PROVIDERS = (
    "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_du_meas_provider_impl.cpp",
    "lib/e2/e2sm/e2sm_kpm/e2sm_kpm_cu_meas_provider_impl.cpp",
)
RC_STYLE_TABLE = "lib/e2/e2sm/e2sm_rc/e2sm_rc_control_service_impl.h"
CCC_STYLE_TABLE = "lib/e2/e2sm/e2sm_ccc/e2sm_ccc_control_service_impl.h"
E3_SCHEMA_DIR = "schemas/e3"

# Format CHOICEs of each service model: generated type (and member, for an inline CHOICE) to the item group.
KPM_CHOICES = {
    "E2SM-KPM-EventTriggerDefinition.event_definition_formats": ("event_trigger", "event_definition_"),
    "E2SM-KPM-ActionDefinition.action_definition_formats": ("action_definition", "action_definition_"),
    "E2SM-KPM-IndicationHeader.ind_hdr_formats": ("indication_header", "ind_hdr_"),
    "E2SM-KPM-IndicationMessage.ind_msg_formats": ("indication_message", "ind_msg_"),
    "TestCond-Type": ("test_cond", ""),
}
RC_CHOICES = {
    "E2SM-RC-EventTrigger.ric_event_trigger_formats": ("event_trigger", "event_trigger_"),
    "E2SM-RC-ActionDefinition.ric_action_definition_formats": ("action_definition", "action_definition_"),
    "E2SM-RC-IndicationHeader.ric_ind_hdr_formats": ("indication_header", "ind_hdr_"),
    "E2SM-RC-IndicationMessage.ric_ind_msg_formats": ("indication_message", "ind_msg_"),
    "E2SM-RC-CallProcessID.ric_call_process_id_formats": ("call_process_id", "call_process_id_"),
    "E2SM-RC-ControlHeader.ric_ctrl_hdr_formats": ("control_header", "ctrl_hdr_"),
    "E2SM-RC-ControlMessage.ric_ctrl_msg_formats": ("control_message", "ctrl_msg_"),
    "E2SM-RC-ControlOutcome.ric_ctrl_outcome_formats": ("control_outcome", "ctrl_outcome_"),
    "E2SM-RC-QueryDefinition.ric_query_definition_formats": ("query_definition", "query_request_"),
    "E2SM-RC-QueryHeader.ric_query_hdr_formats": ("query_header", "query_hdr_"),
    "E2SM-RC-QueryOutcome.ric_query_outcome_formats": ("query_outcome", "query_outcome_"),
}
CCC_CHOICES = {
    "EventTriggerDefinitionFormat": ("event_trigger", "event_trigger_definition_"),
    "ActionDefinitionFormat": ("action_definition", "action_definition_"),
    "IndicationHeaderFormat": ("indication_header", "ind_hdr_"),
    "IndicationMessageFormat": ("indication_message", "ind_msg_"),
    "ControlHeaderFormat": ("control_header", "ctrl_hdr_"),
    "ControlMessageFormat": ("control_message", "ctrl_msg_"),
    "ControlOutcomeFormat": ("control_outcome", "ctrl_outcome_"),
    "QueryDefinitionFormat": ("query_definition", "query_definition_"),
    "QueryHeaderFormat": ("query_header", "query_hdr_"),
    "QueryOutcomeFormat": ("query_outcome", "query_outcome_"),
    "E2SM-CCC-RAN-Configuration-Structure": ("structure", ""),
}

# Item id groups that the inventory owns: an entry of one of them that the inventory does not produce is stale.
INVENTORIED_GROUPS = {
    "e2ap": {"proc"},
    "e2sm_kpm": {group for group, _ in KPM_CHOICES.values()} | {"meas", "report_style", "event_trigger_style"},
    "e2sm_rc": {group for group, _ in RC_CHOICES.values()} | {"control_style"},
    "e2sm_ccc": {group for group, _ in CCC_CHOICES.values()} | {"control_style"},
}


class InventoryError(Exception):
    """A source of the inventory that no longer has the expected shape."""


def _read(root: pathlib.Path, relative: str) -> str:
    path = root / relative
    if not path.is_file():
        raise InventoryError(f"missing inventory source: {relative}")
    return path.read_text(encoding="utf-8")


def banner_version(text: str) -> str:
    """Returns the specification version of the banner of a generated ASN.1 header."""
    match = re.search(r"^ \*\s+.* (v[0-9.]+ \([0-9-]+\))$", text[:2000], flags=re.M)
    if not match:
        raise InventoryError("no version banner in generated header")
    return match.group(1)


def choice_alternatives(text: str) -> dict[str, list[str]]:
    """Returns the alternatives of every CHOICE of a generated ASN.1 header.

    The key is the ASN.1 type name of the comment that precedes the generated type, followed by the member name for
    a CHOICE that is defined inline in a SEQUENCE.
    """
    out: dict[str, list[str]] = {}
    lines = text.split("\n")
    type_name = None
    member = None
    index = 0
    while index < len(lines):
        line = lines[index]
        match = re.match(r"^// (\S+) ::= ", line)
        if match:
            type_name, member = match.group(1), None
        match = re.match(r"^  struct (\w+)_c_ \{", line)
        if match:
            member = match.group(1)
        if re.match(r"^\s*struct types_opts \{", line) and type_name:
            body = ""
            index += 1
            while "}" not in lines[index]:
                body += re.sub(r"//.*", "", lines[index]) + " "
                index += 1
            body += lines[index].split("}")[0]
            body = re.sub(r"/\*.*?\*/", "", body)
            body = body.split("{", 1)[1] if "{" in body else body
            options = [opt.strip() for opt in body.split(",")]
            options = [opt for opt in options if opt and opt != "nulltype"]
            out.setdefault(type_name + (f".{member}" if member else ""), options)
            member = None
        index += 1
    return out


def _format_items(spec: str, text: str, table: dict[str, tuple[str, str]], source: str) -> dict[str, str]:
    choices = choice_alternatives(text)
    items: dict[str, str] = {}
    for key, (group, prefix) in table.items():
        if key not in choices:
            raise InventoryError(f"{source}: CHOICE {key} not found")
        for option in choices[key]:
            if not option.startswith(prefix):
                raise InventoryError(f"{source}: unexpected alternative {option} of {key}")
            items[f"{spec}.{group}.{option[len(prefix):]}"] = f"{key} alternative {option} ({source})"
    return items


def e2ap_procedures(text: str) -> dict[str, str]:
    """Returns the E2AP elementary procedures, from the procedure codes of the generated constants."""
    items: dict[str, str] = {}
    for line in text.split("\n"):
        match = re.match(r"^#define ASN1_E2AP_ID_(\w+) (\d+)$", line)
        if match:
            items[f"e2ap.proc.{match.group(1).lower()}"] = f"procedure code {match.group(2)} ({E2AP_COMMON})"
        elif line.startswith("#define ASN1_E2AP_MAX_PROTOCOL_IES"):
            # The procedure codes precede the protocol IE ids, which reuse the same prefix.
            break
    if not items:
        raise InventoryError(f"{E2AP_COMMON}: no procedure code found")
    return items


def kpm_catalogue(text: str) -> dict[str, str]:
    """Returns the clause of every measurement of the E2SM-KPM measurement catalogue, by measurement name."""
    out: dict[str, str] = {}
    document = "TS 28.552"
    clause = ""
    for line in text.split("\n"):
        if "get_e2sm_kpm_oran_metrics" in line:
            document = "E2SM-KPM"
        match = re.match(r"^\s*// ([0-9]+(?:\.[0-9]+)+) ", line)
        if match:
            clause = match.group(1)
        match = re.match(r'^\s*\{"([^"]+)",', line)
        if match:
            out[match.group(1)] = f"{document} {clause}"
    if not out:
        raise InventoryError(f"{KPM_METRIC_DEFS}: no measurement found")
    return out


def kpm_registered(text: str) -> list[str]:
    """Returns the measurement names a measurement provider registers."""
    return re.findall(r'supported_metrics\.emplace\(\s*"([^"]+)"', text)


def style_table(text: str, source: str) -> dict[int, str]:
    """Returns the styles of a style table of the E2 agent: rows of the form {id, "name", ...}."""
    styles = {int(sid): name for sid, name in re.findall(r'^\s*\{(\d+), "([^"]+)",', text, flags=re.M)}
    if not styles:
        raise InventoryError(f"{source}: no style found")
    return styles


def kpm_styles(text: str) -> tuple[list[int], list[int]]:
    """Returns the report styles and the event trigger styles the E2SM-KPM packer writes."""
    report = sorted({int(s) for s in re.findall(r"ric_report_style_type = (\d+);", text)})
    trigger = sorted({int(s) for s in re.findall(r"ric_event_trigger_style_type = (\d+);", text)})
    if not report or not trigger:
        raise InventoryError(f"{KPM_PACKER}: no style found")
    return report, trigger


def asn1_modules(root: pathlib.Path) -> dict[str, dict[str, list[str]]]:
    """Returns, for every ASN.1 module under schemas/e3, the alternatives of its CHOICE types."""
    out: dict[str, dict[str, list[str]]] = {}
    for path in sorted((root / E3_SCHEMA_DIR).rglob("*.asn1")):
        text = re.sub(r"--.*", "", path.read_text(encoding="utf-8"))
        module = re.search(r"([A-Za-z0-9-]+)\s+DEFINITIONS", text)
        choices: dict[str, list[str]] = {}
        for match in re.finditer(r"([A-Za-z][A-Za-z0-9-]*)\s+(?:::=\s+)?CHOICE\s*\{", text):
            depth = 1
            pos = match.end()
            start = pos
            alternatives: list[str] = []
            while depth and pos < len(text):
                char = text[pos]
                if char == "{":
                    depth += 1
                elif char == "}":
                    depth -= 1
                if depth == 1 and char in ",}" or depth == 0:
                    name = re.match(r"\s*([a-z][A-Za-z0-9-]*)\s", text[start:pos] + " ")
                    if name:
                        alternatives.append(name.group(1))
                    start = pos + 1
                pos += 1
            choices[match.group(1)] = alternatives
        out[f"{path.relative_to(root)} ({module.group(1) if module else '?'})"] = choices
    return out


def build(root: pathlib.Path = features.ROOT) -> dict[str, dict[str, str]]:
    """Returns the enforced inventory: for each specification, the item ids it must have and where each comes from."""
    inventory: dict[str, dict[str, str]] = {}

    inventory["e2ap"] = e2ap_procedures(_read(root, E2AP_COMMON))

    kpm = _format_items("e2sm_kpm", _read(root, E2SM_KPM_IES), KPM_CHOICES, E2SM_KPM_IES)
    for name, clause in kpm_catalogue(_read(root, KPM_METRIC_DEFS)).items():
        kpm[f"e2sm_kpm.meas.{name}"] = f"measurement catalogue, {clause} ({KPM_METRIC_DEFS})"
    for provider in KPM_PROVIDERS:
        for name in kpm_registered(_read(root, provider)):
            kpm.setdefault(f"e2sm_kpm.meas.{name}", f"registered by a measurement provider ({provider})")
    report, trigger = kpm_styles(_read(root, KPM_PACKER))
    for style in report:
        kpm[f"e2sm_kpm.report_style.{style}"] = f"REPORT style written by the packer ({KPM_PACKER})"
    for style in trigger:
        kpm[f"e2sm_kpm.event_trigger_style.{style}"] = f"event trigger style written by the packer ({KPM_PACKER})"
    inventory["e2sm_kpm"] = kpm

    rc = _format_items("e2sm_rc", _read(root, E2SM_RC_IES), RC_CHOICES, E2SM_RC_IES)
    for style, name in style_table(_read(root, RC_STYLE_TABLE), RC_STYLE_TABLE).items():
        rc[f"e2sm_rc.control_style.{style}"] = f"CONTROL style '{name}' ({RC_STYLE_TABLE})"
    inventory["e2sm_rc"] = rc

    ccc = _format_items("e2sm_ccc", _read(root, E2SM_CCC_IES), CCC_CHOICES, E2SM_CCC_IES)
    for style, name in style_table(_read(root, CCC_STYLE_TABLE), CCC_STYLE_TABLE).items():
        ccc[f"e2sm_ccc.control_style.{style}"] = f"CONTROL style '{name}' ({CCC_STYLE_TABLE})"
    inventory["e2sm_ccc"] = ccc
    return inventory


def check_tests(doc, root: pathlib.Path) -> list[str]:
    """Returns the implemented and partial entries whose test does not exist."""
    errors: list[str] = []
    cache: dict[str, str | None] = {}
    for item in features.items_by_id(doc).values():
        if item["status"] not in ("implemented", "partial"):
            continue
        for reference in filter(None, str(item.get("test", "")).split(", ")):
            path, _, name = reference.partition("::")
            if path not in cache:
                file = root / path
                cache[path] = file.read_text(encoding="utf-8") if file.is_file() else None
            if cache[path] is None:
                errors.append(f"{item['id']}: test file {path} does not exist")
            elif name and not re.search(rf"\b{re.escape(name)}\b", cache[path]):
                errors.append(f"{item['id']}: test {name} is not in {path}")
    return errors


def check(doc, root: pathlib.Path = features.ROOT) -> list[str]:
    """Returns every disagreement between the feature matrix and the tree."""
    errors: list[str] = []
    inventory = build(root)
    specs = {spec["id"]: spec for spec in doc["specs"]}
    for spec_id, wanted in inventory.items():
        spec = specs.get(spec_id)
        if spec is None:
            errors.append(f"{spec_id}: specification has no entry")
            continue
        if spec["inventory"] != "enforced":
            errors.append(f"{spec_id}: the inventory of this specification must be enforced")
        have = {item["id"] for item in spec.get("items", [])}
        for item_id in sorted(set(wanted) - have):
            errors.append(f"{item_id}: spec item has no entry ({wanted[item_id]})")
        for item_id in sorted(have - set(wanted)):
            group = item_id[len(spec_id) + 1 :].split(".", 1)[0]
            if group in INVENTORIED_GROUPS[spec_id]:
                errors.append(f"{item_id}: entry names an item that is not in the tree")
    for spec in doc["specs"]:
        source = spec.get("version_source")
        if spec["inventory"] == "enforced" and spec["id"] not in inventory:
            errors.append(f"{spec['id']}: enforced, but the inventory does not know this specification")
        if source:
            found = banner_version(_read(root, source))
            if found != spec["version"]:
                errors.append(
                    f"{spec['id']}: {source} is generated from {found}, the matrix says {spec['version']}: "
                    "review every entry of the specification, then update its version"
                )
    errors += check_tests(doc, root)
    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--root", type=pathlib.Path, default=features.ROOT, help="source tree to inventory")
    parser.add_argument("--features", type=pathlib.Path, help="feature matrix (default: the one of the tree)")
    parser.add_argument("--list", action="store_true", help="print the inventory instead of checking it")
    args = parser.parse_args()
    root = args.root.resolve()
    try:
        if args.list:
            for spec_id, wanted in build(root).items():
                for item_id in sorted(wanted):
                    print(f"{item_id}\t{wanted[item_id]}")
            for module, choices in asn1_modules(root).items():
                for choice, alternatives in choices.items():
                    print(f"advisory\t{module}\t{choice}\t{', '.join(alternatives)}")
            return 0
        doc = features.load(args.features or root / "schemas/conformance/features.yaml")
        errors = check(doc, root)
    except (features.FeaturesError, InventoryError) as err:
        print(f"conformance inventory: {err}", file=sys.stderr)
        return 1
    if errors:
        print("\n".join(errors), file=sys.stderr)
        print(f"conformance inventory: {len(errors)} error(s)", file=sys.stderr)
        return 1
    total = sum(len(spec.get("items", [])) for spec in doc["specs"])
    print(f"conformance inventory: {total} entries of {len(doc['specs'])} specifications agree with the tree")
    return 0


if __name__ == "__main__":
    sys.exit(main())
