"""Translate evaluated meshes and linked material maps to the paint renderer's public input layout."""
import json
import math
from pathlib import Path
import shutil

import numpy as np
from project import digest


def save(path, data):
    path.write_text(json.dumps(data,ensure_ascii=False,separators=(",",":")),encoding="utf-8")


def register(folder, file, files):
    path=folder/(file+".bin")
    files.append(dict(name=file,bytes=path.stat().st_size,sha256=digest(path)))


def publish(folder, name, data, files):
    if data.size==0 or not np.isfinite(data).all():
        raise ValueError("Invalid buffer "+name)
    data.tofile(folder/(name+".bin"))
    register(folder,name,files)


def material(m, index, textures):
    base,mr,normal,emit=(m[k] for k in ("colorMap","mrMap","normalMap","emitMap"))
    tex=textures[base] if base>=0 else {}
    mode,transmission=0,0.
    if m["alpha"] and "coverage" in tex:
        holes,mid,opaque,mean=tex["coverage"]
        # Blender dithered surfaces may describe cutout cards or tinted sheets.
        # Use connected alpha, its distribution and the source blend mode.
        if m["blend"]:
            mode=2
        elif mid>.46 and holes<.03 and opaque<.5:
            mode=3
            transmission=float(np.clip(1-mean,.08,.96))
        elif opaque<.99999:
            mode=1
    if m["kind"]=="movie":
        color,metallic,roughness=[0,0,0,1],0.,.32
    elif m["kind"]=="principled":
        color,metallic,roughness=m["color"],m["metallic"],m["roughness"]
    else:
        color=[1,1,1,1]
        metallic=1 if mr>=0 else 0
        roughness=1 if mr>=0 else .55
    emission=m.get("emission",0) if emit>=0 else 0
    values=[*color,1,1,1,roughness,*([emission]*3),m.get("strength",0),
            base,mr,normal,emit,0,metallic,transmission,.5,mode,int(m["double"]),
            max(tex.get("width",1),tex.get("height",1)),0]
    return dict(name=m["name"],id=index,mode=mode,sg=False,emitter=m["kind"]=="movie"),values


def build_objects(g, materials):
    parts=g["meshes"]
    for m in parts:
        m["mode"]=materials[m["material"]]["mode"]
    instances=sorted(g["instances"],key=lambda a:(parts[a["mesh"]]["mode"],a["mesh"]))
    floats=np.zeros((len(instances),36),dtype="<f4")
    words=floats.view("<u4")
    groups=[0]*4
    negative=0
    for j,o in enumerate(instances):
        m=parts[o["mesh"]]
        mode=m["mode"]
        groups[mode]+=1
        world=np.asarray(o["transform"]).reshape(3,4)
        rot=world[:,:3]
        inv=np.zeros((3,4))
        inv[:,:3]=np.linalg.inv(rot).T
        sign=int(np.sign(np.linalg.det(rot)))
        negative+=int(sign<0)
        lo,hi=np.array(m["lo"]),np.array(m["hi"])
        center=(rot@((hi+lo)*.5)+world[:,3]).tolist()
        extent=(np.abs(rot)@((hi-lo)*.5)).tolist()
        floats[j,:32]=[*o["transform"],*inv.ravel(),*center,sign,*extent,mode]
        words[j,32:]=[m["vertex"],m["first"],m["count"],m["material"]]
        mask=2 if mode==3 else 4 if mode==2 else 8 if materials[m["material"]]["emitter"] else 1
        o.update(center=center,extent=extent,rayMask=mask)
    return instances,groups,negative,words


def probe_layout(instances):
    # Robust spatial footprint excludes distant skyline proxies. Both volumes
    # cover the walkable height range, with finer resolution in the inner grid.
    points=np.array([o["center"] for o in instances])
    lo,hi=np.percentile(points,[3,97],axis=0)
    mid=np.median(points,axis=0)
    floor=np.percentile(points[:,1],15)
    data=[]
    first=0
    for size,step,center in [((46,9,46),max(.75,max(hi-lo)/154),mid),
                             ((49,18,49),max(1.5,max(hi-lo)/43),(hi+lo)*.5)]:
        start=center-(np.array(size)-1)*.5*step
        start[1]=floor+.25
        data.extend([*start,step,*size,first])
        first+=math.prod(size)
    if first>65535:
        raise ValueError("Probe dispatch too large")
    return np.array(data,dtype="<f4"),first


def local_lights(g):
    # The source night collection contains point and rectangular emitters.
    # The transport ABI accepts finite, isotropic light records. Respect the
    # authored source position, power and colour without copying its shadows.
    lamps=[]
    for light in g["lights"]:
        if light["kind"] not in ("POINT","AREA") or light["energy"]<=0:
            continue
        watts=light["energy"]
        size=float(light.get("size",0))
        reach=light.get("distance") or min(15.,max(3.,math.sqrt(watts)*1.65+.35*size))
        lamps.append(dict(type="point",name=light["name"],p=light["p"],color=light["color"],
                          range=reach,intensity=watts*3.5))
    return lamps


def prepare_base(root, source):
    folder=root/"raw/scene"
    data=json.loads((folder/"packed.json").read_bytes())
    textures=data["textures"]
    materials,rows=zip(*(material(m,j,textures) for j,m in enumerate(data["materials"])))
    inst,groups,neg,objects=build_objects(data,materials)
    if not groups[2] or not groups[3]:
        raise ValueError("This geometry graph expects both blended surfaces and transmission")
    volumes,probes=probe_layout(inst)
    lights=local_lights(data)
    if not 0<len(lights)<=127:
        raise ValueError("Expected 1..127 local lights")
    meshes=data["meshes"]
    stats=dict(probes=probes,nodes=data["objects"],meshes=len(meshes),
               vertices=sum(m["vertices"] for m in meshes),repaired=0,
               uniqueTriangles=sum(m["count"] for m in meshes)//3,instances=len(inst),
               triangles=sum(meshes[a["mesh"]]["count"] for a in inst)//3,
               groups=groups,negative=neg,textures=len(textures),textureBytes=sum(m["bytes"] for m in textures),
               materials=len(rows),specGloss=0,lights=len(lights),importedLights=len(lights),pointLights=len(lights))
    files=[]
    for name in ("vertices","indices"):
        register(folder,name,files)
    publish(folder,"objects",objects,files)
    publish(folder,"volumes",volumes,files)
    publish(folder,"materials",np.array(rows,dtype="<f4"),files)
    # The directional probe integration reads geometry, material and sky only.
    # Reserve a valid empty local grid until daylight.ts builds the selected rig.
    publish(folder,"lights",np.array([0,0,0,1,0,0,0,0],dtype="<f4"),files)
    grid=np.zeros(12,dtype="<u4")
    grid[3]=np.float32(1).view("<u4")
    grid[4:8]=1
    publish(folder,"lightGrid",grid,files)
    for name in ("noise.bin","sky.bin","irradiance.bin","dfg.bin","lighting.json"):
        shutil.copy2(source/"scene"/name,folder/name)
    register(folder,"noise",files)
    lighting=json.loads((folder/"lighting.json").read_bytes())
    # Preserve the authored key when the view layer has an active sun.
    # The two missing decorative sky domes are replaced by the paint sky.
    suns=[lamp for lamp in data["lights"] if lamp["kind"]=="SUN" and lamp.get("enabled")]
    if suns:
        key=max(suns,key=lambda lamp: lamp["energy"])
        lighting["sun"]=[*(-np.array(key["direction"])/np.linalg.norm(key["direction"])),key["energy"]]
        save(folder/"lighting.json",lighting)
    sun=lighting["sun"]
    scene=dict(version=1,stats=stats,sun=sun,cameras=[data["camera"]],lights=lights,practicals=[],
               files=files,meshes=meshes,instances=inst,materials=materials,textures=textures)
    save(folder/"scene.json",scene)
    print("Geometry",stats,"volume layout",volumes.round(3).tolist(),flush=True)
    return scene
