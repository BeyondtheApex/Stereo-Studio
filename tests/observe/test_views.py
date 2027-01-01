"""Known two-eye pinhole transforms plus stale and mismatched diagnostic streams."""
import unittest

from PIL import Image

import test_observe as base
import test_controls as control
from test_framing import sample
from test_motion import save


def view(i=0, presentation=None, visible=True, xr=False):
    # Camera centre (0,1,2), -Z, 80 px focal length, 40 mm baseline,
    # 4 m off-axis convergence, 0.1 m to 10 m clip. Top is NDC -Y.
    seconds = i/120
    row = dict(frame=i, presentation=i if presentation is None else presentation,
               presented=int(visible), epoch=1, version=(1 << 40) | i, tick=i,
               time_s=seconds, animation_s=seconds, simulation_s=seconds, input_s=.125,
               display_s=seconds if visible else "", xr_predicted_ns=9007199264740993 if xr else "",
               width=160, height=96, headset=int(xr), near_m=.1, far_m=10,
               focus_m=1.8, convergence_m="" if xr else 4)
    for side, x in (("left", -.02), ("right", .02)):
        row.update({side+"_eye_"+k: a for k, a in zip("xyz", (x, 1, 2))})
        k = 10/9.9
        matrix = ((1, 0, -x/4, -x/2), (0, -80/48, 0, 80/48),
                  (0, 0, -k, 1.9*k), (0, 0, -1, 2))
        row.update({f"{side}_vp_{r}{c}": v for r, values in enumerate(matrix) for c, v in enumerate(values)})
    return row


class ViewRegression(unittest.TestCase):
    setUp = base.ObserveRegression.setUp
    cli = base.ObserveRegression.cli
    sequence = control.ControlRegression.sequence
    csv = control.ControlRegression.csv
    shutter = control.ControlRegression.shutter
    log = control.ControlRegression.log

    def paths(self, views, pairs=()):
        args = ["--views", save(self.root/"v.csv", views)]
        if pairs:
            args += ["--mesh-audit", save(self.root/"m.csv", pairs)]
        return args

    def test_stereo_projections_and_crops(self):
        self.sequence()
        r = self.cli(*self.paths([view()], [control.mesh(0)]))
        report = r["motion"]
        self.assertEqual(report["views"]["points"], 2)
        self.assertEqual(report["views"]["insideBoth"], 2)
        self.assertEqual(report["views"]["details"], 1)
        self.assertEqual(r["frames"][0]["viewIpdMm"], 40)
        left, right = self.csv("projections.csv")
        self.assertEqual((left["point"], right["point"]), ("A", "B"))
        self.assertEqual(left["other"], "'=actor<script>")
        self.assertAlmostEqual(float(left["leftX"]), 80.4)
        self.assertAlmostEqual(float(left["rightX"]), 79.6)
        self.assertAlmostEqual(float(right["leftX"]), 80.48)
        self.assertAlmostEqual(float(left["leftY"]), 48.)
        self.assertAlmostEqual(float(left["disparityPx"]), .8)
        self.assertAlmostEqual(float(left["leftFocusOffsetMm"]), 200.)
        detail = report["locations"][0]["raster"]
        self.assertEqual(detail["triangleA"], 7)
        self.assertEqual(detail["triangleB"], 23)
        self.assertFalse(detail["anchorOnly"])
        self.assertEqual(report["mesh"]["pairs"][0]["closest"]["raster"], detail["points"])
        with Image.open(self.out/detail["file"]) as crop:
            self.assertEqual(crop.size, (576, 314))
            self.assertEqual(crop.getpixel((144, 170)), (80,)*3)
            self.assertEqual(crop.getpixel((432, 170)), (100,)*3)
        html = (self.out/"index.html").read_text(encoding="utf8")
        self.assertIn("raster-00.png", html)
        self.assertNotIn("=actor<script>", html)

    def test_eye_height_and_reach_goal_without_mesh(self):
        self.sequence()
        pose = dict(sample(0), camera_eye_y=1, camera_eye_z=2, convergence_m=4)
        r = self.cli(*self.paths([view()]), "--actors", save(self.root/"cast.csv", [pose]))
        points = self.csv("projections.csv")
        self.assertEqual(len(points), 4)
        self.assertAlmostEqual(float(points[0]["rightY"]), 28.)
        self.assertEqual(points[2]["point"], "B")
        self.assertAlmostEqual(float(points[2]["errorMm"]), 3.)
        self.assertEqual(r["motion"]["locations"][0]["raster"]["kind"], "palm")

    def test_frustum_planes_and_behind(self):
        self.sequence(4)
        pairs = [dict(control.mesh(i), a_x=x, b_x=x+.002, a_z=z, b_z=z)
                 for i, (x, z) in enumerate(((3, 0), (0, 3), (0, 1.99), (0, -9)))]
        r = self.cli(*self.paths([view(i) for i in range(4)], pairs))
        self.assertEqual(r["motion"]["views"]["insideBoth"], 0)
        self.assertEqual(r["motion"]["views"]["details"], 0)
        points = self.csv("projections.csv")
        self.assertEqual([v["leftStatus"] for v in points[::2]], ["outside", "behind", "near", "far"])
        self.assertTrue(all(not v["disparityPx"] for v in points))

    def test_single_eye_and_missing_right(self):
        base.frame(self.input, 0, 70)
        # A shifted frustum contains this point in the right eye only.
        pair = dict(control.mesh(0), a_x=2, b_x=2.002)
        r = self.cli(*self.paths([view()], [pair]))
        point = self.csv("projections.csv")[0]
        self.assertEqual((point["leftStatus"], point["rightStatus"]), ("outside", "inside"))
        self.assertEqual(r["motion"]["views"]["details"], 0)

    def test_mapping_through_hidden_sample(self):
        self.sequence(2)
        frames = [view(), view(1, 1, False), view(2, 1)]
        r = self.cli(*self.paths(frames, [control.mesh(0), control.mesh(2)]))
        self.assertEqual([row["engineFrame"] for row in r["frames"]], [0, 2])
        self.assertEqual(r["motion"]["imageIdentity"], "presentation")
        self.assertEqual([p["imageFrame"] for p in self.csv("views.csv")], ["0", "", "1"])
        self.assertEqual(self.csv("projections.csv")[-1]["imageFrame"], "1")

    def test_shutter_independent_anchor_and_tap(self):
        selected = self.shutter()
        frames = [view(0, 0, False), view(1, 0), view(2, 1, False)]
        frames[2]["focus_m"] = 3.5
        r = self.cli(*self.paths(frames, [control.mesh(1)]), "--input-log", self.log(selected))
        self.assertEqual(r["motion"]["imageIdentity"], "engine")
        self.assertEqual(r["motion"]["views"]["presented"], 1)
        self.assertTrue(r["motion"]["locations"][0]["raster"]["anchorOnly"])
        taps = self.csv("exposures.csv")
        self.assertEqual([float(p["viewFocusM"]) for p in taps], [1.8, 3.5])
        self.assertEqual([p["presented"] for p in taps], ["False", "False"])
        self.assertEqual(r["frames"][0]["viewFocusM"], 1.8)

    def test_take_rejects_wrong_tick_without_metrics(self):
        self.shutter()
        frames = [view(0, 0, False), dict(view(1, 0), tick=2), view(2, 1, False)]
        r = self.cli(*self.paths(frames), status=1)
        self.assertEqual(r["counts"], {"clock_mismatch": 1})
        self.assertEqual(r["motion"]["views"]["rejected"], 1)

    def test_shutter_rejects_stale_hidden_sample(self):
        self.shutter()
        rows = [view(0, 0, False), view(1, 0), dict(view(2, 1, False), animation_s=.3)]
        r = self.cli(*self.paths(rows, [control.mesh(1)]), status=1)
        self.assertEqual(r["counts"], {"shutter_mismatch": 1})
        self.assertEqual(r["findings"][0]["sampleEngineFrame"], 2)
        self.assertEqual(r["motion"]["views"]["details"], 0)

    def test_xr_actual_matrices_and_time(self):
        self.sequence()
        rig = dict(view(xr=True), input_s=0)
        r = self.cli(*self.paths([rig]), "--actors", save(self.root/"cast.csv", [sample(0, headset=1)]),
                     "--input-log", self.log(control.sensor()))
        self.assertEqual(r["motion"]["views"]["headset"], 1)
        self.assertIsNone(r["frames"][0]["viewConvergenceM"])
        self.assertAlmostEqual(r["frames"][0]["viewFocusM"], 1.8)
        self.assertAlmostEqual(float(self.csv("projections.csv")[0]["leftDepthM"]), 2.)
        self.assertEqual(self.csv("controllers.csv")[0]["predictedNs"], "9007199264740993")

    def test_camera_conflict_prevents_overlay(self):
        self.sequence()
        r = self.cli(*self.paths([view()]), "--actors", save(self.root/"cast.csv", [sample(0)]), status=1)
        self.assertIn("view_mismatch", r["counts"])
        self.assertEqual(r["motion"]["views"]["details"], 0)
        self.assertFalse(self.csv("projections.csv"))

    def test_clock_conflict_prevents_overlay(self):
        self.sequence()
        wrong = dict(control.mesh(0), time_s=.5)
        r = self.cli(*self.paths([view()], [wrong]), status=1)
        self.assertEqual(r["counts"], {"clock_mismatch": 1})
        self.assertEqual(r["motion"]["views"]["rejected"], 1)
        self.assertNotIn("raster", r["motion"]["locations"][0])

    def test_extent_mismatch_prevents_overlay(self):
        self.sequence()
        r = self.cli(*self.paths([dict(view(), width=320)], [control.mesh(0)]), status=1)
        self.assertEqual(r["counts"], {"view_mismatch": 1})
        self.assertEqual(r["findings"][0]["field"], "extent")
        self.assertEqual(r["motion"]["views"]["details"], 0)

    def test_nearest_image_cannot_receive_other_pose(self):
        for i in (0, 2):
            base.frame(self.input, i, 80+i)
        pairs = [control.mesh(0), control.mesh(1, 0), control.mesh(2)]
        r = self.cli(*self.paths([view(i) for i in range(3)], pairs), "--stride", "2")
        loc = next(item for item in r["motion"]["locations"] if item["engineFrame"] == 1)
        self.assertFalse(loc["exact"])
        self.assertNotIn("raster", loc)
        self.assertEqual(self.csv("projections.csv")[2]["imageFrame"], "")

    def test_metrics_clock_projection_rejected(self):
        self.sequence()
        clock = dict(frame=0, tick=0, time_s=0, animation_s=.3, version=1<<40, presentation=0, presented=1)
        r = self.cli(*self.paths([view()], [control.mesh(0)]),
                     "--metrics", save(self.root/"clock.csv", [clock]), status=1)
        self.assertEqual(r["counts"], {"view_mismatch": 1})
        self.assertEqual(r["findings"][0]["field"], "animation_s")
        self.assertNotIn("raster", r["motion"]["locations"][0])

    def test_missing_views_do_not_inherit_previous_matrix(self):
        self.sequence(2)
        clocks = [dict(frame=f, tick=f, time_s=f/120, version=(1<<40)|f, presentation=f, presented=1)
                  for f in (0,1)]
        r = self.cli(*self.paths([view()], [control.mesh(0), control.mesh(1)]),
                     "--metrics", save(self.root/"clock.csv", clocks), status=1)
        self.assertEqual(r["counts"], {"view_gap": 1})
        self.assertEqual(len(self.csv("projections.csv")), 2)

    def test_transposed_transform_must_fail(self):
        self.sequence()
        a = view()
        b = dict(a)
        for i in range(4):
            for j in range(4):
                b[f"right_vp_{i}{j}"] = a[f"right_vp_{j}{i}"]
        self.assertIn("matrix", self.cli(*self.paths([b]), status=2))

    def test_non_finite_matrix(self):
        self.sequence()
        self.assertIn("non-finite", self.cli(*self.paths([dict(view(), left_vp_10="nan")]), status=2))

    def test_clock_presence_must_match_presented(self):
        self.sequence()
        self.assertIn("display", self.cli(*self.paths([dict(view(), display_s="")]), status=2))

    def test_duplicate_frame(self):
        self.sequence()
        self.assertIn("duplicate view", self.cli(*self.paths([view(), view()]), status=2))

    def test_empty_rows_and_required_clocks(self):
        self.sequence()
        path = save(self.root/"v.csv", [view()])
        path.write_text(path.read_text(encoding="utf8").splitlines()[0]+"\n", encoding="utf8")
        self.assertIn("no observations", self.cli("--views", path, status=2))


if __name__ == "__main__":
    unittest.main()
