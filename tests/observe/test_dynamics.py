"""Known trajectories, mixed fixed/display rates and real captured motion evidence."""
import csv
import json
import math
import unittest

import test_motion as fixture
import test_observe as base


def probe(f,body=0,gap=0.,knee=0.,plant=1):
    return dict(frame=f,tick=f*4,time_s=f/30,grabbed=int(body is not None),
                id=body if body is not None else 4294967295,hand_ball_gap_m=gap,
                ball_inside_count=0,hand_table_gap_m=.02,table_inside_count=0,
                body_table_inside_count=0,body_table_overlap_m=0,
                right_knee_x=knee,right_knee_y=.45,right_knee_z=.3,right_plant=plant)


def body(f,tick=None):
    if tick is None:
        tick=f*4
    return dict(epoch=1,generation=3,frame=f,tick=tick,physical_s=tick/120,body=0,
                x=tick/120,y=1,z=0,qx=0,qy=0,qz=0,qw=1,vx=1,vy=0,vz=0,wx=0,wy=0,wz=math.pi)


def joint(tick,force=0.,source="grip",observed=1):
    return dict(epoch=1,generation=3,tick=tick,physical_s=tick/120,animation_s=2-tick/120,
                body=0 if source=="grip" and observed else "",source=source,observed=observed,
                fx=force,fy=0,fz=0,tx=0,ty=0,tz=0)


class DynamicsRegression(unittest.TestCase):
    setUp=base.ObserveRegression.setUp
    cli=base.ObserveRegression.cli
    sequence=fixture.MotionRegression.sequence
    csv=fixture.MotionRegression.csv
    events=fixture.MotionRegression.events

    def test_reversal_rotation_and_elbow(self):
        self.sequence(range(5))
        people=[fixture.actor(i,"guide") for i in range(5)]
        for i,r in enumerate(people):
            theta=math.radians(i*15)
            x=(0,.02,.04,.02,0)[i]
            r.update(right_palm_x=x,right_fingers_x=-math.sin(theta),right_fingers_y=math.cos(theta),
                     right_fingers_z=0,right_shoulder_x=0,right_shoulder_y=1,right_shoulder_z=0,
                     right_elbow_x=.25,right_elbow_y=1,right_elbow_z=0,
                     right_wrist_x=.25 if i>=3 else .5,right_wrist_y=1.25 if i>=3 else 1,right_wrist_z=0)
        report=self.cli("--actors",self.csv("actors",people),"--delta-v-mps",1,"--angular-deg-s",360,status=1)
        rows={x["landmark"]:x for x in report["motion"]["dynamics"]["landmarks"]}
        self.assertAlmostEqual(rows["right_palm"]["speedMps"]["value"],.6)
        self.assertAlmostEqual(rows["right_palm"]["deltaVMps"]["value"],1.2)
        self.assertAlmostEqual(rows["right_palm"]["angularDegS"]["value"],450.)
        self.assertAlmostEqual(rows["right_elbow"]["angularDegS"]["value"],2700.)
        self.assertIsNone(rows["left_palm"]["angularDegS"])
        self.assertAlmostEqual(rows["right_palm"]["accelerationMps2"]["value"],36.)
        hit=next(i for i in report["findings"] if i.get("field")=="right_palm" and i["kind"]=="landmark_velocity_change")
        self.assertEqual((hit["previousEngineFrame"],hit["engineFrame"]),(2,3))

    def test_probes_distinguish_the_grasped_object(self):
        self.sequence(range(6))
        rows=[probe(0,None,.012,plant=0),probe(1,3,.2,plant=0),probe(2,0,.006,knee=.055),
              probe(3,0,"",knee=.055),probe(4,0,-.003,knee=.055),probe(5,None,.032,knee=.055)]
        rows[4].update(ball_inside_count=7)
        rows[5].update(body_table_inside_count=3,body_table_overlap_m=.005)
        report=self.cli("--probes",self.csv("probe",rows),"--jump-mm",12,"--speed-mps",1,status=1)
        self.assertEqual(report["counts"],{"grip_gap":1,"landmark_jump":1,"landmark_speed":1,"probe_overlap":2})
        data=report["motion"]["dynamics"]
        summary=data["probes"]
        self.assertEqual((summary["otherBodyFrames"],summary["gripFrames"],summary["unmeasured"]),(1,3,1))
        self.assertEqual((summary["minGripGapMm"]["value"],summary["maxGripGapMm"]["value"]),(-3,6))
        step,=data["isolatedSteps"]
        self.assertEqual((step["rightTransition"],step["landmark"],step["engineFrame"]),("plant","right_knee",2))
        self.assertAlmostEqual(step["travelMm"],55)
        self.assertIn("右脚进入支撑",(self.out/"index.html").read_text(encoding="utf-8"))

    def test_raw_velocity_quaternion_sign_and_repeated_tick(self):
        self.sequence(range(5))
        states=[body(i,t) for i,t in enumerate((0,1,1,2,3))]
        states[1]["qw"]=states[2]["qw"]=-1
        states[3].update(qw=0,qz=1,vx=-1)
        states[4].update(qw=0,qz=1,vx=-1)
        report=self.cli("--bodies",self.csv("bodies",states),"--delta-v-mps",1,status=1)
        self.assertEqual(report["counts"],{"body_velocity_change":1})
        summary,=report["motion"]["dynamics"]["bodies"]
        self.assertEqual((summary["ticks"],summary["samples"]),(4,5))
        self.assertAlmostEqual(summary["angularDegS"]["value"],180)
        self.assertAlmostEqual(summary["poseAngularDegS"]["value"],21600)
        with (self.out/"bodies.csv").open(encoding="utf-8") as stream:
            rows=list(csv.DictReader(stream))
        self.assertEqual(float(rows[1]["poseAngularDegS"]),0)
        self.assertEqual(rows[2]["deltaVMps"],"")
        self.assertEqual(float(rows[3]["deltaVMps"]),2)

    def test_fixed_peaks_and_events_have_separate_times(self):
        self.sequence(range(3))
        poses=[body(i) for i in range(3)]
        forces=[joint(1,999,observed=0),joint(2,3),joint(3,2),joint(4,0)]
        forces[1].update(fy=4,ty=.3,tz=.4)
        event=fixture.event(1)
        peak_event=dict(event,name="hit",tick=2,transport=2/120.)
        report=self.cli("--bodies",self.csv("bodies",poses),"--joints",self.csv("joints",forces),
                        "--events",self.events([peak_event,event]),"--joint-force-n",4,"--joint-torque-nm",.4,status=1)
        self.assertEqual(report["counts"],{"joint_force":1,"joint_torque":1})
        summary=report["motion"]["dynamics"]["joints"]
        absent,observed=summary
        self.assertIsNone(absent["forcePeak"])
        peak=observed["forcePeak"]
        self.assertEqual((peak["forceN"],peak["torqueNm"],peak["tick"],peak["engineFrame"],peak["publishedTick"]),
                         (5,.5,2,1,4))
        hit,marker=report["motion"]["events"]
        self.assertEqual(hit["findings"],["joint_force","joint_torque"])
        self.assertEqual(marker["findings"],[])
        self.assertEqual(marker["exactForceN"],2)
        self.assertEqual(marker["publishedForcePeak"]["forceN"],5)
        self.assertEqual(marker["fixedReactions"][0]["tick"],3)
        self.assertEqual(report["frames"][1]["forceTick"],2)

    def test_stale_generation_and_changed_state_without_step(self):
        self.sequence(range(3))
        poses=[body(0),body(1),body(2,4)]
        poses[2]["x"]=2
        force=joint(3,5)
        force["generation"]=2
        report=self.cli("--bodies",self.csv("bodies",poses),"--joints",self.csv("joints",[force]),
                        "--events",self.events([fixture.event(1)]),status=1)
        self.assertEqual(report["counts"],{"body_tick_changed":1,"joint_generation_mismatch":1})
        peak=report["motion"]["dynamics"]["joints"][0]["forcePeak"]
        self.assertIsNone(peak["engineFrame"])
        self.assertIsNone(report["motion"]["events"][0]["exactForceN"])

    def test_unmapped_joint_log_stays_unmapped(self):
        self.sequence(range(2))
        report=self.cli("--joints",self.csv("joints",[joint(1,8)]))
        row,=report["motion"]["dynamics"]["joints"]
        self.assertEqual(row["unmapped"],1)
        self.assertIsNone(row["forcePeak"]["engineFrame"])
        self.assertEqual(report["motion"]["locations"],[])

    def test_probe_gap_and_display_reversal_across_hidden_sample(self):
        self.sequence(range(3))
        rows=[dict(fixture.clock(i),sim_s=i/30,sim_steps=4) for i in range(4)]
        rows[2].update(presented=0,display_s="")
        rows[3].update(presentation=2,display_s=0)
        report=self.cli("--metrics",self.csv("clock",rows),"--probes",self.csv("probe",[probe(0),probe(1)]),
                        "--joints",self.csv("force",[dict(joint(8),physical_s=2)]),status=1)
        self.assertEqual(report["counts"],{"clock_reversal":1,"probe_gap":1,"joint_clock_mismatch":1})
        self.assertEqual(report["motion"]["dynamics"]["joints"][0]["unmapped"],1)
        gap=next(f for f in report["findings"] if f["kind"]=="probe_gap")
        self.assertEqual((gap["engineFrame"],gap["frame"]),(3,2))

    def take(self, corrupt=False):
        self.input.mkdir()
        m=[fixture.clock(i) for i in range(8)]
        for r in m:
            r.update(presented=0,presentation=0,display_s="")
        documents=[]
        for index, frame in enumerate((1,6)):
            taps=[]
            for i,weight in ((frame-1,.25),(frame+1,.75)):
                r=m[i]
                taps.append(dict(frame=i,tick=r["tick"],version=r["version"],seconds=i/30,
                                 animationSeconds=i/30,weight=weight))
            bundle=self.input/("shot"+str(index))
            base.frame(bundle,index,70+index).rename(bundle/"left.png")
            if corrupt and index==1:
                taps[0]["version"]+=5
            documents.append(dict(frame=frame,index=index,status="written",path=bundle.name,files=["left.png"],
                                  version=m[frame]["version"],timeSeconds=frame/30,
                                  timing={"physicsTick":m[frame]["tick"]},
                                  shutter=dict(exposureIndex=200+index,openSeconds=-.04,closeSeconds=.04,taps=taps)))
        (self.input/"manifest.jsonl").write_text("".join(json.dumps(d)+"\n" for d in documents),encoding="utf-8")
        return m

    def test_shutter_frames_and_fixed_reactions(self):
        clocks=self.take()
        event=fixture.event(2)
        report=self.cli("--metrics",self.csv("clocks",clocks),"--events",self.events([event]),
                        "--joints",self.csv("joints",[joint(7,5),joint(8,3)]))
        a,b=report["motion"]["dynamics"]["exposures"]
        self.assertEqual((a["engineFrame"],b["engineFrame"]),(1,6))
        self.assertEqual(a["distinctTicks"],2)
        self.assertAlmostEqual(a["centroidSeconds"],.05)
        self.assertEqual(a["taps"][1]["forceTick"],7)
        self.assertEqual(a["taps"][1]["publishedForceN"],5)
        self.assertEqual(report["frames"][1]["submission"],1)
        self.assertEqual(report["motion"]["events"][0]["exposureTaps"],[dict(anchor=1,exposureIndex=200,weight=.75)])
        location=next(x for x in report["motion"]["locations"] if x["engineFrame"]==2)
        self.assertFalse(location["exact"])
        self.assertEqual((location["imageFrame"],location["tapWeight"]),(1,.75))
        self.assertIn("exposures.csv",report["artifacts"])

    def test_shutter_wrong_version_locates_anchor(self):
        clocks=self.take(True)
        report=self.cli("--metrics",self.csv("clocks",clocks),status=1)
        issue,=report["findings"]
        self.assertEqual((issue["kind"],issue["sampleEngineFrame"],issue["engineFrame"],issue["movieIndex"]),
                         ("shutter_mismatch",5,6,1))

    def test_rejected_inputs(self):
        self.sequence(range(2))
        cases=[
            ("--jump-mm","nan"),("--joint-force-n",10),
            ("--probes",self.csv("dup",[probe(0),probe(0)])),
            ("--joints",self.csv("bad",[joint(2),joint(1)])),
            ("--bodies",self.csv("quat",[dict(body(1),qw=0)])),
            ("--joints",self.csv("bad-force",[joint(1,float("inf"))])),
            ("--actors",self.csv("axis",[dict(fixture.actor(0,"who"),right_shoulder_x=2)])),
        ]
        for args in cases:
            with self.subTest(args=args):
                self.assertIn("observe",self.cli(*args,status=2))

    @unittest.skipUnless((base.WORK.parent/"qa/mag4-joints.csv").is_file(),"optional local physical recording")
    def test_real_magnet(self):
        root=base.WORK.parent/"qa"
        self.input=root/"mag4"
        report=self.cli("--probes",root/"mag4-pose.csv","--actors",root/"mag4-actors.csv",
                        "--joints",root/"mag4-joints.csv","--bodies",root/"mag4-bodies.csv",
                        "--events",root/"mag4-events.jsonl","--metrics",root/"mag4.csv","--fps",30)
        data=report["motion"]["dynamics"]
        self.assertEqual(data["probes"]["gripFrames"],66)
        self.assertAlmostEqual(data["probes"]["minGripGapMm"]["value"],-.209018588,places=6)
        self.assertAlmostEqual(data["probes"]["maxGripGapMm"]["value"],.067152083,places=6)
        first,second=data["isolatedSteps"][:2]
        self.assertEqual((first["engineFrame"],second["engineFrame"]),(139,26))
        self.assertAlmostEqual(first["travelMm"],55.11196,places=4)
        event=next(e for e in report["motion"]["events"] if e["type"]=="grab")
        self.assertAlmostEqual(event["exactForceN"],12.281525,places=5)
        self.assertEqual(event["publishedForcePeak"]["publishedTick"],104)
        self.assertEqual(event["publishedForcePeak"]["tick"],101)


if __name__=="__main__":
    unittest.main()
