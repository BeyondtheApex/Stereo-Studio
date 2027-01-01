"""Reproduce a shot, route or pass timing run from a baked Renderer plan."""
import argparse
import hashlib
import re
from pathlib import Path
import json
import os
import subprocess
import time
from fetch import BISTRO
from bake import digest,program_digest,scene_digest

PROJECT = Path(__file__).resolve().parent

def render(root, plan, tag, camera="street", frames=24, warmup=0, disable=(), capture="last",
           validate=False, steps=False, memory=False, exposure=4.8, radius=.009, light_scale=2.85,
           bounces=1, rays=1, first=False, cut=None, after="counter", freeze=None, player=None,
           compact=False):
    root = Path(root).resolve()
    player = Path(player).resolve() if player else root/"build/bin/bistro.exe"
    if not all(re.fullmatch(r"[a-zA-Z0-9_-]+",key) for key in (plan,tag)):
        raise ValueError("Invalid run or plan name")
    package = root/"package"
    settings = json.loads((package/(plan+".settings.json")).read_bytes())
    if hashlib.sha256((package/(plan+".ir.json")).read_bytes()).hexdigest()!=settings["sha256"] or \
       program_digest()!=settings.get("programSha256") or scene_digest(root)!=settings.get("sceneDigests"):
        raise ValueError("Stale layout or program. Re-bake this plan.")
    vr, fsr = settings["vr"],settings["fsr"]
    w,h = settings["width"],settings["height"]
    out = root / "runs" / tag
    out.mkdir(parents=True,exist_ok=True)
    flags = settings["full"]
    for key in disable:
        if key not in settings["flags"]:
            raise ValueError(f"Unknown feature {key}")
        flags &= ~settings["flags"][key]
    total = frames+warmup
    if frames<1 or warmup<0 or not 1<=rays<=16 or not 1<=bounces<=3 or exposure<=0 or radius<0 or light_scale<0:
        raise ValueError("Invalid frame count, path budget or lighting")
    if cut is not None and not 0<cut<frames:
        raise ValueError("Cut must be inside the measured interval")
    if fsr and "temporal" in disable:
        raise ValueError("FSR requires jitter and temporal reconstruction")
    if capture == "last":
        captures=[total-1]
    elif capture == "none":
        captures=[]
    else:
        captures = [int(f)+warmup for f in capture.split(",")]
    if not all(warmup<=i<total for i in captures) or len(set(captures))!=len(captures):
        raise ValueError("Capture outside route")
    config = dict(plan=str(package/(plan+".ir.json")), output=str(out),
        parameters=str(out/"parameters.bin"), assets=str(root/"scene"), source=str(root/BISTRO),
        width=w, height=h, vr=vr, fsr=fsr, firstFrame=first, camera=camera, capture=captures,
        frames=total, warmup=warmup, phases=18 if fsr else 8, jitter=bool(fsr or "temporal" not in disable),
        flags=flags, exposure=exposure, radius=radius, lightScale=light_scale, bounces=bounces, rays=rays,
        validate=validate, steps=steps or settings.get("diagnostics",{}).get("timing",False),
        memory=memory, fps=settings["lens"]["fps"],
        views=settings["views"],planSha256=settings["sha256"],disabled=list(disable),debug=settings["debug"])
    config.update(playerSha256=digest(player),programSha256=settings["programSha256"],
                  sceneDigests=settings["sceneDigests"])
    if compact:
        config["compact"]=True
    if "lightingControl" in settings:
        config["lightingControl"]=settings["lightingControl"]
    if fsr:
        config["passSha256"]=digest(package/"fsr/pass.json")
    if cut is not None:
        config.update(cut=cut+warmup,after=after)
    if freeze is not None:
        if not 0<=freeze<=1 or camera!="route" or cut is not None:
            raise ValueError("Expected a normalized route position without a cut")
        config["freeze"]=freeze
    file=out/"input.json"
    file.write_text(json.dumps(config,indent=2)+"\n")
    subprocess.run(["node", PROJECT/"camera.ts",file,config["parameters"]],check=True)
    config["parametersSha256"]=digest(out/"parameters.bin")
    file.write_text(json.dumps(config,indent=2)+"\n")
    env=os.environ.copy()
    if validate:
        env["VK_LAYER_VALIDATE_SYNC"]="1"
        if (root/"vk/Bin").exists():
            env["VK_LAYER_PATH"]=str(root/"vk/Bin")
    with (out/"player.log").open("w") as log:
        start=time.perf_counter_ns()
        wall=time.time_ns()
        result=subprocess.run([player, file], env=env,
            stdout=log, stderr=subprocess.STDOUT, timeout=max(180, total*2), cwd=out)
        end=time.perf_counter_ns()
        finish=time.time_ns()
    (out/"process.json").write_text(json.dumps(dict(startNs=start,endNs=end,utcStartNs=wall,utcEndNs=finish))+"\n")
    lines=(out/"player.log").read_text(errors="replace").splitlines()
    print(tag, result.returncode, round((end-start)*1e-9,2), "s", flush=True)
    for line in lines:
        if line.startswith(("upload ", "adapter ", "live passes", "frames ", "FSR active", "Player:")):
            print(line,flush=True)
    if result.returncode:
        for line in [s for s in lines if s.startswith("[Vulkan]")][:4]:
            print(line[:390])
        raise RuntimeError(f"See {out/'player.log'}")
    if compact and not json.loads((out/"run.json").read_bytes()).get("hierarchyBuildBytes"):
        raise ValueError("Compaction requires a supporting host and a plan with a ray hierarchy")
    if captures and settings["entry"]!="field":
        from output import convert
        for i in captures:
            convert(out,config,i)
    return out

if __name__=="__main__":
    a=argparse.ArgumentParser(description=__doc__)
    for key in ("root","plan","tag"):
        a.add_argument(key)
    a.add_argument("--player",type=Path,help="Use a frozen host executable without replacing the current build")
    a.add_argument("--compact",action="store_true",help="Try static BLAS compaction to reduce resident storage")
    for key in ("validate","steps","memory","first"):
        a.add_argument("--"+key, action="store_true")
    for key,default in (("camera","street"),("frames",24),("warmup",0),("capture","last"),("rays",1),
        ("exposure",4.8),("radius",.009),("light-scale",2.85),("bounces",1),("after","counter")):
        a.add_argument("--"+key, type=type(default), default=default)
    a.add_argument("--cut",type=int)
    a.add_argument("--freeze",type=float)
    a.add_argument("--disable", nargs="*",default=[])
    render(**vars(a.parse_args()))
