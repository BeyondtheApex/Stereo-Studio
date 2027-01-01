"""Conservative binocular camera-path checks against transformed scene triangles."""
import json
from pathlib import Path
import subprocess
import sys
import numpy as np

def dot(a,b):
    return np.einsum("...i,...i->...",a,b)

def distances(p,tri):
    # Point to closed triangle, including edges, vertices and degenerate faces.
    a,b,c=tri[:,0],tri[:,1],tri[:,2]
    norm=np.cross(b-a,c-a)
    mag=dot(norm,norm)
    inside=mag>1.e-20
    closest=np.full(len(tri),np.inf)
    for x,y in ((a,b),(b,c),(c,a)):
        d=y-x
        v=p-x
        t=(dot(v,d)/np.maximum(dot(d,d),1.e-20)).clip(0.,1.)
        delta=v-d*t[:,None]
        closest=np.minimum(closest,dot(delta,delta))
        inside&=dot(np.cross(d,v),norm)>=0.
    closest[inside]=dot(p-a[inside],norm[inside])**2/mag[inside]
    return np.sqrt(closest)

def route(root,frames=1800):
    out=root/"runs"/"clearance"
    out.mkdir(parents=True,exist_ok=True)
    params=out/"parameters.bin"
    config=dict(width=1280,height=720,vr=True,fsr=True,jitter=True,camera="route",
                warmup=0,frames=frames,phases=18,flags=0,exposure=1.,radius=0.,
                lightScale=1.,bounces=1,rays=1)
    (out/"input.json").write_text(json.dumps(config))
    subprocess.run(["node",Path(__file__).with_name("camera.ts"),out/"input.json",params],check=True)
    buf=np.fromfile(params,"<f4").reshape(frames,88).astype(float)
    poses=buf[:,24:].reshape(frames,2,2,4,4)
    if not np.array_equal(poses[:-1,:,0,:,:3],poses[1:,:,1,:,:3]):
        raise AssertionError("Previous eye transforms do not match the last frame")
    origins=poses[:,:,0,0,:3]
    axes=poses[:,:,0,1:,:3]
    if not np.allclose(axes@axes.swapaxes(-1,-2),np.eye(3),atol=1.e-6):
        raise AssertionError("Camera basis is not orthonormal")
    ipd=np.linalg.norm(origins[:,1]-origins[:,0],axis=-1)
    if not np.allclose(ipd,.064,atol=3.e-6):
        raise AssertionError("Unexpected IPD")
    direction=axes[:,0,2]
    turn=2*np.arcsin(np.linalg.norm(np.diff(direction,axis=0),axis=1)*.5)
    steps=np.linalg.norm(np.diff(origins,axis=0),axis=2)
    guard=buf[0,4]*np.linalg.norm([1,*buf[0,6:8]])
    # Search within a 0.40 m radius. Reaching this bound is reported as a
    # lower bound, never as an exact nearest-surface distance.
    bound=.4
    dist=np.full((frames,2),bound)
    scene=root/"scene"
    data=json.loads((scene/"scene.json").read_bytes())
    vertices=np.fromfile(scene/"vertices.bin",np.float32).reshape(-1,12)[:,:3]
    indices=np.fromfile(scene/"indices.bin","<u4")
    lows=origins.min(1)-bound
    highs=origins.max(1)+bound
    for item in data["instances"]:
        center=np.array(item["center"])
        extent=np.array(item["extent"])
        selected=((lows<=center+extent)&(highs>=center-extent)).all(1)
        if not np.any(selected):
            continue
        m=data["meshes"][item["mesh"]]
        v=vertices[m["vertex"]:m["vertex"]+m["vertices"]]
        M=np.asarray(item["transform"]).reshape(3,4)
        ix=indices[m["first"]:m["first"]+m["count"]].reshape(-1,3)
        tri=(v@M[:,:3].T+M[:,3])[ix]
        a=tri.min(1)
        b=tri.max(1)
        for start in range(0,frames,32):
            stop=min(start+32,frames)
            if not selected[start:stop].any():
                continue
            keep=((a<=highs[start:stop].max(0))&(b>=lows[start:stop].min(0))).all(1)
            if not keep.any():
                continue
            local=tri[keep]
            for i in range(start,stop):
                for eye in (0,1):
                    d=distances(origins[i,eye],local).min()
                    dist[i,eye]=min(dist[i,eye],d)
    # Subtract the longest frame-to-frame step to bound swept clearance.
    margin=dist.min()-steps.max()-guard
    result=dict(frames=frames,ipdMeters=float(ipd.mean()),maxStepMeters=float(steps.max()),
                maxYawPitchDegrees=float(np.degrees(turn).max()),nearRadiusMeters=float(guard),
                nearestBoundMeters=float(dist.min()),nearestFrame=int(dist.argmin()//2),
                marginMeters=float(margin),lengthMeters=float(steps.mean(axis=1).sum()))
    (out/"metrics.json").write_text(json.dumps(result,indent=2)+"\n")
    print(result,flush=True)
    if margin<.01 or steps.max()>.05 or np.degrees(turn).max()>.5:
        raise AssertionError("Camera intersects the scene or moves discontinuously")
    return result

if __name__=="__main__":
    route(Path(sys.argv[1]).resolve())
