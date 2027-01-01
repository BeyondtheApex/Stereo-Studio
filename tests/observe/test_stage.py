"""Unsigned contacts with rendered scene groups and a separate signed physics proxy."""
import unittest

from test_review_clips import Evidence,solid
from test_views import view
from stage_camera import schedule,enlarge


def stage(i,gap=1.,crossings=0,group="parts",body=1,instance=9,**fields):
    name={-2:"$stage",-1:"$hand",0:"$prop",1:"rail"}.get(body,"wheel")
    if group=="body":
        instance=body
    data=solid(i,gap,body=body,name=name)
    del data["shape"]
    data.update(group=group,instance=instance,instance_name=name if group=="body" else f"@part.{instance}",
                triangle_b=6,intersections=crossings+int(gap==0),crossings=crossings)
    data.update(fields)
    return data


class StageReview(Evidence):
    def test_adaptive_clock_and_disconnected_crossings(self):
        records=[stage(0,0.,9),stage(3,0.,3),stage(4,0.,6),stage(6,0.,8,hand="right")]
        samples=schedule(records,7,1)
        self.assertEqual(samples["pins"],[("right",6),("left",0)])
        self.assertEqual(samples["anchors"],[0,1,5])
        self.assertEqual([(r["first"],r["last"]) for r in samples["spans"]],[(6,6),(0,0),(3,4)])

    def test_find_strip_by_mount_and_geometry(self):
        strip=dict(name="trim",parent=dict(body="rail",id=5),center=[0,.02,-.04],
                   geometry=dict(kind="box",size=[.4,.001,.002]),paint=dict(finish="metal"))
        data=dict(world=dict(instances=[{},dict(strip,center=[0,.02,.04]),strip]))
        self.assertEqual(enlarge(data),(5,"trim"))
        self.assertEqual(strip["geometry"]["size"],[.4,.012,.01])
        self.assertAlmostEqual(strip["center"][1],.026)

    def test_crossings_on_ornaments_do_not_imply_penetration_of_collision_shape(self):
        self.sequence(5)
        samples=[stage(i,gap,n,instance=j)
                 for i,(gap,n,j) in enumerate(((3.,0,8),(0.,3,9),(0.,6,10),(0.,4,10),(0.,0,9)))]
        shapes=[solid(i,.4,body=1,name="rail") for i in range(5)]
        events=self.log([dict(type="marker",name="trim",frame=2,tick=2,epoch=1,transport=2/120)])
        r=self.cli(*self.file("stage-audit",samples),*self.file("solid-audit",shapes),
                   *self.file("views",[view(i) for i in range(5)]),"--events",events,status=1)
        self.assertEqual(r["counts"],dict(stage_crossing=1))
        peak,=r["findings"]
        self.assertEqual((peak["engineFrame"],peak["crossings"],peak["parentSolidGapMm"]),(2,6,.4))
        d=r["motion"]["stage"]
        self.assertEqual((d["intersectingFrames"],d["crossingFrames"]),(4,3))
        self.assertEqual(d["crossingWitnesses"],
                         dict(projected=3,insideBothEyes=3,withDepthBothEyes=0,nearerInBothEyes=0))
        pair,=d["pairs"]
        self.assertEqual((pair["closest"]["instance"],pair["maxCrossings"]["instance"]),(9,10))
        self.assertEqual((pair["instanceSwitches"],pair["crossingsWithClearParentFrames"]),(3,3))
        span,=d["spans"]
        self.assertEqual((span["first"],span["peak"],span["last"],span["samples"]),(1,2,3,3))
        self.assertEqual((span["beforeGapMm"],span["afterGapMm"]),(3.,0.))
        self.assertEqual(r["motion"]["locations"][0]["raster"]["kind"],"stage")
        self.assertEqual(r["motion"]["events"][0]["stage"]["instance"],10)
        self.assertEqual(self.csv("events.csv")[0]["stagePartsCrossings"],"6")
        self.assertEqual(self.csv("stage-spans.csv")[0]["triangleB"],"6")
        self.assertEqual(self.csv("stage.csv")[1]["instanceName"],"'@part.9")
        self.assertEqual(self.csv("timeline.csv")[2]["stageCrossings"],"6")
        entry,=r["motion"]["clips"]
        self.assertEqual((entry["beforeInstance"],entry["instance"],entry["afterInstance"]),(8,10,9))
        self.assertEqual((entry["beforeImage"],entry["peakImage"],entry["afterImage"]),(0,2,4))
        self.assertEqual(entry["detail"],"saved")
        labels=[p for p in self.csv("projections.csv") if p["kind"]=="stage"]
        self.assertEqual(len(labels),10)
        self.assertEqual(labels[4]["parentSolidGapMm"],"0.4")

    def test_pin_by_parent_group_when_the_nearest_instance_changes(self):
        self.sequence(3)
        samples=[]
        for i in range(3):
            samples.extend((stage(i,.1,group="body"),stage(i,i+.25,instance=10+i,a_x=.2,b_x=.2)))
        pin=["--inspect-stage","$lead","left","hand","parts",1,1]
        r=self.cli(*self.file("stage-audit",samples),*self.file("views",[view(i) for i in range(3)]),*pin,*pin)
        entries=[e for e in r["motion"]["clips"] if e.get("pinned")]
        entry,=entries
        self.assertEqual((entry["beforeInstance"],entry["instance"],entry["afterInstance"]),(10,11,12))
        self.assertEqual(entry["gapMm"],1.25)
        self.assertAlmostEqual(entry["raster"]["peak"]["points"]["pointA"]["left"]["x"],88.4)

    def test_body_parts_static_and_hand_proxy_are_four_distinct_aggregates(self):
        groups=[stage(0,0.,2,"body"),stage(0,0.,3,"parts"),stage(0,0.,1,"static",-2,13),
                stage(0,.2,0,"body",-1)]
        r=self.telemetry(*self.file("stage-audit",groups),*self.file("solid-audit",[solid(0,3.)]),status=1)
        self.assertEqual(r["counts"],dict(stage_crossing=3))
        self.assertEqual(r["frames"][0]["stageCrossings"],6)
        self.assertEqual(r["frames"][0]["stagePartsCrossings"],3)
        self.assertTrue(all(not row["parentSolidGapMm"] for row in self.csv("stage.csv")))
        self.assertTrue(all(row["crossingsWithClearParentFrames"] is None
                            for row in r["motion"]["stage"]["pairs"]))
        self.assertEqual(len(r["motion"]["stage"]["pairs"]),4)

    def test_tangent_is_not_a_crossing(self):
        r=self.telemetry(*self.file("stage-audit",[stage(0,0.,instance_name='@a,"<script>')]))
        self.assertFalse(r["counts"])
        self.assertFalse(r["motion"]["stage"]["spans"])
        self.assertEqual(r["motion"]["stage"]["intersectingFrames"],1)
        self.assertIn("&lt;script&gt;",(self.out/"index.html").read_text(encoding="utf8"))

    def test_explicitly_hidden_sample_does_not_break_interval(self):
        samples=[stage(0,0.,1),stage(2,0.,3)]
        clocks=[view(0),view(1,1,False),view(2,1)]
        r=self.telemetry(*self.file("stage-audit",samples),*self.file("views",clocks),status=1)
        self.assertEqual(r["counts"],dict(stage_crossing=1))
        span,=r["motion"]["stage"]["spans"]
        self.assertEqual((span["peak"],span["samples"]),(2,2))

    def test_missing_presented_sample_breaks_interval(self):
        samples=[stage(0,0.,1),stage(2,0.,3)]
        r=self.telemetry(*self.file("stage-audit",samples),*self.file("views",[view(i) for i in range(3)]),status=1)
        self.assertEqual(r["counts"],dict(stage_crossing=2,stage_gap=1))
        first,last=r["motion"]["stage"]["spans"]
        self.assertIsNone(first["after"])
        self.assertIsNone(last["before"])

    def test_duplicate(self):
        self.assertIn("duplicate stage",self.telemetry(*self.file("stage-audit",[stage(0),stage(0,instance=11)]),status=2))

    def test_bad_group(self):
        self.assertIn("invalid stage group",self.telemetry(*self.file("stage-audit",[stage(0,group="static")]),status=2))

    def test_wrong_witness(self):
        self.assertIn("invalid stage witness",self.telemetry(*self.file("stage-audit",[stage(0,instance=1)]),status=2))

    def test_no_unsigned_penetration(self):
        self.assertIn("unsigned",self.telemetry(*self.file("stage-audit",[stage(0,-.1)]),status=2))

    def test_unusable_raster_when_distance_is_wrong(self):
        self.sequence(1)
        r=self.cli(*self.file("stage-audit",[stage(0,2.,b_x=1.)]),*self.file("views",[view(0)]),status=1)
        self.assertEqual(r["counts"],dict(stage_witness_mismatch=1))
        self.assertEqual(r["motion"]["clips"][0]["detail"],"invalid_view")
        self.assertFalse(self.csv("projections.csv"))

    def test_missing_pin(self):
        self.assertIn("against body 1",self.telemetry(*self.file("stage-audit",[stage(0)]),
                      "--inspect-stage","$lead","left","hand","body",1,0,status=2))

    def test_invalid_pin(self):
        self.assertIn("--inspect-stage",self.telemetry(*self.file("stage-audit",[stage(0)]),
                      "--inspect-stage","$lead","left","hand","parts",-1,0,status=2))

    def test_wrong_parent_disables_overlay(self):
        r=self.telemetry(*self.file("stage-audit",[stage(0)]),*self.file("views",[view(0)]),
                         *self.file("solid-audit",[solid(0,1.,body=1,name="wrong")]),status=1)
        self.assertEqual(r["counts"],dict(stage_parent_mismatch=1))
        self.assertEqual(r["motion"]["views"]["rejected"],1)


if __name__=="__main__":
    unittest.main()
