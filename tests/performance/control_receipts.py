"""Exercise a real asynchronous subscriber and reject crossed or incomplete receipts."""
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from live_controls import (ROOT, camera_counts, camera_deadlines, compile_workload, evaluate,
                           exposure_cost, flags, read, require, require_same_take, run, timeline,
                           verify_camera, verify_journal, verify_stream)


def period_oracle():
    # Nonuniform wall time crosses the 15 Hz boundary twice in one
    # display interval. Only the newest deadline can own a sample.
    def row(start, index, sample=None, missed=0):
        return dict(frame_start_ns=5_000_000_000+start, time_s=index,
                    photo=int(sample is not None), sample_s=index if sample is not None else "",
                    cadence_cycle=int(sample is not None), cadence_ordinal=sample or 0,
                    cadence_skipped=missed, cadence_hz=15 if sample is not None else 0,
                    cadence_late_ms=(index-sample/15)*1000 if sample is not None else 0,
                    camera_key=0, camera_action=0)
    frames=[row(0,0.,0),row(66_666_600,.0666666),row(166_666_600,.1666666,2,1),
            row(500_000_000,.2666666,3)]
    grid=camera_deadlines(frames)
    require(grid["frames"]==[0,2,3] and grid["skipped"]==1 and grid["elapsedNs"]==266_666_600,
            "Wrong exact clock arithmetic")
    for i,key,bad in ((1,"photo",1),(2,"cadence_skipped",0),(2,"cadence_ordinal",1),
                      (2,"cadence_late_ms",.01),(3,"time_s",.5),(3,"sample_s",.5),
                      (3,"frame_start_ns",5_000_000_000)):
        altered=deepcopy(frames)
        altered[i][key]=bad
        try:
            camera_deadlines(altered)
        except ValueError:
            continue
        raise AssertionError(f"Accepted bad {key} at display {i}")


def partial_period(player,source,folder):
    # Keep the 180/30 benchmark above intact. End a second, independent
    # subscription inside a camera period and verify the real file journal.
    dest=folder/"partial"
    run(player,source,dest,"subscribed",flags(182,True))
    frames=timeline.realtime.read_steps(dest/"frames.csv")
    require(len(frames)==182,"Truncated partial period")
    verify_stream("subscribed",read(dest/"packets.json"),frames)
    log=(dest/"run.log").read_text(encoding="utf-8",errors="replace")
    clock,frozen,photos=camera_counts(log)
    grid=verify_camera(frames,clock,frozen,photos)
    verify_journal(dest,frames,len(grid["frames"]))
    try:
        require_same_take(len(frames),grid,frozen)
    except ValueError as error:
        print("Verified partial period outside paired timing.",error)
    else:
        raise AssertionError("Accepted incomplete timing workload")


def test(player, node, camera, folder):
    period_oracle()
    startup=folder/"startup.ir.json"
    source=folder/"stream.ir.json"
    dest=folder/"subscribed"
    subprocess.run([node,"authoring/build.mjs","--out",startup,"tests/runtime/startup.ts"],
                   check=True,cwd=ROOT,timeout=45)
    source.write_text(json.dumps(compile_workload(camera,startup)),encoding="utf-8")
    run(player,source,dest,"subscribed",flags(180,True))
    proof=evaluate(dest,"subscribed",180,True)
    frames=timeline.realtime.read_steps(dest/"frames.csv")
    schedule=exposure_cost(frames)
    require(len(schedule["drawFrames"])==30,"Incomplete shutter phases")
    damaged=deepcopy(frames)
    readback=next(r for r in damaged if int(r["render_readback_bytes"]))
    readback["draws"]=str(int(readback["draws"])+1)
    try:
        exposure_cost(damaged)
    except ValueError:
        pass
    else:
        raise AssertionError("Accepted different draw work for one shutter")
    stream=read(dest/"packets.json")
    index=next(i for i,p in enumerate(stream) if "gpu" in p["status"] and "sample" in p["status"])
    for field,value in (("version",2),("epoch",2),("status.sample.raw.generation",7),
                        ("status.sample.tick",9999),("status.sample.snapshot.world",2),
                        ("status.gpu.frame",190),("status.gpu.readbackBytes",1),
                        ("status.gpu.totalMs",-1)):
        forged=stream.copy()
        node=forged[index]=deepcopy(stream[index])
        *path,key=field.split(".")
        for name in path:
            node=node[name]
        node[key]=value
        try:
            verify_stream("subscribed",forged,frames)
        except ValueError:
            continue
        raise AssertionError(f"Accepted corrupt {field}")
    require(proof["client"]["distinct"]>=36 and proof["work"]["photo"]==30,"Truncated live sample")
    print("Checked live control receipts",proof["client"],proof["work"])
    partial_period(player,source,folder)


if __name__=="__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test(Path(sys.argv[1]),sys.argv[2],Path(sys.argv[3]),Path(tmp))
