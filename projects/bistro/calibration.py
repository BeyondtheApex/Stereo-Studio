"""Check the signed jitter contract on the actual binary provider."""
import json
import os
import subprocess
from pathlib import Path
import sys

import numpy as np
from bake import bake

def render(root,tag,sign,frames=54):
    out=root/"runs"/tag
    out.mkdir(parents=True,exist_ok=True)
    captures=list(range(frames-18,frames))
    config=dict(plan=str(root/"package"/"probe.ir.json"),output=str(out),camera="street",
                parameters=str(out/"parameters.bin"),width=1280,height=720,fsr=True,vr=False,
                frames=frames,warmup=0,capture=captures,phases=18,jitter=True,
                flags=0,exposure=1.,radius=0.,lightScale=0.,bounces=1,rays=1,
                validate=True,steps=True,memory=True,fps=60)
    file=out/"input.json"
    file.write_text(json.dumps(config,indent=2)+"\n")
    subprocess.run(["node",Path(__file__).with_name("camera.ts"),file,config["parameters"]],check=True)
    data=np.fromfile(config["parameters"],np.float32).reshape(-1,56)
    data[:,8:10]*=sign
    data.tofile(config["parameters"])
    env=os.environ.copy()
    if (root/"vk/Bin").exists():
        env["VK_LAYER_PATH"]=str(root/"vk/Bin")
    env["VK_LAYER_VALIDATE_SYNC"]="1"
    with (out/"player.log").open("w") as log:
        subprocess.run([root/"build/bin/bistro.exe",file],stdout=log,stderr=subprocess.STDOUT,check=True,env=env,cwd=out)
    if "FSR active 4.1.2 " not in (out/"player.log").read_text():
        raise ValueError("Unexpected provider")
    report=json.loads((out/"run.json").read_bytes())
    if report["external"]["submitted"]!=frames or report["errors"] or report["warnings"]:
        raise ValueError("Incomplete frame sequence")
    # Exclude the outer 20 pixels to ignore sampler boundary conditions.
    y,x=(np.mgrid[20:1060,20:1900].astype(np.float32)+.5)/1.5
    target=np.stack((x/1280.,y/720.,.5+.32*np.sin(1.55*x+.63*y)),axis=-1)
    mean=np.zeros_like(target)
    square=np.zeros_like(target)
    error=np.zeros(3)
    for i in captures:
        src=out/f"{i}-image.bin"
        result=np.fromfile(src,np.float16).reshape(1080,1920,4)[20:-20,20:-20,:3].astype(np.float32)
        if not np.isfinite(result).all():
            raise ValueError("Nonfinite pixel")
        error+=np.abs(result-target).mean(axis=(0,1),dtype=np.float64)
        mean+=result
        square+=result**2
        if i!=captures[-1]:
            src.unlink()
    n=len(captures)
    std=np.sqrt(np.maximum(0,square/n-(mean/n)**2))
    return dict(sampleSign=-sign,mae=(error/n).tolist(),sigma=std.mean((0,1),dtype=np.float64).tolist())

def verify(root):
    bake(root,1280,720,fsr=True,name="probe",entry="probe")
    result=[render(root,"jitter-production",1),render(root,"jitter-inverted",-1)]
    (root/"runs/jitter.json").write_text(json.dumps(result,indent=2)+"\n")
    print(result,flush=True)
    if result[0]["mae"][2]>.05 or result[0]["sigma"][2]>=result[1]["sigma"][2]*.5:
        raise AssertionError("Incorrect FSR jitter or unstable fine detail")
    return result

if __name__=="__main__":
    verify(Path(sys.argv[1]).resolve())
