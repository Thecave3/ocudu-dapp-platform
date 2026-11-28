#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""Tests of the conformance tooling: the feature matrix reader and the failures the inventory check reports."""

from __future__ import annotations

import copy
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

import features  # noqa: E402  pylint: disable=wrong-import-position
import inventory  # noqa: E402  pylint: disable=wrong-import-position
import report  # noqa: E402  pylint: disable=wrong-import-position


class ReaderTest(unittest.TestCase):
    def test_block_and_flow_collections(self):
        doc = features.parse(
            "# comment\n"
            "schema_version: 1\n"
            "specs:\n"
            "  - id: a\n"
            '    name: "A: b, c"\n'
            "    items:\n"
            '      - {id: "a.x", params: [1, 2], notes: "say \\"x\\", {y}"}\n'
            "      - {id: a.y}\n"
            "  - id: b\n"
            "    items: []\n"
        )
        self.assertEqual(doc["schema_version"], 1)
        self.assertEqual(doc["specs"][0]["name"], "A: b, c")
        self.assertEqual(doc["specs"][0]["items"][0], {"id": "a.x", "params": [1, 2], "notes": 'say "x", {y}'})
        self.assertEqual(doc["specs"][0]["items"][1], {"id": "a.y"})
        self.assertEqual(doc["specs"][1], {"id": "b", "items": []})

    def test_rejects_what_the_subset_excludes(self):
        for text in (
            "a: b: c\n",
            "a: 'single'\n",
            "a: 1\na: 2\n",
            "a:\n",
            "a: {b: 1\n",
            "a: {b: 1, b: 2}\n",
            "a:\tb\n",
            "a: 1\n   b: 2\n",
        ):
            with self.assertRaises(features.FeaturesError, msg=text):
                features.parse(text)

    def test_validation_names_the_entry(self):
        doc = features.load()
        broken = copy.deepcopy(doc)
        item = broken["specs"][0]["items"][0]
        item["status"] = "advertised"
        self.assertTrue(any(item["id"] in err and "status" in err for err in features.validate(broken)))

        broken = copy.deepcopy(doc)
        item = next(i for i in features.items_by_id(broken).values() if i["status"] == "implemented")
        del item["test"]
        self.assertTrue(any(item["id"] in err and "test" in err for err in features.validate(broken)))

        broken = copy.deepcopy(doc)
        item = next(i for i in features.items_by_id(broken).values() if i["status"] == "partial")
        del item["notes"]
        self.assertTrue(any(item["id"] in err and "notes" in err for err in features.validate(broken)))


class HeaderParsersTest(unittest.TestCase):
    def test_choice_alternatives(self):
        text = (
            "// Inner ::= CHOICE\n"
            "struct inner_c {\n"
            "  struct flag_opts {\n"
            "    enum options { true_value, /*...*/ nulltype } value;\n"
            "  };\n"
            "  struct types_opts {\n"
            "    enum options {\n"
            "      first,\n"
            "      // ...\n"
            "      second,\n"
            "      nulltype\n"
            "    } value;\n"
            "  };\n"
            "};\n"
            "// Outer ::= SEQUENCE\n"
            "struct outer_s {\n"
            "  struct formats_c_ {\n"
            "    struct types_opts {\n"
            "      enum options { format1, /*...*/ format2, nulltype } value;\n"
            "    };\n"
            "  };\n"
            "};\n"
        )
        self.assertEqual(
            inventory.choice_alternatives(text), {"Inner": ["first", "second"], "Outer.formats": ["format1", "format2"]}
        )

    def test_procedure_codes_stop_at_the_protocol_ies(self):
        text = (
            "#define ASN1_E2AP_ID_E2SETUP 1\n"
            "#define ASN1_E2AP_ID_RESET 3\n"
            "#define ASN1_E2AP_MAX_PROTOCOL_IES 65535\n"
            "#define ASN1_E2AP_ID_CAUSE 1\n"
        )
        self.assertEqual(sorted(inventory.e2ap_procedures(text)), ["e2ap.proc.e2setup", "e2ap.proc.reset"])

    def test_measurement_catalogue_keeps_the_clause(self):
        text = (
            "  // 5.1.1.2 Radio resource utilization\n"
            "  // 5.1.1.2.1 DL Total PRB Usage\n"
            '  {"RRU.PrbTotDl", NRCellDU, SI, INTEGER, "%", NO_LABEL, E2_NODE_LEVEL},\n'
            "inline span<const e2sm_kpm_metric_t> get_e2sm_kpm_oran_metrics()\n"
            "  // 7.10.1 DL Transmitted Data Volume\n"
            '  {"DRB.RlcSduTransmittedVolumeDL", NRCellDU, CC, INTEGER, "kbit", NO_LABEL, ALL_LEVELS},\n'
        )
        self.assertEqual(
            inventory.kpm_catalogue(text),
            {"RRU.PrbTotDl": "TS 28.552 5.1.1.2.1", "DRB.RlcSduTransmittedVolumeDL": "E2SM-KPM 7.10.1"},
        )

    def test_banner_version(self):
        self.assertEqual(
            inventory.banner_version("/****\n *\n *        3GPP TS ASN1 E2AP v08.00 (2025-10)\n *\n ***/\n"),
            "v08.00 (2025-10)",
        )


class CheckTest(unittest.TestCase):
    """The failures decision C-02 asks for, each provoked on a copy of the matrix of the tree."""

    def setUp(self):
        self.doc = features.load()

    def test_matrix_of_the_tree_agrees(self):
        self.assertEqual(inventory.check(self.doc), [])

    def _drop(self, item_id: str):
        for spec in self.doc["specs"]:
            spec["items"] = [item for item in spec.get("items", []) if item["id"] != item_id]

    def test_spec_item_without_entry(self):
        for item_id in (
            "e2ap.proc.reset",
            "e2sm_kpm.report_style.4",
            "e2sm_kpm.meas.DRB.UEThpDl",
            "e2sm_kpm.test_cond.cqi",
            "e2sm_rc.control_style.10",
            "e2sm_rc.indication_message.format3",
            "e2sm_ccc.structure.o_bwp",
        ):
            self._drop(item_id)
            errors = inventory.check(self.doc)
            self.assertTrue(any(err.startswith(f"{item_id}: spec item has no entry") for err in errors), item_id)

    def test_entry_of_an_item_the_tree_does_not_have(self):
        self.doc["specs"][0]["items"].append(
            {"id": "e2ap.proc.made_up", "kind": "procedure", "name": "x", "status": "not_implemented", "notes": "x"}
        )
        self.assertIn("e2ap.proc.made_up: entry names an item that is not in the tree", inventory.check(self.doc))

    def test_implemented_entry_whose_test_does_not_exist(self):
        item = features.items_by_id(self.doc)["e2ap.proc.e2setup"]
        item["test"] = "tests/unittests/e2/no_such_test.cpp"
        self.assertIn(
            "e2ap.proc.e2setup: test file tests/unittests/e2/no_such_test.cpp does not exist", inventory.check(self.doc)
        )
        item["test"] = "tests/unittests/e2/e2_setup_procedure_test.cpp::no_such_test_name"
        self.assertIn(
            "e2ap.proc.e2setup: test no_such_test_name is not in tests/unittests/e2/e2_setup_procedure_test.cpp",
            inventory.check(self.doc),
        )

    def test_specification_version_bump(self):
        self.doc["specs"][0]["version"] = "v07.00 (2024-10)"
        self.assertTrue(any(err.startswith("e2ap: include/ocudu/asn1/e2ap/e2ap.h is generated from") for err in
                            inventory.check(self.doc)))

    def test_e3_modules_are_listed(self):
        modules = inventory.asn1_modules(features.ROOT)
        pdus = [choices["msg"] for choices in modules.values() if "msg" in choices]
        self.assertTrue(pdus)
        for alternatives in pdus:
            self.assertIn("setupRequest", alternatives)
            self.assertIn("subscriptionResponse", alternatives)


class ReportTest(unittest.TestCase):
    def test_measurement_audit_follows_the_matrix(self):
        doc = features.load()
        before = report.render_kpm_audit(doc)
        self.assertIn(
            "| `DRB.UEThpDl` | TS 28.552 5.1.1.3.1 | DU | E2 node, UE | noLabel, plmnID, sliceID, fiveQI | yes | "
            "implemented |",
            before,
        )
        self.assertIn("| `RRU.PrbUsedDl` | TS 28.552 5.1.1.2.5 | DU | E2 node, UE | node: noLabel, plmnID, sliceID; UE: noLabel |", before)
        item = features.items_by_id(doc)["e2sm_kpm.meas.DRB.UEThpDl"]
        item.update(status="not_implemented", filled="no", provider="", levels="", ref="KPM-01")
        del item["node_labels"], item["ue_labels"]
        after = report.render_kpm_audit(doc)
        self.assertNotEqual(before, after)
        self.assertIn("| `DRB.UEThpDl` | TS 28.552 5.1.1.3.1 | none | no |", after)


    def test_labels_are_fields_of_a_measurement_label_at_an_advertised_level(self):
        doc = features.load()
        item = features.items_by_id(doc)["e2sm_kpm.meas.RRU.PrbUsedDl"]
        self.assertEqual(features.validate(doc), [])
        item["node_labels"] = "slice, qos"
        self.assertTrue(any("node_labels must list" in error for error in features.validate(doc)))
        item["node_labels"] = "slice"
        item["levels"] = "ue"
        self.assertTrue(any("not advertised at the node level" in error for error in features.validate(doc)))

    def test_report_lists_coverage_and_divergences(self):
        doc = features.load()
        page = report.render_conformance(doc)
        self.assertIn("| E2SM-LLC | v01.00.05 (ASN.1 r005-v01.01) | partial |", page)
        self.assertIn("| E2 Setup | 8.3.1 |  | implemented | `e2_setup_procedure_test.cpp::", page)
        item = features.items_by_id(doc)["e2ap.proc.reset"]
        item["notes"] = "Kept. Divergence: made up for the test."
        item["ref"]   = "E2M-01"
        page = report.render_conformance(doc)
        self.assertIn("| E2AP | `e2ap.proc.reset` | Made up for the test. |", page)


if __name__ == "__main__":
    unittest.main()
