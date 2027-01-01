"""Repeat the 180-frame cold upload comparison with fixed installs and A/A controls."""
import argparse
import csv
import math
import os
from pathlib import Path
import re
import statistics as st
import subprocess

from queues import digest, read, require, save


def fingerprint(folder):
    files=[folder/"studio.exe", *folder.glob("*.dll")]
    for tree in ("authoring","assets","shaders","spv"):
        files.extend(p for p in (folder/tree).rglob("*") if p.is_file())
    return {p.relative_to(folder).as_posix():digest(p) for p in sorted(files)}


def p95(sequence):
    samples=sorted(sequence)
    require(samples and all(math.isfinite(x) for x in samples),"Bad timing")
    return samples[math.ceil(.95*len(samples))-1]


def collect(folder, scene, exe, path, candidate, replay, *, diagnostic=None, validate=False):
    table=path.with_suffix(".csv")
    report=path.with_suffix(".log")
    argv=[str(exe),"--headless","--frames","180","--warmup","45","--metrics",str(table),
          "--size","1920x1080","--shadow","1024","--fps","90","--rate","120","--workers","4",
          "--prewarm-frames","--parallel-frame","--pipeline-simulation","--interpolate-physics"]
    if scene=="mixed":
        argv.extend(["--pad","--fluid"])
    if validate:
        argv.append("--validate")
    if not replay:
        env={k:v for k,v in os.environ.items() if not k.startswith("STUDIO_") and
             k not in ("VK_LAYER_VALIDATE_SYNC","VK_INSTANCE_LAYERS")}
        if diagnostic:
            env.update(diagnostic)
        if validate:
            env["VK_LAYER_VALIDATE_SYNC"]="1"
        with report.open("wb") as out:
            subprocess.run(argv,cwd=folder,env=env,stdout=out,stderr=subprocess.STDOUT,timeout=90,check=True)
    log=report.read_text(encoding="utf8")
    def one(prefix):
        row,=[s for s in log.splitlines() if s.startswith(prefix)]
        return row
    hardware=[one(k) for k in ("device=","avatar_vertices=","raster_samples=","staging_image_bytes=")]
    require(f"validation={int(validate)}" in hardware[0] and "workers=4 " in hardware[-1]
            and "start extent=1920x1080x2 shadow=1024 rate=120 " in log
            and "physics=direct" in log and "rendered=180 presented=180 " in log and "dropped_events=0" in log
            and "Vulkan errors=0 warnings=0" in log and "errors=0 warnings=0" in one("physics steps=")
            and "gpu_submit " not in log and "gpu_outputs " not in log,"Unexpected workload",path)
    with table.open(encoding="utf-8-sig",newline="") as stream:
        rows=list(csv.DictReader(stream))
    require(len(rows)==180 and all(int(row["frame"])==i and row["presented"]=="1" for i,row in enumerate(rows)),
            "Invalid frame sequence",table)
    fields="frame version tick draws sim_steps render_upload_bytes render_readback_bytes device_steps host_steps".split()
    identity=[tuple(r[k] for k in fields) for r in rows]
    records=rows[45:]
    data=dict(re.findall(r"(\w+)=([0-9.]+)",one("asset_load_ms=")))
    copies=[int(data[k+"_copies" if candidate else k+"_submits"]) for k in ("buffer","image")]
    sizes=[int(data[k+"_bytes"]) for k in ("geometry","texture")]
    submits=[int(data[k+"_submits"]) for k in ("buffer","image")]
    require(all(0<s<=n for s,n in zip(submits,copies)) and all(sizes),"Incomplete uploads")
    staging={}
    if candidate:
        staging={k:int(v) for k,v in data.items() if k.startswith("staging_")}
        peak=staging["staging_peak_bytes"]
        require(sum(submits)<sum(copies) and 0<peak<=max(staging["staging_budget_bytes"],staging["staging_largest_bytes"])
                and peak<=staging["staging_peak_allocated"],"Invalid staging lifetime",path)
    costs={k:float(data[k]) for k in ("asset_load_ms","buffer_ms","image_ms","buffer_immediate_ms","image_immediate_ms")}
    costs["cold_sync_ms"]=costs["buffer_immediate_ms"]+costs["image_immediate_ms"]
    costs["transfer_ms"]=costs["buffer_ms"]+costs["image_ms"]
    costs["submits"]=sum(submits)
    for key in ("submit_ms","frame_ms","gpu_ms","physics_ms","wait_ms"):
        costs[key]=p95(float(r[key]) for r in records)
    costs["next_physics_ms"]=p95(float(r["physics_ms"]) for r in records[1:])
    costs["residual_ms"]=p95(float(a["submit_ms"])-float(b["physics_ms"]) for a,b in zip(records,records[1:]))
    costs["over"]=sum(float(r["frame_ms"])>1000/90 for r in records)
    result=dict(command=argv,log=digest(report),frames=digest(table),hardware=hardware,bytes=sizes,copies=copies,
                submits=submits,staging=staging,costs=costs)
    return result,(hardware,identity,copies,sizes)


def run(args):
    output=args.out.resolve()
    folders=[d.resolve(strict=True) for d in (args.base,args.candidate)]
    require(args.pairs>=2 and args.pairs%2==0,"Use paired orders")
    files=[fingerprint(folder) for folder in folders]
    require(files[0].keys()==files[1].keys() and [k for k in files[0] if files[0][k]!=files[1][k]]==["studio.exe"],
            "Only the executable may change")
    if not args.replay:
        output.mkdir()
    evidence=dict(files=files,runs={},summary={},exclude_from_trends=True)
    for scene in ("rigid","mixed"):
        reference=None
        for mode in ("AB","AA"):
            pairs=[]
            n=args.pairs if mode=="AB" else args.pairs//2
            for i in range(n):
                measurements={}
                for label in "AB"[::(-1)**i]:
                    name=f"{scene}-{mode}-{i}-{label}"
                    changed=mode=="AB" and label=="B"
                    run,state=collect(output,scene,folders[int(changed)]/"studio.exe",output/name,changed,args.replay)
                    reference=reference or state
                    require(reference==state,"Changed state, quality or payload",name)
                    evidence["runs"][name]=run
                    measurements[label]=run["costs"]
                pairs.append((measurements["A"],measurements["B"]))
            summary=evidence["summary"][scene+mode]={}
            for key in pairs[0][0]:
                a,b=zip(*((x[key],y[key]) for x,y in pairs))
                delta=[y-x for x,y in zip(a,b)]
                summary[key]=dict(a=st.median(a),b=st.median(b),paired=st.median(delta),
                                  down=sum(x<0 for x in delta),higher=sum(x>0 for x in delta),n=n)
            print(scene,mode,summary["cold_sync_ms"],flush=True)
    require(files==[fingerprint(folder) for folder in folders],"Players changed")
    if args.replay:
        require(read(output/"proof.json")==evidence,"Evidence changed")
    else:
        save(output/"proof.json",evidence)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ("base","candidate","out"):
        parser.add_argument(name,type=Path)
    parser.add_argument("--pairs",type=int,default=10)
    parser.add_argument("--replay",action="store_true")
    run(parser.parse_args())
