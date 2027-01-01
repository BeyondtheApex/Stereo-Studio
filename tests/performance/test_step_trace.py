"""Exercise the CPU overlap analyzer with a known, deliberately skipped sequence."""
from copy import deepcopy
from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools/performance"))
import realtime
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'gpu/queue_study'))
import live


def ns(ms):
    return ms*1_000_000


def data():
    frames=[]
    for i,tick in enumerate((0,0,3,3)):
        start=100*(i+1)
        fresh=i==2
        frames.append(dict(frame=i,frame_start_ns=ns(start),rt_draw_start_ns=ns(start+50),
                           rt_draw_end_ns=ns(start+90),rt_active="1",presented="1",
                           version=(2<<40)+i,sim_world=4,sim_generation=12,tick=tick,
                           sim_tick=tick,sim_steps=3 if fresh else 0,rt_skipped_total=2 if tick else 0,
                           sim_sequence=10+tick,rt_source_frame=1 if tick else 0,rt_result="0" if fresh else "1",
                           rt_step_start_ns=ns(249 if tick else 100),rt_ready_ns=ns(265 if tick else 100),
                           rt_input_full=0,frame_ms=90,gpu_ms=15,sim_age_ms=10,sim_display_age_ms=11,
                           rt_lag_ticks=2,rt_acquire_ms=.001,rt_signal_ms=5,rt_late_ms=3))
    spans=[(0,140,164,170,172),(0,174,192,194,198),(1,249,260,265,269),
           (2,348,363,368,372),(3,448,460,0,469)]
    attempts=[dict(index=i,total=5,world=4,generation=12,epoch=2,tick=i+1,sequence=i+11,
                   source_frame=f,deadline_ns=ns(a),start_ns=ns(a),solved_ns=ns(b),
                   ready_ns=ns(c),return_ns=ns(d)) for i,(f,a,b,c,d) in enumerate(spans)]
    return frames,attempts


class StepTraceTests(unittest.TestCase):
    def test_split_skipped_pending_and_cancelled(self):
        rows,trace=data()
        stats=realtime.complete(rows,trace)
        self.assertEqual(stats["coveredRecordMs"],15)
        self.assertEqual(stats["recordMs"],160)
        writer=stats["writer"]
        self.assertEqual((writer["attempts"],writer["published"],writer["cancelled"],writer["notYetDisplayed"]),
                         (5,4,1,1))
        ranges=writer["ranges"]
        expected=dict(published=69,solve=53,signal=16,commit=10,attempt=98,displayed=15,
                      skipped=36,pending=18,cancelled=19)
        self.assertEqual({k:v["coveredMs"] for k,v in ranges.items()},expected)
        self.assertEqual(ranges["published"]["draws"],3)
        self.assertEqual(ranges["published"]["fraction"],69/160)
        self.assertEqual(writer["hiddenRecordMs"],54)
        tail=realtime.complete(rows,trace,warmup=1)["writer"]["ranges"]
        self.assertEqual(tail["skipped"]["coveredMs"],0)
        self.assertEqual(tail["published"]["coveredMs"],33)
        self.assertEqual(tail["published"]["fraction"],33/120)

    @staticmethod
    def with_schedule():
        rows,trace=data()
        for r in trace:
            r.update(dict.fromkeys(realtime.SCHEDULE_COLUMNS,0))
            r.update(offered_ns=ns(105+100*r["source_frame"]),taken_ns=ns(110+100*r["source_frame"]),
                     observations=1,notifications=1,submits=2,queue_lock_ns=90,queue_submit_ns=300,
                     sdk_wait_ns=500,queries=1,waits=2,timeouts=1)
            if r["ready_ns"]:
                r.update(locked_ns=r["ready_ns"]+ns(1),installed_ns=r["ready_ns"]+ns(2))
        return rows,trace

    def test_new_trace_measures_each_observation_once(self):
        rows,trace=self.with_schedule()
        report=realtime.complete(rows,trace)["writer"]["schedule"]
        totals,ms=report["counts"],report["ms"]
        self.assertEqual((totals["steps"],totals["inputs"],totals["displayed"],totals["displayedInputs"]),
                         (4,3,1,1))
        self.assertEqual((totals["submits"],totals["waits"],totals["timeouts"]),(8,8,4))
        self.assertEqual((ms["offer_to_take"]["n"],ms["offer_to_take"]["worst"]),(3,5))
        self.assertEqual(ms["commit"]["mean"],1)
        self.assertEqual(ms["receipt_lock"]["mean"],1)
        self.assertEqual(ms["install_to_draw"]["mean"],83)
        self.assertEqual(ms["offer_to_draw"]["mean"],145)
        self.assertEqual(ms["queue_submit"]["mean"],.0003)
        scoped=realtime.complete(rows,trace,1)["writer"]["schedule"]
        self.assertEqual(scoped["counts"]["steps"],2)

    def test_skipped_input_versions_still_count_toward_progress(self):
        rows,steps=self.with_schedule()
        p=realtime.complete(rows,steps,progress=True)["writer"]["progress"]
        # Ticks 1 and 2 used the same poll. Only tick 3 gets drawn.
        self.assertEqual(p["pending"],1)
        self.assertEqual(p["sameInputMs"]["mean"],145)
        self.assertEqual(p["newerInputMs"]["mean"],245)
        self.assertEqual(p["reachedMs"]["n"],2)
        tail=realtime.complete(rows,steps,1,progress=True)["writer"]["progress"]
        self.assertEqual(tail["pending"],1)
        self.assertEqual(tail["newerInputMs"],{"n":0})
        self.assertEqual(tail["reachedMs"]["mean"],145)

    def test_inconsistent_scheduling_evidence(self):
        rows,trace=self.with_schedule()
        for i,key,value in ((1,"offered_ns",0),(2,"taken_ns",ns(205)-1),(1,"taken_ns",ns(111)),
                            (0,"notifications",2),(2,"input_wait_ns",ns(100)),(3,"queue_submit_ns",-1),
                            (1,"timeouts",3),(1,"queries",0),(1,"submits",0),(0,"locked_ns",ns(165)),
                            (3,"installed_ns",ns(374)),(4,"installed_ns",ns(452)),(1,"timers",None)):
            test=deepcopy(trace)
            if value is None:
                del test[i][key]
            else:
                test[i][key]=value
            with self.subTest(index=i,key=key),self.assertRaises(ValueError):
                realtime.complete(rows,test)

    def test_wrong_time_identity_or_receipt_is_rejected(self):
        rows,trace=data()
        for i,key,value in ((1,"index",2),(2,"tick",4),(1,"total",6),(2,"epoch",3),
                            (1,"world",7),(2,"generation",11),(3,"start_ns",ns(260)),
                            (1,"sequence",11),(1,"ready_ns",0),(0,"source_frame",3),
                            (2,"source_frame",0),(2,"solved_ns",ns(268)),
                            (2,"ready_ns",ns(264)),(4,"return_ns",ns(446))):
            trial=deepcopy(trace)
            trial[i][key]=value
            with self.subTest(index=i,key=key),self.assertRaises(ValueError):
                realtime.complete(rows,trial)
        for broken in ([],trace[:-1],trace[1:],list(reversed(trace))):
            with self.assertRaises(ValueError):
                realtime.complete(rows,broken)


class LiveCostTests(unittest.TestCase):
    @staticmethod
    def batch(reverse):
        bins={k:{"studio.exe":("c" if k=="C" else "a")*64,"runtime.dll":"b"*64} for k in "ABC"}
        runs=[]
        for scene,tag,rep in live.trends.schedule(["mixed"],4,reverse=reverse):
            metrics={**dict.fromkeys(live.COSTS.values(),1.),**dict.fromkeys(live.EVENTS,0)}
            runs.append(dict(case=scene,tag=tag,rep=rep,metrics=metrics,work="work",
                             hardware=["gpu","geometry","samples","extent"],table=f"{reverse}{tag}{rep}"))
        return dict(reverse=reverse,profile=False,players=bins,runs=runs)

    def test_cpu_regression_and_isolated_stale_frame(self):
        a,b=self.batch(False),self.batch(True)
        self.assertEqual(live.compare(a,b)["mixed"]["failed"],[])
        for r in a["runs"]+b["runs"]:
            if r["tag"]=="C":
                r["metrics"]["intervalCycles"]*=1.25
        b["runs"][0]["metrics"]["stale_frames"]=1   # reverse ABC starts with C
        result=live.compare(a,b)["mixed"]
        self.assertEqual(result["alerts"]["intervalCycles"]["flag"],"regression")
        self.assertEqual(set(result["failed"]),{"intervalCycles","stale_frames"})

    def test_reject_mixed_trials_even_if_each_would_pass_alone(self):
        a=self.batch(False)
        for field,value in (("reverse",False),("profile",True),("freshPaths",True),
                            ("work","different"),("table",a["runs"][0]["table"])):
            b=self.batch(True)
            if field=="work":
                for r in b["runs"]:
                    r[field]=value
            elif field=="table":
                b["runs"][0][field]=value
            else:
                b[field]=value
            with self.subTest(field=field),self.assertRaises(ValueError):
                live.compare(a,b)
        b=self.batch(True)
        a["profile"]=b["profile"]=True
        with self.assertRaises(ValueError):
            live.compare(a,b)


if __name__=="__main__":
    unittest.main()
