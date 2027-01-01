"""Direct skin-region observations, paired full-hand witnesses and event joins."""
import unittest

import test_observe as base
import test_controls as control
from test_motion import save
from test_views import view


def region(f=0, digit="index", gap=.1, near=3., held=True):
    return dict(frame=f, tick=f, epoch=1, time_s=f/120, name="$lead", hand="right", digit=digit,
                grabbed=int(held), gap_mm=gap, crossings=int(gap < 0), inside_mm2=5 if gap < 0 else 1.e-13,
                within_025_mm2=near, within_1_mm2=near+1, x=0, y=1, z=0,
                pressure_strength=.75, preload_mm=1.3, pressure_path="sparse", fallback="none",
                vertices=100, faces=200, iterations=2)


class FingerRegression(unittest.TestCase):
    setUp = base.ObserveRegression.setUp
    cli = base.ObserveRegression.cli
    sequence = control.ControlRegression.sequence
    csv = control.ControlRegression.csv
    log = control.ControlRegression.log

    def report(self, records, *args, status=0):
        return self.cli("--finger-audit", save(self.root/"digits.csv", records), *args, status=status)

    def test_standalone_aggregates_each_hand_once(self):
        self.sequence(3)
        records = [item for f in range(3) for item in
                   (region(f, near=f+1, held=f>0), region(f, "palm", .07, near=2*f, held=f>0))]
        r = self.report(records)
        data = r["motion"]["fingers"]
        self.assertFalse(data["labelsCalibrated"])
        self.assertEqual((data["samples"], data["frames"]), (6, 3))
        self.assertEqual(len(data["regions"]), 2)
        right, = data["hands"]
        self.assertEqual(right["paths"], {"sparse": 3})
        self.assertEqual(right["within025Mm2"]["value"], 7)
        self.assertEqual(right["within1Mm2"]["value"], 9)
        self.assertEqual(right["medianHeldWithin025Mm2"], 5.5)
        self.assertEqual(right["gapMm"]["value"], .07)
        self.assertEqual(right["allSixFrames"], 0)
        hands = self.csv("finger-hands.csv")
        self.assertEqual(len(hands), 3)
        self.assertEqual(hands[1]["closestRegion"], "palm")
        self.assertTrue(all(p["labelsCalibrated"] == "False" for p in self.csv("fingers.csv")))
        self.assertEqual(r["frames"][2]["fingerWithin025Mm2"], 7)
        self.assertIn("逐指名称仍需校正", (self.out/"index.html").read_text(encoding="utf8"))

    def test_all_six_labels_and_pressure_path_change(self):
        self.sequence(2)
        records = [region(f,k) for f in range(2) for k in ("palm", "thumb", "index", "middle", "ring", "little")]
        for r in records[6:]:
            r.update(pressure_path="full", fallback="unsafe")
        r = self.report(records)
        right, = r["motion"]["fingers"]["hands"]
        self.assertEqual(right["paths"], {"sparse":1, "full":1})
        self.assertEqual(right["fallbacks"], {"none":1, "unsafe":1})
        self.assertEqual(right["allSixFrames"], 2)

    def test_grab_is_global_not_owned_by_a_digit(self):
        self.sequence()
        left = dict(region(held=True, near=.3), hand="left", pressure_strength=0, pressure_path="idle")
        metric = dict(frame=0, tick=0, time_s=0, prop_enabled=1, body_id=0, grabbed=1)
        r = self.report([region(), left], "--metrics", save(self.root/"m.csv", [metric]))
        self.assertEqual(r["frames"][0]["fingerHands"], 2)
        self.assertAlmostEqual(r["frames"][0]["fingerWithin025Mm2"], 3.3)

    def test_event_and_independent_mesh_witness(self):
        self.sequence(2)
        events = self.log([dict(type="marker", name="touch", frame=1, epoch=1, tick=1, transport=1/120)])
        views = save(self.root/"views.csv", [view(), view(1)])
        mesh = save(self.root/"mesh.csv", [control.mesh(i,.1,"prop") for i in range(2)])
        r = self.report([region(), region(1, near=6)], "--events", events, "--views", views, "--mesh-audit", mesh)
        event = r["motion"]["events"][0]
        self.assertEqual(event["fingers"][0]["closestRegion"], "index")
        self.assertEqual(event["fingerWithin025Mm2"], 6.)
        self.assertEqual(float(self.csv("events.csv")[0]["fingerWithin025Mm2"]), 6.)
        digits = [s for s in self.csv("projections.csv") if s["kind"] == "digit"]
        self.assertEqual(len(digits), 2)
        self.assertEqual(digits[1]["digit"], "index")
        self.assertAlmostEqual(float(digits[1]["leftX"]), 80.4)
        self.assertTrue(any(x.get("raster",{}).get("digit") == "index" for x in r["motion"]["locations"]))

    def test_duplicate_region(self):
        self.sequence()
        self.assertIn("duplicate region", self.report([region(), region()], status=2))

    def test_missing_observed_region(self):
        self.sequence(2)
        r = self.report([region(), region(digit="thumb"), region(1)], status=1)
        self.assertEqual(r["counts"], {"finger_gap":1})
        self.assertEqual(r["findings"][0]["missing"], [["$lead","right","thumb"]])
        self.assertEqual(self.csv("finger-hands.csv")[1]["complete"], "False")
        self.assertEqual(self.csv("fingers.csv")[2]["complete"], "False")
        self.assertEqual(r["motion"]["fingers"]["hands"][0]["heldSamples"], 1)
        self.assertEqual(r["motion"]["fingers"]["regions"][0]["heldSamples"], 1)

    def test_frame_missing_in_standalone_log(self):
        self.sequence(3)
        r = self.report([region(), region(2)], status=1)
        self.assertEqual(r["counts"], {"finger_gap":1})
        self.assertEqual(r["findings"][0]["engineFrame"], 1)
        self.assertNotIn("fingerGapMm", r["frames"][1])

    def test_hidden_render_has_no_imputed_finger_measurement(self):
        self.sequence(2)
        views = save(self.root/"views.csv", [view(), view(1,1,False), view(2,1)])
        r = self.report([region(), region(2)], "--views", views)
        self.assertEqual([item["engineFrame"] for item in r["frames"]], [0,2])
        self.assertEqual([row["imageFrame"] for row in self.csv("fingers.csv")], ["0","1"])

    def test_header_only_when_no_physical_prop(self):
        self.sequence()
        path = save(self.root/"f.csv", [region()])
        path.write_text(path.read_text(encoding="utf8").splitlines()[0]+"\n", encoding="utf8")
        metric = dict(frame=0,tick=0,time_s=0,prop_enabled=0)
        r = self.cli("--finger-audit", path, "--metrics", save(self.root/"m.csv", [metric]))
        self.assertEqual(r["motion"]["fingers"]["samples"], 0)

    def test_prop_grab_mismatch_and_area_flag(self):
        self.sequence()
        metric = dict(frame=0,tick=0,time_s=0,prop_enabled=1,grabbed=1,body_id=0)
        r = self.report([region(gap=.4, held=False)], "--metrics", save(self.root/"m.csv", [metric]), status=1)
        self.assertEqual(r["counts"], {"finger_grab_mismatch":1,"finger_area_mismatch":1})

    def test_mismatched_mesh(self):
        self.sequence()
        m = save(self.root/"mesh.csv", [control.mesh(0,.21,"prop")])
        r = self.report([region()], "--mesh-audit", m, status=1)
        self.assertEqual(r["counts"], {"finger_mesh_mismatch":1})
        self.assertAlmostEqual(r["findings"][0]["deltaMm"], .11)

    def test_disagreeing_same_hand_metadata(self):
        self.sequence()
        r = self.report([region(), dict(region(digit="thumb"), pressure_strength=.22)], status=1)
        self.assertEqual(r["counts"], {"finger_hand_mismatch":1})
        self.assertEqual(r["findings"][0]["field"], "pressureStrength")

    def test_solid_penetration_and_inside_area_are_separate(self):
        self.sequence()
        r = self.report([region(gap=-1.3, near=2.)], status=1)
        self.assertEqual(r["counts"], {"finger_penetration":1})
        self.assertEqual(r["frames"][0]["fingerWithin025Mm2"], 2.)
        self.assertEqual(r["frames"][0]["fingerInsideMm2"], 5.)

    def test_area_tolerance(self):
        self.sequence()
        r = self.report([dict(region(gap=.75, near=1.e-13), within_1_mm2=.2)])
        self.assertEqual(r["motion"]["fingers"]["regions"][0]["nearFrames"], 0)

    def test_reversed_area(self):
        self.sequence()
        self.assertIn("reversed sphere", self.report([dict(region(), within_1_mm2=.1)], status=2))

    def test_unknown_region(self):
        self.sequence()
        self.assertIn("region", self.report([region(digit="wrong")], status=2))

    def test_escaped_actor(self):
        self.sequence()
        r = self.report([dict(region(), name="=x<script>")], "--views", save(self.root/"v.csv", [view()]))
        self.assertEqual(r["motion"]["fingers"]["hands"][0]["actor"], "=x<script>")
        self.assertNotIn("=x<script>", (self.out/"index.html").read_text(encoding="utf8"))
        self.assertEqual(self.csv("fingers.csv")[0]["actor"], "'=x<script>")


if __name__ == "__main__":
    unittest.main()
