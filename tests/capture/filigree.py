"""Render and compare the Filigree plate series with a trusted local player.

Use new output directories. This script never modifies the compiled program,
the packaged player or the authored TypeScript. All controls are independent
copies of the same IR, shader modules and performance.
"""
from __future__ import annotations

import argparse
import copy
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from types import SimpleNamespace

import numpy as np
import tifffile

import exposure_check
import photometry
import verify
from verify import check

ROOT=Path(__file__).resolve().parents[2]
TAPS=[(0,0,112)]+[(s*x,s*y,w) for s in (-1,1) for x,y,w in ((1,0,4),(0,1,2),(2,0,1),(4,0,1))]
TIMES=(1.50,1.80,2.05,2.25,2.55)


def save(path,data):
    with path.open("x",encoding="utf8") as f:
        json.dump(data,f,indent=2,ensure_ascii=False,allow_nan=False)


def hashes(folder):
    return {p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(folder.glob("*.png"))}


def stage(path,out):
    data=json.loads(path.read_text(encoding="utf8"))
    module=data["shading"]["module"]
    check(re.fullmatch("[0-9a-f]{64}",module),"expected compiled shader module")
    subdir=Path(".studio/pipelines")/module
    if not (out/subdir).exists():
        shutil.copytree(path.parent/subdir,out/subdir)
    return data


def without_lens(ir):
    data=copy.deepcopy(ir)
    lens,=[n for n in data["nodes"] if n["id"]=="lens" and n["kernel"]=="glass"]
    output,=[n for n in data["nodes"] if n["op"]=="capture"]
    check(output["inputs"]==["lens"] and len(lens["inputs"])==1,"unexpected glass topology")
    output["inputs"]=lens["inputs"]
    data["nodes"].remove(lens)
    return data


def instant(ir):
    data=copy.deepcopy(ir)
    del data["sequence"]["shutter"]
    return data


def controls(ir,rows):
    for sign in (-1,1):
        data=copy.deepcopy(ir)
        data["output"]["exposureEV"]+=sign
        yield ("plus1" if sign>0 else "minus1"),data
    data=copy.deepcopy(ir)
    data["output"]["readNoise"]=0
    data["sequence"]["sensor"]["shotNoise"]=False
    yield "clean",data
    data=instant(ir)
    times=sorted({t["seconds"] for row in rows for t in row["shutter"]["taps"]}|set(TIMES))
    # Remove duplicate binary64 representations of the same scheduled instant.
    unique=[v for i,v in enumerate(times) if not i or v-times[i-1]>1.e-9]
    check(len(unique)==45,"unexpected shutter tap schedule")
    data["sequence"]["markers"]=[dict(at=t,capture=True,name=f"tap-{i}") for i,t in enumerate(unique)]
    data["output"].update(preview=False,dng=False)
    yield "taps",data


def render(args,name,data,*,sequence=False,hz=60,portable=False):
    folder=args.out/name
    folder.mkdir()
    env=os.environ.copy()
    if portable:
        # A launch directory with no engine tree or implicit Node/Vulkan SDK.
        exe=args.portable.resolve(strict=True)
        cmd=[exe]
        cwd=folder
        for k in ("FRAME_WORK","VULKAN_SDK","VK_ADD_LAYER_PATH","NODE_PATH"):
            env.pop(k,None)
        if os.name=="nt":
            system=Path(os.environ["SystemRoot"])
            env["PATH"]=os.pathsep.join(map(str,(system/"System32",system)))
    else:
        program=args.out/(name+".ir.json")
        save(program,data)
        cmd=[args.player.resolve(strict=True),"--program",program]
        cwd=ROOT
    count=round(1.15*hz)+1+int(name=="taps")
    cmd.extend(["--headless","--exact","--size",args.size,"--shadow","2048","--fps",str(hz),
                "--rate","120","--time","1.4","--frames",str(count),"--capture",folder,
                "--metrics",folder/"timing.csv","--views",folder/"views.csv","--depth"])
    if sequence:
        cmd+=["--sequence",folder/"display","--every","3"]
    if args.validate and not portable:
        cmd+=["--validate"]
    with (folder/"run.log").open("xb") as log:
        result=subprocess.run(cmd,cwd=cwd,env=env,stdout=log,stderr=subprocess.STDOUT,timeout=180)
    check(result.returncode==0,f"player exited {result.returncode}, see {folder/'run.log'}")
    log=(folder/"run.log").read_text(encoding="utf8",errors="replace")
    check("Vulkan errors=0 warnings=0" in log,"validation failed")
    take,=folder.glob("take-*")
    rows=photometry.read_take(take)
    if name!="taps":
        check(len(rows)==5 and all(abs(r["timeSeconds"]-t)<1e-8 for r,t in zip(rows,TIMES)),"wrong plate anchors")
        check(all(r["eyes"]==["left","right"] and r["depthMeters"] and len(r["files"])==5 for r in rows),
              "expected EXR+Z, DNG and PNG for both eyes")
    with (folder/"timing.csv").open(encoding="utf8",newline="") as f:
        clocks=list(csv.DictReader(f))
    if name=="plates":
        check(len(clocks)==110,"wrong integrated schedule")
        check(all(int(c["filter_draws"])==3+int(c["exposure_taps"]) for c in clocks),
              "camera-only pass must run only for the 45 contributing samples")
    print(name,"rendered",len(clocks),"written",len(rows),flush=True)
    return take


def same_pixels(base,other):
    # Increasing presentation FPS changes engine frame numbers and the
    # metadata carrying them. Compare physical pixels and clocks explicitly.
    first,second=map(photometry.read_take,(base,other))
    check(len(first)==len(second),"different number of plates")
    for a,b in zip(first,second):
        check(a["timing"]["physicsTick"]==b["timing"]["physicsTick"],"changing display rate shifted simulation")
        check(a["shutter"]["exposureIndex"]==b["shutter"]["exposureIndex"],"exposure identity changed")
        for key in ("seconds","tick","animationSeconds","weight"):
            np.testing.assert_allclose([s[key] for s in a["shutter"]["taps"]],
                                       [s[key] for s in b["shutter"]["taps"]],rtol=0,atol=1.e-8)
        x,y=photometry.planes(base,a),photometry.planes(other,b)
        for i,eye in enumerate(a["eyes"]):
            for channel in "RGBAZ":
                np.testing.assert_array_equal(x.parts[i].channels[channel].pixels.view(np.uint8),
                                              y.parts[i].channels[channel].pixels.view(np.uint8))
            for ext,read in ((".dng",tifffile.imread),(".png",verify.read_png)):
                np.testing.assert_array_equal(read(base/a["path"]/(eye+ext)),read(other/b["path"]/(eye+ext)))


def midpoints(args):
    pattern=args.pattern.resolve(strict=True)
    folder=args.out/"midpoints"
    command=[args.player.resolve(strict=True),"--program",pattern,"--headless","--exact",
             "--size","1088x64","--fps","60","--frames","1","--capture",folder]
    if args.validate:
        command.append("--validate")
    log=args.out/"midpoints.log"
    with log.open("xb") as stream:
        subprocess.run(command,cwd=ROOT,stdout=stream,stderr=subprocess.STDOUT,timeout=120,check=True)
    check("Vulkan errors=0 warnings=0" in log.read_text(encoding="utf8",errors="replace"),"wedge validation")
    take,=folder.glob("take-*")
    row,=photometry.read_take(take)
    check(row["eyes"]==["left","right"] and (row["width"],row["height"])==(1088,64),"wrong test layout")
    master=photometry.planes(take,row)
    count=0
    for eye,part in enumerate(master.parts):
        i=(np.arange(1088)+eye)%1025
        average=(i+np.r_[i[1:],i[-1]])*.5
        for name,values in zip("RGB",(average/2**24,-average/2**24,1+average/1024)):
            actual=part.channels[name].pixels
            expected=np.broadcast_to(values.astype(np.float16),actual.shape)
            # Keep the sign of the underflow to negative zero in this test.
            np.testing.assert_array_equal(actual.view(np.uint16),expected.view(np.uint16))
            count+=actual.size
    return count


def main(args):
    args.out=args.out.resolve()
    args.out.mkdir(parents=True)
    ir=stage(args.ir.resolve(strict=True),args.out)
    plate=render(args,"plates",ir,sequence=True)
    rows=verify.validate_take(plate)
    display=hashes(args.out/"plates/display")
    check(len(display)==48,"expected 24 displayed pairs")
    clear=render(args,"clear",without_lens(ir),sequence=True)
    check(display==hashes(args.out/"clear/display"),"the camera changed the displayed frames")
    proof={"displayFiles":len(display)}
    if args.pattern:
        proof["midpointPatternValues"]=midpoints(args)
    def inspect(name,take,ref,taps):
        w,h=rows[0]["width"],rows[0]["height"]
        region=[round(x*w/960) if i%2==0 else round(x*h/540) for i,x in enumerate((370,343,190,71))]
        settings=SimpleNamespace(take=take,control=ref,tap=taps,region=region,percentile=99.9,half_limit=None)
        info=photometry.run(settings)
        save(args.out/(name+"-photometry.json"),info)
        proof[name]={k:v for k,v in info.items() if k!="views"}
        return info
    check(inspect("integrated",plate,clear,TAPS)["changed"]>0,"lens had no effect")
    short=render(args,"short",instant(ir))
    clean=render(args,"short-clear",instant(without_lens(ir)))
    result=inspect("short",short,clean,TAPS)
    check(result["maxHalfUlp"]==0,"different from nearest half in the instantaneous round-even test")
    if args.native:
        native=stage(args.native.resolve(strict=True),args.out)
        check({k:v for k,v in native.items() if k!="shading"}=={k:v for k,v in ir.items() if k!="shading"},
              "the native optical control must use identical tracks, scene, shutter and camera")
        native_take=render(args,"native",instant(native))
        check(inspect("native",native_take,clean,TAPS)["maxHalfUlp"]<=1,"unexpected native attachment error")
    for name,data in controls(ir,rows):
        take=render(args,name,data)
        if name=="taps":
            inputs=SimpleNamespace(take=plate,frame=None,index=None,all=True,reference_take=take,anchor=None,max_half_ulp=1)
            proof["exposures"]=exposure_check.run(inputs)
            check(proof["exposures"]["matched"],"integrated camera output differs from replayed shutter samples")
        else:
            details=inspect(name,take,plate,None)
            check(not details["changed"],"photographic development changed scene-linear data")
            if name=="clean":
                verify.validate_take(take)
    same_pixels(plate,render(args,"120Hz",ir,hz=120))
    proof["displayRateInvariant"]=True
    if args.portable:
        portable=render(args,"relocated",None,sequence=True,portable=True)
        verify.compare_takes(portable,plate)
        check(hashes(args.out/"relocated/display")==display,"relocated display differs")
        proof["relocatedIdentical"]=True
    save(args.out/"proof.json",proof)
    print("PASS",args.out/"proof.json")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player",type=Path,required=True)
    parser.add_argument("--ir",type=Path,default=ROOT/"creation/filigree.ir.json")
    parser.add_argument("--native",type=Path,help="Control compiled from tests/capture/Optics.ts")
    parser.add_argument("--pattern",type=Path,help="Signed half-step wedge compiled from tests/capture/OpticsPattern.ts")
    parser.add_argument("--portable",type=Path,help="Trusted relocated studio.exe with Filigree as its default project")
    parser.add_argument("--size",default="480x270")
    parser.add_argument("--out",type=Path,required=True)
    parser.add_argument("--validate",action="store_true")
    main(parser.parse_args())
