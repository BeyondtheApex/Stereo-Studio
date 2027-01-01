"""Check the CLI's joins and evidence with known geometry and the local two-character take."""
from __future__ import annotations

import csv
import json
import unittest

from PIL import Image
import test_observe as base


def save(path, rows):
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)
    return path


def clock(i, epoch=1):
    return dict(frame=i, tick=i*4, time_s=i/30, version=(epoch << 40) | i, animation_s=i/30,
                frame_ms=3, gpu_ms=1, valid=1, presented=1, presentation=i, display_s=i/30)


def actor(i, name):
    sample = dict(frame=i, tick=4*i, epoch=1, time_s=i/30, animation_s=i/30, name=name, local_s=i/30, attention=.9)
    def xyz(key, x, y, z):
        sample.update({f"{key}_{axis}": value for axis, value in zip("xyz", (x,y,z))})
    xyz("eyes", 0, 1.5, 0)
    xyz("target", 0, 1.5, 2)
    xyz("gaze", 0, 0, 1)
    for side in ("left", "right"):
        xyz(side + "_sole", .2 if side == "right" else -.2, .1*i, 0)
        xyz(side + "_palm", .1 if side == "right" else 0, 1, 0 if name == "A" else .04)
        xyz(side + "_normal", 0, 0, 1 if name == "A" else -1)
        sample[side + "_plant"] = 1
        sample[side + "_error"] = .0001
    return sample


def palm(i, projected=True):
    return dict(frame=i, tick=i*4, time_s=i/30, a="A", a_side="left", b="B", b_side="left",
                center_mm=40, opposition=1, common_mm2=100 if projected else 0,
                gap_mm=.4 if projected else "", peak_overlap_mm=0, within_mm2=12 if projected else 0, over_mm2=0)


def event(i, title="reach"):
    return dict(type="marker", name=title, frame=i, tick=i*4-1, epoch=1, transport=(i-.25)/30)


class MotionRegression(unittest.TestCase):
    setUp = base.ObserveRegression.setUp
    cli = base.ObserveRegression.cli

    def sequence(self, indices):
        for index in indices:
            base.frame(self.input, index, 70 + index)
            base.frame(self.input, index, 80 + index, right=True)

    def csv(self, name, rows):
        return save(self.root / (name + ".csv"), rows)

    def events(self, records):
        path = self.root / "events.jsonl"
        path.write_text("".join(json.dumps(row)+"\n" for row in records), encoding="utf-8")
        return path

    def test_correlated_motion(self):
        self.sequence(range(6))
        samples = [actor(i, name) for i in range(6) for name in ("A", "B")]
        samples[0].update(gaze_z=-1, attention=.05)
        samples[1].update(gaze_z=0)
        for i, mm in enumerate((0, 6, 18, 9, 100, 200)):
            samples[2*i]["left_sole_x"] = mm / 1000
        samples[8]["left_plant"] = 0
        samples[5].update(gaze_x=1,gaze_z=0)
        surfaces = [palm(0, False), palm(2), palm(3)]
        surfaces[2].update(gap_mm=-3, peak_overlap_mm=3, over_mm2=5)
        clocks = [clock(i) for i in range(6)]
        clocks[3]["frame_ms"] = 15
        report = self.cli("--actors", self.csv("actors",samples), "--metrics", self.csv("metrics", clocks),
                          "--palm-audit", self.csv("palms",surfaces), "--events", self.events([event(2)]),
                          "--frame-budget-ms", 11, "--fps", 30, status=1)
        self.assertEqual(report["counts"], {"planted_slip":1, "gaze_estimate":1, "palm_overlap":1, "frame_budget":1})
        slip = next(f for f in report["findings"] if f["kind"]=="planted_slip")
        self.assertEqual((slip["firstEngineFrame"], slip["engineFrame"], slip["lastEngineFrame"]),(1,2,3))
        evidence = report["motion"]
        a,b = evidence["actors"]
        self.assertEqual(a["left"]["spans"],2)
        self.assertEqual(a["left"]["driftMm"]["value"],18)
        self.assertEqual(a["right"]["driftMm"]["value"],0)
        self.assertEqual(a["qualified"],5)
        self.assertEqual(b["unavailable"],1)
        self.assertEqual(b["gazePeakDeg"]["value"],90)
        self.assertEqual(evidence["pairs"][0]["projected"],2)
        self.assertEqual(evidence["pairs"][0]["overlappingFrames"],1)
        marker, = evidence["events"]
        self.assertEqual(marker["imageFrame"],2)
        self.assertEqual(marker["tickLag"],1)
        self.assertAlmostEqual(marker["lagMs"],1000/120)
        self.assertEqual(marker["actors"][0]["leftDriftMm"],18)
        self.assertEqual(marker["palms"][0]["withinMm2"],12)
        self.assertEqual(set(marker["findings"]),{"planted_slip","gaze_estimate"})
        image = next(i for i in evidence["locations"] if i["engineFrame"]==2)
        self.assertTrue(image["exact"])
        with Image.open(self.out / image["thumbnail"]) as view:
            w = view.width//4
            self.assertEqual([view.getpixel((w*i+w//2,view.height//2))[0] for i in range(4)], [71,72,82,73])
        for name in ("actors.csv", "events.csv", "palms.csv"):
            self.assertIn(name,report["artifacts"])

    def test_no_drift_across_reset(self):
        self.sequence(range(5))
        rows = [actor(i,"A") for i in range(5)]
        for r in rows[2:]:
            r.update(left_sole_x=2., epoch=2, time_s=r["time_s"]-2/30, tick=r["tick"]-8)
        report = self.cli("--actors",self.csv("actors",rows))
        foot = report["motion"]["actors"][0]["left"]
        self.assertEqual(foot["spans"],2)
        self.assertEqual(foot["driftMm"]["value"],0)

    def test_sparse_presentations_with_offscreen_samples(self):
        self.sequence((0,2,4))
        data = [clock(i) for i in range(6)]
        data[1].update(presented=0, display_s="")
        for r in data[1:]:
            r["presentation"] -= 1
        report = self.cli("--stride",2,"--metrics",self.csv("clock",data),
                          "--events",self.events([event(1),event(3),event(4)]))
        self.assertEqual([f["engineFrame"] for f in report["frames"]],[0,3,5])
        self.assertEqual([f["movieIndex"] for f in report["motion"]["events"]],[None,1,None])
        locations = {x["engineFrame"]:x for x in report["motion"]["locations"]}
        self.assertFalse(locations[1]["exact"])
        self.assertTrue(locations[3]["exact"])
        self.assertEqual(locations[3]["imageFrame"],2)
        self.assertEqual(locations[4]["imageFrame"],2)

    def test_stale_clocks_reversed_time_and_wrong_pair(self):
        self.sequence(range(4))
        data = [clock(i) for i in range(4)]
        data[1]["valid"] = 0
        data[3]["display_s"] = 0
        rows = [actor(i,n) for i in range(4) for n in ("A","B")]
        rows[3]["tick"] += 1
        rows.pop(5)
        pair = palm(1)
        pair["center_mm"] = 280
        future = event(1)
        future.update(tick=12, transport=1.,epoch=7)
        late = event(3)
        late.update(tick=2,transport=.02)
        report = self.cli("--metrics",self.csv("metrics",data),"--actors",self.csv("actors",rows),
                          "--palm-audit",self.csv("gap",[pair]),"--events",self.events([future,late]),status=1)
        self.assertEqual(set(report["counts"]),{"clock_mismatch","clock_reversal","missing_actor","invalid_simulation",
                                               "event_future","event_epoch","event_late","palm_pose_mismatch"})

    def test_offscreen_exposures_do_not_interrupt_foot_anchors(self):
        self.sequence(range(3))
        data = [clock(i) for i in range(5)]
        for i, item in enumerate(data):
            item.update(presentation=(i+1)//2, gpu_ms=-1, valid=-1)
            if i % 2:
                item.update(presented=0, display_s="")
        rows = [actor(i, "A") for i in (0, 2, 4)]
        rows[-1]["left_sole_x"] += .006
        report = self.cli("--actors", self.csv("actors", rows), "--metrics",
                          self.csv("clock", data), status=1)
        self.assertEqual(report["counts"], {"planted_slip": 1})
        hit, = report["findings"]
        self.assertEqual((hit["anchorEngineFrame"], hit["engineFrame"], hit["frame"]), (0, 4, 2))
        clocks = report["motion"]["timing"]
        self.assertEqual((clocks["metrics"], clocks["presented"], clocks["saved"]), (5, 3, 3))
        self.assertEqual((clocks["validityUnknown"], clocks["invalid"]), (5, 0))
        self.assertEqual(clocks["gpuUnmeasured"], 5)
        self.assertIsNone(clocks["gpu_ms"])

    def test_missing_presented_pose_breaks_anchor_and_invalid_is_not_unknown(self):
        self.sequence(range(3))
        data = [clock(i) for i in range(3)]
        data[0].update(valid=-1, gpu_ms=-1)
        data[1].update(valid=0, gpu_ms=0)
        data[2].update(valid=1, gpu_ms=3)
        rows = [actor(i,"A") for i in (0,2)]
        rows[1]["left_sole_x"] += .2
        report = self.cli("--actors", self.csv("actors", rows), "--metrics",
                          self.csv("clock", data), status=1)
        self.assertEqual(report["counts"], {"invalid_simulation": 1, "actor_gap": 1})
        clocks = report["motion"]["timing"]
        self.assertEqual((clocks["validityUnknown"], clocks["invalid"]), (1, 1))
        self.assertEqual((clocks["gpuUnmeasured"], clocks["gpu_ms"]["samples"]), (1, 2))
        self.assertEqual(report["motion"]["actors"][0]["left"]["spans"], 2)

    def test_blank_surface_is_not_a_contact(self):
        self.sequence(range(2))
        report = self.cli("--palm-audit",self.csv("gap",[palm(0,False)]))
        result = report["motion"]["pairs"][0]
        self.assertIsNone(result["minGapMm"])
        self.assertIsNone(result["maxOverlapMm"])
        self.assertEqual(result["nearFrames"],0)

    def test_camera_uses_engine_frame_and_exact_nanoseconds(self):
        self.input.mkdir()
        prediction = 9007199254740993
        bundle = self.input/"f00000000_1"
        base.frame(bundle,0,90).rename(bundle/"left.png")
        row = clock(1,10001)
        row.update(presented=0,presentation=0,display_s="",sample_s=1/30,xr_predicted_ns=prediction)
        shot = dict(index=0, frame=1, version=row["version"], timeSeconds=1/30, status="written",
                    path=bundle.name, files=["left.png"],
                    timing=dict(physicsTick=4, sampleSeconds=1/30, predictedDisplayNs=prediction-1))
        (self.input/"manifest.jsonl").write_text(json.dumps(shot),encoding="utf-8")
        report = self.cli("--metrics",self.csv("clock",[row]),status=1)
        self.assertEqual(report["motion"]["imageIdentity"],"engine")
        self.assertEqual(report["frames"][0]["engineFrame"],1)
        issue, = report["findings"]
        self.assertEqual((issue["kind"],issue["field"]),("clock_mismatch","predictedDisplayNs"))
        self.assertEqual(issue["expected"],prediction)

    def test_missing_actor_spans_and_multiple_events(self):
        self.sequence(range(6))
        rows = [actor(i,n) for i in range(6) for n in ("A","B") if n=="A" or i not in (1,2,3)]
        markers = [event(2,"one"),event(2,"two")]
        report = self.cli("--actors",self.csv("actors",rows),"--events",self.events(markers),status=1)
        alert, = report["findings"]
        self.assertEqual((alert["firstEngineFrame"],alert["lastEngineFrame"]),(1,3))
        self.assertEqual([item["name"] for item in report["motion"]["events"]],["one","two"])
        self.assertEqual([item["findings"] for item in report["motion"]["events"]],[["missing_actor"]]*2)
        locations = [loc for loc in report["motion"]["locations"] if loc["engineFrame"]==2]
        self.assertEqual(len(locations),1)
        self.assertEqual(len([tag for tag in locations[0]["labels"] if tag["kind"]=="event"]),2)

    def test_thresholds_and_unknown_palm_projection(self):
        self.sequence(range(3))
        rows = [actor(i,"A") for i in range(3)]
        rows[2].update(gaze_x=1,gaze_z=0,attention=.4,left_sole_x=-.198)
        report = self.cli("--actors",self.csv("actors",rows),"--gaze-deg",45,
                          "--attention-min",.3,"--slip-mm",1, status=1)
        self.assertEqual(report["counts"],{"gaze_estimate":1,"planted_slip":1})
        self.assertIsNone(report["motion"]["actors"][0]["minGapMm"])
        self.assertIsNone(report["motion"]["actors"][0]["closestCenterMm"])

    def test_untrusted_names_never_render_as_html(self):
        self.sequence(range(2))
        title = "=<script>bad()</script>"
        report = self.cli("--events",self.events([event(1,title)]),video=True)
        self.assertEqual(report["motion"]["events"][0]["name"],title)
        self.assertNotIn(title,(self.out/"index.html").read_text(encoding="utf-8"))
        with (self.out/"events.csv").open(encoding="utf-8") as f:
            self.assertEqual(next(csv.DictReader(f))["name"],"'"+title)

    def test_unpresented_release_and_unrelated_marker(self):
        self.sequence(range(2))
        data = [clock(i) for i in range(3)]
        data[1].update(presented=0, display_s="")
        data[2]["presentation"] = 1
        release = dict(type="release", frame=1, tick=4, transport=1/30, epoch=1,
                       hand="left", owner="xr", cancelled=True)
        future = event(1)
        future["tick"] = 5
        report = self.cli("--metrics", self.csv("clock",data),
                          "--events", self.events([release, future]), status=1)
        alert, = report["findings"]
        self.assertTrue(alert["noImage"])
        self.assertIsNone(alert["movieIndex"])
        control, marker = report["motion"]["events"]
        self.assertEqual(control["findings"], [])
        self.assertEqual(marker["findings"], ["event_future"])
        self.assertIsNone(control["imageFrame"])
        page = (self.out/"index.html").read_text(encoding="utf-8")
        self.assertIn("#1（无图）", page)
        self.assertIn("xr · left · 已取消", page)

    def test_bad_inputs(self):
        self.sequence(range(2))
        nan = actor(0,"A")
        nan["gaze_x"]="nan"
        bad = palm(0,False)
        bad["gap_mm"]=0
        cases = [
            ("--metrics", self.csv("duplicated",[clock(0),clock(0)])),
            ("--actors", self.csv("nan",[nan])),
            ("--actors", self.csv("actors",[actor(0,"A"),actor(0,"A")])),
            ("--palm-audit", self.csv("bad",[bad])),
            ("--events", self.events([{"type":"marker"}])),
            ("--attention-min",0),
            ("--frame-budget-ms",10),
        ]
        for option,value in cases:
            with self.subTest(option=option,value=value):
                self.assertIn("observe",self.cli(option,value,status=2))

    @unittest.skipUnless((base.WORK.parent / "qa/meet5-actors.csv").is_file(),"optional local two-role recording")
    def test_meet5(self):
        qa = base.WORK.parent/"qa"
        self.input = qa/"meet5"
        report = self.cli("--actors",qa/"meet5-actors.csv","--palm-audit",qa/"meet5-gaps.csv",
                          "--events",qa/"meet5-events.jsonl","--metrics",qa/"meet5.csv","--fps",30)
        data = report["motion"]
        self.assertEqual(report["count"],267)
        self.assertEqual([r["qualified"] for r in data["actors"]],[89,123])
        self.assertAlmostEqual(data["actors"][1]["gazePeakDeg"]["value"],8.10129,places=4)
        self.assertEqual(sum(pair["samples"] for pair in data["pairs"]),74)
        self.assertEqual(sum(pair["projected"] for pair in data["pairs"]),46)
        self.assertEqual(sum(pair["overlappingFrames"] for pair in data["pairs"]),0)
        marker = next(e for e in data["events"] if e["name"]=="touch")
        self.assertEqual((marker["engineFrame"],marker["tickLag"]),(95,1))
        self.assertAlmostEqual(marker["palms"][0]["gapMm"],.21170759)
        self.assertEqual(marker["palms"][0]["withinMm2"],90)


if __name__=="__main__":
    unittest.main()
