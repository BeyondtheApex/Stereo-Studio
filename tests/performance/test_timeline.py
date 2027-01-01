"""Join two hardware queues and a slower independent consumer on deliberately gapped data."""
from copy import deepcopy
from pathlib import Path
import sys
import unittest

from test_step_trace import data, ns
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools"))
from performance.timeline import delivery, device, epochs


def example():
    frames, steps=data()
    raw=[]
    for i,f in enumerate(frames):
        start=(i+1)*100+50
        f.update(gpu_timestamp_bits=48,gpu_period_ns=1,gpu_calibrated=1,gpu_peer=1,
                 gpu_start_ticks=ns(start),gpu_end_ticks=ns(start+15),retire_ns=ns(start+50),
                 photo="1" if i!=1 else "0",camera_key=0,camera_action=int(i==2),
                 cadence_cycle=int(i!=1),cadence_ordinal=i if i!=1 else 0,cadence_skipped=int(i==2),
                 cadence_hz=10 if i!=1 else 0,cadence_late_ms=0,frozen_version=0,frozen_live=0,
                 frozen_first=0,frozen_next=0,frozen_budget_us=0,frozen_held_bytes=0,frozen_copy_bytes=0,
                 frozen_paused=0,frozen_rejected=0,frozen_copy_ms=0,frozen_replay_ms=0)
    for s in steps:
        lo,hi=s["start_ns"],s["solved_ns"]
        s["submits"]=3
        raw.append(dict(s,sdk_intervals=f"{lo}-{hi}",sdk_available=1,sdk_timed=1,sdk_waits=1,
                        sdk_ms=(hi-lo)/1e6,calibrated=1,bits=48,period_ns=1,
                        publication_start=str(hi),publication_end=str(s["ready_ns"] or hi)))
    anchors=[dict(sample=k,tick=ns(t),host=ns(t),hz=10**9,start_ns=ns(t),finish_ns=ns(t),bound_ns=1)
             for k,t in (("start",1),("end",520))]
    return frames,steps,raw,anchors


def outputs(frames):
    return [dict(index=0,count=1,frame=0,version=frames[0]["version"],last_frame=0,tick=0,
                 status="written",submitted_ns=ns(200),admitted_ns=ns(210),writer_start_ns=ns(211),
                 completed_ns=ns(230),bytes=1234),
            dict(index=1,count=2,frame=2,version=frames[2]["version"],last_frame=3,tick=3,
                 status="dropped",submitted_ns=ns(450),admitted_ns=0,writer_start_ns=ns(480),
                 completed_ns=ns(501),bytes=0)]


class TimelineTests(unittest.TestCase):
    def test_queue_intersection_is_union_of_measured_ranges(self):
        evidence=example()
        r=device(*evidence)
        self.assertEqual(r["counts"]["otherSubmissions"],5)
        self.assertEqual(r["counts"]["interrupted"],1)
        self.assertEqual(r["sdk"]["intersection_ms"],14+10+13+10)
        self.assertEqual(r["measured"]["intersection_ms"],15+15+15+10)
        self.assertEqual(device(*evidence,warmup=2)["measured"]["intersection_ms"],25)
        frames,steps,raw,anchors=evidence
        for row in frames:
            row["gpu_calibrated"]=0
        self.assertFalse(device(*evidence)["available"])
        with self.assertRaises(ValueError):
            device(frames,steps,raw[:-1],anchors)

    def test_read_batch_split_preserves_totals_and_keeps_legacy_tails_distinct(self):
        evidence=example()
        before=device(*evidence)
        self.assertEqual(before["counts"]["legacyTails"],5)
        self.assertIsNone(before["direct"])
        for i,g in enumerate(evidence[2]):
            middle=(int(g["publication_start"])+int(g["publication_end"]))//2
            g.update(publication_kind="scene" if i else "rigid",summary_start=str(middle) if i else "")
        after=device(*evidence)
        self.assertEqual(after["counts"]["sceneBatches"],4)
        self.assertEqual(after["counts"]["rigidBatches"],1)
        self.assertEqual(after["measured"],before["measured"])
        self.assertGreater(after["direct"]["right_ms"],0)
        for i,key,value in ((0,"summary_start","1"),(1,"publication_kind","tail"),
                            (2,"summary_start",""),(2,"summary_start",str(ns(405)))):
            with self.subTest(key=key),self.assertRaises((ValueError,RuntimeError)):
                malformed=deepcopy(evidence)
                malformed[2][i][key]=value
                device(*malformed)

    def test_first_use_chain_and_uncovered_device_window(self):
        evidence=example()
        r=device(*evidence)
        self.assertEqual(r["counts"]["mapped"],10)
        self.assertEqual(r["counts"]["unmappedSubmissions"],5)
        holes=r["coverage"]
        self.assertEqual((holes["windowMs"],holes["coveredMs"],holes["uncoveredMs"]),(315,93,222))
        self.assertEqual(holes["uncoveredIntervalsMs"]["n"],4)
        chain=r["chain"]
        self.assertEqual((chain["firstUses"],chain["nearClockBound"]),(1,1))
        sample=chain["longest"]
        self.assertEqual((sample["tick"],sample["frame"],sample["sequence"]),(3,2,13))
        self.assertEqual(sample["ms"],dict(produce=16,readyToRecord=85,recordToGpu=0,
                                           graphics=15,gpuToRetire=35,total=151,releaseToHost=0,
                                           releaseToGraphics=85))
        self.assertEqual(device(*evidence,warmup=3)["chain"]["firstUses"],0)
        self.assertIsNone(device(*evidence,warmup=3)["chain"]["longest"])
        evidence[2][2]["calibrated"]=0
        unavailable=device(*evidence)
        self.assertEqual(unavailable["chain"]["firstUses"],0)
        self.assertEqual(unavailable["counts"]["unmappedSubmissions"],7)

    def test_linear_clock_drift_only_adjusts_cross_domain_chain(self):
        frames,steps,raw,anchors=example()
        anchors[1]["tick"]+=519000
        before=device(*example())
        after=device(frames,steps,raw,anchors)
        self.assertEqual(after["hostDriftNs"],519000)
        self.assertEqual(after["measured"],before["measured"])
        self.assertEqual(after["coverage"],before["coverage"])
        chain=after["chain"]
        self.assertEqual(chain["uncorrectedMs"]["recordToGpu"]["p50"],0)
        self.assertEqual(chain["negativeResidual"],1)
        self.assertAlmostEqual(chain["ms"]["recordToGpu"]["p50"],-349/1001,places=6)
        self.assertAlmostEqual(chain["ms"]["releaseToHost"]["p50"],264/1001,places=6)
        self.assertEqual(chain["longest"]["ms"]["total"],151)
        anchors[1]["tick"]=anchors[0]["tick"]
        with self.assertRaises((ValueError,RuntimeError)):
            device(frames,steps,raw,anchors)

    def test_impossible_chain_and_locally_overreported_submissions(self):
        for key,value in (("rt_draw_start_ns",ns(355)),("rt_draw_start_ns",ns(260)),("retire_ns",ns(360))):
            with self.subTest(key=key),self.assertRaises(ValueError):
                evidence=example()
                evidence[0][2][key]=value
                device(*evidence)
        evidence=example()
        # The global sum still balances. The first step cannot account for
        # two separately measured submissions with one real queue call.
        evidence[1][0]["submits"]=evidence[2][0]["submits"]=1
        with self.assertRaises(ValueError):
            device(*evidence)
        evidence=example()
        evidence[2][0].update(publication_kind="rigid",summary_start="")
        with self.assertRaises(ValueError):
            device(*evidence)

    def test_fail_on_wrong_version_time_or_coverage(self):
        for group,row,key,bad in ((0,2,"sim_sequence",12),(1,1,"total",6),(2,0,"epoch",3),
                (2,0,"sdk_available",0),(2,0,"sdk_ms",1),(2,0,"publication_end",""),
                (2,2,"publication_end",ns(356)),(0,0,"gpu_ms",1),(0,1,"gpu_peer",0),
                (3,1,"tick",0)):
            with self.subTest(key=key),self.assertRaises((ValueError,RuntimeError)):
                evidence=example()
                evidence[group][row][key]=bad
                device(*evidence)

    def test_epoch_normalization_keeps_original_sources(self):
        frames,steps,_,_=example()
        for row in steps:
            del row["submits"]
        end=dict(frames[0],frame=4,version=(3<<40)+4,sim_generation=13,frame_start_ns=ns(500),
                 rt_draw_start_ns=ns(550),rt_draw_end_ns=ns(590))
        frames[-1]["presented"]="0"
        frames.append(end)
        r=epochs(frames,steps,2)
        self.assertEqual([(e["displayed"],e["samples"]) for e in r],[(3,2),(1,1)])
        self.assertEqual(r[0]["cpu"]["writer"]["published"],4)
        end["rt_source_frame"]=1
        with self.assertRaises(ValueError):epochs(frames,steps,0)

    def test_aggregate_gap_tail_and_coincident_trigger(self):
        frames=example()[0]
        evidence=outputs(frames)
        r=delivery(frames,evidence)
        self.assertEqual(r["delayMs"]["total"]["mean"],130)
        self.assertEqual((r["requests"],r["peakUnacknowledged"],r["unacknowledgedAtLastDraw"]),(3,2,2))
        self.assertEqual((r["cadence"]["periodic"],r["cadence"]["missed"],r["cadence"]["coincident"]),(3,1,1))
        evidence[1].update(index=1,count=1,last_frame=2,status="written",bytes=10,admitted_ns=ns(451))
        frames[3].update(photo="0",cadence_cycle=0,cadence_ordinal=0,cadence_hz=0)
        r=delivery(frames,evidence)
        self.assertEqual((r["writtenByLastDraw"],r["writtenAfterLastDraw"]),(1,1))
        self.assertIsNone(r["foregroundWriteHz"])

    def test_missing_draw_end_cannot_move_every_receipt_to_shutdown(self):
        frames=example()[0]
        for value in (0, int(frames[-1]["frame_start_ns"])-1):
            frames[-1]["rt_draw_end_ns"]=value
            with self.assertRaisesRegex(ValueError,"final foreground"):
                delivery(frames,outputs(frames))

    def test_wrong_gaps_or_writer_order_never_count(self):
        frames=example()[0]
        for i,key,value in ((0,"index",1),(0,"version",0),(0,"tick",1),(0,"submitted_ns",0),
                (1,"last_frame",2),(1,"count",1),(0,"bytes",0),(0,"admitted_ns",ns(220)),
                (1,"writer_start_ns",ns(222)),(1,"status","written")):
            evidence=outputs(frames)
            evidence[i][key]=value
            with self.subTest(key=key),self.assertRaises(ValueError):
                delivery(frames,evidence)
        with self.assertRaises(ValueError):delivery(frames,outputs(frames)[:1])
        frames[2]["cadence_skipped"]=0
        with self.assertRaises(ValueError):delivery(frames,outputs(frames))

    def test_stage_order_and_debt(self):
        frames=example()[0]
        frames[0].update(frozen_live=1,frozen_held_bytes=800,frozen_copy_bytes=300)
        frames[1].update(frozen_version=frames[0]["version"],frozen_next=1,frozen_replay_ms=.047,
                         frozen_budget_us=25,frozen_live=1,frozen_held_bytes=800)
        frames[2]["frozen_paused"]=1
        frames[3].update(frozen_version=frames[0]["version"],frozen_first=1,frozen_next=3,
                         frozen_budget_us=25,frozen_replay_ms=.021)
        r=delivery(frames,outputs(frames))["frozen"]
        self.assertEqual((r["stages"]["completed"],r["stages"]["overBudget"],r["peakHeldBytes"]),(1,1,800))
        for i,field,value in ((1,"frozen_replay_ms",.051),(3,"frozen_first",0),
                              (3,"frozen_version",frames[2]["version"]),(3,"frozen_paused",1)):
            test=deepcopy(frames)
            test[i][field]=value
            with self.subTest(key=field),self.assertRaises(ValueError):
                delivery(test,outputs(test))


if __name__=="__main__":
    unittest.main()
