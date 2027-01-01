"""Compare the frozen ordinary path, current ordinary path and current image material.

'schedule' pairs the identical current binary with itself, swaps only the
binary (ordinary path), then swaps only the material binding (feature cost).
"""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"performance"))
from paired import check,digest,measure,paired,schedule

N,COLD=225,45
METRICS=("frame_ms","gpu_ms","surface_ms","prepare_ms","submit_ms","wait_ms","physics_ms","skin_ms","shadow_ms")
WORK=("frame","tick","version","animation_s","time_s","sim_steps","actors","valid","presented",
      "hand_x","hand_y","hand_z","prop_x","prop_y","prop_z","grip","grabbed","render_upload_bytes","render_readback_bytes")


def fingerprints(plan):
    files={}
    for label,root in plan["bins"].items():
        folder=Path(root)
        files[label]={"exe":digest(folder/"studio.exe")}
        for path in [*folder.glob("*.dll"),*(p for p in (folder/"spv").rglob("*") if p.is_file()),*(folder/"assets").rglob("*.glb")]:
            files[label][path.relative_to(folder).as_posix()]=digest(path)
    for key,original in files["a"].items():
        if key!="exe":
            check(files["b"].get(key)==original,"Changed library, existing shader or mesh "+key)
    cases=Path(plan["cases"])
    cases_files=[cases/("material-"+mode+".ir.json") for mode in ("base","live")]
    base,live=[json.loads(p.read_bytes()) for p in cases_files]
    for i in (0,1):
        p=live["outputs"]["pipelines"][i]
        source,=p.pop("materials")
        p["after"]=[source["source"]["pipeline"]]
    check(base==live,"Feature workload differs beyond the declared image read")
    files["plans"]={p.name:digest(p) for p in cases_files}
    return files


def runs(plan):
    for pair,order in schedule(2,("bb","ab","bc","ba","cb")):
        for side,case in enumerate(order):
            root=Path(plan["output"])/(pair+"-"+str(side)+case)
            app=Path(plan["bins"]["a" if case=="a" else "b"])/"studio.exe"
            ir="material-live.ir.json" if case=="c" else "material-base.ir.json"
            argv=[str(app),"--headless","--profile","--prewarm","--prewarm-frames","--no-capture",
                  "--workers","2","--program",str(Path(plan["cases"])/ir),"--size","1920x1080","--shadow","1024",
                  "--fps","90","--rate","120","--frames",str(N),"--warmup",str(COLD),"--metrics",str(root/"frames.csv")]
            yield pair,order,case,argv,root


def report(root,plan):
    check(json.loads((root/"verified.json").read_bytes())==plan["fingerprints"],"Invalid run identity")
    records,files=[],{}
    ref=None
    for pair,order,case,argv,folder in runs(plan):
        folder=root/folder.name
        check(json.loads((folder/"run.json").read_bytes())["argv"]==argv,"Command mismatch")
        log=(folder/"stdout.log").read_text(encoding="utf8",errors="replace")
        device=next(line for line in log.splitlines() if line.startswith("device="))
        check("Vulkan errors=0 warnings=0" in log and "validation=0" in device and
              f"rendered={N} presented={N}" in log and "start extent=1920x1080x2 shadow=1024 rate=120" in log,
              "Invalid run "+folder.name)
        counters=next(line for line in log.splitlines() if line.startswith("host_interval "))
        cycles=dict((k,int(v)) for k,v in re.findall(r"(\w+)=(\d+)",counters))
        with (folder/"frames.csv").open(encoding="utf-8-sig") as f:
            rows=list(csv.DictReader(f))
        check(len(rows)==N and cycles["frames"]==N-COLD,"Frame count mismatch")
        timeline=[(tuple(r[k] for k in WORK),int(r["draws"])-(4 if case=="c" else 0)) for r in rows]
        check(all(int(r["frame"])==i and int(r["valid"]) and int(r["presented"]) and
                  int(r["actors"])==1 and not int(r["render_readback_bytes"]) for i,r in enumerate(rows)),
              "Unexpected readback or missing input")
        if ref is None:
            ref=device,timeline
        check(ref==(device,timeline),"Different workload in "+folder.name)
        rows=rows[COLD:]
        metrics={}
        for key in METRICS:
            values=sorted(float(r[key]) for r in rows)
            for q in (50,95,99,100):
                metrics[f"{key}_{q}"]=values[math.ceil(q*len(values)/100)-1]
        for key in ("process_cycles","main_cycles"):
            metrics[key]=cycles[key]/len(rows)
        for key in ("initial_resident_bytes","final_resident_bytes","page_faults"):
            metrics[key]=cycles[key]
        metrics["reserve"]=sum(float(r["frame_ms"])>.7*1000/90 for r in rows)
        metrics["late"]=sum(float(r["frame_ms"])>1000/90 for r in rows)
        records.append(dict(pair=pair,order=order,case=case,**metrics))
        files[folder.name]=dict(csv=digest(folder/"frames.csv"),log=digest(folder/"stdout.log"))
    _,cases,deltas,orders=paired(records,tuple(metrics),"abc")
    for k in ("frame_ms_95","frame_ms_99","gpu_ms_95","surface_ms_95","main_cycles","wait_ms_95"):
        print(k, "A B C BB AB BC", *[round(d[k]["median"],6) for d in (*cases.values(),deltas["bb"],deltas["ab"],deltas["bc"])])
    out=dict(samples=len(records)*(N-COLD),files=files,device=ref[0],work=ref[1],cases=cases,
             deltas=deltas,orders=orders,runs=records)
    return json.dumps(out,indent=2)


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for item in ("before","after","cases","output"):
        parser.add_argument("--"+item,type=Path,required=item=="output")
    parser.add_argument("--verify",action="store_true")
    args=parser.parse_args()
    root=args.output.resolve()
    if args.verify:
        manifest=json.loads((root/"manifest.json").read_bytes())
        check(report(root,manifest)==(root/"summary.json").read_text(encoding="utf8"),"Evidence changed")
    else:
        manifest=dict(bins={"a":str(args.before.resolve()),"b":str(args.after.resolve())},cases=str(args.cases.resolve()),output=str(root))
        manifest["fingerprints"]=fingerprints(manifest)
        measure(root,manifest,runs(manifest),lambda:fingerprints(manifest))
        (root/"summary.json").write_text(report(root,manifest),encoding="utf8")
