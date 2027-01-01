"""Cross-check host observations against an independent Vulkan API layer.

This is a diagnostic run, never a source for uninstrumented performance trends.
"""
import argparse
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

from check_timeline import ROOT, check, check_cold_window, exercise, host_rows, inspect, inspect_window

sys.path.insert(0,str(ROOT/"tests/physics"))
sys.path.insert(0,str(ROOT/"tools"))
from trace_allocations import compact_environment, compact_events
sys.path.insert(0,str(ROOT))
from tools.performance import realtime, players, timeline
from workloads import sha

MODES=("compute","scene","desktop","live")
LIVE_FRAMES=48


def capture(folder, player, desktop, node):
    exercise(folder,player,node,dump=compact_environment)
    program=folder/"startup.ir.json"
    subprocess.run([node,ROOT/"authoring/build.mjs",ROOT/"tests/runtime/startup.ts","--out",program],
                   cwd=ROOT,check=True,timeout=60)
    cases={
        "desktop":[desktop,desktop.parent,"--desktop",folder/"input.jsonl"],
        "live":[player,"--headless","--program",program,"--preset","live","--time","0",
                "--size","448x252","--shadow","256","--fps","90","--rate","120","--workers","4",
                "--prewarm-frames","--parallel-frame","--no-capture","--frames",str(LIVE_FRAMES),
                "--warmup","5","--metrics",folder/"live.csv","--profile","--pad","--fluid",
                "--interpolate-physics","--validate"],
    }
    for mode,cmd in cases.items():
        env=compact_environment(folder/mode,dict(os.environ,STUDIO_SUBMISSION_TRACE="1",VK_LAYER_VALIDATE_SYNC="1"))
        with (folder/(mode+".log")).open("wb") as log:
            subprocess.run(cmd,cwd=folder,env=env,stdout=log,stderr=subprocess.STDOUT,timeout=120,check=True)


CALL = re.compile(r"vk(?:Queue(?:Submit.*|BindSparse|PresentKHR|WaitIdle)|DeviceWaitIdle|Wait.*|"
                  r"Get(?:QueryPoolResults|FenceStatus|SemaphoreCounterValue.*)|(?:Create|Destroy|Reset)Fence.*|"
                  r"AcquireNextImage.*|(?:Create|Destroy|Signal|Import|Export)Semaphore.*)")
SUBMITS=("vkQueueSubmit","vkQueueSubmit2","vkQueueSubmit2KHR")


def padded_reads(log):
    """Replay archived bulk reads only. Current per-site queries never emit padding receipts."""
    pending=None
    matches=set()
    for kind,row in host_rows(log,"gpu_tick_padding","gpu_ticks"):
        if kind=="gpu_tick_padding":
            sites,stride,holes=(int(row[k]) for k in ("sites","stride","holes"))
            check(sites>0 and 1<stride<=32 and 0<holes<=sites*(stride-1),"Invalid timestamp padding")
            point=int(row["point"])
            check(pending is None and point>0 and point not in matches,"Duplicate padding observation")
            pending=point
        elif pending is not None:
            check(int(row["point"])==pending,"Mismatched padding receipt")
            matches.add(pending)
            pending=None
    check(pending is None,"Missing timestamp after padding")
    return len(matches)


def read_layer(lines,padded=0):
    totals=Counter()
    by_thread=defaultdict(Counter)
    main=None
    last=None
    for tid,_,name,line in compact_events(lines):
        last=name
        if name=="vkCreateInstance":
            check(main is None,"Multiple Vulkan instances")
            main=tid
        if not CALL.fullmatch(name):
            continue
        if "returns VkResult" in line:
            allowed=["VK_SUCCESS"]
            if name in ("vkWaitSemaphores","vkWaitSemaphoresKHR"):
                allowed.append("VK_TIMEOUT")
            elif name=="vkGetQueryPoolResults" and tid==main and "VK_NOT_READY" in line:
                check(padded>0,"Unexplained unavailable query result")
                padded-=1
                allowed.append("VK_NOT_READY")
            elif name=="vkGetFenceStatus":
                allowed.append("VK_NOT_READY")
            elif name in ("vkAcquireNextImageKHR","vkQueuePresentKHR"):
                allowed.append("VK_SUBOPTIMAL_KHR")
            check(any(s in line for s in allowed),f"Unexpected {name} result in trace")
        totals[name]+=1
        by_thread[tid][name]+=1
    check(not padded,"Missing layer observation of padded query")
    check(main is not None and last=="vkDestroyInstance","Missing Vulkan instance boundaries")
    check(not totals["vkQueueBindSparse"],"Untracked sparse queue work")
    for kind in ("Fence","Semaphore"):
        check(totals["vkCreate"+kind]==totals["vkDestroy"+kind],f"Leaked {kind}")
    return totals,by_thread,main


def host_intervals(rows):
    """QueueGuard measures time under ownership, independent of timestamp queries."""
    intervals=[]
    issued=defaultdict(list)
    for row in rows:
        a,b,c=(int(row[k]) for k in ("begin_ns","locked_ns","end_ns"))
        check(0<a<=b<=c, "Invalid producer lock")
        intervals.append((a,b,c))
        issued[row["owner"]].append(int(row["call"]))
    for ids in issued.values():
        check(sorted(ids)==list(range(1,len(ids)+1)),"Missing or repeated SDK submission")
    intervals.sort(key=lambda v:v[1])
    check(all(x[2]<=y[1] for x,y in zip(intervals,intervals[1:])),"Producer ownership overlapped")
    return intervals


def check_writer(events,steps):
    """Compare both count and nanoseconds per step. Startup does not belong to tick one."""
    start=int(steps[0]["start_ns"])
    pre=sum(c<=start for a,b,c in events)
    i=pre
    for step in steps:
        j=i+int(step["submits"])
        row=events[i:j]
        check(len(row)==j-i and all(int(step["start_ns"])<=a<=c<=int(step["return_ns"]) for a,_,c in row),
              f"Submission outside writer step {step['tick']}")
        check(sum(b-a for a,b,c in row)==int(step["queue_lock_ns"]) and
              sum(c-b for a,b,c in row)==int(step["queue_submit_ns"]),
              f"Wrong producer times at {step['tick']}")
        i=j
    check(pre and i==len(events),"Missing startup or unassigned writer work")
    return pre


def submit_count(calls):
    return sum(calls[k] for k in SUBMITS)


def reconcile(folder,mode,archived=False,prior_wsi=False):
    log=(folder/(mode+".log")).read_text(encoding="utf8",errors="replace")
    padded=padded_reads(log)
    with (folder/mode/"api.txt").open(encoding="utf-8-sig") as lines:
        calls,threads,main=read_layer(lines,padded)
    records=defaultdict(list)
    for kind,row in host_rows(log,"gpu_submit","gpu_physics","gpu_wait","gpu_driver","gpu_global"):
        records[kind].append(row)
    gfx,physics=records["gpu_submit"],records["gpu_physics"]
    check(gfx and all(r["result"]=="0" for r in gfx),"Missing graphics work")
    check(bool(physics)==(mode!="compute"),"Missing SDK queue trace")
    intervals=host_intervals(physics)
    global_calls=records["gpu_global"]
    check(all(0<int(r["begin_ns"])<=int(r["locked_ns"])<=int(r["end_ns"]) and r["result"]=="0"
              for r in global_calls), "Invalid device-wide synchronization")
    close_drains=sum(int(r["begin_ns"])>=int(gfx[-1]["return_ns"]) for r in global_calls)
    check(close_drains and len(global_calls)==calls["vkDeviceWaitIdle"],"Unaccounted global wait")
    check((mode=="desktop" and prior_wsi) or len(global_calls)==close_drains==1,
          "Unexpected global wait during playback")
    driver=Counter(r["site"] for r in records["gpu_driver"])
    for name in ("vkAcquireNextImageKHR","vkQueuePresentKHR"):
        check(calls[name]==driver[name],f"Unaccounted {name}")
    check(calls["vkQueueWaitIdle"]==0,"Unaccounted queue drain")
    check(submit_count(calls)==len(gfx)+len(physics),"Queue submissions disagree with layer")
    check(calls["vkQueueSubmit2"]>=len(gfx),"Missing engine Submit2")
    # One fence wait per legacy PhysX submit, plus explicitly retired WSI batches.
    check(not driver["vkWaitForFences"] or (mode=="desktop" and not prior_wsi),"Unexpected WSI wait")
    check(calls["vkWaitForFences"]==calls["vkQueueSubmit"]+driver["vkWaitForFences"],
          "Unassigned fence wait or unconfirmed legacy work")
    waits=calls["vkWaitSemaphores"]+calls["vkWaitSemaphoresKHR"]
    report=dict(api=calls,graphics=len(gfx),physics=len(physics),
                graphicsWaits=len(records["gpu_wait"]),finalDrains=close_drains,
                physicalLockNs=sum(b-a for a,b,c in intervals),physicalSubmitNs=sum(c-b for a,b,c in intervals))
    if padded:report["paddedReads"]=padded
    if mode in ("scene","compute"):
        report["verified"]=inspect(folder,mode)
    if mode=="desktop":
        check("desktop frames=17 steps=14 releases=6" in log,"Incomplete input exercise")
        check_cold_window(log)
        report["verified"]=inspect_window(log,prior=prior_wsi)
    workers=[t for t,c in threads.items() if t!=main and submit_count(c)]
    if mode=="live":
        check("Vulkan errors=0 warnings=0" in log and "simulation_clock=realtime" in log,
              "Expected validated wall-clock simulation")
        frames=players.table(folder/"live.csv",LIVE_FRAMES)
        steps=realtime.read_steps(folder/"live.csv.steps.csv")
        writer=realtime.complete(frames,steps,5)["writer"]
        pre=check_writer(intervals,steps)
        writers=[threads[t] for t in workers if submit_count(threads[t])==len(physics)-pre]
        check(writer["published"] and len(writers)==1,"Missing or ambiguous physics writer")
        worker=writers[0]
        queries=sum(int(s["queries"]) for s in steps)
        observed=sum(int(s["waits"]) for s in steps)
        check(worker["vkGetSemaphoreCounterValue"]==queries and worker["vkWaitSemaphores"]==observed,
              "Wrong writer readiness checks")
        separate="producer_queue=same_family" in log
        # The independent layer counts API calls. Correlate the new
        # timestamp pairs with the step receipts as well. Old archived
        # traces have a separate untimed Submit2 after each peer read.
        queries_gpu=worker["vkGetQueryPoolResults"]
        if archived:
            check(queries_gpu+len(steps)*separate==submit_count(worker),"Wrong archived release count")
        else:
            check(queries_gpu==submit_count(worker)==worker["vkQueueSubmit"],
                  "Extra submission or missing producer query")
            device=timeline.device(frames,steps,realtime.read_steps(folder/"live.csv.device.csv"),
                                   realtime.read_steps(folder/"live.csv.calibration.csv"),warmup=5)
            counts=device["counts"]
            check(counts["submitted"]==queries_gpu and counts["sceneBatches"]==len(steps)
                  and not counts["otherSubmissions"] and not counts["missingRanges"] and not counts["untimed"]
                  and queries==len(steps)*separate,"Unmatched producer ranges")
            report["timing"]=counts
        check(separate or "producer_queue=shared" in log,"Missing producer queue selection")
        check(all((r["queue"]!=gfx[0]["queue"])==separate for r in physics),"Wrong producer queue")
        check(len([r for r in gfx if r["source"]=="render"])==LIVE_FRAMES,"Lost live frame")
        # One peer wait verifies the boot version. The completed blocking
        # batch already accounts for retirement of the producer prefix.
        check(waits==len(records["gpu_wait"])+observed+int(separate)*(1+int(archived)),
              "Unexpected admission or final physics waits")
        report["writer"]=dict(steps=len(steps),startup=pre,submitted=submit_count(worker),
                              queried=worker["vkGetQueryPoolResults"],readinessChecks=queries,waits=observed,
                              queue="same_family" if separate else "shared")
    else:
        # Fixed-step jobs can migrate between the caller and workers. They
        # use legacy submit here, while the graph uses Submit2 on the owner.
        check(waits==len(records["gpu_wait"]),"Unexpected timeline wait")
        check(calls["vkQueueSubmit"]==len(physics) and
              calls["vkQueueSubmit2"]==len(gfx),"Unexpected fixed-clock submission route")
        report["submitsByThread"]={str(t):submit_count(c) for t,c in threads.items() if submit_count(c)}
    return report


def trace_tool(folder):
    manifests=[folder/m/"layer.json" for m in MODES]
    if not any(p.exists() for p in manifests):
        return []  # historical or SDK-managed run
    check(all(p.is_file() for p in manifests),"Incomplete API dump identity")
    stamps=[json.loads(p.read_text(encoding="utf8")) for p in manifests]
    check(all(s==stamps[0] for s in stamps),"Different API dump layers across modes")
    check(set(stamps[0])=={"api","library","manifest"} and
          all(re.fullmatch("[0-9a-f]{64}",stamps[0][k]) for k in ("library","manifest")),
          "Invalid API dump identity")
    return manifests


def verify(folder, binary, node, replay, shared=False):
    result=folder/"audit.json"
    if replay:
        retained=json.loads(result.read_text(encoding="utf8"))
        programs=retained["programs"]
    else:
        player=binary/("studio_shared_check.exe" if shared else "studio.exe")
        desktop=binary/"studio_window_shutter.exe"
        def programs_now():
            return {**players.player(player),desktop.name:sha(desktop)}
        programs=programs_now()
        capture(folder,player,desktop,node)
        check(programs==programs_now(),"Binaries changed during collection")
    archived=replay and "timing" not in retained["reports"]["live"]
    prior_wsi=replay and "fenceBatches" not in retained["reports"]["desktop"]["verified"]
    reports={mode:reconcile(folder,mode,archived,prior_wsi) for mode in MODES}
    files=[folder/(m+".log") for m in MODES]+[folder/m/"api.txt" for m in MODES]
    files+=trace_tool(folder)
    if not archived:files+=[folder/"live.csv.device.csv",folder/"live.csv.calibration.csv"]
    files+=[folder/name for name in ("compute.csv","scene.csv","live.csv","live.csv.steps.csv",
                                     "input.jsonl","startup.ir.json","buffers.ir.json")]
    data=dict(scope="api-dump-diagnostic",programs=programs,reports=reports,
              files={p.relative_to(folder).as_posix():sha(p) for p in files})
    if replay:
        check(data==retained,"Vulkan API evidence changed")
    else:
        result.write_text(json.dumps(data,indent=2,allow_nan=False)+"\n",encoding="utf8")
    for mode,r in reports.items():
        print(mode,"graphics",r["graphics"],"physics",r["physics"],
              "device waits",r["api"]["vkDeviceWaitIdle"],r.get("writer",""))


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--bin",type=Path)
    cli.add_argument("--node",default="node")
    cli.add_argument("--shared",action="store_true",help="Run the existing single-queue test player")
    cli.add_argument("--out",type=Path)
    cli.add_argument("--replay",action="store_true")
    args=cli.parse_args()
    if args.replay:
        if not args.out or args.bin or args.shared:
            cli.error("Replay one retained --out directory without --bin")
        verify(args.out.resolve(strict=True),None,None,True)
        return
    if not args.bin:
        cli.error("Supply a built Release --bin directory")
    binary=args.bin.resolve(strict=True)
    if args.out:
        args.out.mkdir(parents=True)
        verify(args.out.resolve(),binary,args.node,False,args.shared)
    else:
        with TemporaryDirectory(prefix="studio-submit-") as tmp:
            verify(Path(tmp),binary,args.node,False,args.shared)


if __name__=="__main__":
    main()
