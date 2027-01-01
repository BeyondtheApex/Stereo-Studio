"""Replay a fixed clock and save raw receipts independently of any encoding."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from bake import digest,label,program_hash

FLAGS={"temporal":1,"clouds":2,"shadows":4,"lightning":8,"rain":16,
       "air":32,"rays":64,"reflections":128,"bloom":256,"lens":512,"lamps":1024}

def images(path,desc,numbers):
    import numpy as np
    from PIL import Image
    for index in numbers:
        source=path/f"{index}-image.bin"
        data=np.fromfile(source,np.uint8).reshape(desc["views"],desc["height"],desc["width"],4)
        if not np.all(data[:,:,:,3]==255):
            raise ValueError(f"Incomplete display attachment at {index}")
        rgb=np.concatenate([view[:,:,:3] for view in data],axis=1)
        Image.fromarray(rgb).save(source.with_suffix(".png"),compress_level=2)

def run(root,mode,tag,start=0.,frames=120,warmup=0,fps=60.,times=None,freeze=False,
        capture="last",steps=False,memory=False,validate=False,hot=False,
        restricted=False,disable=(),movie=None,budget=128):
    root=Path(root).resolve()
    desc=json.loads((root/"package"/(label(mode)+".json")).read_bytes())
    plan=root/"package"/(mode+".ir.json")
    host=root/"build/bin/planet.exe"
    if desc["ir"]!=digest(plan) or desc["scene"]!=digest(root/"scene/scene.json") or desc["shaders"]!=program_hash():
        raise ValueError("Stale asset manifest, shader sources or plan. Rebuild with bake.py")
    folder=root/"runs"/label(tag)
    if times:
        samples=[float(x) for x in times.split(",")]
        if samples!=sorted(samples) or not 0<=samples[0]<=samples[-1]<=120 or warmup or freeze:
            raise ValueError("Pass ordered times from 0 to 120, without warmup or freeze")
        frames=len(samples)
        numbers=list(range(frames))
    else:
        samples=[]
        numbers={"none":[],"last":[frames-1],"all":range(frames)}.get(capture)
        if numbers is None:
            numbers=[int(x) for x in capture.split(",")]
    if fps<=0 or frames<1 or warmup<0 or start<0 or any(i<0 or i>=frames for i in numbers):
        raise ValueError("Invalid clock or frame selection")
    config={key:desc[key] for key in ("width","height","views","cloudWidth","cloudHeight","ir","scene","shaders","debug")}
    config.update(host=digest(host),mode=mode,plan=str(plan),assets=str(root/"scene"),output=str(folder),
                  samples=desc["steps"],fps=fps,start=start,frames=frames,warmup=warmup,times=samples,
                  capture=sorted(set(numbers)),freeze=freeze,steps=steps,memory=memory,validate=validate,
                  hot=hot,restricted=restricted,flags=sum(FLAGS[k] for k in set(disable)),budgetMiB=budget)
    if movie:
        if desc["debug"] or desc["views"]!=1 or Path(movie).exists():
            raise ValueError("Use an unused path with a mono display plan")
        config["movie"]=str(Path(movie).resolve())
    folder.mkdir(exist_ok=False,parents=True)
    cfg=folder/"input.json"
    cfg.write_text(json.dumps(config,indent=2)+"\n")
    env=os.environ.copy()
    if validate:
        env["VK_LAYER_VALIDATE_SYNC"]="1"
    log=folder/"player.log"
    with log.open("wb") as out:
        result=subprocess.run([host,cfg],cwd=folder,env=env,stdout=out,stderr=subprocess.STDOUT)
    print(log.read_text(errors="replace")[-3500:],flush=True)
    result.check_returncode()
    stats=json.loads((folder/"run.json").read_bytes())
    if stats["errors"] or stats["warnings"] or stats["graph"]["submissions"]<frames+warmup:
        raise ValueError("Validation or submission failure")
    images(folder,desc,numbers)
    print(folder,flush=True)
    return folder

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for key in ("root","mode","tag"):
        p.add_argument(key)
    for key,default in (("start",0.),("frames",120),("warmup",0),("fps",60.),("budget",128)):
        p.add_argument("--"+key,type=type(default),default=default)
    for key in ("steps","memory","validate","hot","restricted","freeze"):
        p.add_argument("--"+key,action="store_true")
    p.add_argument("--movie")
    p.add_argument("--capture",default="last")
    p.add_argument("--times")
    p.add_argument("--disable",nargs="+",choices=tuple(FLAGS),default=[])
    run(**vars(p.parse_args()))
