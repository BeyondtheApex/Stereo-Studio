"""Balanced desktop comparison for native event rules and equivalent ordinary tracks."""
import argparse
import copy
import json
import math
from pathlib import Path
import statistics
import sys

from behavior_playback import reference, table, write
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/"tests"/"performance"))
from paired import check, digest, measure, paired, schedule
sys.path.insert(0, str(ROOT/"tools"))
from workloads import scale_cast

CONFIG = json.loads((ROOT/"tests/performance/workloads.json").read_bytes())
SETTINGS = CONFIG["settings"]
CLOCK = CONFIG["cases"]["rigid"]
MARKS = 16


def workload(source, count):
    rules = json.loads(source.read_bytes())
    check(rules["duration"]==8 and rules["cast"]["roles"][0]["name"]=="guest", "Expected event studio fixture")
    # Register inert hand tracks once, then use the shared scale helper.
    # Only the original guest is addressed. Replicas must stay independent.
    role = rules["cast"]["roles"][0]
    for target,value in [("actor.rightHand",[.8,1.05,.25]),("actor.rightElbow",[.77,1.10,0.])]:
        role["tracks"].append({"target":target,"keys":[{"t":0,"ease":"step","value":value}]})
    scale_cast(rules,count)
    rules["sequence"]["markers"] = [
        {"at":round(i*.5+offset,3),"name":f"{name}_{i}"}
        for i in range(MARKS) for name,offset in (("set",.1),("clear",.3))]
    curves = reference(rules)
    curves["cast"]["roles"][0]["tracks"].extend(copy.deepcopy(role["tracks"][1:]))
    check(curves["cast"]["roles"][1:]==rules["cast"]["roles"][1:],"Animated a replica of the guest")
    templates = rules["behaviors"]["rules"]
    rules["behaviors"]["rules"] = []
    for i in range(MARKS):
        for entry in copy.deepcopy(templates):
            condition = entry["when"]
            condition["marker"] += f"_{i}"
            for k in ("from","until"):
                if k in condition:
                    condition[k] = round(condition[k]+.5*i,3)
            rules["behaviors"]["rules"].append(entry)
    for track in [*curves["tracks"],curves["cast"]["roles"][0]["tracks"][0]]:
        initial,on,off=track["keys"]
        track["keys"] = [initial,*[dict(key,t=round(i*.5+key["t"],3)) for i in range(MARKS) for key in (on,off)]]
    return curves,rules


def identities(player):
    folder=player.parent
    files=[*folder.glob("*.dll"),*(folder/"spv").rglob("*.spv"),*(folder/key for key in CONFIG["assets"])]
    check(files and all(p.is_file() for p in files),"Missing dependencies")
    content={p.relative_to(folder).as_posix():digest(p) for p in sorted(files)}
    check(all(content[k]==v for k,v in CONFIG["assets"].items()),"Changed actor inputs")
    return content


def quantiles(samples):
    seq=sorted(map(float,samples))
    check(len(seq) and all(map(math.isfinite,seq)), "Empty or non-finite sample")
    return {"p50":statistics.median(seq),"p95":seq[math.ceil(.95*len(seq))-1],
            "p99":seq[math.ceil(.99*len(seq))-1],"max":seq[-1]}


def runs_for(blocks, diagnostic):
    if diagnostic:
        # Exactness only. These executions do not contribute to timing.
        return [("verify-0-ab","ab"),("verify-1-bc","bc")]
    return schedule(blocks,("ab","bc","cc"))


def compare(args):
    folder=args.output.resolve()
    folder.mkdir(parents=True,exist_ok=False)
    count=args.actors
    a,b=args.before.resolve(),args.after.resolve()
    base,rules=workload(args.input,count)
    paths=[write(folder/"curves.ir.json",base), write(folder/"rules.ir.json",rules)]
    programs={"a":(a,paths[0]),"b":(b,paths[0]),"c":(b,paths[1])}
    def fingerprints():
        other=identities(a)
        check(other==identities(b),"Different builds of dependencies or assets")
        return {"common":other,"executables":[digest(a),digest(b)],"inputs":[digest(p) for p in paths],
                "fixture":digest(args.input),"source":digest(Path(__file__))}
    entries=[]
    output=folder/"raw"
    frames=CLOCK["frames"]
    for pair,order in runs_for(args.blocks,args.diagnostic):
        for index,key in enumerate(order):
            player,program=programs[key]
            dest=output/f"{pair}-{index}-{key}"
            cmd=[player,"--program",program,"--headless","--no-capture","--parallel-frame",
                 "--workers",4,"--frames",frames,"--warmup",SETTINGS["warmup"],
                 "--fps",SETTINGS["fps"],"--rate",SETTINGS["rate"],"--size",SETTINGS["size"],
                 "--shadow",2048,"--metrics",dest/"metrics.csv","--events",dest/"events.jsonl",
                 "--shot",dest/"pair.png"]
            if args.diagnostic:
                cmd.extend(["--validate","--actors",dest/"actors.csv","--views",dest/"views.csv"])
            entries.append((pair,order,key,list(map(str,cmd)),dest))
    manifest=dict(fingerprints=fingerprints(),settings=SETTINGS,frames=frames,actors=count,
                  diagnostics=args.diagnostic,blocks=args.blocks)
    measure(output,manifest,entries,fingerprints)
    return analyze(folder)


def analyze(folder):
    root=folder/"raw"
    manifest=json.loads((root/"manifest.json").read_bytes())
    check(json.loads((root/"verified.json").read_bytes())==manifest["fingerprints"],"Unverified program")
    settings=manifest["settings"]
    frames=manifest["frames"]
    count=manifest["actors"]
    reference_data=None
    runs=[]
    fields=("frame_ms","pose_stage_ms","prepare_ms","forkjoin_ms","physics_ms","gpu_ms","wait_ms","submit_ms")
    for pair,order in runs_for(manifest["blocks"],manifest["diagnostics"]):
        for index,key in enumerate(order):
            d=root/f"{pair}-{index}-{key}"
            rows=table(d/"metrics.csv")
            check(len(rows)==frames and all(int(r["frame"])==i and int(r["actors"])==count and
                  int(r["tick"])==i*settings["rate"]//settings["fps"] and r["presented"]=="1"
                  for i,r in enumerate(rows)), f"Invalid playback {d}")
            text=(d/"stdout.log").read_text(encoding="utf8")
            def header(name):
                return next(line for line in text.splitlines() if line.startswith(name))
            check(f"validation={int(manifest['diagnostics'])}" in header("device=") and
                  "physics=direct" in header("start extent=") and
                  "dropped_events=0" in header("rendered="),"Wrong runtime mode")
            counters=("sim_steps","draws","render_upload_bytes","render_readback_bytes","target_host_bytes")
            identity=dict(device=header("device="),raster=header("raster_samples="),start=header("start extent="),
                          totals={k:sum(int(r[k]) for r in rows) for k in counters},
                          images=[digest(d/name) for name in ("pair.png","pair-right.png")])
            logs=[json.loads(line) for line in (d/"events.jsonl").read_text(encoding="utf8").splitlines()]
            markers=[r for r in logs if r["type"]=="marker"]
            check(len(markers)==MARKS*2,"Missing marker")
            if key=="c":
                check([r["commands"] for r in markers]==[5,4]*MARKS,"Incorrect action count")
                check([r["serial"] for r in logs]==list(range(1,len(logs)+1)),"Lost command receipt")
                # The original frozen players predate timing receipts. Later
                # players must annotate all applied commands, including those
                # produced while there was no advance of the display clock.
                timed=any(k in r for r in logs for k in ("firstInputTick","sampleTick"))
                for r in logs:
                    if timed and r["commands"]:
                        check(r["sampleTick"]==int(rows[r["frame"]]["tick"]) and
                              r["firstInputTick"]>=r["tick"],"Inconsistent command timing")
                        del r["sampleTick"],r["firstInputTick"]
                    for prop in ("commands","result","serial"):
                        del r[prop]
            identity["signals"]=logs
            if manifest["diagnostics"]:
                check("Vulkan errors=0 warnings=0" in text,"Validation failed")
                identity["actors"]=digest(d/"actors.csv")
                identity["views"]=digest(d/"views.csv")
            if reference_data is None:
                reference_data=identity
            changed=[k for k in reference_data if reference_data[k]!=identity[k]]
            check(not changed,f"Playback mismatch {changed} in {d}")
            used=rows[settings["warmup"]:]
            check(all(float(r["gpu_ms"])>0 for r in used),"Missing timestamps")
            sample=dict(pair=pair,order=order,case=key,n=len(used),
                        late=sum(float(r["frame_ms"])>settings["budgetMs"] for r in used))
            for field in fields:
                for suffix,value in quantiles(r[field] for r in used).items():
                    sample[field+"_"+suffix]=value
            runs.append(sample)
    measures=[k for k in runs[0] if k not in ("case","order","pair","n")]
    _,cases,groups,offsets=paired(runs,measures,"abc")
    result=dict(identity=reference_data,runs=runs,cases=cases,groups=groups,orders=offsets)
    (folder/"summary.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
    if manifest["diagnostics"]:
        print("Validated the same views, poses and stereo output for",count,"actors")
        return
    for name,data in groups.items():
        print(name,"paired frame P95",data["frame_ms_p95"])


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--input",type=Path,required=True)
    p.add_argument("--before",type=Path,required=True)
    p.add_argument("--after",type=Path,required=True)
    p.add_argument("--actors",type=int,default=2)
    p.add_argument("--blocks",type=int,default=4)
    p.add_argument("--output",type=Path,required=True)
    p.add_argument("--diagnostic",action="store_true")
    compare(p.parse_args())
