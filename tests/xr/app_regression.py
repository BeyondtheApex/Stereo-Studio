"""Run controller-object.ts twice through a private XR runtime and compare the engine traces."""
from __future__ import annotations

from argparse import Namespace
from contextlib import redirect_stdout
import csv
import io
import json
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from mock_run import arguments,run
from timing import inspect as inspect_timing
from verify_input import application_check,check,read,verify


def files(directory,program):
    return Namespace(runtime=directory/"device.jsonl",application=directory/"input.jsonl",
                     metrics=directory/"frames.csv",events=directory/"events.jsonl",
                     log=directory/"engine.log",ir=program)


def inspect(f,bound):
    counts=verify(f.runtime,f.application,24,4 if bound else 0)
    result=application_check(f,counts)
    check((result["fixedInputs"],result["grabs"],result["releases"],result["cancelledReleases"])==
          (30,5,5,4),"unexpected physical grab sequence")
    check(result["limited"]==0 and result["deviceQueries"]==4,
          "wrong number of haptic attempts")
    check((counts["stopped"],counts["stopUnfocused"])==((2,1) if bound else (0,0)),
          "unexpected loss-of-focus or teardown stop")
    timing=inspect_timing(read(f.application))
    check(timing["counts"]==dict(observations=24,rendered=24,frames=24,syncUnavailable=1),
          "missing or misattributed sync interval")
    check(all(hand["selected"]==21 for hand in timing["hands"].values()),
          "selected XR hand mismatch")
    return result


def profile(f):
    # Opt in to smoothing while a controller owns the world. Solver samples
    # must remain causal and display must stay immediate, even on tracking loss.
    trace=read(f.application)
    with f.metrics.open(encoding="utf-8-sig",newline="") as stream:
        rows=list(csv.DictReader(stream))
    previous=latched=waiting=0
    max_age=0.
    batch=[]
    for event in trace:
        if event["kind"]=="fixed_input":
            batch.append(event)
        if event["kind"]!="input":continue
        row=rows[event["frame"]]
        count=sum(v["transport"]+1.e-9<event["transport"] for v in batch)
        ages=[(v["transport"]-v["right"]["timestamp"])*1000 for v in batch]
        check(all(-1.e-6<=v<=1000./90+1.e-5 for v in ages),"non-causal or stale mock input")
        age=max([0.,*ages])
        check(abs(age-float(row["fixed_max_input_age_ms"]))<1.e-5 and
              count==int(row["fixed_previous_steps"]),"wrong live input counters")
        check(int(row["sim_display_low"])==0 and row["sim_display_high"]==row["sim_sequence"] and
              float(row["sim_blend_gpu_ms"])==0 and int(row["sim_blend_output_bytes"])==0,
              "active controller image was delayed")
        max_age=max(max_age,age)
        previous+=count
        latched+=int(row["fixed_latched_releases"])
        waiting+=int(row["fixed_release_pending"])
        batch=[]
    check(previous and latched and waiting and not batch,"did not exercise delayed input release")
    return dict(previous=previous,latched=latched,pending=waiting,maxAgeMs=max_age)


def comparable(f):
    trace=read(f.application)
    for item in trace:
        if item["kind"]=="controller":
            for side in ("left","right"):
                del item[side]["hostSync"]
        if "xr" in item:
            for field in ("hostBeginReturn","hostSubmitReturn","hostEndReturn"):
                del item["xr"][field]
    # Durations and actual wall-clock observations vary. The mock's predicted display
    # time, selected inputs, fixed physics, animation poses and body identities must agree.
    with f.metrics.open(encoding="utf-8-sig",newline="") as rows:
        metrics=[{k:v for k,v in row.items() if k not in ("display_s", "frame_start_ns") and not k.endswith("_ms")}
                 for row in csv.DictReader(rows)]
    return trace,read(f.events),metrics


def corruptions(f,out):
    # Rewrite temporary copies only. Keep the complete recording for offline replay.
    cases=[
        ("application","controller",7,"right","grip",True),
        ("application","controller",1,"right","changeNs","1"),
        ("application","controller",3,"left","revision",100),
        ("application","input",2,"left","rotation",[0,0,0,1]),
        ("application","input",1,"right","owner","unavailable"),
        ("application","fixed_input",2,None,"tick",1),
        ("application","fixed_input",1,"right","grip",False),
        ("application","fixed_input",0,"right","timestamp",.011111111),
        ("application","input",1,"xr","hostBeginReturn",0),
        ("application","input",1,"xr","hostSubmitReturn",0),
        ("application","input",1,"xr","hostEndReturn",0),
        ("application","input",1,"xr","leftSequence",0),
        ("application","input",1,"xr","rightSequence",0),
        ("application","input",1,"xr","predictedNs","0"),
        ("application","input",1,"xr","predictedNs",3022222222),
        ("events","release",1,None,"cancelled",False),
        ("events","release",0,None,"tick",5),
        ("runtime","pulse",0,None,"amplitude",.5),
    ]
    with TemporaryDirectory(dir=out) as temp:
        copy=Path(temp)/"changed.jsonl"
        for field,kind,index,side,key,value in cases:
            lines=read(getattr(f,field))
            record=[r for r in lines if r.get("kind",r.get("type"))==kind][index]
            target=record if not side else record[side]
            check(target[key]!=value,f"invalid corruption fixture {kind} {index} {key}")
            target[key]=value
            copy.write_text("".join(json.dumps(r)+"\n" for r in lines),encoding="utf-8")
            candidate=Namespace(**vars(f))
            setattr(candidate,field,copy)
            try:
                with redirect_stdout(io.StringIO()):
                    inspect(candidate,True)
            except ValueError:
                continue
            raise ValueError(f"accepted changed {kind} {index} {key}")
    return len(cases)


def main():
    parser=arguments(authoring=True)
    parser.description=__doc__
    args=parser.parse_args()
    if not args.node:
        if not args.out:
            parser.error("--program requires --out")
        compare(args)
        return
    with TemporaryDirectory(prefix="studio-xr-controller-") as tmp:
        args.program=Path(tmp)/"controller.ir.json"
        args.out=args.out or Path(tmp)/"checks"
        root=Path(__file__).resolve().parents[2]
        subprocess.run([args.node,"authoring/build.mjs","tests/xr/controller-object.ts","--out",args.program],
                       cwd=root,timeout=60,check=True)
        compare(args)


def compare(args):
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    runs=[]
    report={}
    for mode in ("bound","unbound"):
        child=out/mode
        run(args.engine,args.runtime,args.program,child,no_haptics=mode=="unbound")
        check("simulation_clock=fixed display_clock=xr" in (child/"engine.log").read_text(encoding="utf8"),
              "The haptic comparison requires deterministic simulation with XR prediction")
        data=files(child,args.program)
        report[mode]=inspect(data,mode=="bound")
        runs.append(comparable(data))
    for key,first,second in zip(("inputs","events","frames"),*runs):
        check(len(first)==len(second),f"{key} count changed when haptics changed")
        for i,(a,b) in enumerate(zip(first,second)):
            changes=sorted(k for k in set(a)|set(b) if a.get(k)!=b.get(k))
            check(a==b,f"{key} changed at row {i+1} when haptics changed: {changes}")
        report[key]=len(first)
    report["csvFields"]=len(runs[0][2][0])
    run(args.engine,args.runtime,args.program,out/"profile",profile=True,interpolate=True)
    live=files(out/"profile",args.program)
    inspect(live,True)
    report["inputClocks"]=profile(live)
    report["rejectedCorruptTraces"]=corruptions(files(out/"bound",args.program),out)
    text=json.dumps(report,indent=2)+"\n"
    (out/"comparison.json").write_text(text,encoding="utf-8")
    print(text)


if __name__=="__main__":
    main()
