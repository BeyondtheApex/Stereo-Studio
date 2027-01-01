"""Known palm rotations, free gaze, signed rigid contacts and frame-exact evidence."""
from __future__ import annotations

import json
import math
import subprocess
import sys
import unittest

from PIL import Image

import test_controls as control
import test_observe as fixture
from test_motion import actor, save
from test_views import view


def person(f,roll=0.,look=0.,*,name="$lead"):
    pose = dict(actor(f,name),tick=f,time_s=f/120,animation_s=f/120,attention=0.)
    for side in ("right","left"):
        for key in "xyz":
            pose[side+"_fingers_"+key] = int(key=="y")
        pose[side+"_normal_z"] = 1
    radians = math.radians(roll)
    pose.update(left_normal_x=math.sin(radians),left_normal_z=math.cos(radians),
                gaze_x=math.sin(math.radians(look)),gaze_z=math.cos(math.radians(look)))
    return pose


def solid(f,gap=4.,section="hand",body=-1,name="$table",shape="box",side="left"):
    return dict(frame=f,tick=f,epoch=1,time_s=f/120,name="$lead",hand=side,section=section,
                body=body,body_name=name,shape=shape,gap_mm=gap,intersections=int(gap<=0),
                crossings=int(gap<0),a_x=0,a_y=1,a_z=0,b_x=0,b_y=1+gap/1000,b_z=0,triangle_a=42)


class Evidence(unittest.TestCase):
    setUp = fixture.ObserveRegression.setUp
    cli = fixture.ObserveRegression.cli
    sequence = control.ControlRegression.sequence
    csv = control.ControlRegression.csv
    log = control.ControlRegression.log

    def telemetry(self,*args,status=0):
        cmd = [sys.executable,"-X","utf8","-B",str(fixture.SCRIPT),"--telemetry-only","--strict",
               "--out",str(self.out),*map(str,args)]
        proc = subprocess.run(cmd,text=True,encoding="utf8",capture_output=True,timeout=45)
        self.assertEqual(proc.returncode,status,(proc.stdout,proc.stderr))
        if status==2:
            return proc.stderr
        report = json.loads((self.out/"report.json").read_text(encoding="utf8"))
        self.assertEqual(report["count"],len(report["frames"]))
        self.assertEqual(report["motion"]["imageIdentity"],"none")
        self.assertFalse(report["motion"]["locations"])
        self.assertIsNone(report["size"])
        self.assertFalse(any(name.endswith((".png",".mp4")) for name in report["artifacts"]))
        self.assertEqual(len(self.csv("timeline.csv")),report["count"])
        return report

    def file(self,kind,rows):
        return ["--"+kind,save(self.root/(kind+".csv"),rows)]


class TurnReview(Evidence):
    def test_free_gaze_and_twist_are_observed_without_an_implicit_limit(self):
        poses=[person(0),person(1,1,2),person(2,171,47),person(3,173,48)]
        r=self.telemetry(*self.file("actors",poses))
        self.assertEqual(r["counts"],{})
        by_channel={c["channel"]:c["peak"] for c in r["motion"]["turns"]["channels"]}
        twist=by_channel["left"]
        self.assertAlmostEqual(twist["stepDeg"],170.)
        self.assertAlmostEqual(twist["fingerStepDeg"],0.)
        self.assertAlmostEqual(twist["normalStepDeg"],170.)
        self.assertAlmostEqual(twist["angularDegS"],20400.)
        self.assertAlmostEqual(twist["priorStepDeg"],1.)
        self.assertAlmostEqual(twist["nextStepDeg"],2.)
        gaze=by_channel["gaze"]
        self.assertAlmostEqual(gaze["stepDeg"],45.)
        self.assertFalse(gaze["attentionQualified"])
        self.assertIsNone(gaze["imageFrame"])
        self.assertEqual(r["frames"][2]["peakGazeStepDeg"],gaze["stepDeg"])
        self.assertEqual(len(self.csv("actor-turns.csv")),9)
        self.assertEqual(self.csv("review-clips.csv")[0]["detail"],"no_image")
        self.assertEqual(r["frames"][2]["animationSeconds"],2/120)

    def test_explicit_limits_with_owner_change(self):
        poses=[person(0),person(1,135,30),person(2,135,30)]
        metrics=[dict(frame=f,tick=f,time_s=f/120,left_owner=int(f>0),owner=0) for f in range(3)]
        r=self.telemetry(*self.file("actors",poses),*self.file("metrics",metrics),
                         "--palm-step-deg",100,"--gaze-step-deg",20,status=1)
        self.assertEqual(r["counts"],dict(palm_step=1,gaze_step=1))
        alert=next(f for f in r["findings"] if f["kind"]=="palm_step")
        self.assertTrue(alert["ownerChanged"])
        self.assertTrue(alert["noImage"])
        self.assertIsNone(alert["movieIndex"])
        self.assertEqual(alert["previousEngineFrame"],0)

    def test_pause_keeps_angle_without_inventing_velocity(self):
        r=self.telemetry(*self.file("actors",[person(0),dict(person(1,90),tick=0,time_s=0)]))
        peak=r["motion"]["turns"]["channels"][0]["peak"]
        self.assertEqual(peak["stepDeg"],90.)
        self.assertIsNone(peak["angularDegS"])

    def test_missing_frame_breaks_the_interval(self):
        r=self.telemetry(*self.file("actors",[person(0),person(2,176,30)]),status=1)
        self.assertEqual(r["counts"],dict(telemetry_gap=1))
        self.assertEqual(r["motion"]["turns"]["channels"],[])

    def test_degenerate_vectors_are_not_zero_degrees(self):
        rows=[person(0),dict(person(1),left_fingers_y=0,gaze_z=0)]
        r=self.telemetry(*self.file("actors",rows))
        per={c["channel"]:c for c in r["motion"]["turns"]["channels"]}
        self.assertEqual(per["gaze"]["missing"],1)
        self.assertIsNone(per["left"]["peak"])
        self.assertNotIn("peakGazeStepDeg",r["frames"][1])

    def test_inspect_original_frame_even_when_maximum_changed(self):
        self.sequence(4)
        rows=[person(0),person(1),person(2,60),person(3,60)]
        report=self.cli(*self.file("actors",rows),*self.file("views",[view(i) for i in range(4)]),
                        "--inspect-turn","$lead","left",1,"--motion-keys",1)
        pinned,automatic=report["motion"]["clips"]
        self.assertEqual((pinned["peak"],automatic["peak"]),(1,2))
        self.assertEqual(pinned["stepDeg"],0.)
        self.assertTrue(pinned["pinned"])
        self.assertEqual(pinned["detail"],"saved")
        self.assertEqual(automatic["detail"],"limit")
        self.assertEqual(sorted(pinned["raster"]),["after","before","peak"])
        for tile in pinned["raster"].values():
            self.assertEqual(sorted(tile["boxes"]),["left","right"])
        with Image.open(self.out/pinned["file"]) as image:
            self.assertEqual(image.width,3*288)
            self.assertGreater(image.height,2*288)

    def test_adjacent_displays_can_skip_known_hidden_renders(self):
        self.sequence(2)
        r=self.cli(*self.file("actors",[person(0),person(2,100)]),
                   *self.file("views",[view(),view(1,1,False),view(2,1)]))
        peak=r["motion"]["clips"][0]
        self.assertEqual((peak["peak"],peak["peakImage"]),(2,1))
        self.assertIsNone(peak["afterImage"])
        self.assertNotIn("after",peak["raster"])

    def test_requested_limits_require_comparable_intervals(self):
        msg=self.telemetry(*self.file("actors",[person(0)]),"--palm-step-deg",12,status=2)
        self.assertIn("comparable",msg)

    def test_invalid_channel(self):
        msg=self.telemetry(*self.file("actors",[person(0)]),"--inspect-turn","$lead","elbow",1,status=2)
        self.assertIn("left, right or gaze",msg)

    def test_pin_does_not_cross_an_epoch(self):
        rows=[person(0),dict(person(1,179),epoch=2),dict(person(2,178),epoch=2)]
        msg=self.telemetry(*self.file("actors",rows),"--inspect-turn","$lead","left",1,status=2)
        self.assertIn("no comparable",msg)

    def test_hidden_view_in_pure_logs_has_a_clock_but_no_picture(self):
        inputs=[control.render(0,0,0,0),control.render(1,1,1/120,1,False),
                dict(control.render(2,2,2/120,1),left=control.pose(owner="timeline"))]
        r=self.telemetry(*self.file("actors",[person(0),person(2,70)]),
                         *self.file("views",[view(),view(1,1,False),view(2,1)]),
                         "--input-log",self.log(inputs))
        self.assertEqual([s["presented"] for s in r["frames"]],[True,False,True])
        entry,=r["motion"]["clips"]
        self.assertEqual((entry["before"],entry["peak"],entry["detail"]),(0,2,"no_image"))
        self.assertTrue(entry["ownerChanged"])
        for row in self.csv("projections.csv"):
            self.assertEqual((row["imageFrame"],row["imageKind"]),("","none"))

    def test_principal_angle_uses_both_axes_across_a_half_turn(self):
        rows=[person(0,179),person(1,-179),person(2,-178)]
        r=self.telemetry(*self.file("actors",rows),"--palm-step-deg",5)
        sample,=r["motion"]["clips"]
        self.assertAlmostEqual(sample["stepDeg"],2.)

    def test_tiny_angles_are_distinct_from_a_pause(self):
        rows=[person(0,1,2),person(1,1,2),person(2,1.00000008,2.00000007)]
        r=self.telemetry(*self.file("actors",rows))
        channels={c["channel"]:c["peak"] for c in r["motion"]["turns"]["channels"]}
        self.assertAlmostEqual(channels["left"]["stepDeg"],8.e-8,places=11)
        self.assertAlmostEqual(channels["gaze"]["stepDeg"],7.e-8,places=11)
        self.assertEqual(channels["left"]["priorStepDeg"],0.)

    def test_empty_logs_are_not_a_pass(self):
        self.assertIn("frame clock",self.telemetry(status=2))

    def test_telemetry_rejects_visual_inputs(self):
        self.assertIn("cannot compare",self.telemetry(*self.file("actors",[person(0)]),"--view-depth",status=2))


class SolidReview(Evidence):
    def test_pin_a_positive_gap_after_a_fix(self):
        self.sequence(3)
        rows=[solid(i,gap) for i,gap in enumerate((6.,2.,9.))]
        pin=["--inspect-solid","$lead","left","hand",-1,1]
        r=self.cli(*self.file("solid-audit",rows),*self.file("views",[view(i) for i in range(3)]),*pin,*pin)
        entry,=r["motion"]["clips"]
        self.assertTrue(entry["pinned"])
        self.assertEqual((entry["beforeGapMm"],entry["gapMm"],entry["afterGapMm"]),(6.,2.,9.))
        self.assertEqual((entry["before"],entry["peak"],entry["after"]),(0,1,2))
        self.assertEqual(entry["detail"],"saved")
        self.assertFalse(r["motion"]["solids"]["spans"])

    def test_pin_a_missing_body_cannot_borrow_another(self):
        msg=self.telemetry(*self.file("solid-audit",[solid(0)]),
                           "--inspect-solid","$lead","left","hand",3,0,status=2)
        self.assertIn("against body 3 at 0",msg)
        self.assertFalse(list(self.out.iterdir()))

    def test_signed_intervals_retain_all_negative_samples(self):
        self.sequence(5)
        rows=[solid(i,gap) for i,gap in enumerate((3.,-2.,-4.,-.1,1.))]
        events=self.log([dict(type="marker",name="shown",frame=2,tick=2,epoch=1,transport=2/120)])
        r=self.cli(*self.file("solid-audit",rows),*self.file("views",[view(i) for i in range(5)]),
                   "--events",events,status=1)
        self.assertEqual(r["counts"],dict(solid_penetration=1))
        finding,=r["findings"]
        self.assertEqual((finding["firstEngineFrame"],finding["lastEngineFrame"],finding["engineFrame"]),(1,2,2))
        span,=r["motion"]["solids"]["spans"]
        self.assertEqual((span["first"],span["worst"],span["last"]),(1,2,3))
        self.assertEqual((span["beforeGapMm"],span["afterGapMm"]),(3.,1.))
        self.assertEqual(r["motion"]["solids"]["negativeFrames"],3)
        self.assertEqual(r["motion"]["events"][0]["solidPenetrationMm"],4.)
        self.assertEqual(r["motion"]["locations"][0]["raster"]["kind"],"solid")
        clip,=r["motion"]["clips"]
        self.assertEqual((clip["beforeImage"],clip["peakImage"],clip["afterImage"]),(0,2,4))
        self.assertEqual(clip["detail"],"saved")
        self.assertEqual(self.csv("solid-spans.csv")[0]["triangleA"],"42")
        self.assertEqual(self.csv("events.csv")[0]["solidMinGapMm"],"-4.0")
        self.assertEqual(len(self.csv("projections.csv")),10)

    def test_tangent_and_shallow_penetration(self):
        rows=[solid(0,0.),solid(1,-.01)]
        r=self.telemetry(*self.file("solid-audit",rows))
        pair,=r["motion"]["solids"]["pairs"]
        self.assertEqual((pair["negativeFrames"],pair["crossingFrames"],pair["intersectingFrames"]),(1,1,2))
        self.assertIsNone(r["motion"]["solids"]["spans"][0]["after"])

    def test_custom_limit_and_name_safety(self):
        row=solid(0,-.2,"forearm",5,'=wheel,<script>"X"',"sphere")
        r=self.telemetry(*self.file("solid-audit",[row]),"--solid-penetration-mm",.1,status=1)
        self.assertEqual(r["counts"],dict(solid_penetration=1))
        self.assertTrue(self.csv("solids.csv")[0]["bodyName"].startswith("'="))
        self.assertNotIn('=wheel,<script>',(self.out/"index.html").read_text(encoding="utf8"))

    def test_solid_vs_mesh_prop(self):
        r=self.telemetry(*self.file("solid-audit",[solid(0,.5,"hand",0,"$prop","sphere","right")]),
                         *self.file("mesh-audit",[control.mesh(0,.3,"prop")]),status=1)
        self.assertEqual(r["counts"],dict(solid_mesh_mismatch=1))

    def test_missing_solid_observation(self):
        rows=[solid(0),solid(0,2.,"forearm"),solid(1)]
        r=self.telemetry(*self.file("solid-audit",rows),status=1)
        self.assertEqual(r["counts"],dict(solid_gap=1))

    def test_offscreen_does_not_borrow_a_visible_marker(self):
        self.sequence()
        rows=[dict(solid(0,-2.),a_x=20,b_x=20)]
        r=self.cli(*self.file("solid-audit",rows),*self.views(),status=1)
        clip,=r["motion"]["clips"]
        self.assertNotIn("file",clip)
        self.assertEqual(clip["detail"],"offscreen")
        self.assertEqual(clip["leftStatus"],"outside/outside")
        self.assertEqual(clip["rightStatus"],"outside/outside")

    def views(self):
        return self.file("views",[view()])

    def test_duplicate_solid_pair(self):
        self.assertIn("duplicate solid",self.telemetry(*self.file("solid-audit",[solid(0),solid(0)]),status=2))

    def test_inconsistent_witness(self):
        r=self.telemetry(*self.file("solid-audit",[dict(solid(0),b_x=.7)]),status=1)
        self.assertEqual(r["counts"],dict(solid_witness_mismatch=1))

    def test_stale_physics_tick_blocks_solid_crops(self):
        self.sequence()
        r=self.cli(*self.file("solid-audit",[dict(solid(0,-.1),tick=3)]),
                   *self.file("views",[view()]),status=1)
        self.assertEqual(r["counts"],dict(clock_mismatch=1))
        entry,=r["motion"]["clips"]
        self.assertEqual(entry["detail"],"invalid_view")
        self.assertFalse(self.csv("projections.csv"))

    def test_disabled_prop_is_not_evidence(self):
        self.sequence()
        sample=solid(0,-.01,"hand",0,"$prop","sphere")
        metric=dict(frame=0,tick=0,time_s=0,prop_enabled=0)
        r=self.cli(*self.file("solid-audit",[sample]),*self.file("metrics",[metric]),
                   *self.file("views",[view()]),status=1)
        self.assertEqual(r["counts"],dict(solid_prop_disabled=1))
        entry,=r["motion"]["clips"]
        self.assertEqual(entry["detail"],"invalid_view")

    def test_reject_wrong_shape_descriptor(self):
        self.assertIn("identity",self.telemetry(*self.file("solid-audit",[solid(0,shape="sphere")]),status=2))

    def test_epoch_change_does_not_join_penetration_runs(self):
        rows=[solid(0,-.01),dict(solid(1,-.03),epoch=2)]
        r=self.telemetry(*self.file("solid-audit",rows))
        self.assertEqual(len(r["motion"]["solids"]["spans"]),2)


if __name__=="__main__":
    unittest.main()
