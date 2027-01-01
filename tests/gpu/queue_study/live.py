"""Matched real-time player trials. Keep paced frames out of fixed-clock trends."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import statistics as st
import subprocess
import sys

from queues import observation, quantile, save
sys.path.insert(0, str(Path(__file__).resolve().parents[3]/"tools"))
from performance import players, realtime, trends
from workloads import identity, read, require, sha, validate


def startup(frozen, program):
    plan=validate(frozen)
    require(plan.get("sampling") and set(plan["cases"])=={"rigid","mixed"}, "Use the sampled physical workloads")
    doc=read(program)
    require(doc.pop("contract")=={"major":1,"minor":0,"startup":1}, "Unknown startup protocol")
    runtime=doc.pop("runtime")
    presets=[v["settings"] for v in runtime["presets"] if v["name"]=="live"]
    require(presets==[{"simulation":"realtime"}], "Wrong playback preset")
    for case in plan["cases"].values():
        require(read(frozen/case["path"])==doc, "Live preset changed scene contents")
    cfg=plan["settings"]
    require((cfg["size"],cfg["rate"],cfg["fps"])==("1920x1080",120,90), "Expected 120 Hz with 90 Hz display")
    return plan


def describe(log, case, frames, expected):
    def one(prefix):
        hits=[line for line in log.splitlines() if line.startswith(prefix)]
        require(len(hits)==1, f"{case} expected one {prefix}")
        return hits[0]
    device=one("device=")
    require("validation=0" in device and one("producer_queue=")=="producer_queue="+expected,
            "Unexpected queue selection or validation")
    if expected=="same_family":
        info=dict(re.findall(r"(\w+)=(\d+)",one("gpu_producer ")))
        require(info["separate"]=="1" and int(info["available"])>=2 and
                f'graphics_family={info["family"]} ' in device, "Missing same-family queue")
    else:
        require("gpu_producer " not in log, "Control opened a second queue")
    require(one("simulation_clock=")=="simulation_clock=realtime display_clock=wall" and
            one("runtime preset=").startswith('runtime preset="live" simulation=realtime ') and
            one("start extent=").startswith("start extent=1920x1080x2 shadow=1024 rate=120 ") and
            "physics=direct" in one("start extent="), "Wrong delivery or solve mode")
    require(one("rendered=").startswith(f"rendered={frames} presented={frames} ") and "dropped_events=0" in log
            and "Vulkan errors=0 warnings=0" in log and "errors=0 warnings=0" in one("physics steps="),
            "Lost graphics, physics or event work")
    require("gpu_submit " not in log and "gpu_outputs " not in log, "Unexpected tracing")
    return [device,one("avatar_vertices="),one("raster_samples="),one("start extent="),one("staging_image_bytes=")]


def delivery(rows, fps, rate):
    groups=[]
    current=None
    longest=held=0
    for r in rows:
        held=held+1 if int(r["sim_steps"])==0 else 0
        longest=max(longest,held)
        tick=int(r["tick"])
        at=int(r["frame"])
        age=1000*(float(r["time_s"])-tick/rate)
        if age<=2000/fps:
            if current:
                current["recovered"]=at
                current=None
            continue
        if not current:
            current=dict(first=at,firstTick=tick,frames=0,worstAge=0,recovered=None)
            groups.append(current)
        current["frames"]+=1
        if age>current["worstAge"]:
            current.update(worstAge=age,at=at,tick=tick)
        for col in ("physics_ms","frame_ms","gpu_ms","submit_ms","wait_ms"):
            current[col]=max(current.get(col,0.),float(r[col]))
    return groups,longest


def time_trial(path, data, case, tag, index, plan, replay):
    key=f"{case}-{tag}-{index:02}"
    run=path/key
    csv=run/"frame.csv"
    steps=run/"frame.csv.steps.csv"
    logfile=run/"output.log"
    settings=plan["settings"]
    warm=settings["warmup"]
    n=data["frames"]
    profile=data["profile"]
    expected="shared" if data["control"] and tag!="C" else "same_family"
    fresh=data.get("freshPaths",False)
    image=run/"image"/"studio.exe"
    source=path/"active.ir.json"
    command=["--headless","--size",settings["size"],"--shadow","1024","--fps",str(settings["fps"]),
             "--rate",str(settings["rate"]),"--workers","4","--parallel-frame","--prewarm-frames",
             "--preset","live","--time","0","--no-capture","--frames",str(n),"--warmup",str(warm),
             *plan["cases"][case]["flags"]]
    if profile:
        command+=["--profile"]
    if not replay:
        run.mkdir()
        exe,_,_=players.activate(path,data,case,tag,plan)
        if fresh:
            for name,digest in players.player(exe).items():
                players.copy_checked(exe.parent/name,image.parent/name,digest)
            exe=image
        env={k:v for k,v in os.environ.items() if k not in
             ("STUDIO_QUEUE_STUDY","STUDIO_QUEUE_OBSERVER","STUDIO_SUBMISSION_TRACE","STUDIO_GPU_TRACE",
              "VK_LAYER_VALIDATE_SYNC","VK_INSTANCE_LAYERS","VK_LOADER_LAYERS_ENABLE")}
        with logfile.open("wb") as f:
            subprocess.run([exe,"--program",source,*command,"--metrics",csv],cwd=path,env=env,
                           stdout=f,stderr=subprocess.STDOUT,timeout=100,check=True)
        require(sha(source)==data["caseSources"][case], "Active input changed")
    log=logfile.read_text(encoding="utf8",errors="replace")
    hardware=describe(log,key,n,expected)
    rows=players.table(csv,n)
    result,work=observation(csv,warm,n,True)
    if fresh:
        package=players.player(image)
        expectedFiles=dict(data["players"][tag])
        build=next(k for k in expectedFiles if k.endswith(".exe"))
        expectedFiles["studio.exe"]=expectedFiles.pop(build)
        require(package==expectedFiles,"Isolated player changed")
        load,=re.findall(r"^program=.* load_ms=([0-9.]+)",log,re.M)
        warmup=re.findall(r"^warmup_physics_steps=([0-9]+) load_ms=([0-9.]+)",log,re.M)
        require(len(warmup)<=1 and math.isfinite(float(load)) and float(load)>0,"Invalid startup counters")
        result.update(program_ms=float(load),warm_steps=int(warmup[0][0]) if warmup else 0,
                      warm_setup_ms=float(warmup[0][1]) if warmup else 0.)
        result["max_physics_batch_ms"]=max(float(r["physics_ms"]) for r in rows[warm:])
    scopes=set()
    counts=trends.interval(log,warm,n-warm,scopes)
    require(scopes=={2} and counts, "No steady host interval")
    result.update(counts)
    require(all(int(r["version"])==(1<<40)+i and r["presented"]=="1" and
                int(r["draws"])>0 and not int(r["render_readback_bytes"]) and
                math.isclose(float(r["sim_s"])*settings["rate"],int(r["tick"]),abs_tol=1e-5)
                for i,r in enumerate(rows)), "Lost version, unexpected copy or drift")
    require(result["future_by_ms"]==0 and all(int(r["sim_steps"])==int(r["tick"])-int(old["tick"])
            for old,r in zip(rows,rows[1:])), "Inconsistent timing or unpublished step")
    sample=rows[warm:]
    # A stall may fit wholly below P99. Preserve the actual publication,
    # repeated display run, worst age, CPU/GPU work and catch-up point.
    stalls,held=delivery(sample,settings["fps"],settings["rate"])
    result["repeated"]=sum(int(r["sim_steps"])==0 for r in sample)
    result["longest_repeat"]=held
    result["stall_intervals"]=len(stalls)
    result["stale_frames"]=sum(e["frames"] for e in stalls)
    result["over_reserve"]=sum(float(r["frame_ms"])>settings["budgetMs"]*.7 for r in sample)
    result["upload"]=sum(int(r["render_upload_bytes"]) for r in sample)
    require(len(rows)==n and result["upload"]>0 and all(
                math.isfinite(float(r[k])) and float(r[k])>=0
                for r in rows for k in ("gpu_ms","submit_ms","frame_ms","wait_ms")),
            "Missing device work or invalid timings")
    require(steps.exists()==profile and ("rt_active" in sample[0])==profile, "Unexpected diagnostic coverage")
    execution=dict(name=key,case=case,tag=tag,rep=index,route=expected,hardware=hardware,
                   work=identity(work),command=command,log=sha(logfile),table=sha(csv),metrics=result,stalls=stalls)
    if profile:
        execution["steps"]=sha(steps)
        execution["writer"]=realtime.complete(rows,realtime.read_steps(steps),warm)
    print(key, expected, "P99", result["frame_ms99"], "interval", result["interval_ms99"],
          "tick age",result["age_ms99"],flush=True)
    return execution


def reduce(records):
    # The existing FEM fixture replaces some static room geometry.
    # Device, sampling and resolution still have to match across all cases.
    require(len({identity(r["hardware"][:1]+r["hardware"][2:4]) for r in records})==1,
            "Device or render settings changed")
    summary={}
    for case in sorted({s["case"] for s in records}):
        trial=[s for s in records if s["case"]==case]
        require(len({identity(r["hardware"]) for r in trial})==1, "Changed geometry within a workload")
        require(len({x["work"] for x in trial})==1, "Different frame, draw or transfer work")
        members={k:[x["metrics"] for x in trial if x["tag"]==k] for k in "ABC"}
        summary[case]={}
        for metric in trial[0]["metrics"]:
            a,b,c=([r[metric] for r in members[k]] for k in "ABC")
            summary[case][metric]=dict(control=st.median(a),candidate=st.median(c),
                paired=st.median(y-x for x,y in zip(a,c,strict=True)),
                noise=quantile([abs(y-x) for x,y in zip(a,b,strict=True)],95))
    return summary


# Use the existing cost policy for like-for-like intervals. Live cohorts never
# enter fixed-step history. Counts below stay visible even below a percentile.
COSTS = dict(frame_p50="frame_ms50",frame_p95="frame_ms95",frame_p99="frame_ms99",
             frame_worst="frame_ms100",gpu="gpu_ms95",gpu99="gpu_ms99",
             wait="wait_ms95",submit="submit_ms95",**{k:k for k in trends.INTERVAL})
EVENTS = ("over_reserve","over_budget","double_period","stale_frames")


def compare(first,second):
    """Combine only two independently replayed trials in opposite launch order."""
    def settings(d):
        return {k:v for k,v in d.items() if k not in ("summary","runs","reverse")}
    require(settings(first)==settings(second) and first["reverse"]!=second["reverse"] and
            not first["profile"], "Use matched non-diagnostic opposite orders")
    players.check_components(first["players"],None)
    runs=first["runs"]+second["runs"]
    require(len({r["table"] for r in runs})==len(runs), "Duplicate frame table")
    # Check hardware, transfers and draws across the two sets, not just within.
    cases=reduce(runs)
    report={}
    for case in cases:
        groups={k:[r["metrics"] for r in runs if r["case"]==case and r["tag"]==k] for k in "ABC"}
        a,b,c=([{k:m[column] for k,column in COSTS.items()} for m in groups[tag]] for tag in "ABC")
        points=[dict(binary=players.executable(first["players"][tag]),values=trends.aggregate(a,b,data))
                for tag,data in (("A",a),("C",c))]
        alerts={k:v for k in COSTS if (v:=trends.changes(points,k))["flag"] in ("review","regression","drift")}
        events={k:{tag:sum(r[k] for r in batch) for tag,batch in groups.items()} for k in EVENTS}
        failed=[k for k,v in alerts.items() if trends.COLUMNS[k]["gate"] and v["flag"]!="review"]
        failed.extend(k for k,v in events.items() if v["C"])
        report[case]=dict(alerts=alerts,events=events,failed=failed)
    return report


def execute(args):
    out=args.out.resolve()
    saved=out/"live.json"
    program=args.program.resolve()
    frozen=args.frozen.resolve()
    plan=startup(frozen,program)
    workload=identity(plan)
    cases=["rigid","mixed"]
    manifest=out/"inputs.json"
    if args.replay:
        prior=read(saved)
        binaries=prior["players"]
        require(not (args.reference or args.candidate), "Replay reads the retained binaries")
    else:
        require(args.reference and args.candidate, "Provide both release players")
        binaries,_=players.stage(out,args.reference.resolve(),args.candidate.resolve(),frozen,plan)
        players.copy_checked(program,out/"live.ir.json",sha(program))
    require(sha(program)==sha(out/"live.ir.json"), "Live program changed")
    for cfg in plan["cases"].values():
        cfg["path"]="live.ir.json"
    require(plan["settings"]["warmup"]+30<=args.frames<=720, "Use steady samples within this program")
    data=dict(workload=workload,players=binaries,caseSources={k:sha(program) for k in cases},
              rounds=args.rounds,reverse=args.reverse,frames=args.frames,profile=args.profile,control=args.control)
    if args.fresh_paths:
        data["freshPaths"]=True
    schedule=list(trends.schedule(cases,args.rounds,reverse=args.reverse))
    players.check_staged(out,binaries,None,plan)
    if args.replay:
        require(read(manifest)==data, "Different timing settings or player")
    else:
        save(manifest,data)
    if not args.replay and not args.fresh_paths:
        # Exercise both launch paths before timing. Keep these records separate.
        prime={**data,"frames":90}
        for tag in "AC":
            time_trial(out,prime,"mixed",tag,-1,plan,False)
    data["runs"]=[time_trial(out,data,*s,plan,args.replay) for s in schedule]
    data["summary"]=reduce(data["runs"])
    players.check_staged(out,binaries,None,plan)
    if args.replay:
        require(prior==data, "Changed live evidence")
    else:
        save(saved,data)
    print("Verified",len(schedule),"processes",len(schedule)*(args.frames-plan["settings"]["warmup"]),"paced frames")
    return data


if __name__=="__main__":
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--reference",type=Path)
    cli.add_argument("--candidate",type=Path)
    for name in ("program","frozen","out"):
        cli.add_argument("--"+name,type=Path,required=True)
    cli.add_argument("--rounds",type=int,default=4)
    cli.add_argument("--frames",type=int,default=540)
    cli.add_argument("--control",action="store_true",help="Require one queue on A and B, a second queue on C")
    cli.add_argument("--reverse",action="store_true")
    cli.add_argument("--fresh-paths",action="store_true",help="Distinct player path per trial, no primer or system cache changes")
    cli.add_argument("--profile",action="store_true",help="Separate writer and presentation diagnostics")
    cli.add_argument("--replay",action="store_true")
    cli.add_argument("--opposite",type=Path,help="Replay the opposite order too and check paced costs and deadlines")
    args=cli.parse_args()
    if args.opposite:
        require(args.replay and not args.profile, "Use --opposite with --replay on unprofiled trials")
        other=argparse.Namespace(**{**vars(args),"out":args.opposite,"reverse":not args.reverse})
        result=compare(execute(args),execute(other))
        print(json.dumps(result,indent=2,allow_nan=False))
        require(not any(v["failed"] for v in result.values()),"Paced performance or deadline violation")
    else:
        execute(args)
