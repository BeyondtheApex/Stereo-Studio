"""Analysis of captures and GPU query data. This module never times Python as a frame."""
import csv
import json
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, map_coordinates
from output import display

LUMA=np.array([.2126,.7152,.0722],np.float32)
BUDGETS={"90Hz":1000./90.,"60Hz":1000./60.,"45Hz":1000./45.,"30Hz":1000./30.}

def read_json(path):
    return json.loads(path.read_bytes())

def packed(array):
    return [round(float(v),4) for v in array]

def luminance(image):
    return image.astype(np.float32)@LUMA

def compare(image,reference):
    if image.shape!=reference.shape:
        raise ValueError("Mismatched frames")
    err=image.astype(np.float32)-reference
    mae=float(abs(err).mean())
    mse=float(np.mean(err**2))
    x,y=luminance(image),luminance(reference)
    def lowpass(v):
        return gaussian_filter(v,sigma=1.5,truncate=3.5)
    u,v=lowpass(x),lowpass(y)
    sx=lowpass(x*x)-u*u
    sy=lowpass(y*y)-v*v
    cov=lowpass(x*y)-u*v
    match=(2*u*v+2.55**2)*(2*cov+7.65**2)/((u*u+v*v+2.55**2)*(sx+sy+7.65**2))
    return dict(mae=mae,psnr=float(10*np.log10(255**2/mse)) if mse else None,
                ssim=float(match[5:-5,5:-5].mean()),lumaBias=float(np.mean(x-y)),
                p95=float(np.percentile(abs(err),95)))

def final(run):
    config=read_json(run/"input.json")
    return np.asarray(Image.open(run/f"{config['capture'][-1]}-image.png").convert("RGB"))

def comparison(root,shot):
    r=root/"runs"
    native=final(r/("native-"+shot))
    fsr=final(r/("fsr-"+shot))
    audit=r/("layers-"+shot)
    m=read_json(audit/"95-metrics.json")
    c=read_json(audit/"input.json")
    exr=root/"reference/ggx"/("native-"+shot+".npy")
    meta=read_json(exr.with_suffix(".json"))
    if meta["model"]!="specular-ggx-2" or not exr.with_suffix(".exr").is_file():
        raise ValueError("Reference model or linear image missing")
    for label in ("native","fsr","layers"):
        run=r/(label+"-"+shot)
        params=np.fromfile(run/"parameters.bin",np.float32).reshape(-1,56)
        np.testing.assert_allclose(params[:,16:22],np.broadcast_to(meta["sun"],(len(params),6)),rtol=1e-6)
        np.testing.assert_allclose(params[:,4:8],np.broadcast_to(meta["lens"],(len(params),4)),rtol=1e-6)
        np.testing.assert_allclose(params[:,24:40].reshape(-1,4,4)[:,:,:3],np.broadcast_to(
            meta["transform"],(len(params),4,3)),rtol=1e-6)
        if not np.allclose(params[:,15],meta["exposure"]) or not (params[:,14].astype(int)&131072).all():
            raise ValueError("Reference exposure or light mismatch")
    linear=np.load(exr)
    if not np.isfinite(linear).all():
        raise ValueError("Nonfinite reference")
    ref=display(linear,c["exposure"])
    Image.fromarray(ref).save(root/"results"/(shot+"-cycles.png"),compress_level=2)
    debug=final(audit)
    raw=np.fromfile(audit/"95-hdr_main.bin","<f2").reshape(*native.shape[:2],4)[...,:3].astype(np.float32)
    # Independent comparisons without bloom on either side.
    plain=display(raw,c["exposure"])
    Image.fromarray(plain).save(root/"results"/(shot+"-linear-map.png"),compress_level=2)
    return dict(native=compare(native,ref),fsr=compare(fsr,ref),preBloom=compare(plain,ref),
                reconstruction=compare(fsr,native),visible=m["primary_main"],
                submitted=m["submittedTriangles"],instances=m["instances"],
                debugMAE=float(abs(debug.astype(float)-native).mean()),
                luma=packed(np.percentile(luminance(native),[1,5,50,95,99])),
                hdr=m["hdr_mainRange"],coverage=m["coverage"][0],cache=m["extra_main"],
                interfaces=m["interfacePixels"][0],reference=meta,noise=m["moments_mainMax"])

def toggle(root,switch,camera):
    src=final(root/"runs"/("native-"+camera))
    other=final(root/"runs"/("off-"+switch))
    err=np.abs(src.astype(np.int16)-other)
    peak=np.max(err,axis=-1)
    Image.fromarray((err*4).clip(0,255).astype(np.uint8)).save(root/"results"/("diff-"+switch+".png"),compress_level=2)
    return dict(camera=camera,mae=float(err.mean()),changed=float((peak>4).mean()),
                changedPixels=int((peak>4).sum()),maximum=int(err.max()))

def temporal(path):
    c=read_json(path/"input.json")
    # Do not conflate image change during motion with noise at a fixed pose.
    samples=c["capture"]
    if not all(j==i+1 for i,j in zip(samples,samples[1:])):
        raise ValueError("Expected consecutive samples")
    stack=np.stack([luminance(np.asarray(Image.open(path/f"{i}-image.png"))) for i in samples])
    delta=abs(np.diff(stack,axis=0))
    means=delta.mean((1,2))
    sigma=stack.std(axis=0)
    return dict(frames=len(samples),meanDelta=float(means.mean()),maxDelta=float(means.max()),
                std=float(sigma.mean()),p95=float(np.percentile(sigma,95)),over10=float((sigma>10).mean()),
                edge=float(abs(np.diff(stack,axis=2)).mean()))

def stereo(path,i):
    # Perspective cameras are parallel. Reproject foreground using the actual
    # per-eye baseline and primary depth, including the nearest glass plane.
    c=read_json(path/"input.json")
    fields=np.fromfile(path/"parameters.bin","<f4").reshape(c["frames"],-1)[i]
    w,h=c["width"],c["height"]
    near,far=fields[4:6]
    positions=fields[24:].reshape(2,2,4,4)[:,0,0,:3]
    base=np.linalg.norm(positions[1]-positions[0])
    depth=[]
    for eye in ("left","right"):
        z=np.fromfile(path/f"{i}-deviceZ_{eye}.bin","<f4").reshape(h,w)
        depth.append(near*far/(far-z*(far-near)))
    im=np.asarray(Image.open(path/f"{i}-image.png"))
    left,right=np.hsplit(luminance(im),2)
    H,W=left.shape
    y,x=np.mgrid[0:H:2,0:W:2].astype(np.float32)
    def sample(a,u,v,order=1):
        return map_coordinates(a,[v,u],order=order,mode="nearest")
    scale=w/W
    rx=(x+.5)*scale-.5
    ry=(y+.5)*scale-.5
    lz=sample(depth[0],rx,ry,0)
    disp=(W*.5*base/fields[6])/lz
    rz=sample(depth[1],rx-disp*scale,ry,0)
    good=(x-disp>=1)&(abs(lz-rz)<.005+.01*lz)&(disp>1.)
    if good.mean()<.35:
        raise ValueError("Insufficient common stereo coverage")
    aligned=abs(left[::2,::2]-sample(right,x-disp,y))[good]
    zero=abs(left[::2,::2]-right[::2,::2])[good]
    if aligned.mean()>=zero.mean():
        raise ValueError(f"Invalid epipolar disparity {path}")
    return dict(baseline=float(base),coverage=float(good.mean()),disparity=packed(np.percentile(disp[good],[5,50,95])),
                aligned=float(aligned.mean()),unaligned=float(zero.mean()))

def velocity_error(path,index):
    """Compare the actual per-eye FSR motion input against a CPU pinhole camera.

    Check both the nearest depth (including glass) and sky. Sky rotates
    without translation. Motion is in render pixels on the unjittered grid.
    Use the preceding frame from the stream to avoid relying on a redundant
    or incorrectly packed previous matrix in the current camera record.
    """
    c=read_json(path/"input.json")
    count=len(c["views"])
    seq=np.fromfile(path/"parameters.bin","<f4").reshape(c["frames"],24+count*32)
    f=seq[index].astype(np.float64)
    width,height=c["width"],c["height"]
    near,far,h,v=f[4:8]
    y,x=np.mgrid[1:height:4,1:width:4]
    xy=np.stack((x+.5+f[8],y+.5+f[9]),-1)
    size=np.array([width,height])
    # Positive image y points down. Camera +Y points up.
    scale=np.array([h,-v])
    local=(xy/size*2-1)*scale
    rays=np.dstack((local,np.ones(x.shape)))
    poses=f[24:].reshape(count,2,4,4)[...,:3]
    previous=seq[index-1,24:].reshape(count,2,4,4)[:,0,:,:3].astype(np.float64)
    np.testing.assert_array_equal(poses[:,1],previous)
    result={}
    for i,view in enumerate(c["views"]):
        eye=view["id"]
        z=np.fromfile(path/f"{index}-deviceZ_{eye}.bin","<f4").reshape(height,width)[y,x].astype(np.float64)
        measured=np.fromfile(path/f"{index}-velocity_{eye}.bin","<f2").reshape(height,width,2)[y,x].astype(np.float64)
        depth=near*far/(far-(far-near)*z)
        now,old=poses[i,0],previous[i]
        # Project a point in the old eye's local frame. Ignoring translation
        # for z=1 treats the skydome as a direction at infinity.
        relative=(rays@now[1:])*depth[...,None]+(now[0]-old[0])*(z<1)[...,None]
        q=relative@old[1:].T
        expected=(q[...,:2]/q[...,2:]/scale+1)*.5*size-xy
        delta=np.linalg.norm(expected-measured,axis=-1)
        speed=np.linalg.norm(measured,axis=-1)
        if not np.isfinite(delta).all() or np.percentile(delta,99)>.05 or np.percentile(speed,95)<.1:
            raise ValueError(f"Motion input mismatch in {path} {index} {eye}")
        result[eye]=dict(samples=int(x.size),mae=float(delta.mean()),p99=float(np.percentile(delta,99)),
                         peak=float(delta.max()),speed95=float(np.percentile(speed,95)))
    return result

def binocular(root,mode,frames):
    runs=root/"runs"
    motion=runs/("track-"+mode)
    normal=runs/("pair-"+mode)
    cfg=read_json(motion/"input.json")
    data={}
    for k in frames:
        i=k+cfg["warmup"]
        left=np.fromfile(motion/f"{i}-image.bin",np.uint8)
        right=np.fromfile(normal/f"{i}-image.bin",np.uint8)
        if not np.array_equal(left,right):
            raise ValueError(f"Instrumented stereo output changed at {mode} {k}")
        data[str(k)]=dict(pair=stereo(motion,i),velocity=velocity_error(motion,i))
    return data

def stats(values):
    if not len(values) or not np.isfinite(values).all():
        raise ValueError("Missing timestamps")
    p50,p95,p99=np.percentile(values,[50,95,99])
    return dict(mean=float(values.mean()),p50=float(p50),p95=float(p95),p99=float(p99),
                max=float(values.max()),slowest=int(values.argmax()))

def rows(path):
    config=read_json(path/"run.json")["config"]
    values=np.genfromtxt(path/"frames.csv",delimiter=",",names=True,ndmin=1)
    if len(values)!=config["frames"] or not np.array_equal(values["frame"],np.arange(len(values))):
        raise ValueError(f"Incomplete trace {path}")
    return values[config["warmup"]:]

def timing(path):
    report=read_json(path/"run.json")
    cfg=report["config"]
    if any(cfg[k] for k in ("capture","validate","memory","firstFrame","steps")):
        raise ValueError("Diagnostic run included in clean timings")
    a=rows(path)
    if np.min(a["gpuMs"])<=0 or (cfg["fsr"] and np.min(a["externalMs"])<=0):
        raise ValueError(f"Missing queue timestamps {path}")
    metrics={k:stats(a[k]) for k in ("submitMs","waitMs","gpuMs","intervalMs","externalMs")}
    for k in ("gpuMs","intervalMs"):
        metrics[k]["over"]={label:int(np.sum(a[k]>b)) for label,b in BUDGETS.items()}
    metrics["count"]=len(a)
    metrics["warmup"]=cfg["warmup"]
    metrics["plan"]=cfg["planSha256"]
    metrics["fps"]=1000./a["intervalMs"].mean()
    metrics["gpuFps"]=1000./a["gpuMs"].mean()
    metrics["peakFrame"]=int(a["frame"][a["gpuMs"].argmax()])
    metrics["active"]=report["external"]
    metrics["costs"]=report["gpu"]
    return metrics

def measure(root,mode):
    runs=root/"runs"
    path=runs/("perf-"+mode)
    result=timing(path)
    steps=rows(runs/("passes-"+mode))
    # Vulkan boundary stamps are not D3D12 pass execution times.
    result["passes"]={k:stats(steps[k]) for k in steps.dtype.names[7:] if not k.startswith("fsr4_")}
    start=read_json(runs/("memory-"+mode)/"run.json")
    result["memory"]={k:start[k] for k in ("uploadBytes","textureBytes","uploadMs","buildMs","planMs","pipelineMs","deviceMs","firstFrameMs","scratchBytes","hierarchyBytes","gpu","external")}
    a=rows(path)
    result["samples"]=[packed(chunk["gpuMs"]) for chunk in np.array_split(a,30)]
    result["cpuSamples"]=packed(a["submitMs"])
    result["intervalSamples"]=packed(a["intervalMs"])
    result["sections"]=[stats(part["gpuMs"]) for part in np.array_split(a,3)]
    with (root/"results"/(mode+"-overruns.csv")).open("w",newline="") as f:
        out=csv.writer(f)
        out.writerow(["routeFrame","submission","gpuMs","intervalMs","cpuSubmitMs","cpuWaitMs","externalMs","gpuOverMs","hostOverMs"])
        for j,r in enumerate(a):
            g=max(0.,r["gpuMs"]-BUDGETS["60Hz"])
            h=max(0.,r["intervalMs"]-BUDGETS["60Hz"])
            if g>0 or h>0:
                out.writerow([j,int(r["frame"]),*packed([r["gpuMs"],r["intervalMs"],r["submitMs"],r["waitMs"],r["externalMs"],g,h])])
    return result

def motion(root,frames):
    # The 128-sample fixed pose is an internal stability target. All the
    # controls use the same scene and exposure. Never label it Cycles.
    runs=root/"runs"
    targets={"native":"native-route","fsr":"fsr-route","reuse":"route-no-reuse",
             "adaptive":"route-no-adaptive","weighted":"route-no-weighted"}
    results={}
    for index in frames:
        baseline=runs/f"anchor-{index}"
        ref=final(baseline)
        pose=np.fromfile(baseline/"parameters.bin","<f4").reshape(-1,56)[-1,24:40].reshape(4,4)[:,:3]
        data={}
        images={}
        for mode,tag in targets.items():
            path=runs/tag
            k=read_json(path/"input.json")["warmup"]+index
            transform=np.fromfile(path/"parameters.bin","<f4").reshape(-1,56)[k,24:40].reshape(4,4)[:,:3]
            np.testing.assert_array_equal(transform,pose)
            img=np.asarray(Image.open(path/f"{k}-image.png"))
            images[mode]=img
            data[mode]=compare(img,ref)
        deltas={}
        for mode in ("reuse","weighted","adaptive","fsr"):
            delta=np.abs(images["native"].astype(np.int16)-images[mode])
            deltas[mode]=dict(mae=float(delta.mean()),p99=float(np.percentile(delta,99)),
                              above8=float((delta.max(-1)>8).mean()),max=int(delta.max()))
        results[str(index)]=dict(toStationary=data,deltaToNative=deltas)
    return results
