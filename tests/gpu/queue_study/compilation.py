"""Qualify the mixed live fixture using real Vulkan call order, outside timed batches."""
import argparse
from collections import Counter, defaultdict
import os
from pathlib import Path
import subprocess
import sys

from live import describe, players, read, realtime, require, save, sha, startup
sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"physics"))
from trace_allocations import PIPELINE, compact_environment, compact_events


def pipeline_calls(lines, steps):
    submits=Counter()
    creations=defaultdict(list)
    pending={}
    startup_thread=None
    for thread,t,name,event in compact_events(lines):
        if name=="vkCreateInstance":
            require(startup_thread is None,"Multiple Vulkan instances in this trace")
            startup_thread=thread
        if thread in pending:
            begin=pending.pop(thread)
            require(t>=begin, "Nonmonotonic API dump")
            creations[thread].append(dict(startUs=begin,nextUs=t-begin,following=name))
        if name==PIPELINE:
            require("VK_SUCCESS" in event, "Failed pipeline creation")
            pending[thread]=t
        if name in ("vkQueueSubmit","vkQueueSubmit2","vkQueueSubmit2KHR"):
            submits[thread]+=1
    # This fixture uses one persistent physical writer. Reject ambiguous
    # traces instead of assuming the API dump always assigns it thread 1.
    workers=[k for k,n in submits.items() if k!=startup_thread and n>=steps]
    require(startup_thread is not None and creations[startup_thread] and submits[startup_thread]
            and len(workers)==1 and steps>0 and not pending, "Incomplete startup or writer")
    writer,=workers
    require(set(creations)<=set((startup_thread,writer)), "Unexpected pipeline compiler thread")
    return dict(coldCalls=len(creations[startup_thread]),workerSubmits=submits[writer],workerCalls=creations[writer])


def collect(out, tag, data, plan, replay):
    folder=out/tag
    trace=folder/"api.txt"
    log=folder/"output.log"
    table=folder/"frame.csv"
    steps=folder/"frame.csv.steps.csv"
    if not replay:
        folder.mkdir()
        exe,program,_=players.activate(out,data,"mixed",tag,plan)
        env=compact_environment(folder,os.environ)
        cmd=[exe,"--headless","--program",program,"--preset","live","--time","0","--size","1920x1080",
             "--shadow","1024","--fps","90","--rate","120","--workers","4","--prewarm-frames",
             "--parallel-frame","--no-capture","--frames","360","--warmup","45","--metrics",table,
             "--profile",*plan["cases"]["mixed"]["flags"]]
        with log.open("wb") as stream:
            subprocess.run(cmd,cwd=out,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=120,check=True)
    text=log.read_text(encoding="utf8",errors="replace")
    hardware=describe(text,tag,360,"same_family")
    require(("warmup_physics_steps=" in text)==(tag=="C"), "Unexpected preparation")
    frames=players.table(table,360)
    records=realtime.read_steps(steps)
    completion=realtime.complete(frames,records,45)
    require(len(frames)==360 and completion["writer"]["published"]>=300 and
            not any(int(r["render_readback_bytes"]) for r in frames), "Incomplete mixed playback")
    with trace.open(encoding="utf-8-sig") as lines:
        result=pipeline_calls(lines,len(records))
    require(bool(result["workerCalls"])==(tag=="A"),"Unexpected worker-side compilation")
    samples=[(int(r["solved_ns"])-int(r["start_ns"]))/1e6 for r in records]
    require(int(records[289]["tick"])==290,"Unexpected fixed clock")
    print(tag,len(result["workerCalls"]),"late calls, tick 290",samples[289],"ms, max solve",max(samples),"ms")
    return dict(hardware=hardware,tick290=samples[289],maxSolve=max(samples),**result,
                files={f.name:sha(f) for f in (log,table,steps,trace)})


def check(args):
    out=args.out.resolve()
    frozen=args.frozen.resolve()
    program=args.program.resolve()
    plan=startup(frozen,program)
    proof=out/"proof.json"
    if args.replay:
        binaries=read(proof)["players"]
    else:
        require(args.reference and args.candidate,"Need the player before automatic preparation and the candidate")
        binaries,_=players.stage(out,args.reference.resolve(),args.candidate.resolve(),frozen,plan)
        players.copy_checked(program,out/"live.ir.json",sha(program))
    require(sha(out/"live.ir.json")==sha(program),"Live program changed")
    plan["cases"]["mixed"]["path"]="live.ir.json"
    data=dict(players=binaries,caseSources={"mixed":sha(program)})
    players.check_staged(out,binaries,None,plan)
    for tag in "AC":
        data[tag]=collect(out,tag,data,plan,args.replay)
    require(data["A"]["hardware"]==data["C"]["hardware"],"Hardware or draw settings changed")
    if args.replay:
        require(data==read(proof),"Trace changed")
    else:
        save(proof,data)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for key in ("out","program","frozen","reference","candidate"):
        parser.add_argument("--"+key,type=Path,required=key in ("out","program","frozen"))
    parser.add_argument("--replay",action="store_true")
    check(parser.parse_args())
