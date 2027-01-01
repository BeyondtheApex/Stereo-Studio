"""Append verified fixed-workload results to the offline engineering ledger."""
from __future__ import annotations

import argparse
import copy
import csv
from datetime import datetime, timezone
import json
import math
import os
import re
from pathlib import Path
import statistics as st
import sys

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import bench
from performance import results_store
import workloads as loads
from performance import players
from workloads import identity as signature, require

ROOT = TOOLS.parent
WORK = Path(os.environ.get("FRAME_WORK", ROOT.parent / "engine-work")).resolve()
VERSION = 3
# Values are costs. Decreases are investigated too if the input or state changed.
# Absolute floors and relative sensitivity are engineering policy, not device limits.
COLUMNS = {}
def metric(key, title, group, unit, floor, relative=.03, *, gate=False):
    COLUMNS[key] = dict(title=title, group=group, unit=unit, floor=floor, relative=relative, gate=gate)

for stat, label, floor in (("p50", "P50", .04), ("p95", "P95", .05), ("p99", "P99", .12), ("worst", "最大", .35)):
    metric("frame_"+stat, "应用帧 "+label, "帧时间", "ms", floor, gate=stat in ("p50","p95"))
metric("miss", "超过预算的帧", "帧时间", "%", .15, 0, gate=True)
for key, label, floor in (
    ("busy", "扣除帧首等待的墙钟", .05), ("wait", "帧首等待", .03),
    ("physics", "物理阶段", .04), ("pose_stage", "姿态阶段", .04),
    ("animation", "动画", .015), ("forkjoin", "任务调度至汇合", .04),
    ("prepare", "准备求值", .012), ("submit", "录制与提交阶段", .03),
    ("one", "单步帧", .05), ("two", "双步帧", .05)):
    metric(key, label+" P95", "CPU 路径", "ms", floor, gate=key in ("busy","physics","submit"))
for key, label in (("gpu","图形 GPU"), ("skin","蒙皮"), ("shadow","阴影"),
                    ("surface","双目表面"), ("style","后处理"), ("filter","滤镜")):
    metric(key, label+" P95", "图形 GPU", "ms", .02 if key=="gpu" else .01, gate=key=="gpu")
metric("gpu99", "图形 GPU P99", "图形 GPU", "ms", .04)
metric("upload", "每帧上传", "传输", "KiB", .25, .01, gate=True)
metric("readback", "每帧读回", "传输", "KiB", .25, .01, gate=True)
metric("target", "每帧目标姿态读取", "传输", "B", 28)
metric("copy", "每帧冻结复制", "传输", "KiB", .25)
HOST = {
    "cpu": ("进程 CPU 均摊", "cpu_ms", "ms/帧", .06, 1),
    "user": ("用户态 CPU 均摊", "user_ms", "ms/帧", .04, 1),
    "kernel": ("内核态 CPU 均摊", "kernel_ms", "ms/帧", .04, 1),
    "cycles": ("每帧 CPU 周期", "cycles", "百万", .3, 1e6),
    "peak": ("峰值工作集", "peak_working_set_bytes", "MiB", 4, 2**20),
    "commit": ("峰值提交内存", "peak_commit_bytes", "MiB", 4, 2**20),
    "faults": ("进程缺页总数", "page_faults", "次", 100, 1),
    "hard": ("硬缺页", "hard_faults", "次", 2, 1),
    "switches": ("上下文切换", "context_switches", "次", 50, 1),
    "cache": ("缓存未命中", "cache_misses", "次", 100, 1),
    "dramRead": ("DRAM 读取", "dram_read_bytes", "MiB", 1, 2**20),
    "dramWrite": ("DRAM 写入", "dram_write_bytes", "MiB", 1, 2**20),
}
for key, (label,field,unit,floor,divisor) in HOST.items():
    metric(key,label,"CPU 与访存",unit,floor,.05,gate=key in ("cpu","cycles","peak","commit"))


# Interval counters are collected only at the edges of the measured CPU
# submission range. Do not compare them with whole-process accounting.
INTERVAL = {
    "intervalCpu": ("稳态进程 CPU", "ms/帧", .03, True),
    "intervalMain": ("稳态主线程 CPU", "ms/帧", .03, True),
    "intervalCycles": ("稳态进程周期", "百万/帧", .1, True),
    "intervalMainCycles": ("稳态主线程周期", "百万/帧", .08, True),
    "intervalFaults": ("稳态缺页", "次", 32, False),
    "intervalResident": ("结束时工作集", "MiB", 4, False),
    "intervalPrivate": ("结束时专用内存", "MiB", 4, False)
}
for key,(title,unit,floor,gate) in INTERVAL.items():
    metric(key,title,"稳态 CPU 与访存",unit,floor,.05,gate=gate)


def interval(log,first,frames,scopes=None):
    lines=[s for s in log.splitlines() if s.startswith("host_interval ")]
    if not lines:
        return {}
    require(len(lines)==1,"Repeated host interval")
    pairs=[s.split("=",1) for s in lines[0].split()[1:]]
    require(all(len(pair)==2 and re.fullmatch(r"[0-9]+",pair[1]) for pair in pairs),
            "Invalid interval values")
    values={k:int(v) for k,v in pairs}
    require(len(values)==len(pairs) and values["first"]==first and values["frames"]==frames and frames>0,
            "Mismatched measurement window")
    # Old logs did not nest the main-thread reads. Keep them replayable,
    # but never compare timings across different measurement boundaries.
    version=values.get("scope_version",1)
    require(version in (1,2), "Unknown host interval scope")
    if scopes is not None:
        scopes.add(version)
        require(len(scopes)==1, "Mixed host interval scopes")
    if values["available"]==0:
        require(scopes is None or version!=2,"Nested CPU interval unavailable in a measured run")
        return {}
    require(values["available"]==1 and all(values[k]>0 for k in
            ("process_cycles","main_cycles","initial_resident_bytes","final_resident_bytes",
             "initial_private_bytes","final_private_bytes")), "Incomplete host interval")
    if version==2:
        require(all(values["main_"+k]<=values["process_"+k] for k in
                    ("user_100ns","kernel_100ns","cycles")), "Main interval exceeds process interval")
    def ms(prefix):
        return (values[prefix+"_user_100ns"]+values[prefix+"_kernel_100ns"])/10000/frames
    return dict(intervalCpu=ms("process"),intervalMain=ms("main"),
                intervalCycles=values["process_cycles"]/1e6/frames,
                intervalMainCycles=values["main_cycles"]/1e6/frames,
                intervalFaults=values["page_faults"],intervalResident=values["final_resident_bytes"]/2**20,
                intervalPrivate=values["final_private_bytes"]/2**20)


def compare_interval(raw):
    coverage={tag:{bool(INTERVAL.keys() & pair.keys()) for pair in samples.values()}
              for tag,samples in raw.items()}
    require(all(len(modes)==1 for modes in coverage.values()) and coverage["A"]==coverage["B"],
            "Inconsistent interval coverage")
    if coverage["A"]==coverage["C"]:
        return {}
    # A candidate with new instrumentation can have no matched controls
    # in a historical series. Preserve those observations separately. Do
    # not fabricate a zero, flag an improvement or invent an A/A estimate.
    tag="C" if True in coverage["C"] else "A"
    observations={}
    for k in INTERVAL:
        costs=numbers([pair.pop(k) for pair in raw[tag].values()])
        observations[k]=dict(value=rounded(st.median(costs)),lo=rounded(min(costs)),hi=rounded(max(costs)),
                             n=len(costs))
        if tag=="A":
            for pair in raw["B"].values():
                pair.pop(k)
    return {tag:observations}


def numbers(values):
    require(values and all(type(x) in (float,int) and math.isfinite(x) and x>=0 for x in values),
            "Invalid or missing cost")
    return values


def percentile(values, p=.95):
    return sorted(numbers(values))[math.ceil(p*len(values))-1]


def rounded(value):
    return round(value, 7)


def process_metrics(host, frames):
    """Normalize process counters across every rendered frame, including warmup."""
    require(type(frames) is int and frames>0, "Missing process frame count")
    data={}
    if host is not None:
        require("diagnostic" not in host and host["scope"]=="process-lifetime" and host["provider"]=="win32-process",
                "Incompatible counter scope")
        require(all(type(host.get(f)) in (float,int) and math.isfinite(host[f]) and host[f]>=0
                    for f in ("cpu_ms","user_ms","kernel_ms","wall_ms","cycles","peak_working_set_bytes",
                              "peak_commit_bytes","page_faults")), "Partial host measurements")
        require(host["cpu_ms"]>0 and host["wall_ms"]>0 and host["cycles"]>0 and
                host["peak_working_set_bytes"]>0 and host["peak_commit_bytes"]>0 and
                math.isclose(host["cpu_ms"],host["user_ms"]+host["kernel_ms"]),
                "Inconsistent host counters")
    for key,(_,field,_,_,divisor) in HOST.items():
        if host and host.get(field) is not None:
            data[key]=host[field]/divisor/(frames if key in ("cpu","cycles","user","kernel") else 1)
    return data


def summarize(path, settings, expected, host=None):
    warm, fps, rate = (settings[k] for k in ("warmup","fps","rate"))
    report, states = bench.stats(path, warm, fps, rate)
    with path.open(encoding="utf-8-sig",newline="") as stream:
        rows=list(csv.DictReader(stream))
    require(len(rows)==expected and len(rows)>warm, "Wrong sample count")
    require(all(not int(r.get("rt_active",0)) for r in rows), "Do not mix realtime samples with fixed clocks")
    require(all(int(r["version"])==(1<<40)|i and int(r["draws"])>0 and
                abs(float(r["time_s"])-i/fps)<1.e-5 for i,r in enumerate(rows)), "Version or clock drift")
    # This identity contains no durations. Keep it stable across all builds.
    geometry=[tuple(r[k] for k in ("draws","actors","filter_draws","host_steps","device_steps",
                                    "unpublished_steps","exposure_taps","exposure_writes","photo"))
              for r in rows]
    state=signature([states,geometry])
    sample=rows[warm:]
    def values(k):
        return numbers([float(r[k]) for r in sample])
    frame=values("frame_ms")
    data={"frame_"+s:report["timings"]["frame_ms"][s] for s in ("p50","p95","p99","worst")}
    data["miss"]=100*sum(x>settings["budgetMs"] for x in frame)/len(sample)
    for key in ("physics","wait","pose_stage","animation","prepare","submit","forkjoin","gpu",
                "skin","shadow","surface","style","filter"):
        data[key]=percentile(values(key+"_ms"))
    data["gpu99"]=percentile(values("gpu_ms"),.99)
    data["busy"]=percentile([max(0.,v-w) for v,w in zip(frame,values("wait_ms"))])
    for key,n in (("one",1),("two",2)):
        timings=[v for v,r in zip(frame,sample) if int(r["sim_steps"])==n]
        if timings:
            data[key]=percentile(timings)
    for key,field in (("upload","render_upload_bytes"),("readback","render_readback_bytes"),
                      ("copy","frozen_copy_bytes"),("target","target_host_bytes")):
        if field in rows[0]:
            data[key]=st.fmean(values(field))/(1 if key=="target" else 1024)
    data.update(process_metrics(host,len(rows)))
    numbers(list(data.values()))
    return data,state


def retained_gain(recent,anchor,spec):
    """Detect erosion of a verified saving even below the first anchor.

    A single fast process or executable is never the reference. Take the
    slower of two different consecutive improved builds, require an absolute
    loss plus the same loss in BOTH contemporary control differences, and
    require a second independent observation among the last three builds.
    Preserve old savings outside the short slope window as well.
    """
    items=list(recent.items())
    if len(items)<6:
        return None
    tail=[v for _,v in items[-3:]]
    winner=None
    keys=("value","paired","twin")
    for i in range(1,len(items)-4):
        pair=items[i:i+2]
        if any(v["down"]*4<3*v["n"] for _,v in pair):
            continue
        ref={k:max(v[k] for _,v in pair) for k in keys}
        threshold=max(spec["floor"],spec["relative"]*ref["value"],2*tail[-1]["scatter"],
                      *(v["noise"] for _,v in pair),2*st.median(v["scatter"] for v in tail))
        if min(anchor-ref["value"],-ref["paired"],-ref["twin"])<=threshold:
            continue
        loss=[min(v[k]-ref[k] for k in keys) for v in tail]
        if loss[-1]<=threshold or st.median(loss)<=threshold*.5:
            continue
        if winner is None or ref["value"]<winner["basis"]:
            winner=dict(basis=ref["value"],binaries=[b for b,_ in pair],
                        delta=rounded(tail[-1]["value"]-ref["value"]),
                        matched=rounded(loss[-1]),threshold=rounded(threshold))
    return winner


def changes(points,key):
    """Use the initial reference and the last distinct executable, never a moving-only target."""
    spec=COLUMNS[key]
    valid=[p for p in points if key in p["values"]]
    if not valid or valid[-1] is not points[-1]:
        return {"flag":"missing"}
    current=valid[-1]
    now=current["values"][key]
    anchor=valid[0]["values"][key]["value"]
    prior=next((v for v in reversed(valid[:-1]) if v["binary"]!=current["binary"]),None)
    if prior is None:
        return {"flag":"base","anchor":anchor}
    previous=prior["values"][key]["value"]
    delta=now["value"]-anchor
    step=now["value"]-previous
    floor=max(spec["floor"],spec["relative"]*anchor)
    # Keep the most recent observation of each executable in observation order.
    # A repeated measurement must not masquerade as an extra version.
    recent={}
    for p in valid:
        recent.pop(p["binary"],None)
        recent[p["binary"]]=p["values"][key]
    window=list(recent.values())[-8:]
    y=[v["value"] for v in window]
    slope=st.median((b-y[i])/(j-i) for j,b in enumerate(y) for i in range(j)) if len(y)>1 else 0
    rising=sum(b>a for a,b in zip(y,y[1:]))
    # A single isolated change must beat the P95 of this batch's A/A.
    # For sustained drift require consistent direction over multiple builds,
    # and corroboration against BOTH contemporary controls. One noisy old
    # run must never permanently mask small cumulative regressions.
    robust=max(floor,2*st.median(v["scatter"] for v in window))
    trend=len(y)>=4 and rising*3>=2*(len(y)-1) and slope*(len(y)-1)>robust
    limit=max(floor,now["noise"])
    if trend and step<=limit:
        limit=max(robust,2*now["scatter"])
    direction=now["up"]*4>=3*now["n"] and min(now["paired"],now["twin"])>limit
    flag="stable"
    if delta>limit and direction:
        flag="drift" if trend and step<=limit else "regression"
    elif delta>floor or step>max(floor,now["noise"],prior["values"][key]["noise"]) or trend:
        flag="review"
    elif delta < -limit and max(now["paired"],now["twin"]) < -limit and now["down"]*4>=3*now["n"]:
        flag="improved"
    verdict=dict(flag=flag,anchor=anchor,previous=previous,step=rounded(step),delta=rounded(delta),
                 slope=rounded(slope),builds=len(y),threshold=rounded(limit),trend=trend)
    if flag not in ("regression","drift"):
        loss=retained_gain(recent,anchor,spec)
        if loss:
            verdict.update(flag="drift",lostGain=loss,threshold=loss["threshold"])
    return verdict


def aggregate(base, repeat, candidate):
    require(len(base)==len(repeat)==len(candidate)>=4 and len(candidate)%2==0,"Need at least four A/A and A/B rounds")
    keys=set(base[0])
    require(all(set(row)==keys for rows in (base,repeat,candidate) for row in rows),
            "Coverage changed within this batch")
    require(keys<=COLUMNS.keys(),"Unknown metric")
    out={}
    for k in sorted(keys):
        values=numbers([x[k] for x in candidate])
        control=numbers([x[k] for x in base])
        twins=numbers([x[k] for x in repeat])
        center=st.median(values)
        diffs=[v-a for v,a in zip(values,control)]
        replicas=[v-b for v,b in zip(values,twins)]
        spread=[abs(a-b) for a,b in zip(control,twins)]
        out[k]=dict(value=rounded(center),lo=rounded(min(values)),hi=rounded(max(values)),
                    n=len(values),noise=rounded(percentile(spread)),scatter=rounded(st.median(spread)),
                    paired=rounded(st.median(diffs)),twin=rounded(st.median(replicas)),
                    up=sum(x>0 and y>0 for x,y in zip(diffs,replicas)),
                    down=sum(x<0 and y<0 for x,y in zip(diffs,replicas)))
    return out

def schedule(cases, rounds, *, reverse=False):
    require(type(rounds) is int and rounds >= 4 and rounds % 2 == 0,
            "Use an even number of rounds of at least four")
    require(cases and len(set(cases)) == len(cases), "Choose unique cases")
    # A and B are the same executable. In each two-round block C precedes
    # both controls once and follows both once. Rotate the twin labels too.
    for rep in range(rounds):
        for i in (range(len(cases)) if rep % 2 == 0 else reversed(range(len(cases)))):
            order = ("ABC", "CBA", "BAC", "CAB")[(rep + 2*i) % 4]
            for tag in (order[::-1] if reverse else order):
                yield cases[i], tag, rep


def source_path(path):
    rel=path.resolve().relative_to(WORK.resolve())
    value="../engine-work/"+rel.as_posix()
    require(results_store.valid_ref(value),"Unsafe evidence path")
    return value


def read_batch(path, frozen, cpu):
    """Accept A and B from the same baseline player and C from the candidate."""
    casebook=loads.validate(frozen)
    m=loads.read(path)
    require(not m.get("exclude_from_trends") and "diagnostic" not in str(m.get("capture_mode","")),
            "Diagnostic captures cannot enter the fixed timing series")
    require(m["workload"]==loads.identity(casebook) and m["settings"]==casebook["settings"],
            "Wrong frozen workload or settings")
    settings=m["settings"]
    bins=m["players"]
    require(bins["A"]==bins["B"],"Different control settings")
    protocol=m.get("protocol",0)
    require(protocol in (0,1,2,3,4),"Unknown measurement protocol")
    require(m.get("deployment")==("installed" if protocol==4 else None),"Unexpected deployment mode")
    sdk=m.get("physx")
    stereo=m.get("stereo")
    require((protocol>=3)==bool(stereo) and (sdk is None or stereo),
            "Component measurements require a matching stereo proof")
    strict=m.get("protocol",0)>0
    if strict:
        if m["protocol"]>=2:
            hw=m["machine"]
            require((hw["model"]==cpu or hw["model"].startswith(cpu+" ")) and hw["family"] and hw["logical"]>0 and
                    all(r["host"]["logical_processors"]==hw["logical"] for r in m["runs"]),"Wrong CPU topology")
        require(m["cpu"]==cpu and m["frozen"]==source_path(frozen/"workload.json"),"Wrong capture identity")
        require(set(bins)==set("ABC") and m["caseSources"].keys()==set(m["args"]["cases"]),"Wrong player set")
        players.check_staged(path.parent,bins,sdk,casebook)
        if protocol==4:
            require(type(m["args"]["reverse"]) is bool, "Unknown installation order")
            players.installed(path.parent,m)
            for trial in m["prime"]:
                require(Path(trial["command"][0]).resolve()==players.launch_path(path.parent,m,trial["version"]).resolve(),
                        "Wrong package used to prime this installation")
    else:
        require(m["sources"]["A"]==m["sources"]["B"]==m["sources"]["C"],
                "Different scenes in the legacy batch")
    if not strict:
        # The archived four-way experiments also measured a different IR as D.
        # Compare only A/B/C, just as we exclude D in the timing loop below.
        require(set(bins) in (set('ABC'),set('ABCD')),'Unknown legacy player')
        players.check_components({k:bins[k] for k in 'ABC'},None)
    def binary(tag):
        if sdk:
            return signature(players.components(bins[tag],sdk))
        return players.executable(bins[tag])
    fixed={k:v for k,v in bins["A"].items() if k not in players.varied(sdk)} if sdk else {
        k:v for k,v in bins["A"].items() if not k.endswith(".exe")}
    require(m["rounds"]>=4 and m["rounds"]%2==0,"Missing repeated runs")
    cases=m["args"]["cases"]
    require(cases and len(set(cases))==len(cases) and set(cases)<=casebook["cases"].keys(),"Unknown or duplicate cases")
    if stereo:
        require(stereo["hash"]==players.check_stereo(evidence_file(stereo["source"]),bins,sdk,cases,casebook),
                "Changed stereo witness manifest")
    if strict:
        require(len(m["runs"])==len(cases)*m["rounds"]*3 and len(m["prime"])==2*len(cases),
                "Unexpected run count")
        require([(r["case"],r["version"],r["rep"]) for r in m["runs"]]==list(schedule(cases,m["rounds"],reverse=m["args"].get("reverse",False))),
                "Measurement order changed")
        require([(r["case"],r["version"],r["rep"]) for r in m["prime"]]==
                [(case,tag,-1) for case in cases for tag in "AC"],"Missing cache priming")
    groups={}
    for case in cases:
        cfg=casebook["cases"][case]
        raw={"A":{},"B":{},"C":{}}
        source=m["caseSources"][case] if strict else m["sources"]["A"]
        require(source==loads.sha(frozen/cfg["path"]),"Mismatched IR")
        scene=loads.read(frozen/cfg["path"])
        physics="direct" if scene["world"]["physics"] or {"--pad","--fluid"}.intersection(cfg["flags"]) else "inactive"
        hardware=state=None
        scopes=set()
        evidence=[]
        for r in m["runs"]:
            tag=r["version"]
            if r["case"]!=case or tag not in raw:
                continue
            rep=r["rep"]
            require(r["source"]==source and rep not in raw[tag],"Wrong input or repeated run")
            name=f"{case}-{tag}-{rep:02d}"
            require(name==r["log"],"Unexpected evidence path")
            folder=path.parent/name
            args=r["command"]
            require(len(args)>3 and Path(args[0]).resolve()==players.launch_path(path.parent,m,tag).resolve() and
                    Path(args[2]).resolve()==(path.parent/"active.ir.json").resolve(),"Unexpected launch path")
            expected=["--program",args[2],"--headless","--size",settings["size"],
                      "--fps",str(settings["fps"]),"--rate",str(settings["rate"]),"--workers","0",
                      "--frames",str(cfg["frames"]),"--warmup",str(settings["warmup"]),
                      "--prewarm","--prewarm-frames","--no-capture",*cfg["flags"],"--metrics",args[-1]]
            require(args[1:]==expected and Path(args[-1]).resolve()==(folder/"frame.csv").resolve(),
                    "Command or CPU scheduling changed")
            log=(folder/"output.log").read_text(encoding="utf8",errors="replace")
            hw=r["hardware"]
            require(hw==[line for line in log.splitlines()
                         if line.startswith(("device=","raster_samples=","avatar_vertices="))] and
                    len(hw)==3 and "validation=0" in hw[0] and
                    f"raster_samples={cfg['samples']} " in log and "Vulkan errors=0 warnings=0" in log and
                    f"extent={settings['size']}x2 shadow=2048 rate={settings['rate']}" in log and
                    f"rendered={cfg['frames']} presented={cfg['frames']}" in log and
                    "dropped_events=0" in log and f" physics={physics} frames={cfg['frames']}" in log,"Unexpected device, quality or errors")
            require(not strict or r.get("host"), "Missing host counters")
            values,identity=summarize(folder/"frame.csv",settings,cfg["frames"],r.get("host"))
            values.update(interval(log,settings["warmup"],cfg["frames"]-settings["warmup"],scopes))
            hardware=hardware or hw
            state=state or identity
            require(hardware==hw and state==identity,"Mismatched devices, geometry or simulation states")
            raw[tag][rep]=values
            evidence.append([name,loads.sha(folder/"frame.csv"),loads.sha(folder/"output.log")])
        require(all(set(x)==set(range(m["rounds"])) for x in raw.values()),"Missing round")
        unpaired=compare_interval(raw)
        base,twin,new=([raw[tag][i] for i in range(m["rounds"])] for tag in "ABC")
        group=dict(case=case,workload=m["workload"],quality=settings,scene=cfg["ir"],
                   samples=cfg["samples"],roles=cfg["roles"],frames=cfg["frames"],
                   runtime=signature(fixed),hardware=hardware,state=state,
                   cpu=cpu,shadow=2048,workers=0,flags=cfg["flags"])
        if sdk:
            group.update(component=players.kind(sdk),player=players.executable(bins["A"]))
            if group["component"]=="adapter":
                group["fixedSdk"]={k:sdk["A"][k] for k in ("revision","dll")}
        if protocol==4:
            group["deployment"]="installed"
        if scopes=={2}:
            group["hostScopeVersion"]=2
        shared=dict(batch=path.parent.name,source=source_path(path),hash=loads.sha(path),
                    frozen=source_path(frozen/"workload.json"),
                    proof=signature(evidence),at=datetime.fromtimestamp(path.stat().st_mtime,timezone.utc)
                    .isoformat(timespec="seconds"),frames=cfg["frames"]-settings["warmup"],rounds=m["rounds"])
        if m.get("protocol",0)>=2:
            shared["machine"]=m["machine"]
        if stereo:
            shared["stereo"]=stereo
        def point(tag,values):
            p=dict(**shared,binary=binary(tag),tag=tag,values=aggregate(base,twin,values))
            if sdk:
                p["component"]=sdk[tag]
            if tag in unpaired:
                p["unpaired"]=unpaired[tag]
            return p
        groups[case]=(group,point("A",base),point("C",new))
    require(groups,"No profiles")
    return groups


def insert(perf, batches, ref_revision, candidate_revision, cohort=""):
    require(not cohort or re.fullmatch(r"[a-z0-9][a-z0-9-]{0,31}",cohort),"Invalid cohort identifier")
    require(perf["version"]==VERSION,"Replay previous data from evidence first")
    require(batches and all(isinstance(r,str) and re.fullmatch(r"[a-zA-Z0-9_.+/-]{3,64}",r)
                            for r in (ref_revision,candidate_revision)), "Invalid revision name")
    require(ref_revision!=candidate_revision,"Use distinct revision names")
    for case,(spec,anchor,point) in copy.deepcopy(batches).items():
        if spec.get("deployment"):
            require(cohort and spec["deployment"]=="installed","Isolate installed packages in a named cohort")
        if spec.get("component"):
            require(cohort and spec["component"] in ("physx","solver","adapter"),"Isolate the SDK experiment in a named cohort")
        name=cohort+"/"+case if cohort else case
        anchor["revision"]=ref_revision
        point["revision"]=candidate_revision
        profiles=perf["profiles"]
        if name not in profiles:
            profiles[name]=dict(spec=spec,cohort=cohort,points=[anchor])
        profile=profiles[name]
        require(profile["spec"].get("hostScopeVersion")==spec.get("hostScopeVersion"),
                name+" CPU sampling scope changed. Start a separate cohort.")
        require(profile["spec"]==spec,name+" workload, machine or output changed")
        points=profile["points"]
        require(points[0]["binary"]==anchor["binary"] and points[0]["revision"]==ref_revision,
                "Cannot rebase the long-term reference")
        require(all(p["binary"]!=point["binary"] or p["revision"]==candidate_revision for p in points),
                "A measured binary cannot change its label")
        require(all(p["hash"]!=point["hash"] and p["proof"]!=point["proof"] for p in points[1:]),
                "Duplicate measurement or reused evidence")
        require(not any(p["source"]==point["source"] and p["tag"]==point["tag"] for p in points),
                "Duplicate measurement")
        require(point["at"]>=points[-1]["at"],"Out-of-order measurement")
        if "machine" in point:
            require(all(v.get("machine",point["machine"])==point["machine"] for v in points),
                    "CPU, OS or logical processor count changed")
        # New counters start with their own freshly measured A/A baseline.
        for k in set(anchor["values"])-points[0]["values"].keys():
            origin={k:anchor[k] for k in ("source","batch","frames","rounds","at","proof","hash")}
            points[0]["values"][k]=dict(anchor["values"][k],origin=origin)
        points.append(point)
        profile["change"]={k:changes(points,k) for k in COLUMNS}
        point["alerts"]={k:c["flag"] for k,c in profile["change"].items()
                         if c["flag"] in ("regression","drift","review")}
    perf["metrics"]=COLUMNS
    return perf


def evidence_file(ref):
    require(results_store.valid_ref(ref) and ref.startswith("../engine-work/"),"Unexpected evidence location")
    path=(WORK/ref.removeprefix("../engine-work/")).resolve()
    require(ref==source_path(path),"Non-canonical evidence location")
    return path


def replay(perf, legacy_frozen=None):
    """Rebuild summaries from manifests, CSV and logs. Do not trust imported quantiles."""
    fresh={"version":VERSION,"profiles":{}}
    batches={}
    for name,series in perf["profiles"].items():
        points=series["points"]
        require(len(points)>1,"No candidate measurements")
        for point in points[1:]:
            path=evidence_file(point["source"])
            require(loads.sha(path)==point["hash"],f"Changed {path}")
            frozen=(evidence_file(point["frozen"]).parent if point.get("frozen") else legacy_frozen)
            require(frozen is not None,"Provide --frozen to migrate old evidence")
            if path not in batches:
                batches[path]=read_batch(path,frozen,series["spec"]["cpu"])
            case=series["spec"]["case"]
            group=batches[path][case]
            require(group[0]==series["spec"] and group[2]["binary"]==point["binary"] and
                    group[1]["binary"]==points[0]["binary"] and group[2]["proof"]==point["proof"],
                    f"Changed profile, player or raw results in {path}")
            # A copied archive can change the manifest's modification time.
            # Keep the recorded observation time, guarded by its original proof.
            for item in group[1:]:
                item["at"]=point["at"]
            insert(fresh,{case:group},points[0]["revision"],point["revision"],series.get("cohort",""))
    require(set(fresh["profiles"])==set(perf["profiles"]),"Missing evidence")
    return fresh


def validate_point(point, spec):
    require(point["frames"]==spec["frames"]-spec["quality"]["warmup"] and
            type(point["rounds"]) is int and point["rounds"]>=4 and point["rounds"]%2==0,
            "Incorrect sample count")
    require(all(re.fullmatch("[0-9a-f]{64}",point[k]) for k in ("binary","proof","hash")),
            "Invalid evidence hash")
    for key in ("frozen","source"):
        evidence_file(point[key])
    if "stereo" in point:
        evidence_file(point["stereo"]["source"])
        require(re.fullmatch("[0-9a-f]{64}",point["stereo"]["hash"]),"Invalid stereo proof")
    if spec.get("component"):
        require("stereo" in point and spec["component"] in ("physx","solver","adapter") and
                re.fullmatch("[0-9a-f]{64}",spec["player"]) and
                re.fullmatch("[0-9a-f]{40}",point["component"]["revision"]) and
                re.fullmatch("[0-9a-f]{64}",point["component"]["dll"]),"Invalid SDK point")
        key={"solver":"provider","adapter":"adapter"}.get(spec["component"])
        keys={"revision","dll"} | ({key} if key else set())
        require(set(point["component"])==keys and
                (not key or re.fullmatch("[0-9a-f]{64}",point["component"][key])),
                "Wrong adapter pin for this component")
        if key=="adapter":
            require(spec.get("fixedSdk")=={k:point["component"][k] for k in ("revision","dll")},
                    "An adapter comparison must keep the SDK fixed")
    require(datetime.fromisoformat(point["at"]).tzinfo is not None,"Unzoned observation time")
    values=point["values"]
    independent=point.get("unpaired",{})
    if independent:
        require(independent.keys()==INTERVAL.keys() and not values.keys() & INTERVAL.keys(),
                "Invalid unpaired metric set")
        for v in independent.values():
            numbers([v["lo"],v["value"],v["hi"]])
            require(v["lo"]<=v["value"]<=v["hi"] and v["n"]==point["rounds"],"Unpaired results incomplete")
    require({"frame_p50","frame_p95","frame_p99","frame_worst","miss","gpu","physics","wait","submit",
             "busy","upload","readback"}<=values.keys()<=COLUMNS.keys(),"Invalid metric set")
    require(0<=values["miss"]["value"]<=100 and
            0<values["frame_p50"]["value"]<=values["frame_p95"]["value"]<=
            values["frame_p99"]["value"]<=values["frame_worst"]["value"],"Inconsistent frame metrics")
    for key,v in values.items():
        numbers([v[k] for k in ("value","lo","hi","noise","scatter","up","down","n")])
        require(all(type(v[k]) in (int,float) and math.isfinite(v[k]) for k in ("paired","twin")),
                "Invalid paired change")
        origin=v.get("origin",point)
        if "origin" in v:
            require(point["tag"]=="A","Only a new counter can start with a later reference")
            evidence_file(origin["source"])
        require(v["lo"]<=v["value"]<=v["hi"] and v["scatter"]<=v["noise"] and
                all(type(v[k]) is int for k in ("up","down","n")) and
                v["up"]+v["down"]<=v["n"]==origin["rounds"], "Invalid distribution for "+key)


def inspect(perf, gate=False, *, reserve=0, as_json=False, quiet=False, evidence=False, tail=False):
    require(perf.get("version")==VERSION and perf.get("profiles") and perf["metrics"]==COLUMNS,
            "Missing results or changed policy")
    require(type(reserve) is int and 0<=reserve<=80,"Reserve must be an integer between 0 and 80")
    if evidence:
        fresh=replay(perf)
        require(fresh["profiles"]==perf["profiles"],"Ledger differs from original evidence")
    failures=[]
    reports={}
    for name,series in perf["profiles"].items():
        points=series["points"]
        last=points[-1]
        spec=series["spec"]
        cohort=series.get("cohort","")
        expected=(cohort+"/" if cohort else "")+spec["case"]
        require(len(points)>=2 and points[0]["tag"]=="A" and expected==name,"Missing anchor")
        require(spec["quality"]==loads.spec()["settings"],"Incorrect timing or quality settings")
        require("hostScopeVersion" not in spec or spec["hostScopeVersion"]==2,"Unknown CPU sampling scope")
        require("deployment" not in spec or (cohort and spec["deployment"]=="installed"),"Unknown package layout")
        for index,p in enumerate(points):
            validate_point(p,spec)
            if index:
                require(p["tag"]=="C" and p["binary"]!=points[0]["binary"] and p["at"]>=points[index-1]["at"],
                        "Unexpected run order or player")
        require(len({p["proof"] for p in points[1:]})==len(points)-1,"Repeated measurement")
        status={k:changes(points,k) for k in COLUMNS}
        require(series["change"]==status,"Outdated verdict")
        require(last["alerts"]=={k:c["flag"] for k,c in status.items() if c["flag"] in
                                 ("regression","drift","review")},"Outdated alerts")
        flagged=[k for k,c in status.items() if c["flag"] in ("regression","drift")]
        review=[k for k,c in status.items() if c["flag"]=="review"]
        unavailable=[k for k,c in status.items() if c["flag"]=="missing"]
        frames=last["values"]["frame_p95"]["value"]
        limit=spec["quality"]["budgetMs"]
        allowed=limit*(1-reserve/100)
        # An idle-looking graphics pass says nothing about CPU headroom.
        # Check each wall-clock path independently. Never sum concurrent work
        # or compare the sum of CPU time on all threads with one frame.
        headroom={k:rounded(allowed-last["values"][k]["value"]) for k in
                  ("frame_p95","frame_p99","busy","gpu","intervalMain") if k in last["values"]}
        for k in headroom:
            cost=last["values"][k]["value"]
            if cost>allowed and (tail or k!="frame_p99"):
                reason="frame budget" if cost>limit else "headroom"
                failures.append(f"{name}/{reason}"+("" if k=="frame_p95" else " "+k))
        failures.extend(name+"/"+k for k in flagged if COLUMNS[k]["gate"])
        # Losing previously measured gate counters must not turn a red build green.
        lost=[k for k in unavailable if COLUMNS[k]["gate"] and any(k in p["values"] for p in points[:-1])]
        failures.extend(name+"/missing "+k for k in lost)
        reports[name]=dict(revision=last["revision"],builds=len({p["binary"] for p in points}),
                           p95=frames,budgetMs=limit,remainingMs=rounded(allowed-frames),
                           headroomMs=headroom,tailShortfall=headroom["frame_p99"]<0,
                           regression=flagged,review=review,missing=unavailable,
                           hostScopeVersion=spec.get("hostScopeVersion",1 if last.get("unpaired") or
                                                      INTERVAL.keys() & last["values"].keys() else None),
                           unpaired=last.get("unpaired",{}),
                           observations=[dict(source=p["source"],label=p["revision"],alerts=p["alerts"])
                                         for p in points[1:] if p["alerts"]],
                           reasons={k:status[k] for k in flagged+review})
        if spec.get("component"):
            reports[name].update(component=spec["component"],fixedPlayer=spec["player"],pin=last["component"])
        if last.get("stereo"):
            reports[name]["stereo"]=last["stereo"]
        if not (as_json or quiet):
            print(name, last["revision"], "P95",frames,"ms", "remaining",rounded(allowed-frames),
                  "ms", "P99 margin",headroom["frame_p99"],"ms", "flags",flagged, "review",review, "lost",lost)
    if as_json:
        print(json.dumps(dict(profiles=reports,failures=failures,reservePercent=reserve,includeTail=tail),allow_nan=False))
    if gate and failures:
        raise ValueError("Performance review required: "+", ".join(failures))
    return failures


def rebuild(frozen,ledger=results_store.LEDGER):
    original=results_store.read(ledger).get("performance",{})
    require(original.get("version") in (1,2),"Only a previous ledger needs migration")
    fresh=replay(original,frozen)
    inspect(fresh)
    with results_store.locked(ledger):
        book=results_store.read(ledger)
        require(book["performance"]==original,"A concurrent publication changed the record")
        fresh["updated"]=book["updated"]=datetime.now(timezone.utc).isoformat(timespec="seconds").replace("+00:00","Z")
        book["performance"]=fresh
        results_store.write(ledger,book)


def publish(batches, base, candidate, ledger=results_store.LEDGER, *, cohort=""):
    with results_store.locked(ledger):
        b=results_store.read(ledger)
        perf=b.setdefault("performance",dict(version=VERSION,profiles={}))
        insert(perf,batches,base,candidate,cohort)
        inspect(perf)
        stamp=datetime.now(timezone.utc).isoformat(timespec="seconds").replace("+00:00","Z")
        perf["updated"]=b["updated"]=stamp
        results_store.write(ledger,b)


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    sub=cli.add_subparsers(dest="command",required=True)
    add=sub.add_parser("import")
    add.add_argument("results",type=Path)
    add.add_argument("--frozen",required=True,type=Path)
    add.add_argument("--base",required=True)
    add.add_argument("--candidate",required=True)
    add.add_argument("--cpu",required=True)
    add.add_argument("--cohort",default="",help="Separate named history, e.g. instrumented CPU intervals")
    add.add_argument("--preview",action="store_true",
                     help="Check the isolated pair and emit JSON without reading or writing the performance ledger")
    check=sub.add_parser("check")
    check.add_argument("--gate",action="store_true")
    check.add_argument("--tail",action="store_true",help="Also require P99 to fit the selected frame budget")
    check.add_argument("--json",action="store_true",dest="as_json")
    check.add_argument("--evidence",action="store_true",help="Re-read and hash every raw sample")
    check.add_argument("--reserve",type=int,default=0,help="Enforce reserved time in percent with --gate")
    migrate=sub.add_parser("migrate",help="Rebuild a previous ledger from original raw measurements")
    migrate.add_argument("--frozen",required=True,type=Path)
    args=cli.parse_args()
    if args.command=="import":
        batches=read_batch(args.results.resolve(),args.frozen.resolve(),args.cpu)
        if args.preview:
            pair=insert(dict(version=VERSION,profiles={}),batches,args.base,args.candidate,args.cohort)
            inspect(pair,as_json=True)
        else:
            publish(batches,args.base,args.candidate,cohort=args.cohort)
    elif args.command=="migrate":
        rebuild(args.frozen.resolve())
    else:
        inspect(results_store.read().get("performance",{}),args.gate,reserve=args.reserve,
                as_json=args.as_json,evidence=args.evidence,tail=args.tail)


if __name__=="__main__":
    sys.stdout.reconfigure(encoding="utf8")
    try:
        main()
    except (OSError,ValueError,KeyError,TypeError) as ex:
        sys.exit(str(ex))
