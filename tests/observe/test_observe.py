"""Invoke the production CLI and inspect its PNG, JSON, CSV and decoded MP4 evidence."""
from __future__ import annotations

import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import imageio_ffmpeg
from PIL import Image, ImageDraw

ENGINE = Path(__file__).resolve().parents[2]
SCRIPT = ENGINE / "tools/observe/observe.py"
WORK = ENGINE.parent / "engine-work/observe"
SIZE = (160, 96)


def frame(folder, index, value, *, right=False, patch=None, size=SIZE):
    folder.mkdir(exist_ok=True)
    suffix = "-right" if right else ""
    file = folder / f"f{index:06d}{suffix}.png"
    image = Image.new("RGB", size, (value,) * 3)
    if patch:
        ImageDraw.Draw(image).rectangle(patch, fill="white")
    image.save(file)
    return file


class ObserveRegression(unittest.TestCase):
    def setUp(self):
        WORK.mkdir(parents=True, exist_ok=True)
        temp = tempfile.TemporaryDirectory(dir=WORK, prefix="case-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.input = self.root / "candidate"
        self.ref = self.root / "reference"
        self.out = self.root / "report"

    def cli(self, *args, status=0, video=False):
        cmd = [sys.executable, "-B", str(SCRIPT), "--input", str(self.input), "--out", str(self.out),
               "--strict", *map(str, args)]
        if not video:
            cmd.append("--no-video")
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode, status, f"{cmd}\nstdout {result.stdout}\nstderr {result.stderr}")
        if status == 2:
            return result.stderr
        report = json.loads((self.out / "report.json").read_text(encoding="utf-8"))
        self.assertEqual(json.loads(result.stdout)["count"], report["count"])
        with (self.out / "timeline.csv").open(encoding="utf-8") as file:
            self.assertEqual(len(list(csv.DictReader(file))), report["count"])
        self.assertIn("report.json", (self.out / "index.html").read_text(encoding="utf-8"))
        for artifact in report["artifacts"]:
            path = self.out / artifact
            self.assertGreater(path.stat().st_size, 0)
            if artifact.endswith(".png"):
                with Image.open(path) as image:
                    image.verify()
        return report

    def test_matched_stereo_and_video(self):
        for i in range(6):
            for folder in (self.input, self.ref):
                frame(folder, i * 3 + 10, 30 + i * 10)
                frame(folder, i * 3 + 10, 60 + i * 10, right=True)
        report = self.cli("--reference", self.ref, "--fps", 24, "--frame-step", 3,
                          "--keys", 4, "--stereo", "required", "--reference-limit", 0, video=True)
        self.assertEqual(report["counts"], {})
        self.assertEqual(len(report["keys"]), 4)
        self.assertEqual((report["keys"][0], report["keys"][-1]), (10, 25))
        for i, row in enumerate(report["frames"]):
            self.assertAlmostEqual(row["movieSeconds"], i / 24)
            self.assertEqual(row["beforeRight"]["peak"], 0)
            self.assertEqual(row["beforeLeft"]["mae"], 0)
            self.assertAlmostEqual(row["stereo"]["mae"], 30 / 255)
            self.assertEqual(row["stereo"]["changedChannels"], 3 * SIZE[0] * SIZE[1])
        for name in ("timeline", "stereo", "comparison"):
            stream = imageio_ffmpeg.read_frames(str(self.out / (name + ".mp4")), pix_fmt="rgb24")
            meta = next(stream)
            self.assertAlmostEqual(meta["fps"], 24)
            if name == "timeline":
                self.assertEqual(meta["size"], SIZE)
            count = 0
            for i, pixels in enumerate(stream):
                count += 1
                if name == "timeline":
                    self.assertLessEqual(abs(pixels[0] - (30 + i * 10)), 3)
            self.assertEqual(count, 6)
        with Image.open(self.out / "stereo.png") as sheet:
            width = sheet.width // 3
            self.assertEqual([sheet.getpixel((width * j + 18, 50))[0] for j in range(3)], [30, 60, 120])
        original = (self.out / "report.json").read_bytes()
        self.assertIn("Refusing to replace", self.cli(status=2))
        self.assertEqual(original, (self.out / "report.json").read_bytes())

    def test_per_eye_failures_and_tile_bounds(self):
        for i in range(11):
            value = 40 + i
            frame(self.input, i, 0 if i == 1 else 43 if i == 4 else value)
            patch = (80, 32, 99, 47) if i == 6 else None
            frame(self.input, i, 240 if i == 8 else 80 + i, right=True, patch=patch)
        report = self.cli("--keys", 5, status=1)
        findings = {(event["kind"], event.get("eye"), event["frame"]): event for event in report["findings"]}
        self.assertIn(("black", "left", 1), findings)
        self.assertEqual(findings["repeated", "left", 4]["first"], 3)
        local = findings["high_frequency", "right", 6]
        self.assertEqual(local["tileXYXY"], [80, 32, 100, 48])
        self.assertEqual(local["neighbors"], [5, 7])
        self.assertGreater(findings["high_frequency", "right", 8]["reversal"], .5)
        self.assertEqual(report["counts"]["black"], 1)
        self.assertEqual(report["counts"]["repeated"], 1)
        self.assertIsNone(report["frames"][0]["left"]["reversal"])
        self.assertIsNone(report["frames"][-1]["right"]["reversal"])

    def test_reference_pairing_and_gap_no_false_temporal_match(self):
        frame(self.input, 10, 40)
        frame(self.input, 10, 40, right=True)
        frame(self.input, 11, 45, right=True)
        frame(self.input, 12, 40)
        frame(self.input, 13, 45)
        frame(self.input, 13, 142, right=True)
        frame(self.ref, 9, 100)
        frame(self.ref, 10, 40)
        frame(self.ref, 10, 40, right=True)
        frame(self.ref, 13, 45)
        frame(self.ref, 13, 42, right=True)
        report = self.cli("--reference", self.ref, "--reference-limit", .1, status=1)
        events = {(event["kind"], event["frame"]): event for event in report["findings"]}
        for event in (("frame_step", 12), ("missing_right", 12), ("missing_left", 11),
                      ("missing_candidate", 9), ("missing_reference", 12), ("same_eyes", 10)):
            self.assertIn(event, events)
        self.assertIsNone(events["missing_left", 11]["movieIndex"])
        self.assertEqual(events["reference_change", 13]["eye"], "right")
        self.assertAlmostEqual(events["reference_change", 13]["mae"], 100 / 255)
        self.assertNotIn("repeated", report["counts"])
        self.assertNotIn("high_frequency", report["counts"])

    def test_capture_time_and_drops(self):
        self.input.mkdir()
        bundle = self.input / "f00000000_555"
        frame(bundle, 0, 40).rename(bundle / "left.png")
        manifest = [{"index": 0, "frame": 555, "status": "written", "version": 7, "timeSeconds": 9.75,
                     "path": bundle.name, "files": ["left.png"]},
                    {"index": 1, "frame": 556, "status": "dropped"}]
        (self.input / "manifest.jsonl").write_text("\n".join(map(json.dumps, manifest)), encoding="utf-8")
        report = self.cli(status=1)
        self.assertEqual(report["counts"], {"capture_gap": 1})
        self.assertEqual(report["keys"], [555])
        self.assertEqual(report["frames"][0]["sourceSeconds"], 9.75)
        self.assertEqual(report["frames"][0]["version"], 7)

    def test_sparse_flash_window(self):
        for i, value in enumerate((64, 255, 64)):
            frame(self.input, i * 6, value)
        report = self.cli("--fps", 5, "--stride", 6, status=1)
        self.assertEqual(report["counts"], {"high_frequency": 1})
        flash, = report["findings"]
        self.assertEqual(flash["neighbors"], [0, 12])
        self.assertEqual(flash["timeBasis"], "playback_grid")
        self.assertEqual(flash["sampleSeconds"], [0., .2, .4])
        self.assertEqual(flash["windowSeconds"], .4)
        self.assertIn("sampleSeconds", (self.out / "index.html").read_text(encoding="utf-8"))

    def instant(self,indices,extra=()):
        self.input.mkdir()
        entries=[]
        for i,(fid,index) in enumerate(zip((12,39,41),indices,strict=True)):
            folder=self.input/str(fid)
            frame(folder,fid,88+i).rename(folder/"left.png")
            row=dict(frame=fid,timeSeconds=fid/30,status="written",path=folder.name,files=["left.png"])
            if index is not None:
                row["index"]=index
            entries.append(row)
        entries.extend(extra)
        (self.input/"manifest.jsonl").write_text("\n".join(map(json.dumps,entries)),encoding="utf8")

    def test_instant_cues_are_contiguous_when_submissions_are(self):
        self.instant((0,1,2))
        report=self.cli()
        self.assertEqual(report["continuity"],"submission")
        self.assertEqual([r["submission"] for r in report["frames"]],[0,1,2])
        self.assertTrue(all("stepMAE" in r["left"] for r in report["frames"][1:]))

    def test_indexed_explicit_stride_still_uses_render_frames(self):
        self.instant((0,1,2))
        report=self.cli("--stride",2,status=1)
        self.assertEqual(report["counts"],{"frame_step":1})
        self.assertEqual(report["continuity"],"frame")
        self.assertNotIn("stepMAE",report["frames"][1]["left"])

    def test_indexed_missing_submission_breaks_temporal_window(self):
        self.instant((0,2,3))
        r=self.cli(status=1)
        self.assertEqual(r["counts"],{"submission_gap":1})
        self.assertEqual(r["findings"][0]["expected"],1)
        self.assertNotIn("stepMAE",r["frames"][1]["left"])
        self.assertIn("stepMAE",r["frames"][2]["left"])

    def test_recorded_grouped_drops_break_the_window_once(self):
        self.instant((0,4,5),[dict(frame=22,index=1,status="gaps",count=3,dropped=3,lastFrame=33)])
        r=self.cli(status=1)
        self.assertEqual(r["counts"],{"capture_gap":1})
        self.assertEqual(r["findings"][0]["lastFrame"],33)
        self.assertNotIn("stepMAE",r["frames"][1]["left"])

    def test_partial_submission_indices_are_ambiguous(self):
        self.instant((0,None,2))
        self.assertIn("submission index",self.cli(status=2))

    def test_never_accept_nonpositive_grouped_drop_counts(self):
        self.instant((0,2,3),[dict(frame=22,index=1,status="gaps",count=0)])
        self.assertIn("positive grouped gap count",self.cli(status=2))

    def test_flash_window_uses_anchor_times_even_on_clock_reset(self):
        self.input.mkdir()
        entries = []
        for i, time in enumerate((8, 8.02, 8.031, 0)):
            folder = self.input / str(i)
            frame(folder, i, 255 if i % 2 else 64).rename(folder / "left.png")
            entries.append({"frame": i, "timeSeconds": time, "status": "written",
                            "path": folder.name, "files": ["left.png"]})
        (self.input / "manifest.jsonl").write_text("\n".join(map(json.dumps, entries)), encoding="utf-8")
        report = self.cli("--fps", 1, status=1)
        self.assertEqual(report["counts"], {"high_frequency": 2})
        first, reset = report["findings"]
        self.assertEqual(first["timeBasis"], "manifest")
        self.assertAlmostEqual(first["windowSeconds"], .031)
        self.assertEqual(reset["sampleSeconds"], [8.02, 8.031, 0.])
        self.assertIsNone(reset["windowSeconds"])

    def test_bad_input_is_not_a_pass(self):
        frame(self.input, 0, 120)
        frame(self.input, 1, 100, size=(128, 96))
        self.assertIn("expected 160x96", self.cli(status=2))
        frame(self.input, 1, 101).write_bytes(b"truncated")
        self.assertIn("PNG decode failed", self.cli(status=2))
        (self.input / "manifest.jsonl").write_text('{"frame":0,"path":"../","files":["left.png"],"status":"written"}')
        self.assertIn("outside take", self.cli(status=2))

    def test_odd_image_and_one_pixel_change(self):
        for i in range(3):
            frame(self.input, i, 128, size=(641, 481), patch=(i, 100, i, 100))
        report = self.cli("--stereo", "required", status=1, video=True)
        self.assertEqual(report["counts"], {"missing_right": 3})
        stream = imageio_ffmpeg.read_frames(str(self.out / "timeline.mp4"))
        self.assertEqual(next(stream)["size"], (640, 480))
        self.assertEqual(sum(1 for _ in stream), 3)


if __name__ == "__main__":
    unittest.main(verbosity=2)
