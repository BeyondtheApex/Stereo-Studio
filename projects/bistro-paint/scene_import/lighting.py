"""Prepare independent paint light rigs and ray-traced directional fields."""
import json
from pathlib import Path
import shutil
import subprocess

import numpy as np
import project
from scene_import.scene import prepare_base, publish, save
from scene_import.player import play


def receive_field(root, output, night):
    scene=root/"scene"
    meta=json.loads((scene/"scene.json").read_bytes())
    files=meta["files"]
    files[:]=[x for x in files if x["name"] not in ("field","blocker")]
    n=meta["stats"]["probes"]
    data=np.fromfile(output/"0-field.bin","<f2").reshape(n,6,4)
    if not np.isfinite(data).all() or data.min()<0 or data[:,:,3].max()>1 or data[:,:,:3].max()<=0:
        raise ValueError("Invalid irradiance")
    publish(scene,"field",data,files)
    if night:
        shadow=np.fromfile(output/"0-blocker.bin","u1")
        expected=json.loads((output/"plan.settings.json").read_bytes())["blockerBytes"]
        if len(shadow)!=expected or shadow.min()==shadow.max():
            raise ValueError("Invalid local occlusion data")
        publish(scene,"blocker",shadow,files)
    save(scene/"scene.json",meta)
    print(root.name,n,"probes, RGB p50",np.percentile(data[:,:,:3].astype(np.float32),50,axis=(0,1)).round(5),flush=True)


def bake_daylight(root,source):
    g=prepare_base(root,source)
    base=root/"raw"
    project.bake(base,1280,720,vr=False,name="probe",entry="field")
    output=play(base,source,"probe","probe",g["cameras"][0],frames=1,steps=True)
    receive_field(base,output,False)


def rig(root,source,night):
    base=root/"raw/scene"
    target=root/("night" if night else "day")
    path=target/"scene"
    for f in (path,target/"package",target/"runs"):
        f.mkdir(parents=True,exist_ok=True)
    scene=json.loads((base/"scene.json").read_bytes())
    for item in scene["files"]:
        name=item["name"]
        if name in ("lights","lightGrid","materials") or (night and name=="field"):
            continue
        file=path/(name+".bin")
        if not file.exists() or project.digest(file)!=item["sha256"]:
            shutil.copy2(base/file.name,file)
            if project.digest(file)!=item["sha256"]:
                raise ValueError("Scene checksum changed "+file.name)
    for file in ("lighting.json","sky.bin","irradiance.bin","dfg.bin"):
        shutil.copy2(base/file,path/file)
    # The source has two lighting collections. Its 23 local lamps are all
    # switched off for daylight. The grid ABI still needs a non-empty buffer.
    input_root=root/("luminous-rig" if night else "sunlit-rig")
    inputs=input_root/"scene"
    inputs.mkdir(parents=True,exist_ok=True)
    for file in ("materials.bin","volumes.bin","field.bin"):
        shutil.copy2(base/file,inputs/file)
    if night:
        from scene_import.emitters import prepare_night_rig
        prepare_night_rig(root,source,scene,inputs)
    else:
        scene["lights"]=[]
        scene["stats"].update(importedLights=0,lights=0,pointLights=1)
        scene["practicals"]=[dict(name="inactive",type="point",p=[0,0,0],range=1,color=[0,0,0],intensity=0)]
    save(inputs/"scene.json",scene)
    subprocess.run(["node",project.HERE/"daylight.ts",input_root,target,"night" if night else "day"],check=True)
    if night:
        subprocess.run(["node",project.HERE/"night/sky.ts",path],check=True)
        meta=json.loads((path/"scene.json").read_bytes())
        meta["sun"]=json.loads((path/"lighting.json").read_bytes())["sun"]
        meta["files"]=[x for x in meta["files"] if x["name"]!="field"]
        save(path/"scene.json",meta)
        project.build(target,"probe",1280,720,False,night=True,field=True)
        out=play(target,source,"probe","probe",scene["cameras"][0],frames=1,steps=True)
        receive_field(target,out,True)
    return target


def prepare_plan(folder,night,width,height,*,debug=False,stereo=False):
    name=f"paint-{width}x{height}"+("-vr" if stereo else "")+("-audit" if debug else "")
    info=folder/"package"/(name+".settings.json")
    ir=folder/"package"/(name+".ir.json")
    if info.is_file() and ir.is_file():
        s=json.loads(info.read_bytes())
        if (s["sceneDigests"]==project.scene_digest(folder) and s["paintSha256"]==project.paint_digest(night)
                and s["programSha256"]==project.program_digest() and s["sha256"]==project.digest(ir)):
            return name
    project.build(folder,name,width,height,stereo,debug,night=night)
    return name
