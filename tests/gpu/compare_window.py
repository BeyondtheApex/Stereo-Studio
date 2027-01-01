"""Interleave window builds on one desktop, swapping only the executable."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "performance"))
from paired import check, digest, measure, paired, schedule

MODES = {"stable": 480, "recreate": 80, "resize": 80}
TIMES = ("events_ms","begin_ms","record_present_ms","frame_ms","gpu_ms")
COUNTS = ("index","width","height","draws","batches","attachment_B","upload_B")
QUANTILES = (50,95,99,100)


def fingerprints(plan):
    bins = {k:Path(v) for k,v in plan["bins"].items()}
    dlls = [{p.name:digest(p) for p in root.glob("*.dll")} for root in bins.values()]
    check(dlls[0] == dlls[1] and "SDL3.dll" in dlls[0], "Different loader or runtime dependencies")
    binary = {k:digest(p/"studio_output_window.exe") for k,p in bins.items()}
    source = bins["b"]
    files = {str(p.relative_to(source)):digest(p) for folder in ("assets","spv")
             for p in (source/folder).rglob("*") if p.is_file()}
    cases = {n:digest(Path(plan["cases"])/f"window-{n}.ir.json") for n in ("left","tripod")}
    return dict(binaries=binary,libraries=dlls[0],data=files,plans=cases)


def runs(plan):
    modes = tuple(MODES)
    for number,(pair,order) in enumerate(schedule(plan["blocks"],("aa","ab","bb","ba"))):
        for ix in range(len(modes)):
            mode = modes[(number+ix)%len(modes)]
            for side,case in enumerate(order):
                folder = Path(plan["output"])/f"{mode}-{pair}-{side}{case}"
                argv = [str(Path(plan["bins"][case])/"studio_output_window.exe"),
                        plan["bins"]["b"],plan["cases"],"--sample",mode,str(MODES[mode]),str(folder/"frames.csv")]
                yield pair,order,case,argv,folder


def inspect(folder, mode, argv):
    check(json.loads((folder/"run.json").read_bytes())["argv"] == argv, "Window command changed")
    log = (folder/"stdout.log").read_text(encoding="utf8",errors="replace")
    device, = (line for line in log.splitlines() if line.startswith("device="))
    check("validation=0" in device, "Validation changed the measured interval")
    path = folder/"frames.csv"
    with path.open(encoding="utf8",newline="") as stream:
        rows = list(csv.DictReader(stream))
    check(len(rows)==MODES[mode], f"Incomplete {mode}")
    workload = []
    for i,r in enumerate(rows):
        shape = tuple(int(r[k]) for k in COUNTS)
        extent = (413,237) if mode=="resize" and i%2==0 else (320,180)
        check(shape[:3] == (i,*extent) and shape[4]==2 and min(shape[3:])>0, f"Bad workload {i} {shape}")
        workload.append(shape)
        check(all(math.isfinite(float(r[k])) and float(r[k])>=0 for k in TIMES) and
              float(r["gpu_ms"])>0 and math.isclose(float(r["frame_ms"]), sum(float(r[k]) for k in TIMES[:3]),
                                                   rel_tol=.00002,abs_tol=.00001), "Invalid timing sample")
    out = {}
    for key in TIMES:
        times = sorted(float(r[key]) for r in rows)
        for q in QUANTILES:
            out[f"{key}_{q}"] = times[math.ceil(len(times)*q/100)-1]
    return device,hashlib.sha256(json.dumps(workload).encode()).hexdigest(),out,digest(path)


def report(folder, plan):
    check(json.loads((folder/"verified.json").read_bytes()) == plan["fingerprints"],
          "No verified fingerprints")
    groups = {m:[] for m in MODES}
    reference = {}
    files = {}
    for pair,order,case,argv,original in runs(plan):
        mode = argv[4]
        device,workload,metrics,key = inspect(folder/original.name,mode,argv)
        check(reference.setdefault(mode,(device,workload)) == (device,workload), "Changed device or work")
        groups[mode].append(dict(pair=pair,order=order,case=case,**metrics))
        files[original.name] = key
    result = dict(files=files,reference=reference,studies={})
    for mode,records in groups.items():
        _,cases,deltas,order = paired(records,tuple(metrics),("a","b"))
        result["studies"][mode] = dict(samples=len(records)*MODES[mode],cases=cases,delta=deltas,orders=order)
        for metric in ("frame_ms_50","frame_ms_95","frame_ms_99","gpu_ms_95"):
            print(mode,metric,"old/new",*[round(cases[k][metric]["median"],5) for k in ("a","b")],
                  "AA/AB/BB",*[round(deltas[k][metric]["median"],5) for k in ("aa","ab","bb")])
    return json.dumps(result,indent=2,sort_keys=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--before",type=Path)
    cli.add_argument("--after",type=Path)
    cli.add_argument("--cases",type=Path)
    cli.add_argument("--blocks",type=int,default=4)
    cli.add_argument("--output",type=Path,required=True)
    cli.add_argument("--verify",action="store_true")
    p = cli.parse_args()
    out = p.output.resolve()
    if p.verify:
        manifest = json.loads((out/"manifest.json").read_bytes())
        check(report(out,manifest)==(out/"summary.json").read_text(encoding="utf8"),"Window evidence changed")
    else:
        if not all((p.before,p.after,p.cases)):
            cli.error("Supply both bin directories and a common case directory")
        manifest = dict(bins=dict(a=str(p.before.resolve()),b=str(p.after.resolve())),
                        cases=str(p.cases.resolve()),output=str(out),blocks=p.blocks)
        manifest["fingerprints"] = fingerprints(manifest)
        measure(out,manifest,runs(manifest),lambda: fingerprints(manifest))
        (out/"summary.json").write_text(report(out,manifest),encoding="utf8")
