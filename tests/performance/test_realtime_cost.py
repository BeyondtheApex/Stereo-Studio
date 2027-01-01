"""Verify overlap, warmup clipping and invalid realtime receipts independently."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[2]/"tools/performance"))
import realtime


def example():
    output=[]
    # One long step intersects two earlier draws. Step two is skipped,
    # step three is visible and intersects a single earlier draw.
    frames=[(0,1,1),(0,1,1),(1,120,305),(1,120,305),(3,455,504)]
    last=skips=0
    for i,(tick,a,b) in enumerate(frames):
        left=(i+1)*100
        delta=tick-last
        skips+=max(delta-1,0)
        last=tick
        row=dict(frame=i,version=(1<<40)|i,rt_active=1,presented=1,rt_result=int(not delta),sim_world=9,
                 sim_generation=1,frame_start_ns=left,rt_draw_start_ns=left+10,rt_draw_end_ns=left+60,
                 tick=tick,sim_tick=tick,sim_steps=delta,rt_skipped_total=skips,rt_input_full=0,
                 rt_step_start_ns=a,rt_ready_ns=b,sim_sequence=tick+1,frame_ms=3,gpu_ms=2,sim_age_ms=5,
                 sim_display_age_ms=6,rt_lag_ticks=1,rt_acquire_ms=.002,rt_signal_ms=.09,rt_late_ms=.4)
        output.append({k:str(v) for k,v in row.items()})
    return output


class RealtimeCost(unittest.TestCase):
    def test_intersection(self):
        self.assertEqual(realtime.overlap([],[(3,7)]),(0,0))
        self.assertEqual(realtime.overlap([(2,4),(6,8)],[(1,9)]),(4,1))
        self.assertEqual(realtime.overlap([(0,3),(9,10)],[(3,9)]),(0,0))

    def test_visible_receipts_only(self):
        r=realtime.stats(example())
        self.assertEqual((r["steps"],r["fresh"],r["reused"],r["skipped"]),(3,2,3,1))
        self.assertEqual(r["drawsCovered"],3)
        self.assertAlmostEqual(r["observedFraction"],2/3)
        self.assertAlmostEqual(r["recordLowerBound"],95/250)
        self.assertAlmostEqual(r["coveredRecordMs"],.000095)
        clipped=realtime.stats(example(),1)
        self.assertAlmostEqual(clipped["recordLowerBound"],55/200)
        self.assertAlmostEqual(clipped["observedWriterMs"],(105+49)/1e6)

    def test_integer_prediction_rounding(self):
        rows=example()
        rows[2]["sim_age_ms"]="-0.000000667"
        self.assertEqual(realtime.stats(rows)["ageMs"]["p95"],5)
        rows[2]["sim_age_ms"]="-0.000002"
        with self.assertRaises(ValueError):
            realtime.stats(rows)

    def test_paused(self):
        r=realtime.stats(example()[:2])
        self.assertEqual(r["coveredRecordMs"],0)
        self.assertIsNone(r["observedFraction"])
        self.assertIsNone(r["signalMs"])

    def test_mixed_domains_or_impossible_timing_fail_closed(self):
        for i,name,x in ((2,"rt_active",0),(1,"rt_ready_ns",2),(3,"sim_world",11),
                         (4,"rt_ready_ns",601),(4,"rt_skipped_total",0),(3,"sim_age_ms","NaN"),
                         (1,"rt_draw_end_ns",92),(4,"rt_step_start_ns",200)):
            rows=example()
            rows[i][name]=str(x)
            with self.subTest(name=name), self.assertRaises(ValueError):
                realtime.stats(rows)


if __name__=="__main__":
    unittest.main()
