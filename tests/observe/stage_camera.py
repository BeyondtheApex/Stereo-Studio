"""Reproduce detection of an enlarged decorative trim using the current Tidelight performance.

Run the changed geometry without photographs first. Locate the strongest
observed crossings, then request the same exposures from the unmodified and
changed rail. Only the second rail changes shape. All motion and collision
parameters stay intact. Supply a trusted local player and a new output directory.
"""
from __future__ import annotations

import argparse
import copy
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
OBSERVE = ROOT/"tools/observe/observe.py"


def check(ok,detail):
    if not ok:
        raise RuntimeError(detail)


def read(path):
    return json.loads(path.read_text(encoding="utf8"))


def save(path,value):
    with path.open("x",encoding="utf8") as file:
        json.dump(value,file,indent=2,ensure_ascii=False,allow_nan=False)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(command,folder,log,code=0):
    with (folder/log).open("xb") as stream:
        result=subprocess.run(command,cwd=ROOT,stdout=stream,stderr=subprocess.STDOUT,timeout=180)
    check(result.returncode==code,f"exit {result.returncode} instead of {code}, see {folder/log}")


def enlarge(program):
    # Identify the long metal strip behind the lamp by geometry and mount.
    # Its generated index can change whenever another instance is added.
    parts = [obj for obj in program["world"]["instances"]
             if obj.get("parent",{}).get("body")=="rail" and obj["center"][2]<0
             and obj["geometry"]["kind"]=="box" and obj["paint"].get("finish")=="metal"
             and obj["geometry"]["size"][0]>.3]
    check(len(parts)==1,"expected one long rear metal strip on the Tidelight rail")
    strip = parts[0]
    size = strip["geometry"]["size"]
    check(size[1]<.012 and size[2]<.01,"the baseline trim already exceeds the test dimensions")
    strip["center"][1] += .006
    size[1:] = [.012,.01]
    return strip["parent"]["id"],strip["name"]


def schedule(records,frames,body):
    """Reduce independent CSV observations to contiguous per-hand crossing ranges."""
    crossing = [r for r in records if int(r["crossings"])>0]
    check(all(r["group"]=="parts" and int(r["body"])==body and r["section"]=="hand"
              and r["name"]=="$lead" for r in crossing),"unexpected unrelated crossing")
    pins,anchors,spans = [],set(),[]
    for side in ("right","left"):
        samples = [r for r in crossing if r["hand"]==side]
        check(samples,f"raised trim never intersected the {side} hand")
        intervals = []
        for row in samples:
            f = int(row["frame"])
            if not intervals or intervals[-1]["last"]+1!=f:
                intervals.append(dict(side=side,first=f,crossings=0))
            item = intervals[-1]
            item["last"] = f
            if int(row["crossings"])>item["crossings"]:
                item.update(peak=f,crossings=int(row["crossings"]))
        spans.extend(intervals)
        strongest = max(intervals,key=lambda r:r["crossings"])
        peak = strongest["peak"]
        pins.append((side,peak))
        anchors.update((strongest["first"]-1,peak-1,peak,peak+1,strongest["last"]+1))
    return dict(pins=pins,anchors=sorted(f for f in anchors if 0<=f<frames-1),
                spans=spans,crossingFrames=len({r["frame"] for r in crossing}))


def telemetry(folder):
    return ["--stage-audit",folder/"stage.csv","--solid-audit",folder/"solids.csv",
            "--metrics",folder/"metrics.csv","--views",folder/"views.csv"]


def render(args,name,source,photos=None):
    folder = args.out/name
    folder.mkdir()
    program = copy.deepcopy(source)
    if photos is not None:
        markers = program["sequence"].setdefault("markers",[])
        markers.extend(dict(at=f/args.fps,name=f"trim-test-{f}",capture=True) for f in photos["anchors"])
        markers.sort(key=lambda m:m["at"])
    save(folder/"input.ir.json",program)
    module = program["shading"]["module"]
    check(re.fullmatch("[0-9a-f]{64}",module),"unexpected shader module identifier")
    path = Path(".studio/pipelines")/module
    shutil.copytree(args.ir.parent/path,folder/path)
    command = [args.player,"--program",folder/"input.ir.json","--headless","--size","1056x594",
               "--fps",str(args.fps),"--rate","120","--frames",str(args.frames),"--prewarm",
               "--workers","4","--no-loop",*telemetry(folder)]
    command.extend(["--no-capture"] if photos is None else ["--depth","--capture",folder])
    if args.validate:
        command.append("--validate")
    run(command,folder,"player.log")
    log = (folder/"player.log").read_text(encoding="utf8",errors="replace")
    check("Vulkan errors=0 warnings=0" in log,"player validation failed")
    return folder


def review(args,folder,body,photos,changed):
    take, = folder.glob("take-*")
    shots = [json.loads(s) for s in (take/"manifest.jsonl").read_text(encoding="utf8").splitlines()]
    check([s["frame"] for s in shots]==[*photos["anchors"],args.frames-1] and
          all(s["status"]=="written" and s["depthMeters"] and s["eyes"]==["left","right"] for s in shots),
          "unexpected photos or clock")
    command = [sys.executable,"-X","utf8","-B",OBSERVE,"--input",take,"--out",folder/"report",
               "--no-video","--view-depth","--stereo","required",*telemetry(folder)]
    for side,f in photos["pins"]:
        command.extend(["--inspect-stage","$lead",side,"hand","parts",str(body),str(f)])
    run(command,folder,"review.log")
    r = read(folder/"report/report.json")
    expected = {"stage_crossing":len(photos["spans"])} if changed else {}
    # Sparse, nonuniform shots are not a continuous motion sequence. Keep
    # temporal candidates available for review without grading motion here.
    diagnostics = {k:v for k,v in r["counts"].items() if k not in ("high_frequency","repeated")}
    check(diagnostics==expected and r["continuity"]=="submission",r["counts"])
    check(r["motion"]["views"]["depth"]["loaded"]==len(shots),"missing Z evidence")
    summary = r["motion"]["stage"]
    check(summary["frames"]==args.frames,"unexpected geometry sample count")
    pins = [e for e in r["motion"]["clips"] if e.get("pinned")]
    check(len(pins)==len(photos["pins"]) and all(
        e["detail"]=="saved" and len(e["raster"])==1+int(e["peak"]>0)+int(e["peak"]+1<args.frames) for e in pins),
        "missing neighboring stereo crops")
    if changed:
        check(photos["crossingFrames"]==summary["crossingFrames"],"crossing frame count")
        for raw in photos["spans"]:
            found = [s for s in summary["spans"] if all(s[k]==v for k,v in raw.items())]
            check(len(found)==1 and found[0]["parentSolidGapMm"]>0,"bad peak or missing clear collision proxy")
        check(summary["crossingWitnesses"]["withDepthBothEyes"]>0,"no registered witness depth")
    return dict(counts=r["counts"],stage=digest(folder/"stage.csv"),solids=digest(folder/"solids.csv"),views=digest(folder/"views.csv"),
                crossingFrames=summary["crossingFrames"],spans=summary["spans"],evidence=summary["crossingWitnesses"])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--player",type=Path,required=True)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--ir",type=Path,default=ROOT/"creation/tidelight.ir.json")
    p.add_argument("--fps",type=int,default=30,choices=(24,30,40,60,120))
    p.add_argument("--validate",action="store_true")
    args = p.parse_args()
    args.player = args.player.resolve(strict=True)
    args.ir = args.ir.resolve(strict=True)
    args.out = args.out.resolve()
    args.out.mkdir(parents=True,exist_ok=False)
    source = args.ir.read_bytes()
    base = json.loads(source)
    args.frames = math.floor(base["duration"]*args.fps+1.e-8)+1
    # Isolate the test schedule without altering cuts, motion or visibility.
    for m in base["sequence"].get("markers",[]):
        m.pop("capture",None)
    base["sequence"].pop("photoHz",None)
    base["sequence"].pop("shutter",None)
    base["on"] = [a for a in base["on"] if a["action"]!="capture"]
    base["output"].update(exr=True,preview=True,dng=False)
    raised = copy.deepcopy(base)
    body,part = enlarge(raised)
    survey = render(args,"survey",raised)
    with (survey/"stage.csv").open(encoding="utf8",newline="") as f:
        photos = schedule(list(csv.DictReader(f)),args.frames,body)
    save(args.out/"schedule.json",photos)
    original = review(args,render(args,"original",base,photos),body,photos,False)
    changed = review(args,render(args,"raised",raised,photos),body,photos,True)
    check(all(original[k]==changed[k] for k in ("views","solids")),"camera or collision state differs")
    check(changed["stage"]==digest(survey/"stage.csv"),"adding photos changed the measured geometry")
    save(args.out/"proof.json",dict(player=digest(args.player),source=hashlib.sha256(source).hexdigest(),
         fps=args.fps,frames=args.frames,body=body,part=part,original=original,raised=changed))
    print("PASS",args.out/"proof.json",photos["pins"],changed["evidence"])


if __name__=="__main__":
    main()
