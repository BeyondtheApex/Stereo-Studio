"""Compare authored and disabled Filigree photography with a trusted local player.

Run this against a compiled creation/filigree.ts. Tests launch in private working
directories so automatic takes and the absence of writes are both observable.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT=Path(__file__).resolve().parents[2]
CONFLICTS=(("--capture","never"),("--photo-hz","25"),("--photo-every","2"),
           ("--photo-warmup","0"),("--depth",),("--disk-mib-s","0"))


def require(ok,detail):
    if not ok:
        raise RuntimeError(detail)


def check_options(player,out):
    folder=out/"parse"
    folder.mkdir()
    logs=[]
    for args in CONFLICTS:
        for options in (("--no-capture",*args),(*args,"--no-capture")):
            result=subprocess.run([player,"--headless","--frames","1",*options],cwd=folder,
                                  stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=30)
            text=result.stdout.decode("utf8",errors="replace")
            logs.append([options,result.returncode,text])
            require(result.returncode and f"--no-capture conflicts with {args[0]}" in text,logs[-1])
    require(not any(folder.iterdir()),"invalid arguments unexpectedly created output")
    (out/"conflicts.json").write_text(json.dumps(logs,indent=2),encoding="utf8")
    return len(logs)


def make_grab_program(ir,out):
    data=json.loads(ir.read_text(encoding="utf8"))
    module=data["shading"]["module"]
    require(re.fullmatch("[a-f0-9]{64}",module),"unrecognized shader module hash")
    sub=Path(".studio/pipelines")/module
    shutil.copytree(ir.parent/sub,out/sub)
    for marker in data["sequence"]["markers"]:
        marker.pop("capture",None)
    data["on"]=[dict(event="grab",action="capture",value=1)]
    target=out/"grab.ir.json"
    target.write_text(json.dumps(data,allow_nan=False),encoding="utf8")
    return target


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rows(path):
    with path.open(encoding="utf8",newline="") as f:
        return list(csv.DictReader(f))


def render(args,ir,*,grab,disabled,portable=False):
    name=("portable" if portable else "grab" if grab else "plates")+("-off" if disabled else "-on")
    folder=args.out/name
    folder.mkdir()
    count=8 if grab else 70
    env=os.environ.copy()
    if portable:
        command=[args.portable]
        for key in ("FRAME_WORK","NODE_PATH","VULKAN_SDK","VK_ADD_LAYER_PATH"):
            env.pop(key,None)
        if os.name=="nt":
            system=Path(os.environ["SystemRoot"])
            env["PATH"]=os.pathsep.join(map(str,(system/"System32",system)))
    else:
        command=[args.player,"--program",ir,"--avatar",ROOT/"assets/characters/studio.glb"]
    command+=["--headless","--time","0.8" if grab else "1.4","--frames",str(count),"--fps","60",
             "--rate","120","--shadow","1024","--size","320x180","--metrics","metrics.csv",
             "--views","views.csv","--events","events.jsonl","--sequence","display","--every","3",
             "--shot","portrait.png"]
    if not grab:
        command.append("--exact")
    if disabled:
        command.append("--no-capture")
    if args.validate and not portable:
        command.append("--validate")
    with (folder/"run.log").open("xb") as f:
        result=subprocess.run(command,cwd=folder,env=env,stdout=f,stderr=subprocess.STDOUT,timeout=90)
    log=(folder/"run.log").read_text(encoding="utf8",errors="replace")
    require(result.returncode==0 and "Vulkan errors=0 warnings=0" in log,folder/"run.log")
    metrics=rows(folder/"metrics.csv")
    views=rows(folder/"views.csv")
    shots=0 if disabled else 1 if grab else 5
    integrated=not (grab or disabled)
    require(len(views)==len(metrics)==count+40*integrated,f"{name}: hidden render count")
    require(sum(int(c["photo"]) for c in metrics)==shots,f"{name}: photo count")
    require(sum(int(c["exposure_taps"]) for c in metrics)==45*integrated,f"{name}: shutter taps")
    for m,v in zip(metrics,views,strict=True):
        require(all(m[k]==v[k] for k in ("frame","presentation","presented","version","tick")),
                f"{name}: view clock mismatch")
        camera=m["exposure_taps"]!="0" if integrated else m["photo"]!="0"
        require(int(m["filter_draws"])==3+int(camera),f"{name}: camera filter at frame {m['frame']}")
    if disabled:
        require(not (folder/"captures").exists(),f"{name}: unexpected default take")
        require(not any(label in log for label in ("photos submitted=","take=","shutter_photos=")),
                f"{name}: camera unexpectedly opened")
        require(all(m["exposure_writes"]=="0" for m in metrics),f"{name}: scheduled exposure")
    else:
        manifest,=(folder/"captures").glob("take-*/manifest.jsonl")
        photos=[json.loads(line) for line in manifest.read_text(encoding="utf8").splitlines()]
        require(len(photos)==shots and all(p["status"]=="written" and p["eyes"]==["left","right"]
                and len(p["files"])==5 and ("shutter" in p)==integrated
                for p in photos),f"{name}: malformed photo output")
    displayed=[v for v in views if v["presented"]=="1"]
    require([int(v["presentation"]) for v in displayed]==list(range(count)),f"{name}: display grid")
    events=[json.loads(line) for line in (folder/"events.jsonl").read_text(encoding="utf8").splitlines()]
    for e in events:
        e.pop("frame")  # Hidden renders change raw frame numbers.
    require(sum(e["type"]=="grab" for e in events)==1,f"{name}: missing grab")
    if not grab:
        require(sum(e["type"]=="marker" for e in events)==7,f"{name}: missing editorial marker")
    files={f"display/f{i:06d}{suffix}.png" for i in range(0,count,3) for suffix in ("","-right")}
    files.update(("portrait.png","portrait-right.png"))
    hashes={f:digest(folder/f) for f in sorted(files)}
    total=sum(int(r["render_readback_bytes"]) for r in metrics)
    preview_bytes=len(set(range(0,count,3))|{count-1})*320*180*8
    require(total==preview_bytes+shots*320*180*16,f"{name}: unexpected readback costs {total}")
    return displayed,events,hashes,dict(renders=len(views),photos=shots,pngs=len(hashes),readback=total)


def compare(args,ir,grab):
    on=render(args,ir,grab=grab,disabled=False)
    off=render(args,ir,grab=grab,disabled=True)
    require(on[1]==off[1],"photo suppression changed semantic event data")
    require(on[2]==off[2],"photo suppression changed displayed pixels")
    for a,b in zip(on[0],off[0],strict=True):
        for key in a.keys()-{"frame","version"}:
            if a[key]!=b[key]:
                # Exact grids multiply the step. Display-only transport adds its duration.
                require(key in ("time_s","animation_s","input_s","display_s","simulation_s")
                        and abs(float(a[key])-float(b[key]))<1.e-9,
                        f"presentation {a['presentation']}: {key} changed")
    report=dict(authored=on[-1],preview=off[-1],events=len(on[1]),matchedDisplays=len(on[0]))
    if args.portable and not grab:
        relocated=render(args,ir,grab=False,disabled=True,portable=True)
        require(relocated==off,"packaged --no-capture output differs from the source run")
        report["portable"]=relocated[-1]
    return report


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--player",type=Path,required=True)
    cli.add_argument("--out",type=Path,required=True)
    cli.add_argument("--ir",type=Path,default=ROOT/"creation/filigree.ir.json")
    cli.add_argument("--portable",type=Path,help="trusted matching player with Filigree bundled")
    cli.add_argument("--validate",action="store_true")
    cli.add_argument("--parse-only",action="store_true")
    args=cli.parse_args()
    args.player=args.player.resolve(strict=True)
    args.out=args.out.resolve()
    args.out.mkdir(parents=True,exist_ok=False)
    summary=dict(player=digest(args.player),rejected=check_options(args.player,args.out))
    if not args.parse_only:
        args.ir=args.ir.resolve(strict=True)
        summary["ir"]=digest(args.ir)
        if args.portable:
            args.portable=args.portable.resolve(strict=True)
            require(digest(args.portable)==summary["player"],"expected the same player in the supplied package")
        summary["markers"]=compare(args,args.ir,False)
        summary["grab"]=compare(args,make_grab_program(args.ir,args.out),True)
    text=json.dumps(summary,indent=2)
    (args.out/"proof.json").write_text(text+"\n",encoding="utf8")
    print(text)


if __name__=="__main__":
    main()
