#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI
"""Fail-closed CTest gate: required tests must exist, execute, and not skip.

The comparative timing benchmark has its own qualification step; this gate
does not turn noisy single-host performance ordering into a conformance rule.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

from libe3_issue_coverage import ISSUES, SCTP, SHARED_SCTP

# Every test an issue row of the report names as evidence; the SCTP-only ones need a kernel with SCTP.
_ISSUE_TESTS = {name for item in ISSUES for name in item["tests"]}
_NEEDS_SCTP = {name for name in _ISSUE_TESTS
               if name.startswith(("dapp_e3ap_sctp_server.", "dapp_e3ap_python.", "dapp_e3_shared_region."))
               or name in (SCTP, SHARED_SCTP)}

REQUIRED = {
    # SCTP-capable runners: both libe3 variants (0.6.0 as it is upstream, and with the proposed
    # shared-grammar series), both libe3 link layers, both encodings, and every test the issue table cites.
    "host": _ISSUE_TESTS | {
        "dapp_e3ap_libe3.e2e_sctp", "dapp_e3ap_libe3.e2e_zmq",
        "dapp_e3ap_libe3_shared.e2e_sctp", "dapp_e3ap_libe3_shared.e2e_zmq",
        "dapp_e3ap_libe3.interop", "dapp_e3ap_libe3.report",
        "dapp_e3ap_python.cross_language", "dapp_e3_shared_region.validation",
        "dapp_e3ap_sctp_server.grants_the_requested_capabilities_that_the_agent_supports",
        "dapp_e3ap_sctp_server.root_grammar_peer_is_sent_only_what_its_grammar_has",
        "dapp_e3ap_sctp_server.shared_grammar_peer_without_capabilities_gets_the_additions_that_need_none",
        "dapp_e3ap_sctp_server.serves_both_encodings_and_both_kinds_of_peer_on_one_port",
        # The shared grammar in APER: libe3 0.6.0's own golden messages, and no extension group without additions.
        "dapp_e3ap_asn1_codec.writes_what_libe3_writes_for_every_message_of_its_golden_test",
        "dapp_e3ap_asn1_codec.a_message_without_additions_carries_no_extension_group",
        # Protobuf: libe3's ProtobufE3Encoder vectors against the hand-written codec, and the codec against
        # libprotobuf on both schemas (only built with libprotobuf, so a build without it fails here).
        "dapp_e3ap_protobuf_codec.decodes_and_reproduces_vectors_from_the_libe3_protobuf_encoder",
        "dapp_e3ap_protobuf_codec.aper_and_protobuf_carry_the_same_protocol",
        "dapp_e3ap_protobuf_conformance.shared_schema_is_a_wire_superset_of_the_libe3_schema",
        "dapp_e3ap_protobuf_conformance.random_pdus_encode_exactly_as_libprotobuf_serialises_them",
        "portable_data_store_test.fanout_copy_budget_drops_whole_objects_and_rotates_admission",
        "portable_data_store_test.concurrent_removal_and_replacement_do_not_reclaim_a_borrowed_producer_slot",
        "dapp_telemetry_isolation.no_producer_allocation",
        "dapp_e3_cli.cross_language",
        "dapp_package_signature.runtime_policy_reload_is_monotonic_and_keeps_original_immutable",
        "dapp_package_signature.runtime_catalog_verifies_then_admits_without_loading_and_replays_transactions",
        "dapp_package_signature.special_files_never_wait_for_a_fifo_writer",
    },
    # Any runner (no kernel SCTP needed): both libe3 variants over the ZMQ link layer (APER and Protobuf),
    # libe3's encoder vectors against our codecs, and the schema-level checks.
    "zmq": (_ISSUE_TESTS - _NEEDS_SCTP) | {
        "dapp_e3ap_libe3.e2e_zmq", "dapp_e3ap_libe3_shared.e2e_zmq", "dapp_e3ap_libe3.interop",
        "dapp_e3ap_libe3.report",
        "dapp_e3ap_asn1_codec.writes_what_libe3_writes_for_every_message_of_its_golden_test",
        "dapp_e3ap_asn1_codec.a_message_without_additions_carries_no_extension_group",
        "dapp_e3ap_protobuf_codec.decodes_and_reproduces_vectors_from_the_libe3_protobuf_encoder",
        "dapp_e3ap_protobuf_codec.aper_and_protobuf_carry_the_same_protocol",
        "dapp_e3ap_protobuf_conformance.shared_schema_is_a_wire_superset_of_the_libe3_schema",
        "dapp_e3ap_protobuf_conformance.random_pdus_encode_exactly_as_libprotobuf_serialises_them",
    },
    "sdk": {
        "contract.ref_channel_estimator_cpu", "contract.ref_equalizer_cpu",
        "contract.ref_receiver_cpu", "contract.ref_scheduler_cpu",
        "portable_e3.spectrum", "portable_e3.srs_isac", "install.public_consumer",
        "abi.public_v1_compiler_matrix",
    },
}


# The one skip the gate accepts: libe3 0.6.0 as it is upstream cannot take payloads above 32 KiB, so the
# test of fragmented delivery to a libe3 dApp runs only against libe3 with the proposed series.
EXPECTED_SKIP_REASON = "needs libe3 with the shared-grammar series"
EXPECTED_SKIP_TESTS = {"dapp_e3ap_libe3.e2e_sctp", "dapp_e3ap_libe3.e2e_zmq"}

# Skips by design of the Python suites that the host selection takes in, as (reason, condition): the skip is accepted
# only while its condition holds, so that coverage the gate needs cannot disappear behind it.
# - The libe3 cases of the Spectrum service model run with a libe3 dApp in dapp_e3ap_libe3[_shared].spectrum_sm, which
#   the gate runs too; the copy without one skips them.
# - The octets of an E2SM-KPM subscription are checked against the O-RAN module, which the tree does not ship
#   (OCUDU_E2SM_KPM_ASN1 names a copy); without it that case skips.
BY_DESIGN_SKIPS = {
    "dapp_e3ap_python.spectrum_sm": (
        "needs --server and --libe3-dapp (a build with OCUDU_DAPP_LIBE3_INTEROP=ON)",
        lambda executed: {"dapp_e3ap_libe3.spectrum_sm", "dapp_e3ap_libe3_shared.spectrum_sm"} <= executed),
    "dapp_e3ap_python.kpm": (
        "set OCUDU_E2SM_KPM_ASN1 to the E2SM-KPM ASN.1 module, which the tree does not ship",
        lambda executed: not os.environ.get("OCUDU_E2SM_KPM_ASN1")),
}


def unexpected_skips(cases, log):
    """Names of the CTest cases that skipped, or that skipped a test inside for a reason the gate does not expect.

    The inner skips are read from the verbose CTest log, where every output line carries the number of its
    test: the JUnit file keeps only the tail of a passed test's output.
    """
    names = dict(re.findall(r"^\s*Start\s+(\d+): (\S+)\s*$", log, re.M))
    output = {}
    for number, line in re.findall(r"^(\d+): (.*)$", log, re.M):
        output.setdefault(names.get(number, number), []).append(line)
    executed = {case.attrib.get("name", "") for case in cases}
    found = {case.attrib.get("name", "") for case in cases
             if case.find("skipped") is not None or case.attrib.get("status") in ("notrun", "disabled")}
    for name, lines in output.items():
        text = "\n".join(lines)
        inner = sum(int(count) for count in re.findall(r"OK \(skipped=(\d+)\)", text))
        expected = text.count(f"skipped '{EXPECTED_SKIP_REASON}'") if name in EXPECTED_SKIP_TESTS else 0
        if name in BY_DESIGN_SKIPS:
            reason, condition = BY_DESIGN_SKIPS[name]
            if condition(executed):
                expected += text.count(f"skipped '{reason}'")
        if inner != expected or re.search(r"\[\s*SKIPPED\s*\]", text):
            found.add(name)
    return sorted(found)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--profile", choices=REQUIRED, default="host")
    args = parser.parse_args()
    build = args.build.resolve()
    # A preflight failure must not leave last run's green JUnit as current evidence.
    report = build / "dapp-interop.xml"
    report.unlink(missing_ok=True)
    (build / "dapp-interop.log").unlink(missing_ok=True)
    base = ["ctest", "--test-dir", str(build)]
    selections = {
        "host": ["-R", r"^dapp_e3|^dapp_portable_data_store|^portable_data_store_test|^dapp_telemetry_isolation|^dapp_package_signature",
                 "-E", "by_reference_delivery_is_faster_than_in_band"],
        # Only what runs without kernel SCTP: the agent's SCTP carrier tests stay in the host profile.
        "zmq": ["-R", r"^dapp_e3ap_libe3\.(e2e_zmq|interop|report)$|^dapp_e3ap_libe3_shared\.e2e_zmq$|^dapp_e3ap_protobuf_(codec|conformance)\.|^dapp_e3ap_asn1_codec\."],
        "sdk": [],
    }
    selection = selections[args.profile]
    inventory = json.loads(subprocess.check_output(base + selection + ["--show-only=json-v1"], text=True))
    tests = {test["name"] for test in inventory["tests"]}
    missing = REQUIRED[args.profile] - tests
    if missing:
        raise RuntimeError("required interop tests missing (check dependencies/options/build): " + ", ".join(sorted(missing)))
    command = base + selection + ["-j1", "--no-tests=error", "--verbose", "--output-junit", str(report)]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=600)
    (build / "dapp-interop.log").write_text(result.stdout)
    print(result.stdout)
    if result.returncode:
        raise RuntimeError(f"interop CTest failed ({result.returncode})")
    cases = ET.parse(report).getroot().findall(".//testcase")
    executed = {case.attrib.get("name") for case in cases}
    if tests != executed:
        raise RuntimeError("CTest report does not match selected test inventory")
    skipped = unexpected_skips(cases, result.stdout)
    if skipped or re.search(r"\*\*\*Skipped", result.stdout):
        raise RuntimeError("interop gate contained skipped tests: " + ", ".join(skipped))
    print(f"Qualified {len(cases)} {args.profile} tests without skips")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, subprocess.SubprocessError, OSError, ValueError, ET.ParseError) as error:
        print(f"INTEROP GATE FAILED: {error}", file=sys.stderr)
        sys.exit(1)
