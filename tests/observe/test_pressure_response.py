"""Known world distances and two tiny, reversible exposure controls."""
from __future__ import annotations

import json
import unittest

import numpy as np

import pressure_response as pair
import test_observe as base
from test_depth import HAS_OPENEXR
from test_fingers import region
from test_motion import save
from test_views import view


class PixelGeometry(unittest.TestCase):
    def setUp(self):
        # Eye at (4, 5, 6), unit focal distance, NDC downwards.
        self.camera = np.array([[1,0,0,-4], [0,-1,0,5], [0,0,-1,6], [0,0,-1,6]], dtype=float)
        self.rgba = np.zeros((3,3,4), np.float16)
        self.z = np.full((3,3), 3., np.float32)
        self.point = np.array([6.,7.,3.])  # top right pixel, axial distance 3 metres

    def compare(self, colour, depth):
        return pair.compare_pixels((colour,depth), (self.rgba,self.z), self.camera, self.point, .065, 14., .01)

    def test_pixel_center_unprojects_to_known_world_position(self):
        sample = np.zeros((3,3), bool)
        sample[0,2] = True
        distance, = pair.distances(self.camera, sample, self.point, np.zeros_like(self.z), self.z)
        self.assertAlmostEqual(distance, 0., places=10)
        offset, = pair.distances(self.camera, sample, self.point + [0,.078,0], self.z)
        self.assertAlmostEqual(offset, .078, places=10)

    def test_shading_depth_and_edge_disagreement_counted_separately(self):
        colour, depth = self.rgba.copy(), self.z.copy()
        colour[0,2,0] = 1
        colour[2,2,1] = 1
        depth[0,2] = 0.
        depth[1,1] -= .001
        depth[0,1] += .000001
        report = self.compare(colour, depth)
        self.assertEqual([report[k] for k in pair.SUMS], [2,3,2,1,1,1])
        self.assertEqual(report["maxShellXY"], [1,1])
        self.assertEqual(report["changedBoundsXYXY"], [1,0,3,2])
        self.assertFalse(report["identicalBits"])

    def test_signed_zero_invalidates_strict_idle_control(self):
        colour = self.rgba.copy()
        colour[0,2,0] = -0.
        result = self.compare(colour, self.z)
        self.assertEqual(result["changedRGB"], 0)
        self.assertFalse(result["identicalBits"])

    def test_no_nonfinite_samples(self):
        broken = self.z.copy()
        broken[1,2] = np.nan
        with self.assertRaisesRegex(ValueError, "invalid colour"):
            self.compare(self.rgba, broken)


@unittest.skipUnless(HAS_OPENEXR, "optional OpenEXR module")
class PairedPressure(unittest.TestCase):
    setUp = base.ObserveRegression.setUp

    def make(self, folder, enabled=False, *, alter_idle=False, omit_change=False):
        import OpenEXR
        take = folder/"camera"/"take-001"
        take.mkdir(parents=True)
        physics = dict(prop={"radius":.065}, hand={"pressure":{}} if enabled else {})
        program = dict(world=dict(physics=physics), tracks=[dict(target="contact.pressure")] if enabled else [])
        (folder/"practice.ir.json").write_text(json.dumps(program), encoding="utf8")
        for name in ("actors.csv", "input.jsonl", "events.jsonl"):
            (folder/name).write_bytes(b"same")
        views, poses, entries, fingers = [], [], [], []
        for i in (0,1):
            current = enabled and i == 1
            item = dict(view(i), time_s=i, animation_s=i, simulation_s=i, display_s=i)
            views.append(item)
            poses.append(dict(item, sample_s=i, sim_s=i, prop_x=0, prop_y=1, prop_z=0, prop_enabled=1,
                              hand_x=0, hand_y=1, hand_z=.05, grip=i, grabbed=i, body_id=0, photo=1))
            for label in ("palm", "thumb", "index", "middle", "ring", "little"):
                fingers.append(dict(region(i,label,near=2 if current else 1), time_s=i,
                                    pressure_path="sparse" if current else "idle",
                                    pressure_strength=.5 if current else 0.))
            parts = []
            for eye in pair.SIDES:
                header = dict(name=eye, view=eye, studioFrameId=str(i), studioWorldVersion=str(item["version"]),
                              studioPhysicsTick=str(i), studioTimeSeconds=float(i), studioSampleSeconds=float(i),
                              studioDepthUnits="metres, positive axial, zero invalid")
                colour = np.ones((96,160,4), np.float16)
                depth = np.full((96,160), 1.938, np.float32)
                if (current and not omit_change) or (alter_idle and i == 0):
                    colour[48,80,1] = .5
                    depth[48,80] = 1.937
                parts.append(OpenEXR.Part(header, {"RGBA":colour, "Z":depth}, eye))
            path = take/str(i)
            path.mkdir()
            OpenEXR.File(parts).write(str(path/"linear.exr"))
            entries.append(dict(index=i, frame=i, version=item["version"], timeSeconds=i, path=str(i),
                                status="written", timing=dict(physicsTick=i, sampleSeconds=i), width=160, height=96,
                                eyes=list(pair.SIDES), files=["linear.exr"], depthMeters=True))
        (take/"manifest.jsonl").write_text("\n".join(map(json.dumps, entries)), encoding="utf8")
        save(folder/"views.csv", views)
        save(folder/"frames.csv", poses)
        save(folder/"fingers.csv", fingers)

    def test_known_stereo_effect_and_idle_controls(self):
        self.make(self.input, True)
        self.make(self.ref)
        report = pair.run(self.input,self.ref,.065)
        self.assertTrue(report["passed"])
        self.assertEqual(report["total"]["significantZWithRGB"], 2)
        self.assertEqual([r["deltaAreaMm2"] for r in report["eyes"]], [0.,0.,6.,6.])

    def test_wrong_reference(self):
        self.make(self.input, True)
        self.make(self.ref)
        with self.assertRaisesRegex(ValueError, "missing pressure"):
            pair.run(self.ref,self.input,.065)

    def test_other_ir_changes_disallowed(self):
        self.make(self.input, True)
        self.make(self.ref)
        path = self.ref/"practice.ir.json"
        extra = dict(json.loads(path.read_text(encoding="utf8")), samples=4)
        path.write_text(json.dumps(extra),encoding="utf8")
        with self.assertRaisesRegex(ValueError, "reference IR"):
            pair.run(self.input,self.ref,.065)

    def test_altered_camera_disallowed(self):
        self.make(self.input, True)
        self.make(self.ref)
        (self.ref/"views.csv").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "views.csv"):
            pair.run(self.input,self.ref,.065)

    def test_idle_changed(self):
        self.make(self.input, True, alter_idle=True)
        self.make(self.ref)
        report = pair.run(self.input,self.ref,.065)
        self.assertFalse(report["passed"])
        self.assertFalse(report["eyes"][0]["passed"])

    def test_unrendered_pressure(self):
        self.make(self.input, True, omit_change=True)
        self.make(self.ref)
        report = pair.run(self.input,self.ref,.065)
        self.assertFalse(report["passed"])
        self.assertEqual(report["eyes"][-1]["deltaAreaMm2"], 6.)
        self.assertEqual(report["eyes"][-1]["significantZ"], 0)


if __name__ == "__main__":
    unittest.main()
