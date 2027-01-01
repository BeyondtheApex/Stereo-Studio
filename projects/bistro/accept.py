"""Build, test and measure fixed Bistro plans. Never combine captures and timings."""
import argparse
import json
import os
from pathlib import Path
import subprocess

import numpy as np
from bake import bake,PROJECT,digest,program_digest,scene_digest
from run import render

MODES={
    "native":(1920,1080,False,False),
    "fsr":(1280,720,False,True),
    "stereo":(1920,1080,True,False),
    "stereo-fsr":(1280,720,True,True)
}
SHOTS=("street","terrace","counter","window","shelf")
# Select a camera with measurable coverage of each feature.
SWITCHES={
    "cull":"terrace","normal":"terrace","ibl":"street","sunShadow":"street",
    "local":"counter","gi":"terrace","reflection":"counter","denoise":"terrace",
    "glass":"window","temporal":"terrace","bloom":"counter","soft":"street",
    "localShadow":"window","decal":"street","mask":"terrace","hitLights":"counter",
    "grid":"terrace","practicals":"counter","film":"counter","adaptive":"terrace",
    "dielectric":"shelf","reuse":"counter","field":"shelf","weighted":"shelf"
}
ROUTE=(0,150,300,450,600,750,900,1050,1200,1350,1500,1650,1799)

MOTION=(300,750,900,1200,1650)
EXPERIMENTS=("adaptive","reuse","weighted")
COSTS=("cull","grid","localShadow","reflection","gi","denoise","field","glass","dielectric")

def require(condition,message):
    if not condition:
        raise AssertionError(message)

def read(path):
    return json.loads(path.read_bytes())

def dump(path,obj):
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(json.dumps(obj,indent=2,allow_nan=False)+"\n",encoding="utf8")

def load_pixels(path,i):
    c=read(path/"input.json")
    h,w=c["height"],c["width"]
    if c["fsr"]:
        h,w=h*3//2,w*3//2
    return np.fromfile(path/f"{i}-image.bin",np.uint8).reshape(len(c["views"]),h,w,4)[...,:3]

def check_run(path):
    r=read(path/"run.json")
    c=r["config"]
    root=path.parent.parent
    require(c==read(path/"input.json"),f"Changed input {path}")
    require(c["programSha256"]==program_digest() and c["sceneDigests"]==scene_digest(root),f"Stale source or scene {path}")
    for key,source in (("plan",Path(c["plan"])),("player",root/"build/bin/bistro.exe"),
                       ("parameters",path/"parameters.bin")):
        require(source.resolve().is_relative_to(root.resolve()) and digest(source)==c[key+"Sha256"],
                f"Stale {key} {path}")
    if c["fsr"]:
        require(c["passSha256"]==digest(root/"package/fsr/pass.json"),f"Stale binary pass {path}")
    require(Path(c["output"]).resolve()==path.resolve(),f"Moved or mixed runs {path}")
    eyes=len(c["views"])
    n=c["frames"]
    ext=r["external"]
    provider=ext["calls"]
    g=r["gpu"]
    require(r["errors"]==r["warnings"]==0 and g["submissions"]==n,path)
    require(g["guardDispatches"]==n*6 and g["guardBuilds"]==min(n,3)*3,path)
    require(g["draws"]==n*3 and g["hierarchyReads"]==n,path)
    require(provider==ext["submitted"]==ext["queueSubmissions"]==ext["gpuWaits"]==(n*eyes if c["fsr"] else 0),path)
    require(ext["resets"]==(eyes*(1+int("cut" in c)) if c["fsr"] else 0),path)
    if c["fsr"]:
        log=(path/"player.log").read_text(errors="replace")
        for view in c["views"]:
            require(log.count("FSR active 4.1.2 0xf5a5ca1e01001002 D3D12 "+view["id"])==1,path)
        require(ext["cancelled"]==0 and ext["sharedBytes"]>0 and ext["privateBytes"]>0,path)
    if not c["capture"]:
        require(g["hostCopies"]==0,path)
    for i in c["capture"]:
        p=load_pixels(path,i)
        require(np.all(p.std((1,2,3))>9),f"{path} empty image")
        if eyes>1:
            require(np.mean(np.abs(p[1].astype(float)-p[0]))>.5,f"{path} identical eyes")
        if c["debug"]:
            m=read(path/f"{i}-metrics.json")
            for view in c["views"]:
                reuse=m["extra_"+view["id"]]
                if i==c.get("cut") or not i:
                    require(reuse["hits"]==reuse["maxAge"]==0,(path,i,reuse))
                elif not c["disabled"] and i>=4:
                    require(reuse["hits"]>0 and reuse["maxAge"]<=4,(path,i,reuse))
                v=m["primary_"+view["id"]]
                require(v["withinPointTwoPercent"]>.94 and v["visibleTriangles"]>500,(path,v))
    return r

def play(root,mode,tag,**kw):
    path=render(root,mode,tag,**kw)
    check_run(path)
    return path

def plans(root):
    from bake_field import bake_field
    bake_field(root)
    for mode,shape in MODES.items():
        for debug in (False,True):
            bake(root,*shape,name=mode+("-layers" if debug else ""),debug=debug)
    bake(root,960,540,True,False,name="geometry",entry="probe-geometry")

def validation(root):
    from check_path import route
    route(root)
    # Frame 24 is the cut. Both lobe histories and the external contexts
    # must start a new epoch on the same sample.
    results={}
    for mode in MODES:
        path=play(root,mode+"-layers","validate-"+mode,camera="terrace",after="counter",
                  frames=48,cut=24,capture="23,24,47",validate=True,memory=True,first=True)
        test=play(root,mode,"reset-"+mode,camera="counter",frames=24,capture="0,23")
        row={}
        for i in (0,23):
            a=load_pixels(path,i+24)
            b=load_pixels(test,i)
            delta=np.abs(a.astype(np.int16)-b)
            row[str(i)]=dict(mean=float(delta.mean()),p99=float(np.percentile(delta,99)),maximum=int(delta.max()))
            require(delta.mean()<.35,(mode,"contaminated history",row))
        results[mode]=row
    dump(root/"runs/resets.json",results)

def captures(root):
    for camera in SHOTS:
        play(root,"native-layers","layers-"+camera,camera=camera,frames=96,memory=True)
        for mode in ("native","fsr"):
            play(root,mode,mode+"-"+camera,camera=camera,frames=96)
    for mode in ("stereo","stereo-fsr"):
        play(root,mode,mode+"-street",camera="street",frames=96)
    for mode in ("native","fsr"):
        play(root,mode,mode+"-route",camera="route",frames=1800,warmup=120,
             capture=",".join(map(str,ROUTE)))
    # Compare motion to the same pose accumulated independently with both
    # lobes at full rate and the shadow cache disabled. This is separate from
    # the independent Cycles reference used for fixed-frame comparisons.
    for index in MOTION:
        play(root,"native",f"anchor-{index}",camera="route",frames=128,freeze=index/1799.,
             disable=("adaptive","reuse","weighted"))
    for key in ("reuse","adaptive","weighted"):
        play(root,"native","route-no-"+key,camera="route",frames=1800,warmup=120,
             disable=(key,),capture=",".join(map(str,MOTION)))
    # Consecutive frames at rest and moving through the doorway.
    for mode in ("native","fsr"):
        play(root,mode,"still-"+mode,camera="terrace",frames=96,
             capture=",".join(map(str,range(72,96))))
        play(root,mode,"door-"+mode,camera="route",frames=1800,
             capture=",".join(map(str,range(824,848))))

def stereo_motion(root):
    # These two plans share the camera stream, but only one records primary
    # hit IDs, light-cache ages, reactive, depth and motion. Keep both so a
    # change to the debug MRT layout cannot silently alter a moving image.
    for mode in ("stereo","stereo-fsr"):
        for debug in (False,True):
            play(root,mode+("-layers" if debug else ""),("track-" if debug else "pair-")+mode,
                 camera="route",frames=1800,warmup=120,capture=",".join(map(str,MOTION)))

def features(root):
    for switch,camera in SWITCHES.items():
        play(root,"native","off-"+switch,camera=camera,frames=96,disable=[switch])
    for mode in ("native","fsr"):
        play(root,mode,mode+"-converged",camera="counter",frames=96,rays=3,bounces=2,disable=["adaptive"])
    play(root,"native","third-bounce",camera="counter",frames=96,rays=3,bounces=3,disable=["adaptive"])
    play(root,"native","off-denoise-single",camera="terrace",frames=96,
         disable=["denoise","temporal"])
    play(root,"native","on-denoise-single",camera="terrace",frames=96,disable=["temporal"])
    for switch in ("grid","cull"):
        src=load_pixels(root/"runs/native-terrace",95)
        other=load_pixels(root/"runs"/("off-"+switch),95)
        require(np.array_equal(src,other),f"{switch} changed output")

def performance(root):
    for mode in MODES:
        # Explicit diagnostic runs for timing boundaries, cold start and memory.
        play(root,mode,"passes-"+mode,camera="route",frames=1800,warmup=120,
             capture="none",steps=True)
        play(root,mode,"memory-"+mode,camera="route",frames=121,capture="none",
             memory=True,first=True)
    # Measured runs have three frame slots, identical 60 Hz parameter streams,
    # no host image copies, validation, memory queries or pass stamps.
    for mode in MODES:
        play(root,mode,"perf-"+mode,camera="route",frames=1800,warmup=120,capture="none")
    for feature in EXPERIMENTS:
        for index,state in enumerate(("off","on","on","off")):
            play(root,"native",f"ab-{feature}-{index}-{state}",camera="route",frames=900,warmup=90,
                 capture="none",disable=(feature,) if state=="off" else ())
    for switch in COSTS:
        for state in ("on","off"):
            play(root,"fsr",f"cost-{switch}-{state}",camera="route",frames=480,warmup=60,
                 capture="none",disable=[switch] if state=="off" else [])

def repeat(root):
    # A second, independent process per mode in the opposite order provides
    # repeatability evidence. Do not select the faster run after the fact.
    for mode in reversed(MODES):
        play(root,mode,"repeat-"+mode,camera="route",frames=1800,warmup=120,capture="none")

def grid_trials(root):
    # Revisit a small difference in the short on/off study using two
    # resolutions. Keep pass boundaries and captures out of clean samples.
    for mode in ("native","fsr"):
        for i,state in enumerate(("off","on","on","off")):
            play(root,mode,f"grid-{mode}-{i}-{state}",camera="route",frames=900,warmup=90,
                 capture="none",disable=("grid",) if state=="off" else ())
        play(root,mode,"grid-passes-"+mode,camera="route",frames=1800,warmup=120,steps=True,
             capture="none",disable=("grid",))
        play(root,mode,"grid-images-"+mode,camera="route",frames=1800,warmup=120,
             capture=",".join(map(str,ROUTE)),disable=("grid",))

def references(root,blender):
    from reference_textures import unpack
    unpack(root)
    job=dict(width=1920,height=1080,samples=144,adaptive=.015,threads=11,
             shots=["native-"+camera for camera in SHOTS],output="ggx")
    dump(root/"reference/ggx.json",job)
    env=os.environ.copy()
    env.pop("PYTHONPATH",None)
    with (root/"reference/ggx.log").open("w") as log:
        subprocess.run([blender,"-b","--factory-startup","--python-exit-code","1","--python",
                        PROJECT/"cycles.py","--",root,"ggx.json"],check=True,env=env,stdout=log,stderr=subprocess.STDOUT)

def main():
    stages=("plans","validate","capture","stereo","features","performance","repeat","grid","reference","video","report")
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("root",type=Path)
    p.add_argument("stage",choices=(*stages,"all"))
    p.add_argument("--blender",type=Path)
    args=p.parse_args()
    root=args.root.resolve()
    for stage in stages if args.stage=="all" else (args.stage,):
        print("Starting",stage,flush=True)
        if stage=="plans":
            plans(root)
        elif stage=="validate":
            from calibration import verify
            from check_inputs import cases
            subprocess.run(["node",PROJECT/"tests.ts",root],check=True)
            cases(root)
            verify(root)
            validation(root)
        elif stage=="capture":
            captures(root)
        elif stage=="stereo":
            stereo_motion(root)
        elif stage=="repeat":
            repeat(root)
        elif stage=="features":
            features(root)
        elif stage=="performance":
            performance(root)
        elif stage=="grid":
            grid_trials(root)
        elif stage=="reference":
            references(root,args.blender or root/"blender-4.5.18-windows-x64/blender.exe")
        elif stage=="video":
            from video import encode
            for mode in ("fsr","native"):
                encode(root,mode)
        else:
            from report import publish
            publish(root)

if __name__=="__main__":
    main()
