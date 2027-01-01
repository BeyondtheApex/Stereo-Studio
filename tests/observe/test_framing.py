"""Frame-indexed optional camera tracking, full palm goals and actual surface intersections."""
import csv
import json
import math
import unittest

import test_observe as base
import test_motion as fixture
from test_controls import mesh, render


def sample(i,name="A",*,weight=1,offset=.003,headset=0):
    row=fixture.actor(i,name)
    row.update(right_reach=-1,left_reach=weight,focus_m=1.8+.1*i,convergence_m=2.,
               camera_eye_x=.02*i,camera_eye_y=1.5,camera_eye_z=-2,
               camera_pivot_x=.02*i,camera_pivot_y=1.5,camera_pivot_z=0,headset=headset)
    for side in ("left","right"):
        for axis in "xyz":
            row[side+"_goal_"+axis]=row[side+"_palm_"+axis]+(offset if axis=="x" else 0)
    return row


class FramingRegression(unittest.TestCase):
    setUp=base.ObserveRegression.setUp
    cli=base.ObserveRegression.cli

    def cast(self,rows,count=1):
        for i in range(count):
            base.frame(self.input,i,60+i)
            base.frame(self.input,i,85+i,right=True)
        return fixture.save(self.root/"actors.csv",rows)

    def read(self,name):
        with (self.out/name).open(encoding="utf8",newline="") as f:return list(csv.DictReader(f))

    def test_only_full_weight_is_compared(self):
        rows=[sample(0),sample(1,weight=.99999,offset=.5),sample(2,weight=0,offset=.4)]
        r=self.cli("--actors",self.cast(rows,3),"--reach-mm",2,status=1)
        self.assertEqual(r["counts"],{"reach_error":1})
        left,right=r["motion"]["framing"]["reach"]
        self.assertEqual(left["counts"],dict(full=1,idle=1,external=0,blend=1))
        self.assertEqual(right["counts"]["external"],3)
        self.assertAlmostEqual(left["errorMm"]["value"],3.)
        self.assertIsNone(right["errorMm"])
        self.assertAlmostEqual(r["frames"][0]["reachErrorMm"],3.)
        self.assertNotIn("reachErrorMm",r["frames"][1])
        self.assertEqual(sum(bool(s["errorMm"]) for s in self.read("reach.csv")),1)

    def test_camera_depth_and_unique_shots(self):
        rows=[sample(i,n) for i in range(2) for n in ("A","B")]
        r=self.cli("--actors",self.cast(rows,2),"--camera-step-mm",18,"--focus-step-mm",88,status=1)
        self.assertEqual(r["counts"],dict(camera_step=1,focus_step=1))
        framing=r["motion"]["framing"]
        self.assertEqual(framing["camera"]["samples"],2)
        self.assertAlmostEqual(framing["camera"]["stepMm"]["value"],20.)
        self.assertAlmostEqual(framing["camera"]["focusStepMm"]["value"],100.)
        self.assertEqual(len(self.read("camera.csv")),2)
        actor=self.read("actors.csv")
        self.assertAlmostEqual(float(actor[0]["eyeDepthM"]),2.)
        self.assertAlmostEqual(float(actor[0]["focusOffsetMm"]),200.)
        self.assertAlmostEqual(float(actor[2]["eyeAngleDeg"]),math.degrees(math.atan(.01)))
        self.assertAlmostEqual(float(actor[2]["convergenceOffsetMm"]),0.)

    def test_headset_is_only_reference(self):
        rows=[sample(0),sample(1,headset=1),sample(2)]
        r=self.cli("--actors",self.cast(rows,3))
        cam=r["motion"]["framing"]["camera"]
        self.assertEqual(cam["headset"],1)
        self.assertIsNone(cam["stepMm"])
        self.assertNotIn("focusM",r["frames"][1])
        self.assertEqual(self.read("actors.csv")[1]["eyeDepthM"],"")
        self.assertEqual(self.read("camera.csv")[1]["headset"],"True")

    def test_conflicting_actor_camera(self):
        rows=[sample(0),dict(sample(0,"B"),focus_m=1.05)]
        r=self.cli("--actors",self.cast(rows),status=1)
        self.assertEqual(r["counts"],dict(camera_mismatch=1))

    def test_old_actor_file(self):
        r=self.cli("--actors",self.cast([fixture.actor(0,"A")]))
        self.assertNotIn("framing",r["motion"])
        self.assertNotIn("reach.csv",r["artifacts"])
        self.assertNotIn("camera.csv",r["artifacts"])

    def test_budget_requires_valid_targets(self):
        data=self.cast([sample(0,weight=.5)])
        self.assertIn("full-weight",self.cli("--actors",data,"--reach-mm",1,status=2))

    def test_held_action_and_accurate_palm_can_intersect(self):
        rows=[sample(0,offset=0),sample(0,"B",offset=0)]
        pair=dict(mesh(0,0),name="A",other="B",hand="right",side="left",intersections=31,crossings=18)
        r=self.cli("--actors",self.cast(rows),"--mesh-audit",fixture.save(self.root/"surface.csv",[pair]),
                   "--reach-mm",0,status=1)
        self.assertEqual(r["counts"],{"mesh_crossing":1})
        targets=r["motion"]["framing"]["reach"]
        b=next(t for t in targets if t["actor"]=="B" and t["side"]=="left")
        self.assertEqual((b["meshSamples"],b["crossingFrames"]),(1,1))
        self.assertEqual((b["peakCrossing"]["meshCrossings"],b["peakCrossing"]["errorMm"]),(18,0.))
        self.assertIn("全权重时的网格横穿",(self.out/"index.html").read_text(encoding="utf8"))

    def test_unknown_reach_weight(self):
        self.assertIn("reach weight",self.cli("--actors",self.cast([sample(0,weight=-.25)]),status=2))

    def test_hidden_input_grid_proves_adjacency(self):
        records=[render(0,0,0,0),render(1,4,1/30,1,False),render(2,8,2/30,1)]
        trace=self.root/"hands.jsonl"
        trace.write_text("".join(json.dumps(r)+"\n" for r in records),encoding="utf8")
        report=self.cli("--actors",self.cast([sample(0),sample(2)],2),"--input-log",trace)
        self.assertEqual(report["frames"][1]["engineFrame"],2)
        self.assertAlmostEqual(report["frames"][1]["cameraStepMm"],40.)

    def test_reference_camera_cannot_satisfy_budget(self):
        data=self.cast([sample(0,headset=1),sample(1,headset=1)],2)
        self.assertIn("non-headset",self.cli("--actors",data,"--camera-step-mm",2,status=2))


if __name__=="__main__":unittest.main()
