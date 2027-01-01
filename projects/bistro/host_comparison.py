"""Optional CPU regressions with archived executables and one frozen geometry IR."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

from bake import digest,PROJECT
from fetch import BISTRO
from metrics import rows
from accept import dump,read,require

def compare(root,initial,middle,plan):
    # The binary before the optimization must see the same immutable scene
    # description, including exactly the external ports that its plan declares.
    package=root/"package"
    current=root/"build/bin/bistro.exe"
    base=root/"runs/host-source"
    base.mkdir(parents=True,exist_ok=True)
    scene=read(root/"scene/scene.json")
    document=package/(plan+".ir.json")
    settings=read(package/(plan+".settings.json"))
    require(settings["width"]==960 and settings["height"]==540 and settings["vr"] and not settings["fsr"],plan)
    require([s["name"] for s in read(document)["steps"]]==["frustum","gbuffer","decals","glass"],plan)
    scene["files"]=settings["files"]
    for f in scene["files"]:
        src=root/"scene"/(f["name"]+".bin")
        require(digest(src)==f["sha256"],"Incompatible archive "+f["name"])
        dest=base/src.name
        if not dest.exists() or digest(dest)!=f["sha256"]:
            shutil.copyfile(src,dest)
    dump(base/"scene.json",scene)
    def config(n,grabs):
        return dict(plan=str(document),planSha256=digest(document),assets=str(base),source=str(root/BISTRO),
                    width=960,height=540,vr=True,fsr=False,frames=n,warmup=100 if n>100 else 0,
                    camera="street",flags=1048575,jitter=True,phases=8,fps=60,
                    lightScale=2.85,exposure=4.8,radius=.009,bounces=1,rays=1,firstFrame=False,
                    steps=False,validate=False,memory=False,capture=grabs)
    def execute(exe,tag,c):
        path=root/"runs"/tag
        path.mkdir(exist_ok=True)
        c.update(output=str(path),parameters=str(path/"parameters.bin"),comparison=digest(exe))
        file=path/"input.json"
        dump(file,c)
        subprocess.run(["node",PROJECT/"camera.ts",file,c["parameters"]],check=True)
        c["parametersSha256"]=digest(Path(c["parameters"]))
        dump(file,c)
        with (path/"player.log").open("w") as f:
            subprocess.run([exe,file],cwd=path,stdout=f,stderr=subprocess.STDOUT,timeout=90,check=True)
        r=read(path/"run.json")
        require(r["config"]==c and not r["errors"] and not r["warnings"],path)
        g=r["gpu"]
        require(g["submissions"]==c["frames"] and g["guardDispatches"]==6*c["frames"] and
                g["draws"]==3*c["frames"] and g["dispatches"]==c["frames"],path)
        return path,g
    signatures=[]
    for i,exe in enumerate((initial,middle,current)):
        path,_=execute(exe,f"host-image-{i}",config(4,[3]))
        hashes={x.name:digest(x) for x in path.glob("3-*.bin")}
        require("3-base.bin" in hashes and "3-depth.bin" in hashes,path)
        signatures.append(hashes)
    require(signatures[0]==signatures[1]==signatures[2],"Geometry readback changed across players")
    dump(base/"layers.json",signatures[0])
    reference=None
    for name,pair in (("guard-isolated",(initial,middle)),("graph-isolated",(middle,current))):
        for i,variant in enumerate("ABBAABBA"):
            c=config(1300,[])
            path,g=execute(pair[variant=="B"],f"{name}{i}{variant}",c)
            require(g["guardBuilds"]==(3900 if name=="guard-isolated" and variant=="A" else 9),path)
            require(not g["hostCopies"] and g["guardDispatches"]==7800,path)
            if reference is None:
                reference=c["parametersSha256"]
            require(reference==c["parametersSha256"],"Changed geometry stream")
            data=rows(path)
            print(path.name,"CPU",data["submitMs"].mean(),"GPU",data["gpuMs"].mean(),flush=True)

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("root",type=Path)
    p.add_argument("--initial",type=Path,required=True,help="Before validation descriptor reuse")
    p.add_argument("--middle",type=Path,required=True,help="After descriptor reuse and before large-table changes")
    p.add_argument("--plan",default="geometry")
    a=p.parse_args()
    compare(a.root.resolve(),a.initial.resolve(),a.middle.resolve(),a.plan)
