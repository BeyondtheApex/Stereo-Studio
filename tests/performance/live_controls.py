"""Same player and dual-view workload with IPC absent, idle, and actively subscribed."""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import time
import uuid

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/"tools"))
from control import Client
from performance import players, timeline, trends
from workloads import identity, read, require, sha

CASES=("idle","subscribed")
NATIVE=("observer","controller")
TEST_MODULES=("STUDIO_TEST_INPUT","STUDIO_TEST_OBSERVER")
# Fixed point of the two calibration transforms. Each actively recomputes
# and commits the pose. The resulting target matches the unmodified control.
TARGET=dict(position=[.046875,1.5,.5],rotation=[0,0,0,1],pressed=False,weight=.875)
WARMUP=30
PERIOD_MS=16


def compile_workload(camera, startup):
    # Use the authored stereo + progressive plan and only the clock from
    # the existing live preset. Nothing in the rendered content is replaced.
    program=read(camera)
    baseline=read(startup)
    program["contract"]["startup"]=baseline["contract"]["startup"]
    program["runtime"]=baseline["runtime"]
    return program


def flags(frames, diagnostics):
    return ["--preset","live","--time","0","--workers","4","--parallel-frame","--headless",
            "--size","320x180","--shadow","256","--prewarm-frames","--interpolate-physics",
            "--frames",str(frames),"--warmup",str(WARMUP),"--fps","90","--rate","120",
            "--photo-hz","15","--pad","--fluid",*(["--profile"] if diagnostics else [])]


def mode(case,tag):
    return case if tag=="C" else "off"


def control(client):
    right,=[s for s in client.sources() if s["provider"]=="process" and s["channel"]=="right"]
    key=right["source"]
    claim=client.request("claim",source=key,epoch=1,ttlMs=10000)
    require(claim["result"]=="applied","Control not claimed")
    command=dict(source=key,epoch=1,ttlMs=10000,sampleUs=claim["clockUs"],pose=TARGET)
    reply=client.request("pose",**command)
    require(reply["result"]=="applied","Control not accepted")
    return dict(command=command,accepted=reply["accepted"])


def run(player, source, path, policy, args, *, modules=(), drive=False):
    path.mkdir()
    channel="control-cost-"+uuid.uuid4().hex
    command=[player,"--program",source,*args,"--metrics",path/"frames.csv","--capture",path/"take"]
    if policy!="off":
        command+=["--ipc",channel]
    env={k:v for k,v in os.environ.items() if k not in ("STUDIO_QUEUE_STUDY","STUDIO_QUEUE_OBSERVER",
         "STUDIO_SUBMISSION_TRACE","STUDIO_GPU_TRACE","VK_LAYER_VALIDATE_SYNC","VK_INSTANCE_LAYERS",
         "VK_LOADER_LAYERS_ENABLE","STUDIO_TEST_SLOW",*TEST_MODULES)}
    if modules:env.update(zip(TEST_MODULES,map(str,modules),strict=True))
    receipt=None
    packets=[]
    with (path/"run.log").open("wb") as log:
        with subprocess.Popen(command,stdout=log,stderr=subprocess.STDOUT,env=env,cwd=path) as proc:
            try:
                if policy=="subscribed":
                    with Client(channel,timeout=20.) as client:
                        if drive:receipt=control(client)
                        reply=client.request("subscribe",intervalMs=PERIOD_MS)
                        require(reply["result"]=="applied","Player rejected subscription")
                        until=time.monotonic()+60
                        while proc.poll() is None:
                            require(time.monotonic()<until,"Unbounded subscription")
                            try:
                                packets.append(client.read(timeout=2))
                            except OSError as error:
                                if getattr(error,"winerror",None) not in (109,232,233):raise
                                break
                            except EOFError:
                                break
                require(proc.wait(timeout=65)==0,f"Failed launch {path}")
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=10)
    (path/"packets.json").write_text(json.dumps(packets,allow_nan=False),encoding="utf-8")
    if drive:(path/"accepted.json").write_text(json.dumps(receipt,allow_nan=False),encoding="utf-8")


def verify_stream(policy, packets, frames):
    require(bool(packets)==(policy=="subscribed"),"Subscription mode or response missing")
    if not packets:return dict(samples=0)
    seq=[]
    times=[]
    lag=[]
    latest_gpu=-1
    previous=None
    for p in packets:
        require(p["version"]==1 and p["result"]=="snapshot" and p["id"]==0 and int(p["epoch"])==1,"Unexpected subscription response")
        stamp=int(p["clockUs"])
        require(not times or stamp>times[-1],"Non-monotonic response")
        times.append(stamp)
        data=p["status"]
        sample=data.get("sample")
        if not sample:continue
        i=int(sample["frame"])
        require(0<=i<len(frames) and (not seq or seq[-1]<=i) and int(sample["tick"])==int(frames[i]["tick"]),
                "Unrelated or future CPU snapshot")
        row=frames[i]
        require(sample["presented"] and int(sample["presentation"])==int(row["presentation"]) and
                math.isclose(sample["sampleSeconds"],float(row["time_s"]),abs_tol=1e-6) and
                math.isclose(sample["cpuMs"],float(row["frame_ms"]),abs_tol=1e-6) and
                math.isclose(sample["simulationSeconds"],int(row["tick"])/120,abs_tol=1e-6),
                "CPU receipt paired to wrong frame")
        raw=sample["raw"]
        snapshot=sample["snapshot"]
        require(raw["world"]==snapshot["world"]==1 and raw["generation"]==snapshot["generation"]==1 and
                raw["sequence"]==int(row.get("sim_sequence",int(row["tick"])+1)) and
                snapshot["sequence"]>0,"Wrong published resource version")
        current=sample["tick"],snapshot["sequence"]
        if previous:
            require((current==previous or current[0]>previous[0] and current[1]>previous[1]),
                    "Inconsistent immutable publication")
        previous=current
        seq.append(i)
        if "gpu" in data:
            gpu=data["gpu"]
            g=int(gpu["frame"])
            require(0<=g<=i and latest_gpu<=g and int(gpu["draws"])==int(frames[g]["draws"]) and
                    int(gpu["uploadBytes"])==int(frames[g]["render_upload_bytes"]) and
                    int(gpu["readbackBytes"])==int(frames[g]["render_readback_bytes"]) and
                    math.isclose(gpu["totalMs"],float(frames[g]["gpu_ms"]),abs_tol=1e-6),
                    "Stale GPU metrics paired to wrong frame")
            latest_gpu=g
            lag.append(i-g)
    require(seq and lag and seq[0]<WARMUP and seq[-1]>=len(frames)-10 and len(set(seq))>=len(frames)//5,
            "Client did not span the steady measurement window")
    return dict(samples=len(seq),distinct=len(set(seq)),first=seq[0],last=seq[-1],gpuLag=max(lag),
                periodMs=timeline.stats((b-a)/1000 for a,b in zip(times,times[1:])))


def verify_native(path,log,packets,rows,drive,modules):
    if drive:
        receipt=read(path/"accepted.json")
        cmd=receipt["command"]
        stamp=receipt["accepted"]
        require(cmd["pose"]==TARGET and cmd["source"]==stamp["source"] and cmd["epoch"]==1 and
                cmd["sampleUs"]==stamp["sampleUs"] and stamp["sequence"]==1,"Unrelated command receipt")
        for row in rows[WARMUP:]:
            require([float(row["target_"+axis]) for axis in "xyz"]==TARGET["position"] and
                    row["grip"]==row["grabbed"]=="0" and row["owner"]=="4",
                    "Different resolved hand level or ownership")
        for packet in packets:
            sample=packet["status"].get("sample")
            if sample and sample["frame"]>=WARMUP:
                require(sample.get("right")==stamp and sample.get("solved",{}).get("input")==stamp and
                        sample["solved"]["lastTick"]==sample["tick"],"Command did not reach display and solver")
    lines=[line for line in log.splitlines() if line.startswith("native systems=")]
    require(len(lines)==int(bool(modules)),"Unexpected or missing module")
    if not modules:return {}
    values={k:int(v) for k,v in re.findall(r"(\w+)=(\d+)(?= |$)",lines[0])}
    edits=values["changed"]
    require(values["systems"]==3 and values["input"]==2*len(rows) and
            (2*(len(rows)-WARMUP)<=edits<=2*len(rows) if drive else edits==0) and
            values["queued"]==values["delivered"]==values["retired"]==values["due"]>=len(rows)//6 and
            not any(values[k] for k in ("failed","rejected","disabled","overflow","lost_events","skipped","cancelled")),
            f"Failed native delivery {values}")
    return values


def exposure_cost(frames):
    # A deadline is sampled by the first eligible display. Each frozen
    # version must finish before the next deadline on this workload. Group
    # by source frame, so the budget can split a replay without hiding work.
    starts=[i for i,r in enumerate(frames) if int(r["photo"])]
    require(starts and starts[0]==0,"Missing first exposure")
    staged=[]
    delays=[]
    bytes_per_view=320*180*8
    for begin,end in zip(starts,starts[1:]+[len(frames)],strict=True):
        phase=frames[begin:end]
        extra=[int(r["draws"])-7 for r in phase]
        reads=[i for i,r in enumerate(phase) if int(r["render_readback_bytes"])]
        require(len(reads)==1 and 0<reads[0] and int(phase[reads[0]]["render_readback_bytes"])==bytes_per_view
                and extra[0]==0 and min(extra)>=0 and sum(extra)==6 and sum(extra[reads[0]+1:])==0 and
                int(phase[0]["frozen_copy_bytes"])>0 and all(int(r["frozen_copy_bytes"])==0 for r in phase[1:]),
                f"Changed or unfinished work for shutter at frame {begin}")
        staged.append(sum(bool(v) for v in extra))
        delays.append((int(phase[reads[0]]["frame_start_ns"])-int(phase[0]["frame_start_ns"]))/1e6)
    return dict(drawFrames=staged,toReadbackMs=timeline.stats(delays))


def camera_deadlines(frames):
    """Reconstruct this 15 Hz take from host timestamps before trusting any receipts."""
    previous=None
    time_ns=0
    last=-1
    fired=[]
    missed=0
    maximum=0.
    for i,row in enumerate(frames):
        now=int(row["frame_start_ns"])
        require(now>0 and (previous is None or now>previous),f"Regressing display clock at {i}")
        # In this unpaused, headless workload the first display starts at
        # zero. Playback admits at most 100 ms of elapsed time per display.
        if previous is not None:
            time_ns+=min(now-previous,100_000_000)
        previous=now
        seconds=time_ns/1e9
        require(abs(float(row["time_s"])-seconds)<1.e-6,f"Display sample off the wall clock at {i}")
        # Use an integer deadline oracle. The clock's published boundary
        # allowance is 10 ns. Collapse overdue periods to the newest one.
        ordinal=(time_ns+10)*15//1_000_000_000
        take=ordinal>last
        skipped=ordinal-last-1 if take else 0
        delay=max(0.,seconds-ordinal/15)*1000 if take else 0.
        require(int(row["photo"])==int(take),f"Wrong 15 Hz admission at display {i}, ordinal {ordinal}")
        if take:
            require(abs(float(row["sample_s"])-seconds)<1.e-7,f"Wrong shutter time at {i}")
            fired.append(i)
            missed+=skipped
            last=ordinal
            maximum=max(maximum,delay)
        else:
            require(not row["sample_s"],f"Stale shutter time at {i}")
        if "cadence_cycle" in row:
            require(int(row["cadence_cycle"])==int(take) and
                    int(row["cadence_ordinal"])==(ordinal if take else 0) and
                    int(row["cadence_skipped"])==skipped and
                    float(row["cadence_hz"])==(15 if take else 0) and
                    abs(float(row["cadence_late_ms"])-delay)<1.e-4 and
                    not int(row["camera_key"]) and not int(row["camera_action"]),
                    f"Inconsistent camera deadline at {i}")
    return dict(frames=fired,skipped=missed,maxDelayMs=maximum,elapsedNs=time_ns)


def verify_camera(frames,clock,frozen,photos):
    grid=camera_deadlines(frames)
    requested=len(grid["frames"])
    # Account for foreground and shutdown work separately. A valid extra
    # shutter on a longer wall-clock run still disqualifies a paired timing.
    require(int(clock["requests"])==int(clock["periodic"])==requested and
            int(clock["skipped"])==grid["skipped"],f"Lost deadline, grid={grid}, clock={clock}")
    require(int(frozen["captured"])==int(frozen["drawn"])==int(photos["written"])==requested and
            int(frozen["stages"])==requested*3 and
            not any(int(o[k]) for o,k in [(frozen,"rejected"),(photos,"dropped"),
                                         (photos,"failed"),(photos,"invalid")]),
            f"Lost camera publication, grid={grid}, frozen={frozen}, photos={photos}")
    return grid


def require_same_take(n,grid,frozen):
    require(n%6==0 and len(grid["frames"])==n//6 and not grid["skipped"] and not int(frozen["tail_submissions"]),
            f"Different timing workload, displays={n}, nominal={n//6}, actual={len(grid['frames'])}, "
            f"elapsed_ns={grid['elapsedNs']}, skipped={grid['skipped']}, "
            f"max_delay_ms={grid['maxDelayMs']:.6f}, tail_submissions={frozen['tail_submissions']}")


def camera_counts(log):
    def numbers(prefix):
        line,=[s for s in log.splitlines() if s.startswith(prefix)]
        return dict(re.findall(r"(\w+)=(\d+)",line))
    return tuple(numbers(name) for name in ("camera_clock ","frozen_camera ","photos submitted="))


def verify_journal(path,frames,expected):
    sources=[r for r in frames if int(r["photo"])]
    manifest,=(path/"take").glob("*/manifest.jsonl")
    entries=[json.loads(line) for line in manifest.read_bytes().splitlines()]
    require(len(entries)==len(sources)==expected,"Lost foreground or writer receipt")
    for index,(e,r) in enumerate(zip(entries,sources,strict=True)):
        require(e["status"]=="written" and e["version"]==int(r["version"]) and
                e["timing"]["physicsTick"]==int(r["tick"]) and e["frame"]==int(r["frame"]) and
                abs(e["timing"]["sampleSeconds"]-float(r["sample_s"]))<1.e-7,
                "Output belongs to another publication")
        require(e["index"]==index and e["path"]==f"f{index:08d}_{e['frame']}" and
                (e["width"],e["height"],e["layers"])==(320,180,1) and
                sorted(e["files"])==["linear.exr","mono.dng","mono.png"],"Unexpected capture target")
        folder=manifest.parent/e["path"]
        meta=read(folder/"frame.json")
        sizes=[(folder/name).stat().st_size for name in e["files"]]
        require(all(meta[key]==e[key] for key in ("frame","version","timing","files","status")) and
                min(sizes)>0 and sum(sizes)==e["imageBytes"],"Incomplete capture files")
    return sources,manifest,entries


def evaluate(path, policy, n, profile, *, drive=False, modules=(), paired_native=False):
    log=(path/"run.log").read_text(encoding="utf-8",errors="replace")
    require("Vulkan errors=0 warnings=0" in log and "validation=0" in log and
            "simulation_clock=realtime display_clock=wall" in log and "gpu_submit " not in log and
            "gpu_outputs " not in log and "start extent=320x180x2 shadow=256 rate=120 " in log and
            f"rendered={n} presented={n} " in log and "dropped_events=0" in log and
            "errors=0 warnings=0" in next(s for s in log.splitlines() if s.startswith("physics steps=")),
            "Mismatch in output, validation, display or physics mode")
    clock,frozen,photos=camera_counts(log)
    csvpath=path/"frames.csv"
    frames=timeline.realtime.read_steps(csvpath)
    grid=verify_camera(frames,clock,frozen,photos)
    expected=len(grid["frames"])
    require(len(frames)==n and all(int(row["frame"])==i and row["presented"]=="1" and
            int(row["version"])==(1<<40)+i and 0<=int(row["tick"])<=math.floor(float(row["time_s"])*120+1e-4) and
            int(row["sim_steps"])==int(row["tick"])-(int(frames[i-1]["tick"]) if i else 0)
            for i,row in enumerate(frames)),"Invalid displayed publication")
    require(("rt_active" in frames[0])==profile,"Mixed profiling modes")
    receipts=read(path/"packets.json")
    client=verify_stream(policy,receipts,frames)
    sources,manifest,entries=verify_journal(path,frames,expected)
    require_same_take(n,grid,frozen)
    work={k:sum(int(row[k]) for row in frames) for k in
          ("draws","filter_draws","render_upload_bytes","render_readback_bytes","frozen_copy_bytes","photo")}
    work["formats"]=sorted({(e["width"],e["height"],e["layers"],tuple(e["files"])) for e in entries})
    hardware=[s for s in log.splitlines() if s.startswith(("avatar_vertices=","device=","gpu_producer ",
                                                          "producer_queue=","raster_samples=","start extent="))]
    sample=frames[WARMUP:]
    scopes=set()
    metrics=trends.interval(log,WARMUP,n-WARMUP,scopes)
    require(metrics and scopes=={2},"Missing process counters")
    for name,col in (("gpu","gpu_ms"),("submit","submit_ms"),("wait","wait_ms"),("frame","frame_ms")):
        d=timeline.stats(float(f[col]) for f in sample)
        require(all(0<=v<math.inf for v in d.values()),"Invalid foreground interval")
        if name=="frame":
            metrics.update({"frame_"+q:d[q] for q in ("p50","p95","p99","worst")})
        else:
            metrics[name]=d["p95"]
    metrics["miss"]=100*sum(float(r["frame_ms"])>1000/90 for r in sample)/len(sample)
    starts=[int(r["frame_start_ns"]) for r in sample]
    details=dict(mode=policy,client=client,metrics=metrics,work=work,device=hardware,
                 hz=timeline.frequency(starts),steps=int(frames[-1]["tick"]),
                 frameInterval=timeline.stats((b-a)/1e6 for a,b in zip(starts,starts[1:])),
                 hashes={p.name:sha(p) for p in (csvpath,path/"packets.json",path/"run.log",manifest)})
    native=verify_native(path,log,receipts,frames,drive,modules)
    if native:details["native"]=native
    if paired_native:
        keys=("draws","filter_draws","render_upload_bytes","render_readback_bytes","frozen_copy_bytes","photo")
        work["steady"]={k:sum(int(row[k]) for row in sample) for k in keys}
        work["perFrameUpload"]=[int(r["render_upload_bytes"]) for r in frames]
        work["perShutterFreeze"]=[int(r["frozen_copy_bytes"]) for r in sources]
        details["shutters"]=exposure_cost(frames)
    if drive:details["hashes"]["accepted.json"]=sha(path/"accepted.json")
    if profile:details["diagnostic"]=timeline.report(csvpath,WARMUP)
    return details


def summarize(batches):
    summary={}
    for case in sorted({row["case"] for row in batches}):
        groups={tag:[row["metrics"] for row in batches if row["tag"]==tag and row["case"]==case]
                for tag in "ABC"}
        metrics=trends.aggregate(*groups.values())
        summary[case]={key:{**stats,"baseline":statistics.median(row[key] for row in groups["A"]),
                                    "repeat":statistics.median(row[key] for row in groups["B"])}
                       for key,stats in metrics.items()}
    return summary


def inputs(player):
    root=player.parent
    assets={p.relative_to(root).as_posix():sha(p) for p in sorted((root/"assets").rglob("*")) if p.is_file()}
    require(assets,"Missing frozen assets")
    return dict(**players.player(player),**assets)


def compatible(runs):
    require(len({identity(r["device"]) for r in runs})==1,"Different device or launch settings")
    for key in {r["case"] for r in runs}:
        counts={identity(r["work"]) for r in runs if r["case"]==key}
        require(len(counts)==1,f"Changed geometry, formats, or traffic for {key}")
    require(len({r["hashes"]["frames.csv"] for r in runs})==len(runs),"Repeated measurement")


def batch(p):
    out=p.out.resolve()
    player=p.player.resolve(strict=True)
    paths=[f.resolve(strict=True) for f in p.modules] if p.modules else []
    reference=None
    if p.reference:
        require(paths,"--reference requires the matching two candidate modules")
        reference=p.reference.resolve(strict=True)
        baseline=reference/"bin"/player.name
        previous=[reference/"native"/f.name for f in paths]
    source=out/"workload.ir.json"
    program=compile_workload(p.camera,p.startup)
    require(120<=p.frames<=630 and p.frames%6==0,"Use complete camera periods before end of scene")
    args=flags(p.frames,p.profile)
    if not p.replay:
        out.mkdir(parents=True)
        source.write_text(json.dumps(program,separators=(",",":"),allow_nan=False),encoding="utf-8")
    require(read(source)==program,"Changed input")
    proof=dict(player=inputs(player),source=sha(source),flags=args,rounds=p.rounds,
               reverse=p.reverse,subscriptionMs=PERIOD_MS,camera=sha(p.camera),startup=sha(p.startup))
    if paths:proof.update(modules=[sha(f) for f in paths],pose=TARGET)
    if reference:
        proof.update(reference=inputs(baseline),previous=[sha(f) for f in previous])
        differences={k for k in proof["player"].keys()|proof["reference"].keys()
                     if proof["player"].get(k)!=proof["reference"].get(k)}
        require(differences=={player.name},f"Expected only host executable to differ: {differences}")
    if not p.replay:
        (out/"settings.json").write_text(json.dumps(proof,indent=2),encoding="utf-8")
    require(read(out/"settings.json")==proof,"Player, input, or flags differ")
    runs=[]
    cases=NATIVE if paths else CASES
    for case,tag,rep in trends.schedule(cases,p.rounds,reverse=p.reverse):
        path=out/f"{case}-{rep}-{tag}"
        policy="subscribed" if paths else mode(case,tag)
        control=bool(reference) and tag!="C"
        switches=dict(drive=case=="controller",modules=previous if control else paths if tag=="C" else ())
        if not p.replay:run(baseline if control else player,source,path,policy,args,**switches)
        data=evaluate(path,policy,p.frames,p.profile,paired_native=bool(paths),**switches)
        runs.append(dict(case=case,tag=tag,round=rep,**data))
        print(path.name,policy,"samples",data["client"]["samples"],"p95",data["metrics"]["frame_p95"],
              "process Mcycles",round(data["metrics"]["intervalCycles"],4),flush=True)
    require(proof["player"]==inputs(player) and proof["source"]==sha(source),"Player or input changed")
    if paths:require(proof["modules"]==[sha(f) for f in paths],"Module changed")
    if reference:
        require(proof["reference"]==inputs(baseline) and proof["previous"]==[sha(f) for f in previous],
                "Reference host or module changed")
    compatible(runs)
    result=dict(**proof,runs=runs,summary=summarize(runs))
    file=out/"comparison.json"
    if not p.replay:file.write_text(json.dumps(result,indent=2,allow_nan=False),encoding="utf-8")
    require(read(file)==json.loads(json.dumps(result,allow_nan=False)),"Replay disagrees with original run")
    print("Verified",len(runs),"processes",len(runs)*(p.frames-WARMUP),"steady frames")
    return result


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for key in ("out","player","camera","startup"):
        parser.add_argument("--"+key,required=True,type=Path)
    parser.add_argument("--modules",metavar=("INPUT","OBSERVER"),nargs=2,type=Path,
                        help="Keep IPC subscribed. Compare native modules in the same test host")
    parser.add_argument("--reference",type=Path,
                        help="Run A and B with a frozen host and its same-named modules, C with the candidate")
    parser.add_argument("--rounds",type=int,default=4)
    parser.add_argument("--frames",type=int,default=270)
    parser.add_argument("--profile",action="store_true",help="Diagnostic lane with full receipts")
    parser.add_argument("--reverse",action="store_true")
    parser.add_argument("--replay",action="store_true")
    parser.add_argument("--opposite",type=Path,help="Replay and combine reversed measurements")
    p=parser.parse_args()
    require(not p.opposite or p.replay,"--opposite requires --replay")
    data=batch(p)
    if p.opposite:
        other=batch(argparse.Namespace(**{**vars(p),"out":p.opposite,"reverse":not p.reverse}))
        for key in data.keys()-{"reverse","runs","summary"}:
            require(data[key]==other[key],f"Different {key} across directions")
        rows=data["runs"]+other["runs"]
        compatible(rows)
        print(json.dumps(summarize(rows),allow_nan=False,indent=2))


if __name__=="__main__":
    main()
