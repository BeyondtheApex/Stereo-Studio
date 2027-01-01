"""Independent checks for the stall evidence reader, including fast stale frames."""
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from compilation import pipeline_calls
import gates
import live


def sample(i, tick, elapsed, steps=1):
    return dict(frame=i,tick=tick,sim_steps=steps,time_s=elapsed,
                physics_ms=0.,frame_ms=.2,gpu_ms=2.,submit_ms=.12,wait_ms=.03)


def trial(scene, tag, geometry, frame=1.):
    return dict(case=scene,tag=tag,metrics={"frame":frame},work=scene,
                hardware=["device",geometry,"raster","extent","stage-"+geometry])


class Delivery(unittest.TestCase):
    def test_separate_api_call_threads(self):
        events=[(8,"vkCreateInstance"),(8,"vkCreateComputePipelines"),(8,"vkDestroyShaderModule"),
                (2,"vkQueueSubmit"),(12,"vkQueueSubmit"),(12,"vkCreateComputePipelines"),
                (8,"vkQueueSubmit2"),(12,"vkDestroyShaderModule"),(12,"vkQueueSubmit2")]
        def dump(rows):
            for i,(thread,call) in enumerate(rows):
                yield f"Thread {thread}, Frame 0, Time {i} us:"
                yield call+"(args) returns VkResult VK_SUCCESS (0):"
        sample=pipeline_calls(dump(events),2)
        self.assertEqual((sample["coldCalls"],sample["workerSubmits"]),(1,2))
        self.assertEqual(sample["workerCalls"],[dict(startUs=5,nextUs=2,following="vkDestroyShaderModule")])
        for bad in (events[:-1],events+[(2,"vkQueueSubmit")],events+[(12,"vkCreateComputePipelines")]):
            with self.assertRaises(ValueError):
                pipeline_calls(dump(bad),2)

    def test_stale_then_recovered(self):
        rows=[sample(33,60,.5),sample(34,60,.515,0),sample(35,60,.530,0),
              sample(36,60,.58,0),sample(37,64,.59,4),sample(38,71,.6,7)]
        rows[4]["physics_ms"]=57.
        groups,longest=live.delivery(rows,90,120)
        self.assertEqual(longest,3)
        group,=groups
        self.assertEqual((group["first"],group["frames"],group["at"],group["recovered"]),(35,3,36,38))
        self.assertEqual((group["tick"],group["physics_ms"],group["frame_ms"]),(60,57.,.2))
        self.assertAlmostEqual(group["worstAge"],80.)

    def test_unrecovered_and_new_stall(self):
        groups,_=live.delivery([sample(0,0,.09),sample(1,12,.1,12),sample(2,12,.2,0)],90,120)
        self.assertEqual([r["recovered"] for r in groups],[1,None])

    def test_same_device_and_per_workload_geometry(self):
        subjects=[trial(scene,arm,name,2. if arm=="C" else 1.)
                  for scene,name in [("mixed","room-a"),("rigid","room-b")] for arm in "ABC"]
        self.assertEqual(live.reduce(subjects)["mixed"]["frame"]["paired"],1.)
        for position in range(5):
            with self.subTest(position=position):
                old=subjects[-1]["hardware"][position]
                subjects[-1]["hardware"][position]="changed"
                with self.assertRaises(ValueError):
                    live.reduce(subjects)
                subjects[-1]["hardware"][position]=old
        subjects[-1]["work"]="less upload"
        with self.assertRaises(ValueError):
            live.reduce(subjects)
        for t in subjects[3:]:
            t["hardware"][0]="another driver"
            t["work"]="rigid"
        with self.assertRaises(ValueError):
            live.reduce(subjects)

    def test_actual_device_retirement_is_required(self):
        lines=["device=test graphics_family=0 validation=1","gpu_producer family=0 available=2 separate=1",
               "solver_gate retained_tick=3 split=1 producer_family=0 mixed=0 queued_sdk_calls=1 "
               "old_completed=8 attempted=8 display_ahead=1 bytes=112",
               "shutdown_ms=0.2 released_before_gpu=1",
               "realtime_draws=42 retired=23 blocked_frames=16 reset_reload=1",
               "PASS activation mode=--stall-peer retained_bytes=0"]
        for frame in range(23):
            lines.append(f"gpu_submit source=render point={frame+1} family=0 "
                         f"version={(1<<40)+frame} result=0 waits=1")
            if 2<=frame<10:
                lines.append(f"solver_frame frame={frame} point={frame+1} tick=3 sequence=4 pending=1")
        good="\n".join(lines)
        with TemporaryDirectory() as tmp:
            path=Path(tmp)/"trace.log"
            path.write_text(good,encoding="utf8")
            self.assertEqual(gates.check(path,"peer",False,True)["old_completed"],"8")
            path.write_text("\n".join(x for x in lines if "source=render point=3 " not in x),encoding="utf8")
            with self.assertRaises(RuntimeError):
                gates.check(path,"peer",False,True)
            for fault in ("queued_sdk_calls=1","released_before_gpu=1","reset_reload=1",
                          "validation=1","separate=1","old_completed=8","pending=1","sequence=4","tick=3","point=3 tick=3",
                          f"version={(1<<40)+2}",f"version={(1<<40)+2} result=0 waits=1"):
                with self.subTest(fault=fault):
                    self.assertIn(fault,good)
                    path.write_text(good.replace(fault,fault[:-1]+"0",1),encoding="utf8")
                    with self.assertRaises(RuntimeError):
                        gates.check(path,"peer",False,True)


if __name__=="__main__":
    unittest.main()
