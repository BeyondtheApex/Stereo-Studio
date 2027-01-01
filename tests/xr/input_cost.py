"""Measure complete frame costs with and without recording using only a private XR fixture."""
from __future__ import annotations
import argparse
import csv
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

from mock_run import test_environment
from timing import stats, require, inspect

ROOT=Path(__file__).resolve().parents[2]


def run(engine,out,scene,log,args):
    out.mkdir()
    metrics=out/"metrics.csv"
    events=out/"events.jsonl"
    trace=out/"input.jsonl"
    env=None
    with tempfile.TemporaryDirectory(dir=out) as photos:
        cmd=[engine,"--headless","--metrics",metrics,"--events",events]
        if scene=="xr":
            env=test_environment(args.runtime,out)
            cmd.extend(["--xr","--program",args.controller.resolve(),"--frames","24"])
        else:
            cmd.extend(["--program",args.shutter.resolve(),"--time","2.4","--size","320x192",
                        "--frames","9","--fps","30","--exact","--photo-hz","24","--depth","--capture",photos])
        if log:cmd.extend(["--input-log",trace])
        with (out/"player.log").open("xb") as f:
            r=subprocess.run(cmd,cwd=ROOT,env=env,stdout=f,stderr=subprocess.STDOUT,timeout=45)
        require(r.returncode==0,f"failed, see {out}")
        with metrics.open(encoding="utf-8-sig",newline="") as f:rows=list(csv.DictReader(f))
        require(len(rows)==(24 if scene=="xr" else 42),f"missing frames in {out}")
        require(not log or trace.stat().st_size>0,"missing recording")
        if scene=="xr":
            require((out/"device.jsonl").is_file(),"no private runtime trace")
            if log:
                with trace.open(encoding="utf-8") as f:values=inspect(f)
                (out/"latency.json").write_text(json.dumps(values,indent=2),encoding="utf8")
        files=sorted(f for f in Path(photos).rglob("*") if f.suffix in (".png",".exr",".dng"))
        require(len(files)==(0 if scene=="xr" else 35),"missing exposure output")
        digest=hashlib.sha256(events.read_bytes())
        for file in files:digest.update(file.read_bytes())
    return {
        "frames":len(rows),"bytes":trace.stat().st_size if log else 0,
        "digest":digest.hexdigest(),
        "activeMs":[float(r["frame_ms"])-float(r["wait_ms"]) for r in rows[2:]],
        "wallMs":[float(r["frame_ms"]) for r in rows[2:]],
        "gpuMs":[float(r["gpu_ms"]) for r in rows[2:]],
    }


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for key in ("engine","runtime","controller","shutter","out"):
        p.add_argument("--"+key,type=Path,required=True)
    p.add_argument("--runs",type=int,default=4)
    args=p.parse_args()
    engine=args.engine.resolve(strict=True)
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    summary={}
    for scene in ("xr","exact"):
        records={False:[],True:[]}
        for i in range(args.runs):
            for log in ((True,False) if i%2 else (False,True)):
                name=scene+f"-{i}-"+("record" if log else "silent")
                records[log].append(run(engine,out/name,scene,log,args))
        require(len({r["digest"] for cases in records.values() for r in cases})==1,"recording changed output")
        summary[scene]={}
        for log,results in records.items():
            values={k:stats([v for r in results for v in r[k]]) for k in ("activeMs","wallMs","gpuMs")}
            values["bytesPerSample"]=sum(r["bytes"] for r in results)/sum(r["frames"] for r in results)
            summary[scene]["record" if log else "silent"]=values
        summary[scene]["digest"]=records[True][0]["digest"]
        print(scene,json.dumps(summary[scene]),flush=True)
    (out/"report.json").write_text(json.dumps(summary,indent=2),encoding="utf8")


if __name__=="__main__":main()
