"""Integrity and ordering checks shared by the fixed input performance loads."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

from paired import measure, paired, schedule


class Pairing(unittest.TestCase):
    @staticmethod
    def records():
        for pair, order, a, b in (("x", "ab", 8, 9), ("y", "ba", 13, 8), ("z", "aa", 11, 9)):
            for case, value in zip(order, (a, b)):
                yield dict(pair=pair, order=order, case=case, work=value)

    def test_balanced(self):
        orders = ["aa", "ab", "bb", "ba"]
        entries = list(schedule(6, orders))
        self.assertEqual(len(set(group for group, _ in entries)), 24)
        for i in range(0, len(entries), 4):
            self.assertCountEqual([pair for _, pair in entries[i:i+4]], orders)
        self.assertEqual([order for _, order in entries[4:8]], ["bb", "ab", "aa", "ba"])
        with self.assertRaises(ValueError):
            list(schedule(3, orders))
        with self.assertRaises(ValueError):
            list(schedule(2, ["a"]))

    def test_direction(self):
        cases, _, delta, by_order = paired(list(self.records()), ["work"], "ab")
        self.assertEqual(len(cases["a"]), 4)
        self.assertEqual(delta["ab"]["work"]["median"], 3)
        self.assertEqual(by_order["ab"]["work"]["median"], 1)
        self.assertEqual(by_order["ba"]["work"]["median"], 5)
        self.assertEqual(delta["aa"]["work"]["negative"], 1)

    def test_reject_mismatches(self):
        data = list(self.records())
        for malformed in ([], data[:-1], data + data, [*data[:1], *data[2:3]],
                          [dict(data[0], case="b"), *data[1:]],
                          [dict(data[0], work=float("inf")), *data[1:]]):
            with self.assertRaises(ValueError):
                paired(malformed, ["work"], "ab")

    def test_changed_inputs(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "measurement"
            command = [sys.executable, "-B", "-c", "print('measured')"]
            entries = [("pair", "aa", "a", command, root / name) for name in ("first", "second")]
            with self.assertRaises(ValueError):
                measure(root, {"inputs": ["old"]}, entries, lambda: ["new"], key="inputs")
            self.assertFalse((root / "verified.json").exists())
            for *_, folder in entries:
                self.assertEqual(json.loads((folder / "run.json").read_text())["argv"], command)
                self.assertEqual((folder / "stdout.log").read_text().strip(), "measured")
            with self.assertRaises(FileExistsError):
                measure(root, {"inputs": ["new"]}, entries, lambda: ["new"], key="inputs")


if __name__ == "__main__":
    unittest.main()
