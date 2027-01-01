"""Use two sources to replace each hand, replay twice and compare rendered and simulated behavior."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

from shutter_replay import run,take,require,rows,differences,load_take


def render(out,engine,device,gesture,variant):
    folder=out/variant
    folder.mkdir()
    choice=folder/"choice.txt"
    choice.write_text(variant,encoding="utf8")
    ir=folder/"work.ir.json"
    cmd=["node","authoring/build.mjs","tests/xr/performance.ts","--asset",f"device={device}",
         "--asset",f"gesture={gesture}","--asset",f"variant={choice}","--out",ir]
    run(cmd,folder/"compile.log")
    data=take(engine,ir,folder/"first",start=0)
    original=ir.read_bytes()
    run(cmd,folder/"recompile.log")
    require(ir.read_bytes()==original,f"{variant}: IR changed on recompile")
    repeat=take(engine,ir,folder/"second",start=0)
    return compare(folder,data,repeat)


def compare(folder,data,repeat):
    variant=folder.name
    for key in ("images","photos","input"):
        require(data[key]==repeat[key],f"{variant}: {key} unstable on replay")
    for name in ("probes.csv","events.jsonl"):
        require((folder/"first"/name).read_bytes()==(folder/"second"/name).read_bytes(),
                f"{variant}: {name} changed on replay")
    events=rows(folder/"first"/"events.jsonl")
    data["markers"]=[e for e in events if e["type"]=="marker"]
    data["interaction"]=[(e["tick"],e["type"],e["value"],e.get("cancelled",False)) for e in events
                         if e["type"] in ("grab","release")]
    data["fixed"]=[(s["tick"],s["right"]) for s in data["input"] if s["kind"]=="fixed_input"]
    data["left"]=[s["left"] for s in data["input"] if "left" in s]
    data["body"]=[[r[k] for k in ("tick","hand_x","hand_y","hand_z","prop_x","prop_y","prop_z","grabbed")]
                  for r in data["metrics"]]
    data["camera"]=[(p["frame"],p["timeSeconds"],p["shutter"]) for p in data["manifest"]]
    scene=json.loads((folder/"work.ir.json").read_bytes())
    for key in ("left","ownership","replay","sampling"):
        scene["sequence"].pop(key,None)
    data["base"]=scene
    data["digests"]={"ir":hashlib.sha256((folder/"work.ir.json").read_bytes()).hexdigest()}
    for key in ("images","photos"):
        data["digests"][key]=hashlib.sha256("".join(data[key]).encode("ascii")).hexdigest()
    for file in ("input.jsonl","events.jsonl","probes.csv"):
        data["digests"][file]=hashlib.sha256((folder/"first"/file).read_bytes()).hexdigest()
    moving={track["target"] for track in scene["tracks"]
            if track["keys"][0]["value"]!=track["keys"][-1]["value"]}
    require({"camera.pivot","camera.yaw","camera.distance","camera.fov"}<=moving,
            f"{variant}: camera motion missing")
    require(len(data["left"])==len(data["body"])==40 and [k for k,_ in data["fixed"]]==list(range(1,33)),
            f"{variant}: sparse or incomplete sampling")
    require([(m["name"],m["transport"],m["tick"]) for m in data["markers"]]==
            [("first",.08,9),("second",.195,23)],f"{variant}: cues moved")
    return data


def changed(a,b):
    require(len(a)==len(b),"unaligned samples")
    return sum(x!=y for x,y in zip(a,b))


def invalid_stamps(engine,out):
    obj=json.loads((out/"device"/"work.ir.json").read_bytes())
    for i,value in enumerate((-1,3601,False,None,"x")):
        obj["sequence"]["replay"][1]["recordedAt"]=value
        path=out/f"bad{i}.ir.json"
        path.write_text(json.dumps(obj),encoding="utf8")
        command=[engine,"--headless","--frames","1","--size","160x96","--program",path]
        r=subprocess.run(command,cwd=out,capture_output=True,timeout=30)
        require(r.returncode!=0 and b"Invalid number in sequence" in r.stdout+r.stderr,
                f"recordedAt={value!r} reached playback or produced an unrelated error")


def main():
    p=argparse.ArgumentParser(description=__doc__)
    out_arg=p.add_mutually_exclusive_group(required=True)
    out_arg.add_argument("--out",type=Path,help="New directory with captured performances")
    out_arg.add_argument("--verify",type=Path,help="Check existing runs without executing the player or writing")
    for name in ("engine","device","gesture"):
        p.add_argument("--"+name,type=Path)
    p.add_argument("--decode",action="store_true")
    args=p.parse_args()
    names=("device","left","right","split")
    if args.verify:
        out=args.verify.resolve(strict=True)
        cases={k:compare(out/k,load_take(out/k/"first"),load_take(out/k/"second")) for k in names}
    else:
        if not (args.engine and args.device and args.gesture):
            p.error("New runs need --engine, --device and --gesture")
        out=args.out.resolve()
        out.mkdir(parents=True,exist_ok=False)
        cases={k:render(out,args.engine.resolve(strict=True),args.device.resolve(strict=True),
                        args.gesture.resolve(strict=True),k) for k in names}
        invalid_stamps(args.engine.resolve(strict=True),out)
    device,left,right,split=(cases[k] for k in names)
    report={"cases":{},"changes":{}}
    for k,d in cases.items():
        expected=[dict(event) for event in device["markers"]]
        # The marker retains the same frame, tick and name. Only the new gap
        # beginning at 0.18333 s changes its active right-hand owner.
        if k=="split" and len(expected)==2:expected[1]["owner"]="unavailable"
        require(d["base"]==device["base"] and d["camera"]==device["camera"] and d["markers"]==expected,
                k+": camera or cues changed when switching a hand")
        report["cases"][k]={"steps":len(d["fixed"]),"samples":len(d["left"]),"sha256":d["digests"],
                             "events":[list(event) for event in d["interaction"]],"markers":d["markers"]}
    require(device["fixed"]==left["fixed"] and device["body"]==left["body"],
            "left edit corrupted right-hand simulation")
    require(device["interaction"]==left["interaction"] and len(device["interaction"])==10,
            "unexpected device grabs")
    require(changed(device["left"],left["left"])>0,"left edit did not reach animation")
    require(left["left"]==right["left"],"right edit altered left controls")
    require(left["interaction"]!=right["interaction"] and changed(left["body"],right["body"])>0,
            "right edit did not change physical behavior")
    require(not right["interaction"],"unexpected grab when right hand moved away")
    require(left["left"]==split["left"],"split clip disturbed the other hand")
    require(split["interaction"]==[(2,"grab",0,False),(10,"release",0,False),
                                    (17,"grab",0,False),(21,"release",0,False)],
            f"retimed physics steps changed {split['interaction']}")
    for a,b in zip(names,names[1:]):
        info={"changedDisplayFiles":changed(cases[a]["images"],cases[b]["images"]),
              "changedPhotoFiles":changed(cases[a]["photos"],cases[b]["photos"]),
              "changedBodySamples":changed(cases[a]["body"],cases[b]["body"]),
              "changedFixedInputs":changed(cases[a]["fixed"],cases[b]["fixed"]),
              "changedLeftInputs":changed(cases[a]["left"],cases[b]["left"])}
        if args.decode:
            info["decoded"]=differences(out,a+"/first",b+"/first")
            require(any(row["rgba"] for row in info["decoded"]),b+": rendered colors never changed")
        require(info["changedDisplayFiles"]>0 and info["changedPhotoFiles"]>0,b+": invisible edit")
        report["changes"][b]=info
    if args.verify:
        expected=json.loads((out/"report.json").read_bytes())
        require(expected["cases"]==report["cases"],"archived digests or events changed")
    else:
        (out/"report.json").write_text(json.dumps(report,indent=2),encoding="utf8")
    print(json.dumps(report["changes"]))


if __name__=="__main__":main()
