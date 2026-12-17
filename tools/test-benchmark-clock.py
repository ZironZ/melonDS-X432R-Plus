#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("benchmark", Path(__file__).with_name("benchmark-renderers.py"))
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


class PresentationClockTests(unittest.TestCase):
    def setUp(self):
        self.rows = [dict(frame=str(i), present_counter=str(100+i*12345),
                          present_frequency="10000000", present_interval_us="1235") for i in range(4)]

    def test_exact_timing_window_includes_preceding_endpoint(self):
        clock = benchmark.presentation_clock(self.rows, 1, 4)
        self.assertEqual((clock["startCounter"], clock["endCounter"]), (100, 37135))

    def test_historical_csv(self):
        self.assertIsNone(benchmark.presentation_clock([dict(frame="0")], 1, 4))

    def test_missing_preceding_endpoint(self):
        with self.assertRaises(ValueError): benchmark.presentation_clock(self.rows[1:], 1, 4)

    def test_frequency_changes(self):
        self.rows[2]["present_frequency"] = "1"
        with self.assertRaises(ValueError): benchmark.presentation_clock(self.rows, 1, 4)

    def test_nonpositive_frequency(self):
        for row in self.rows: row["present_frequency"] = "0"
        with self.assertRaises(ValueError): benchmark.presentation_clock(self.rows, 1, 4)

    def test_nonmonotonic_clock(self):
        self.rows[2]["present_counter"] = self.rows[1]["present_counter"]
        with self.assertRaises(ValueError): benchmark.presentation_clock(self.rows, 1, 4)

    def test_interval_mismatch(self):
        self.rows[2]["present_interval_us"] = "9"
        with self.assertRaises(ValueError): benchmark.presentation_clock(self.rows, 1, 4)


if __name__ == "__main__": unittest.main()
