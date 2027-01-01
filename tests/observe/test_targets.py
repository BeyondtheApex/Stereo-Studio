"""Camera subject tracking from analytic geometry and real CLI inputs."""
from __future__ import annotations

import importlib.util
import math
import unittest

import numpy as np
import test_observe as fixture
import test_controls as control
from test_dynamics import body
from test_framing import sample
from test_motion import save
from test_views import view

spec = importlib.util.spec_from_file_location("sphere_projection",fixture.SCRIPT.parent/"sphere_projection.py")
geometry = importlib.util.module_from_spec(spec)
spec.loader.exec_module(geometry)


class EllipseRegression(unittest.TestCase):
    def setUp(self):
        self.matrix = np.eye(4)
        self.matrix[3] = [0.,0.,1.,0.]
        self.size = (200,200)
        self.center = (0.,0.,2.)
        self.bounds = self.extent(self.center)

    def extent(self,p,r=.25):
        return geometry.extent(self.matrix,p,self.size,.1,10.,r)

    def test_centered_circle_exact_perspective(self):
        radius = 100*.25/math.sqrt(4-.25**2)
        self.assertAlmostEqual(self.bounds["minX"],100-radius)
        self.assertAlmostEqual(self.bounds["marginPx"],100-radius)
        self.assertAlmostEqual(self.bounds["areaPx"],math.pi*radius**2)
        self.assertEqual((self.bounds["status"],self.bounds["coverage"]),("inside",1.))

    def test_partial_with_center_outside_the_frame(self):
        # Off-axis shift puts the principal point at the right image border.
        self.matrix[0,2] = 1.
        bounds = self.extent(self.center)
        self.assertEqual(bounds["status"],"partial")
        self.assertAlmostEqual(bounds["coverage"],.5)
        self.assertLess(bounds["marginPx"],0.)
        self.matrix[0,2] = 1.05
        self.assertGreater(self.extent(self.center)["coverage"],0.)

    def test_corner_overlap_is_not_box_overlap(self):
        self.matrix[0,2] = self.matrix[1,2] = 1.
        self.assertAlmostEqual(self.extent(self.center)["coverage"],.25)
        self.matrix[0,2] = self.matrix[1,2] = 1.1
        bounds = self.extent(self.center)
        self.assertLess(max(bounds["minX"],bounds["minY"]),200)
        self.assertEqual((bounds["coverage"],bounds["status"]),(0.,"outside"))

    def test_whole_screen_within_ellipse(self):
        bounds = self.extent(self.center,1.85)
        self.assertAlmostEqual(bounds["frameFraction"],1.)
        self.assertAlmostEqual(bounds["coverage"],40000/bounds["areaPx"])

    def test_depth_clip_is_not_a_missing_prop(self):
        for z in (.01,.22,9.95):
            r = self.extent((0.,0.,z))
            self.assertEqual(r["status"],"clipped")
            self.assertNotIn("coverage",r)
        self.assertEqual(self.extent((0,0,-1))["coverage"],0.)
        self.assertEqual(self.extent((0,0,11))["coverage"],0.)

    def test_skewed_projection_matches_independent_camera_rays(self):
        # Hit-test a 1000 x 800 lattice directly. This control does not
        # compute tangent extrema or integrate a circular segment.
        self.matrix[0] = [1.2,.25,.2,0.]
        self.matrix[1] = [0.,-1.5,.1,0.]
        self.size = (1000,800)
        p = np.array([1.4,.34,2.])
        r = self.extent(p,.49)
        self.assertEqual(r["status"],"partial")
        v,u = np.mgrid[:800,:1000]
        y = (2*(v+.5)/800-1.-.1)/-1.5
        x = (2*(u+.5)/1000-1.-.2-.25*y)/1.2
        delta = (x*p[0]+y*p[1]+p[2])**2 - (x*x+y*y+1)*(p@p-.49**2)
        self.assertAlmostEqual(r["frameFraction"],float((delta>0).mean()),delta=6.e-5)

    def test_independent_sphere_front_and_foreground(self):
        v,u = np.mgrid[:200,:200]
        a = ((u+.5)/100-1)**2+((v+.5)/100-1)**2+1
        root = 4-a*(4-.25**2)
        z = (2-np.sqrt(np.maximum(0.,root)))/a
        self.assertIsNone(geometry.support(self.matrix,self.center,.25,self.bounds,None,1.))
        match = geometry.support(self.matrix,self.center,.25,self.bounds,z,.001)
        self.assertEqual(match["samples"],int((root>=0).sum()))
        self.assertEqual(match["samples"],match["supported"]+match["edge"])
        z[:, :100] -= .4
        z[100,100] = np.nan
        z[101,101] += .3
        actual = geometry.support(self.matrix,self.center,.25,self.bounds,z,.01)
        self.assertEqual(actual["invalid"],1)
        self.assertEqual(actual["farther"],1)
        self.assertEqual(actual["foreground"],actual["supported"]+2)
        self.assertEqual(actual["samples"],sum(actual[k] for k in ("supported","foreground","farther","invalid","edge")))

    def test_large_target_uses_a_limited_lattice(self):
        self.size = (1024,1024)
        depth = np.full((1024,1024),.15,np.float32)
        result = geometry.support(self.matrix,self.center,1.85,self.extent(self.center,1.85),depth,1.)
        self.assertGreater(result["stepPx"],1)
        self.assertLessEqual(result["samples"],geometry.MAX_RAYS)


class TargetRegression(unittest.TestCase):
    setUp = fixture.ObserveRegression.setUp
    cli = fixture.ObserveRegression.cli
    sequence = control.ControlRegression.sequence
    csv = control.ControlRegression.csv

    def rig(self,*rows):
        return ["--bodies",save(self.root/"body.csv",rows)]

    def views(self,*rows):
        return ["--views",save(self.root/"view.csv",rows)]

    def poses(self,*rows):
        return ["--metrics",save(self.root/"pose.csv",rows)]

    def test_local_world_separation_and_signed_focus(self):
        self.sequence()
        r = self.cli(*self.views(view()),*self.rig(dict(body(0),body=3,qy=2,qw=2)),
                     "--body-point",3,.2,0,0,"--body-point-world",3,.2,0,0,"--focus-tolerance-mm",250)
        a,b = self.csv("targets.csv")
        self.assertEqual((a["space"],b["space"]),("body","world"))
        self.assertAlmostEqual(float(a["xM"]),0.)
        self.assertAlmostEqual(float(a["zM"]),-.2)
        self.assertAlmostEqual(float(b["xM"]),.2)
        self.assertAlmostEqual(float(a["leftFocusOffsetMm"]),400.)
        self.assertEqual((a["leftBeyondFocus"],b["leftBeyondFocus"]),("True","False"))
        self.assertEqual(r["frames"][0]["targetsBeyondFocus"],1)
        self.assertEqual(r["frames"][0]["targetsBothInside"],2)
        self.assertEqual(r["motion"]["targets"]["points"][0]["right"]["beyondFocus"],1)
        self.assertEqual(self.csv("projections.csv")[0]["marker"],"1")
        self.assertEqual(r["motion"]["locations"][0]["raster"]["kind"],"body")

    def test_zero_reads_are_observations(self):
        self.sequence(3)
        data=[dict(frame=i,tick=i,time_s=i/120,target_pose_reads=str(i) if i<2 else "",
                   target_host_bytes=52*i if i<2 else "") for i in range(3)]
        report = self.cli(*self.poses(*data))
        timing = report["motion"]["timing"]
        self.assertEqual(timing["targetPoseReads"]["total"],1)
        self.assertEqual(timing["targetHostBytes"]["observed"],2)
        self.assertEqual(timing["targetHostBytes"]["peak"]["value"],52)
        first,middle,last = self.csv("timeline.csv")
        self.assertEqual((first["targetHostBytes"],middle["targetHostBytes"],last["targetHostBytes"]),("0","52",""))

    def test_same_tick_different_presentation_no_interpolation(self):
        self.sequence(2)
        a = view()
        b = dict(view(1),tick=0,simulation_s=0)
        r = self.cli(*self.views(a,b),*self.rig(body(0),body(1,tick=0)),"--body-point",0,0,0,0)
        self.assertEqual(r["motion"]["targets"]["points"][0]["samples"],2)
        u,v = self.csv("targets.csv")
        self.assertEqual(u["xM"],v["xM"])
        self.assertNotEqual(u["timeSeconds"],v["timeSeconds"])
        self.assertEqual(v["tick"],"0")

    def test_body_clock_disagrees(self):
        self.sequence()
        r = self.cli(*self.views(view()),*self.rig(body(0,tick=2)),"--body-point",0,0,0,0,status=1)
        self.assertEqual(r["counts"],{"body_clock_mismatch":1})
        self.assertFalse(self.csv("targets.csv"))
        self.assertEqual(r["motion"]["views"]["points"],0)

    def test_missing_body_sample_separates_spans(self):
        self.sequence(3)
        r = self.cli(*self.views(view(),view(1),view(2)),*self.rig(body(0),body(2,tick=2)),
                     "--body-point",0,0,0,0,status=1)
        self.assertEqual(r["counts"],{"body_point_gap":1})
        self.assertEqual(len(self.csv("target-spans.csv")),4)

    def test_marker_and_an_actor(self):
        self.sequence()
        actor = sample(0,"A")
        point = [actor["left_goal_"+k] for k in "xyz"]
        self.cli(*self.rig(dict(body(0),x=point[0],y=point[1],z=point[2])),
                 "--actors",save(self.root/"actor.csv",[actor]),"--body-point",0,0,0,0)
        item, = self.csv("target-actors.csv")
        self.assertEqual(item["leftGoalMm"],"0.0")
        self.assertAlmostEqual(float(item["leftPalmMm"]),3.)
        self.assertEqual(item["rightGoalMm"],"")

    def test_sphere_center_outside_vs_ellipse_partial(self):
        self.sequence()
        m = dict(frame=0,tick=0,time_s=0,prop_enabled=1,prop_x=2.01,prop_y=1,prop_z=0)
        report = self.cli(*self.poses(m),*self.views(view()),"--prop-radius-m",.25,"--focus-tolerance-mm",10)
        row, = self.csv("targets.csv")
        self.assertEqual((row["leftCenter"],row["leftStatus"]),("outside","partial"))
        self.assertTrue(0<float(row["leftCoverage"])<1)
        self.assertEqual(row["leftBeyondFocus"],"False")
        self.assertEqual(report["frames"][0]["targetsBothInView"],1)
        self.assertNotIn("depth",report["motion"]["views"])
        self.assertIsNone(report["motion"]["targets"]["points"][0]["left"]["foregroundWithRGB"])

    def test_missing_body_rejected(self):
        self.sequence()
        self.assertIn("absent",self.cli(*self.rig(body(0)),"--body-point",1,0,0,0,status=2))

    def test_invalid_offset(self):
        self.sequence()
        self.assertIn("invalid body",self.cli(*self.rig(body(0)),"--body-point",0,"nan",0,0,status=2))

    def test_missing_radius_inputs(self):
        self.sequence()
        self.assertIn("--views",self.cli("--prop-radius-m",.065,status=2))

    def test_focus_without_marker(self):
        self.sequence()
        self.assertIn("--focus-tolerance",self.cli(*self.views(view()),"--focus-tolerance-mm",5,status=2))


if __name__ == "__main__":
    unittest.main()
