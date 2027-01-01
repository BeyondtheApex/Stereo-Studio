"""Sample actual luminous surfaces into a bounded world-space light grid.

The scene has emissive masks in addition to its authored area lamps. Build
light sources in object space, using the mesh UVs and the same linear RGB
maps the material reads. Camera positions and image-space data are absent.
"""
from collections import defaultdict
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image


def area_samples(lamps, source):
    result=[]
    authored=[l for l in source if l["kind"] in ("AREA","POINT") and l["energy"]>0]
    if len(lamps)!=len(authored):
        raise ValueError("Lamp lists have diverged")
    for point,light in zip(lamps,authored):
        if light["kind"]!="AREA":
            result.append(point)
            continue
        u,v=np.array(light["u"]),np.array(light["v"])
        width,height=np.linalg.norm(u),np.linalg.norm(v)
        cols,rows=[max(1,min(3,math.ceil(s/1.6))) for s in (width,height)]
        samples=[]
        for i,j in np.ndindex(cols,rows):
            x=(i+.5)/cols-.5
            y=(j+.5)/rows-.5
            if light["shape"] in ("DISK","ELLIPSE") and x*x+y*y>.25:
                continue
            samples.append(np.array(point["p"])+x*u+y*v+.045*np.array(light["direction"]))
        # Preserve integrated power across quadrature sites. For broad
        # fixtures compensate the cosine lost to isotropic point records.
        area=np.linalg.norm(np.cross(u,v))
        power=point["intensity"]*(1+.65*area/(area+6))/len(samples)
        for p in samples:
            result.append(dict(point,p=p.tolist(),intensity=power))
    return result


def rgb_linear(rgb):
    x=rgb.astype("f4")/255
    return np.where(x<=.04045,x/12.92,((x+.055)/1.055)**2.4)


def sample_triangles(tri, tex, normal, image):
    # Deterministic low-discrepancy barycentric integration. A triangle with a
    # large UV footprint may contain several tiny lights in an otherwise dark atlas.
    e1,e2=tri[:,1]-tri[:,0],tri[:,2]-tri[:,0]
    area=.5*np.linalg.norm(np.cross(e1,e2),axis=1)
    a,b=tex[:,1]-tex[:,0],tex[:,2]-tex[:,0]
    uv_area=np.abs(a[:,0]*b[:,1]-a[:,1]*b[:,0])*.5
    count=np.ceil(np.clip(area*140+uv_area*25000,1,3072)).astype(np.int32)
    count[area<1.e-8]=0
    t=np.repeat(np.arange(len(tri)),count)
    if not len(t):
        return None
    idx=np.arange(len(t))-(np.cumsum(count)-count)[t]
    u=np.sqrt((idx+.5)/count[t])
    v=((idx+.5)*.61803398875)%1
    bary=np.stack((1-u,u*(1-v),u*v),1)
    uv=np.einsum("ij,ijk->ik",bary,tex[t])%1
    h,w=image.shape[:2]
    rgb=image[(uv[:,1]*h).astype(int)%h,(uv[:,0]*w).astype(int)%w]
    keep=rgb.max(axis=1)>.022
    if not keep.any():
        return None
    t,bary=t[keep],bary[keep]
    pos=np.einsum("ij,ijk->ik",bary,tri[t])
    n=np.einsum("ij,ijk->ik",bary,normal[t])
    n/=np.maximum(.001,np.linalg.norm(n,axis=1,keepdims=True))
    return pos,n,rgb[keep],area[t]/count[t]


def gather(root, g):
    raw=root/"raw/scene"
    vertices=np.fromfile(raw/"vertices.bin","<f4").reshape(-1,12)
    indices=np.fromfile(raw/"indices.bin","<u4")
    grouped=defaultdict(list)
    for o in g["instances"]:
        part=g["meshes"][o["mesh"]]
        m=g["materials"][part["material"]]
        if m["emitMap"]>=0 and m.get("emission",0)>0:
            grouped[m["emitMap"]].append((o,part,m))
    cells=[]
    for tex_id,items in grouped.items():
        tex=g["textures"][tex_id]
        with Image.open(root/"maps"/tex["uri"]) as src:
            im=rgb_linear(np.asarray(src.convert("RGB")))
        if im.max()<=.022:
            continue
        for o,part,m in items:
            ids=indices[part["first"]:part["first"]+part["count"]].reshape(-1,3)+part["vertex"]
            v=vertices[ids]
            world=np.array(o["transform"]).reshape(3,4)
            pos=v[:,:,:3]@world[:,:3].T+world[:,3]
            normals=v[:,:,4:7]@np.linalg.inv(world[:,:3])
            samples=sample_triangles(pos,v[:,:,[3,7]],normals,im)
            if samples is None:
                continue
            p,n,c,area=samples
            c=c*m["emission"]
            # Bin surface samples by location and dominant normal. Opposite
            # faces of a hanging sign must illuminate opposite sides.
            face=np.argmax(np.abs(n),axis=1)
            side=2*face+(n[np.arange(len(face)),face]<0)
            voxels=np.floor(p/1.3).astype(int)
            _,bins=np.unique(np.column_stack((voxels,side)),axis=0,return_inverse=True)
            power=area*c.max(axis=1)
            values=np.column_stack((p*power[:,None],n*power[:,None],c*area[:,None],power,area))
            merged=np.zeros((int(bins.max())+1,values.shape[1]))
            np.add.at(merged,bins.ravel(),values)
            for row in merged:
                strength=row[9]
                if strength<.0002:
                    continue
                center=row[0:3]/strength
                axis=row[3:6]/max(1.e-8,np.linalg.norm(row[3:6]))
                color=row[6:9]/strength
                cells.append(dict(p=center.tolist(),n=axis.tolist(),rgb=color.tolist(),flux=strength,
                                  area=row[10],mesh=o["name"],material=m["name"]))
    return sorted(cells,key=lambda site:-site["flux"])


def clusters(cells,volumes,lamps,limit):
    # A light has to reach the physical probe volume. Prefer luminaires that
    # face receiving surfaces. Merge fragments of the same emitting plane.
    a=volumes.reshape(-1,8)[1]
    lo=a[:3]; hi=lo+(a[4:7]-1)*a[3]
    positions=np.asarray([c["p"] for c in cells])
    normals=np.asarray([c["n"] for c in cells])
    flux=np.asarray([c["flux"] for c in cells])
    near=np.linalg.norm(positions-np.clip(positions,lo,hi),axis=1)<3
    active=(flux>.00035)&near
    centers=[]
    for i in np.flatnonzero(active):
        if not active[i]:
            continue
        idx=np.flatnonzero(active)
        delta=positions[idx]-positions[i]
        angular=normals[idx]@normals[i]
        join=(np.sum(delta**2,1)<2.12**2)&(angular>.65)&(np.abs(delta@normals[i])<.52)
        sel=idx[join]
        active[sel]=False
        f=flux[sel].sum()
        if f<.001:
            continue
        weights=flux[sel]/f
        center=weights@positions[sel]
        axis=weights@normals[sel]
        axis/=np.linalg.norm(axis)
        tint=weights@np.asarray([cells[j]["rgb"] for j in sel])
        tint=tint/np.max(tint)
        height=max(.1,center[1]-lo[1])
        down=max(0.,-axis[1])
        # A small pendant emits much less total flux than an entire billboard.
        # Limit both by their local footprint and suppress redundant overlap.
        strength=(1-np.exp(-7.5*np.sqrt(f)))*(6.+6*down)
        point=center+axis*(.12+.14*down)
        # Only penalize a light when the existing emitter is close to the
        # same patch. A ceiling lamp behind a soffit is not a duplicate.
        overlap=sum(l["intensity"]*math.exp(-np.sum((point-l["p"])**2)/1.25)
                    for l in lamps if np.linalg.norm(point-l["p"])<2.5)
        availability=.23+.77/(1+.18*overlap)
        power=strength*availability
        # Favour areas with a dense receiving footprint (the high-detail
        # probe grid) but retain coverage in the outer volume.
        local=volumes.reshape(-1,8)[0]
        mid=local[:3]+(local[4:7]-1)*.5*local[3]
        half=(local[4:7]-1)*.5*local[3]
        radius=np.linalg.norm((point[[0,2]]-mid[[0,2]])/half[[0,2]])
        support=.24+.76/(1+(radius/1.5)**4)
        score=support*power*(.55+1.05*down**3)/(1+(height/4.25)**3)
        centers.append(dict(p=point.tolist(),rgb=tint.tolist(),power=power,score=score,
                            n=axis.tolist(),flux=f,source=cells[i]["mesh"]))
    # Non-maximum suppression in world space reserves room for widely
    # separated emitters, even in scenes with many repeated facade panels.
    priority=np.array([c["score"] for c in centers])
    pos=np.array([c["p"] for c in centers])
    selected=[]
    for _ in range(min(limit,len(centers))):
        idx=int(np.argmax(priority))
        if priority[idx]<.01:
            break
        src=centers[idx]
        selected.append(src)
        dist2=np.sum((pos-pos[idx])**2,1)
        priority*=1-.86*np.exp(-dist2/13.)
        priority[idx]=0
    return selected

def remap_atlas(root, source, texture, mask_path):
    """Use an emissive shoulder only where there is an authored emission mask."""
    from scene_import import textures
    import hashlib
    original=root/"maps"/texture["uri"]
    key=hashlib.sha256(("light-v2-"+texture["uri"]).encode()).hexdigest()[:24]
    path=root/"maps"/("light-"+key+".dds")
    if path.is_file() and path.stat().st_size==148+texture["bytes"]:
        return dict(texture,uri=path.name)
    with Image.open(original) as src:
        rgb=rgb_linear(np.asarray(src.convert("RGB")))
        shape=src.size
    with Image.open(mask_path) as src:
        mask=np.asarray(src.getchannel("B").resize(shape,Image.Resampling.BILINEAR),dtype="f4")/255
    gate=np.clip((mask-.06)/.20,0,1)
    gate*=gate*(3-2*gate)
    peak=rgb.max(axis=2)
    # A bounded local maximum assigns a common gain to adjacent strokes
    # and their illuminated backing. Measuring each texel independently
    # would lift the dark print and erase contrast on backlit signs.
    from PIL import ImageFilter
    low=Image.fromarray((peak*255+.5).astype("u1"))
    low.thumbnail((116,116),Image.Resampling.BOX)
    shared=low.filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.GaussianBlur(1.1))
    envelope=np.maximum(peak,np.asarray(shared.resize(shape,Image.Resampling.BILINEAR),dtype="f4")/255)
    lift=1+gate*3.45/(1+(envelope/.217)**4)
    light=rgb*np.minimum(lift,1/np.maximum(.001,peak))[:,:,None]
    srgb=np.where(light<=.0031308,light*12.92,1.055*light**(1/2.4)-.055)
    im=Image.fromarray((srgb*255+.5).clip(0,255).astype("u1")).convert("RGBA")
    # A cache miss must retain the same source metadata as a cache hit.
    return {**texture,**textures.encode(path,im,True,False)}


def prepare_night_rig(root, source, scene, target):
    from project import digest
    from scene_import import textures
    from scene_import.scene import publish, save
    raw=root/"raw/scene"
    packed=json.loads((raw/"packed.json").read_bytes())
    import hashlib,inspect
    functions="".join(inspect.getsource(fn) for fn in (rgb_linear,sample_triangles,gather))
    key=digest(raw/"packed.json")+digest(raw/"vertices.bin")+digest(raw/"indices.bin")+hashlib.sha256(functions.encode()).hexdigest()
    memo=root/"raw/emitting-cells.json"
    cached=json.loads(memo.read_bytes()) if memo.is_file() else {}
    if cached.get("key")!=key:
        cached=dict(key=key,cells=gather(root,packed))
        save(memo,cached)
    lamps=area_samples(scene["lights"],packed["lights"])
    if len(lamps)>127:
        raise ValueError("Exceeded native light capacity")
    selected=clusters(cached["cells"],np.fromfile(raw/"volumes.bin","<f4"),lamps,127-len(lamps))
    extras=[]
    for site in selected:
        energy=site["power"]
        extras.append(dict(p=site["p"],range=1.85+1.33*math.sqrt(energy),
                           color=site["rgb"],intensity=energy/2.4))
    scene["lights"]=lamps
    scene["practicals"]=extras
    scene["stats"].update(lights=len(lamps),importedLights=len(lamps),pointLights=len(lamps)+len(extras))
    save(target/"mesh-lights.json",dict(cells=len(cached["cells"]),authored=len(lamps),selected=selected))
    textures.setup(root,source)
    table=np.fromfile(raw/"materials.bin","<f4").reshape(-1,24)
    converted=set()
    for i,m in enumerate(packed["materials"]):
        index=m["emitMap"]
        if index<0 or not m.get("mask"):
            continue
        src=packed["textures"][index]
        if "radiance" not in src:
            continue
        if index not in converted:
            mask_path=root/"source"/"ZZZ_SIXTH_STREET"/m["mask"]
            scene["textures"][index]=remap_atlas(root,source,src,mask_path)
            converted.add(index)
        table[i,8:11]*=1.08
    scene["files"]=[x for x in scene["files"] if x["name"]!="materials"]
    publish(target,"materials",table,scene["files"])
    print("World lights",len(lamps),"area/point samples,",len(extras),"mesh lights from",
          len(cached["cells"]),"cells,",len(converted),"emission textures",flush=True)
