"""Independent checks on installed_startup records, without launching a player."""
import json
import unittest

from installed_startup import TIMES, compare, startup


class StartupTests(unittest.TestCase):
    def setUp(self):
        self.data = {k + "_ms": 1.0 for k in TIMES}
        self.data.update(to_handoff_ms=len(TIMES), render_extent=[1920, 1080], multiview_limit=6,
                         program=dict(bytes=64, read_ms=0.1, json_ms=0.6, typed_ms=0.2))

    def read(self, detailed=True, copies=1):
        text = ("host_startup " + json.dumps(self.data) + "\n") * copies
        return startup(text, [1920, 1080], 64, detailed)

    def test_nested(self):
        times, parts = self.read()
        self.assertEqual(times["to_handoff_ms"], len(TIMES))
        self.assertAlmostEqual(sum(parts.values()), 0.9)
        self.assertRaises(ValueError, self.read, copies=2)
        for key, bad in (("bytes", 63), ("json_ms", 1), ("typed_ms", -1), ("read_ms", float("inf"))):
            with self.subTest(key=key):
                source = self.data["program"]
                original = source[key]
                source[key] = bad
                self.assertRaises(ValueError, self.read)
                source[key] = original

    def test_control(self):
        del self.data["program"]
        self.assertFalse(self.read(False)[1])
        self.assertRaises(KeyError, self.read)
        self.data["to_handoff_ms"] += 0.01
        self.assertRaises(ValueError, self.read, False)

    def test_twins(self):
        a, b, c = ([dict(ms=base + i) for i in range(4)] for base in (4, 6, 5))
        stats = compare([a, b, c])["ms"]
        self.assertEqual((stats["paired"], stats["twin"], stats["up"]), (1, -1, 0))
        self.assertEqual(stats["controlMax"], 2)
        self.assertRaises(ValueError, compare, [a, b, c[:-1]])
        b[2] = dict(other=6)
        self.assertRaises(ValueError, compare, [a, b, c])


if __name__ == "__main__":
    unittest.main()
