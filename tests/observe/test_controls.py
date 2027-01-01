"""Independent control, exposure and mesh examples for the production review CLI."""
import csv
import json
import subprocess
import sys
import unittest

import test_observe as base
from test_motion import save


def pose(grip=False,cancelled=False,owner="replay",stamp=.125):
    return dict(owner=owner,position=[0,0,.2],rotation=[0,0,0,1],targeted=True,weight=1,
                timestamp=stamp,grip=grip,cancelled=cancelled)


def render(frame,tick,t,presentation,presented=True):
    return dict(kind="input" if presented else "sample_input",epoch=1,frame=frame,presentation=presentation,
                tick=tick,transport=t,left=pose(),right=pose())


def fixed(tick,hold,cancel=False,epoch=1):
    return dict(kind="fixed_input",epoch=epoch,tick=tick,transport=tick/120,right=pose(hold,cancel))


def event(tick,frame,kind,epoch=1):
    return dict(type=kind,frame=frame,epoch=epoch,owner="replay",transport=tick/120,tick=tick,
                cancelled=kind=="release")


def mesh(i,gap=2,section="hand"):
    prop = section=="prop"
    return dict(frame=i,tick=i,time_s=i/120,name="$lead",hand="right",section=section,
                other="" if prop else "=actor<script>",side="" if prop else "left",
                gap_mm=gap,intersections=int(gap<=0),crossings=int(gap<0),a_x=0,a_y=1,a_z=0,
                b_x=gap/1000,b_y=1,b_z=0,triangle_a=7,triangle_b="" if prop else 23)


def sensor():
    raw=dict(sequence=3,source=42,revision=1,gripValue=.2,hostSync=20.,poseValid=True,tracked=True,
             focus=True,gripActive=True,gripChanged=True,armed=True,grip=False,pressed=False,
             released=False,cancelled=False,changeNs="9007199254740993",predictedNs="9007199264740993",
             position=[1,2,3],rotation=[0,0,0,1])
    control=dict(kind="controller",epoch=1,rendered=True,left=raw,right=dict(raw,sequence=9))
    choice=render(0,0,0,0)
    choice.update(left=pose(owner="controller",stamp=0),right=pose(owner="controller",stamp=0),
                  xr=dict(leftSequence=3,rightSequence=9,predictedNs=raw["predictedNs"],
                          hostBeginReturn=20.001,hostSubmitReturn=20.004,hostEndReturn=20.005))
    return [control,choice]


class ControlRegression(unittest.TestCase):
    setUp=base.ObserveRegression.setUp
    cli=base.ObserveRegression.cli

    def sequence(self,n=1):
        for i in range(n):
            base.frame(self.input,i,80+i)
            base.frame(self.input,i,100+i,right=True)

    def log(self,records,name="input"):
        f=self.root/(name+".jsonl")
        f.write_text("".join(json.dumps(r)+"\n" for r in records),encoding="utf8")
        return f

    def csv(self,name):
        with (self.out/name).open(newline="",encoding="utf8") as f:return list(csv.DictReader(f))

    def test_selected_and_fixed_are_distinct(self):
        self.sequence(2)
        inputs=[render(0,0,0,0),fixed(1,True),fixed(2,False,True),render(1,2,2/120,1,False),render(2,2,.02,1)]
        events=self.log([event(1,1,"grab"),event(2,1,"release")],"events")
        r=self.cli("--input-log",self.log(inputs),"--events",events)
        self.assertEqual([x["engineFrame"] for x in r["frames"]],[0,2])
        self.assertEqual(r["motion"]["controls"]["offscreen"],1)
        grab,release=r["motion"]["events"]
        self.assertTrue(grab["fixedGrip"])
        self.assertFalse(grab["controls"]["rightGrip"])
        self.assertEqual(release["fixedSourceSeconds"],.125)
        self.assertTrue(release["fixedCancelled"])
        self.assertIsNone(release["imageFrame"])
        self.assertEqual(len(self.csv("inputs.csv")),3)
        self.assertEqual(self.csv("fixed-inputs.csv")[0]["imageFrame"],"")
        self.assertTrue(any(x["engineFrame"]==1 and not x["exact"] for x in r["motion"]["locations"]))

    def test_inconsistent_event_at_one_tick(self):
        self.sequence()
        inputs=[fixed(1,False),fixed(2,False,True),render(0,2,2/120,0)]
        r=self.cli("--input-log",self.log(inputs),"--events",
                   self.log([event(1,0,"grab"),event(2,0,"release")],"events"),status=1)
        self.assertIn("event_input_mismatch",r["motion"]["events"][0]["findings"])
        self.assertNotIn("event_input_mismatch",r["motion"]["events"][1]["findings"])

    def test_duplicate_step(self):
        self.sequence()
        data=[fixed(1,True),fixed(1,False),render(0,1,.01,0)]
        self.assertIn("duplicate fixed sample",self.cli("--input-log",self.log(data),status=2))

    def test_epoch_reuses_ticks(self):
        self.sequence(2)
        data=[fixed(1,True),render(0,1,.01,0),fixed(1,False,True,2),dict(render(1,1,.01,1),epoch=2)]
        r=self.cli("--input-log",self.log(data),"--events",self.log([event(1,1,"release",2)],"events"))
        self.assertEqual(r["motion"]["events"][0]["fixedInput"]["epoch"],2)
        self.assertEqual([row["engineFrame"] for row in self.csv("fixed-inputs.csv")],["0","1"])

    def test_legacy_selected_log_leaves_gap(self):
        self.sequence(2)
        metrics=[dict(frame=i,tick=i,time_s=i/120,presentation=min(i,1),presented=int(i!=1),
                      version=(1<<40)|i) for i in range(3)]
        data=[render(0,0,0,0),render(2,2,2/120,1)]
        for item in data:
            del item["presentation"],item["frame"]
        r=self.cli("--input-log",self.log(data),"--metrics",save(self.root/"m.csv",metrics),status=1)
        self.assertEqual(r["counts"],{"input_gap":1})
        self.assertEqual([row["engineFrame"] for row in self.csv("inputs.csv")],["0","2"])

    def test_variable_display_period(self):
        readings=sensor()
        control,choice=sensor()
        for side in ("left","right"):
            control[side]["hostSync"]+=1
            control[side]["sequence"]+=1
            control[side]["predictedNs"]=str(int(control[side]["predictedNs"])+22222222)
        choice.update(frame=1,presentation=1)
        stamp=choice["xr"]
        stamp.update(leftSequence=4,rightSequence=10,predictedNs=control["left"]["predictedNs"])
        for key in ("hostBeginReturn","hostSubmitReturn","hostEndReturn"):
            stamp[key]+=1
        readings.extend((control,choice))
        def report(error=None):
            result=subprocess.run([sys.executable,"-B",str(base.SCRIPT.with_name("xr_timing.py")),
                                   str(self.log(readings))],capture_output=True,text=True,timeout=30)
            if error:
                self.assertNotEqual(result.returncode,0)
                self.assertIn(error,result.stderr)
                return
            self.assertEqual(result.returncode,0,result.stderr)
            return json.loads(result.stdout)
        self.assertNotIn("display",report())
        readings[1]["xr"]["periodNs"]="11111111"
        report("Partial display period trace")
        for bad in (0,"0","-1",str(1<<63),"1.2"," 12"):
            stamp["periodNs"]=bad
            report("invalid display period")
        stamp["periodNs"]="8333333"
        self.assertEqual(report()["display"],{"periodNs":[8333333,11111111],"changes":1})

    def test_controller_submission(self):
        self.sequence()
        r=self.cli("--input-log",self.log(sensor()),"--xr-submit-limit-ms","3.5",status=1)
        self.assertEqual(r["counts"],{"xr_submit_budget":1})
        self.assertAlmostEqual(r["frames"][0]["xrSyncToSubmitMs"],4.)
        self.assertEqual(r["motion"]["controls"]["xr"]["hands"]["left"]["changeToPredictionMs"]["max"],10.)
        self.assertEqual(self.csv("controllers.csv")[1]["predictedNs"],"9007199264740993")

    def test_no_mixed_device_samples(self):
        self.sequence()
        data=sensor()
        data[1]["xr"]["rightSequence"]=3
        self.assertIn("observation mismatched",self.cli("--input-log",self.log(data),status=2))

    def test_mesh_distance_and_prop_penetration(self):
        self.sequence(2)
        rows=[mesh(0),mesh(0,.2,"prop"),dict(mesh(1,0),crossings=1),mesh(1,-2.5,"prop")]
        r=self.cli("--mesh-audit",save(self.root/"mesh.csv",rows),status=1)
        self.assertEqual(r["counts"],{"mesh_prop_penetration":1,"mesh_crossing":1})
        self.assertEqual(r["frames"][1]["meshPropPenetrationMm"],2.5)
        hand,prop=r["motion"]["mesh"]["pairs"]
        self.assertEqual(hand["closest"]["pointA"],[0,1,0])
        self.assertIsNone(hand["closest"]["penetrationMm"])
        self.assertEqual(prop["closest"]["triangleA"],7)
        self.assertIsNone(prop["closest"]["triangleB"])
        self.assertEqual(self.csv("mesh.csv")[0]["other"],"'=actor<script>")
        self.assertNotIn("=actor<script>",(self.out/"index.html").read_text(encoding="utf8"))

    def test_mesh_gap_and_clock_alignment(self):
        self.sequence(2)
        frames=[render(0,0,0,0),render(1,1,1/120,1,False),render(2,2,2/120,1)]
        sample=dict(mesh(0),time_s=.5,b_x=.3)
        r=self.cli("--input-log",self.log(frames),"--mesh-audit",save(self.root/"mesh.csv",[sample]),status=1)
        self.assertEqual(r["counts"],{"mesh_gap":1,"clock_mismatch":1,"mesh_witness_mismatch":1})
        gap=next(x for x in r["findings"] if x["kind"]=="mesh_gap")
        self.assertEqual((gap["engineFrame"],gap["frame"]),(2,1))

    def test_point_touch_has_no_penetration(self):
        self.sequence()
        r=self.cli("--mesh-audit",save(self.root/"mesh.csv",[mesh(0,0)]))
        self.assertEqual(r["motion"]["mesh"]["contactFrames"],1)
        self.assertEqual(r["motion"]["mesh"]["crossingFrames"],0)
        self.assertIsNone(r["frames"][0]["meshPropPenetrationMm"])

    def test_unsigned_open_mesh(self):
        self.sequence()
        self.assertIn("negative open-surface",self.cli("--mesh-audit",save(self.root/"mesh.csv",[mesh(0,-1)]),status=2))

    def shutter(self):
        self.input.mkdir()
        folder=self.input/"shot"
        base.frame(folder,0,60).rename(folder/"left.png")
        base.frame(folder,0,70,right=True).rename(folder/"right.png")
        taps=[dict(frame=i,tick=i,version=(1<<40)|i,seconds=i/120,animationSeconds=i/120,weight=.5) for i in (0,2)]
        entry=dict(frame=1,index=0,status="written",path="shot",files=["left.png","right.png"],
                   version=(1<<40)|1,timeSeconds=1/120,timing={"physicsTick":1,"inputSeconds":.125},
                   shutter=dict(exposureIndex=9,openSeconds=-.01,closeSeconds=.01,taps=taps))
        (self.input/"manifest.jsonl").write_text(json.dumps(entry)+"\n",encoding="utf8")
        return [render(0,0,0,0,False),render(1,1,1/120,0),render(2,2,2/120,1,False)]

    def test_shutter_without_metric_file(self):
        selected=self.shutter()
        selected[2]["right"].update(grip=True,timestamp=.75)
        r=self.cli("--input-log",self.log(selected),"--mesh-audit",save(self.root/"m.csv",[mesh(1)]))
        taps=self.csv("exposures.csv")
        self.assertEqual([a["rightGrip"] for a in taps],["False","True"])
        self.assertEqual(float(taps[1]["rightSourceSeconds"]),.75)
        self.assertTrue(all(a["meshGapMm"]=="" for a in taps))
        self.assertEqual(r["frames"][0]["meshGapMm"],2.)
        self.assertEqual(r["frames"][0]["engineFrame"],1)

    def test_foreign_shutter_clock(self):
        selected=self.shutter()
        selected[1]["right"]["timestamp"]=.35
        selected[2]["tick"]=3
        r=self.cli("--input-log",self.log(selected),status=1)
        self.assertEqual(r["counts"],{"input_mismatch":1,"shutter_input_mismatch":1})

    def test_desktop_target_mismatch(self):
        self.sequence()
        row=render(0,0,0,0)
        row["right"].update(owner="desktop",timestamp=0)
        metric=dict(frame=0,tick=0,time_s=0,target_x=0,target_y=0,target_z=.25,owner=3,left_owner=2,
                    input_s=0,desktop_event_to_submit_ms=2.34)
        r=self.cli("--input-log",self.log([row]),"--metrics",save(self.root/"m.csv",[metric]),status=1)
        self.assertAlmostEqual(r["findings"][0]["deltaMm"],50)
        self.assertEqual(r["motion"]["controls"]["desktopEventMs"]["value"],2.34)

    def test_reversed_mesh_duplicate(self):
        self.sequence()
        a=mesh(0)
        b=dict(a,name=a["other"],hand="left",other=a["name"],side="right")
        self.assertIn("duplicate mesh pair",self.cli("--mesh-audit",save(self.root/"m.csv",[a,b]),status=2))


if __name__=="__main__":unittest.main()
