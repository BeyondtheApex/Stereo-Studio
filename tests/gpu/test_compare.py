"""The recorder's clock measurements may vary, image semantics may not."""
import copy
import json
import math
from pathlib import Path
import tempfile
import unittest
from compare import capture_files


class ManifestTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        (self.folder / "sample").mkdir()
        (self.folder / "sample" / "linear.exr").write_bytes(b"frame")
        self.entry = dict(index=0, version=567, path="sample", files=["linear.exr"],
                          status="written", nonFiniteSamples=0, invalidDepth=0, imageBytes=5,
                          eyes=["left", "right"], queueMs=0, admissionMs=0, copyMs=0, writeMs=0, latencyMs=0,
                          timing=dict(physicsTick=42, sampleSeconds=.35))
        self.baseline = self.record(self.entry)

    def record(self, entry, sidecar=None):
        (self.folder / "manifest.jsonl").write_text(json.dumps(entry) + "\n", encoding="utf8")
        (self.folder / "sample" / "frame.json").write_text(json.dumps(sidecar or entry), encoding="utf8")
        return capture_files(self.folder)

    def test_preserve_costs_and_logical_times(self):
        entry = copy.deepcopy(self.entry)
        entry.update(queueMs=.02, latencyMs=.02)
        updated = self.record(entry)
        self.assertEqual(self.baseline[0], updated[0])
        self.assertNotEqual(self.baseline[1], updated[1])
        entry["timing"]["sampleSeconds"] += .00001
        self.assertNotEqual(updated[0], self.record(entry)[0])
        self.assertNotEqual(updated[0], self.record(dict(self.entry, version=568))[0])

    def test_payload_and_invalid_writer_state(self):
        (self.folder / "sample" / "linear.exr").write_bytes(b"other")
        self.assertNotEqual(self.baseline[0], self.record(self.entry)[0])
        for change in (dict(status="dropped"), dict(eyes=["right", "left"]),
                       dict(nonFiniteSamples=1), dict(writeMs=math.inf),
                       dict(admissionMs=-1), dict(files=["missing.exr"])):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                self.record(dict(self.entry, **change))
        with self.assertRaisesRegex(RuntimeError, "inconsistent capture manifest"):
            self.record(self.entry, dict(self.entry, version=0))


if __name__ == "__main__":
    unittest.main()
