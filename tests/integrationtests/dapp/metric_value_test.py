#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright (C) 2026 DeepSig Inc.
# SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
# SPDX-License-Identifier: BSD-3-Clause-Clear
# SPDX-License-Identifier: BSD-3-Clause-Open-MPI

"""The dummy-RU drivers read every kind of metric value that a package may export.

``metrics get`` returns ``TypedValue`` samples. The drivers used to read counters only, so the metrics of a
package with one real-valued metric could not be read at all and the package matrix reported it as failed.
"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from dummy_ru_e2e_test import metric_value  # noqa: E402


def sample(value):
    return {"name": "metric", "value": value}


class MetricValueTest(unittest.TestCase):
    def test_a_counter_is_an_integer(self):
        self.assertEqual(metric_value(sample({"unsignedValue": "hex:00000000000001d1"})), 465)
        self.assertEqual(metric_value(sample({"unsignedValue": 7})), 7)

    def test_the_other_kinds_are_returned_as_printed(self):
        self.assertEqual(metric_value(sample({"signedValue": -3})), -3)
        self.assertEqual(metric_value(sample({"realValue": 0.25})), 0.25)
        self.assertIs(metric_value(sample({"booleanValue": True})), True)
        self.assertEqual(metric_value(sample({"stringValue": "idle"})), "idle")
        self.assertEqual(metric_value(sample({"bytesValue": "hex:0102"})), "hex:0102")

    def test_a_malformed_value_is_refused(self):
        for value in ({}, {"unsignedValue": "465"}, {"unknownValue": 1}, {"realValue": 1.0, "signedValue": 1}):
            with self.assertRaises(RuntimeError):
                metric_value(sample(value))


if __name__ == "__main__":
    unittest.main()
