"""Feed cameras and an imported scene to the standard Vulkan replay executable."""
import json
import math
import os
from pathlib import Path
import re
import subprocess

import numpy as np
import project
from output import convert
from scene_import.scene import save


def normalized(v):
    norm=np.linalg.norm(v)
    if not norm>1.e-7:
        raise ValueError("Camera axes must be independent")
    return v/norm


def parameters(path, cfg, pose, sun):
    w,h=cfg["width"],cfg["height"]
    tan=math.tan(math.radians(pose["fov"])*.5)
    vectors=[]
    prev=None
    def radical(n,b):
        factor,value=1,0
        while n:
            factor/=b
            value+=factor*(n%b)
            n//=b
        return value-.5
    for frame in range(cfg["frames"]):
        t=max(0.,(frame-cfg["warmup"])/max(1,cfg["frames"]-cfg["warmup"]-1))
        def get(k):
            a=np.array(pose[k],float)
            return a if "end" not in pose else (1-t)*a+t*np.array(pose["end"][k],float)
        p=get("p")
        d=normalized(get("target")-p)
        r=normalized(np.cross(d,[0,1,0]))
        up=np.cross(r,d)
        jitter=[radical(frame%cfg["phases"]+1,b) for b in (2,3)] if cfg["jitter"] else [0.,0.]
        curr=(p,r,up,d,jitter)
        if prev is None:
            prev=curr
        fixed=int(np.array_equal(p,prev[0]) and np.array_equal(d,prev[3]))
        vectors.extend([w,h,1/w,1/h, .05,500,tan*w/h,tan,*jitter,*prev[4],
                        frame,len(cfg["views"]),cfg["flags"],cfg["exposure"],
                        *sun,cfg["radius"],cfg["lightScale"],cfg["bounces"],cfg["rays"]])
        for eye in cfg["views"]:
            for center,right,vertical,forward,_ in (curr,prev):
                vectors.extend([*(center+right*eye["offset"]),fixed,*right,0,*vertical,0,*forward,0])
        prev=curr
    data=np.array(vectors,dtype="<f4")
    if not np.isfinite(data).all() or data.size!=cfg["frames"]*(24+32*len(cfg["views"])):
        raise ValueError("Invalid camera or frame layout")
    data.tofile(path)


def play(root, source, plan, tag, pose, *, frames=48, warmup=0, captures=None,
         validate=True, steps=False, output=None, exposure=4.8, decode=True):
    if not all(re.fullmatch(r"[a-zA-Z0-9_-]+",key) for key in (tag,plan)):
        raise ValueError("Invalid plan or tag")
    prefix=root/"package"/plan
    settings=json.loads(prefix.with_suffix(".settings.json").read_bytes())
    ir=prefix.with_suffix(".ir.json")
    if (project.digest(ir)!=settings["sha256"] or project.scene_digest(root)!=settings["sceneDigests"]
            or project.program_digest()!=settings["programSha256"]):
        raise ValueError("Stale scene or plan")
    if settings.get("paintSha256") and settings["paintSha256"]!=project.paint_digest(settings["period"]=="night"):
        raise ValueError("Changes to the paint shaders require a fresh plan")
    exe=source/"build/bin/bistro.exe"
    out=output or root/"runs"/tag
    out.mkdir(parents=True,exist_ok=True)
    field=settings["entry"]=="field"
    total=frames+warmup
    capture=[total-1] if captures is None else [warmup+i for i in captures]
    if frames<1 or warmup<0 or not 0<exposure<=64 or not all(warmup<=i<total for i in capture):
        raise ValueError("Invalid frame or capture range")
    cfg=dict(plan=str(ir),assets=str(root/"scene"),source=str(root.parent/"maps"),output=str(out),
             width=settings["width"],height=settings["height"],vr=settings["vr"],fsr=False,
             parameters=str(out/"parameters.bin"),firstFrame=field,camera=tag,capture=capture,frames=total,
             warmup=warmup,phases=8,jitter=True,flags=settings["full"],exposure=exposure,radius=.009,
             lightScale=2.85,bounces=1,rays=1,validate=validate,steps=steps,memory=False,
             fps=settings["lens"]["fps"],views=settings["views"],planSha256=settings["sha256"],
             disabled=[],debug=settings["debug"],playerSha256=project.digest(exe),
             programSha256=settings["programSha256"],sceneDigests=settings["sceneDigests"])
    sun=json.loads((root/"scene/lighting.json").read_bytes())["sun"]
    parameters(out/"parameters.bin",cfg,pose,sun)
    cfg.update(parametersSha256=project.digest(out/"parameters.bin"))
    save(out/"input.json",cfg)
    save(out/"pose.json",pose)
    env=os.environ.copy()
    if validate:
        env["VK_LAYER_VALIDATE_SYNC"]="1"
    with (out/"player.log").open("w") as log:
        proc=subprocess.run([exe,out/"input.json"],cwd=out,stdout=log,stderr=subprocess.STDOUT,
                            env=env,timeout=max(180,total*2))
    if proc.returncode:
        for line in (out/"player.log").read_text(errors="replace").splitlines()[-10:]:
            print(line[:210])
        raise RuntimeError(f"Player exited {proc.returncode}. Inspect {out/'player.log'}")
    run=json.loads((out/"run.json").read_bytes())
    if run["errors"] or run["warnings"] or run["gpu"]["submissions"]!=total:
        raise RuntimeError(f"Replay validation failed. Inspect {out/'player.log'}")
    save(out/"plan.settings.json",settings)
    if not field and decode:
        for frame in capture:
            convert(out,cfg,frame)
    print(tag,cfg["width"],cfg["height"],total,"frames, validation",validate,flush=True)
    return out
