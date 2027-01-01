"""Compare stereo world landmarks with synthetic linear-metre EXR anchor depths."""
from __future__ import annotations

import importlib.util
import json
import shutil
import unittest

import numpy as np

import test_observe as base
import test_controls as control
from test_motion import save
from test_views import view

HAS_OPENEXR = importlib.util.find_spec("OpenEXR") is not None


class DepthOptions(unittest.TestCase):
    setUp = base.ObserveRegression.setUp
    cli = base.ObserveRegression.cli
    csv = control.ControlRegression.csv

    def prepare(self, *, active=True, shutter=False):
        self.input.mkdir()
        self.folder = self.input/"shot"
        base.frame(self.folder, 0, 80).rename(self.folder/"left.png")
        base.frame(self.folder, 0, 100, right=True).rename(self.folder/"right.png")
        entry = dict(index=0, frame=0, version=1<<40, timeSeconds=0., status="written", path="shot",
                     timing=dict(physicsTick=0, sampleSeconds=0), files=["left.png","right.png"], depthMeters=active)
        if active:
            entry["files"].append("linear.exr")
        if shutter:
            entry["shutter"] = dict(exposureIndex=7, openSeconds=-.01, closeSeconds=.01, taps=[
                dict(frame=0, version=1<<40, tick=0, seconds=0, animationSeconds=0, weight=1.)])
        (self.input/"manifest.jsonl").write_text(json.dumps(entry)+"\n", encoding="utf8")
        self.args = ["--views", save(self.root/"v.csv", [view()]),
                     "--mesh-audit", save(self.root/"m.csv",[control.mesh(0)])]

    def test_no_depth_take_works_without_extra_dependencies(self):
        self.prepare(active=False)
        report = self.cli(*self.args, "--view-depth")
        stats = report["motion"]["views"]["depth"]
        self.assertEqual((stats["eligible"], stats["loaded"], stats["missing"]), (1,0,1))
        self.assertEqual(self.csv("projections.csv")[0]["leftZStatus"], "")

    def test_depth_is_opt_in(self):
        self.prepare()
        (self.folder/"linear.exr").write_bytes(b"not an EXR")
        report = self.cli(*self.args)
        self.assertNotIn("depth", report["motion"]["views"])
        self.assertNotIn("leftZStatus", self.csv("projections.csv")[0])

    def test_manifest_depth_without_exr(self):
        self.prepare()
        path = self.input/"manifest.jsonl"
        data = json.loads(path.read_text(encoding="utf-8"))
        data["files"].remove("linear.exr")
        path.write_text(json.dumps(data)+"\n", encoding="utf-8")
        r = self.cli(*self.args, "--view-depth", status=1)
        self.assertEqual(r["counts"], {"depth_mismatch":1})

    def test_control_must_be_a_distinct_take(self):
        self.prepare()
        self.assertIn("distinct camera",self.cli(*self.args,"--view-depth","--prop-control",self.input,
                      "--prop-radius-m",.25,"--metrics",self.root/"metrics.csv",status=2))

    def test_dependencies(self):
        base.frame(self.input,0,80)
        self.assertIn("manifest",self.cli("--views",save(self.root/"v.csv",[view()]),"--view-depth",status=2))

    def test_invalid_tolerance(self):
        self.prepare()
        self.assertIn("tolerance",self.cli(*self.args,"--view-depth","--depth-tolerance-mm","-1",status=2))

    @unittest.skipIf(HAS_OPENEXR, "OpenEXR available, missing dependency path not relevant")
    def test_explicit_exr_request_without_module(self):
        self.prepare()
        self.assertIn("OpenEXR",self.cli(*self.args,"--view-depth",status=2))


@unittest.skipUnless(HAS_OPENEXR, "Install the optional OpenEXR Python package")
class AnchorDepth(unittest.TestCase):
    setUp = base.ObserveRegression.setUp
    cli = base.ObserveRegression.cli
    csv = control.ControlRegression.csv
    prepare = DepthOptions.prepare

    def write(self, left=None, right=None, *, shutter=False, half=False, single=False,
              swapped=False, change=None):
        import OpenEXR
        self.prepare(shutter=shutter)
        parts = []
        for eye, image in (("left",left), ("right",right)):
            if single and eye == "right":
                break
            z = image if image is not None else np.full((96,160), 2.)
            z = z.astype(np.float16 if half else np.float32)
            header = dict(name=eye, view=eye, studioFrameId="0", studioWorldVersion=str(1<<40),
                          studioPhysicsTick="0", studioTimeSeconds=0., studioSampleSeconds=0.,
                          studioDepthUnits="metres, positive axial, zero invalid")
            if shutter:
                header.update(studioDepthTimeSeconds=0., studioExposureIndex="7")
            if change and eye=="left":
                header.update(change)
            parts.append(OpenEXR.Part(header, {"Z":z}, eye))
        if swapped:
            parts.reverse()
        OpenEXR.File(parts).write(str(self.folder/"linear.exr"))

    def test_stage_depth_counts_queries_not_intersection_pairs(self):
        from test_stage import stage
        self.write(np.full((96,160),1.95),np.full((96,160),1.97),shutter=True)
        log=save(self.root/"stage.csv",[stage(0,0.,13)])
        r=self.cli(*self.args,"--stage-audit",log,"--view-depth",status=1)
        self.assertEqual(r["counts"],dict(stage_crossing=1))
        self.assertEqual(r["motion"]["stage"]["crossingWitnesses"],
                         dict(projected=1,insideBothEyes=1,withDepthBothEyes=1,nearerInBothEyes=1))
        peak=self.csv("stage-spans.csv")[0]
        self.assertEqual((peak["leftAZStatus"],peak["rightBZStatus"]),("nearer","nearer"))
        self.assertAlmostEqual(float(peak["rightBZDeltaMm"]),30.,places=3)
        self.assertEqual(self.csv("review-clips.csv")[0]["leftBZStatus"],"nearer")
        self.assertIn("两眼见证点前方都有更近表面",(self.out/"index.html").read_text(encoding="utf8"))
        self.assertEqual(self.csv("exposures.csv")[0]["stagePartsCrossings"],"13")

    def test_stage_depth_distinguishes_one_occluded_eye(self):
        from test_stage import stage
        self.write(np.full((96,160),1.95))
        log=save(self.root/"stage.csv",[stage(0,0.,1)])
        r=self.cli(*self.args,"--stage-audit",log,"--view-depth",status=1)
        evidence=r["motion"]["stage"]["crossingWitnesses"]
        self.assertEqual((evidence["withDepthBothEyes"],evidence["nearerInBothEyes"]),(1,0))
        peak=self.csv("stage.csv")[0]
        self.assertEqual((peak["leftBZStatus"],peak["rightAZStatus"]),("nearer","compatible"))

    def test_stereo_depth_not_part_order(self):
        self.write(np.full((96,160), 1.95), np.full((96,160), 2.1), swapped=True)
        report = self.cli(*self.args, "--view-depth")
        views = report["motion"]["views"]
        self.assertEqual(views["depth"]["perEye"], dict(left={"nearer":2},right={"farther":2}))
        record = self.csv("projections.csv")[0]
        self.assertEqual((record["leftZPixelX"], record["leftZPixelY"]), ("80","48"))
        self.assertEqual(record["rightZPixelX"], "79")
        self.assertAlmostEqual(float(record["leftZDeltaMm"]), 50., places=3)
        self.assertAlmostEqual(float(record["rightZDeltaMm"]), -100., places=3)
        self.assertEqual(record["leftZValidPixels"], "9")
        self.assertEqual(record["leftZCenter"], "nearer")
        html = (self.out/"index.html").read_text(encoding="utf8")
        self.assertIn("前方另有表面", html)

    def test_mixed_edge_and_invalid_center(self):
        left = np.full((96,160), 1.99)
        left[47,81] = 2.1
        right = np.full((96,160), 2.)
        right[48,79] = 0
        self.write(left, right)
        self.cli(*self.args, "--view-depth")
        row = self.csv("projections.csv")[0]
        self.assertEqual((row["leftZStatus"], row["leftZCenter"]), ("mixed", "nearer"))
        self.assertLess(float(row["leftZMinDeltaMm"]), -90)
        self.assertEqual(row["rightZStatus"], "invalid")
        self.assertEqual(row["rightZDeltaMm"], "")

    def test_invalid_neighbor_never_confirms_occlusion(self):
        z = np.full((96,160), 1.9)
        z[48,81] = 0
        self.write(z)
        self.cli(*self.args, "--view-depth")
        row = self.csv("projections.csv")[0]
        self.assertEqual(row["leftZStatus"], "mixed")
        self.assertEqual(row["leftZValidPixels"], "8")
        self.assertEqual(row["rightZStatus"], "compatible")

    def test_depth_tolerance(self):
        self.write(np.full((96,160),1.9995))
        self.cli(*self.args, "--view-depth", "--depth-tolerance-mm", ".1")
        self.assertEqual(self.csv("projections.csv")[0]["leftZStatus"], "nearer")

    def test_composite_evaluates_anchor_only(self):
        self.write(shutter=True)
        report = self.cli(*self.args, "--view-depth")
        self.assertEqual(report["motion"]["views"]["depth"]["integrated"], 1)
        crop = report["motion"]["locations"][0]["raster"]
        self.assertTrue(crop["anchorOnly"])
        self.assertEqual(crop["points"]["pointA"]["left"]["depth"]["status"], "compatible")

    def rejected(self):
        report = self.cli(*self.args, "--view-depth", status=1)
        self.assertEqual(report["counts"], {"depth_mismatch":1})
        self.assertEqual(report["motion"]["views"]["depth"]["excluded"], 1)
        self.assertEqual(self.csv("projections.csv")[0]["leftZStatus"], "")

    def test_missing_eye(self):
        self.write(single=True)
        self.rejected()

    def test_wrong_time(self):
        self.write(shutter=True, change=dict(studioDepthTimeSeconds=.25))
        self.rejected()

    def test_wrong_epoch(self):
        self.write(change=dict(studioWorldVersion=str(2<<40)))
        self.rejected()

    def test_exposure_metadata_on_instant(self):
        self.write(change=dict(studioExposureIndex="7"))
        self.rejected()

    def test_wrong_taps_with_same_exposure_index(self):
        self.write(shutter=True, change=dict(studioShutter='{"exposureIndex":7,"taps":[]}'))
        self.rejected()

    def test_wrong_units(self):
        self.write(change=dict(studioDepthUnits="normalized depth"))
        self.rejected()

    def test_wrong_raster_size(self):
        self.write(np.full((95,160),2.), np.full((95,160),2.))
        self.rejected()

    def test_half_depth_rejected(self):
        self.write(half=True)
        self.rejected()

    def test_missing_exr(self):
        self.prepare()
        self.rejected()


@unittest.skipUnless(HAS_OPENEXR, "Install the optional OpenEXR Python package")
class PropControl(unittest.TestCase):
    setUp = base.ObserveRegression.setUp
    cli = base.ObserveRegression.cli
    csv = control.ControlRegression.csv
    prepare = DepthOptions.prepare

    def record(self, *, wrong_z=False, wrong_alpha=False, shutter=False, wrong_clock=False,
               unchanged=False, stale=False):
        import OpenEXR
        self.prepare(shutter=shutter)
        shutil.copytree(self.input,self.ref)
        args = [*self.args, "--prop-radius-m",.25,"--view-depth","--prop-control",self.ref,
                "--metrics",save(self.root/"metrics.csv",[dict(frame=0,tick=0,time_s=0,prop_enabled=1,
                                                              prop_x=0,prop_y=1,prop_z=0)])]
        if wrong_clock or stale:
            path = self.ref/"manifest.jsonl"
            data = json.loads(path.read_text(encoding="utf8"))
            data["index" if wrong_clock else "frame"] = 42
            path.write_text(json.dumps(data),encoding="utf8")
        for root in (self.input,self.ref):
            parts = []
            for eye in ("left","right"):
                z = np.full((96,160),1.4,np.float32)
                rgba = np.ones((96,160,4),np.float16)
                if root == self.ref:
                    if not unchanged:
                        # A single representable step, in different channels for each eye.
                        rgba[48,80,0 if eye=="left" else 2] = np.nextafter(np.float16(1),np.float16(0))
                        rgba[0,0,1] = .9
                    if wrong_z and eye=="right":
                        z[0,0] = 0.
                    if wrong_alpha and eye=="right":
                        rgba[0,0,3] = 0.
                header = dict(name=eye,view=eye,studioFrameId="0",studioWorldVersion=str(1<<40),
                              studioPhysicsTick="0",studioTimeSeconds=0.,studioSampleSeconds=0.,
                              studioDepthUnits="metres, positive axial, zero invalid")
                parts.append(OpenEXR.Part(header,{"Z":z,"RGBA":rgba},eye))
            if root==self.ref:
                parts.reverse()
            OpenEXR.File(parts).write(str(root/"shot"/"linear.exr"))
        return args

    def test_numerical_colour_not_hue_and_foreground_depth_not_hidden(self):
        r = self.cli(*self.record())
        self.assertEqual(r["motion"]["views"]["depth"]["controls"],dict(matched=1,excluded=0))
        row, = self.csv("targets.csv")
        for side in ("left","right"):
            self.assertEqual(row[side+"Status"],"inside")
            self.assertEqual(row[side+"FrameChangedRGB"],"2")
            self.assertEqual(row[side+"ChangedRGB"],"1")
            self.assertEqual(row[side+"ForegroundWithRGB"],"1")
            self.assertAlmostEqual(float(row[side+"ChangedFraction"]),1/int(row[side+"Samples"]))
        self.assertIn("瞬时球色对照",(self.out/"index.html").read_text(encoding="utf8"))

    def test_unchanged_colour_does_not_change_geometric_coverage(self):
        self.cli(*self.record(unchanged=True))
        row, = self.csv("targets.csv")
        self.assertEqual(row["leftCoverage"],"1.0")
        self.assertEqual(row["leftChangedFraction"],"0.0")

    def reject(self,**changes):
        r = self.cli(*self.record(**changes),status=1)
        self.assertEqual(r["counts"],dict(prop_control_mismatch=1))
        self.assertEqual(r["motion"]["views"]["depth"]["controls"],dict(matched=0,excluded=1))
        row, = self.csv("targets.csv")
        self.assertEqual(row["leftChangedRGB"],"")
        self.assertGreater(int(row["leftSamples"]),0)

    def test_single_bad_depth_invalidates_both_colours_only(self):
        self.reject(wrong_z=True)

    def test_bad_alpha(self):
        self.reject(wrong_alpha=True)

    def test_shifted_submission(self):
        self.reject(wrong_clock=True)

    def test_different_frame_set(self):
        self.assertIn("frame set",self.cli(*self.record(stale=True),status=2))

    def test_integrated_colour_is_not_a_control(self):
        self.assertIn("instant",self.cli(*self.record(shutter=True),status=2))


if __name__=="__main__":
    unittest.main()
