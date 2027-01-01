"""Gate the fixed-step writer while real Vulkan XR layers continue to retire."""
from __future__ import annotations

import argparse
import csv
import json
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

from mock_run import test_environment

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools/performance"))
import realtime


def require(ok,message):
    if not ok:
        raise ValueError(message)


def records(path):
    return [json.loads(line) for line in path.read_text(encoding="utf8").splitlines()]


def run(binary, runtime, folder, *, native):
    folder.mkdir()
    env=test_environment(runtime,folder)
    image=folder/"released.rgba"
    env.update(STUDIO_TEST_XR_ASYNC="1",STUDIO_TEST_XR_RELEASED=str(image))
    cmd=[binary]
    if not native:
        cmd += ["--headless","--xr","--program",binary.parent/"authoring/studio.ir.json",
                "--frames","26","--rate","120","--validate","--profile","--no-capture",
                "--interpolate-physics","--workers","2","--metrics",folder/"frames.csv",
                "--input-log",folder/"input.jsonl","--views",folder/"views.csv"]
    if not native:
        collision=folder/"frames.csv.steps.csv"
        rejected=subprocess.run([*cmd,"--events",collision],cwd=folder,env=env,capture_output=True,
                                timeout=20,text=True,encoding="utf8",errors="replace")
        require(rejected.returncode and "Diagnostic paths must be distinct" in rejected.stdout+rejected.stderr
                and not collision.exists(),"Aliased XR timing trace was not rejected before launch")
    step=subprocess.run(cmd,cwd=folder,env=env,capture_output=True,timeout=90,
                        text=True,encoding="utf8",errors="replace")
    text=step.stdout+"\n"+step.stderr
    (folder/"run.log").write_text(text,encoding="utf8")
    require(step.returncode==0,text[-2500:])
    device=[v for v in records(folder/"device.jsonl") if v["type"]=="frame"]
    require([v["frame"] for v in device]==list(range(1,29)), "Lost XR end frame")
    visible=[v for v in device if v["frame"] not in (9,10)]
    times=[v["predictedDisplayNs"] for v in visible]
    pixels=image.read_bytes()
    size=160*96*4
    require(len(pixels)==52*size,"Unexpected number of XR layers")
    pairs=[pixels[i:i+2*size] for i in range(0,len(pixels),size*2)]
    require(all(p[:size]!=p[size:] for p in pairs),"Eyes became identical")
    require(all(a!=b for a,b in zip(pairs,pairs[1:])), "Tracking stalled with a held simulation receipt")
    if native:
        parsed=[tuple(map(int,v)) for v in re.findall(
            r"xr_live poll=(\d+) frame=(\d+) prediction=(\d+) tick=(\d+) sequence=(\d+) revision=(\d+) lag=(\d+)",text)]
        require(len(parsed)==26 and "xr_async frames=26 stalls=12 empty=2" in text,text[-1200:])
        require([r[2] for r in parsed]==times,"The test consumed different XR predictions")
        require(all(r[0]==visible[i]["frame"] and r[1]==i for i,r in enumerate(parsed)),
                "A non-visible poll advanced the display clock")
        require(all(r[3]==0 for r in parsed if r[0]<=7) and
                all(r[3]==3 for r in parsed if 8<=r[0]<=16) and parsed[-1][3]>3,"Stall or recovery missing")
        require(parsed[5][5]!=parsed[6][5],"Reference-space change was not observed at its effective time")
        pending=[tuple(map(int,v)) for v in re.findall(
            r"xr_pending poll=(\d+) prediction=(\d+) left=(\d+) right=(\d+) timeline=(\d+)",text)]
        require([p[:4] for p in pending]==[(i,device[i-1]["predictedDisplayNs"],i,i) for i in (5,12,23)]
                and 0<pending[0][4]<pending[1][4]<pending[2][4], "Lost input or submission under GPU pressure")
        print(next(line for line in text.splitlines() if line.startswith("xr_async ")))
        return
    validate_player(folder,times,text)


def validate_player(folder,times,text):
    require("simulation_clock=realtime display_clock=xr" in text and
            "Vulkan errors=0 warnings=0" in text and "dropped_events=0" in text,text[-1500:])
    with (folder/"frames.csv").open(encoding="utf-8-sig",newline="") as stream:
        rows=list(csv.DictReader(stream))
    stats=realtime.complete(rows,realtime.read_steps(folder/"frames.csv.steps.csv"))
    require(stats["writer"]["published"]>=int(rows[-1]["tick"]),"XR writer trace is incomplete")
    delivered=stats["writer"]["schedule"]["counts"]
    require(delivered["steps"] and delivered["displayedInputs"],"Missing XR input-to-draw evidence")
    future=sum(int(r["rt_result"])==3 for r in rows)
    require(not future, f"Stable XR prediction discarded {future} premature solver receipts")
    trace=records(folder/"input.jsonl")
    polls=[r for r in trace if r["kind"]=="controller"]
    selected=[r for r in trace if r["kind"]=="input"]
    solved=[r for r in trace if r["kind"]=="fixed_input"]
    require(len(rows)==len(selected)==26 and len(polls)==28,"Missing actual XR samples")
    require([i for i,r in enumerate(polls,1) if not r["rendered"]]==[9,10],"Unexpected XR rejection")
    require([int(r["xr"]["predictedNs"]) for r in selected]==times==
            [int(r["xr_predicted_ns"]) for r in rows],"Wrong player XR clock")
    require(all(r["tick"]==int(rows[i]["tick"]) and r["tick"]<=int((r["transport"]+1e-9)*120)
                for i,r in enumerate(selected)), "Selected a future simulation step")
    require([r["tick"] for r in solved]==list(range(1,len(solved)+1)) and
            all(r["right"]["timestamp"]<=r["transport"]+1e-9 for r in solved), "Non-causal solver trace")
    require(any(r["right"]["cancelled"] for r in polls) and any(r["right"]["tracked"] for r in polls),
            "Controller loss or recovery not exercised")
    require(stats["steps"] and not stats["inputFull"],"No solver progress or input pressure")
    (folder/"overlap.json").write_text(json.dumps(stats,indent=2)+"\n",encoding="utf8")
    print("XR player",stats["frames"],"displays,",len(solved),"inputs,",stats["fresh"],
          "fresh receipts, P95 age ms",stats["ageMs"]["p95"])


def play(args, out):
    run(args.native.resolve(),args.runtime,out/"native",native=True)
    run(args.player.resolve(),args.runtime,out/"player",native=False)


if __name__=="__main__":
    arg=argparse.ArgumentParser(description=__doc__)
    for key in ("native","player","runtime"):
        arg.add_argument("--"+key,type=Path,required=True)
    arg.add_argument("--output",type=Path)
    a=arg.parse_args()
    if a.output:
        a.output.mkdir(exist_ok=False,parents=True)
        play(a,a.output.resolve())
    else:
        with TemporaryDirectory(prefix="studio-async-xr-") as tmp:
            play(a,Path(tmp))
